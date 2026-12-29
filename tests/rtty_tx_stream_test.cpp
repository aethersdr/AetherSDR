// RttyTxStream, read the way GeneratedAudioTransmitter reads a live source, and the
// per-radio settings document. No radio, sound device or transmitter: frames are asked for
// directly and the "played" position is given by hand. Every text here is CONSTRUCTED.
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/RadioSettingsScope.h"
#include "core/RttyTxSettings.h"
#include "core/RttyTxStream.h"

#include <QCoreApplication>
#include <QJsonObject>
#include <QString>

#include <algorithm>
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

std::string visible(const QString& q)
{
    std::string out;
    for (QChar c : q) {
        if (c == QLatin1Char('\r')) out += "<CR>";
        else if (c == QLatin1Char('\n')) out += "<LF>";
        else out += c.toLatin1();
    }
    return out;
}

// 45.45 baud at 24 kHz: 528 frames a bit, 1.5 stop bits = 792, so 3960 a character.
constexpr int64_t kChar = 6 * 528 + 792;
constexpr int64_t kRunDown = 6 * 528;
constexpr int64_t kAll = std::numeric_limits<int64_t>::max();

bool beginDefault(RttyTxStream& s, int idleLimitMs = 60'000, double driveDbFs = -20.0)
{
    return s.begin(2125, 2295, 45.45, FldigiRttyMod::Settings{}, driveDbFs, idleLimitMs);
}

// Reads in 20 ms chunks (the transmitter's pace) until the stream ends or `maxFrames`.
int64_t readFor(RttyTxStream& s, int64_t maxFrames, std::vector<float>* audio = nullptr)
{
    int64_t total = 0;
    std::vector<float> buf(2 * 480);
    while (total < maxFrames) {
        const int want = int(std::min<int64_t>(480, maxFrames - total));
        const int got = s.readFrames(buf.data(), want);
        if (audio) audio->insert(audio->end(), buf.begin(), buf.begin() + 2 * got);
        total += got;
        if (got < want) break;
    }
    return total;
}
} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("rtty_tx_stream_test"));
    QCoreApplication app(argc, argv);

    // Type-ahead goes out in order; Stop adds CR LF and ends; nothing echoes before it is played.
    {
        RttyTxStream s;
        s.append(QStringLiteral("RYRY"));
        check(beginDefault(s), "begin with valid tones");
        s.requestEnd();
        const int64_t frames = readFor(s, kAll);
        // 2 LTRS + 4 characters + CR + LF + run-down
        check(frames == 8 * kChar + kRunDown, "length " + std::to_string(frames));
        check(s.markPlayed(0).isEmpty(), "nothing echoes at frame 0");
        const QString echo = s.markPlayed(kAll);
        check(echo == QStringLiteral("RYRY\r\n"), "echo \"" + visible(echo) + "\"");
        check(s.pending().isEmpty(), "the queue is empty after the over");
        check(s.atEnd() && !s.idleExpired(), "a Stop ends the stream and is not the idle limit");
        float out[2] = {1, 1};
        check(s.readFrames(out, 1) == 0, "an ended stream has nothing more to read");
    }

    // A character echoes on the frame its audio ends, not when it is made.
    {
        RttyTxStream s;
        s.append(QStringLiteral("RY"));
        beginDefault(s);
        s.requestEnd();
        readFor(s, kAll);
        check(s.markPlayed(3 * kChar - 1).isEmpty(), "R not echoed one frame early");
        check(s.markPlayed(3 * kChar) == QStringLiteral("R"), "R echoed when its audio has played");
        check(s.markPlayed(4 * kChar) == QStringLiteral("Y"), "then Y");
    }

    // Text typed while idling joins the over.
    {
        RttyTxStream s;
        beginDefault(s);
        readFor(s, 5 * kChar);
        s.append(QStringLiteral("AB"));
        s.requestEnd();
        readFor(s, kAll);
        const QString echo = s.markPlayed(kAll);
        check(echo == QStringLiteral("AB\r\n"), "typed during the over: \"" + visible(echo) + "\"");
    }

    // Enter goes out as CR LF, as fldigi's get_tx_char sends it.
    {
        RttyTxStream s;
        s.append(QStringLiteral("A\nB"));
        beginDefault(s);
        s.requestEnd();
        readFor(s, kAll);
        const QString echo = s.markPlayed(kAll);
        check(echo == QStringLiteral("A\r\nB\r\n"), "newline: \"" + visible(echo) + "\"");
    }

    // What has no Baudot code is skipped without stopping the text after it.
    {
        RttyTxStream s;
        s.append(QStringLiteral("A") + QChar(0x00E9) + QStringLiteral("B"));
        beginDefault(s);
        s.requestEnd();
        readFor(s, kAll);
        check(s.markPlayed(kAll) == QStringLiteral("AB\r\n"), "a character above 0x7F is skipped");
    }

    // Backspace reaches only text not yet taken.
    {
        RttyTxStream s;
        s.append(QStringLiteral("ABC"));
        check(s.removeLast() && s.pending() == QStringLiteral("AB"), "backspace before TX");
        beginDefault(s);
        readFor(s, 3 * kChar);   // the preamble is made and A is taken
        check(s.removeLast() && s.pending().isEmpty(), "backspace removes the untaken B");
        check(!s.removeLast(), "nothing left to remove: A is taken");
    }

    // Abort: what was taken but not played goes back to the front of the queue, unechoed.
    {
        RttyTxStream s;
        s.append(QStringLiteral("ABCDEFGH"));
        beginDefault(s);
        readFor(s, 7 * kChar);   // preamble + A..E made
        check(s.markPlayed(4 * kChar) == QStringLiteral("AB"), "A and B played");
        s.reclaimUnplayed();
        check(s.pending() == QStringLiteral("CDEFGH"),
              "after abort the queue is \"" + visible(s.pending()) + "\"");
        check(s.markPlayed(kAll).isEmpty(), "unplayed text is not echoed after an abort");
    }

    // Stopped with nothing to send before the first read: there is no over at all.
    {
        RttyTxStream s;
        beginDefault(s);
        check(!s.atEnd(), "TX with an empty box is an over: it idles");
        s.requestEnd();
        float out[2 * 480];
        check(s.atEnd() && s.readFrames(out, 480) == 0, "stopped before it began, it sends nothing");
        RttyTxStream typed;
        typed.append(QStringLiteral("R"));
        beginDefault(typed);
        typed.requestEnd();
        check(!typed.atEnd(), "stopped with text waiting, the text still goes out");
    }

    // Nothing to send for the idle limit is reported, and adds nothing to the audio: the owner unkeys.
    {
        RttyTxStream s;
        beginDefault(s, 1000);
        readFor(s, 24000 - kChar);
        check(!s.idleExpired(), "not before the limit");
        const int64_t frames = readFor(s, 3 * kChar);
        check(s.idleExpired() && !s.endRequested() && !s.atEnd() && frames == 3 * kChar,
              "after 1 s the limit is reported while the idle signal goes on");
        check(s.markPlayed(kAll).isEmpty(), "no CR LF is sent for it");
    }

    // Typing restarts the idle limit, also after it was reported.
    {
        RttyTxStream s;
        beginDefault(s, 1000);
        readFor(s, 19200);   // 0.8 s
        s.append(QStringLiteral("E"));
        readFor(s, 19200);
        check(!s.idleExpired(), "the limit counts from the last character");
        readFor(s, 24000);
        check(s.idleExpired(), "and runs out after it");
        s.append(QStringLiteral("E"));
        readFor(s, 2 * kChar);
        check(!s.idleExpired(), "a character sent takes the report back");
    }

    // Level and channels: the modulator's full scale at the level asked, the same on both channels.
    {
        RttyTxStream s;
        s.append(QStringLiteral("RYRYRY"));
        beginDefault(s, 60'000, -20.0);
        s.requestEnd();
        std::vector<float> audio;
        readFor(s, kAll, &audio);
        float peak = 0;
        bool same = true;
        for (size_t i = 0; i + 1 < audio.size(); i += 2) {
            peak = std::max(peak, std::fabs(audio[i]));
            same = same && audio[i] == audio[i + 1];
        }
        check(std::fabs(peak - 0.1f) < 0.002f, "peak at -20 dBFS is " + std::to_string(peak));
        check(same, "left and right carry the same audio");
    }

    // Tones that cannot be sent are refused before anything is asked for.
    {
        RttyTxStream s;
        check(!s.begin(2125, 2125, 45.45, FldigiRttyMod::Settings{}, -20.0, 60'000), "mark == space refused");
    }

    // Transmit follows REV: with it off, mark is the higher RF tone. In RTTY mode the radio sends lower
    // sideband, so the lower audio tone is the higher RF one. Read from the audio, one tone at a time.
    for (const bool reverse : {false, true}) {
        RttyTxStream s;
        const double mark = reverse ? 2295 : 2125;
        s.begin(mark, reverse ? 2125 : 2295, 45.45, FldigiRttyMod::Settings{}, -20.0, 60'000);
        std::vector<float> audio;
        readFor(s, 8 * kChar, &audio);   // LTRS idles: five data bits and the stop bits are mark, one start bit space
        const auto power = [&audio](double hz) {
            double re = 0, im = 0;
            for (size_t i = 0; i + 1 < audio.size(); i += 2) {
                const double phase = 2 * std::numbers::pi * hz * double(i / 2) / RttyTxStream::kSampleRate;
                re += audio[i] * std::cos(phase);
                im += audio[i] * std::sin(phase);
            }
            return re * re + im * im;
        };
        const double other = reverse ? 2125 : 2295;
        check(power(mark) > 4 * power(other),
              std::string("the idle rests on mark, ") + (reverse ? "REV on" : "REV off"));
    }

    // The settings document: defaults, limits, and no way to switch the idle limit off.
    {
        const RttyTxConfig d = RttyTxConfig::fromJson(QJsonObject{});
        check(d == RttyTxConfig{}, "an empty document reads as the defaults");
        check(d.modem.stopBits == 1 && d.modem.autoCrLfCount == 72 && d.modem.preambleLtrs == 2
                  && d.modem.shaped && d.modem.unshiftOnSpace && !d.modem.crCrLf && d.idleLimitS == 30
                  && d.driveDbFs == RttyTxConfig::kDefaultDriveDbFs,
              "the modem defaults are fldigi's, the idle limit is 30 s");
        const RttyTxConfig c = RttyTxConfig::fromJson(QJsonObject{
            {"autoCrLfCount", 200}, {"preambleLtrs", -3}, {"driveDbFs", 5}, {"stopBits", 7},
            {"softStartMs", 9000}, {"shaped", "yes"}});
        check(c.modem.autoCrLfCount == 80 && c.modem.preambleLtrs == 0 && c.driveDbFs == 0
                  && c.modem.stopBits == 2 && c.modem.softStartMs == 500,
              "out-of-range values read as the nearest limit");
        check(c.modem.shaped, "a field of the wrong type reads as its default");
        const QJsonValue wanted[] = {0, -1, 4, 181, 1e12, "off", QJsonValue::Null, false};
        for (const QJsonValue& v : wanted) {
            const int s = RttyTxConfig::fromJson(QJsonObject{{"idleLimitS", v}}).idleLimitS;
            check(s >= 5 && s <= 180, "the idle limit stays within 5 to 180 s, got " + std::to_string(s));
        }
        RttyTxConfig never;
        never.idleLimitS = 0;
        check(never.clamped().idleLimitS == 5, "nor can it be set to never");
        RttyTxConfig e;
        e.modem.ita2Figures = true;
        e.modem.crCrLf = true;
        e.driveDbFs = -27;
        e.idleLimitS = 90;
        check(RttyTxConfig::fromJson(e.toJson()) == e, "toJson then fromJson keeps every field");
    }

    // Stored per radio, only once the radio is known, and never over a newer document.
    {
        AppSettings::instance().load();
        const RadioSettingsScope first(QStringLiteral("flex"), QStringLiteral("radio-one"));
        const RadioSettingsScope second(QStringLiteral("flex"), QStringLiteral("radio-two"));
        RttyTxConfig e;
        e.driveDbFs = -9;
        e.idleLimitS = 60;
        check(e.save(first) && RttyTxConfig::load(first) == e, "saved and read back for its radio");
        check(RttyTxConfig::load(second) == RttyTxConfig{}, "another radio keeps the defaults");
        check(!e.save(RadioSettingsScope(QStringLiteral("flex"), QString())), "nothing is stored without a radio");
        QJsonObject newer = e.toJson();
        newer.insert(QStringLiteral("addedLater"), 1);
        (void)second.setFeature(QStringLiteral("RttyTransmit"), RttyTxConfig::kSchemaVersion + 1, newer);
        check(!e.save(second) && RttyTxConfig::load(second) == RttyTxConfig{},
              "a newer version's document is neither read nor overwritten");
        int version = 0;
        check(second.featureExact(QStringLiteral("RttyTransmit"), &version).contains(QStringLiteral("addedLater"))
                  && version == RttyTxConfig::kSchemaVersion + 1, "and it is still there");
    }

    std::printf("%d of %d checks passed\n", checks - failures, checks);
    return failures == 0 ? 0 : 1;
}
