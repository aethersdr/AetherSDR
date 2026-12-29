// fldigi's RTTY modulator (FldigiRttyMod): its tones, its framing and its echo, and read back by fldigi's
// receive port (FldigiRttyDemod). All in memory: no radio, sound device or TX path.
// Every text here is CONSTRUCTED; it exercises the encoding, not what stations send.
#include "core/FldigiRttyDemod.h"
#include "core/FldigiRttyMod.h"
#include "core/Resampler.h"

#include <QByteArray>

#include <algorithm>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

using namespace AetherSDR;

namespace {
int failures = 0;
int checks = 0;
void check(bool value, const std::string& message)
{
    ++checks;
    if (!value) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", message.c_str());
    }
}

std::string visible(const std::string& s)
{
    std::string out;
    for (char c : s) {
        if (c == '\r') out += "<CR>";
        else if (c == '\n') out += "<LF>";
        else out += c;
    }
    return out;
}

constexpr char kPause = '~';   // not a Baudot character

// Characters for nextChar: `idles` idle answers first, then the text, with an idle answer for each
// kPause, then the end.
struct Script {
    std::string text;
    int idles = 4;
    size_t pos = 0;
    int answered = 0;
    int next()
    {
        if (answered++ < idles) return FldigiRttyMod::kNoData;
        if (pos < text.size()) {
            const char c = text[pos++];
            return c == kPause ? FldigiRttyMod::kNoData : static_cast<unsigned char>(c);
        }
        return FldigiRttyMod::kEnd;
    }
};

struct Sent {
    std::vector<float> audio;
    std::string echo;
    std::vector<int64_t> echoFrames;
    bool shortReadOnlyAtEnd = true;
};

Sent transmit(FldigiRttyMod& mod, Script& script)
{
    Sent sent;
    mod.nextChar = [&script] { return script.next(); };
    mod.echo = [&sent](char c, int64_t frame) {
        sent.echo += c;
        sent.echoFrames.push_back(frame);
    };
    std::vector<float> block(4096);
    for (int guard = 0; guard < 100000; ++guard) {
        const int n = mod.generate(block.data(), int(block.size()));
        sent.audio.insert(sent.audio.end(), block.begin(), block.begin() + n);
        if (n < int(block.size())) {
            if (!mod.ended()) sent.shortReadOnlyAtEnd = false;
            break;
        }
    }
    return sent;
}

std::string decode(const std::vector<float>& audio24k, double markHz, double spaceHz, double baud,
                   const FldigiRttyDemod::Settings& settings)
{
    std::string text;
    FldigiRttyDemod demod;
    demod.character = [&text](char c, float) { text += c; };
    demod.configure(markHz, spaceHz, baud, settings);
    Resampler resampler(24000.0, FldigiRttyDemod::kSampleRate, 4096);
    QByteArray out;
    auto feed = [&](const std::vector<float>& audio) {
        for (size_t at = 0; at < audio.size(); at += 4096) {
            const int n = int(std::min<size_t>(4096, audio.size() - at));
            out.clear();
            const int m = resampler.process(audio.data() + at, n, out);
            if (m > 0) demod.process(reinterpret_cast<const float*>(out.constData()), m);
        }
    };
    // The receive port can print one character of its own about 0.38 s after configure() (measured:
    // a steady tone alone does it). It listens to 1 s of silence first, as a receiver does before
    // the far end keys, and what it printed by then is dropped.
    feed(std::vector<float>(24000, 0.0f));
    text.clear();
    std::vector<float> padded = audio24k;
    padded.insert(padded.end(), 24000, 0.0f);   // let the filters empty
    feed(padded);
    return text;
}

// The five-bit codes in the audio at 45.45 baud and 1.5 stop bits, read from the power of the two tones
// alone, without the receive port; -1 for a character that does not start on space and stop on mark.
std::vector<int> codesByTone(const std::vector<float>& audio, double markHz, double spaceHz, bool shaped)
{
    constexpr size_t kBit = 528;
    constexpr size_t kChar = 6 * kBit + 792;
    // Shaped keying sounds half the shaper's table late.
    const size_t late = shaped ? size_t(24000.0 / 45.45 * 5.49) / 2 : 0;
    auto isMark = [&](size_t bitStart) {
        auto power = [&](double hz) {
            double re = 0, im = 0;
            for (size_t i = bitStart + kBit / 4; i < bitStart + 3 * kBit / 4; ++i) {
                const double phase = 2.0 * std::numbers::pi * hz * double(i) / 24000.0;
                re += audio[i] * std::cos(phase);
                im += audio[i] * std::sin(phase);
            }
            return re * re + im * im;
        };
        return power(markHz) > power(spaceHz);
    };
    std::vector<int> codes;
    for (size_t at = late; at + kChar <= audio.size(); at += kChar) {
        int code = 0;
        for (size_t bit = 0; bit < 5; ++bit) code |= int(isMark(at + (1 + bit) * kBit)) << bit;
        codes.push_back(!isMark(at) && isMark(at + 6 * kBit) ? code : -1);
    }
    return codes;
}

struct Case {
    std::string name;
    std::string text;
    FldigiRttyMod::Settings tx;
    FldigiRttyDemod::Settings rx;
    double baud = 45.45;
    double txMark = 2125, txSpace = 2295;   // RTTY-mode audio: space Shift above mark
    double rxMark = 2125, rxSpace = 2295;
};

std::string roundTrip(const Case& c)
{
    FldigiRttyMod mod(24000.0);
    mod.configure(c.txMark, c.txSpace, c.baud, c.tx);
    Script script{c.text};
    const Sent sent = transmit(mod, script);
    return decode(sent.audio, c.rxMark, c.rxSpace, c.baud, c.rx);
}

bool endsWith(const std::string& s, const std::string& tail)
{
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

// Decodes as sent. The receive port can print one character of its own about 0.4 s after a signal
// starts from silence (measured: 3243 samples at 8 kHz at both 45.45 and 50 baud, inside the opening
// LTRS); nothing more may precede the text.
void expectRoundTrip(const Case& c)
{
    const std::string got = roundTrip(c);
    std::string want = c.text + "\r\n";
    std::erase(want, kPause);
    check(endsWith(got, want) && got.size() <= want.size() + 1,
          c.name + ": decoded \"" + visible(got) + "\", sent \"" + visible(want) + "\"");
}
} // namespace

int main()
{
    const std::string kText = "THE QUICK BROWN FOX 0123456789 -?:(),./";

    // Which tone is mark, in both REV positions: RTTY-mode audio has mark at 2125 Hz and space at
    // 2295 Hz with REV off, and the other way round with REV on. ITA2: R = 01010, Y = 10101.
    for (bool rev : {false, true}) {
        for (bool shaped : {true, false}) {
            const double mark = rev ? 2295 : 2125, space = rev ? 2125 : 2295;
            FldigiRttyMod::Settings s;
            s.shaped = shaped;
            FldigiRttyMod mod(24000.0);
            mod.configure(mark, space, 45.45, s);
            Script script{"RY", 1};
            const std::vector<float> audio = transmit(mod, script).audio;
            const std::vector<int> want{31, 31, 31, 0x0A, 0x15, 0x08, 0x02};   // LTRS x 3, R, Y, CR, LF
            const std::string name = std::string("REV ") + (rev ? "on" : "off") + (shaped ? ", shaped" : ", hard");
            check(codesByTone(audio, mark, space, shaped) == want, name + ": mark and space on their tones");
            const std::vector<int> swapped = codesByTone(audio, space, mark, shaped);
            check(std::all_of(swapped.begin(), swapped.end(), [](int c) { return c == -1; }),
                  name + ": no character reads with the tones swapped");
        }
    }

    // The codes of A-Z and 0-9 are International Telegraph Alphabet No. 2 (ITU-T S.1). The receive port
    // shares this table, so a round trip alone would not see a wrong entry.
    {
        const std::string text = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
        std::vector<int> want{31, 31,                                            // LTRS x 2
                              3, 25, 14, 9, 1, 13, 26, 20, 6, 11, 15, 18, 28,    // A-M
                              12, 24, 22, 23, 10, 5, 16, 7, 30, 19, 29, 21, 17,  // N-Z
                              27, 22, 23, 19, 1, 10, 16, 21, 7, 6, 24,           // FIGS, 0-9
                              8, 2};                                             // CR LF
        FldigiRttyMod mod(24000.0);
        FldigiRttyMod::Settings s;
        s.shaped = false;
        mod.configure(2125, 2295, 45.45, s);
        Script script{text, 0};
        check(codesByTone(transmit(mod, script).audio, 2125, 2295, false) == want, "A-Z and 0-9 are ITA2");
    }

    // Both keying shapes, every stop length, at the pane's common rates.
    for (bool shaped : {true, false}) {
        for (int stop : {0, 1, 2}) {
            for (double baud : {45.45, 50.0, 75.0}) {
                Case c{"shaped=" + std::to_string(shaped) + " stop=" + std::to_string(stop) + " baud="
                           + std::to_string(baud),
                       kText};
                c.tx.shaped = shaped;
                c.tx.stopBits = stop;
                c.baud = baud;
                expectRoundTrip(c);
            }
        }
    }

    // Figures tables: the characters the two tables place differently.
    {
        Case us{"US TTY figures", "PRICE $5; SAY \"OK\""};
        expectRoundTrip(us);
        Case ita2{"ITA2 figures", "1+1=2 IT'S"};
        ita2.tx.ita2Figures = true;
        ita2.rx.ita2Figures = true;
        expectRoundTrip(ita2);
    }

    // A typing pause between figures: the idle LTRS put the receiver in LETTERS, so FIGS goes out again.
    expectRoundTrip({"pause between figures", "UR 59~9 NR 0~~12"});

    // Unshift on space: on at both ends, and off at both ends.
    {
        Case on{"UOS on", "12 34 AB 56"};
        expectRoundTrip(on);
        Case off{"UOS off", "12 34 AB 56"};
        off.tx.unshiftOnSpace = false;
        off.rx.unshiftOnSpace = false;
        expectRoundTrip(off);
        // With UOS on, LTRS goes out before the space, so a receiver without UOS copies it too.
        Case ltrs{"UOS on at TX only", "12 AB 34 CD"};
        ltrs.rx.unshiftOnSpace = false;
        expectRoundTrip(ltrs);
        // A receiver that unshifts on space reads the next figure as a letter when the sender does not.
        Case mixed{"UOS off at TX only", "12 34"};
        mixed.tx.unshiftOnSpace = false;
        check(!endsWith(roundTrip(mixed), mixed.text + "\r\n"), "UOS off at TX only must not decode as sent");
    }

    // REV: mark on the higher tone at both ends decodes; at one end only it does not.
    {
        Case rev{"REV both ends", kText};
        rev.txMark = rev.rxMark = 2295;
        rev.txSpace = rev.rxSpace = 2125;
        expectRoundTrip(rev);
        Case mismatch{"REV at TX only", kText};
        mismatch.txMark = 2295;
        mismatch.txSpace = 2125;
        check(!endsWith(roundTrip(mismatch), mismatch.text + "\r\n"), "REV at TX only must not decode as sent");
    }

    // Framing, by frame count at 24 kHz, 45.45 baud: a character is a start bit, five data bits
    // (528 frames each) and the stop; the end is CR LF and six symbols of shaper run-down.
    {
        for (int stop : {0, 1, 2}) {
            const int stopFrames = stop == 0 ? 528 : (stop == 1 ? 792 : 1056);
            const int64_t charFrames = 6 * 528 + stopFrames;
            FldigiRttyMod::Settings s;
            s.stopBits = stop;
            FldigiRttyMod mod(24000.0);
            mod.configure(2125, 2295, 45.45, s);
            Script script{"E", 0};
            const Sent sent = transmit(mod, script);
            // 2 LTRS preamble + E + CR + LF + 6 symbols
            const int64_t want = 5 * charFrames + 6 * 528;
            check(int64_t(sent.audio.size()) == want,
                  "stop=" + std::to_string(stop) + ": " + std::to_string(sent.audio.size()) + " frames, want "
                      + std::to_string(want));
            check(sent.shortReadOnlyAtEnd, "generate() is short only at the end");
            check(mod.framesGenerated() == want, "framesGenerated counts every frame read");
            check(sent.echo == "E\r\n", "echo is \"" + visible(sent.echo) + "\", want \"E<CR><LF>\"");
            // Each echo lands on the frame its character's audio ends.
            check(sent.echoFrames.size() == 3 && sent.echoFrames[0] == 3 * charFrames
                      && sent.echoFrames[1] == 4 * charFrames && sent.echoFrames[2] == 5 * charFrames,
                  "echo frames follow the audio");
        }
        // TTY_LTRS sets the preamble length; an idle answer is one LTRS and echoes nothing.
        FldigiRttyMod::Settings s;
        s.preambleLtrs = 5;
        FldigiRttyMod mod(24000.0);
        mod.configure(2125, 2295, 45.45, s);
        Script script{"", 3};
        const Sent sent = transmit(mod, script);
        check(int64_t(sent.audio.size()) == (5 + 3 + 2) * 3960 + 6 * 528, "preamble 5 + 3 idles + CR LF");
        check(sent.echo == "\r\n", "an idle LTRS echoes nothing");
    }

    // Line ends: Enter is LF alone unless CR-CR-LF is set; CR is CR; the end is CR LF or CR CR LF.
    {
        FldigiRttyMod mod(24000.0);
        mod.configure(2125, 2295, 45.45, {});
        Script script{"A\nB\rC", 0};
        check(transmit(mod, script).echo == "A\nB\rC\r\n", "line ends without CR-CR-LF");
        FldigiRttyMod::Settings s;
        s.crCrLf = true;
        mod.configure(2125, 2295, 45.45, s);
        Script script2{"A\nB", 0};
        check(transmit(mod, script2).echo == "A\r\nB\r\r\n", "line ends with CR-CR-LF");
    }

    // Auto CR LF at the page width: before the 72nd character, or in place of a space after the 67th.
    {
        FldigiRttyMod mod(24000.0);
        mod.configure(2125, 2295, 45.45, {});
        Script script{std::string(75, 'E'), 0};
        check(transmit(mod, script).echo == std::string(71, 'E') + "\r\n" + std::string(4, 'E') + "\r\n",
              "auto CR LF before the 72nd character");
        Script script2{std::string(68, 'E') + " T", 0};
        mod.configure(2125, 2295, 45.45, {});
        check(transmit(mod, script2).echo == std::string(68, 'E') + "\r\nT\r\n",
              "auto CR LF in place of a space near the page end");
        FldigiRttyMod::Settings off;
        off.autoCrLf = false;
        mod.configure(2125, 2295, 45.45, off);
        Script script3{std::string(75, 'E'), 0};
        check(transmit(mod, script3).echo == std::string(75, 'E') + "\r\n", "no auto CR LF when off");
    }

    // Echo: what was sent, in capitals; a character Baudot cannot send echoes nothing.
    {
        FldigiRttyMod mod(24000.0);
        mod.configure(2125, 2295, 45.45, {});
        Script script{"Ab%c", 0};
        check(transmit(mod, script).echo == "ABC\r\n", "echo in capitals, unencodable dropped");
    }

    // A transmission starts in LETTERS even when the one before it ended in FIGURES: no LTRS before the E.
    {
        FldigiRttyMod mod(24000.0);
        mod.configure(2125, 2295, 45.45, {});
        Script figures{"5", 0};
        transmit(mod, figures);
        mod.configure(2125, 2295, 45.45, {});
        Script letters{"E", 0};
        check(int64_t(transmit(mod, letters).audio.size()) == 5 * 3960 + 6 * 528,
              "a new transmission starts in LETTERS");
    }

    // Key-up: shaped keying rises from silence, in every transmission; hard keying starts at full level
    // unless soft start is on.
    {
        auto firstTenMs = [](FldigiRttyMod& mod, bool shaped, bool soft) {
            FldigiRttyMod::Settings s;
            s.shaped = shaped;
            s.softStart = soft;
            mod.configure(2125, 2295, 45.45, s);
            Script script{"E", 0};
            const std::vector<float> audio = transmit(mod, script).audio;
            float peak = 0;
            for (size_t i = 0; i < 240 && i < audio.size(); ++i) peak = std::max(peak, std::fabs(audio[i]));
            return peak;
        };
        FldigiRttyMod mod(24000.0);
        check(firstTenMs(mod, true, false) < 0.05f, "shaped: first 10 ms near silence");
        check(firstTenMs(mod, true, false) < 0.05f, "shaped, second transmission: first 10 ms near silence");
        check(firstTenMs(mod, false, false) > 0.9f, "hard: first 10 ms at full level");
        check(firstTenMs(mod, false, true) < 0.05f, "hard with soft start: first 10 ms near silence");
    }

    // Soft start also fades the run-down after the last character.
    {
        auto runDown = [](bool soft) {
            FldigiRttyMod::Settings s;
            s.softStart = soft;
            FldigiRttyMod mod(24000.0);
            mod.configure(2125, 2295, 45.45, s);
            Script script{"E", 0};
            const std::vector<float> audio = transmit(mod, script).audio;
            double energy = 0;
            for (size_t i = audio.size() - 6 * 528; i < audio.size(); ++i) energy += audio[i] * audio[i];
            return energy;
        };
        check(runDown(true) < 0.8 * runDown(false), "soft start fades the run-down");
    }

    // Shaped output stays within full scale.
    {
        FldigiRttyMod mod(24000.0);
        mod.configure(2125, 2295, 45.45, {});
        Script script{kText};
        const Sent sent = transmit(mod, script);
        float peak = 0;
        for (float v : sent.audio) peak = std::max(peak, std::fabs(v));
        check(peak <= 1.0f && peak > 0.9f, "shaped peak " + std::to_string(peak) + " within full scale");
    }

    // Tones at or below 0 Hz, or one tone: nothing is sent.
    {
        FldigiRttyMod mod(24000.0);
        mod.configure(0, 170, 45.45, {});
        Script script{"E"};
        const Sent sent = transmit(mod, script);
        check(sent.audio.empty() && mod.ended(), "a 0 Hz tone sends nothing");
        mod.configure(2125, 2125, 45.45, {});
        Script script2{"E"};
        check(transmit(mod, script2).audio.empty(), "one tone sends nothing");
    }

    // Tones that are not finite or reach the Nyquist frequency, and a baud outside 10 to 300: nothing is
    // sent, and the shaping table is not sized from them.
    {
        const double inf = std::numeric_limits<double>::infinity();
        const double nan = std::numeric_limits<double>::quiet_NaN();
        struct Bad { double mark, space, baud; const char* name; };
        const Bad bad[] = {
            {inf, 2295, 45.45, "an infinite tone"},
            {nan, 2295, 45.45, "a NaN tone"},
            {2125, 12000, 45.45, "a tone at the Nyquist frequency"},
            {2125, 2295, 0.01, "a baud of 0.01"},
            {2125, 2295, 9.99, "a baud below 10"},
            {2125, 2295, 300.01, "a baud above 300"},
            {2125, 2295, inf, "an infinite baud"},
            {2125, 2295, nan, "a NaN baud"},
        };
        for (const Bad& b : bad) {
            FldigiRttyMod mod(24000.0);
            mod.configure(b.mark, b.space, b.baud, {});
            Script script{"E"};
            const Sent sent = transmit(mod, script);
            check(sent.audio.empty() && mod.ended(), std::string(b.name) + " sends nothing");
        }
        for (const double baud : {FldigiRttyMod::kMinBaud, FldigiRttyMod::kMaxBaud}) {
            FldigiRttyMod mod(24000.0);
            mod.configure(2125, 2295, baud, {});
            Script script{"E"};
            check(transmit(mod, script).echo == "E\r\n", "baud " + std::to_string(baud) + " sends");
        }
    }

    // A typed i is sent under a Turkish locale, where toupper() leaves it as it is. Skipped where the
    // system has no such locale.
    {
        const char* turkish[] = {"tr_TR.UTF-8", "tr_TR.utf8", "tr_TR"};
        const char* set = nullptr;
        for (const char* name : turkish) {
            if ((set = std::setlocale(LC_CTYPE, name))) break;
        }
        if (set) {
            FldigiRttyMod mod(24000.0);
            mod.configure(2125, 2295, 45.45, {});
            Script script{"didit i", 0};
            const std::string echo = transmit(mod, script).echo;
            check(echo == "DIDIT I\r\n", "Turkish locale: echo is \"" + visible(echo) + "\"");
            std::setlocale(LC_CTYPE, "C");
        } else {
            std::printf("no Turkish locale: the locale check is skipped\n");
        }
    }

    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
