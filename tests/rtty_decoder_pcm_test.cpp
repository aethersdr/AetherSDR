// Fixed decoder-domain and history tests through the actual worker. Generated
// mark/space PCM is fed directly; no peer, sound device, radio or TX path.
#include "core/DecoderPcmAdapter.h"
#include "core/RttyDecoder.h"
#include "core/backends/sim/NoiseMixer.h"
#include "models/RttyRxModel.h"
#ifdef HAVE_ONNX
#include "models/DeepRttyRxBackend.h"
#endif

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QCryptographicHash>
#include <QFile>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <numbers>
#include <utility>
#include <vector>

using namespace AetherSDR;

namespace {
int failures = 0;
int checks = 0;
void check(bool value, const char* message)
{
    ++checks;
    if (!value) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", message);
    }
}
// CONSTRUCTED signal in the RTTY-mode audio layout MEASURED on a FLEX-8400: 2125 Hz at
// the dial and 2295 Hz for the lower RF tone (#7408, 40 m recordings of 2026-11-20).
QVector<float> signal(int rate, PcmLayout layout, const QVector<int>& codes,
                      bool startDuringSpace = false, int markHz = 2125, int spaceHz = 2295,
                      double tailSeconds = 0.35)
{
    QVector<float> samples;
    double phase = 0;
    const int channels = layout == PcmLayout::Mono ? 1 : 2;
    auto append = [&](bool mark, double seconds) {
        const int count = static_cast<int>(std::lround(rate * seconds));
        const double step = 2.0 * std::numbers::pi * (mark ? markHz : spaceHz) / rate;
        for (int i = 0; i < count; ++i) {
            const float sample = static_cast<float>(0.5 * std::sin(phase));
            phase = std::fmod(phase + step, 2.0 * std::numbers::pi);
            samples.append(sample);
            if (channels == 2) {
                samples.append(sample * 0.5f);
            }
        }
    };
    // Source selection can occur in the middle of a space. Let both filters
    // settle before idle mark; a cold mark-only preamble can accidentally decode
    // a LTRS shift, concealing a missing explicit FIGS-history reset.
    if (startDuringSpace) {
        append(false, 0.25);
    }
    append(true, 0.25);
    constexpr double bitSeconds = 1.0 / 45.45;
    for (int code : codes) {
        append(false, bitSeconds);
        for (int bit = 0; bit < 5; ++bit) {
            append((code & (1 << bit)) != 0, bitSeconds);
        }
        append(true, 1.5 * bitSeconds);
    }
    append(true, tailSeconds);
    return samples;
}

// Like signal(), with the other tone mixed into every bit at `other` times the read tone's
// amplitude: each character then scores by how much of the other tone is heard.
QVector<float> blendedSignal(const QVector<std::pair<int, double>>& codes)
{
    constexpr int rate = 24000;
    QVector<float> samples;
    double markPhase = 0;
    double spacePhase = 0;
    auto append = [&](bool mark, double other, double seconds) {
        const int count = static_cast<int>(std::lround(rate * seconds));
        const double markStep = 2.0 * std::numbers::pi * 2125 / rate;
        const double spaceStep = 2.0 * std::numbers::pi * 2295 / rate;
        for (int i = 0; i < count; ++i) {
            const double m = std::sin(markPhase);
            const double sp = std::sin(spacePhase);
            samples.append(static_cast<float>(0.25 * (mark ? m + other * sp : sp + other * m)));
            markPhase = std::fmod(markPhase + markStep, 2.0 * std::numbers::pi);
            spacePhase = std::fmod(spacePhase + spaceStep, 2.0 * std::numbers::pi);
        }
    };
    // Space, then idle mark, as signal(..., startDuringSpace): from a cold start on mark
    // alone the filters can frame a LTRS, which would count toward the average.
    append(false, 0.0, 0.25);
    append(true, 0.0, 0.25);
    constexpr double bitSeconds = 1.0 / 45.45;
    for (const auto& [code, other] : codes) {
        append(false, other, bitSeconds);
        for (int bit = 0; bit < 5; ++bit) {
            append((code & (1 << bit)) != 0, other, bitSeconds);
        }
        append(true, other, 1.5 * bitSeconds);
    }
    append(true, 0.0, 0.35);
    return samples;
}

template <typename Decoder>
void feed(Decoder& decoder, DecoderPcmAdapter& adapter, PcmProducer& producer,
          const QVector<float>& samples, int channels)
{
    int offset = 0;
    constexpr int chunks[] = {1, 17, 255, 11, 1024, 513};
    int chunk = 0;
    while (offset < samples.size()) {
        const int frames = std::min(chunks[chunk++ % 6],
                                    static_cast<int>((samples.size() - offset) / channels));
        const std::optional<PcmFrame> frame = producer.produce(samples.mid(offset, frames * channels));
        const std::optional<DecoderPcmBlock> block = adapter.accept(*frame);
        if (block) {
            decoder.feedPcmBlock(*block);
        }
        offset += frames * channels;
    }
}

bool pumpUntil(const std::function<bool()>& done)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (!done() && elapsed.elapsed() < 3000) {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QThread::msleep(2);
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    return done();
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    // `rtty_decoder_pcm_test <backend>` runs the demo cases alone, through that receive decoder.
    const QString backend = argc > 1 ? QString::fromLatin1(argv[1]) : QStringLiteral("aethersdr");
    const bool demoOnly = argc > 1;
    if (!RttyRxModel::availableBackends().contains(backend)) {
        std::fprintf(stderr, "no receive decoder named %s\n", qPrintable(backend));
        return 1;
    }
    const bool deep = backend == QLatin1String("deeprtty");
#ifdef HAVE_ONNX
    // The backend downloads a missing or different model, so the test runs only with the pinned
    // one in place: AETHER_DEEPRTTY_MODEL_DIR names the folder that holds it.
    if (deep) {
        QFile model(DeepRttyRxBackend::modelPath());
        QCryptographicHash hash(QCryptographicHash::Sha256);
        if (!model.open(QIODevice::ReadOnly) || !hash.addData(&model)
            || hash.result().toHex() != DeepRttyRxBackend::modelSha256()) {
            std::fprintf(stderr, "SKIP: %s is not the pinned DeepRTTY model\n", qPrintable(model.fileName()));
            return 77;
        }
    }
#endif

    for (int rate : demoOnly ? std::vector<int>{} : std::vector<int>{24000, 48000}) {
        for (PcmLayout layout : {PcmLayout::Mono, PcmLayout::Stereo}) {
            RttyDecoder decoder;
            QString decoded;
            QObject::connect(&decoder, &RttyDecoder::textDecoded, &app,
                             [&](const QString& text, float) { decoded += text; });
            DecoderPcmAdapter adapter;
            adapter.selectRoute(DecoderPcmAdapter::RouteLane::NativeSlice, 7);
            PcmProducer producer;
            producer.start(PcmPurpose::Slice, 7, {rate, layout});
            decoder.start();
            feed(decoder, adapter, producer, signal(rate, layout, {31, 10, 21}),
                 layout == PcmLayout::Mono ? 1 : 2);
            pumpUntil([&] { return decoded.size() >= 2; });
            check(decoded == QStringLiteral("RY"),
                  "actual RTTY worker decodes RY at fixed24 for every producer rate/layout");
            decoder.stop();
        }
    }

    // The demo radio's RTTY stations (#7420) through the real decoder. NoiseMixer
    // keys them; the tone pitches are what SimSignalSource sets in RTTY mode with
    // the dial on the upper tone (2125 Hz; the tone 170 Hz below it at 2295 Hz),
    // or on the lower tone (2125 Hz; the upper one then at 1955 Hz). Every receive
    // decoder the pane offers (#7680) passes the same cases, each as its own CTest entry.
    {
        const auto check = [&](bool value, const char* message) {
            ::check(value, qPrintable(QStringLiteral("[%1] %2").arg(backend, QLatin1String(message))));
        };
        // fldigi's path holds back part of its last half second (resampler, 512-sample blocks,
        // the filters' first pass), so its runs are fed one more.
        const bool inTree = backend == QLatin1String("aethersdr");
        const int tailBlocks = inTree ? 0 : 1;
        // White noise the decoder still copies through, and white noise it does not: fldigi
        // still copies this station at the in-tree decoder's -3 dB, and DeepRTTY at fldigi's 1 dB
        // (measured here: every letter to 1 dB, 18 stray ones at 9 dB).
        const double noisyDb = inTree ? -10.0 : deep ? 0.0 : -6.0;
        const double confidenceDrop = deep ? 0.02 : 0.05;   // DeepRTTY stays surer of noisy letters
        const double buriedDb = inTree ? -3.0 : deep ? 9.0 : 1.0;
        // A carrier already on at the start: fldigi's filters filling up can print one character.
        const int startChars = inTree ? 0 : 1;
        // DeepRTTY's text and LOCKED come up to 2.5 s late, so its runs end with 3 s of silence.
        const double lateSeconds = deep ? 3.0 : 0.0;
        struct DemoRun {
            bool copied = false;
            int chars = 0;
            int green = 0;          // characters scored above 0.85
            float minConf = 1.0f;
            double sumConf = 0.0;
            int readings = 0;       // every statsUpdated, the two neutral ones at the start included
            int ticks = 0;          // statistics after the first character
            int lockedTicks = 0;
            bool everLocked = false;
            bool lastLocked = false;
            float lastLevel = 0.0f;
            float minLevel = 1.0f;
            float maxLevel = 0.0f;
            std::vector<std::pair<bool, float>> series;   // every reading: LOCKED, level
        };
        bool allProcessed = true;
        // The demo's rows mixed for `seconds`, and silence; both in whole 0.5 s blocks here.
        auto mix = [&](std::vector<NoiseMixer::Channel> channels, double upperHz, double lowerHz, double seconds,
                       double whiteDb = 0.0) {
            NoiseMixer mixer;
            for (NoiseMixer::Channel channel : channels) {
                mixer.setEnabled(channel, true);
            }
            mixer.setLevelDb(NoiseMixer::Channel::White, whiteDb);
            mixer.setKnob(NoiseMixer::Channel::Birdie, QStringLiteral("hz"), upperHz);
            mixer.setRttyTones(upperHz, lowerHz, 0.0, -170.0);
            const auto samples = static_cast<qsizetype>(seconds * 24000);
            QVector<float> pcm;
            while (pcm.size() < samples) {
                pcm += mixer.mixFrame();
            }
            pcm.resize(samples);
            return pcm;
        };
        auto silence = [](double seconds) { return QVector<float>(static_cast<qsizetype>(seconds * 24000), 0.0f); };
        auto decode = [&](const QVector<float>& input, bool rev) {
            const QVector<float> pcm = input + silence(lateSeconds);
            RttyRxModel demo;
            demo.selectBackend(backend);
            QString text;
            DemoRun result;
            const int blocks = static_cast<int>(pcm.size() / 12000);
            // Nothing after the run's last reading counts: the block fed to flush the decoder
            // cuts the signal off inside a character.
            const auto over = [&] { return result.readings >= 2 + blocks; };
            QObject::connect(&demo, &RttyRxModel::textDecoded, &app, [&](const QString& t, float conf) {
                if (over()) { return; }
                text += t;
                ++result.chars;
                result.green += conf > 0.85f ? 1 : 0;
                result.minConf = std::min(result.minConf, conf);
                result.sumConf += conf;
            });
            QObject::connect(&demo, &RttyRxModel::statsUpdated, &app, [&](float level, float, bool locked) {
                if (over()) { return; }
                ++result.readings;
                result.series.emplace_back(locked, level);
                if (result.chars > 0) {
                    ++result.ticks;
                    result.lockedTicks += locked ? 1 : 0;
                }
                result.everLocked |= locked;
                result.lastLocked = locked;
                result.lastLevel = level;
                result.minLevel = std::min(result.minLevel, level);
                result.maxLevel = std::max(result.maxLevel, level);
            });
            DecoderPcmAdapter demoAdapter;
            demoAdapter.selectRoute(DecoderPcmAdapter::RouteLane::NativeSlice, 8);
            PcmProducer demoProducer;
            demoProducer.start(PcmPurpose::Slice, 8, {24000, PcmLayout::Mono});
            demo.setReversePolarity(rev);
            demo.start();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
            // The model check and load run on timers; "Listening" is the first state after them.
            if (deep) {
                QElapsedTimer loading;
                loading.start();
                while (!demo.status().startsWith(QStringLiteral("Listening")) && loading.elapsed() < 20000) {
                    QCoreApplication::processEvents();
                    QThread::msleep(2);
                }
            }
            // Paced by the decoder's own readings: a neutral one from start() (delivered just
            // above), another when the first block arrives (a new source), then one per 12000
            // samples processed, and every run is a whole number of those. Half a second at a
            // time, at most 2.5 s ahead: the typed input ring holds 4 s and a source that outruns
            // it is treated as a discontinuity (reset). The run ends when every sample is processed.
            bool paced = true;
            for (int block = 0; block < blocks && paced; ++block) {
                paced = pumpUntil([&] { return block - (result.readings - 2) <= 4; });
                feed(demo, demoAdapter, demoProducer, pcm.mid(block * 12000, 12000), 1);
            }
            if (tailBlocks > 0) { feed(demo, demoAdapter, demoProducer, silence(0.5 * tailBlocks), 1); }
            paced = paced && pumpUntil([&] { return result.readings >= 2 + blocks; });
            demo.stop();
            allProcessed = allProcessed && paced && result.readings == 2 + blocks;
            result.copied = text.contains(QStringLiteral("DE DEMO DEMO K"));
            return result;
        };
        // ~14 s: two passes of the station's text.
        auto run = [&](std::vector<NoiseMixer::Channel> channels, double upperHz, double lowerHz, bool rev,
                       double whiteDb = 0.0, double silenceAfterSeconds = 0.0,
                       double silenceBeforeSeconds = 0.0) {
            return decode(silence(silenceBeforeSeconds) + mix(channels, upperHz, lowerHz, 14.0, whiteDb)
                              + silence(silenceAfterSeconds), rev);
        };
        // LOCKED at any reading that ends after `seconds` of input (readings 0 and 1 are the
        // neutral ones; reading k ends at (k - 1) * 0.5 s).
        auto lockedAfter = [](const DemoRun& r, double seconds) {
            for (size_t k = 2; k < r.series.size(); ++k) {
                if ((k - 1) * 0.5 > seconds && r.series[k].first) {
                    return true;
                }
            }
            return false;
        };
        auto copies = [&](NoiseMixer::Channel channel, double upperHz, double lowerHz, bool rev) {
            return run({channel}, upperHz, lowerHz, rev).copied;
        };
        // The dial stays on the upper tone throughout: REV alone selects the station's polarity (#7408).
        check(copies(NoiseMixer::Channel::Rtty, 2125, 2295, false),
              "demo RTTY normal, dial on its upper tone: copies with REV off");
        check(!copies(NoiseMixer::Channel::Rtty, 2125, 2295, true),
              "demo RTTY normal, dial on its upper tone: no copy with REV on");
        check(copies(NoiseMixer::Channel::RttyReversed, 2125, 2295, true),
              "demo RTTY reversed, dial on its upper tone: copies with REV on");
        check(!copies(NoiseMixer::Channel::RttyReversed, 2125, 2295, false),
              "demo RTTY reversed, dial on its upper tone: no copy with REV off");

        // #7422: the pane's indicators on the same stations.
        const DemoRun clean = run({NoiseMixer::Channel::Rtty}, 2125, 2295, false);
        check(clean.copied && clean.minConf > 0.85f,
              "clean demo station: every character is green (confidence above 0.85)");
        check(clean.ticks > 0 && clean.lockedTicks == clean.ticks,
              "clean demo station: LOCKED at every reading after the first character");
        check(clean.maxLevel > 0.9f, "clean demo station: the level bar is nearly full");
        // The demo's own seeded white noise against the station at its default -16 dB.
        const DemoRun noisy = run({NoiseMixer::Channel::Rtty, NoiseMixer::Channel::White}, 2125, 2295, false, noisyDb);
        check(noisy.copied && noisy.sumConf / noisy.chars < clean.sumConf / clean.chars - confidenceDrop,
              "demo station in white noise the decoder can take: still copies, the average confidence falls");
        if (backend == QLatin1String("fldigi")) {
            // fldigi's letters are scored in the middle of each bit. Measured here: 61 of 62 green
            // (the other is a stray one at the start); over the 0.4 bit before the reading point, 53.
            const DemoRun light = run({NoiseMixer::Channel::Rtty, NoiseMixer::Channel::White}, 2125, 2295, false, -8.0);
            check(light.copied && light.chars - light.green <= 3,
                  "demo station in light white noise: still copies, and all but a few characters are green");
            // Wrong REV keys gibberish cleanly. Measured here: LOCKED at 0 of 25 readings; 13 with
            // LOCKED taken from the letters' centered window.
            const DemoRun wrongRev = run({NoiseMixer::Channel::RttyReversed, NoiseMixer::Channel::White}, 2125, 2295, false, -6.0);
            check(!wrongRev.copied && wrongRev.ticks > 0 && wrongRev.lockedTicks <= 3,
                  "demo RTTY reversed in white noise, REV off: gibberish, and LOCKED almost never");
        }
        if (deep) {
            // A restart costs a whole window of text: the values the pane repeats on every refresh
            // and the unshift setting must not cause one, a new Mark must.
            RttyRxModel running;
            running.selectBackend(backend);
            const auto listening = [&] { return running.status().startsWith(QStringLiteral("Listening")); };
            bool decoding = false;
            int restarts = 0;
            QObject::connect(&running, &RttyRxModel::statusChanged, &app, [&] {
                if (listening() && decoding) { ++restarts; }
                decoding = running.isRunning() && running.status().isEmpty();
            });
            DecoderPcmAdapter runningAdapter;
            runningAdapter.selectRoute(DecoderPcmAdapter::RouteLane::NativeSlice, 11);
            PcmProducer runningProducer;
            runningProducer.start(PcmPurpose::Slice, 11, {24000, PcmLayout::Mono});
            running.start();
            const auto settle = [&](const std::function<bool()>& done) {
                QElapsedTimer waiting;
                waiting.start();
                while (!done() && waiting.elapsed() < 20000) {
                    QCoreApplication::processEvents();
                    QThread::msleep(2);
                }
                return done();
            };
            settle(listening);
            const QVector<float> station = mix({NoiseMixer::Channel::Rtty}, 2125, 2295, 25.0);
            int letters = 0;
            QObject::connect(&running, &RttyRxModel::textDecoded, &app, [&] { ++letters; });
            int readings = 0;
            QObject::connect(&running, &RttyRxModel::statsUpdated, &app, [&] { ++readings; });
            const auto feedSeconds = [&](double from, double to) {
                for (int block = static_cast<int>(from * 2); block < static_cast<int>(to * 2); ++block) {
                    const int before = readings;
                    feed(running, runningAdapter, runningProducer, station.mid(block * 12000, 12000), 1);
                    settle([&] { return readings > before; });
                }
            };
            feedSeconds(0.0, 7.5);
            const bool started = settle([&] { return decoding; });
            running.setMarkFreqHz(2125);
            running.setShiftHz(170);
            running.setBaudRate(45.45f);
            running.setReversePolarity(false);
            running.setBackendOptions(backend, {{QStringLiteral("interval"), 1}, {QStringLiteral("unshiftOnSpace"), false}});
            feedSeconds(7.5, 8.5);
            check(started && restarts == 0, "unchanged tones and a new unshift setting do not restart it");
            running.setMarkFreqHz(2150);
            feedSeconds(8.5, 9.0);
            check(settle([&] { return restarts == 1; }), "a new Mark restarts it");
            running.setMarkFreqHz(2125);
            feedSeconds(9.0, 17.0);
            settle([&] { return decoding; });
            running.setReversePolarity(true);
            feedSeconds(17.0, 17.5);
            check(settle([&] { return restarts == 2; }), "a new REV restarts it");
            // The station still sends 45.45 Bd, 170 Hz: only the settings are ones it cannot decode.
            running.setReversePolarity(false);
            for (const auto& [baud, shift] : {std::pair{75.0f, 170}, std::pair{45.45f, 200}}) {
                running.setBaudRate(baud);
                running.setShiftHz(shift);
                feedSeconds(17.0, 17.5);
                letters = 0;
                feedSeconds(17.5, 25.0);
                check(running.status().contains(QStringLiteral("45.45 Bd, 170 Hz only")) && letters == 0,
                      baud > 50.0f ? "75 Bd: says it cannot decode that, and prints nothing"
                                   : "200 Hz shift: says it cannot decode that, and prints nothing");
            }
            running.stop();

            // A station that pauses sends LTRS (CONSTRUCTED, 16.5 s): nothing to print, a clean signal.
            const QVector<float> pause = signal(24000, PcmLayout::Mono, QVector<int>(100, 31), false, 2125, 2295);
            const DemoRun idle = decode(pause, false);
            int idleReadings = 0;
            int idleLocked = 0;
            for (size_t k = 2; k < idle.series.size(); ++k) {
                const double seconds = (static_cast<double>(k) - 1.0) * 0.5;
                if (seconds >= 9.0 && seconds <= 16.0) {
                    ++idleReadings;
                    idleLocked += idle.series[k].first && idle.series[k].second > 0.9f ? 1 : 0;
                }
            }
            check(idle.chars == 0 && idleReadings == 15 && idleLocked == idleReadings,
                  "a station that only sends idle characters: no text, LOCKED and the level nearly full");
            const DemoRun idleWrongRev = decode(pause, true);
            check(idleWrongRev.chars <= 3 && !idleWrongRev.everLocked, "idle characters with the wrong REV: LOCKED never");

            const DemoRun wrongRev = run({NoiseMixer::Channel::RttyReversed, NoiseMixer::Channel::White}, 2125, 2295, false, -6.0);
            check(!wrongRev.copied && wrongRev.chars <= 3 && !wrongRev.everLocked,
                  "demo RTTY reversed in white noise, REV off: next to no text, LOCKED never");
            // Measured here at 5 dB: 64 characters, 30 of them green, a mean score of 0.79.
            const DemoRun poor = run({NoiseMixer::Channel::Rtty, NoiseMixer::Channel::White}, 2125, 2295, false, 5.0);
            check(!poor.copied && poor.chars > 40 && !poor.everLocked, "demo station in heavy noise: a poor copy prints text, LOCKED never");
        }
        const DemoRun buried = run({NoiseMixer::Channel::Rtty, NoiseMixer::Channel::White}, 2125, 2295, false, buriedDb);
        check(!buried.copied && !buried.everLocked && buried.maxLevel < 0.5f,
              "demo station under white noise: no copy, LOCKED never, the level bar under half");
        // The carrier sits on the dial's tone: mark with REV off, space with REV on.
        for (bool rev : {false, true}) {
            const DemoRun carrier = run({NoiseMixer::Channel::Birdie}, 2125, 2295, rev);
            check(carrier.chars <= startChars && !carrier.everLocked && carrier.maxLevel == 0.0f,
                  rev ? "steady carrier on the dial, REV on: no text, LOCKED never, level 0"
                      : "steady carrier on the dial, REV off: no text, LOCKED never, level 0");
            const DemoRun onset = run({NoiseMixer::Channel::Birdie}, 2125, 2295, rev, 0.0, 0.0, 1.0);
            check(onset.chars == 0 && !onset.everLocked && onset.maxLevel == 0.0f,
                  rev ? "carrier switching on after 1 s, REV on: no text, LOCKED never, level 0"
                      : "carrier switching on after 1 s, REV off: no text, LOCKED never, level 0");
            // After 1.5 s without a character the average starts again, so each switch-on is
            // judged on its own and an earlier copy is not carried over.
            const DemoRun twoOnsets = decode(silence(1.0) + mix({NoiseMixer::Channel::Birdie}, 2125, 2295, 3.0)
                                                 + silence(3.0) + mix({NoiseMixer::Channel::Birdie}, 2125, 2295, 3.0), rev);
            check(twoOnsets.chars == 0 && !twoOnsets.everLocked && twoOnsets.maxLevel == 0.0f,
                  rev ? "carrier switched on twice with 3 s between, REV on: no text, LOCKED never, level 0"
                      : "carrier switched on twice with 3 s between, REV off: no text, LOCKED never, level 0");
        }
        const DemoRun copyThenNoise = decode(mix({NoiseMixer::Channel::RttyReversed}, 2125, 2295, 14.0) + silence(3.0)
                                                 + mix({NoiseMixer::Channel::White}, 2125, 2295, 3.0), true);
        check(copyThenNoise.copied && copyThenNoise.everLocked && !lockedAfter(copyThenNoise, 17.0 + lateSeconds),
              "the reversed station copied with REV on, 3 s of silence, then noise only: LOCKED while it copies, never on the noise");
        const DemoRun stopped = run({NoiseMixer::Channel::Rtty}, 2125, 2295, false, 0.0, 3.0);
        check(stopped.copied && stopped.everLocked && !stopped.lastLocked && stopped.lastLevel == 0.0f,
              "demo station, then 3 s of silence: LOCKED while it copies, then UNLOCK with the level at 0");
        const DemoRun quiet = run({}, 2125, 2295, false);
        check(quiet.chars == 0 && !quiet.everLocked && quiet.maxLevel == 0.0f, "no signal: level 0, LOCKED never");
        check(allProcessed, "every demo run was decoded to its last sample, with no input reset on the way");
    }
    if (demoOnly) {
        std::fprintf(stderr, "%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    // #7422: the color scale follows the filters. At a 75 Hz shift each filter passes more of
    // the other tone, so a clean tone's share tops out lower than at 170 Hz; a clean A (no
    // lone bit between two opposite ones) still scores green.
    {
        RttyDecoder narrow;
        narrow.setShiftHz(75);
        QString text;
        float minConf = 1.0f;
        QObject::connect(&narrow, &RttyDecoder::textDecoded, &app, [&](const QString& t, float conf) {
            text += t;
            minConf = std::min(minConf, conf);
        });
        DecoderPcmAdapter adapter;
        adapter.selectRoute(DecoderPcmAdapter::RouteLane::NativeSlice, 9);
        PcmProducer producer;
        producer.start(PcmPurpose::Slice, 9, {24000, PcmLayout::Mono});
        narrow.start();
        feed(narrow, adapter, producer, signal(24000, PcmLayout::Mono, {31, 3, 3, 3, 3, 3, 3}, false, 2125, 2200), 1);
        pumpUntil([&] { return text.size() >= 6; });
        check(text == QStringLiteral("AAAAAA") && minConf > 0.85f,
              "75 Hz shift: a clean signal's letters without a lone bit are green");
        narrow.stop();
    }

    // #7422: how the average behind LOCKED and the level moves. Generated 'A's (no lone bit),
    // each with the other tone mixed in: at 0.5 its amplitude a character scores about 0.78,
    // between the unlock (0.70) and lock (0.83) scores; at 0.85 about 0.53.
    {
        auto lockSeries = [&](const QVector<float>& input) {
            QVector<float> pcm = input;
            pcm.resize((pcm.size() + 11999) / 12000 * 12000, 0.0f);
            RttyDecoder decoder;
            int readings = 0;
            std::vector<bool> locked;
            QObject::connect(&decoder, &RttyDecoder::statsUpdated, &app, [&](float, float, bool l) {
                ++readings;
                locked.push_back(l);
            });
            DecoderPcmAdapter adapter;
            adapter.selectRoute(DecoderPcmAdapter::RouteLane::NativeSlice, 10);
            PcmProducer producer;
            producer.start(PcmPurpose::Slice, 10, {24000, PcmLayout::Mono});
            decoder.start();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
            // Paced as the demo runs above: at most 2.5 s ahead of the decoder's readings.
            const int blocks = static_cast<int>(pcm.size() / 12000);
            bool paced = true;
            for (int block = 0; block < blocks && paced; ++block) {
                paced = pumpUntil([&] { return block - (readings - 2) <= 4; });
                feed(decoder, adapter, producer, pcm.mid(block * 12000, 12000), 1);
            }
            paced = paced && pumpUntil([&] { return readings >= 2 + blocks; });
            decoder.stop();
            check(paced && readings == 2 + blocks, "average checks: every sample decoded, no input reset");
            return locked;
        };
        QVector<std::pair<int, double>> codes(6, {3, 0.0});
        codes += QVector<std::pair<int, double>>(30, {3, 0.5});
        const std::vector<bool> slipping = lockSeries(blendedSignal(codes));
        check(std::find(slipping.begin(), slipping.end(), true) != slipping.end() && !slipping.empty()
                  && slipping.back(),
              "LOCKED holds while the average falls between the unlock and lock scores");
        codes = {{3, 0.0}};
        codes += QVector<std::pair<int, double>>(8, {3, 0.85});
        const std::vector<bool> oneClean = lockSeries(blendedSignal(codes));
        check(std::find(oneClean.begin(), oneClean.end(), true) == oneClean.end(),
              "one clean character, then poor ones: the fresh average is a plain mean and never locks");
    }

    RttyDecoder decoder;
    QString decoded;
    bool haveStats = false;
    bool locked = false;
    int resets = 0;
    QObject::connect(&decoder, &RttyDecoder::statsUpdated, &app,
                     [&](float, float, bool value) { haveStats = true; locked = value; });
    QObject::connect(&decoder, &RttyDecoder::statsReset, &app, [&] { ++resets; });
    QObject::connect(&decoder, &RttyDecoder::textDecoded, &app,
                     [&](const QString& text, float) { decoded += text; });
    DecoderPcmAdapter adapter;
    adapter.selectRoute(DecoderPcmAdapter::RouteLane::NativeSlice, 3);
    PcmProducer producer;
    producer.start(PcmPurpose::Slice, 3, {24000, PcmLayout::Mono});
    decoder.start();
    // 1 s of trailing mark, so a statistics reading (one per 12000 samples) falls after
    // the second character.
    feed(decoder, adapter, producer, signal(24000, PcmLayout::Mono, {27, 1}, false, 2125, 2295, 1.0), 1);
    pumpUntil([&] { return !decoded.isEmpty(); });
    check(decoded == QStringLiteral("3"), "FIGS character establishes real detector history");
    pumpUntil([&] { return haveStats && locked; });
    check(haveStats && locked, "real mark/space processing establishes visible signal statistics");
    decoded.clear();
    const int resetsBefore = resets;
    decoder.resetInput();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    check(resets == resetsBefore + 1 && !locked, "source reset clears visible detector lock statistics");
    adapter.reset();
    feed(decoder, adapter, producer, signal(24000, PcmLayout::Mono, {1}, true), 1);
    pumpUntil([&] { return !decoded.isEmpty(); });
    check(decoded == QStringLiteral("E"), "source reset retires Baudot FIGS and filter history together");
    decoder.stop();

    // Let worker results queue without delivering them, then revoke the source.
    decoded.clear();
    decoder.start();
    adapter.reset();
    feed(decoder, adapter, producer, signal(24000, PcmLayout::Mono, {31, 10, 21}), 1);
    QThread::msleep(200);
    producer.invalidate();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    check(decoded.isEmpty(), "revoked source cannot publish queued detector results");
    decoder.stop();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    check(!locked, "stop clears visible detector statistics");

    for (int i = 0; i < 12; ++i) {
        decoded.clear();
        decoder.start();
        producer.start(PcmPurpose::Slice, 3, {24000, PcmLayout::Mono});
        adapter.reset();
        feed(decoder, adapter, producer, signal(24000, PcmLayout::Mono, {27, 1}), 1);
        QThread::msleep(25);
        decoder.resetInput();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        check(decoded.isEmpty(), "reset generation refuses queued text while producer remains live");
        decoder.stop();
    }

    decoded.clear();
    decoder.start();
    producer.start(PcmPurpose::Slice, 3, {24000, PcmLayout::Mono});
    adapter.reset();
    feed(decoder, adapter, producer, signal(24000, PcmLayout::Mono, {31, 10, 21}), 1);
    QThread::msleep(25);
    decoder.stop();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    check(decoded.isEmpty(), "stop refuses queued text even while its producer remains live");

    // The legacy stereo24 byte API keeps trim-oldest on overflow, as CwDecoder's
    // does. The observable difference is the neutral reset statistic: retiring
    // detector state on overflow publishes one (statsReset), trimming the backlog
    // publishes none. Text alone does not separate them -- a decoder that resets on
    // every overflow still emits characters between resets.
    {
        RttyDecoder legacy;
        int neutralResets = 0;
        QObject::connect(&legacy, &RttyDecoder::statsReset, &app, [&] { ++neutralResets; });
        legacy.start();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        neutralResets = 0;   // start() publishes one reset of its own

        const QVector<float> mono = signal(24000, PcmLayout::Mono, {31, 10, 21});
        QByteArray stereo(mono.size() * 2 * qsizetype(sizeof(float)), Qt::Uninitialized);
        auto* out = reinterpret_cast<float*>(stereo.data());
        for (qsizetype i = 0; i < mono.size(); ++i) {
            out[2 * i] = mono[i];
            out[2 * i + 1] = mono[i];
        }
        // Tens of seconds of audio into a four-second ring, with no event pump
        // in between, so the worker cannot drain the backlog as it arrives.
        for (int pass = 0; pass < 40; ++pass) {
            legacy.feedAudio(stereo);
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        check(neutralResets == 0,
              "legacy byte overflow trims the oldest samples instead of retiring detector state");
        legacy.stop();
    }

    decoder.start();
    adapter.reset();
    const QMetaObject::Connection stopOnText = QObject::connect(
        &decoder, &RttyDecoder::textDecoded, &app,
        [&](const QString&, float) { decoder.stop(); });
    feed(decoder, adapter, producer, signal(24000, PcmLayout::Mono, {31, 10, 21}), 1);
    pumpUntil([&] { return !decoder.isRunning(); });
    check(decoded == QStringLiteral("R"),
          "stop from first owner-thread text callback joins and suppresses remaining queued text");
    QObject::disconnect(stopOnText);

    // A stopped worker must remain inert even when a live producer supplies
    // malformed PCM. In particular, it must not publish a new reset statistic.
    {
        RttyDecoder stopped;
        int notifications = 0;
        QObject::connect(&stopped, &RttyDecoder::statsUpdated, &app,
                         [&](float, float, bool) { ++notifications; });
        DecoderPcmBlock invalid;
        producer.start(PcmPurpose::Slice, 3, {24000, PcmLayout::Mono});
        const std::optional<PcmFrame> frame = producer.produce({0.0f});
        check(frame.has_value(), "stopped-input probe has a live producer lease");
        if (frame) {
            invalid.source = frame->epochLease();
            invalid.samples = {std::numeric_limits<float>::quiet_NaN()};
            stopped.feedPcmBlock(invalid);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
            check(notifications == 0, "stopped RTTY decoder ignores non-finite typed input");
        }
    }
    // Tones at or below 0 Hz hold the decoder idle; valid tones resume it with
    // no restart. The space tone is Mark + Shift, so within the radio's ranges
    // (Mark 0-4000, Shift 0-2000) only Mark 0 makes a tone invalid.
    {
        RttyDecoder tones;
        QString text;
        bool finiteStats = true;
        bool anyLock = false;
        QObject::connect(&tones, &RttyDecoder::textDecoded, &app,
                         [&](const QString& t, float) { text += t; });
        QObject::connect(&tones, &RttyDecoder::statsUpdated, &app,
                         [&](float level, float snr, bool lockedNow) {
                             finiteStats = finiteStats && std::isfinite(level)
                                 && std::isfinite(snr);
                             anyLock = anyLock || lockedNow;
                         });
        DecoderPcmAdapter toneAdapter;
        toneAdapter.selectRoute(DecoderPcmAdapter::RouteLane::NativeSlice, 5);
        PcmProducer toneProducer;
        toneProducer.start(PcmPurpose::Slice, 5, {24000, PcmLayout::Mono});

        tones.setMarkFreqHz(0);
        tones.setShiftHz(170);
        tones.start();
        feed(tones, toneAdapter, toneProducer, signal(24000, PcmLayout::Mono, {31, 10, 21}), 1);
        pumpUntil([&] { return !text.isEmpty(); });
        check(text.isEmpty(), "Mark 0 holds the decoder idle");
        check(finiteStats && !anyLock, "Mark 0 reports finite, unlocked statistics");

        tones.setMarkFreqHz(2125);
        tones.setShiftHz(170);
        feed(tones, toneAdapter, toneProducer, signal(24000, PcmLayout::Mono, {31, 10, 21}), 1);
        pumpUntil([&] { return text.size() >= 2; });
        check(text == QStringLiteral("RY"), "valid tones resume decoding without a restart");

        // Stepped down from valid tones, the running decoder must not keep
        // decoding on the 2125/2295 Hz filters it built before.
        text.clear();
        tones.setMarkFreqHz(0);
        feed(tones, toneAdapter, toneProducer, signal(24000, PcmLayout::Mono, {31, 10, 21}), 1);
        pumpUntil([&] { return !text.isEmpty(); });
        check(text.isEmpty(), "Mark 0 holds a running decoder idle, not on its old filters");
        tones.stop();
    }

    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
