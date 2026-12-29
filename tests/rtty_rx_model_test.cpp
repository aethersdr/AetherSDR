// RttyRxModel (#7680): the RTTY pane's receive-decoder selection. Socket-free: PCM is
// injected through PcmProducer -> DecoderPcmAdapter, as in rtty_decoder_pcm_test.

#include "core/DecoderPcmAdapter.h"
#include "core/FldigiRttyDemod.h"
#include "models/RttyRxModel.h"

#include <QCoreApplication>
#include <QVariantMap>
#include <QElapsedTimer>
#include <QThread>

#include <cmath>
#include <cstdio>
#include <functional>
#include <numbers>
#include <random>

using namespace AetherSDR;

namespace {

int failures = 0;

void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok) { ++failures; }
}

bool pumpUntil(const std::function<bool()>& done)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (!done() && elapsed.elapsed() < 3000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    return done();
}

// CONSTRUCTED tones: 45.45-baud ITA2 in RTTY-mode audio (space above mark), 24 kHz mono.
// `swapped` keys the same text with the two tones exchanged; a level of 0 leaves that tone out.
QVector<float> rtty(const QVector<int>& codes, bool swapped, double tailSeconds = 0.35,
                    int markHz = 2125, int spaceHz = 2295, double markLevel = 0.5,
                    double spaceLevel = 0.5)
{
    QVector<float> samples;
    double phase = 0;
    auto append = [&](bool mark, double seconds) {
        const int count = static_cast<int>(std::lround(24000 * seconds));
        const double step = 2.0 * std::numbers::pi * ((mark != swapped) ? markHz : spaceHz) / 24000;
        for (int i = 0; i < count; ++i) {
            samples.append(static_cast<float>((mark ? markLevel : spaceLevel) * std::sin(phase)));
            phase = std::fmod(phase + step, 2.0 * std::numbers::pi);
        }
    };
    append(true, 0.25);
    constexpr double bitSeconds = 1.0 / 45.45;
    for (int code : codes) {
        append(false, bitSeconds);
        for (int bit = 0; bit < 5; ++bit) { append((code & (1 << bit)) != 0, bitSeconds); }
        append(true, 1.5 * bitSeconds);
    }
    append(true, tailSeconds);
    return samples;
}

// A carrier already on at the start: fldigi's filters filling up can print one character
// (see rtty_decoder_pcm_test).
bool copiedAfterStart(const QString& text, const QString& expected)
{
    return text.endsWith(expected) && text.size() <= expected.size() + 1;
}

}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    QStringList catalog{QStringLiteral("aethersdr"), QStringLiteral("fldigi")};
#ifdef HAVE_ONNX
    catalog.append(QStringLiteral("deeprtty"));
#endif
    check(RttyRxModel::availableBackends() == catalog,
          "the catalog lists the in-tree decoder first, then fldigi, then DeepRTTY where ONNX Runtime is built in");
    check(RttyRxModel::hasSnr(QStringLiteral("aethersdr")) && RttyRxModel::hasSnr(QStringLiteral("fldigi"))
              && !RttyRxModel::hasSnr(QStringLiteral("deeprtty")),
          "only DeepRTTY has no SNR figure");

    RttyRxModel model;
    check(model.backendKey() == QStringLiteral("aethersdr"), "the in-tree decoder is named the default");
    {
        // The decoder itself, not only its name: space at 3925 Hz is above what fldigi's 8 kHz
        // audio carries, so only the in-tree decoder copies it.
        RttyRxModel fresh;
        fresh.setShiftHz(1800);
        QString text;
        QObject::connect(&fresh, &RttyRxModel::textDecoded, &app,
                         [&](const QString& t, float) { text += t; });
        DecoderPcmAdapter freshAdapter;
        freshAdapter.selectRoute(DecoderPcmAdapter::RouteLane::NativeSlice, 2);
        PcmProducer freshProducer;
        freshProducer.start(PcmPurpose::Slice, 2, {24000, PcmLayout::Mono});
        fresh.start();
        const QVector<float> wide = rtty({31, 10, 21, 10, 21}, false, 0.35, 2125, 3925);
        for (qsizetype off = 0; off < wide.size(); off += 1000) {
            const std::optional<PcmFrame> frame = freshProducer.produce(wide.mid(off, 1000));
            const std::optional<DecoderPcmBlock> block = frame ? freshAdapter.accept(*frame) : std::nullopt;
            if (block) { fresh.feedPcmBlock(*block); }
        }
        pumpUntil([&] { return text.size() >= 4; });
        fresh.stop();
        check(text == QStringLiteral("RYRY"), "a new model runs the in-tree decoder: it copies a 1800 Hz shift");
    }
    check(!model.selectBackend(QStringLiteral("nope")) && model.backendKey() == QStringLiteral("aethersdr"),
          "an unknown key changes nothing");

    model.start();
    check(model.isRunning(), "the selected decoder runs");
    check(model.selectBackend(QStringLiteral("fldigi")) && model.backendKey() == QStringLiteral("fldigi")
              && !model.isRunning(),
          "selecting another decoder stops the running one; the caller starts the next");
    model.start();
    check(model.isRunning(), "the newly selected decoder starts");

    // REV set while fldigi is selected must reach the in-tree decoder selected after it:
    // a station sending the tones the other way round then copies.
    model.setReversePolarity(true);
    check(model.selectBackend(QStringLiteral("aethersdr")) && !model.isRunning(),
          "selecting back stops fldigi");
    QString decoded;
    QObject::connect(&model, &RttyRxModel::textDecoded, &app,
                     [&](const QString& text, float) { decoded += text; });
    DecoderPcmAdapter adapter;
    adapter.selectRoute(DecoderPcmAdapter::RouteLane::NativeSlice, 3);
    PcmProducer producer;
    producer.start(PcmPurpose::Slice, 3, {24000, PcmLayout::Mono});
    model.start();
    const QVector<float> samples = rtty({31, 10, 21, 10, 21}, true);
    for (qsizetype off = 0; off < samples.size(); off += 1000) {
        const std::optional<PcmFrame> frame = producer.produce(samples.mid(off, 1000));
        const std::optional<DecoderPcmBlock> block = frame ? adapter.accept(*frame) : std::nullopt;
        if (block) { model.feedPcmBlock(*block); }
    }
    pumpUntil([&] { return decoded.size() >= 4; });
    model.stop();
    check(decoded == QStringLiteral("RYRY"),
          "REV set before a selection reaches the selected decoder: the reversed station copies");

    int stream = 10;
    const auto copy = [&](const QVariantMap& options, int markHz, int shiftHz,
                          const QVector<int>& codes = {31, 10, 21, 10, 21}, const QString& expected = QStringLiteral("RYRY"),
                          bool repeatTones = false, bool reversed = false,
                          double markLevel = 0.5, double spaceLevel = 0.5) {
        RttyRxModel fldigi;
        if (!options.isEmpty()) { fldigi.setBackendOptions(QStringLiteral("fldigi"), options); }
        fldigi.setMarkFreqHz(markHz);
        fldigi.setShiftHz(shiftHz);
        fldigi.setReversePolarity(reversed);
        fldigi.selectBackend(QStringLiteral("fldigi"));
        QString text;
        QObject::connect(&fldigi, &RttyRxModel::textDecoded, &app,
                         [&](const QString& t, float) { text += t; });
        DecoderPcmAdapter fldigiAdapter;
        fldigiAdapter.selectRoute(DecoderPcmAdapter::RouteLane::NativeSlice, ++stream);
        PcmProducer fldigiProducer;
        fldigiProducer.start(PcmPurpose::Slice, stream, {24000, PcmLayout::Mono});
        fldigi.start();
        // 1 s of tail: fldigi's path (resampler, 512-sample blocks, filter passes) holds back more.
        const QVector<float> input = rtty(codes, reversed, 1.0, markHz, markHz + shiftHz,
                                          markLevel, spaceLevel);
        for (qsizetype off = 0; off < input.size(); off += 1000) {
            const std::optional<PcmFrame> frame = fldigiProducer.produce(input.mid(off, 1000));
            const std::optional<DecoderPcmBlock> block = frame ? fldigiAdapter.accept(*frame) : std::nullopt;
            if (block) { fldigi.feedPcmBlock(*block); }
            if (repeatTones && off == input.size() / 2000 * 1000) {
                // Wait until the worker is mid-signal, then hand it the values it already has.
                pumpUntil([&] { return text.size() >= 2; });
                fldigi.setMarkFreqHz(markHz);
                fldigi.setShiftHz(shiftHz);
                fldigi.setBaudRate(45.45f);
                fldigi.setReversePolarity(false);
            }
        }
        pumpUntil([&] { return text.contains(expected, Qt::CaseInsensitive); });
        fldigi.stop();
        return text;
    };
    check(copiedAfterStart(copy({{QStringLiteral("lowercase"), true}}, 2125, 170), QStringLiteral("ryry")),
          "fldigi: its settings, set before the selection, reach it");
    check(copiedAfterStart(copy({}, 2125, 170, {27, 17}, QStringLiteral("\"")), QStringLiteral("\""))
              && copiedAfterStart(
                  copy({{QStringLiteral("ita2Figures"), true}}, 2125, 170, {27, 17}, QStringLiteral("+")),
                  QStringLiteral("+")),
          "fldigi: US-TTY figures by default, ITA2 when set");
    check(copiedAfterStart(copy({}, 2125, 170, QVector<int>(12, 10), QString(12, QLatin1Char('R')), true),
                           QString(12, QLatin1Char('R'))),
          "fldigi: setting unchanged tones does not restart it mid-signal");
    check(copy({}, 2210, 850).endsWith(QStringLiteral("RYRY")),
          "fldigi: a tone above 3000 Hz is decoded where the slice puts it");
    // One tone gone: the setting named after the other one copies, on whichever audio tone REV
    // puts it. Squelch is off, because its metric needs both tones; the first letters may be lost while
    // the filters fill.
    for (const bool reversed : {false, true}) {
        const auto copies = [&](int selective, double markLevel, double spaceLevel) {
            return copy({{QStringLiteral("selective"), selective}, {QStringLiteral("squelch"), false}}, 2125, 170,
                        {31, 10, 21, 10, 21, 10, 21, 10, 21}, QStringLiteral("RYRYRY"), false, reversed,
                        markLevel, spaceLevel)
                .contains(QStringLiteral("RYRYRY"));
        };
        check(copies(1, 0.5, 0.0), reversed ? "fldigi: Mark only copies a station with only its mark tone, REV on"
                                            : "fldigi: Mark only copies a station with only its mark tone, REV off");
        check(copies(2, 0.0, 0.5), reversed ? "fldigi: Space only copies a station with only its space tone, REV on"
                                            : "fldigi: Space only copies a station with only its space tone, REV off");
    }

    // Squelch, on by default, holds back letters while fldigi's signal metric is under its level.
    // Noise sits near a metric of 2 and peaks past the default 5 now and then, mostly while the
    // averages settle. The noise is built from mt19937's exact output (a sum of four uniforms), so
    // the counts are the same with every standard library.
    {
        const auto lettersFromNoise = [](bool squelch, double level) {
            FldigiRttyDemod demod;
            FldigiRttyDemod::Settings settings;
            settings.squelch = squelch;
            settings.squelchLevel = level;
            int letters = 0;
            demod.character = [&](char, float) { ++letters; };
            demod.configure(2295, 2125, 45.45, settings);
            std::mt19937 rng(7680);
            std::vector<float> block(800);
            for (int i = 0; i < 100; ++i) {   // 10 s at 8 kHz
                for (float& sample : block) {
                    double sum = 0.0;
                    for (int k = 0; k < 4; ++k) { sum += rng() / 4294967296.0; }
                    sample = static_cast<float>(0.2 * (sum - 2.0));
                }
                demod.process(block.data(), static_cast<int>(block.size()));
            }
            return letters;
        };
        const FldigiRttyDemod::Settings defaults;
        const int open = lettersFromNoise(false, defaults.squelchLevel);
        const int squelched = lettersFromNoise(true, defaults.squelchLevel);
        const int shut = lettersFromNoise(true, 50.0);
        std::printf("       noise: %d letters with squelch off, %d at level %.1f, %d at 50\n", open,
                    squelched, defaults.squelchLevel, shut);
        check(open >= 15, "fldigi: with squelch off, noise prints letters");
        check(defaults.squelch && squelched * 3 < open,
              "fldigi: squelch is on by default, and at its default level holds back most of the noise");
        check(shut == 0, "fldigi: squelch at level 50 prints nothing from noise");
    }

    // AFC follows a station 12 Hz off tune, and switching it off returns the filters to Mark.
    {
        RttyRxModel tracking;
        tracking.selectBackend(QStringLiteral("fldigi"));
        float offset = 0.0f;
        int readings = 0;
        QObject::connect(&tracking, &RttyRxModel::statsUpdated, &app, [&](float, float, bool) { ++readings; });
        QObject::connect(&tracking, &RttyRxModel::offsetChanged, &app, [&](float hz) { offset = hz; });
        DecoderPcmAdapter trackingAdapter;
        trackingAdapter.selectRoute(DecoderPcmAdapter::RouteLane::NativeSlice, 30);
        PcmProducer trackingProducer;
        trackingProducer.start(PcmPurpose::Slice, 30, {24000, PcmLayout::Mono});
        const auto feed = [&](const QVector<float>& input) {   // under the decoder's 4 s buffer
            for (qsizetype off = 0; off < input.size(); off += 1000) {
                const std::optional<PcmFrame> frame = trackingProducer.produce(input.mid(off, 1000));
                const std::optional<DecoderPcmBlock> block = frame ? trackingAdapter.accept(*frame) : std::nullopt;
                if (block) { tracking.feedPcmBlock(*block); }
            }
        };
        const QVector<float> station = rtty(QVector<int>(16, 10), false, 0.3, 2137, 2307);
        // Let the worker empty its input: it sends a reading every half second it decodes.
        const auto drain = [&] {
            for (int before = -1; before != readings;) {
                before = readings;
                QElapsedTimer quiet;
                quiet.start();
                while (quiet.elapsed() < 200) {
                    QCoreApplication::processEvents();
                    QThread::msleep(1);
                }
            }
        };
        const QVector<float> silence(48000, 0.0f);   // no signal: AFC cannot move
        tracking.start();
        feed(station);
        pumpUntil([&] { return offset > 6.0f; });
        check(offset > 6.0f, "fldigi: AFC moves toward a station 12 Hz off tune");
        drain();
        tracking.setMarkFreqHz(2210);
        feed(silence);
        pumpUntil([&] { return offset == 0.0f; });
        check(offset == 0.0f, "fldigi: a new Mark clears the reported AFC offset");
        drain();
        tracking.setMarkFreqHz(2125);
        feed(station);
        pumpUntil([&] { return offset > 6.0f; });
        check(offset > 6.0f, "fldigi: AFC moves again after the Mark is set back");
        drain();
        tracking.setBackendOptions(QStringLiteral("fldigi"), {{QStringLiteral("afc"), false}});
        feed(silence);
        pumpUntil([&] { return offset == 0.0f; });
        check(offset == 0.0f, "fldigi: switching AFC off returns the filters to Mark");
        tracking.stop();
    }

    std::printf("%s (%d failures)\n", failures ? "FAIL" : "OK", failures);
    return failures ? 1 : 0;
}
