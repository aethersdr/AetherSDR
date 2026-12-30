// RFC #5468 A2: drive the production RX queue/DSP/mixer with a memory-backed
// output device. No QAudioSink, socket peer, radio connection, or RF is used.
#include "TestSettingsProfile.h"
#include "RxOverflowCapture.h"
#include "core/AudioEngine.h"
#include "core/AudioFormatNegotiator.h"
#include "core/ClientComp.h"
#include "core/ClientEq.h"
#include "core/ClientGate.h"
#include "core/ClientPudu.h"
#include "core/ClientTube.h"
#include "core/CwSidetoneGenerator.h"
#include "core/SpectralNR.h"
#include "core/Resampler.h"

#include <QBuffer>
#include <QByteArray>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QJsonArray>
#include <QJsonObject>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <numbers>
#include <optional>

namespace AetherSDR {
class AudioEngineRatesTestAccess {
public:
    static void attach(AudioEngine& engine, QBuffer& output, int deviceRate)
    {
        engine.m_rxTimer->stop();
        engine.m_audioDevice = &output;
        engine.setRxDeviceRate(deviceRate);
    }
    static void detach(AudioEngine& engine) { engine.m_audioDevice = nullptr; }
    static void manageSink(AudioEngine& engine, std::function<bool(int)> opener)
    {
        engine.m_rxSinkOpener = std::move(opener);
        engine.m_rxSinkProducerRate = 24000;
        ++engine.m_rxSinkGeneration;
    }
    static void markSinkOpen(AudioEngine& engine) { engine.m_rxOutputOpen = true; }
    static void dispatchRateChange(AudioEngine& engine)
    {
        QCoreApplication::sendPostedEvents(&engine, QEvent::MetaCall);
    }
    static void closeSink(AudioEngine& engine) { engine.closeRxSink(); }
    static void replaceSinkGeneration(AudioEngine& engine) { ++engine.m_rxSinkGeneration; }
    static bool openSink(AudioEngine& engine, int rate) { return engine.openRxSink(rate); }
    static bool hasSink(const AudioEngine& engine) { return engine.m_audioDevice != nullptr; }
    static void drain(AudioEngine& engine, qsizetype bytes) { engine.drainRxAudio(bytes); }
    static void timerTick(AudioEngine& engine) { QMetaObject::invokeMethod(engine.m_rxTimer, "timeout", Qt::DirectConnection); }
    static void restartLineOutDrainClock(AudioEngine& engine)
    {
        engine.m_lineOutDrainClock.restart();
    }
    static void drainWithPlayback(AudioEngine& engine, qsizetype freeBytes, qsizetype queuedBytes)
    { engine.drainRxAudio(freeBytes, queuedBytes); }
    static qsizetype rawBytes(const AudioEngine& engine)
    {
        qsizetype result = engine.m_rxBuffer.size();
        for (const QByteArray& packet : engine.m_rxPackets) {
            result += packet.size();
        }
        return result;
    }
    static void appendOutput(AudioEngine& engine, const QByteArray& pcm)
    {
        engine.m_rxOutputBuffer.append(pcm);
    }
    static QByteArray outputPcm(const AudioEngine& engine) { return engine.m_rxOutputBuffer; }
    static void trimMain(AudioEngine& engine, qsizetype rawBytes)
    {
        engine.trimMainRxBuffers(rawBytes);
    }
    static qsizetype outputBytes(const AudioEngine& engine)
    {
        return engine.m_rxOutputBuffer.size();
    }
    static qsizetype legacyKiwiRawBytes(const AudioEngine& engine)
    {
        qsizetype result = engine.m_kiwiSdrRxBuffer.size();
        for (const QByteArray& packet : engine.m_kiwiSdrRxPackets) {
            result += packet.size();
        }
        return result;
    }
    static qsizetype managedKiwiRawBytes(AudioEngine& engine, const QString& id)
    {
        const auto* source = engine.externalKiwiSource(id, false);
        if (!source) {
            return 0;
        }
        qsizetype result = source->rxBuffer.size();
        for (const QByteArray& packet : source->rxPackets) {
            result += packet.size();
        }
        return result;
    }
    static void processingRunning(AudioEngine& engine) { engine.m_rxProcessingRunning = true; }
    static void withholdNr2(AudioEngine& engine)
    {
        engine.m_nr2.reset();
        engine.m_nr2Enabled = true;
    }
    static int producerRate(const AudioEngine& engine) { return engine.m_rxProducerRate.load(); }
    static int outputRate(const AudioEngine& engine) { return engine.m_rxOutputRate.load(); }
    static void deviceRate(AudioEngine& engine, int rate) { engine.setRxDeviceRate(rate); }
    static void deviceChannels(AudioEngine& engine, int channels)
    {
        engine.m_rxDeviceChannels.store(channels);
    }
    static bool prepareKiwi(AudioEngine& engine)
    {
        engine.m_dspInitializationTasks.waitForFinished();
        return engine.ensureAllKiwiDspState();
    }
    static qsizetype kiwiBytes(AudioEngine& engine, const QString& id)
    {
        const auto* source = engine.externalKiwiSource(id, false);
        if (!source) {
            return 0;
        }
        qsizetype result = source->rxBuffer.size() + source->outputBuffer.size();
        for (const QByteArray& packet : source->rxPackets) {
            result += packet.size();
        }
        return result;
    }
    static void renderCwDecodeSilence(AudioEngine& engine, int rate)
    {
        engine.m_cwSidetone->setSampleRateHz(rate);
        QVector<float> silence(rate / 100 * 2, 0.0f);
        engine.m_cwSidetone->process(silence.data(), rate / 100);
    }
    static int recordedCwRate(const AudioEngine& engine)
    {
        return engine.m_cwRecordSidetone->sampleRateHz();
    }
    static double decodedSourceRate(const AudioEngine& engine)
    {
        return engine.m_decodedRxResampler ? engine.m_decodedRxResampler->srcRate() : 24000.0;
    }
};
} // namespace AetherSDR

using namespace AetherSDR;

namespace {
constexpr qsizetype kFrameBytes = 2 * static_cast<qsizetype>(sizeof(float));
constexpr double kTau = 2.0 * std::numbers::pi;
const QString kKiwiId = QStringLiteral("rate-test-kiwi");
int checks = 0;
int failures = 0;

void check(bool condition, const char* message)
{
    ++checks;
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", message);
    }
}

QByteArray bytes(const QVector<float>& samples)
{
    return {reinterpret_cast<const char*>(samples.constData()),
            samples.size() * static_cast<qsizetype>(sizeof(float))};
}

QVector<float> tone(int rate, int frames, quint64 offset = 0,
                    double leftHz = 1000.0, double rightHz = 2300.0,
                    PcmLayout layout = PcmLayout::Stereo)
{
    const int channels = layout == PcmLayout::Mono ? 1 : 2;
    QVector<float> result(frames * channels);
    for (int frame = 0; frame < frames; ++frame) {
        const double time = static_cast<double>(offset + static_cast<quint64>(frame)) / rate;
        result[frame * channels] = static_cast<float>(0.3 * std::sin(kTau * leftHz * time));
        if (channels == 2) {
            result[frame * channels + 1] = static_cast<float>(0.17 * std::sin(kTau * rightHz * time));
        }
    }
    return result;
}

double amplitude(const QByteArray& pcm, int rate, int channel, double frequency)
{
    const qsizetype frames = pcm.size() / kFrameBytes;
    // Ignore startup/filter transients, then measure half a second at most.
    const qsizetype count = std::min<qsizetype>(rate / 2, frames / 2);
    if (count < 100) {
        return 0.0;
    }
    const auto* samples = reinterpret_cast<const float*>(pcm.constData());
    double real = 0.0;
    double imaginary = 0.0;
    for (qsizetype index = 0; index < count; ++index) {
        const double phase = kTau * frequency * static_cast<double>(index) / rate;
        const float value = samples[(frames - count + index) * 2 + channel];
        real += value * std::cos(phase);
        imaginary += value * std::sin(phase);
    }
    return 2.0 * std::hypot(real, imaginary) / static_cast<double>(count);
}

bool finite(const QByteArray& pcm)
{
    if (pcm.size() % kFrameBytes != 0) {
        return false;
    }
    const auto* samples = reinterpret_cast<const float*>(pcm.constData());
    const qsizetype count = pcm.size() / static_cast<qsizetype>(sizeof(float));
    return std::all_of(samples, samples + count, [](float value) { return std::isfinite(value); });
}

struct Fixture {
    QBuffer output;
    AudioEngine engine;
    int deviceRate;

    explicit Fixture(int rate) : deviceRate(rate)
    {
        check(output.open(QIODevice::ReadWrite), "memory output opens");
        AudioEngineRatesTestAccess::attach(engine, output, rate);
        engine.setMuted(false);
        engine.setRxBoost(false);
        engine.setRxOutputTrimDb(0.0f);
        engine.setRxBufferCapMs(1000);
        engine.clientEqRx()->setEnabled(false);
        engine.clientGateRx()->setEnabled(false);
        engine.clientCompRx()->setEnabled(false);
        engine.clientTubeRx()->setEnabled(false);
        engine.clientPuduRx()->setEnabled(false);
    }
    ~Fixture() { AudioEngineRatesTestAccess::detach(engine); }
    void capture()
    {
        check(engine.startAutomationAudioCapture(30000,
                  {QStringLiteral("raw"), QStringLiteral("post"),
                   QStringLiteral("output"), QStringLiteral("final")})
                  .value("ok").toBool(), "capture starts");
    }
    void tick() { AudioEngineRatesTestAccess::drain(engine, deviceRate / 100 * kFrameBytes); }
    void finish()
    {
        for (int tick = 0; tick < 8; ++tick) {
            AudioEngineRatesTestAccess::drain(engine, deviceRate * kFrameBytes);
        }
    }
    QByteArray captured(const QString& point, const QString& source = QStringLiteral("flex"),
                        const QString& sourceId = QString()) const
    {
        QByteArray result;
        const QJsonArray chunks = engine.automationAudioCaptureSnapshot(true).value("chunks").toArray();
        for (const QJsonValue& value : chunks) {
            const QJsonObject chunk = value.toObject();
            if (chunk.value("point").toString() == point
                && chunk.value("source").toString() == source
                && chunk.value("sourceId").toString() == sourceId) {
                const int expectedRate = point == QStringLiteral("raw")
                    ? (source == QStringLiteral("kiwi") ? 24000
                        : AudioEngineRatesTestAccess::producerRate(engine)) : deviceRate;
                check(chunk.value("sampleRate").toInt() == expectedRate,
                      "capture labels producer and device domains distinctly");
                result += QByteArray::fromBase64(chunk.value("pcmBase64").toString().toLatin1());
            }
        }
        return result;
    }
};

void feed(AudioEngine& engine, PcmProducer& producer, QVector<float> samples)
{
    const std::optional<PcmFrame> frame = producer.produce(std::move(samples));
    check(frame.has_value(), "test producer creates a valid frame");
    if (frame) {
        engine.feedPcmFrame(*frame);
    }
}

void rateMatrix()
{
    for (int producerRate : {24000, 48000}) {
        Fixture fixture(48000);
        AudioEngineRatesTestAccess::detach(fixture.engine);
        fixture.engine.setLineOutCaptureEnabled(true);
        fixture.engine.setRxVolume(0.0f);
        QByteArray captured;
        QObject::connect(&fixture.engine, &AudioEngine::lineOutPcmReady, &fixture.engine,
            [&captured](const PcmFrame& frame, bool) { captured += bytes(frame.samples()); });
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {producerRate, PcmLayout::Stereo});
        for (int tick = 0; tick < 100; ++tick) {
            if (tick == 50) {
                fixture.engine.setMuted(true);
                fixture.engine.stopRxStream();
            }
            feed(fixture.engine, producer, tone(producerRate, producerRate / 100, tick * (producerRate / 100)));
            AudioEngineRatesTestAccess::timerTick(fixture.engine);
        }
        check(!captured.isEmpty() && finite(captured), "Line Out records without any PC playback device");
        check(amplitude(captured, 48000, 0, 1000) > 0.27
            && amplitude(captured, 48000, 1, 2300) > 0.15,
            "device-free Line Out preserves the radio stereo mix");
        check(fixture.output.data().isEmpty(), "device-free recording does not write to PC playback");
        const qsizetype capturedSize = captured.size();
        fixture.engine.setLineOutCaptureEnabled(false);
        feed(fixture.engine, producer, tone(producerRate, producerRate / 100, producerRate));
        AudioEngineRatesTestAccess::timerTick(fixture.engine);
        check(captured.size() == capturedSize, "recording timer stops producing PCM after the last listener leaves");
    }
    {
        Fixture fixture(48000);
        QList<PcmFrame> frames;
        QObject::connect(&fixture.engine, &AudioEngine::lineOutPcmReady, &fixture.engine,
            [&frames](const PcmFrame& frame, bool transmitting) {
                check(!transmitting, "Line Out capture reports receive state");
                frames.append(frame);
            });
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
        feed(fixture.engine, producer, tone(48000, 480));
        fixture.tick();
        check(frames.isEmpty(), "Line Out capture is disabled until requested");
        fixture.engine.setLineOutCaptureEnabled(true);
        fixture.engine.setRxVolume(0.5f);
        fixture.output.buffer().clear();
        fixture.output.seek(0);
        feed(fixture.engine, producer, tone(48000, 480, 480));
        fixture.tick();
        check(!frames.isEmpty(), "final playback emits Line Out without Kiwi or telemetry subscribers");
        if (!frames.isEmpty()) {
            const auto* rendered = reinterpret_cast<const float*>(fixture.output.data().constData());
            check(frames.last().samples().size() * static_cast<qsizetype>(sizeof(float)) == fixture.output.data().size(),
                  "Line Out captures exactly the stereo frames accepted by the output device");
            for (qsizetype index = 0; index < frames.last().samples().size(); ++index) {
                check(std::abs(frames.last().samples()[index] - rendered[index]) < 1e-7f,
                      "Line Out preserves rendered stereo independently of PC master gain");
            }
        }
        fixture.engine.setMuted(true);
        feed(fixture.engine, producer, tone(48000, 480, 960));
        fixture.tick();
        check(!frames.isEmpty() && std::ranges::any_of(frames.last().samples(), [](float sample) { return sample != 0.0f; }),
              "Line Out remains audible while PC playback is muted");
        fixture.engine.setLineOutCaptureEnabled(false);
        check(std::ranges::none_of(frames, [](const PcmFrame& frame) { return frame.current(); }),
              "disabling Line Out revokes queued captured frames");
    }
    for (int producerRate : {24000, 48000}) {
        for (int deviceRate : {24000, 44100, 48000}) {
            Fixture fixture(deviceRate);
            QByteArray lineOut;
            fixture.engine.setLineOutCaptureEnabled(true);
            fixture.engine.setRxVolume(1.0f);
            QObject::connect(&fixture.engine, &AudioEngine::lineOutPcmReady, &fixture.engine,
                [&lineOut](const PcmFrame& frame, bool) { lineOut += bytes(frame.samples()); });
            fixture.capture();
            PcmProducer producer;
            check(producer.start(PcmPurpose::Speaker, -1, {producerRate, PcmLayout::Stereo}),
                  "matrix producer starts");
            QByteArray original;
            for (int tick = 0; tick < 100; ++tick) {
                const QVector<float> samples = tone(producerRate, producerRate / 100,
                    static_cast<quint64>(tick * (producerRate / 100)));
                original += bytes(samples);
                feed(fixture.engine, producer, samples);
                fixture.tick();
            }
            fixture.finish();
            const QByteArray output = fixture.output.data();
            const qsizetype frames = output.size() / kFrameBytes;
            std::printf("matrix producer=%d device=%d outputFrames=%lld\n",
                        producerRate, deviceRate, static_cast<long long>(frames));
            check(frames == deviceRate,
                  "one second producer input yields one second device output");
            check(finite(output), "matrix output is finite aligned stereo");
            const int lineOutRate = deviceRate == 24000 ? 24000 : 48000;
            check(!lineOut.isEmpty() && finite(lineOut), "Line Out supports every negotiated playback device rate");
            check(amplitude(lineOut, lineOutRate, 0, 1000) > 0.27
                && amplitude(lineOut, lineOutRate, 1, 2300) > 0.15
                && amplitude(lineOut, lineOutRate, 1, 1000) < 0.002,
                "Line Out preserves independent stereo frequencies and levels including 44.1k devices");
            check(amplitude(output, deviceRate, 0, 1000) > 0.27,
                  "matrix preserves left frequency and amplitude");
            check(amplitude(output, deviceRate, 1, 2300) > 0.15,
                  "matrix preserves independent right frequency and amplitude");
            check(amplitude(output, deviceRate, 1, 1000) < 0.002,
                  "matrix does not fold left into right");
            check(AudioEngineRatesTestAccess::producerRate(fixture.engine) == producerRate
                  && AudioEngineRatesTestAccess::outputRate(fixture.engine) == deviceRate,
                  "producer metadata never replaces device rate");
            check(fixture.engine.clientEqRx()->sampleRate() == producerRate
                  && fixture.engine.clientGateRx()->sampleRate() == producerRate
                  && fixture.engine.clientCompRx()->sampleRate() == producerRate
                  && fixture.engine.clientTubeRx()->sampleRate() == producerRate
                  && fixture.engine.clientPuduRx()->sampleRate() == producerRate,
                  "every main client effect is prepared in the producer domain");
            check(fixture.captured(QStringLiteral("raw")) == original,
                  "typed producer capture is byte exact");
            check(fixture.captured(QStringLiteral("output")) == output,
                  "exactly one output feed reaches memory device");
            if (producerRate == 24000 && deviceRate == 24000) {
                check(output == original, "legacy 24 kHz bypass remains byte exact");
            }
        }
    }
}

void lineOutDrainCatchUp()
{
    Fixture fixture(48000);
    AudioEngineRatesTestAccess::detach(fixture.engine);
    fixture.engine.setLineOutCaptureEnabled(true);
    fixture.engine.setRxVolume(1.0f);

    PcmProducer producer;
    check(producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo}),
          "Line Out catch-up producer starts");
    qsizetype capturedFrames = 0;
    QObject::connect(&fixture.engine, &AudioEngine::lineOutPcmReady, &fixture.engine,
        [&capturedFrames](const PcmFrame& frame, bool) {
            capturedFrames += frame.samples().size() / 2;
        });
    for (int tick = 0; tick < 20; ++tick) {
        feed(fixture.engine, producer, tone(48000, 480, tick * 480));
    }

    AudioEngineRatesTestAccess::restartLineOutDrainClock(fixture.engine);
    QThread::msleep(35);
    AudioEngineRatesTestAccess::timerTick(fixture.engine);
    check(capturedFrames >= 48000 * 20 / 1000
              && capturedFrames <= 48000 * 50 / 1000,
          "late Line Out ticks catch up by elapsed time within the bounded drain");

    const qsizetype beforeBoundedTick = capturedFrames;
    AudioEngineRatesTestAccess::restartLineOutDrainClock(fixture.engine);
    QThread::msleep(80);
    AudioEngineRatesTestAccess::timerTick(fixture.engine);
    const qsizetype boundedFrames = capturedFrames - beforeBoundedTick;
    check(boundedFrames > 48000 * 10 / 1000
              && boundedFrames <= 48000 * 50 / 1000,
          "Line Out catch-up caps each delayed drain at 50 ms");
}

void bandwidthAndMono()
{
    for (int deviceRate : {24000, 44100, 48000}) {
        Fixture fixture(deviceRate);
        fixture.capture();
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
        for (int tick = 0; tick < 100; ++tick) {
            feed(fixture.engine, producer, tone(48000, 480, tick * 480, 15000, 1000));
            fixture.tick();
        }
        fixture.finish();
        const QByteArray final = fixture.captured(QStringLiteral("final"), QStringLiteral("mix"));
        check(!final.isEmpty() && final == fixture.output.data(),
              "final wideband capture is the exact PCM written to the speaker device");
        check(amplitude(final, deviceRate, 1, 1000) > 0.15,
              "wide producer preserves low-band stereo channel at the final speaker output");
        if (deviceRate >= 44100) {
            check(amplitude(final, deviceRate, 0, 15000) > 0.27,
                  "48 kHz producer retains 15 kHz at the final speaker output");
        } else {
            check(amplitude(final, deviceRate, 0, 9000) < 0.003,
                  "48 to 24 fallback rejects the 15 kHz alias at the final speaker output");
        }
    }
    for (int producerRate : {24000, 48000}) {
        Fixture fixture(48000);
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {producerRate, PcmLayout::Mono});
        for (int tick = 0; tick < 100; ++tick) {
            feed(fixture.engine, producer,
                 tone(producerRate, producerRate / 100, tick * (producerRate / 100),
                      1000, 1000, PcmLayout::Mono));
            fixture.tick();
        }
        fixture.finish();
        const QByteArray output = fixture.output.data();
        const auto* samples = reinterpret_cast<const float*>(output.constData());
        bool identical = !output.isEmpty();
        for (qsizetype frame = 0; frame < output.size() / kFrameBytes; ++frame) {
            identical = identical && samples[frame * 2] == samples[frame * 2 + 1];
        }
        check(identical && amplitude(output, 48000, 0, 1000) > 0.27,
              "mono producers duplicate into stereo at the producer domain");
    }
}

struct NegotiatingFixture : Fixture {
    QList<int> supportedRates;
    QList<int> requestedRates;
    int streamEvents = 0;
    int failedOpens = 0;

    explicit NegotiatingFixture(QList<int> rates, int initialRate = 24000)
        : Fixture(initialRate), supportedRates(std::move(rates))
    {
        QObject::connect(&engine, &AudioEngine::rxStarted, &engine,
                         [this]() { ++streamEvents; });
        QObject::connect(&engine, &AudioEngine::rxStopped, &engine,
                         [this]() { ++streamEvents; });
        AudioEngineRatesTestAccess::manageSink(engine, [this](int producerRate) {
            requestedRates.append(producerRate);
            if (failedOpens > 0) {
                --failedOpens;
                return false;
            }
            AudioFormatNegotiator::DeviceCaps caps;
            caps.supportedRates = supportedRates;
            caps.supportedFormats = {AudioFormatNegotiator::SampleFmt::Float32};
            caps.preferredRate = 48000;
            const auto selected = AudioFormatNegotiator::negotiate(
                AudioFormatNegotiator::hostTargetOs(),
                AudioFormatNegotiator::Direction::Output, caps,
                AudioFormatNegotiator::ResamplerPolicy::PreservePan, producerRate);
            if (!selected.ok) {
                return false;
            }
            deviceRate = selected.rate;
            AudioEngineRatesTestAccess::attach(engine, output, deviceRate);
            return true;
        });
    }
    ~NegotiatingFixture()
    {
        // AudioEngine stops streams in its destructor, after this fixture's
        // counters have ended their lifetime.
        QObject::disconnect(&engine, nullptr, &engine, nullptr);
    }
    void dispatch() { AudioEngineRatesTestAccess::dispatchRateChange(engine); }
};

void negotiatedSpeakerOutput()
{
    for (int workingRate : {48000, 44100, 24000}) {
        NegotiatingFixture fixture({workingRate});
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
        feed(fixture.engine, producer, QVector<float>(960, 0.0f));
        check(fixture.requestedRates.isEmpty() && fixture.deviceRate == 24000,
              "accepted native48 queues device negotiation without opening inline");
        fixture.dispatch();
        check(fixture.requestedRates == QList<int>{48000}
              && fixture.deviceRate == workingRate
              && AudioEngineRatesTestAccess::producerRate(fixture.engine) == 48000,
              "accepted producer drives explicit native48 speaker negotiation and fallback");
        fixture.finish();
        fixture.output.buffer().clear();
        fixture.output.seek(0);
        fixture.capture();
        for (int tick = 0; tick < 100; ++tick) {
            feed(fixture.engine, producer, tone(48000, 480, tick * 480, 15000, 1000));
            fixture.tick();
        }
        fixture.finish();
        const QByteArray final = fixture.captured(QStringLiteral("final"), QStringLiteral("mix"));
        check(final == fixture.output.data() && finite(final)
              && std::abs(final.size() / kFrameBytes - workingRate) <= 512,
              "negotiated speaker writes one second of finite PCM at its actual rate");
        check(amplitude(final, workingRate, 1, 1000) > 0.15,
              "negotiated speaker retains the independent right audio channel");
        if (workingRate >= 44100) {
            check(amplitude(final, workingRate, 0, 15000) > 0.27
                  && amplitude(final, workingRate, 1, 15000) < 0.002,
                  "native48 adoption retains 15 kHz at final speaker output without channel folding");
        } else {
            check(amplitude(final, workingRate, 0, 9000) < 0.003,
                  "refused high-rate speaker falls back to24 with correct anti-aliasing");
        }
        // Same-rate discontinuities and fresh epochs are legitimate source
        // transitions, but a refused 48 kHz sink must not be retried each time.
        fixture.engine.feedPcmFrame(*producer.produce(QVector<float>(960, 0.0f),
                                                      std::nullopt, true));
        producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
        feed(fixture.engine, producer, QVector<float>(960, 0.0f));
        fixture.dispatch();
        check(fixture.requestedRates.size() == 1 && fixture.streamEvents == 0,
              "same-rate epochs do not retry fallbacks or restart the whole RX stream");
    }
    NegotiatingFixture alreadyNative({48000}, 48000);
    PcmProducer producer;
    producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
    feed(alreadyNative.engine, producer, tone(48000, 480));
    alreadyNative.dispatch();
    check(alreadyNative.requestedRates.isEmpty() && alreadyNative.deviceRate == 48000,
          "an already-native speaker is retained without a needless reopen");
}

void negotiationOpenFailure()
{
    for (bool recoverable : {true, false}) {
        NegotiatingFixture fixture(recoverable ? QList<int>{24000} : QList<int>{});
        fixture.failedOpens = recoverable ? 1 : 0;
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
        feed(fixture.engine, producer, tone(48000, 480));
        const qsizetype queued = AudioEngineRatesTestAccess::rawBytes(fixture.engine);
        AudioEngineRatesTestAccess::markSinkOpen(fixture.engine);
        QList<bool> openReports;
        QObject::connect(&fixture.engine, &AudioEngine::rxOutputOpenChanged, &fixture.engine,
                         [&openReports](bool open) { openReports.append(open); });
        fixture.dispatch();
        check(openReports == (recoverable ? QList<bool>{} : QList<bool>{false}),
              "a speaker reopen reports a close only when it fails");
        QObject::disconnect(&fixture.engine, &AudioEngine::rxOutputOpenChanged, nullptr, nullptr);
        check(fixture.requestedRates == QList<int>({48000, 24000}),
              "failed speaker renegotiation retries the previous policy exactly once");
        check(AudioEngineRatesTestAccess::hasSink(fixture.engine) == recoverable
              && AudioEngineRatesTestAccess::producerRate(fixture.engine) == 48000
              && AudioEngineRatesTestAccess::rawBytes(fixture.engine) == queued
              && fixture.engine.clientEqRx()->sampleRate() == 48000
              && fixture.streamEvents == 0,
              "speaker failure recovery preserves producer PCM, DSP and stream lifecycle");
        if (recoverable) {
            fixture.tick();
            for (int tick = 1; tick < 100; ++tick) {
                feed(fixture.engine, producer, tone(48000, 480, tick * 480));
                fixture.tick();
            }
            fixture.finish();
            check(finite(fixture.output.data())
                  && amplitude(fixture.output.data(), 24000, 0, 1000) > 0.27
                  && amplitude(fixture.output.data(), 24000, 1, 2300) > 0.15,
                  "restored speaker renders the current producer at the actual device rate");
        }
        // Neither a working fallback nor a completely unavailable endpoint
        // may turn each new source epoch into another reopen attempt.
        producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
        feed(fixture.engine, producer, tone(48000, 480));
        fixture.dispatch();
        check(fixture.requestedRates.size() == 2,
              "failed negotiation has no repeated retry on a same-rate source epoch");
    }
}

double monoAmplitude(const QByteArray& pcm, int rate, double frequency)
{
    const qsizetype frames = pcm.size() / static_cast<qsizetype>(sizeof(float));
    const qsizetype count = std::min<qsizetype>(rate / 2, frames / 2);
    if (count < 100) {
        return 0.0;
    }
    const auto* samples = reinterpret_cast<const float*>(pcm.constData());
    double real = 0.0;
    double imaginary = 0.0;
    for (qsizetype index = 0; index < count; ++index) {
        const double phase = kTau * frequency * static_cast<double>(index) / rate;
        const float value = samples[frames - count + index];
        real += value * std::cos(phase);
        imaginary += value * std::sin(phase);
    }
    return 2.0 * std::hypot(real, imaginary) / static_cast<double>(count);
}

// #7616: a mono-only output (a Bluetooth hands-free link) is written the
// average of the stereo mix, and its byte budget counts mono frames. A device
// change retries an RX open that failed, but not after a deliberate stop.
void monoDeviceAndRetry()
{
    {
        constexpr int kRate = 24000;
        constexpr qsizetype kMonoFrameBytes = static_cast<qsizetype>(sizeof(float));
        Fixture fixture(kRate);
        AudioEngineRatesTestAccess::deviceChannels(fixture.engine, 1);
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {kRate, PcmLayout::Stereo});
        constexpr int kTicks = 100;
        for (int tick = 0; tick < kTicks; ++tick) {
            feed(fixture.engine, producer, tone(kRate, kRate / 100, tick * (kRate / 100)));
            // The device reports its free space in mono frames: 10 ms of them.
            AudioEngineRatesTestAccess::drain(fixture.engine, kRate / 100 * kMonoFrameBytes);
        }
        const qsizetype steadyFrames = fixture.output.data().size() / kMonoFrameBytes;
        std::printf("mono device: %lld frames written for %d produced\n",
                    static_cast<long long>(steadyFrames), kTicks * kRate / 100);
        check(steadyFrames >= kTicks * kRate / 100 * 9 / 10,
              "a mono device's byte budget drains a mono frame per producer frame");
        for (int tick = 0; tick < 8; ++tick) {
            AudioEngineRatesTestAccess::drain(fixture.engine, kRate * kMonoFrameBytes);
        }
        const QByteArray output = fixture.output.data();
        const auto* samples = reinterpret_cast<const float*>(output.constData());
        const bool allFinite = std::all_of(samples, samples + output.size() / kMonoFrameBytes,
                                           [](float value) { return std::isfinite(value); });
        const double left = monoAmplitude(output, kRate, 1000);
        const double right = monoAmplitude(output, kRate, 2300);
        std::printf("mono device: 1000 Hz %.4f (L 0.30), 2300 Hz %.4f (R 0.17)\n", left, right);
        check(allFinite && output.size() % kMonoFrameBytes == 0
                  && output.size() / kMonoFrameBytes <= kTicks * kRate / 100,
              "a mono device is written whole mono frames, never interleaved stereo");
        check(std::abs(left - 0.15) < 0.015 && std::abs(right - 0.085) < 0.01,
              "a mono device plays (L+R)/2 of the stereo mix");
        check(fixture.engine.rxDeviceChannelCount() == 1,
              "diagnostics read the mono device's channel count");
        AudioEngineRatesTestAccess::closeSink(fixture.engine);
        check(fixture.engine.rxDeviceChannelCount() == 2,
              "closing the RX sink resets the channel count to stereo");
    }
    {
        NegotiatingFixture fixture({24000});
        fixture.failedOpens = 2;
        check(!fixture.engine.startRxStream() && fixture.requestedRates.size() == 1,
              "the RX open fails");
        fixture.engine.setOutputDevice(QAudioDevice{}, AudioDeviceSelection::Fallback);
        check(fixture.requestedRates.size() == 2,
              "a device change retries an RX open that failed");
        fixture.engine.stopRxStream();
        fixture.engine.setOutputDevice(QAudioDevice{}, AudioDeviceSelection::Fallback);
        check(fixture.requestedRates.size() == 2,
              "after a deliberate stop, a device change leaves RX stopped");
    }
}

void negotiationLifetimeAndCoalescing()
{
    for (int staleCase = 0; staleCase < 4; ++staleCase) {
        NegotiatingFixture fixture({24000, 48000});
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
        feed(fixture.engine, producer, tone(48000, 480));
        if (staleCase == 0) {
            producer.invalidate();
        } else if (staleCase == 1) {
            producer.setFormat({24000, PcmLayout::Stereo});
        } else if (staleCase == 2) {
            AudioEngineRatesTestAccess::replaceSinkGeneration(fixture.engine);
        } else {
            AudioEngineRatesTestAccess::closeSink(fixture.engine);
        }
        fixture.dispatch();
        check(fixture.requestedRates.isEmpty(),
              "revoked lease, changed format, replaced sink or stop cancels queued negotiation");
    }
    NegotiatingFixture fixture({24000, 48000});
    PcmProducer producer;
    producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
    feed(fixture.engine, producer, tone(48000, 480));
    producer.setFormat({24000, PcmLayout::Stereo});
    feed(fixture.engine, producer, tone(24000, 240));
    producer.setFormat({48000, PcmLayout::Stereo});
    feed(fixture.engine, producer, tone(48000, 480));
    fixture.dispatch();
    check(fixture.requestedRates == QList<int>{48000} && fixture.deviceRate == 48000,
          "format churn coalesces to one current native48 request");

    const qsizetype nativeAttempts = fixture.requestedRates.size();
    producer.invalidate();
    fixture.tick(); // actual retirement can precede the replacement by an event turn
    fixture.dispatch();
    fixture.engine.feedAudioData({});
    fixture.dispatch();
    check(fixture.deviceRate == 48000 && fixture.requestedRates.size() == nativeAttempts,
          "retirement and empty ingress do not bounce a native48 speaker to24 during a source gap");
    producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
    feed(fixture.engine, producer, tone(48000, 480));
    fixture.dispatch();
    check(fixture.deviceRate == 48000 && fixture.requestedRates.size() == nativeAttempts,
          "replacement native48 epoch after a drained gap reuses the same speaker sink");

    producer.invalidate();
    fixture.engine.feedAudioData(bytes(tone(24000, 240)));
    fixture.dispatch();
    const auto legacy = AudioFormatNegotiator::buildLadder(
        AudioFormatNegotiator::hostTargetOs(), AudioFormatNegotiator::Direction::Output,
        {}, AudioFormatNegotiator::ResamplerPolicy::PreservePan).first().rate;
    check(AudioEngineRatesTestAccess::producerRate(fixture.engine) == 24000
          && fixture.deviceRate == legacy,
          "retired native48 route returns to the unchanged legacy24 speaker policy");

    AudioEngineRatesTestAccess::closeSink(fixture.engine);
    producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
    const qsizetype attempts = fixture.requestedRates.size();
    feed(fixture.engine, producer, tone(48000, 480));
    fixture.dispatch();
    check(fixture.requestedRates.size() == attempts,
          "PCM arrival cannot reopen an explicitly stopped speaker");
    check(AudioEngineRatesTestAccess::openSink(fixture.engine, 48000)
          && fixture.deviceRate == 48000,
          "an explicit fresh sink open can retry the accepted producer domain");
}

void auxiliaryAcrossNegotiation()
{
    NegotiatingFixture fixture({24000, 48000});
    fixture.engine.setKiwiSdrAudioSourceEnabled(kKiwiId, true);
    check(AudioEngineRatesTestAccess::prepareKiwi(fixture.engine),
          "auxiliary processing initializes before speaker transition");
    PcmProducer auxiliary;
    auxiliary.start(PcmPurpose::Auxiliary);
    quint64 offset = 0;
    for (int packet = 0; packet < 40; ++packet) {
        fixture.engine.feedKiwiPcmFrame(kKiwiId,
            *auxiliary.produce(tone(24000, 240, offset, 700, 3200)));
        offset += 240;
    }
    const qsizetype queued = AudioEngineRatesTestAccess::kiwiBytes(fixture.engine, kKiwiId);
    PcmProducer main;
    main.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
    feed(fixture.engine, main, QVector<float>(960, 0.0f));
    fixture.dispatch();
    check(queued > 0 && AudioEngineRatesTestAccess::kiwiBytes(fixture.engine, kKiwiId) == queued,
          "speaker rate change preserves admitted auxiliary24 producer samples");
    fixture.capture();
    for (int tick = 0; tick < 100; ++tick) {
        feed(fixture.engine, main, tone(48000, 480, tick * 480, 15000, 1000));
        fixture.engine.feedKiwiPcmFrame(kKiwiId,
            *auxiliary.produce(tone(24000, 240, offset, 700, 3200)));
        offset += 240;
        fixture.tick();
    }
    const QByteArray aux = fixture.captured(QStringLiteral("post"), QStringLiteral("kiwi"), kKiwiId);
    check(finite(aux) && amplitude(aux, 48000, 0, 700) > 0.27
          && amplitude(aux, 48000, 1, 3200) > 0.15
          && amplitude(aux, 48000, 1, 700) < 0.002,
          "admitted auxiliary24 retains stereo layout and frequencies at renegotiated48");
    check(AudioEngineRatesTestAccess::recordedCwRate(fixture.engine) == 24000
          && fixture.streamEvents == 0,
          "speaker-only reopen leaves fixed CW recording and whole-stream lifecycle unchanged");
}

void transitionsAndRejection()
{
    Fixture fixture(48000);
    fixture.capture();
    PcmProducer producer;
    producer.start();
    const PcmFrame first = *producer.produce(tone(24000, 240));
    fixture.engine.feedPcmFrame(first);
    const qsizetype queued = AudioEngineRatesTestAccess::rawBytes(fixture.engine);
    fixture.engine.feedPcmFrame(first);
    fixture.engine.feedPcmFrame(PcmFrame{});
    check(queued == 240 * kFrameBytes
          && AudioEngineRatesTestAccess::rawBytes(fixture.engine) == queued,
          "duplicate and invalid frames never enter the queue");
    check(fixture.captured(QStringLiteral("raw")).size() == queued,
          "duplicate first frame cannot reset and replace the queue as a second feed");
    fixture.engine.feedAudioData(bytes(tone(24000, 240)));
    check(AudioEngineRatesTestAccess::rawBytes(fixture.engine) == queued
          && fixture.captured(QStringLiteral("raw")).size() == queued,
          "legacy callback cannot double-feed a speaker route owned by typed PCM");
    check(!producer.produce({std::numeric_limits<float>::quiet_NaN(), 0.0f})
          && !producer.produce({0.0f})
          && !producer.setFormat({44100, PcmLayout::Stereo}),
          "malformed samples and unsupported producer rate are refused");

    PcmProducer competing;
    competing.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
    feed(fixture.engine, competing, tone(48000, 480));
    check(AudioEngineRatesTestAccess::rawBytes(fixture.engine) == queued
          && AudioEngineRatesTestAccess::producerRate(fixture.engine) == 24000,
          "a second live producer cannot take over the speaker route");

    const PcmFrame next = *producer.produce(tone(24000, 240, 240));
    fixture.engine.feedPcmFrame(next);
    const qsizetype orderedBytes = AudioEngineRatesTestAccess::rawBytes(fixture.engine);
    fixture.engine.feedPcmFrame(next);
    fixture.engine.feedPcmFrame(first);
    check(orderedBytes == 2 * queued
          && AudioEngineRatesTestAccess::rawBytes(fixture.engine) == orderedBytes
          && fixture.captured(QStringLiteral("raw")).size() == orderedBytes,
          "midstream duplicates and older same-epoch frames are rejected before any feed");

    producer.setFormat({48000, PcmLayout::Stereo});
    feed(fixture.engine, producer, QVector<float>(960, 0.0f));
    check(AudioEngineRatesTestAccess::rawBytes(fixture.engine) == 480 * kFrameBytes
          && AudioEngineRatesTestAccess::producerRate(fixture.engine) == 48000,
          "format change replaces queued samples and producer rate together");
    fixture.engine.feedPcmFrame(first);
    check(AudioEngineRatesTestAccess::rawBytes(fixture.engine) == 480 * kFrameBytes,
          "old-format frame cannot enter the new-format queue");
    fixture.tick();
    check(fixture.output.data() == QByteArray(480 * kFrameBytes, '\0'),
          "format transition discards old waveform and resampler tail");

    feed(fixture.engine, producer, tone(48000, 960));
    const PcmFrame discontinuity = *producer.produce(QVector<float>(960, 0.0f), 4800, true);
    fixture.engine.feedPcmFrame(discontinuity);
    check(AudioEngineRatesTestAccess::rawBytes(fixture.engine) == 480 * kFrameBytes,
          "discontinuity flushes pending raw input before admitting new samples");
    fixture.tick();
    check(fixture.output.data().right(480 * kFrameBytes) == QByteArray(480 * kFrameBytes, '\0'),
          "discontinuity does not replay pre-gap processing state");

    feed(fixture.engine, producer, tone(48000, 480));
    producer.invalidate();
    fixture.tick();
    check(AudioEngineRatesTestAccess::rawBytes(fixture.engine) == 0
          && AudioEngineRatesTestAccess::outputBytes(fixture.engine) == 0,
          "disconnect revocation flushes queues without another producer frame");
    producer.start();
    feed(fixture.engine, producer, tone(24000, 240));
    check(AudioEngineRatesTestAccess::producerRate(fixture.engine) == 24000,
          "reconnected producer returns to its declared 24 kHz domain");
    producer.invalidate();
    feed(fixture.engine, competing, tone(48000, 480, 480));
    check(AudioEngineRatesTestAccess::producerRate(fixture.engine) == 48000
          && AudioEngineRatesTestAccess::rawBytes(fixture.engine) == 480 * kFrameBytes,
          "replacement producer is accepted after prior lease revocation");
}

void speakerBurstRecovery(int capMs, int expectedPrefillMs)
{
    constexpr int kRate = 24000;
    constexpr int kBlock = 128;
    constexpr qsizetype kPeriod = kRate / 50 * kFrameBytes;
    Fixture fixture(kRate);
    fixture.engine.setRxBufferCapMs(100);
    fixture.engine.setReceiveJitterBuffer(90, 0);
    fixture.engine.setRxBufferCapMs(capMs);
    PcmProducer producer;
    producer.start(PcmPurpose::Speaker, -1, {kRate, PcmLayout::Stereo});
    for (int tick = 0; tick < 220; ++tick) {
        fixture.tick();
    }
    check(fixture.engine.rxBufferUnderrunCount() == 0,
          "waiting for the first packet is not speaker starvation");

    // Release one device period at a time, through 80 ms at the default cap.
    const int blocks = (expectedPrefillMs * kRate / 1000 + kBlock - 1) / kBlock;
    const qsizetype burst = blocks * kBlock * kFrameBytes;
    const auto drain = [&](qsizetype queued) {
        AudioEngineRatesTestAccess::drainWithPlayback(fixture.engine, burst - queued, queued);
    };
    for (int block = 0; block < blocks; ++block) {
        feed(fixture.engine, producer, tone(kRate, kBlock, block * kBlock));
        drain(0);
        check(fixture.output.size() == (block + 1 == blocks ? burst : 0),
              "start only when enough complete stereo blocks are queued");
    }
    for (int elapsed = 20; elapsed < expectedPrefillMs; elapsed += 20) {
        drain(burst - elapsed / 20 * kPeriod);
    }
    check(fixture.engine.rxBufferUnderrunCount() == 0,
          "device audio covers a burst gap without restarting prefill");
    drain(0);
    drain(0);
    feed(fixture.engine, producer, tone(kRate, kBlock));
    drain(0);
    check(fixture.engine.rxBufferUnderrunCount() == 1 && fixture.output.size() == burst,
          "count starvation once and hold a lone 5 ms block during recovery");
    feed(fixture.engine, producer, tone(kRate, (blocks - 1) * kBlock, kBlock));
    drain(0);
    check(fixture.output.size() == 2 * burst, "resume with all samples after refill");
}

void queueBudgetsAndDeviceTransitions()
{
    speakerBurstRecovery(50, 40);
    speakerBurstRecovery(100, 90);
    speakerBurstRecovery(400, 90);
    for (int rate : {24000, 48000}) {
        Fixture fixture(rate);
        fixture.engine.setReceiveJitterBuffer(200, 400);
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {rate, PcmLayout::Stereo});
        feed(fixture.engine, producer, tone(rate, rate / 5));
        AudioEngineRatesTestAccess::drainWithPlayback(fixture.engine, rate / 5 * kFrameBytes, 0);
        const qsizetype initial = fixture.output.data().size();
        check(initial == rate / 5 * kFrameBytes, "initial prefill can move entirely into the playback device");
        AudioEngineRatesTestAccess::drainWithPlayback(fixture.engine,
            rate / 100 * kFrameBytes, rate * 19 / 100 * kFrameBytes);
        feed(fixture.engine, producer, tone(rate, rate / 100));
        AudioEngineRatesTestAccess::drainWithPlayback(fixture.engine,
            rate / 100 * kFrameBytes, rate * 18 / 100 * kFrameBytes);
        check(fixture.output.data().size() == initial + rate / 100 * kFrameBytes,
              "empty software queue does not restart prefill while the device is still playing");
        AudioEngineRatesTestAccess::drainWithPlayback(fixture.engine, rate / 100 * kFrameBytes, 0);
        const qsizetype afterStarvation = fixture.output.data().size();
        feed(fixture.engine, producer, tone(rate, rate / 10));
        fixture.tick();
        check(fixture.output.data().size() == afterStarvation,
              "actual device and software starvation restarts bounded stereo prefill");
    }
    // Without jitter prefill (e.g. single-receiver IC-705 at 48 kHz), an empty
    // software queue while the audio sink still holds queued playback audio is
    // not an underrun; only empty software AND empty device queue count.
    for (int rate : {24000, 48000}) {
        Fixture fixture(rate);
        const quint64 before = fixture.engine.rxBufferUnderrunCount();
        fixture.tick();
        check(fixture.engine.rxBufferUnderrunCount() == before,
              "an open speaker awaiting its first write cannot underrun");
        AudioEngineRatesTestAccess::drainWithPlayback(
            fixture.engine, rate / 100 * kFrameBytes, rate / 10 * kFrameBytes);
        check(fixture.engine.rxBufferUnderrunCount() == before,
              "empty software queue while playback sink holds audio does not count as underrun");
        AudioEngineRatesTestAccess::drainWithPlayback(
            fixture.engine, rate / 100 * kFrameBytes, 0);
        check(fixture.engine.rxBufferUnderrunCount() == before + 1,
              "empty software and empty playback sink still increments underrun count");
        fixture.tick();
        check(fixture.engine.rxBufferUnderrunCount() == before + 1,
              "empty polls during the same interruption count only once");
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {rate, PcmLayout::Stereo});
        feed(fixture.engine, producer, tone(rate, rate / 100));
        fixture.tick();
        fixture.tick();
        check(fixture.engine.rxBufferUnderrunCount() == before + 2,
              "a successful write re-arms underrun reporting");
        feed(fixture.engine, producer, tone(rate, rate / 100));
        fixture.tick();
        producer.invalidate();
        AudioEngineRatesTestAccess::drainWithPlayback(
            fixture.engine, rate / 100 * kFrameBytes, rate / 100 * kFrameBytes);
        fixture.tick();
        check(fixture.engine.rxBufferUnderrunCount() == before + 2,
              "retiring a speaker stream is not an interruption");
    }
    for (int rate : {24000, 48000}) {
        Fixture fixture(rate);
        fixture.engine.setRxBufferCapMs(100);
        fixture.engine.setReceiveJitterBuffer(200, 400);
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {rate, PcmLayout::Stereo});
        feed(fixture.engine, producer, tone(rate, rate / 10));
        fixture.tick();
        check(fixture.output.data().isEmpty(), "shared jitter buffer waits for its initial stereo prefill");
        feed(fixture.engine, producer, tone(rate, rate / 10, rate / 10));
        fixture.tick();
        for (int tick = 1; tick < 100; ++tick) {
            if (tick % 20 == 0) {
                feed(fixture.engine, producer, tone(rate, rate / 5, rate / 5 * (tick / 20)));
            }
            fixture.tick();
        }
        check(fixture.output.data().size() == rate * kFrameBytes,
              "one shared stereo clock plays continuously across repeated 200 ms delivery gaps");
        const auto beforeRefill = fixture.output.data().size();
        fixture.tick(); // drain empty: one starvation incident, then refill
        feed(fixture.engine, producer, tone(rate, rate / 10));
        fixture.tick();
        check(fixture.output.data().size() == beforeRefill,
              "a starved stereo stream refills before resuming playback");
        feed(fixture.engine, producer, tone(rate, rate / 10));
        fixture.tick();
        check(fixture.output.data().size() == beforeRefill + rate / 100 * kFrameBytes,
              "refill resumes both channels together");
        feed(fixture.engine, producer, tone(rate, rate * 3 / 5));
        check(AudioEngineRatesTestAccess::rawBytes(fixture.engine) <= rate * kFrameBytes * 4 / 10,
              "network jitter buffering bounds accumulated stereo backlog to its cap");
        fixture.engine.setReceiveJitterBuffer(0, 0);
        fixture.finish();
    }
    // Single-receiver Icom LAN feeds 24 kHz stereo PCM into a 48 kHz speaker
    // sink. Simulate periodic 150 ms Wi-Fi stalls every 500 ms with 150 ms
    // arrival bursts against the default 100 ms user AudioBufferMs: with the
    // 200/400 ms playout policy active, playback stays continuous with zero
    // underruns even when the sink itself holds up to 250 ms (macOS CoreAudio).
    {
        Fixture fixture(48000);
        fixture.engine.setRxBufferCapMs(100);
        fixture.engine.setReceiveJitterBuffer(200, 400);
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {24000, PcmLayout::Stereo});
        constexpr qsizetype kSinkCapacityBytes = 48000 * 250 / 1000 * kFrameBytes;
        constexpr qsizetype kTickOutBytes = 48000 / 100 * kFrameBytes;
        qsizetype sinkQueued = 0;
        int sampleOffset = 0;
        const quint64 initialUnderruns = fixture.engine.rxBufferUnderrunCount();
        // Prefill phase: 20 ms arrivals until 200 ms is buffered.
        for (int tick = 0; tick < 20; ++tick) {
            if (tick % 2 == 0) {
                feed(fixture.engine, producer, tone(24000, 480, sampleOffset));
                sampleOffset += 480;
            }
            const qsizetype beforeOut = fixture.output.data().size();
            AudioEngineRatesTestAccess::drainWithPlayback(
                fixture.engine, kSinkCapacityBytes - sinkQueued, sinkQueued);
            sinkQueued += fixture.output.data().size() - beforeOut;
            sinkQueued = std::max<qsizetype>(0, sinkQueued - kTickOutBytes);
        }
        check(sinkQueued > 0, "24->48 kHz jitter prefill primes the playback sink");
        // Run 4 consecutive 500 ms cycles at exact real-time cadence: each cycle
        // stalls for 150 ms (ticks 0..14), bursts 160 ms at tick 15, then
        // resumes 20 ms arrivals on ticks 17, 19, ..., 49 (160 + 340 = 500 ms).
        for (int cycle = 0; cycle < 4; ++cycle) {
            for (int tick = 0; tick < 50; ++tick) {
                if (tick == 15) {
                    feed(fixture.engine, producer, tone(24000, 24000 * 160 / 1000, sampleOffset));
                    sampleOffset += 24000 * 160 / 1000;
                } else if (tick > 15 && tick % 2 == 1) {
                    feed(fixture.engine, producer, tone(24000, 480, sampleOffset));
                    sampleOffset += 480;
                }
                const qsizetype beforeOut = fixture.output.data().size();
                AudioEngineRatesTestAccess::drainWithPlayback(
                    fixture.engine, kSinkCapacityBytes - sinkQueued, sinkQueued);
                sinkQueued += fixture.output.data().size() - beforeOut;
                check(sinkQueued >= kTickOutBytes,
                      "200/400 ms playout cushion absorbs 150 ms Wi-Fi stalls without starving the sink");
                sinkQueued = std::max<qsizetype>(0, sinkQueued - kTickOutBytes);
            }
        }
        check(fixture.engine.rxBufferUnderrunCount() == initialUnderruns,
              "repeated 150 ms Wi-Fi stalls produce zero RX underruns under 200/400 ms playout");
        fixture.engine.setReceiveJitterBuffer(0, 0);
        fixture.finish();
    }
    for (int producerRate : {24000, 48000}) {
        Fixture fixture(44100);
        fixture.engine.setRxBufferCapMs(100);
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {producerRate, PcmLayout::Stereo});
        feed(fixture.engine, producer, tone(producerRate, producerRate / 4));
        AudioEngineRatesTestAccess::drain(fixture.engine, 0);
        const qsizetype rawFrames =
            AudioEngineRatesTestAccess::rawBytes(fixture.engine) / kFrameBytes;
        const qsizetype outputFrames =
            AudioEngineRatesTestAccess::outputBytes(fixture.engine) / kFrameBytes;
        const qsizetype queuedProducerFrames = rawFrames
            + (outputFrames * producerRate + fixture.deviceRate - 1) / fixture.deviceRate;
        check(queuedProducerFrames <= producerRate / 10
                  && queuedProducerFrames >= producerRate * 94 / 1000,
              "combined queue cap uses producer duration and retains the bounded tail");
        const AudioEngine::ReceivePresentationAudioQueues queues =
            fixture.engine.receivePresentationAudioQueues();
        check(std::abs(queues.flexRawBufferMs + queues.flexOutputBufferMs
                  - queuedProducerFrames * 1000 / producerRate) <= 1,
              "combined queue diagnostics report each rate domain in milliseconds");
        fixture.engine.setRxBufferCapMs(1000);
        fixture.engine.setReceivePresentationDelays(100, 0);
        feed(fixture.engine, producer, tone(producerRate, producerRate / 5, producerRate / 4));
        fixture.tick();
        check(fixture.engine.receivePresentationAudioQueues().flexRawBufferMs >= 100,
              "presentation delay retains the configured producer duration");

        const qsizetype producerBytes = AudioEngineRatesTestAccess::rawBytes(fixture.engine);
        AudioEngineRatesTestAccess::deviceRate(fixture.engine, 24000);
        fixture.deviceRate = 24000;
        check(AudioEngineRatesTestAccess::rawBytes(fixture.engine) == producerBytes
              && AudioEngineRatesTestAccess::outputBytes(fixture.engine) == 0,
              "device format transition preserves producer bytes and discards old device bytes");
        check(AudioEngineRatesTestAccess::producerRate(fixture.engine) == producerRate
              && AudioEngineRatesTestAccess::outputRate(fixture.engine) == 24000,
              "device renegotiation retains the producer rate");
        fixture.engine.setReceivePresentationDelays(0, 0);
        fixture.finish(); // consume the producer-domain samples preserved above
        const qsizetype before = fixture.output.data().size();
        for (int tick = 0; tick < 100; ++tick) {
            feed(fixture.engine, producer, tone(producerRate, producerRate / 100,
                static_cast<quint64>(tick * (producerRate / 100))));
            fixture.tick();
        }
        fixture.finish();
        const QByteArray changed = fixture.output.data().mid(before);
        check(std::abs(changed.size() / kFrameBytes - 24000) <= 512
              && amplitude(changed, 24000, 0, 1000) > 0.27,
              "remaining producer continues at the new device rate without retiming");
    }
}

void revokedDelayReduction()
{
    for (bool nr2 : {false, true}) {
        Fixture fixture(48000);
        fixture.engine.setNr2Enabled(nr2);
        check(fixture.engine.nr2Enabled() == nr2, "retirement processing mode applies");
        fixture.engine.setReceivePresentationDelays(100, 0);
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {24000, PcmLayout::Stereo});
        feed(fixture.engine, producer, tone(24000, 2400));
        fixture.capture();
        producer.invalidate();
        fixture.engine.setReceivePresentationDelays(0, 0);
        check(fixture.captured(QStringLiteral("post")).isEmpty(),
              "delay reduction cannot process or publish a revoked PCM lease");
        check(AudioEngineRatesTestAccess::rawBytes(fixture.engine) == 0
                  && AudioEngineRatesTestAccess::outputBytes(fixture.engine) == 0,
              "delay reduction retires revoked source queues");
        fixture.finish();
        check(fixture.output.data().isEmpty(), "retired audio cannot reach the speaker");

        PcmProducer replacement;
        replacement.start(PcmPurpose::Speaker, -1, {24000, PcmLayout::Stereo});
        feed(fixture.engine, replacement, QVector<float>(4800, 0.0f));
        fixture.finish();
        const QByteArray output = fixture.output.data();
        const auto* samples = reinterpret_cast<const float*>(output.constData());
        double maxSample = 0.0;
        for (qsizetype sample = 0; sample < output.size() / sizeof(float); ++sample) {
            maxSample = std::max(maxSample, std::fabs(static_cast<double>(samples[sample])));
        }
        std::printf("revoked replacement bytes=%lld raw=%lld outputQueue=%lld maxSample=%g\n",
            static_cast<long long>(output.size()),
            static_cast<long long>(AudioEngineRatesTestAccess::rawBytes(fixture.engine)),
            static_cast<long long>(AudioEngineRatesTestAccess::outputBytes(fixture.engine)), maxSample);
        check(!output.isEmpty() && finite(output) && maxSample == 0.0,
              "replacement silence cannot carry the revoked source's converter history");
    }
}

enum class Effect { None, Eq, Nr2, Rn2, Nr4, Dfnr, Mnr };

const char* effectName(Effect effect)
{
    switch (effect) {
    case Effect::None: return "bypass";
    case Effect::Eq: return "EQ";
    case Effect::Nr2: return "NR2";
    case Effect::Rn2: return "RN2";
    case Effect::Nr4: return "NR4";
    case Effect::Dfnr: return "DFNR";
    case Effect::Mnr: return "MNR";
    }
    return "unknown";
}

bool enableEffect(AudioEngine& engine, Effect effect)
{
    switch (effect) {
    case Effect::None:
        return true;
    case Effect::Eq: {
        ClientEq::BandParams band;
        band.type = ClientEq::FilterType::LowPass;
        band.freqHz = 1800.0f;
        band.enabled = true;
        engine.clientEqRx()->setActiveBandCount(1);
        engine.clientEqRx()->setBand(0, band);
        engine.clientEqRx()->setMasterGain(0.5f);
        engine.clientEqRx()->setEnabled(true);
        return true;
    }
    case Effect::Nr2:
        engine.setNr2Enabled(true);
        return engine.nr2Enabled();
    case Effect::Rn2:
        engine.setRn2Enabled(true);
        engine.setRn2DryMix(0.5f);
        return engine.rn2Enabled();
    case Effect::Nr4:
        engine.setNr4Enabled(true);
        return engine.nr4Enabled();
    case Effect::Dfnr:
        engine.setDfnrEnabled(true);
        return engine.dfnrEnabled();
    case Effect::Mnr:
#ifdef Q_OS_MACOS
        engine.setMnrEnabled(true);
        return engine.mnrEnabled();
#else
        return false;
#endif
    }
    return false;
}

void rawOverflowFade()
{
    for (int producerRate : {24000, 48000}) {
        for (int deviceRate : {24000, 44100, 48000}) {
            for (int overflowFrames : {128, producerRate / 50 - 1, producerRate / 50 + 1}) {
                Fixture fixture(deviceRate);
                PcmProducer producer;
                producer.start(PcmPurpose::Speaker, -1, {producerRate, PcmLayout::Stereo});
                for (int packet = 0; packet < 20; ++packet) {
                    feed(fixture.engine, producer, QVector<float>(producerRate / 100 * 2, 0.25f));
                    fixture.tick();
                }
                fixture.finish();
                fixture.output.buffer().clear();
                fixture.output.seek(0);
                fixture.engine.setRxBufferCapMs(100);
                check(AudioEngineRatesTestAccess::outputBytes(fixture.engine) == 0,
                      "raw-only overflow begins without processed output");
                feed(fixture.engine, producer,
                     QVector<float>((producerRate / 10 + overflowFrames) * 2, 0.25f));
                fixture.finish();
                const QByteArray output = fixture.output.data();
                check(!output.isEmpty() && finite(output), "raw overflow retains finite speaker audio");
                const auto* samples = reinterpret_cast<const float*>(output.constData());
                const double first = output.isEmpty() ? 0.0 : samples[0];
                const double expected = 0.25 / (deviceRate * 2 / 1000);
                const double peak = output.isEmpty() ? 0.0
                    : *std::max_element(samples, samples + output.size() / sizeof(float));
                std::printf("raw fade producer=%d device=%d overflow=%d frames=%lld first=%g expected=%g peak=%g\n",
                    producerRate, deviceRate, overflowFrames, static_cast<long long>(output.size() / kFrameBytes),
                    first, expected, peak);
                check(first > 0.0 && first <= expected * 1.05 && peak > 0.24,
                      "the retained raw-only speaker tail receives the existing fade");
                check(output.size() / kFrameBytes <= deviceRate / 10,
                      "raw-only overflow retains at most the configured 100 ms");
            }
        }
    }
}

void delayedOverflowBounded()
{
    // An overflow while a presentation delay holds raw audio cuts only the
    // oldest excess; the held delay is neither drained through DSP nor
    // emitted to the post-DSP taps ahead of schedule.
    for (Effect effect : {Effect::None, Effect::Rn2}) {
        for (int delayMs : {500, 2000}) {
            Fixture fixture(48000);
            fixture.engine.setRxBufferCapMs(100);
            if (!enableEffect(fixture.engine, effect)) {
                continue;
            }
            AudioEngineRatesTestAccess::prepareKiwi(fixture.engine);
            fixture.engine.setReceivePresentationDelays(delayMs, 0, {});
            PcmProducer producer;
            producer.start(PcmPurpose::Speaker, -1, {24000, PcmLayout::Stereo});
            quint64 phase = 0;
            for (int packet = 0; packet < delayMs / 10 + 30; ++packet) {
                feed(fixture.engine, producer, tone(24000, 240, phase));
                phase += 240;
                fixture.tick();
            }
            fixture.capture();
            const qsizetype heldFrames =
                AudioEngineRatesTestAccess::rawBytes(fixture.engine) / kFrameBytes;
            const int capFrames = 24000 * (delayMs + 100) / 1000;
            const int burstFrames = capFrames + 24000 * 50 / 1000 - int(heldFrames);
            feed(fixture.engine, producer, tone(24000, burstFrames, phase));
            const qsizetype rawFrames =
                AudioEngineRatesTestAccess::rawBytes(fixture.engine) / kFrameBytes;
            const qsizetype outputFrames =
                AudioEngineRatesTestAccess::outputBytes(fixture.engine) / kFrameBytes;
            const qsizetype postFrames =
                fixture.captured(QStringLiteral("post")).size() / kFrameBytes;
            std::printf("delayed overflow %s delay=%d held=%lld raw=%lld output=%lld post=%lld\n",
                effectName(effect), delayMs, static_cast<long long>(heldFrames),
                static_cast<long long>(rawFrames), static_cast<long long>(outputFrames),
                static_cast<long long>(postFrames));
            check(rawFrames >= 24000 * delayMs / 1000,
                  "overflow keeps the presentation delay held as raw input");
            check(postFrames > 0 && postFrames <= 48000 * 100 / 1000,
                  "overflow processes only the excess and its fade tail through DSP");
            check(rawFrames + (outputFrames * 24000 + 47999) / 48000 <= capFrames,
                  "overflow restores the combined presentation cap");
        }
    }
}

void boundedNrTrim()
{
    for (Effect effect : {Effect::Rn2, Effect::Dfnr}) {
        for (int producerRate : {24000, 48000}) {
            for (bool presentation : {true, false}) {
                bool supported = true;
                const auto render = [&](bool stalled) {
                    Fixture fixture(producerRate);
                    PcmProducer producer;
                    producer.start(PcmPurpose::Speaker, -1, {producerRate, PcmLayout::Stereo});
                    feed(fixture.engine, producer, QVector<float>(256, 0.0f));
                    fixture.finish();
                    if (!enableEffect(fixture.engine, effect)) {
                        supported = false;
                        return QByteArray{};
                    }
#ifdef HAVE_DFNR
                    if (effect == Effect::Dfnr) {
                        fixture.engine.setDfnrAttenLimit(0.0f);
                    }
#endif
                    if (stalled && presentation) {
                        fixture.engine.setReceivePresentationDelays(5000, 0, {});
                    }
                    const int frames = producerRate * (presentation ? 4 : 9) / (presentation ? 1 : 10) + 128;
                    for (int offset = 0; offset < frames;) {
                        const int count = std::min(producerRate / 50, frames - offset);
                        feed(fixture.engine, producer, QVector<float>(count * 2, 0.0f));
                        offset += count;
                        if (!stalled) {
                            AudioEngineRatesTestAccess::drain(fixture.engine,
                                producerRate / 50 * kFrameBytes);
                        }
                    }
                    if (stalled) {
                        check(AudioEngineRatesTestAccess::rawBytes(fixture.engine)
                                  == frames * kFrameBytes,
                              "stalled NR trim starts with the intended queued raw backlog");
                        if (presentation) {
                            fixture.engine.setReceivePresentationDelays(0, 0, {});
                        } else {
                            fixture.engine.setRxBufferCapMs(50);
                            AudioEngineRatesTestAccess::drain(fixture.engine, 0);
                        }
                        const qsizetype visible = AudioEngineRatesTestAccess::rawBytes(fixture.engine)
                            + AudioEngineRatesTestAccess::outputBytes(fixture.engine);
                        check(visible <= (presentation ? 0 : producerRate / 20 * kFrameBytes),
                              "the requested visible queue reduction is actually complete");
                    }
                    fixture.output.buffer().clear();
                    fixture.output.seek(0);
                    for (int packet = 0; packet < 40; ++packet) {
                        feed(fixture.engine, producer, tone(producerRate, producerRate / 100,
                            packet * (producerRate / 100), 1700, 2300));
                        fixture.tick();
                    }
                    fixture.finish();
                    return fixture.output.data();
                };
                const QByteArray expected = render(false);
                const QByteArray trimmed = supported ? render(true) : QByteArray{};
                if (!supported) {
                    std::printf("bounded NR %s producer=%d unavailable; case skipped\n",
                        effectName(effect), producerRate);
                    continue;
                }
                const double reference = amplitude(expected, producerRate, 0, 1700);
                const double actual = amplitude(trimmed, producerRate, 0, 1700);
                std::printf("bounded NR %s producer=%d presentation=%d reference=%g actual=%g frames=%lld\n",
                    effectName(effect), producerRate, presentation, reference, actual,
                    static_cast<long long>(trimmed.size() / kFrameBytes));
                check(finite(trimmed) && reference > 0.01 && actual >= reference * 0.9,
                      "fresh speaker audio cannot remain behind an NR-owned old backlog");
            }
        }
    }
}

void steadyOutputOverflowFade()
{
    const auto maxDelta = [](const QByteArray& pcm) {
        const auto* samples = reinterpret_cast<const float*>(pcm.constData());
        double maximum = 0.0;
        for (qsizetype index = 2; index < pcm.size() / sizeof(float); index += 2) {
            maximum = std::max(maximum,
                std::fabs(static_cast<double>(samples[index]) - samples[index - 2]));
        }
        return maximum;
    };
    for (int deviceRate : {24000, 48000, 192000}) {
        Fixture fixture(deviceRate);
        const qsizetype capFrames = deviceRate / 10;
        const qsizetype burstFrames = deviceRate * 128 / 24000;
        const QByteArray burst = bytes(QVector<float>(burstFrames * 2, 0.25f));
        AudioEngineRatesTestAccess::appendOutput(fixture.engine,
            bytes(QVector<float>((capFrames + burstFrames) * 2, 0.25f)));
        AudioEngineRatesTestAccess::trimMain(fixture.engine, 2400 * kFrameBytes);
        const QByteArray first = AudioEngineRatesTestAccess::outputPcm(fixture.engine);
        AudioEngineRatesTestAccess::appendOutput(fixture.engine, burst);
        AudioEngineRatesTestAccess::trimMain(fixture.engine, 2400 * kFrameBytes);
        const QByteArray second = AudioEngineRatesTestAccess::outputPcm(fixture.engine);
        check(first.size() == capFrames * kFrameBytes
                  && second.size() == first.size(),
              "repeated steady overflow retains the same bounded speaker tail");
        check(finite(first) && finite(second), "overflow fade stays finite");
        check(!first.isEmpty() && reinterpret_cast<const float*>(first.constData())[0] < 0.25f,
              "overflow still applies the existing playback fade");
        const double firstStep = maxDelta(first);
        const double secondStep = maxDelta(second);
        std::printf("steady overflow device=%d firstStep=%g secondStep=%g\n",
            deviceRate, firstStep, secondStep);
        check(first == second && secondStep <= firstStep + 1.0e-7,
              "one overflow cannot compound the fade into a sharper transition");
    }
}

// Replay genuine contiguous input with and without delayed device draining.
// Post-DSP samples must match even when the speaker backlog has to be dropped.
void overflowPreservesDspHistory()
{
    const QByteArray capturedPcm = qUncompress(QByteArray::fromBase64(kRxOverflowCapture));
    check(capturedPcm.size() == 24 * 128 * kFrameBytes, "captured packet fixture decodes");
    for (Effect effect : {Effect::None, Effect::Eq, Effect::Nr2}) {
        for (int deviceRate : {24000, 44100, 48000}) {
            const auto render = [&](bool burst) {
                Fixture fixture(deviceRate);
                fixture.engine.setRxBufferCapMs(100);
                PcmProducer producer;
                producer.start(PcmPurpose::Speaker, -1, {24000, PcmLayout::Stereo});
                // Establish the typed producer before enabling its processing state.
                feed(fixture.engine, producer, QVector<float>(256, 0.0f));
                fixture.finish();
                check(enableEffect(fixture.engine, effect), "overflow effect enables");
                // Let the EQ's intentional per-block parameter ramp settle before
                // comparing histories under different drain block partitions.
                for (int packet = 0; packet < 64; ++packet) {
                    feed(fixture.engine, producer, QVector<float>(256, 0.0f));
                    fixture.finish();
                }
                const qsizetype beforePlayback = fixture.output.size();
                fixture.capture();
                for (int repeat = 0; repeat < 4; ++repeat) {
                    for (int packet = 0; packet < 24; ++packet) {
                        QVector<float> samples(256);
                        std::memcpy(samples.data(), capturedPcm.constData()
                            + packet * 128 * kFrameBytes, 128 * kFrameBytes);
                        feed(fixture.engine, producer, std::move(samples));
                        if (!burst) {
                            fixture.finish();
                        }
                        const qsizetype queued = AudioEngineRatesTestAccess::rawBytes(fixture.engine)
                            + AudioEngineRatesTestAccess::outputBytes(fixture.engine) * 24000 / deviceRate;
                        check(queued <= 2400 * kFrameBytes,
                              "combined raw and speaker-ready backlog stays within 100 ms");
                    }
                    if (burst) {
                        fixture.finish();
                    }
                }
                fixture.finish();
                const QByteArray processed = fixture.captured(QStringLiteral("post"));
                check(finite(fixture.output.data()), "overflow speaker output is finite stereo");
                if (burst) {
                    check(fixture.output.size() - beforePlayback
                              < 4 * capturedPcm.size() * deviceRate / 24000,
                          "overflow discards speaker backlog instead of growing latency");
                }
                return processed;
            };
            const QByteArray contiguous = render(false);
            const QByteArray burst = render(true);
            double maxDifference = 0.0;
            if (burst.size() == contiguous.size()) {
                const auto* expected = reinterpret_cast<const float*>(contiguous.constData());
                const auto* actual = reinterpret_cast<const float*>(burst.constData());
                for (qsizetype sample = 0; sample < burst.size() / sizeof(float); ++sample) {
                    maxDifference = std::max(maxDifference,
                        std::fabs(static_cast<double>(expected[sample]) - actual[sample]));
                }
            }
            std::printf("overflow effect=%s device=%d expectedBytes=%lld actualBytes=%lld maxDifference=%g\n",
                effectName(effect), deviceRate, static_cast<long long>(contiguous.size()),
                static_cast<long long>(burst.size()), maxDifference);
            // FFTW/SRC block partitions can differ by a few float rounding bits.
            check(!contiguous.isEmpty() && burst.size() == contiguous.size()
                      && maxDifference <= 1.0e-7,
                  "overflow advances every captured sample through unchanged DSP history");
        }
    }
    Fixture stalled(48000);
    stalled.engine.setRxBufferCapMs(100);
    PcmProducer producer;
    producer.start(PcmPurpose::Speaker, -1, {24000, PcmLayout::Stereo});
    feed(stalled.engine, producer, QVector<float>(256, 0.0f));
    stalled.finish();
    check(enableEffect(stalled.engine, Effect::Nr2), "stalled-sink NR2 enables");
    stalled.capture();
    constexpr int kPackets = 4096;
    QElapsedTimer elapsed;
    elapsed.start();
    qint64 maxFeedNs = 0;
    for (int packet = 0; packet < kPackets; ++packet) {
        QVector<float> samples(256);
        std::memcpy(samples.data(), capturedPcm.constData()
            + packet % 24 * 128 * kFrameBytes, 128 * kFrameBytes);
        const qint64 before = elapsed.nsecsElapsed();
        feed(stalled.engine, producer, std::move(samples));
        maxFeedNs = std::max(maxFeedNs, elapsed.nsecsElapsed() - before);
        if (packet % 100 == 0) {
            AudioEngineRatesTestAccess::drain(stalled.engine, 0);
        }
        check(AudioEngineRatesTestAccess::rawBytes(stalled.engine)
                  + AudioEngineRatesTestAccess::outputBytes(stalled.engine) / 2
                      <= 2400 * kFrameBytes,
              "long stalled sink cannot accumulate an unbounded raw or output backlog");
    }
    std::printf("overflow stalled_packets=%d virtual_ms=%g elapsed_ms=%lld max_feed_us=%g\n",
        kPackets, kPackets * 128.0 / 24.0, static_cast<long long>(elapsed.elapsed()),
        maxFeedNs / 1000.0);
    stalled.finish();
    check(stalled.captured(QStringLiteral("post")).size() == kPackets * 256 * kFrameBytes,
          "long stalled sink processes each received sample once without losing DSP history");

}

struct Rendered {
    bool enabled = false;
    QByteArray main;
    QByteArray kiwi;
    QByteArray final;
};

Rendered renderSources(int mainRate, Effect effect, bool mainEnabled, bool kiwiEnabled)
{
    Fixture fixture(48000);
    PcmProducer main;
    PcmProducer kiwi;
    if (mainEnabled) {
        main.start(PcmPurpose::Speaker, -1, {mainRate, PcmLayout::Stereo});
        feed(fixture.engine, main, QVector<float>(mainRate / 100 * 2, 0.0f));
        fixture.tick();
    }
    Rendered result;
    result.enabled = enableEffect(fixture.engine, effect);
    if (!result.enabled) {
        return result;
    }
    if (kiwiEnabled) {
        fixture.engine.setKiwiSdrAudioSourceEnabled(kKiwiId, true);
        check(AudioEngineRatesTestAccess::prepareKiwi(fixture.engine),
              "selected Kiwi effect initializes before audio is measured");
        kiwi.start(PcmPurpose::Auxiliary);
    }
    fixture.output.buffer().clear();
    fixture.output.seek(0);
    fixture.capture();
    QByteArray lineOut;
    fixture.engine.setRxVolume(1.0f);
    fixture.engine.setLineOutCaptureEnabled(true);
    QObject::connect(&fixture.engine, &AudioEngine::lineOutPcmReady, &fixture.engine,
        [&lineOut](const PcmFrame& frame, bool) { lineOut += bytes(frame.samples()); });
    quint64 kiwiOffset = 0;
    if (kiwiEnabled) {
        // Exercise the real 360 ms Kiwi prebuffer instead of defeating it.
        for (int packet = 0; packet < 40; ++packet) {
            fixture.engine.feedKiwiPcmFrame(kKiwiId,
                *kiwi.produce(tone(24000, 240, kiwiOffset, 700, 3200)));
            kiwiOffset += 240;
        }
    }
    for (int tick = 0; tick < 150; ++tick) {
        if (mainEnabled) {
            feed(fixture.engine, main, tone(mainRate, mainRate / 100,
                static_cast<quint64>(tick * (mainRate / 100))));
        }
        if (kiwiEnabled) {
            fixture.engine.feedKiwiPcmFrame(kKiwiId,
                *kiwi.produce(tone(24000, 240, kiwiOffset, 700, 3200)));
            kiwiOffset += 240;
        }
        fixture.tick();
    }
    fixture.finish();
    result.main = fixture.captured(QStringLiteral("post"));
    result.kiwi = fixture.captured(QStringLiteral("post"), QStringLiteral("kiwi"), kKiwiId);
    result.final = fixture.output.data();
    check(lineOut == result.final, "Line Out matches the final mixed main/Kiwi/effects playback sample for sample");
    return result;
}

bool samePcm(const QByteArray& lhs, const QByteArray& rhs)
{
    if (lhs.isEmpty() || lhs.size() != rhs.size()) {
        return false;
    }
    const auto* first = reinterpret_cast<const float*>(lhs.constData());
    const auto* second = reinterpret_cast<const float*>(rhs.constData());
    for (qsizetype index = 0; index < lhs.size() / static_cast<qsizetype>(sizeof(float)); ++index) {
        if (!std::isfinite(first[index]) || !std::isfinite(second[index])
            || std::abs(first[index] - second[index]) > 0.00002f) {
            return false;
        }
    }
    return true;
}

void kiwiOverflowPreservesDspHistory()
{
    constexpr int kRate = 24000;
    constexpr int kPacketFrames = 240;
    for (bool legacy : {true, false}) {
        for (int deviceRate : {24000, 44100, 48000}) {
            for (Effect effect : {Effect::None, Effect::Eq, Effect::Nr2}) {
                const auto render = [&](bool burst) {
                    Fixture fixture(deviceRate);
                    const QString sourceId = legacy ? QString() : kKiwiId;
                    PcmProducer producer;
                    if (legacy) {
                        fixture.engine.setKiwiSdrAudioEnabled(true);
                    } else {
                        fixture.engine.setKiwiSdrAudioSourceEnabled(sourceId, true);
                        check(producer.start(PcmPurpose::Auxiliary), "Kiwi overflow producer starts");
                    }
                    const auto submit = [&](const QVector<float>& samples) {
                        if (legacy) {
                            fixture.engine.feedKiwiSdrAudioData(bytes(samples));
                        } else {
                            fixture.engine.feedKiwiPcmFrame(sourceId, *producer.produce(samples));
                        }
                    };
                    submit(QVector<float>(2 * kPacketFrames, 0.0f));
                    check(enableEffect(fixture.engine, effect), "Kiwi overflow effect enables");
                    check(AudioEngineRatesTestAccess::prepareKiwi(fixture.engine),
                          "Kiwi overflow processing state initializes");
                    for (int packet = 0; packet < 64; ++packet) {
                        submit(QVector<float>(2 * kPacketFrames, 0.0f));
                        fixture.tick();
                    }
                    fixture.finish();
                    const qsizetype initialPlayback = fixture.output.size();
                    fixture.capture();
                    for (int packet = 0; packet < 140; ++packet) {
                        submit(tone(kRate, kPacketFrames, packet * kPacketFrames));
                        if (!burst) {
                            fixture.tick();
                        }
                    }
                    fixture.finish();
                    if (burst) {
                        check(fixture.output.size() - initialPlayback
                                  < 140 * kPacketFrames * kFrameBytes * deviceRate / kRate,
                              "Kiwi overflow drops speaker backlog");
                    }
                    return fixture.captured(QStringLiteral("post"), QStringLiteral("kiwi"), sourceId);
                };
                const QByteArray continuous = render(false);
                const QByteArray burst = render(true);
                std::printf("Kiwi overflow %s device=%d %s continuous=%lld burst=%lld\n",
                            legacy ? "legacy" : "managed", deviceRate, effectName(effect),
                            static_cast<long long>(continuous.size() / kFrameBytes),
                            static_cast<long long>(burst.size() / kFrameBytes));
                check(samePcm(continuous, burst), "Kiwi overflow preserves the post-DSP audio history");
            }
        }

        for (Effect effect : {Effect::None, Effect::Nr2}) {
            constexpr int kDelayMs = 2000;
            Fixture fixture(kRate);
            const QString sourceId = legacy ? QString() : kKiwiId;
            PcmProducer producer;
            if (legacy) {
                fixture.engine.setKiwiSdrAudioEnabled(true);
            } else {
                fixture.engine.setKiwiSdrAudioSourceEnabled(sourceId, true);
                check(producer.start(PcmPurpose::Auxiliary), "delayed Kiwi producer starts");
            }
            check(enableEffect(fixture.engine, effect), "delayed Kiwi effect enables");
            check(AudioEngineRatesTestAccess::prepareKiwi(fixture.engine),
                  "delayed Kiwi processing state initializes");
            fixture.engine.setReceivePresentationDelays(0, kDelayMs, sourceId);
            fixture.capture();
            for (int packet = 0; packet < (kDelayMs + 150) / 10; ++packet) {
                const auto samples = tone(kRate, kPacketFrames, packet * kPacketFrames);
                if (legacy) {
                    fixture.engine.feedKiwiSdrAudioData(bytes(samples));
                } else {
                    fixture.engine.feedKiwiPcmFrame(sourceId, *producer.produce(samples));
                }
            }
            const qsizetype raw = legacy
                ? AudioEngineRatesTestAccess::legacyKiwiRawBytes(fixture.engine)
                : AudioEngineRatesTestAccess::managedKiwiRawBytes(fixture.engine, sourceId);
            const qsizetype advanced =
                fixture.captured(QStringLiteral("post"), QStringLiteral("kiwi"), sourceId).size()
                / kFrameBytes;
            check(raw >= kRate * kDelayMs / 1000 * kFrameBytes,
                  "Kiwi overflow keeps the presentation delay queued as raw input");
            check(advanced > 0 && advanced <= kRate / 10,
                  "Kiwi overflow advances only the overage and quiet-cut tail through DSP");
        }

        for (Effect effect : {Effect::None, Effect::Nr2}) {
            const QString sourceId = legacy ? QString() : kKiwiId;
            const auto render = [&](bool reduce) {
                Fixture fixture(48000);
                PcmProducer producer;
                if (legacy) {
                    fixture.engine.setKiwiSdrAudioEnabled(true);
                } else {
                    fixture.engine.setKiwiSdrAudioSourceEnabled(sourceId, true);
                    check(producer.start(PcmPurpose::Auxiliary), "reduced Kiwi producer starts");
                }
                check(enableEffect(fixture.engine, effect), "reduced Kiwi effect enables");
                check(AudioEngineRatesTestAccess::prepareKiwi(fixture.engine),
                      "reduced Kiwi processing state initializes");
                if (reduce) {
                    fixture.engine.setReceivePresentationDelays(0, 2000, sourceId);
                }
                fixture.capture();
                for (int packet = 0; packet < 180; ++packet) {
                    const auto samples = tone(kRate, kPacketFrames, packet * kPacketFrames);
                    if (legacy) {
                        fixture.engine.feedKiwiSdrAudioData(bytes(samples));
                    } else {
                        fixture.engine.feedKiwiPcmFrame(sourceId, *producer.produce(samples));
                    }
                    if (!reduce) {
                        fixture.tick();
                    }
                }
                if (reduce) {
                    fixture.engine.setReceivePresentationDelays(0, 500, sourceId);
                    check(!fixture.captured(QStringLiteral("post"), QStringLiteral("kiwi"),
                                            sourceId).isEmpty(),
                          "lowering the Kiwi delay advances the released backlog through DSP");
                }
                fixture.finish();
                return fixture.captured(QStringLiteral("post"), QStringLiteral("kiwi"), sourceId);
            };
            const QByteArray reference = render(false);
            const QByteArray reduced = render(true);
            check(reduced.size() <= reference.size()
                      && samePcm(reduced, reference.left(reduced.size())),
                  "lowering the Kiwi delay keeps the post-DSP history contiguous");
        }
    }
}

void concurrentSourcesAndEffects(std::optional<Effect> selectedEffect = std::nullopt)
{
    for (int mainRate : {24000, 48000}) {
        for (Effect effect : {Effect::None, Effect::Eq, Effect::Nr2, Effect::Rn2,
                              Effect::Nr4, Effect::Dfnr, Effect::Mnr}) {
            if (selectedEffect && effect != *selectedEffect) {
                continue;
            }
            const Rendered mainOnly = renderSources(mainRate, effect, true, false);
            if (!mainOnly.enabled) {
                const bool optional = effect == Effect::Nr4 || effect == Effect::Dfnr
                    || effect == Effect::Mnr;
                check(optional, "mandatory NR2/RN2 effect must be available");
                std::printf("SKIP: optional effect %s unavailable at %d Hz\n",
                            effectName(effect), mainRate);
                continue;
            }
            const Rendered kiwiOnly = renderSources(mainRate, effect, false, true);
            const Rendered combined = renderSources(mainRate, effect, true, true);
            std::printf("effects mainRate=%d effect=%s main=%lld kiwi=%lld combined=%lld/%lld\n",
                        mainRate, effectName(effect),
                        static_cast<long long>(mainOnly.main.size()),
                        static_cast<long long>(kiwiOnly.kiwi.size()),
                        static_cast<long long>(combined.main.size()),
                        static_cast<long long>(combined.kiwi.size()));
            check(kiwiOnly.enabled && combined.enabled,
                  "selected effect is enabled for concurrent-source comparison");
            check(samePcm(mainOnly.main, combined.main),
                  "concurrent Kiwi24 does not alter main processing state");
            check(samePcm(kiwiOnly.kiwi, combined.kiwi),
                  "main producer rate does not alter independent Kiwi24 processing");
            check(finite(combined.final) && !combined.final.isEmpty(),
                  "concurrent effects mix finite output through the real device writer");
            if (effect == Effect::Eq) {
                const double gain = amplitude(mainOnly.main, 48000, 0, 1000);
                check(gain > 0.11 && gain < 0.16,
                      "enabled EQ applies its configured gain in the producer domain");
            }
        }
    }

    Fixture fixture(48000);
    PcmProducer main;
    PcmProducer kiwi;
    PcmProducer collision;
    main.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
    kiwi.start(PcmPurpose::Auxiliary);
    collision.start(PcmPurpose::Auxiliary);
    fixture.engine.setKiwiSdrAudioSourceEnabled(kKiwiId, true);
    fixture.engine.setKiwiSdrAudioSourceEnabled(QStringLiteral("second-kiwi"), true);
    feed(fixture.engine, main, tone(48000, 480));
    const PcmFrame kiwiFrame = *kiwi.produce(tone(24000, 240));
    fixture.engine.feedKiwiPcmFrame(kKiwiId, kiwiFrame);
    const qsizetype kiwiBytes = AudioEngineRatesTestAccess::kiwiBytes(fixture.engine, kKiwiId);
    fixture.engine.feedKiwiPcmFrame(kKiwiId, kiwiFrame);
    fixture.engine.feedKiwiPcmFrame(QStringLiteral("second-kiwi"), kiwiFrame);
    fixture.engine.feedKiwiPcmFrame(kKiwiId, *collision.produce(tone(24000, 240)));
    check(kiwiBytes == 240 * kFrameBytes
          && AudioEngineRatesTestAccess::kiwiBytes(fixture.engine, kKiwiId) == kiwiBytes
          && AudioEngineRatesTestAccess::kiwiBytes(fixture.engine, QStringLiteral("second-kiwi")) == 0,
          "Kiwi duplicate, duplicate route and live-producer replacement are refused");
    main.invalidate();
    AudioEngineRatesTestAccess::drain(fixture.engine, 0);
    check(AudioEngineRatesTestAccess::kiwiBytes(fixture.engine, kKiwiId) == kiwiBytes,
          "main revocation preserves a different source's pending PCM");
    kiwi.invalidate();
    AudioEngineRatesTestAccess::drain(fixture.engine, 0);
    check(AudioEngineRatesTestAccess::kiwiBytes(fixture.engine, kKiwiId) == 0,
          "Kiwi revocation drains its own pending PCM without a later feed");
}

void kiwiDeviceRateMatrix()
{
    for (int deviceRate : {24000, 44100, 48000}) {
        for (bool legacy : {false, true}) {
            Fixture fixture(deviceRate);
            PcmProducer kiwi;
            if (legacy) {
                fixture.engine.setKiwiSdrAudioEnabled(true);
            } else {
                fixture.engine.setKiwiSdrAudioSourceEnabled(kKiwiId, true);
                check(kiwi.start(PcmPurpose::Auxiliary), "Kiwi matrix producer starts");
            }
            check(AudioEngineRatesTestAccess::prepareKiwi(fixture.engine),
                  "Kiwi matrix processing state initializes");
            for (int packet = 0; packet < 100; ++packet) {
                const QVector<float> samples = tone(24000, 240, packet * 240);
                if (legacy) {
                    fixture.engine.feedKiwiSdrAudioData(bytes(samples));
                } else {
                    fixture.engine.feedKiwiPcmFrame(kKiwiId, *kiwi.produce(samples));
                }
                if (packet >= 40) {
                    fixture.tick();
                }
            }
            fixture.finish();
            const QByteArray output = fixture.output.data();
            std::printf("Kiwi route=%s device=%d outputFrames=%lld\n",
                        legacy ? "legacy" : "typed", deviceRate,
                        static_cast<long long>(output.size() / kFrameBytes));
            check(output.size() / kFrameBytes == deviceRate,
                  "one second Kiwi24 input yields one second at every device rate");
            check(finite(output) && amplitude(output, deviceRate, 0, 1000) > 0.27
                  && amplitude(output, deviceRate, 1, 2300) > 0.15,
                  "Kiwi rate conversion preserves independent stereo frequencies");
        }
    }
}

void processingStateReset()
{
    for (Effect effect : {Effect::Eq, Effect::Nr2, Effect::Rn2}) {
        Fixture fixture(48000);
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {24000, PcmLayout::Stereo});
        feed(fixture.engine, producer, QVector<float>(480, 0.0f));
        fixture.tick();
        check(enableEffect(fixture.engine, effect), "state-reset effect enables");
        for (int tick = 0; tick < 20; ++tick) {
            feed(fixture.engine, producer, tone(24000, 240, tick * 240));
            fixture.tick();
        }
        producer.setFormat({48000, PcmLayout::Stereo});
        fixture.output.buffer().clear();
        fixture.output.seek(0);
        for (int tick = 0; tick < 40; ++tick) {
            feed(fixture.engine, producer, QVector<float>(960, 0.0f));
            fixture.tick();
        }
        fixture.finish();
        const QByteArray silence = fixture.output.data();
        const auto* samples = reinterpret_cast<const float*>(silence.constData());
        check(!silence.isEmpty() && std::all_of(samples,
                  samples + silence.size() / static_cast<qsizetype>(sizeof(float)),
                  [](float value) { return std::isfinite(value) && std::abs(value) < 0.00001f; }),
              "producer format change discards enabled-effect and resampler history");

        for (int tick = 0; tick < 20; ++tick) {
            feed(fixture.engine, producer, tone(48000, 480, tick * 480));
            fixture.tick();
        }
        fixture.output.buffer().clear();
        fixture.output.seek(0);
        const std::optional<PcmFrame> gap = producer.produce(QVector<float>(960, 0.0f),
                                                             std::nullopt, true);
        check(gap.has_value(), "explicit discontinuity creates a frame");
        if (gap) {
            fixture.engine.feedPcmFrame(*gap);
        }
        fixture.tick();
        for (int tick = 0; tick < 39; ++tick) {
            feed(fixture.engine, producer, QVector<float>(960, 0.0f));
            fixture.tick();
        }
        fixture.finish();
        check(samePcm(silence, fixture.output.data()),
              "discontinuity resets selected effect to the same silent initial state");
    }
}

void legacyReplacementAndKiwiReset()
{
    Fixture fixture(48000);
    PcmProducer producer;
    producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
    feed(fixture.engine, producer, tone(48000, 480));
    producer.invalidate();
    fixture.engine.feedAudioData(bytes(tone(24000, 240)));
    check(AudioEngineRatesTestAccess::producerRate(fixture.engine) == 24000
          && AudioEngineRatesTestAccess::rawBytes(fixture.engine) == 240 * kFrameBytes,
          "legacy24 replacement retires typed48 before choosing its processing rate");

    Fixture kiwiFixture(48000);
    enableEffect(kiwiFixture.engine, Effect::Eq);
    kiwiFixture.engine.setKiwiSdrAudioSourceEnabled(kKiwiId, true);
    AudioEngineRatesTestAccess::prepareKiwi(kiwiFixture.engine);
    PcmProducer kiwi;
    kiwi.start(PcmPurpose::Auxiliary);
    for (int packet = 0; packet < 40; ++packet) {
        kiwiFixture.engine.feedKiwiPcmFrame(kKiwiId,
            *kiwi.produce(QVector<float>(480, 0.3f)));
    }
    kiwiFixture.finish();
    check(!kiwiFixture.output.data().isEmpty(), "Kiwi EQ history is exercised before mute");
    kiwiFixture.engine.setKiwiSdrAudioSourceMuted(kKiwiId, true);
    kiwiFixture.engine.setKiwiSdrAudioSourceMuted(kKiwiId, false);
    AudioEngineRatesTestAccess::prepareKiwi(kiwiFixture.engine);
    kiwiFixture.output.buffer().clear();
    kiwiFixture.output.seek(0);
    for (int packet = 0; packet < 40; ++packet) {
        kiwiFixture.engine.feedKiwiPcmFrame(kKiwiId,
            *kiwi.produce(QVector<float>(480, 0.0f)));
    }
    kiwiFixture.finish();
    const QByteArray muted = kiwiFixture.output.data();
    check(!muted.isEmpty() && muted == QByteArray(muted.size(), '\0'),
          "Kiwi unmute cannot replay the previous client-effect or resampler tail");

    Fixture stopped(48000);
    stopped.engine.setNr2Enabled(true);
    stopped.engine.setKiwiSdrAudioEnabled(true);
    AudioEngineRatesTestAccess::prepareKiwi(stopped.engine);
    stopped.output.close();
    const QByteArray packet = bytes(tone(24000, 240));
    for (int index = 0; index < 300; ++index) {
        stopped.engine.feedKiwiSdrAudioData(packet);
    }
    const qsizetype queued = AudioEngineRatesTestAccess::legacyKiwiRawBytes(stopped.engine);
    check(queued > 0 && queued <= 24000 * kFrameBytes,
          "legacy Kiwi NR2 ingress stays bounded while the device drain is stopped");
}

void fixedProcessingDomains()
{
    for (int deviceRate : {24000, 44100, 48000}) {
        Fixture fixture(deviceRate);
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {48000, PcmLayout::Stereo});
        feed(fixture.engine, producer, QVector<float>(960, 0.0f));
        fixture.tick();
        QByteArray cw;
        QObject::connect(&fixture.engine, &AudioEngine::txDecodeAudioReady,
                         &fixture.engine, [&](const QByteArray& pcm) { cw = pcm; });
        fixture.engine.setCwDecodeTxTapEnabled(true);
        AudioEngineRatesTestAccess::renderCwDecodeSilence(fixture.engine, deviceRate);
        check(cw.size() == 240 * kFrameBytes,
              "CW decoder tap remains 24 kHz independently of RX producer/device rate");
        check(AudioEngineRatesTestAccess::recordedCwRate(fixture.engine) == 24000,
              "CW recorder generator retains its fixed 24 kHz contract");
        const qsizetype before = fixture.output.data().size();
        // Different tones in L and R (C-QUAM stereo uses this path), so a
        // downmix or a crossed channel would show.
        for (int tick = 0; tick < 100; ++tick) {
            fixture.engine.feedDecodedSpeech(bytes(tone(24000, 240, tick * 240, 1000, 2300)));
            fixture.tick();
        }
        fixture.finish();
        const QByteArray decoded = fixture.output.data().mid(before);
        const double leftWanted = amplitude(decoded, deviceRate, 0, 1000);
        const double rightWanted = amplitude(decoded, deviceRate, 1, 2300);
        const double leftLeak = amplitude(decoded, deviceRate, 0, 2300);
        const double rightLeak = amplitude(decoded, deviceRate, 1, 1000);
        std::printf("decoded overlay device=%d frames=%lld L1000=%f R2300=%f L2300=%f R1000=%f\n",
                    deviceRate, static_cast<long long>(decoded.size() / kFrameBytes),
                    leftWanted, rightWanted, leftLeak, rightLeak);
        check(std::abs(decoded.size() / kFrameBytes - deviceRate) <= 512 && leftWanted > 0.20,
              "decoded overlay remains 24 kHz and resamples directly to the device");
        check(rightWanted > 0.11 && leftLeak < 0.01 && rightLeak < 0.01,
              "decoded overlay keeps L and R separate through the device resampler");
        check(AudioEngineRatesTestAccess::decodedSourceRate(fixture.engine) == 24000.0,
              "decoded overlay resampler never adopts main producer's 48 kHz rate");
    }
}

struct AudioCase {
    const char* name;
    std::optional<Effect> effect;
};

void recordingFeed()
{
    for (int producerRate : {24000, 48000}) {
        for (bool nrWithheld : {false, true}) {
            Fixture fixture(producerRate == 24000 ? 48000 : 24000);
            QByteArray recorded;
            bool declaredRate = true;
            QObject::connect(&fixture.engine, &AudioEngine::rxRecordingPcmReady, &fixture.engine,
                [&](const PcmFrame& frame) {
                    declaredRate = declaredRate && frame.current()
                        && frame.stream().purpose == PcmPurpose::Speaker
                        && frame.stream().format == PcmFormat{producerRate, PcmLayout::Stereo};
                    recorded += bytes(frame.samples());
                });
            PcmProducer producer;
            producer.start(PcmPurpose::Speaker, -1, {producerRate, PcmLayout::Stereo});
            const int block = producerRate / 100;
            feed(fixture.engine, producer, tone(producerRate, block));
            enableEffect(fixture.engine, Effect::Eq);
            fixture.engine.setRxBoost(true);
            fixture.engine.setRxOutputTrimDb(6.0f);
            if (nrWithheld) {
                fixture.finish();
                AudioEngineRatesTestAccess::withholdNr2(fixture.engine);
            }
            for (int tick = 1; tick < 100; ++tick) {
                feed(fixture.engine, producer, tone(producerRate, block, tick * block));
                fixture.tick();
            }
            fixture.finish();
            const double left = amplitude(recorded, producerRate, 0, 1000.0);
            const double right = amplitude(recorded, producerRate, 1, 2300.0);
            check(declaredRate, "recording feed declares the producer rate");
            check(recorded.size() == 100 * block * kFrameBytes,
                  "recording feed carries every received frame once");
            if (nrWithheld) {
                check(std::abs(left - 0.3) < 0.01 && std::abs(right - 0.17) < 0.01,
                      "recording feed is unprocessed while noise reduction is not ready");
            } else {
                check(left > 0.1 && left < 0.2 && right < 0.08,
                      "recording feed follows the RX chain and ignores boost and trim");
            }
        }
    }
}

void recordingFeedDuringReceiveSync()
{
    constexpr int kRate = 24000;
    constexpr int kBlock = kRate / 100;
    for (bool nr2 : {false, true}) {
        Fixture fixture(48000);
        fixture.engine.setNr2Enabled(nr2);
        check(fixture.engine.nr2Enabled() == nr2, "recording processing mode applies");
        AudioEngineRatesTestAccess::processingRunning(fixture.engine);
        qsizetype recordedFrames = 0;
        QObject::connect(&fixture.engine, &AudioEngine::rxRecordingPcmReady, &fixture.engine,
            [&](const PcmFrame& frame) { recordedFrames += frame.frameCount(); });
        PcmProducer producer;
        producer.start(PcmPurpose::Speaker, -1, {kRate, PcmLayout::Stereo});
        int block = 0;
        const auto run = [&](int blocks) {
            for (int tick = 0; tick < blocks; ++tick, ++block) {
                feed(fixture.engine, producer, tone(kRate, kBlock, block * kBlock));
                fixture.tick();
            }
        };
        run(20);
        fixture.finish();
        check(fixture.engine.rxRecordingFeedAvailable() && recordedFrames == 20 * kBlock,
              "recording feed is available without a receive delay");

        fixture.engine.setReceivePresentationDelays(500, 0);
        check(!fixture.engine.rxRecordingFeedAvailable(),
              "a receive delay hands recording back to the undelayed feed");
        run(100);
        check(!fixture.output.data().isEmpty()
                  && AudioEngineRatesTestAccess::rawBytes(fixture.engine) > 0,
              "the receive delay holds audio while playback continues");
        check(recordedFrames == 20 * kBlock, "delayed audio is not published for recording");

        fixture.engine.setReceivePresentationDelays(0, 0);
        check(fixture.engine.rxRecordingFeedAvailable(),
              "recording feed returns when the receive delay ends");
        check(recordedFrames == 20 * kBlock,
              "ending the receive delay does not publish held audio for recording");
        run(20);
        fixture.finish();
        check(recordedFrames == 40 * kBlock,
              "recording feed resumes with newly received audio only");
    }
}

void printUsage(const char* program)
{
    std::fprintf(stderr,
        "usage: %s [--case=rateMatrix|bandwidthAndMono|negotiatedSpeakerOutput|"
        "negotiationOpenFailure|monoDeviceAndRetry|negotiationLifetimeAndCoalescing|auxiliaryAcrossNegotiation|"
        "transitionsAndRejection|queueBudgetsAndDeviceTransitions|lineOutDrainCatchUp|"
        "concurrentSourcesAndEffects|"
        "effects-bypass|effects-EQ|effects-NR2|effects-RN2|effects-NR4|"
        "effects-DFNR|effects-MNR|kiwiDeviceRateMatrix|processingStateReset|"
        "legacyReplacementAndKiwiReset|fixedProcessingDomains|overflowPreservesDspHistory|kiwiOverflowPreservesDspHistory|revokedDelayReduction|steadyOutputOverflowFade|rawOverflowFade|boundedNrTrim|recordingFeed|recordingFeedDuringReceiveSync]\n", program);
}

std::optional<AudioCase> parseCase(int argc, char** argv, bool& valid)
{
    valid = true;
    if (argc == 1) {
        return std::nullopt;
    }
    if (argc != 2 || std::strncmp(argv[1], "--case=", 7) != 0) {
        valid = false;
        return std::nullopt;
    }
    const char* name = argv[1] + 7;
    for (const AudioCase candidate : {
             AudioCase{"rateMatrix", std::nullopt},
             AudioCase{"bandwidthAndMono", std::nullopt},
             AudioCase{"negotiatedSpeakerOutput", std::nullopt},
             AudioCase{"negotiationOpenFailure", std::nullopt},
             AudioCase{"monoDeviceAndRetry", std::nullopt},
             AudioCase{"negotiationLifetimeAndCoalescing", std::nullopt},
             AudioCase{"auxiliaryAcrossNegotiation", std::nullopt},
             AudioCase{"transitionsAndRejection", std::nullopt},
             AudioCase{"queueBudgetsAndDeviceTransitions", std::nullopt},
             AudioCase{"lineOutDrainCatchUp", std::nullopt},
             AudioCase{"concurrentSourcesAndEffects", std::nullopt},
             AudioCase{"effects-bypass", Effect::None},
             AudioCase{"effects-EQ", Effect::Eq},
             AudioCase{"effects-NR2", Effect::Nr2},
             AudioCase{"effects-RN2", Effect::Rn2},
             AudioCase{"effects-NR4", Effect::Nr4},
             AudioCase{"effects-DFNR", Effect::Dfnr},
             AudioCase{"effects-MNR", Effect::Mnr},
             AudioCase{"kiwiDeviceRateMatrix", std::nullopt},
             AudioCase{"processingStateReset", std::nullopt},
             AudioCase{"legacyReplacementAndKiwiReset", std::nullopt},
             AudioCase{"fixedProcessingDomains", std::nullopt},
             AudioCase{"overflowPreservesDspHistory", std::nullopt},
             AudioCase{"kiwiOverflowPreservesDspHistory", std::nullopt},
             AudioCase{"revokedDelayReduction", std::nullopt},
             AudioCase{"steadyOutputOverflowFade", std::nullopt},
             AudioCase{"rawOverflowFade", std::nullopt},
             AudioCase{"boundedNrTrim", std::nullopt},
             AudioCase{"delayedOverflowBounded", std::nullopt},
             AudioCase{"recordingFeed", std::nullopt},
             AudioCase{"recordingFeedDuringReceiveSync", std::nullopt},
         }) {
        if (std::strcmp(name, candidate.name) == 0) {
            return candidate;
        }
    }
    valid = false;
    return std::nullopt;
}

template <class Function>
void runStage(const char* name, Function function)
{
    QElapsedTimer elapsed;
    elapsed.start();
    std::fprintf(stderr, "STAGE start %s\n", name);
    std::fflush(stderr);
    function();
    std::fprintf(stderr, "STAGE finish %s elapsed_ms=%lld\n", name,
                 static_cast<long long>(elapsed.elapsed()));
    std::fflush(stderr);
}
} // namespace

int main(int argc, char** argv)
{
    bool validCase = false;
    const std::optional<AudioCase> selectedCase = parseCase(argc, argv, validCase);
    if (!validCase) {
        printUsage(argv[0]);
        return 2;
    }
    TestSettingsProfile settings(QStringLiteral("audio-engine-rates"));
    qputenv("AETHER_AUTOMATION", "1");
    QCoreApplication application(argc, argv);
    check(settings.isValid(), "isolated settings profile");
    const auto selected = [&selectedCase](const char* name) {
        return !selectedCase || std::strcmp(selectedCase->name, name) == 0;
    };
    if (selected("rateMatrix")) { runStage("rateMatrix", rateMatrix); }
    if (selected("bandwidthAndMono")) { runStage("bandwidthAndMono", bandwidthAndMono); }
    if (selected("negotiatedSpeakerOutput")) {
        runStage("negotiatedSpeakerOutput", negotiatedSpeakerOutput);
    }
    if (selected("negotiationOpenFailure")) {
        runStage("negotiationOpenFailure", negotiationOpenFailure);
    }
    if (selected("monoDeviceAndRetry")) {
        runStage("monoDeviceAndRetry", monoDeviceAndRetry);
    }
    if (selected("negotiationLifetimeAndCoalescing")) {
        runStage("negotiationLifetimeAndCoalescing", negotiationLifetimeAndCoalescing);
    }
    if (selected("auxiliaryAcrossNegotiation")) {
        runStage("auxiliaryAcrossNegotiation", auxiliaryAcrossNegotiation);
    }
    if (selected("transitionsAndRejection")) {
        runStage("transitionsAndRejection", transitionsAndRejection);
    }
    if (selected("queueBudgetsAndDeviceTransitions")) {
        runStage("queueBudgetsAndDeviceTransitions", queueBudgetsAndDeviceTransitions);
    }
    if (selected("lineOutDrainCatchUp")) {
        runStage("lineOutDrainCatchUp", lineOutDrainCatchUp);
    }
    if (selected("concurrentSourcesAndEffects")
        || (selectedCase && selectedCase->effect)) {
        const std::optional<Effect> effect = selectedCase ? selectedCase->effect : std::nullopt;
        runStage(selectedCase ? selectedCase->name : "concurrentSourcesAndEffects",
                 [effect] { concurrentSourcesAndEffects(effect); });
    }
    if (selected("kiwiDeviceRateMatrix")) { runStage("kiwiDeviceRateMatrix", kiwiDeviceRateMatrix); }
    if (selected("processingStateReset")) { runStage("processingStateReset", processingStateReset); }
    if (selected("legacyReplacementAndKiwiReset")) {
        runStage("legacyReplacementAndKiwiReset", legacyReplacementAndKiwiReset);
    }
    if (selected("fixedProcessingDomains")) { runStage("fixedProcessingDomains", fixedProcessingDomains); }
    if (selected("revokedDelayReduction")) {
        runStage("revokedDelayReduction", revokedDelayReduction);
    }
    if (selected("steadyOutputOverflowFade")) {
        runStage("steadyOutputOverflowFade", steadyOutputOverflowFade);
    }
    if (selected("rawOverflowFade")) {
        runStage("rawOverflowFade", rawOverflowFade);
    }
    if (selected("boundedNrTrim")) {
        runStage("boundedNrTrim", boundedNrTrim);
    }
    if (selected("delayedOverflowBounded")) {
        runStage("delayedOverflowBounded", delayedOverflowBounded);
    }
    if (selected("recordingFeed")) {
        runStage("recordingFeed", recordingFeed);
    }
    if (selected("recordingFeedDuringReceiveSync")) {
        runStage("recordingFeedDuringReceiveSync", recordingFeedDuringReceiveSync);
    }
    if (selected("kiwiOverflowPreservesDspHistory")) {
        runStage("kiwiOverflowPreservesDspHistory", kiwiOverflowPreservesDspHistory);
    }
    if (selected("overflowPreservesDspHistory")) {
        runStage("overflowPreservesDspHistory", overflowPreservesDspHistory);
    }
    std::printf("AudioEngine rates: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
