#include "core/RttyTxStream.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR {

RttyTxStream::RttyTxStream()
    : m_mod(kSampleRate)
{
    m_mod.nextChar = [this] { return nextChar(); };
    m_mod.echo = [this](char c, int64_t endFrame) { m_echoes.push_back({c, endFrame}); };
}

bool RttyTxStream::begin(double markHz, double spaceHz, double baud,
                         const FldigiRttyMod::Settings& settings, double driveDbFs, int idleLimitMs)
{
    m_taken.clear();
    m_echoes.clear();
    m_lfOwed = false;
    m_endRequested = false;
    m_idleExpired = false;
    m_started = false;
    m_idleSince = -1;
    m_idleLimitFrames = int64_t(std::max(0, idleLimitMs)) * kSampleRate / 1000;
    m_gain = float(std::pow(10.0, std::min(driveDbFs, 0.0) / 20.0));
    m_mod.configure(markHz, spaceHz, baud, settings);
    return !m_mod.ended();
}

void RttyTxStream::append(const QString& text)
{
    m_pending += text;
}

bool RttyTxStream::removeLast()
{
    if (m_pending.isEmpty()) { return false; }
    m_pending.chop(1);
    return true;
}

int RttyTxStream::nextChar()
{
    const int64_t queued = m_mod.framesQueued();
    // The character handed out last time has now been made in full.
    if (!m_lfOwed && !m_taken.empty() && m_taken.back().endFrame < 0) {
        m_taken.back().endFrame = queued;
    }
    if (m_lfOwed) {
        m_lfOwed = false;
        return '\n';
    }
    while (!m_pending.isEmpty()) {
        const QChar ch = m_pending.front();
        m_pending.remove(0, 1);
        // fldigi hands the modulator 8-bit text; what has no Baudot code is skipped there.
        if (ch.unicode() >= 0x80) { continue; }
        m_idleSince = -1;
        m_idleExpired = false;
        m_taken.push_back({ch, -1});
        // As fldigi's get_tx_char: a typed newline goes out as CR LF.
        if (ch == QLatin1Char('\n')) {
            m_lfOwed = true;
            return '\r';
        }
        return ch.toLatin1();
    }
    if (m_endRequested) { return FldigiRttyMod::kEnd; }
    if (m_idleSince < 0) {
        m_idleSince = queued;
    } else if (queued - m_idleSince >= m_idleLimitFrames) {
        m_idleExpired = true;
    }
    return FldigiRttyMod::kNoData;
}

int RttyTxStream::readFrames(float* out, int frames)
{
    if (frames <= 0 || atEnd()) { return 0; }
    m_started = true;
    m_mono.resize(size_t(frames));
    const int got = m_mod.generate(m_mono.data(), frames);
    for (int i = 0; i < got; ++i) {
        const float v = m_mono[size_t(i)] * m_gain;
        out[2 * i] = v;
        out[2 * i + 1] = v;
    }
    return got;
}

bool RttyTxStream::atEnd() const
{
    // Stopped before the first read with nothing to say: the radio need not key.
    return m_mod.ended() || (!m_started && m_endRequested && m_pending.isEmpty());
}

QString RttyTxStream::markPlayed(int64_t playedFrames)
{
    QString shown;
    while (!m_echoes.empty() && m_echoes.front().endFrame <= playedFrames) {
        shown += QLatin1Char(m_echoes.front().ch);
        m_echoes.pop_front();
    }
    while (!m_taken.empty() && m_taken.front().endFrame >= 0 && m_taken.front().endFrame <= playedFrames) {
        m_taken.pop_front();
    }
    return shown;
}

void RttyTxStream::reclaimUnplayed()
{
    QString back;
    for (const Taken& t : m_taken) { back += t.ch; }
    m_pending.prepend(back);
    m_taken.clear();
    m_echoes.clear();
    m_lfOwed = false;
}

} // namespace AetherSDR
