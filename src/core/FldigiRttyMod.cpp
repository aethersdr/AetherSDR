// FldigiRttyMod — see the header for the fldigi sources and credits (GPL-3.0-or-later).
#include "FldigiRttyMod.h"
#include "FldigiRttyTables.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <numbers>

namespace AetherSDR {
namespace {

constexpr double kPi = std::numbers::pi;
constexpr double kTwoPi = 2.0 * kPi;   // TWOPI
constexpr int kLettersShift = 0x100;   // LETTERS (rtty.h)
constexpr int kFiguresShift = 0x200;   // FIGURES (rtty.h)

// misc.h
double rcos(double t, double T, double alpha = 1.0)
{
    if (t == 0) return 1.0;
    const double taT = T / (2.0 * alpha);
    if (std::fabs(t) == taT) return ((alpha / 2.0) * std::sin(kPi / (2.0 * alpha)));
    return (std::sin(kPi * t / T) / (kPi * t / T)) * std::cos(alpha * kPi * t / T)
           / (1.0 - (t / taT) * (t / taT));
}

bool countsOnLine(int c)
{
    if (c < 0 || c > 255) return false;
    const auto u = static_cast<unsigned char>(c);
    return std::isalpha(u) || std::isdigit(u) || std::isblank(u) || std::ispunct(u);
}

} // namespace

double FldigiRttyMod::Oscillator::update(double frequency, double sampleRate)
{
    phase += frequency / sampleRate * kTwoPi;
    if (phase > kTwoPi) phase -= kTwoPi;
    return std::sin(phase);
}

void FldigiRttyMod::SymbolShaper::preset(double baud, double sampleRate)
{
    const int tableSize = static_cast<int>(sampleRate / baud * 5.49);
    sinc.assign(static_cast<size_t>(std::max(tableSize, 1)), 0.0);
    long double sum = 0.0;
    for (int x = 0; x < int(sinc.size()); ++x) {
        const int offset = int(sinc.size()) / 2;
        const double wfactor = 1.0 / 1.568;   // optimal
        const double T = wfactor * sampleRate / (baud * 2.0);
        const double t = (x - offset);
        sinc[size_t(x)] = rcos(t, T, 1.0);
        sum += sinc[size_t(x)];
    }
    for (double& v : sinc) v *= 1.0 / sum;
    reset();
}

void FldigiRttyMod::SymbolShaper::reset()
{
    state = false;
    accumulator = 0.0;
    // Every integrator starts free. fldigi writes 1024, longer than every table at its 8 kHz rate;
    // at 24 kHz the tables are longer than that, and 1024 would drop the first edges.
    for (long& c : counter) c = long(sinc.size());
    for (double& f : factor) f = 0.0;
}

double FldigiRttyMod::SymbolShaper::update(bool newState)
{
    const long size = long(sinc.size());
    if (state != newState) {
        state = newState;
        for (int k = 0; k < 6; ++k) {
            if (counter[k] >= size) {
                counter[k] = 0;
                factor[k] = newState ? +1.0 : -1.0;
                break;
            }
        }
    }
    for (int k = 0; k < 6; ++k) {
        if (counter[k] < size) accumulator += factor[k] * sinc[size_t(counter[k]++)];
    }
    return accumulator / std::sqrt(2.0);
}

FldigiRttyMod::FldigiRttyMod(double sampleRate)
    : m_sampleRate(sampleRate)
{
    configure(2125.0, 2295.0, 45.45, Settings{});
}

void FldigiRttyMod::configure(double markHz, double spaceHz, double baud, const Settings& settings)
{
    m_settings = settings;
    m_settings.stopBits = std::clamp(settings.stopBits, 0, 2);
    m_settings.preambleLtrs = std::clamp(settings.preambleLtrs, 0, 10);
    m_settings.softStartMs = std::max(0, settings.softStartMs);

    m_pending.clear();
    m_readPos = 0;
    m_framesQueued = 0;
    // Nothing to send unless both tones lie between 0 Hz and the Nyquist frequency, differ, and the baud
    // is an RTTY rate (10 to 300). A slower baud would size the shaping table and the level probe in
    // millions of frames.
    const double nyquist = 0.5 * m_sampleRate;
    const bool tonesValid = std::isfinite(markHz) && std::isfinite(spaceHz) && markHz > 0.0
        && spaceHz > 0.0 && markHz < nyquist && spaceHz < nyquist && markHz != spaceHz;
    const bool baudValid = baud >= kMinBaud && baud <= kMaxBaud;   // false for NaN
    m_ended = !(tonesValid && baudValid);
    if (m_ended) return;

    m_frequency = 0.5 * (markHz + spaceHz);
    m_shift = std::abs(spaceHz - markHz);
    m_reverse = markHz < spaceHz;

    // restart()
    m_shiftState = kLettersShift;
    m_symbollen = static_cast<int>(m_sampleRate / baud + 0.5);
    const double stl = m_settings.stopBits == 0 ? 1.0 : (m_settings.stopBits == 1 ? 1.5 : 2.0);
    m_stoplen = static_cast<int>(stl * m_sampleRate / baud + 0.5);
    m_shaper1.preset(baud, m_sampleRate);
    m_shaper2.preset(baud, m_sampleRate);
    m_maxamp = 0;   // SymbolShaper::Preset
    m_osc1 = {};
    m_osc2 = {};

    // tx_init(), and the per-transmission state fldigi keeps in statics
    m_phaseacc = 0;
    m_preamble = true;
    m_lineCharCount = 0;
    m_sigStart = m_sigStop = false;
    m_sigSmpl = 0;
}

int FldigiRttyMod::generate(float* out, int frames)
{
    int written = 0;
    while (written < frames) {
        if (m_readPos >= m_pending.size()) {
            if (m_ended) break;
            m_pending.clear();
            m_readPos = 0;
            txProcess();
            continue;
        }
        const int n = std::min(frames - written, int(m_pending.size() - m_readPos));
        std::copy_n(m_pending.data() + m_readPos, n, out + written);
        m_readPos += size_t(n);
        written += n;
    }
    return written;
}

double FldigiRttyMod::nco(double freq)
{
    m_phaseacc += kTwoPi * freq / m_sampleRate;
    if (m_phaseacc > kTwoPi) m_phaseacc -= kTwoPi;
    return std::cos(m_phaseacc);
}

void FldigiRttyMod::sendSymbol(int symbol, int len)
{
    if (m_reverse) symbol = !symbol;

    std::vector<double> outbuf(static_cast<size_t>(len));
    if (!m_settings.shaped) {
        const double freq = symbol ? m_frequency + m_shift / 2.0 : m_frequency - m_shift / 2.0;
        for (int i = 0; i < len; i++) outbuf[size_t(i)] = nco(freq);
    } else {
        const double freq1 = m_frequency + m_shift / 2.0;
        const double freq2 = m_frequency - m_shift / 2.0;

        if (m_maxamp == 0) {
            int sym = 0;
            for (int j = 0; j < 100; j++) {
                sym = sym ? 0 : 1;
                for (int i = 0; i < 3 * len; ++i) {
                    const double mark = m_shaper1.update(sym) * m_osc1.update(freq1, m_sampleRate);
                    const double space = m_shaper2.update(!sym) * m_osc2.update(freq2, m_sampleRate);
                    m_maxamp = std::max(m_maxamp, std::fabs(mark + space));
                }
            }
            // The run above leaves one tone on. fldigi measures its level once and keys every later
            // transmission up from silence; here each transmission measures it, so each starts quiet.
            m_shaper1.reset();
            m_shaper2.reset();
        }

        for (int i = 0; i < len; ++i) {
            const double mark = m_shaper1.update(symbol) * m_osc1.update(freq1, m_sampleRate);
            const double space = m_shaper2.update(!symbol) * m_osc2.update(freq2, m_sampleRate);
            const double signal = mark + space;
            m_maxamp = std::max(m_maxamp, std::fabs(signal));
            outbuf[size_t(i)] = m_maxamp ? (signal / m_maxamp) : 0.0;
        }
    }
    modulateXmtr(outbuf);
}

void FldigiRttyMod::sendStop()
{
    std::vector<double> outbuf(static_cast<size_t>(m_stoplen));
    if (!m_settings.shaped) {
        const double freq = m_reverse ? m_frequency - m_shift / 2.0 : m_frequency + m_shift / 2.0;
        for (int i = 0; i < m_stoplen; i++) outbuf[size_t(i)] = nco(freq);
    } else {
        const double freq1 = m_frequency + m_shift / 2.0;
        const double freq2 = m_frequency - m_shift / 2.0;
        const bool symbol = !m_reverse;
        for (int i = 0; i < m_stoplen; ++i) {
            const double mark = m_shaper1.update(symbol) * m_osc1.update(freq1, m_sampleRate);
            const double space = m_shaper2.update(!symbol) * m_osc2.update(freq2, m_sampleRate);
            const double signal = mark + space;
            m_maxamp = std::max(m_maxamp, std::fabs(signal));
            outbuf[size_t(i)] = m_maxamp ? (signal / m_maxamp) : 0.0;
        }
    }
    modulateXmtr(outbuf);
}

void FldigiRttyMod::flushStream()
{
    const double freq1 = m_frequency + m_shift / 2.0;
    const double freq2 = m_frequency - m_shift / 2.0;
    std::vector<double> outbuf(static_cast<size_t>(m_symbollen) * 6);
    for (double& v : outbuf) {
        const double mark = m_shaper1.update(false) * m_osc1.update(freq1, m_sampleRate);
        const double space = m_shaper2.update(false) * m_osc2.update(freq2, m_sampleRate);
        const double signal = mark + space;
        m_maxamp = std::max(m_maxamp, std::fabs(signal));
        v = m_maxamp ? (signal / m_maxamp) : 0.0;
    }
    if (m_settings.softStart) m_sigStop = true;
    modulateXmtr(outbuf);
}

void FldigiRttyMod::sendChar(int c)
{
    if (c == kLettersShift) c = 0x1F;
    if (c == kFiguresShift) c = 0x1B;

    sendSymbol(0, m_symbollen);                                          // start bit
    for (int i = 0; i < 5; i++) sendSymbol((c >> i) & 1, m_symbollen);   // data bits
    sendStop();                                                          // stop bit(s)

    if (c == 0x1F || c == 0x1B) return;
    const char* figures = m_settings.ita2Figures ? FldigiRtty::kIta2Figures : FldigiRtty::kUsttyFigures;
    const char e = (m_shiftState == kLettersShift) ? FldigiRtty::kLetters[c] : figures[c];
    if (e && echo) echo(e, m_framesQueued);
}

void FldigiRttyMod::sendIdle()
{
    sendChar(kLettersShift);
    m_shiftState = kLettersShift;
}

int FldigiRttyMod::baudotEnc(int data) const
{
    if (data < 0 || data > 255) return -1;
    const char* figures = m_settings.ita2Figures ? FldigiRtty::kIta2Figures : FldigiRtty::kUsttyFigures;
    auto ch = static_cast<unsigned char>(data);
    // ASCII only: toupper() follows the locale, and a Turkish one leaves 'i' as it is.
    if (ch >= 'a' && ch <= 'z') ch = static_cast<unsigned char>(ch - 'a' + 'A');
    int mode = 0;
    int c = -1;
    for (int i = 0; i < 32; i++) {
        if (ch == static_cast<unsigned char>(FldigiRtty::kLetters[i])) {
            mode |= kLettersShift;
            c = i;
        } else if (ch == static_cast<unsigned char>(figures[i])) {
            mode |= kFiguresShift;
            c = i;
        }
        if (c != -1) return (mode | c);
    }
    return -1;
}

void FldigiRttyMod::txProcess()
{
    const int c = nextChar ? nextChar() : kEnd;

    if (m_preamble) {
        if (m_settings.softStart) m_sigStart = true;
        for (int i = 0; i < m_settings.preambleLtrs; i++) sendChar(kLettersShift);
        m_preamble = false;
    }

    // TX buffer empty
    if (c == kEnd) {
        m_lineCharCount = 0;
        if (m_settings.crCrLf) sendChar(0x08);
        sendChar(0x08);
        sendChar(0x02);
        flushStream();
        m_ended = true;
        return;
    }
    // send idle character if c == -1
    if (c == kNoData) {
        sendIdle();
        return;
    }

    if (countsOnLine(c)) ++m_lineCharCount;

    if (m_settings.autoCrLf && (c != '\n' && c != '\r')
        && (m_lineCharCount == m_settings.autoCrLfCount
            || (m_lineCharCount > m_settings.autoCrLfCount - 5 && c == ' '))) {
        m_lineCharCount = 0;
        if (m_settings.crCrLf) sendChar(0x08);   // CR-CR-LF triplet
        sendChar(0x08);
        sendChar(0x02);
        if (c == ' ') return;
    }
    if (c == '\r') {
        m_lineCharCount = 0;
        sendChar(0x08);
        return;
    }
    if (c == '\n') {
        m_lineCharCount = 0;
        if (m_settings.crCrLf) sendChar(0x08);   // CR-CR-LF triplet
        sendChar(0x02);
        return;
    }

    // unshift-on-space
    if (c == ' ') {
        if (m_settings.unshiftOnSpace) {
            sendChar(kLettersShift);
            sendChar(0x04);   // coded value for a space
            m_shiftState = kLettersShift;
        } else {
            sendChar(0x04);
        }
        return;
    }

    int code = baudotEnc(c);
    if (code < 0) return;

    // switch case if necessary
    if ((code & 0x300) != m_shiftState) {
        if (m_shiftState == kFiguresShift) {
            sendChar(kLettersShift);
            m_shiftState = kLettersShift;
        } else {
            sendChar(kFiguresShift);
            m_shiftState = kFiguresShift;
        }
    }
    sendChar(code & 0x1F);
}

void FldigiRttyMod::modulateXmtr(std::vector<double>& buffer)
{
    const int len = int(buffer.size());
    // symlen is 1 for RTTY, so the fade is SoftStart ms plus one sample.
    const int num = int(m_sampleRate) * m_settings.softStartMs / 1000 + 1;

    if (m_sigStart && m_sigSmpl < num) {
        for (int i = 0; i < len; i++) {
            const double coeff = (0.5 * (1.0 - std::cos(kPi * m_sigSmpl / num)));
            buffer[size_t(i)] *= coeff;
            ++m_sigSmpl;
            if (m_sigSmpl >= num) {
                m_sigSmpl = 0;
                m_sigStart = false;
                break;
            }
        }
    }

    if (m_sigStop && m_sigSmpl < num) {
        for (int i = 0; i < len; i++) {
            const double coeff = 1.0 - (0.5 * (1.0 - std::cos(kPi * m_sigSmpl / num)));
            buffer[size_t(i)] *= coeff;
            ++m_sigSmpl;
            if (m_sigSmpl >= num) {
                m_sigSmpl = 0;
                m_sigStop = false;
                break;
            }
        }
    }

    for (double v : buffer) m_pending.push_back(static_cast<float>(v));
    m_framesQueued += len;
}

} // namespace AetherSDR
