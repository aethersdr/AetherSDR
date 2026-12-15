#include "core/CwDecoder.h"
#include "ggmorse/ggmorse.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QLoggingCategory>
#include <QObject>
#include <QString>
#include <QThread>
#include <QVector>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <numbers>

namespace {

int g_failures = 0;

void expect(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++g_failures;
    }
}

bool near(float actual, float expected)
{
    return std::abs(actual - expected) < 0.01f;
}

void expectPitchRangeFiltersFollowUpdates()
{
    constexpr int kRate = 24'000;
    constexpr std::array kTones{312.5, 625.0, 1000.0};
    constexpr int kInputFrame = GGMorse::kDefaultSamplesPerFrame * (kRate / int(GGMorse::kBaseSampleRate));
    GGMorse::WaveformF pcm(kRate / kInputFrame * kInputFrame);
    for (size_t i = 0; i < pcm.size(); ++i) {
        for (const double frequency : kTones) {
            pcm[i] += 0.25 * std::sin(2.0 * std::numbers::pi * frequency * i / kRate);
        }
    }
    GGMorse::Parameters parameters = GGMorse::getDefaultParameters();
    parameters.sampleRateInp = kRate;
    const auto powers = [&](float lower, float upper) {
        GGMorse decoder(parameters);
        GGMorse::ParametersDecode decode = GGMorse::getDefaultParametersDecode();
        decode.frequency_hz = kTones[1];
        decode.speed_wpm = 20.0f;
        decode.frequencyRangeMin_hz = lower;
        decode.frequencyRangeMax_hz = upper;
        decoder.setParametersDecode(decode);

        size_t read = 0;
        decoder.decode([&](void* destination, uint32_t maxBytes) {
            const size_t count = std::min(pcm.size() - read, maxBytes / sizeof(float));
            std::memcpy(destination, pcm.data() + read, count * sizeof(float));
            read += count;
            return static_cast<uint32_t>(count * sizeof(float));
        });
        const auto spectrum = decoder.getSpectrogram();
        std::array<float, kTones.size()> result{};
        if (!spectrum.empty()) {
            const auto& last = spectrum.back();
            for (size_t i = 0; i < kTones.size(); ++i) {
                const int bin = std::lround(kTones[i] * last.size() / GGMorse::kBaseSampleRate);
                result[i] = last[bin];
            }
        }
        return result;
    };

    const auto wide = powers(200.0f, 1200.0f);
    const auto raiseLower = powers(500.0f, 1200.0f);
    const auto lowerUpper = powers(200.0f, 750.0f);
    expect(wide[0] > 0 && wide[1] > 0 && wide[2] > 0,
           "the wide decoder sees the wanted tone and both interfering tones");
    expect(raiseLower[0] < 0.7f * wide[0] && raiseLower[1] > 0.5f * wide[1],
           "raising the lower pitch bound attenuates the lower tone while retaining the wanted tone");
    expect(lowerUpper[2] < 0.8f * wide[2] && lowerUpper[1] > 0.5f * wide[1],
           "lowering the upper pitch bound attenuates the upper tone while retaining the wanted tone");
    std::cout << "Lower and upper out-of-range power ratios: "
              << raiseLower[0] / wide[0] << ", " << lowerUpper[2] / wide[2] << '\n';
}

void pumpEvents(int milliseconds)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
}

QByteArray makeCwPcm(float frequencyHz, const char* message = "VVV VVV VVV VVV VVV")
{
    GGMorse::Parameters parameters = GGMorse::getDefaultParameters();
    parameters.sampleRateOut = 24000.0f;
    parameters.sampleFormatOut = GGMORSE_SAMPLE_FORMAT_F32;
    GGMorse encoder(parameters);

    GGMorse::ParametersEncode encodeParameters = GGMorse::getDefaultParametersEncode();
    encodeParameters.volume = 0.60f;
    encodeParameters.frequency_hz = frequencyHz;
    encodeParameters.speedCharacters_wpm = 20.0f;
    encodeParameters.speedFarnsworth_wpm = 20.0f;
    if (!encoder.setParametersEncode(encodeParameters)) {
        return {};
    }

    if (!encoder.init(static_cast<int>(std::strlen(message)), message)) {
        return {};
    }

    QByteArray mono;
    if (!encoder.encode([&mono](const void* data, uint32_t byteCount) {
            mono.append(static_cast<const char*>(data), static_cast<int>(byteCount));
        })) {
        return {};
    }

    const int sampleCount = mono.size() / static_cast<int>(sizeof(float));
    QByteArray stereo(sampleCount * 2 * static_cast<int>(sizeof(float)), Qt::Uninitialized);
    const auto* source = reinterpret_cast<const float*>(mono.constData());
    auto* destination = reinterpret_cast<float*>(stereo.data());
    for (int sample = 0; sample < sampleCount; ++sample) {
        destination[2 * sample] = source[sample];
        destination[2 * sample + 1] = source[sample];
    }
    return stereo;
}

void feedChunk(AetherSDR::CwDecoder& decoder, const QByteArray& pcm, int chunkIndex)
{
    constexpr int kChunkSamples = 2400; // 100 ms at the public 24 kHz stereo float format.
    const int bytesPerSample = 2 * static_cast<int>(sizeof(float));
    const int offset = (chunkIndex * kChunkSamples * bytesPerSample) % pcm.size();
    const int byteCount = std::min(kChunkSamples * bytesPerSample,
                                   static_cast<int>(pcm.size()) - offset);
    decoder.feedAudio(pcm.mid(offset, byteCount));
}

void churnParameters(AetherSDR::CwDecoder& decoder, const QByteArray& pcm, int iterations = 200)
{
    for (int iteration = 0; iteration < iterations; ++iteration) {
        feedChunk(decoder, pcm, iteration);

        // Every owning-thread setter runs while the decoder worker has queued
        // audio. The duplicate known-value calls exercise the documented no-op.
        decoder.setKnownParameters(650.0f, 25.0f);
        decoder.setKnownParameters(650.0f, 25.0f);
        decoder.lockPitch(false);
        decoder.lockSpeed(false);
        decoder.setPitchRange(450 + (iteration % 3) * 25, 850);
        decoder.setSpeedRange(10 + (iteration % 3), 40);
        decoder.lockPitch(true);
        decoder.lockSpeed(true);
        decoder.setKnownParameters(600.0f, 20.0f);
        decoder.setKnownParameters(600.0f, 20.0f);
        pumpEvents(5);
    }
}

void feedKnownSignal(AetherSDR::CwDecoder& decoder, const QByteArray& pcm)
{
    const int bytesPerChunk = 2400 * 2 * static_cast<int>(sizeof(float));
    for (int offset = 0; offset < pcm.size(); offset += bytesPerChunk) {
        decoder.feedAudio(pcm.mid(offset, bytesPerChunk));
        pumpEvents(5);
    }
}

bool decodes(AetherSDR::CwDecoder& decoder, const QByteArray& pcm, const QString& wanted)
{
    QString text;
    const auto connection = QObject::connect(&decoder, &AetherSDR::CwDecoder::textDecoded,
        [&text](const QString& chunk, float) { text += chunk; });
    feedKnownSignal(decoder, pcm);
    QElapsedTimer timer;
    timer.start();
    while (!text.contains(wanted) && timer.elapsed() < 8000) {
        pumpEvents(20);
    }
    QObject::disconnect(connection);
    return text.contains(wanted);
}

// The TX decoder's range is its known pitch +/- 150 Hz. Above 2150 Hz the lower
// bound passes the 2 kHz Nyquist frequency of ggmorse's 4 kHz base rate, where
// a first-order high-pass at that cutoff is unstable.
void expectHighKnownPitchDecodes()
{
    AetherSDR::CwDecoder decoder;
    decoder.setKnownParameters(2500.0f, 20.0f);
    decoder.start();
    expect(decodes(decoder, makeCwPcm(2500.0f), QStringLiteral("V")),
           "a decoder with a 2500 Hz known pitch decodes a 2500 Hz signal");
    decoder.setKnownParameters(600.0f, 20.0f);
    expect(decodes(decoder, makeCwPcm(600.0f, "PARIS PARIS PARIS"), QStringLiteral("PARIS")),
           "the same running decoder decodes 600 Hz after its known pitch moves from 2500 Hz");
    decoder.stop();
    pumpEvents(20);
}

} // namespace

namespace AetherSDR {
Q_LOGGING_CATEGORY(lcDsp, "tests.cwdecoder", QtWarningMsg)
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    expectPitchRangeFiltersFollowUpdates();
    expectHighKnownPitchDecodes();

    const QByteArray pcm = makeCwPcm(600.0f);
    expect(!pcm.isEmpty(), "fixture generates 24 kHz stereo float CW PCM");
    if (pcm.isEmpty()) {
        return 1;
    }

    // Locking before the first estimate captures zero, which GGMorse treats
    // as auto-detection. The public estimate must still become live.
    {
        AetherSDR::CwDecoder initiallyLocked;
        initiallyLocked.lockPitch(true);
        initiallyLocked.lockSpeed(true);
        initiallyLocked.start();
        feedKnownSignal(initiallyLocked, pcm);
        pumpEvents(1000);
        expect(initiallyLocked.estimatedPitch() > 0.0f,
               "locking an unknown pitch still publishes automatic estimates");
        expect(initiallyLocked.estimatedSpeed() > 0.0f,
               "locking an unknown speed still publishes automatic estimates");
        initiallyLocked.stop();
    }

    AetherSDR::CwDecoder decoder;
    int statsUpdates = 0;
    QString decodedText;
    QVector<float> observedPitches;
    QObject::connect(&decoder, &AetherSDR::CwDecoder::statsUpdated, &app,
                     [&statsUpdates, &observedPitches](float pitchHz, float) {
                         ++statsUpdates;
                         observedPitches.append(pitchHz);
                     });
    QObject::connect(&decoder, &AetherSDR::CwDecoder::textDecoded, &app,
                     [&decodedText](const QString& text, float) { decodedText += text; });

    // Store known parameters before start and retain their public lock state.
    decoder.setPitchRange(450, 850);
    decoder.setSpeedRange(10, 40);
    decoder.setKnownParameters(600.0f, 20.0f);
    decoder.setKnownParameters(600.0f, 20.0f);
    expect(decoder.isPitchLocked() && decoder.isSpeedLocked(),
           "pre-start known parameters lock both dimensions");
    expect(near(decoder.estimatedPitch(), 600.0f) && near(decoder.estimatedSpeed(), 20.0f),
           "pre-start known parameters retain their requested values");

    decoder.start();
    expect(decoder.isRunning(), "decoder starts after pre-start configuration");
    churnParameters(decoder, pcm);

    // Hold the transmitted parameters steady for an independently generated,
    // valid CW signal. A V (rather than GGMorse's pitch-change newline) proves
    // the production worker completed Morse-symbol recognition after churn.
    decoder.setKnownParameters(600.0f, 20.0f);
    decodedText.clear();
    feedKnownSignal(decoder, pcm);
    pumpEvents(3000);
    expect(statsUpdates > 0, "worker consumes PCM and publishes decoder statistics");
    expect(decodedText.contains(QLatin1Char('V')),
           "worker recognizes generated V characters after parameter churn");

    decoder.stop();
    pumpEvents(20);
    expect(!decoder.isRunning(), "decoder stops after active parameter churn");
    expect(decoder.isPitchLocked() && decoder.isSpeedLocked(),
           "locked known parameters survive stop for restart");
    expect(near(decoder.estimatedPitch(), 600.0f) && near(decoder.estimatedSpeed(), 20.0f),
           "stop retains locked known parameter values");

    // Set an auto-pitch range while stopped. The subsequent worker must start
    // from this snapshot; no live setter may republish it after start.
    decoder.lockPitch(false);
    decoder.lockSpeed(false);
    decoder.setPitchRange(800, 900);
    decoder.setSpeedRange(18, 22);
    pumpEvents(20);
    observedPitches.clear();
    decoder.start();
    feedKnownSignal(decoder, pcm);
    pumpEvents(1000);
    expect(!observedPitches.isEmpty(),
           "restart consumes PCM and publishes fresh auto-pitch observations");
    if (!observedPitches.isEmpty()) {
        expect(observedPitches.constLast() >= 795.0f && observedPitches.constLast() <= 905.0f,
               "restart applies the stopped 800--900 Hz auto-pitch range");
    }
    decoder.stop();
    pumpEvents(20);
    expect(!decoder.isPitchLocked() && !decoder.isSpeedLocked(),
           "explicit unlock survives stop");
    expect(near(decoder.estimatedPitch(), 0.0f) && near(decoder.estimatedSpeed(), 0.0f),
           "stop clears only unlocked estimates");

    // Restart a second time with NOTHING configuring the decoder in between.
    // The stopped-state setters above already had their dirty flag consumed by
    // the previous worker, so start()'s own re-publish is the only thing left
    // that can carry the 800--900 Hz band into a fresh worker. That is the path
    // #5641 needed for the TX decoder, which reverted to auto-detect after
    // every MOX cycle because start() rebuilt GGMorse from library defaults.
    // Without the re-publish the fresh instance auto-detects over ggmorse's
    // own 200--1200 Hz band and lands on the fixture's 600 Hz tone instead.
    observedPitches.clear();
    decoder.start();
    feedKnownSignal(decoder, pcm);
    pumpEvents(1000);
    expect(!observedPitches.isEmpty(),
           "second restart consumes PCM and publishes fresh observations");
    if (!observedPitches.isEmpty()) {
        expect(observedPitches.constLast() >= 795.0f && observedPitches.constLast() <= 905.0f,
               "start() re-publishes the pending configuration to a fresh worker");
    }
    decoder.stop();
    pumpEvents(20);

    decoder.stop();

    // Destruction while the worker owns queued audio must join the bounded
    // decode loop before its buffers and pending configuration are destroyed.
    {
        AetherSDR::CwDecoder decoderDestroyedWhileRunning;
        decoderDestroyedWhileRunning.setKnownParameters(600.0f, 20.0f);
        decoderDestroyedWhileRunning.start();
        churnParameters(decoderDestroyedWhileRunning, pcm, 24);
        expect(decoderDestroyedWhileRunning.isRunning(),
               "active decoder reaches its destructor with a running worker");
    }

    return g_failures == 0 ? 0 : 1;
}
