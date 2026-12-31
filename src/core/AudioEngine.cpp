#include "AudioEngine.h"
#include "core/SpeakerFrameQueue.h"
#include "TxChainLatency.h"
#include "RxChainRunner.h"
#include "RxClientEffects.h"
#include <QScopeGuard>
#include <QSignalBlocker>
#include "core/backends/RadioCapabilities.h"
#include "AppSettings.h"
#include "AudioSummaryLogger.h"
#include "AudioDeviceNegotiator.h"
#include "CwSidetoneBackendPolicy.h"
#include "CwSidetoneStartPolicy.h"
#include "TxCaptureBuffer.h"
#include "ShutdownTrace.h"
#include "core/dsp/FftwPlannerLock.h"
#include "ClientEq.h"
#include "ClientComp.h"
#include "ClientCompOffState.h"
#include "ClientGate.h"
#include "ClientTube.h"
#include "ClientPudu.h"
#include "ClientPuduMonitor.h"
#include "ClientReverb.h"
#include "ClientClarity.h"
#include "ClientClarityJson.h"
#include "core/dsp/ClarityLive.h"
#include "ClientCfc.h"
#include "ClientCfcJson.h"
#include "ClientMultiband.h"
#include "ClientMultibandJson.h"
#include "ClientFinalLimiter.h"
#include "ClientTxTestTone.h"
#include "ClientQuindarTone.h"
#include "WsprBeacon.h"
#include "QuindarLocalSink.h"
#include "CwSidetoneGenerator.h"
#include "CwSidetoneQAudioSink.h"
#include "CwSidetoneSinkBackend.h"
#include "DeviceDiagnostics.h"
#ifdef HAVE_PORTAUDIO
#include "CwSidetonePortAudioSink.h"
#endif
#include "LogManager.h"
#include "OpusCodec.h"
#include "ReceivePresentationSync.h"
#include "SpectralNR.h"
#include "models/Nr2SettingsModel.h"
#include "models/Rn2SettingsModel.h"
#ifdef HAVE_SPECBLEACH
#include "SpecbleachFilter.h"
#endif
#include "RNNoiseFilter.h"
#ifdef HAVE_DFNR
#include "DeepFilterFilter.h"
#endif
#include "NnrFilter.h"
#include "NnrSettings.h"
#ifdef HAVE_NVIDIA_AFX
#include "NvidiaAfxFilter.h"
#include "NvidiaBnrSettings.h"
#endif
#ifdef __APPLE__
#include "MacNRFilter.h"
#endif
#include "Resampler.h"
#include "TxVoiceProcessor.h"

#ifdef Q_OS_MACOS
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#endif

#include <chrono>
#include <cmath>
#include <limits>
#include <numbers>
#include <QIODevice>
#include <QFile>
#include <QFileInfo>
#include <QMediaDevices>
#include <QMetaObject>
#include <QScopeGuard>
#include <QAudioDevice>
#include <QDir>
#include <QDateTime>
#include <QtEndian>
#include <QThread>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QVector>
#include <QtGlobal>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <iterator>
#include <cstring>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>

namespace AetherSDR {

static_assert(static_cast<uint8_t>(AudioEngine::TxChainStage::None)
              == static_cast<uint8_t>(TxVoiceProcessor::Stage::None));
static_assert(static_cast<uint8_t>(AudioEngine::TxChainStage::Eq)
              == static_cast<uint8_t>(TxVoiceProcessor::Stage::Eq));
static_assert(static_cast<uint8_t>(AudioEngine::TxChainStage::Comp)
              == static_cast<uint8_t>(TxVoiceProcessor::Stage::Comp));
static_assert(static_cast<uint8_t>(AudioEngine::TxChainStage::Gate)
              == static_cast<uint8_t>(TxVoiceProcessor::Stage::Gate));
static_assert(static_cast<uint8_t>(AudioEngine::TxChainStage::DeEss)
              == static_cast<uint8_t>(TxVoiceProcessor::Stage::DeEss));
static_assert(static_cast<uint8_t>(AudioEngine::TxChainStage::Tube)
              == static_cast<uint8_t>(TxVoiceProcessor::Stage::Tube));
static_assert(static_cast<uint8_t>(AudioEngine::TxChainStage::Enh)
              == static_cast<uint8_t>(TxVoiceProcessor::Stage::Enh));
static_assert(static_cast<uint8_t>(AudioEngine::TxChainStage::Reverb)
              == static_cast<uint8_t>(TxVoiceProcessor::Stage::Reverb));
static_assert(static_cast<uint8_t>(AudioEngine::TxChainStage::Cfc)
              == static_cast<uint8_t>(TxVoiceProcessor::Stage::Cfc));
static_assert(static_cast<uint8_t>(AudioEngine::TxChainStage::Multiband)
              == static_cast<uint8_t>(TxVoiceProcessor::Stage::Multiband));
static_assert(static_cast<unsigned>(AudioEngine::TxChainStage::Multiband)
              <= TxChainLayout::kMaxStageValue,
              "every TX chain stage value must fit one packed slot");
static_assert(AudioEngine::kMaxTxChainStages == TxVoiceProcessor::kMaxStages);

static QString wisdomDir();
static void logNr2WisdomSummary(const QString& context);
static void logNr2WisdomGenerationSummary(SpectralNR::WisdomResult result);
static void applyNr2Settings(SpectralNR& nr2);
static void copyNr2Settings(const SpectralNR& source, SpectralNR& target);
static void applyRn2Settings(RNNoiseFilter& rn2);
#ifdef HAVE_SPECBLEACH
static void applyNr4SettingsFromAppSettings(SpecbleachFilter& nr4);
static void copyNr4Settings(const SpecbleachFilter& source,
                            SpecbleachFilter& target);
#endif
#ifdef HAVE_DFNR
static void applyDfnrSettingsFromAppSettings(DeepFilterFilter& dfnr);
static void copyDfnrSettings(const DeepFilterFilter& source,
                             DeepFilterFilter& target);
#endif

namespace {
constexpr qint64 kTxAutoRestartMinRuntimeMs = 60000;
constexpr auto kClientCompTxKey = "ClientCompTx";   // {"version": 2}
constexpr qint64 kScopeEmitMinIntervalMs = 25;  // ~40 fps, per RX/TX source
// The strip's "Waveform CE-SSB" panel renders at higher refresh than
// the floating Waveform applet, so its dedicated post-chain emit
// path uses a shorter throttle so the widget actually has fresh data
// to draw on every frame.  ~120 Hz max — emissions over the strip
// widget's repaint rate are simply ignored by the panel.
constexpr qint64 kTxPostChainEmitMinIntervalMs = 8;
// RX strip-panel mirror — same 8 ms throttle so the strip's "Aetherial
// Waveform — RX" panel sees one emission per audio callback (no dropped
// blocks).  The shared scopeSamplesReady throttle stays at 25 ms for
// the floating WaveApplet which doesn't need this fidelity.
constexpr qint64 kRxPostChainEmitMinIntervalMs = 8;
constexpr int kAutomationAudioCaptureMaxDurationMs = 15000;
constexpr qsizetype kAutomationAudioCaptureMaxBytes = 64 * 1024 * 1024;
constexpr int kRxDrainIntervalMs = 10;
constexpr qint64 kLineOutMaxDrainCatchUpMs = 50;
// WDSP/Thetis runs EMNR at 4096/4 with 48 kHz DSP audio. Geometry sweeps at
// AetherSDR's 24 kHz RX DSP rate show that 1024/4 is the better tradeoff for
// this implementation: 42.7 ms window, 10.7 ms hop, and 23.4 Hz bin spacing.
constexpr int kNr2FftSize = 1024;
constexpr int kNr2Overlap = 4;
constexpr int kNr2OriginalFftSize = 256;
constexpr int kNr2OriginalOverlap = 2;

qint64 steadyNowNs()
{
    using Clock = std::chrono::steady_clock;
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               Clock::now().time_since_epoch())
        .count();
}

bool devicePresent(const QList<QAudioDevice>& devices, const QAudioDevice& target)
{
    if (target.isNull()) {
        return false;
    }

    return std::any_of(devices.begin(), devices.end(), [&target](const QAudioDevice& device) {
        return device.id() == target.id();
    });
}

QString formatAudioAttempt(int sampleRate,
                           int channelCount,
                           QAudioFormat::SampleFormat sampleFormat)
{
    return QStringLiteral("%1Hz %2ch %3")
        .arg(sampleRate)
        .arg(channelCount)
        .arg(AudioSummaryLogger::sampleFormatName(sampleFormat));
}

qsizetype queuedAudioBytes(const std::deque<QByteArray>& packets)
{
    qsizetype total = 0;
    for (const QByteArray& packet : packets) {
        total += packet.size();
    }
    return total;
}

qsizetype alignedStereoFloatBytes(qsizetype bytes)
{
    constexpr qsizetype kFrameBytes = 2 * static_cast<qsizetype>(sizeof(float));
    return (std::max<qsizetype>(0, bytes) / kFrameBytes) * kFrameBytes;
}

// RX device bytes -> the stereo Float32 bytes the drain mixes (#7616).
qsizetype rxStereoBytesForDevice(qsizetype deviceBytes, int deviceChannels)
{
    return deviceChannels == 1 ? deviceBytes * 2 : deviceBytes;
}

// The RX mix as one channel: the average of each frame, so centred audio keeps
// its level and the sum cannot clip (#7616).
QByteArray downmixStereoFloatToMono(const QByteArray& stereo)
{
    const qsizetype frames =
        alignedStereoFloatBytes(stereo.size()) / (2 * static_cast<qsizetype>(sizeof(float)));
    QByteArray mono(frames * static_cast<qsizetype>(sizeof(float)), Qt::Uninitialized);
    const auto* in = reinterpret_cast<const float*>(stereo.constData());
    auto* out = reinterpret_cast<float*>(mono.data());
    for (qsizetype frame = 0; frame < frames; ++frame) {
        out[frame] = 0.5f * (in[frame * 2] + in[frame * 2 + 1]);
    }
    return mono;
}

qsizetype audioBytesForMsAtRate(int sampleRate, int ms)
{
    if (sampleRate <= 0 || ms <= 0) {
        return 0;
    }

    return alignedStereoFloatBytes(
        static_cast<qsizetype>(sampleRate) * 2
        * static_cast<qsizetype>(sizeof(float)) * ms / 1000);
}

qsizetype rawEquivalentAudioBytes(qsizetype bytes, int sampleRate,
                                  int producerRate = AudioEngine::DEFAULT_SAMPLE_RATE)
{
    if (bytes <= 0 || sampleRate <= 0) {
        return 0;
    }

    return alignedStereoFloatBytes(
        bytes * producerRate / sampleRate);
}

qsizetype quietStereoFloatTrimPoint(const QByteArray& buffer,
                                    qsizetype requestedBytes,
                                    int sampleRate)
{
    constexpr qsizetype kFrameBytes = 2 * static_cast<qsizetype>(sizeof(float));
    constexpr int kTrimSearchMs = 6;
    const qsizetype frames = alignedStereoFloatBytes(buffer.size()) / kFrameBytes;
    if (frames <= 0) {
        return 0;
    }

    qsizetype requestedFrame =
        alignedStereoFloatBytes(requestedBytes) / kFrameBytes;
    requestedFrame = std::clamp<qsizetype>(requestedFrame, 0, frames);
    if (requestedFrame <= 0 || requestedFrame >= frames) {
        return requestedFrame * kFrameBytes;
    }

    const qsizetype searchFrames =
        std::max<qsizetype>(1, sampleRate * kTrimSearchMs / 1000);
    const qsizetype end =
        std::min<qsizetype>(frames - 1, requestedFrame + searchFrames);
    const auto* samples = reinterpret_cast<const float*>(buffer.constData());

    qsizetype bestFrame = requestedFrame;
    double bestScore = std::numeric_limits<double>::infinity();
    for (qsizetype frame = requestedFrame; frame <= end; ++frame) {
        const float left = samples[frame * 2];
        const float right = samples[frame * 2 + 1];
        const double amplitude =
            std::fabs(std::isfinite(left) ? left : 0.0f)
            + std::fabs(std::isfinite(right) ? right : 0.0f);
        const double distancePenalty =
            static_cast<double>(std::abs(frame - requestedFrame)) * 1.0e-6;
        const double score = amplitude + distancePenalty;
        if (score < bestScore) {
            bestScore = score;
            bestFrame = frame;
        }
    }
    return bestFrame * kFrameBytes;
}

void fadeInStereoFloatFront(QByteArray& buffer, int sampleRate)
{
    constexpr qsizetype kFrameBytes = 2 * static_cast<qsizetype>(sizeof(float));
    constexpr int kTrimFadeMs = 2;
    const qsizetype frames = alignedStereoFloatBytes(buffer.size()) / kFrameBytes;
    if (frames <= 0 || sampleRate <= 0) {
        return;
    }

    const qsizetype fadeFrames =
        std::min<qsizetype>(
            frames,
            std::max<qsizetype>(1, sampleRate * kTrimFadeMs / 1000));
    auto* samples = reinterpret_cast<float*>(buffer.data());
    for (qsizetype frame = 0; frame < fadeFrames; ++frame) {
        const float gain =
            static_cast<float>(frame + 1) / static_cast<float>(fadeFrames);
        samples[frame * 2] *= gain;
        samples[frame * 2 + 1] *= gain;
    }
}

void dropAudioBufferFront(QByteArray& buffer, qsizetype bytes, int sampleRate)
{
    const qsizetype dropBytes =
        std::min(quietStereoFloatTrimPoint(buffer, bytes, sampleRate),
                 alignedStereoFloatBytes(buffer.size()));
    if (dropBytes > 0) {
        buffer.remove(0, dropBytes);
        fadeInStereoFloatFront(buffer, sampleRate);
    }
}

int audioBytesToMs(qsizetype bytes, int sampleRate)
{
    if (bytes <= 0 || sampleRate <= 0) {
        return 0;
    }

    const qint64 bytesPerSecond =
        static_cast<qint64>(sampleRate) * 2
        * static_cast<qint64>(sizeof(float));
    if (bytesPerSecond <= 0) {
        return 0;
    }

    return static_cast<int>(
        (static_cast<qint64>(bytes) * 1000) / bytesPerSecond);
}

QString audioErrorName(QAudio::Error error)
{
    switch (error) {
    case QAudio::NoError: return QStringLiteral("NoError");
    case QAudio::OpenError: return QStringLiteral("OpenError");
    case QAudio::IOError: return QStringLiteral("IOError");
    case QAudio::FatalError: return QStringLiteral("FatalError");
    default: return QStringLiteral("UnknownError");
    }
}

QString audioStateName(QAudio::State state)
{
    switch (state) {
    case QAudio::ActiveState: return QStringLiteral("Active");
    case QAudio::SuspendedState: return QStringLiteral("Suspended");
    case QAudio::StoppedState: return QStringLiteral("Stopped");
    case QAudio::IdleState: return QStringLiteral("Idle");
    default: return QStringLiteral("Unknown");
    }
}

void logAudioOpenFailure(const QString& path,
                         const QString& backend,
                         const QAudioDevice& device,
                         const QStringList& attemptedFormats,
                         const QString& failureReason,
                         const QStringList& fallbackReasons = {})
{
    AudioSummaryLogger::OpenFailureSummary summary;
    summary.path = path;
    summary.backend = backend;
    summary.deviceDescription = device.description();
    summary.attemptedFormats = attemptedFormats.join(QStringLiteral("; "));
    summary.failureReason = failureReason;
    summary.fallbackReason = fallbackReasons.join(QStringLiteral("; "));
    AudioSummaryLogger::logOpenFailure(summary);
}

#ifdef Q_OS_MACOS
AudioObjectPropertyAddress macAudioAddress(AudioObjectPropertySelector selector,
                                           AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal)
{
    return AudioObjectPropertyAddress{selector, scope, kAudioObjectPropertyElementMain};
}

template <typename T>
std::optional<T> readMacAudioScalar(AudioObjectID object,
                                    AudioObjectPropertySelector selector,
                                    AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal)
{
    AudioObjectPropertyAddress address = macAudioAddress(selector, scope);
    if (!AudioObjectHasProperty(object, &address)) {
        return std::nullopt;
    }

    T value{};
    UInt32 size = sizeof(value);
    const OSStatus status = AudioObjectGetPropertyData(object, &address, 0, nullptr, &size, &value);
    if (status != noErr || size != sizeof(value)) {
        return std::nullopt;
    }

    return value;
}

template <typename T>
QList<T> readMacAudioArray(AudioObjectID object,
                           AudioObjectPropertySelector selector,
                           AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal)
{
    AudioObjectPropertyAddress address = macAudioAddress(selector, scope);
    if (!AudioObjectHasProperty(object, &address)) {
        return {};
    }

    UInt32 size = 0;
    OSStatus status = AudioObjectGetPropertyDataSize(object, &address, 0, nullptr, &size);
    if (status != noErr || size == 0 || (size % sizeof(T)) != 0) {
        return {};
    }

    QList<T> values(size / sizeof(T));
    status = AudioObjectGetPropertyData(object, &address, 0, nullptr, &size, values.data());
    if (status != noErr) {
        return {};
    }

    values.resize(size / sizeof(T));
    return values;
}

std::optional<AudioDeviceID> macAudioDeviceForUid(const QByteArray& uid)
{
    if (uid.isEmpty()) {
        return std::nullopt;
    }

    CFStringRef uidString = CFStringCreateWithBytes(kCFAllocatorDefault,
                                                    reinterpret_cast<const UInt8*>(uid.constData()),
                                                    uid.size(),
                                                    kCFStringEncodingUTF8,
                                                    false);
    if (!uidString) {
        return std::nullopt;
    }

    AudioDeviceID deviceId = kAudioObjectUnknown;
    AudioValueTranslation translation{};
    translation.mInputData = &uidString;
    translation.mInputDataSize = sizeof(uidString);
    translation.mOutputData = &deviceId;
    translation.mOutputDataSize = sizeof(deviceId);

    AudioObjectPropertyAddress address = macAudioAddress(kAudioHardwarePropertyDeviceForUID);
    UInt32 size = sizeof(translation);
    const OSStatus status = AudioObjectGetPropertyData(kAudioObjectSystemObject,
                                                       &address,
                                                       0,
                                                       nullptr,
                                                       &size,
                                                       &translation);
    CFRelease(uidString);

    if (status != noErr || deviceId == kAudioObjectUnknown) {
        return std::nullopt;
    }

    return deviceId;
}

bool isMacBluetoothLowRate(int rate)
{
    return rate == 8000 || rate == 16000 || rate == AudioEngine::DEFAULT_SAMPLE_RATE;
}

std::optional<int> macBluetoothNativeInputRate(const QAudioDevice& qtDevice)
{
    const auto deviceId = macAudioDeviceForUid(qtDevice.id());
    if (!deviceId) {
        return std::nullopt;
    }

    const auto transport = readMacAudioScalar<UInt32>(*deviceId, kAudioDevicePropertyTransportType);
    if (!transport
        || (*transport != kAudioDeviceTransportTypeBluetooth
            && *transport != kAudioDeviceTransportTypeBluetoothLE)) {
        return std::nullopt;
    }

    bool hasHighRate = false;
    int exactLowRate = 0;
    const QList<AudioValueRange> nominalRanges = readMacAudioArray<AudioValueRange>(
        *deviceId,
        kAudioDevicePropertyAvailableNominalSampleRates);
    for (const AudioValueRange& range : nominalRanges) {
        if ((range.mMinimum <= 44100.0 && range.mMaximum >= 44100.0)
            || (range.mMinimum <= 48000.0 && range.mMaximum >= 48000.0)) {
            hasHighRate = true;
        }

        const int minRate = static_cast<int>(std::lround(range.mMinimum));
        const int maxRate = static_cast<int>(std::lround(range.mMaximum));
        if (minRate == maxRate && isMacBluetoothLowRate(minRate)) {
            exactLowRate = std::max(exactLowRate, minRate);
        }
    }

    if (hasHighRate) {
        return std::nullopt;
    }

    const auto nominalRate = readMacAudioScalar<Float64>(*deviceId, kAudioDevicePropertyNominalSampleRate);
    const int roundedNominal = nominalRate ? static_cast<int>(std::lround(*nominalRate)) : 0;
    if (isMacBluetoothLowRate(roundedNominal)) {
        return roundedNominal;
    }

    if (exactLowRate > 0) {
        return exactLowRate;
    }

    return std::nullopt;
}
// (macTxInputRateCandidates removed — TX mic rate negotiation now goes through
//  the consolidated AudioFormatNegotiator ladder; #2930's preferred-rate-first
//  and #2615's Bluetooth-HFP native rate are encoded there, fed by
//  macBluetoothNativeInputRate above. #3306)
#endif
}

void AudioEngine::emitScopeFromFloat32Stereo(const QByteArray& pcm,
                                             int sampleRate,
                                             bool tx)
{
    const int floatSamples = pcm.size() / static_cast<int>(sizeof(float));
    if (floatSamples <= 0)
        return;

    QElapsedTimer& throttle = tx ? m_lastTxScopeEmit : m_lastRxScopeEmit;
    if (throttle.isValid() && throttle.elapsed() < kScopeEmitMinIntervalMs)
        return;

    const bool stereo = (floatSamples % 2) == 0;
    const int monoSamples = stereo ? floatSamples / 2 : floatSamples;
    QByteArray& mono = tx ? m_scopeTxScratch : m_scopeRxScratch;
    mono.resize(monoSamples * static_cast<int>(sizeof(float)));

    const auto* src = reinterpret_cast<const float*>(pcm.constData());
    auto* dst = reinterpret_cast<float*>(mono.data());
    if (stereo) {
        for (int i = 0; i < monoSamples; ++i) {
            const float avg = (src[i * 2] + src[i * 2 + 1]) * 0.5f;
            dst[i] = std::clamp(std::isfinite(avg) ? avg : 0.0f, -1.0f, 1.0f);
        }
    } else {
        for (int i = 0; i < monoSamples; ++i) {
            const float s = src[i];
            dst[i] = std::clamp(std::isfinite(s) ? s : 0.0f, -1.0f, 1.0f);
        }
    }

    if (throttle.isValid())
        throttle.restart();
    else
        throttle.start();
    emit scopeSamplesReady(mono, sampleRate > 0 ? sampleRate : DEFAULT_SAMPLE_RATE, tx);
}

void AudioEngine::emitScopeFromInt16Stereo(const QByteArray& pcm,
                                           int sampleRate,
                                           bool tx)
{
    const int intSamples = pcm.size() / static_cast<int>(sizeof(int16_t));
    if (intSamples <= 0)
        return;

    QElapsedTimer& throttle = tx ? m_lastTxScopeEmit : m_lastRxScopeEmit;
    if (throttle.isValid() && throttle.elapsed() < kScopeEmitMinIntervalMs)
        return;

    const bool stereo = (intSamples % 2) == 0;
    const int monoSamples = stereo ? intSamples / 2 : intSamples;
    QByteArray& mono = tx ? m_scopeTxScratch : m_scopeRxScratch;
    mono.resize(monoSamples * static_cast<int>(sizeof(float)));

    const auto* src = reinterpret_cast<const int16_t*>(pcm.constData());
    auto* dst = reinterpret_cast<float*>(mono.data());
    if (stereo) {
        for (int i = 0; i < monoSamples; ++i) {
            const float l = src[i * 2] / 32768.0f;
            const float r = src[i * 2 + 1] / 32768.0f;
            dst[i] = std::clamp((l + r) * 0.5f, -1.0f, 1.0f);
        }
    } else {
        for (int i = 0; i < monoSamples; ++i)
            dst[i] = std::clamp(src[i] / 32768.0f, -1.0f, 1.0f);
    }

    if (throttle.isValid())
        throttle.restart();
    else
        throttle.start();
    emit scopeSamplesReady(mono, sampleRate > 0 ? sampleRate : DEFAULT_SAMPLE_RATE, tx);
}

void AudioEngine::emitTxPostChainScopeFromInt16Stereo(const QByteArray& pcm,
                                                      int sampleRate)
{
    // Same int16-stereo -> mono-float collapse as emitScopeFromInt16Stereo,
    // but emits on the dedicated high-rate TX scope used by the waveform
    // displays. PC mic voice reaches this point after the user DSP chain,
    // PC mic gain, and final limiter.
    const int intSamples = pcm.size() / static_cast<int>(sizeof(int16_t));
    if (intSamples <= 0)
        return;

    if (m_lastTxPostChainScopeEmit.isValid()
        && m_lastTxPostChainScopeEmit.elapsed() < kTxPostChainEmitMinIntervalMs)
        return;

    const bool stereo = (intSamples % 2) == 0;
    const int monoSamples = stereo ? intSamples / 2 : intSamples;
    m_scopeTxPostChainScratch.resize(monoSamples * static_cast<int>(sizeof(float)));

    const auto* src = reinterpret_cast<const int16_t*>(pcm.constData());
    auto* dst = reinterpret_cast<float*>(m_scopeTxPostChainScratch.data());
    if (stereo) {
        for (int i = 0; i < monoSamples; ++i) {
            const float l = src[i * 2] / 32768.0f;
            const float r = src[i * 2 + 1] / 32768.0f;
            dst[i] = std::clamp((l + r) * 0.5f, -1.0f, 1.0f);
        }
    } else {
        for (int i = 0; i < monoSamples; ++i)
            dst[i] = std::clamp(src[i] / 32768.0f, -1.0f, 1.0f);
    }

    if (m_lastTxPostChainScopeEmit.isValid())
        m_lastTxPostChainScopeEmit.restart();
    else
        m_lastTxPostChainScopeEmit.start();
    emit txPostChainScopeReady(m_scopeTxPostChainScratch,
                               sampleRate > 0 ? sampleRate : DEFAULT_SAMPLE_RATE);
}

void AudioEngine::emitTxPostChainScopeFromFloat32Stereo(const QByteArray& pcm,
                                                        int sampleRate)
{
    const int floatSamples = pcm.size() / static_cast<int>(sizeof(float));
    if (floatSamples <= 0)
        return;

    if (m_lastTxPostChainScopeEmit.isValid()
        && m_lastTxPostChainScopeEmit.elapsed() < kTxPostChainEmitMinIntervalMs)
        return;

    const bool stereo = (floatSamples % 2) == 0;
    const int monoSamples = stereo ? floatSamples / 2 : floatSamples;
    m_scopeTxPostChainScratch.resize(monoSamples * static_cast<int>(sizeof(float)));

    const auto* src = reinterpret_cast<const float*>(pcm.constData());
    auto* dst = reinterpret_cast<float*>(m_scopeTxPostChainScratch.data());
    if (stereo) {
        for (int i = 0; i < monoSamples; ++i) {
            const float avg = (src[i * 2] + src[i * 2 + 1]) * 0.5f;
            dst[i] = std::clamp(std::isfinite(avg) ? avg : 0.0f, -1.0f, 1.0f);
        }
    } else {
        for (int i = 0; i < monoSamples; ++i) {
            const float s = src[i];
            dst[i] = std::clamp(std::isfinite(s) ? s : 0.0f, -1.0f, 1.0f);
        }
    }

    if (m_lastTxPostChainScopeEmit.isValid())
        m_lastTxPostChainScopeEmit.restart();
    else
        m_lastTxPostChainScopeEmit.start();
    emit txPostChainScopeReady(m_scopeTxPostChainScratch,
                               sampleRate > 0 ? sampleRate : DEFAULT_SAMPLE_RATE);
}

void AudioEngine::emitRxPostChainScopeFromFloat32Stereo(const QByteArray& pcm,
                                                         int sampleRate)
{
    // RX-side mirror of emitTxPostChainScopeFromInt16Stereo.  Same
    // float32-stereo → mono-float collapse as emitScopeFromFloat32Stereo,
    // but uses a dedicated 8 ms throttle and emits on rxPostChainScopeReady
    // so the channel strip's RX scope tracks wall clock at short windows.
    const int floatSamples = pcm.size() / static_cast<int>(sizeof(float));
    if (floatSamples <= 0)
        return;

    if (m_lastRxPostChainScopeEmit.isValid()
        && m_lastRxPostChainScopeEmit.elapsed() < kRxPostChainEmitMinIntervalMs)
        return;

    const bool stereo = (floatSamples % 2) == 0;
    const int monoSamples = stereo ? floatSamples / 2 : floatSamples;
    m_scopeRxPostChainScratch.resize(monoSamples * static_cast<int>(sizeof(float)));

    const auto* src = reinterpret_cast<const float*>(pcm.constData());
    auto* dst = reinterpret_cast<float*>(m_scopeRxPostChainScratch.data());
    if (stereo) {
        for (int i = 0; i < monoSamples; ++i) {
            const float avg = (src[i * 2] + src[i * 2 + 1]) * 0.5f;
            dst[i] = std::clamp(std::isfinite(avg) ? avg : 0.0f, -1.0f, 1.0f);
        }
    } else {
        for (int i = 0; i < monoSamples; ++i) {
            const float s = src[i];
            dst[i] = std::clamp(std::isfinite(s) ? s : 0.0f, -1.0f, 1.0f);
        }
    }

    if (m_lastRxPostChainScopeEmit.isValid())
        m_lastRxPostChainScopeEmit.restart();
    else
        m_lastRxPostChainScopeEmit.start();
    emit rxPostChainScopeReady(m_scopeRxPostChainScratch,
                               sampleRate > 0 ? sampleRate : DEFAULT_SAMPLE_RATE);
}

void AudioEngine::emitTncRxTapFromFloat32Stereo(const QByteArray& pcm, int sampleRate)
{
    const int floatSamples = pcm.size() / static_cast<int>(sizeof(float));
    if (floatSamples <= 0)
        return;

    const bool stereo = (floatSamples % 2) == 0;
    const int monoSamples = stereo ? floatSamples / 2 : floatSamples;
    m_tncRxTapScratch.resize(monoSamples * static_cast<int>(sizeof(float)));

    const auto* src = reinterpret_cast<const float*>(pcm.constData());
    auto* dst = reinterpret_cast<float*>(m_tncRxTapScratch.data());
    if (stereo) {
        for (int i = 0; i < monoSamples; ++i) {
            const float avg = (src[i * 2] + src[i * 2 + 1]) * 0.5f;
            dst[i] = std::clamp(std::isfinite(avg) ? avg : 0.0f, -1.0f, 1.0f);
        }
    } else {
        for (int i = 0; i < monoSamples; ++i) {
            const float s = src[i];
            dst[i] = std::clamp(std::isfinite(s) ? s : 0.0f, -1.0f, 1.0f);
        }
    }

    emit tncRxAudioReady(m_tncRxTapScratch,
                         sampleRate > 0 ? sampleRate : DEFAULT_SAMPLE_RATE);
}

void AudioEngine::updateRxBufferStats()
{
    const int outputRate = std::max(1, m_rxOutputRate.load());
    const auto durationMs = [](qsizetype bytes, int rate) {
        return static_cast<double>(bytes) * 1000.0
            / (std::max(1, rate) * 2.0 * sizeof(float));
    };
    const qsizetype flexRawBytes =
        m_rxBuffer.size() + queuedAudioBytes(m_rxPackets);
    const qsizetype kiwiSdrRawBytes =
        m_kiwiSdrRxBuffer.size() + queuedAudioBytes(m_kiwiSdrRxPackets);
    const qsizetype flexOutputBytes = m_rxOutputBuffer.size();
    const qsizetype kiwiSdrOutputBytes = m_kiwiSdrOutputBuffer.size();
    qsizetype externalTotal = 0;
    qsizetype externalRawBytes = 0;
    qsizetype externalOutputBytes = 0;
    double externalDurationMs = 0.0;
    for (const auto& source : m_externalKiwiSources) {
        if (!source) {
            continue;
        }
        const qsizetype sourceRawBytes =
            source->rxBuffer.size() + queuedAudioBytes(source->rxPackets);
        const qsizetype sourceOutputBytes = source->outputBuffer.size();
        externalTotal += sourceRawBytes + sourceOutputBytes;
        externalDurationMs += durationMs(sourceRawBytes, DEFAULT_SAMPLE_RATE)
            + durationMs(sourceOutputBytes, outputRate);
        if (externalKiwiSourceProcessing(*source)) {
            externalRawBytes = std::max(externalRawBytes, sourceRawBytes);
            externalOutputBytes =
                std::max(externalOutputBytes, sourceOutputBytes);
        }
    }

    const qsizetype total =
        flexRawBytes + kiwiSdrRawBytes + flexOutputBytes + kiwiSdrOutputBytes
        + m_decodedRxBuffer.size() + externalTotal;
    m_rxBufferBytes.store(total);
    m_rxBufferPeakBytes.store(std::max(m_rxBufferPeakBytes.load(), total));

    // Retain the aggregate byte counter as actual storage. Durations must be
    // summed in each queue's domain, including every concurrent source. The
    // historical peak duration is independent of peak bytes and later rates.
    const double totalDurationMs =
        durationMs(flexRawBytes, m_rxProducerRate.load())
        + durationMs(kiwiSdrRawBytes, DEFAULT_SAMPLE_RATE)
        + durationMs(flexOutputBytes + kiwiSdrOutputBytes + m_decodedRxBuffer.size(), outputRate)
        + externalDurationMs;
    m_rxBufferMs.store(totalDurationMs);
    m_rxBufferPeakMs.store(std::max(m_rxBufferPeakMs.load(), totalDurationMs));
    m_receivePresentationPlaybackQueuedMs.store(
        m_rxPlaybackQueuedMs.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
    m_receivePresentationFlexRawBufferMs.store(
        audioBytesToMs(flexRawBytes, m_rxProducerRate.load()),
        std::memory_order_relaxed);
    m_receivePresentationFlexOutputBufferMs.store(
        audioBytesToMs(flexOutputBytes, outputRate),
        std::memory_order_relaxed);
    m_receivePresentationKiwiSdrRawBufferMs.store(
        audioBytesToMs(kiwiSdrRawBytes, DEFAULT_SAMPLE_RATE),
        std::memory_order_relaxed);
    m_receivePresentationKiwiSdrOutputBufferMs.store(
        audioBytesToMs(kiwiSdrOutputBytes, outputRate),
        std::memory_order_relaxed);
    m_receivePresentationExternalKiwiRawBufferMs.store(
        audioBytesToMs(externalRawBytes, DEFAULT_SAMPLE_RATE),
        std::memory_order_relaxed);
    m_receivePresentationExternalKiwiOutputBufferMs.store(
        audioBytesToMs(externalOutputBytes, outputRate),
        std::memory_order_relaxed);
}

AudioEngine::ReceivePresentationAudioQueues
AudioEngine::receivePresentationAudioQueues() const
{
    ReceivePresentationAudioQueues queues;
    queues.playbackQueuedMs = m_receivePresentationPlaybackQueuedMs.load(
        std::memory_order_relaxed);
    queues.flexRawBufferMs = m_receivePresentationFlexRawBufferMs.load(
        std::memory_order_relaxed);
    queues.flexOutputBufferMs = m_receivePresentationFlexOutputBufferMs.load(
        std::memory_order_relaxed);
    queues.kiwiSdrRawBufferMs = m_receivePresentationKiwiSdrRawBufferMs.load(
        std::memory_order_relaxed);
    queues.kiwiSdrOutputBufferMs =
        m_receivePresentationKiwiSdrOutputBufferMs.load(
            std::memory_order_relaxed);
    queues.externalKiwiRawBufferMs =
        m_receivePresentationExternalKiwiRawBufferMs.load(
            std::memory_order_relaxed);
    queues.externalKiwiOutputBufferMs =
        m_receivePresentationExternalKiwiOutputBufferMs.load(
            std::memory_order_relaxed);
    return queues;
}

int AudioEngine::mainRxBufferCapMs() const
{
    return std::max({m_rxBufferCapMs.load(), m_rxJitterCapMs.load(),
                     m_flexReceivePresentationDelayMs.load() + 100,
                     (kiwiSdrAudioActive() || anyExternalKiwiAudioEnabled()) ? kKiwiSdrBufferCapMs : 0});
}

void AudioEngine::updateSpeakerBudget()
{
    m_speakerQueue->setPlaybackBudgetMs(mainRxBufferCapMs());
}

void AudioEngine::setRxBufferCapMs(int ms)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    m_rxBufferCapMs.store(qBound(50, ms, 1000));
    updateSpeakerBudget();
}

int AudioEngine::receiveJitterPrefillMs() const
{
    const int target = m_rxJitterPrefillMs.load();
    if (m_rxJitterCapMs.load() > 0) {
        return target;
    }
    // With no transport cap, leave one drain interval of room for the
    // batch that crosses the threshold, even after a live cap reduction.
    return std::min(target, m_rxBufferCapMs.load() - kRxDrainIntervalMs);
}

void AudioEngine::setReceiveJitterBuffer(int prefillMs, int bufferCapMs)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    const int target = std::clamp(prefillMs, 0, 1000);
    const int cap = target > 0 && bufferCapMs > 0 ? std::clamp(bufferCapMs, target, 1000) : 0;
    if (m_rxJitterPrefillMs.exchange(target) != target) {
        m_rxJitterPrebuffering.store(target > 0);
    }
    m_rxJitterCapMs.store(cap);
    updateSpeakerBudget();
}

void AudioEngine::setReceivePresentationDelays(
    int flexDelayMs,
    int kiwiDelayMs,
    const QString& externalKiwiDelaySourceId)
{
    const int flexDelay = qBound(0, flexDelayMs, 5000);
    const int kiwiDelay = qBound(0, kiwiDelayMs, 5000);
    const QString externalKiwiDelayId = externalKiwiDelaySourceId.trimmed();
    const int legacyKiwiDelay = externalKiwiDelayId.isEmpty() ? kiwiDelay : 0;

    const int previousFlex =
        m_flexReceivePresentationDelayMs.exchange(flexDelay,
                                                  std::memory_order_relaxed);
    const int previousKiwi =
        m_kiwiReceivePresentationDelayMs.exchange(legacyKiwiDelay,
                                                  std::memory_order_relaxed);

    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    updateSpeakerBudget();
    m_recordingFeedHeld.store(previousFlex > 0 || flexDelay > 0, std::memory_order_release);
    const auto releaseRecordingFeed = qScopeGuard([this, flexDelay] {
        m_recordingFeedHeld.store(flexDelay > 0, std::memory_order_release);
    });
    m_externalKiwiReceivePresentationDelaySourceId = externalKiwiDelayId;
    m_externalKiwiReceivePresentationDelayMs = kiwiDelay;

    retireInvalidPcmSources();
    const auto hasFlexQueuedAudio = [this]() {
        return !m_rxBuffer.isEmpty() || !m_rxPackets.empty()
               || !m_rxOutputBuffer.isEmpty();
    };
    const auto hasLegacyKiwiQueuedAudio = [this]() {
        return !m_kiwiSdrRxBuffer.isEmpty() || !m_kiwiSdrRxPackets.empty()
               || !m_kiwiSdrOutputBuffer.isEmpty();
    };
    const auto hasExternalSourceQueuedAudio =
        [](const ExternalRxAudioSourceState& source) {
            return !source.rxBuffer.isEmpty() || !source.rxPackets.empty()
                   || !source.outputBuffer.isEmpty();
        };
    if (flexDelay < previousFlex) {
        trimRxSourceBuffers(audioBytesForMsAtRate(m_rxProducerRate.load(), flexDelay), RxDspSource::Main);
    }
    if (legacyKiwiDelay < previousKiwi) {
        const qsizetype targetBytes =
            audioBytesForMsAtRate(DEFAULT_SAMPLE_RATE, legacyKiwiDelay);
        trimRxSourceBuffers(targetBytes, RxDspSource::KiwiSdr);
    }
    for (const auto& source : m_externalKiwiSources) {
        if (!source) {
            continue;
        }
        const int previousSourceDelay = source->presentationDelayMs;
        const int sourceDelay = receivePresentationExternalKiwiDelayMs(
            source->id, externalKiwiDelayId, kiwiDelay);
        source->presentationDelayMs = sourceDelay;
        if (sourceDelay < previousSourceDelay) {
            const qsizetype targetBytes =
                audioBytesForMsAtRate(DEFAULT_SAMPLE_RATE, sourceDelay);
            trimRxSourceBuffers(targetBytes, RxDspSource::KiwiSdr, source.get());
        }
        if (receivePresentationShouldPrebufferAfterDelayChange(
                previousSourceDelay, sourceDelay,
                externalKiwiSourceProcessing(*source),
                hasExternalSourceQueuedAudio(*source))) {
            source->prebuffering = true;
        } else if (sourceDelay <= 0) {
            source->prebuffering = false;
        }
    }

    if (receivePresentationShouldPrebufferAfterDelayChange(
            previousFlex, flexDelay, true, hasFlexQueuedAudio())) {
        m_rxPresentationPrebuffering.store(true, std::memory_order_relaxed);
    } else if (flexDelay <= 0) {
        m_rxPresentationPrebuffering.store(false, std::memory_order_relaxed);
    }

    if (receivePresentationShouldPrebufferAfterDelayChange(
            previousKiwi, legacyKiwiDelay, kiwiSdrAudioActive(),
            hasLegacyKiwiQueuedAudio())) {
        m_kiwiSdrPrebuffering.store(true, std::memory_order_relaxed);
    } else if (legacyKiwiDelay <= 0) {
        m_kiwiSdrPrebuffering.store(false, std::memory_order_relaxed);
    }
    updateRxBufferStats();
}

void AudioEngine::resetReceivePresentationAudioBuffers()
{
    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);

    m_rxBuffer.clear();
    m_rxPackets.clear();
    m_rxOutputBuffer.clear();
    m_kiwiSdrRxBuffer.clear();
    m_kiwiSdrRxPackets.clear();
    m_kiwiSdrOutputBuffer.clear();
    m_decodedRxBuffer.clear();

    const bool flexPrebuffer =
        m_flexReceivePresentationDelayMs.load(std::memory_order_relaxed) > 0;
    m_rxPresentationPrebuffering.store(flexPrebuffer,
                                       std::memory_order_relaxed);
    m_kiwiSdrPrebuffering.store(kiwiSdrAudioActive(),
                                std::memory_order_relaxed);
    for (const auto& source : m_externalKiwiSources) {
        if (!source) {
            continue;
        }
        source->rxBuffer.clear();
        source->rxPackets.clear();
        source->outputBuffer.clear();
        source->prebuffering = externalKiwiSourceProcessing(*source);
    }

    updateRxBufferStats();
}

void AudioEngine::resetReceivePresentationAudioBuffersForKiwiSource(
    const QString& sourceId)
{
    const QString id = sourceId.trimmed();
    if (id.isEmpty()) {
        return;
    }

    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    for (const auto& source : m_externalKiwiSources) {
        if (!source || source->id != id) {
            continue;
        }
        source->rxBuffer.clear();
        source->rxPackets.clear();
        source->outputBuffer.clear();
        source->prebuffering =
            source->presentationDelayMs > 0
            && externalKiwiSourceProcessing(*source);
        updateRxBufferStats();
        return;
    }
}

AudioEngine::ExternalRxAudioSourceState*
AudioEngine::externalKiwiSource(const QString& sourceId, bool create)
{
    const QString id = sourceId.trimmed();
    if (id.isEmpty()) {
        return nullptr;
    }

    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->id == id) {
            return source.get();
        }
    }

    if (!create) {
        return nullptr;
    }

    auto source = std::make_unique<ExternalRxAudioSourceState>();
    source->id = id;
    source->presentationDelayMs = receivePresentationExternalKiwiDelayMs(
        id, m_externalKiwiReceivePresentationDelaySourceId,
        m_externalKiwiReceivePresentationDelayMs);
    source->prebuffering = true;
    source->clientEffects = std::make_unique<RxClientEffects>();
    m_externalKiwiSources.push_back(std::move(source));
    return m_externalKiwiSources.back().get();
}

std::unique_ptr<SpectralNR>
AudioEngine::createNr2Filter(const QString& label, bool forceLegacyGeometry,
                            int producerRate) const
{
    // The demo (SimBackend) delivers native 128-sample frames — exactly one hop of
    // the ORIGINAL 256/2 geometry, but only half a hop of the improved 1024/4
    // geometry (#4400). Under 1024/4 the tiny frames misalign the overlap-add
    // cadence: audible wobble, over-attenuation, and the downstream DSP/RADE (which
    // key off NR2's output) go dead. So the MAIN-source filter uses the original
    // geometry when the connected source is the demo, while real radios and Kiwi
    // (larger, hop-aligned blocks) keep the improved 1024 geometry.
    const bool useOriginal = forceLegacyGeometry;
    const int fftSize = useOriginal ? kNr2OriginalFftSize : kNr2FftSize;
    const int overlap = useOriginal ? kNr2OriginalOverlap : kNr2Overlap;
    auto filter = std::make_unique<SpectralNR>(
        fftSize * producerRate / DEFAULT_SAMPLE_RATE, producerRate, overlap, useOriginal);
    if (filter->hasPlanFailed()) {
        qCWarning(lcAudio).noquote()
            << "AudioEngine: NR2 plan creation failed for" << label;
        return {};
    }
    return filter;
}

std::unique_ptr<RNNoiseFilter>
AudioEngine::createRn2Filter(const QString& label, int producerRate) const
{
    auto filter = std::make_unique<RNNoiseFilter>(
        RNNoiseFilter::OutputMode::PreserveRxStereo,
        producerRate == 48000 ? RNNoiseFilter::RateDomain::Native48k
                              : RNNoiseFilter::RateDomain::Legacy24k);
    if (!filter->isValid()) {
        qCWarning(lcAudio).noquote()
            << "AudioEngine: RN2 rnnoise_create() failed for" << label;
        return {};
    }
    // Restore the feature-owned RN2 configuration.
    applyRn2Settings(*filter);
    return filter;
}

#ifdef HAVE_SPECBLEACH
std::unique_ptr<SpecbleachFilter>
AudioEngine::createNr4Filter(const QString& label, int producerRate) const
{
    auto filter = std::make_unique<SpecbleachFilter>(producerRate);
    if (!filter->isValid()) {
        qCWarning(lcAudio).noquote()
            << "AudioEngine: NR4 initialization failed for" << label;
        return {};
    }
    return filter;
}
#endif

#ifdef __APPLE__
std::unique_ptr<MacNRFilter>
AudioEngine::createMnrFilter(const QString& label, int producerRate) const
{
    auto filter = std::make_unique<MacNRFilter>(producerRate);
    if (!filter->isValid()) {
        qCWarning(lcAudio).noquote()
            << "AudioEngine: MNR vDSP setup failed for" << label;
        return {};
    }
    filter->setStrength(m_mnrStrength.load());
    return filter;
}
#endif

std::unique_ptr<NnrFilter>
AudioEngine::createNnrFilter(const QString& label, int modelSlot,
                             int producerRate) const
{
    auto filter = std::make_unique<NnrFilter>(producerRate);
    if (!filter->isValid()) {
        qCWarning(lcAudio).noquote()
            << "AudioEngine: NNR create_nnr() failed for" << label;
        return {};
    }
    filter->setStrength(m_nnrStrength.load());
    // Callers derive the slot from the persisted request, not
    // m_nnrAppliedSlot: that lags a pending switch by one audio block, and
    // seeding from it rebuilt a sample-rate change on the old model (#5687).
    filter->setModel(modelSlot);
    filter->setAlpha(NnrSettings::alpha());
    filter->setAlphaKnee(NnrSettings::alphaKnee());
    filter->setTau(NnrSettings::tau());
    filter->setMaxGain(NnrSettings::maxGain());
    filter->setSmoothing(NnrSettings::smoothAttackMs(), NnrSettings::smoothReleaseMs());
    return filter;
}

int AudioEngine::nnrMainRxSlot() const
{
    return Nnr::modelSlotFor(NnrSettings::model(), rxModeCw());
}

NnrFilter* AudioEngine::nnrForSource(
    RxDspSource source,
    ExternalRxAudioSourceState* externalSource) const
{
    if (externalSource) {
        return externalSource->nnr.get();
    }
    return source == RxDspSource::KiwiSdr ? m_kiwiSdrNnr.get() : m_nnr.get();
}

#ifdef HAVE_DFNR
std::unique_ptr<DeepFilterFilter>
AudioEngine::createDfnrFilter(const QString& label, int producerRate) const
{
    auto filter = std::make_unique<DeepFilterFilter>(producerRate);
    if (!filter->isValid()) {
        qCWarning(lcAudio).noquote()
            << "AudioEngine: DFNR df_create() failed for" << label;
        return {};
    }
    return filter;
}
#endif

#ifdef HAVE_NVIDIA_AFX
std::unique_ptr<NvidiaAfxFilter>
AudioEngine::createNvAfxFilter(const QString& label, int producerRate) const
{
    auto filter = std::make_unique<NvidiaAfxFilter>(QString(), producerRate);
    if (!filter->isValid()) {
        qCWarning(lcAudio).noquote()
            << "AudioEngine: NVIDIA AFX denoiser unavailable for" << label
            << "-" << filter->lastError();
        return {};
    }
    return filter;
}
#endif

bool AudioEngine::ensureLegacyKiwiDspState()
{
    quint64 configurationGeneration = 0;
    bool needNr2 = false;
    bool needRn2 = false;
#ifdef HAVE_SPECBLEACH
    bool needNr4 = false;
#endif
#ifdef __APPLE__
    bool needMnr = false;
#endif
#ifdef HAVE_DFNR
    bool needDfnr = false;
#endif
    bool needNnr = false;
#ifdef HAVE_NVIDIA_AFX
    bool needNvAfx = false;
#endif
    {
        std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
        if (!kiwiSdrAudioActive() || m_legacyKiwiDspInitializationPending) {
            return true;
        }
        needNr2 = m_nr2Enabled.load(std::memory_order_relaxed) && m_nr2
            && !m_kiwiSdrNr2;
        needRn2 = m_rn2Enabled.load(std::memory_order_relaxed) && m_rn2
            && !m_kiwiSdrRn2;
#ifdef HAVE_SPECBLEACH
        needNr4 = m_nr4Enabled.load(std::memory_order_relaxed) && m_nr4
            && !m_kiwiSdrNr4;
#endif
#ifdef __APPLE__
        needMnr = m_mnrEnabled.load(std::memory_order_relaxed) && m_mnr
            && !m_kiwiSdrMnr;
#endif
#ifdef HAVE_DFNR
        needDfnr = m_dfnrEnabled.load(std::memory_order_relaxed) && m_dfnr
            && !m_kiwiSdrDfnr;
#endif
        needNnr = m_nnrEnabled.load(std::memory_order_relaxed) && m_nnr
            && !m_kiwiSdrNnr;
#ifdef HAVE_NVIDIA_AFX
        needNvAfx = m_nvAfxEnabled.load(std::memory_order_relaxed) && m_nvAfx
            && !m_kiwiSdrNvAfx;
#endif
        m_legacyKiwiDspInitializationPending = needNr2 || needRn2
#ifdef HAVE_SPECBLEACH
            || needNr4
#endif
#ifdef __APPLE__
            || needMnr
#endif
#ifdef HAVE_DFNR
            || needDfnr
#endif
            || needNnr
#ifdef HAVE_NVIDIA_AFX
            || needNvAfx
#endif
            ;
        if (!m_legacyKiwiDspInitializationPending) {
            return true;
        }
        configurationGeneration = m_dspConfigurationGeneration;
    }

    bool ok = true;
    std::unique_ptr<SpectralNR> nr2;
    std::unique_ptr<RNNoiseFilter> rn2;
#ifdef HAVE_SPECBLEACH
    std::unique_ptr<SpecbleachFilter> nr4;
#endif
#ifdef __APPLE__
    std::unique_ptr<MacNRFilter> mnr;
#endif
#ifdef HAVE_DFNR
    std::unique_ptr<DeepFilterFilter> dfnr;
#endif
    std::unique_ptr<NnrFilter> nnr;
#ifdef HAVE_NVIDIA_AFX
    std::unique_ptr<NvidiaAfxFilter> nvAfx;
#endif

    if (needNr2) {
        nr2 = createNr2Filter(QStringLiteral("legacy Kiwi"));
        if (!nr2) {
            ok = false;
        }
    }
    if (needRn2) {
        rn2 = createRn2Filter(QStringLiteral("legacy Kiwi"));
        ok = ok && static_cast<bool>(rn2);
    }
#ifdef HAVE_SPECBLEACH
    if (needNr4) {
        nr4 = createNr4Filter(QStringLiteral("legacy Kiwi"));
        ok = ok && static_cast<bool>(nr4);
    }
#endif
#ifdef __APPLE__
    if (needMnr) {
        mnr = createMnrFilter(QStringLiteral("legacy Kiwi"));
        ok = ok && static_cast<bool>(mnr);
    }
#endif
#ifdef HAVE_DFNR
    if (needDfnr) {
        dfnr = createDfnrFilter(QStringLiteral("legacy Kiwi"));
        ok = ok && static_cast<bool>(dfnr);
    }
#endif
    if (needNnr) {
        nnr = createNnrFilter(QStringLiteral("legacy Kiwi"), NnrSettings::model());
        ok = ok && static_cast<bool>(nnr);
    }
#ifdef HAVE_NVIDIA_AFX
    if (needNvAfx) {
        nvAfx = createNvAfxFilter(QStringLiteral("legacy Kiwi"));
        ok = ok && static_cast<bool>(nvAfx);
    }
#endif

    bool retryForNewConfiguration = false;
    {
        std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
        m_legacyKiwiDspInitializationPending = false;
        if (!kiwiSdrAudioActive()) {
            return ok;
        }
        if (needNr2 && m_nr2Enabled && m_nr2 && !m_kiwiSdrNr2) {
            if (nr2) {
                copyNr2Settings(*m_nr2, *nr2);
            }
            m_kiwiSdrNr2 = std::move(nr2);
        }
        if (needRn2 && m_rn2Enabled && m_rn2 && !m_kiwiSdrRn2) {
            m_kiwiSdrRn2 = std::move(rn2);
        }
#ifdef HAVE_SPECBLEACH
        if (needNr4 && m_nr4Enabled && m_nr4 && !m_kiwiSdrNr4) {
            if (nr4) {
                copyNr4Settings(*m_nr4, *nr4);
            }
            m_kiwiSdrNr4 = std::move(nr4);
        }
#endif
#ifdef __APPLE__
        if (needMnr && m_mnrEnabled && m_mnr && !m_kiwiSdrMnr) {
            if (mnr) {
                mnr->setStrength(m_mnrStrength.load());
            }
            m_kiwiSdrMnr = std::move(mnr);
        }
#endif
#ifdef HAVE_DFNR
        if (needDfnr && m_dfnrEnabled && m_dfnr && !m_kiwiSdrDfnr) {
            if (dfnr) {
                copyDfnrSettings(*m_dfnr, *dfnr);
            }
            m_kiwiSdrDfnr = std::move(dfnr);
        }
#endif
        // No settings copy: createNnrFilter() applies strength from the
        // engine's atomic and the model from NnrSettings (the persisted
        // request), so a fresh instance is already in sync. Previously read as
        // the engine's own atomics, which are the source of truth for both.
        if (needNnr && m_nnrEnabled && m_nnr && !m_kiwiSdrNnr) {
            m_kiwiSdrNnr = std::move(nnr);
        }
#ifdef HAVE_NVIDIA_AFX
        if (needNvAfx && m_nvAfxEnabled && m_nvAfx && !m_kiwiSdrNvAfx) {
            if (nvAfx) {
                nvAfx->setIntensity(m_nvAfx->intensity());
            }
            m_kiwiSdrNvAfx = std::move(nvAfx);
        }
#endif
        retryForNewConfiguration =
            configurationGeneration != m_dspConfigurationGeneration;
    }
    if (retryForNewConfiguration) {
        ok = ensureLegacyKiwiDspState() && ok;
    }
    return ok;
}

bool AudioEngine::ensureExternalKiwiSourceDspState(
    const QString& sourceId)
{
    quint64 configurationGeneration = 0;
    const QString id = sourceId.trimmed();
    if (id.isEmpty()) {
        return false;
    }

    const auto findSource = [this, &id]() -> ExternalRxAudioSourceState* {
        for (const auto& candidate : m_externalKiwiSources) {
            if (candidate && candidate->id == id) {
                return candidate.get();
            }
        }
        return nullptr;
    };

    bool needNr2 = false;
    bool needRn2 = false;
#ifdef HAVE_SPECBLEACH
    bool needNr4 = false;
#endif
#ifdef __APPLE__
    bool needMnr = false;
#endif
#ifdef HAVE_DFNR
    bool needDfnr = false;
#endif
    bool needNnr = false;
#ifdef HAVE_NVIDIA_AFX
    bool needNvAfx = false;
#endif
    {
        std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
        ExternalRxAudioSourceState* source = findSource();
        if (!source || !externalKiwiSourceProcessing(*source)
            || source->dspInitializationPending) {
            return true;
        }
        needNr2 = m_nr2Enabled.load(std::memory_order_relaxed) && m_nr2
            && !source->nr2;
        needRn2 = m_rn2Enabled.load(std::memory_order_relaxed) && m_rn2
            && !source->rn2;
#ifdef HAVE_SPECBLEACH
        needNr4 = m_nr4Enabled.load(std::memory_order_relaxed) && m_nr4
            && !source->nr4;
#endif
#ifdef __APPLE__
        needMnr = m_mnrEnabled.load(std::memory_order_relaxed) && m_mnr
            && !source->mnr;
#endif
#ifdef HAVE_DFNR
        needDfnr = m_dfnrEnabled.load(std::memory_order_relaxed) && m_dfnr
            && !source->dfnr;
#endif
        needNnr = m_nnrEnabled.load(std::memory_order_relaxed) && m_nnr
            && !source->nnr;
#ifdef HAVE_NVIDIA_AFX
        needNvAfx = m_nvAfxEnabled.load(std::memory_order_relaxed) && m_nvAfx
            && !source->nvAfx;
#endif
        source->dspInitializationPending = needNr2 || needRn2
#ifdef HAVE_SPECBLEACH
            || needNr4
#endif
#ifdef __APPLE__
            || needMnr
#endif
#ifdef HAVE_DFNR
            || needDfnr
#endif
            || needNnr
#ifdef HAVE_NVIDIA_AFX
            || needNvAfx
#endif
            ;
        if (!source->dspInitializationPending) {
            return true;
        }
        configurationGeneration = m_dspConfigurationGeneration;
    }

    bool ok = true;
    std::unique_ptr<SpectralNR> nr2;
    std::unique_ptr<RNNoiseFilter> rn2;
#ifdef HAVE_SPECBLEACH
    std::unique_ptr<SpecbleachFilter> nr4;
#endif
#ifdef __APPLE__
    std::unique_ptr<MacNRFilter> mnr;
#endif
#ifdef HAVE_DFNR
    std::unique_ptr<DeepFilterFilter> dfnr;
#endif
    std::unique_ptr<NnrFilter> nnr;
#ifdef HAVE_NVIDIA_AFX
    std::unique_ptr<NvidiaAfxFilter> nvAfx;
#endif

    if (needNr2) {
        nr2 = createNr2Filter(QStringLiteral("external Kiwi %1").arg(id));
        if (!nr2) {
            ok = false;
        }
    }
    if (needRn2) {
        rn2 = createRn2Filter(QStringLiteral("external Kiwi %1").arg(id));
        ok = ok && static_cast<bool>(rn2);
    }
#ifdef HAVE_SPECBLEACH
    if (needNr4) {
        nr4 = createNr4Filter(QStringLiteral("external Kiwi %1").arg(id));
        ok = ok && static_cast<bool>(nr4);
    }
#endif
#ifdef __APPLE__
    if (needMnr) {
        mnr = createMnrFilter(QStringLiteral("external Kiwi %1").arg(id));
        ok = ok && static_cast<bool>(mnr);
    }
#endif
#ifdef HAVE_DFNR
    if (needDfnr) {
        dfnr = createDfnrFilter(QStringLiteral("external Kiwi %1").arg(id));
        ok = ok && static_cast<bool>(dfnr);
    }
#endif
    if (needNnr) {
        nnr = createNnrFilter(QStringLiteral("external Kiwi %1").arg(id),
                              NnrSettings::model());
        ok = ok && static_cast<bool>(nnr);
    }
#ifdef HAVE_NVIDIA_AFX
    if (needNvAfx) {
        nvAfx = createNvAfxFilter(QStringLiteral("external Kiwi %1").arg(id));
        ok = ok && static_cast<bool>(nvAfx);
    }
#endif

    bool retryForNewConfiguration = false;
    {
        std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
        ExternalRxAudioSourceState* source = findSource();
        if (!source) {
            return ok;
        }
        source->dspInitializationPending = false;
        if (!externalKiwiSourceProcessing(*source)) {
            return ok;
        }
        if (needNr2 && m_nr2Enabled && m_nr2 && !source->nr2) {
            if (nr2) {
                copyNr2Settings(*m_nr2, *nr2);
            }
            source->nr2 = std::move(nr2);
        }
        if (needRn2 && m_rn2Enabled && m_rn2 && !source->rn2) {
            source->rn2 = std::move(rn2);
        }
#ifdef HAVE_SPECBLEACH
        if (needNr4 && m_nr4Enabled && m_nr4 && !source->nr4) {
            if (nr4) {
                copyNr4Settings(*m_nr4, *nr4);
            }
            source->nr4 = std::move(nr4);
        }
#endif
#ifdef __APPLE__
        if (needMnr && m_mnrEnabled && m_mnr && !source->mnr) {
            if (mnr) {
                mnr->setStrength(m_mnrStrength.load());
            }
            source->mnr = std::move(mnr);
        }
#endif
#ifdef HAVE_DFNR
        if (needDfnr && m_dfnrEnabled && m_dfnr && !source->dfnr) {
            if (dfnr) {
                copyDfnrSettings(*m_dfnr, *dfnr);
            }
            source->dfnr = std::move(dfnr);
        }
#endif
        if (needNnr && m_nnrEnabled && m_nnr && !source->nnr) {
            // The slice's mode may have changed while the filter was built.
            if (nnr) {
                nnr->setModel(Nnr::modelSlotFor(NnrSettings::model(), source->cwMode));
            }
            source->nnr = std::move(nnr);
        }
#ifdef HAVE_NVIDIA_AFX
        if (needNvAfx && m_nvAfxEnabled && m_nvAfx && !source->nvAfx) {
            if (nvAfx) {
                nvAfx->setIntensity(m_nvAfx->intensity());
            }
            source->nvAfx = std::move(nvAfx);
        }
#endif
        retryForNewConfiguration =
            configurationGeneration != m_dspConfigurationGeneration;
    }
    if (retryForNewConfiguration) {
        ok = ensureExternalKiwiSourceDspState(id) && ok;
    }
    return ok;
}

bool AudioEngine::ensureAllKiwiDspState()
{
    bool ok = ensureLegacyKiwiDspState();
    QStringList sourceIds;
    {
        std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
        for (const auto& source : m_externalKiwiSources) {
            if (source && externalKiwiSourceProcessing(*source)) {
                sourceIds.append(source->id);
            }
        }
    }
    for (const QString& sourceId : sourceIds) {
        ok = ensureExternalKiwiSourceDspState(sourceId) && ok;
    }
    return ok;
}

void AudioEngine::scheduleAllKiwiDspStateInitialization()
{
    std::lock_guard<std::mutex> lock(m_dspInitializationTasksMutex);
    if (m_dspInitializationStopping) {
        return;
    }
    QFuture<void> task = QtConcurrent::run([this]() {
        ensureAllKiwiDspState();
    });
    m_dspInitializationTasks.addFuture(task);
}

void AudioEngine::resetLegacyKiwiDspState()
{
    if (m_legacyKiwiClientEffects) {
        m_legacyKiwiClientEffects->reset();
    }
    if (m_nr2Enabled && m_kiwiSdrNr2) {
        m_kiwiSdrNr2->reset();
    }
    if (m_rn2Enabled && m_kiwiSdrRn2) {
        m_kiwiSdrRn2->reset();
    }
#ifdef HAVE_SPECBLEACH
    if (m_nr4Enabled && m_kiwiSdrNr4) {
        m_kiwiSdrNr4 = createNr4Filter(QStringLiteral("Kiwi epoch"));
        if (m_kiwiSdrNr4) {
            applyNr4SettingsFromAppSettings(*m_kiwiSdrNr4);
        }
    }
#endif
#ifdef __APPLE__
    if (m_mnrEnabled && m_kiwiSdrMnr) {
        m_kiwiSdrMnr->reset();
    }
#endif
#ifdef HAVE_DFNR
    if (m_dfnrEnabled && m_kiwiSdrDfnr) {
        m_kiwiSdrDfnr->reset();
    }
#endif
    if (m_nnrEnabled && m_kiwiSdrNnr) {
        m_kiwiSdrNnr->reset();
    }
#ifdef HAVE_NVIDIA_AFX
    if (m_nvAfxEnabled && m_kiwiSdrNvAfx) {
        m_kiwiSdrNvAfx = createNvAfxFilter(QStringLiteral("Kiwi epoch"));
        if (m_kiwiSdrNvAfx) {
            m_kiwiSdrNvAfx->setIntensity(NvidiaBnrSettings::intensity());
        }
    }
#endif
}

void AudioEngine::clearLegacyKiwiDspState()
{
    m_kiwiSdrRxResampler.reset();
    m_kiwiSdrRxResamplerR.reset();
    if (m_legacyKiwiClientEffects) {
        m_legacyKiwiClientEffects->reset();
    }
    m_kiwiSdrNr2.reset();
    m_kiwiSdrNr2Output.clear();
    m_kiwiSdrRn2.reset();
#ifdef HAVE_SPECBLEACH
    m_kiwiSdrNr4.reset();
#endif
#ifdef __APPLE__
    m_kiwiSdrMnr.reset();
#endif
#ifdef HAVE_DFNR
    m_kiwiSdrDfnr.reset();
#endif
    m_kiwiSdrNnr.reset();
#ifdef HAVE_NVIDIA_AFX
    m_kiwiSdrNvAfx.reset();
#endif
}

void AudioEngine::resetExternalKiwiDspState(ExternalRxAudioSourceState& source)
{
    if (source.clientEffects) {
        source.clientEffects->reset();
    }
    if (m_nr2Enabled && source.nr2) {
        source.nr2->reset();
    }
    if (m_rn2Enabled && source.rn2) {
        source.rn2->reset();
    }
#ifdef HAVE_SPECBLEACH
    if (m_nr4Enabled && source.nr4) {
        source.nr4 = createNr4Filter(QStringLiteral("Kiwi epoch"));
        if (source.nr4) {
            applyNr4SettingsFromAppSettings(*source.nr4);
        }
    }
#endif
#ifdef __APPLE__
    if (m_mnrEnabled && source.mnr) {
        source.mnr->reset();
    }
#endif
#ifdef HAVE_DFNR
    if (m_dfnrEnabled && source.dfnr) {
        source.dfnr->reset();
    }
#endif
    if (m_nnrEnabled && source.nnr) {
        source.nnr->reset();
    }
#ifdef HAVE_NVIDIA_AFX
    if (m_nvAfxEnabled && source.nvAfx) {
        source.nvAfx = createNvAfxFilter(QStringLiteral("Kiwi epoch"));
        if (source.nvAfx) {
            source.nvAfx->setIntensity(NvidiaBnrSettings::intensity());
        }
    }
#endif
}

void AudioEngine::clearExternalKiwiDspState(ExternalRxAudioSourceState& source)
{
    source.rxResampler.reset();
    source.rxResamplerR.reset();
    if (source.clientEffects) {
        source.clientEffects->reset();
    }
    source.nr2.reset();
    source.nr2Output.clear();
    source.rn2.reset();
#ifdef HAVE_SPECBLEACH
    source.nr4.reset();
#endif
#ifdef __APPLE__
    source.mnr.reset();
#endif
#ifdef HAVE_DFNR
    source.dfnr.reset();
#endif
#ifdef HAVE_NVIDIA_AFX
    source.nvAfx.reset();
#endif
}

RNNoiseFilter* AudioEngine::rn2ForSource(
    RxDspSource source,
    ExternalRxAudioSourceState* externalSource) const
{
    if (externalSource) {
        return externalSource->rn2.get();
    }
    return source == RxDspSource::KiwiSdr ? m_kiwiSdrRn2.get() : m_rn2.get();
}

#ifdef HAVE_SPECBLEACH
SpecbleachFilter* AudioEngine::nr4ForSource(
    RxDspSource source,
    ExternalRxAudioSourceState* externalSource) const
{
    if (externalSource) {
        return externalSource->nr4.get();
    }
    return source == RxDspSource::KiwiSdr ? m_kiwiSdrNr4.get() : m_nr4.get();
}
#endif

#ifdef __APPLE__
MacNRFilter* AudioEngine::mnrForSource(
    RxDspSource source,
    ExternalRxAudioSourceState* externalSource) const
{
    if (externalSource) {
        return externalSource->mnr.get();
    }
    return source == RxDspSource::KiwiSdr ? m_kiwiSdrMnr.get() : m_mnr.get();
}
#endif

#ifdef HAVE_DFNR
DeepFilterFilter* AudioEngine::dfnrForSource(
    RxDspSource source,
    ExternalRxAudioSourceState* externalSource) const
{
    if (externalSource) {
        return externalSource->dfnr.get();
    }
    return source == RxDspSource::KiwiSdr ? m_kiwiSdrDfnr.get() : m_dfnr.get();
}
#endif

#ifdef HAVE_NVIDIA_AFX
NvidiaAfxFilter* AudioEngine::nvAfxForSource(
    RxDspSource source,
    ExternalRxAudioSourceState* externalSource) const
{
    if (externalSource) {
        return externalSource->nvAfx.get();
    }
    return source == RxDspSource::KiwiSdr ? m_kiwiSdrNvAfx.get() : m_nvAfx.get();
}
#endif

bool AudioEngine::kiwiSdrAudioTransmitMuted() const
{
    return m_kiwiSdrAudioTransmitMuted.load(std::memory_order_relaxed);
}

bool AudioEngine::kiwiSdrAudioActive() const
{
    return m_kiwiSdrAudioEnabled.load(std::memory_order_relaxed)
        && !kiwiSdrAudioTransmitMuted();
}

bool AudioEngine::externalKiwiSourceProcessing(
    const ExternalRxAudioSourceState& source) const
{
    // Deliberately not gated on the transmit mute: managed Kiwi sources keep
    // buffering, draining, and running DSP through TX so audio can resume at
    // unkey without a jitter-buffer re-prime or NR re-convergence. Transmit
    // audibility is enforced by the per-source gate at the final mix.
    return source.enabled && !source.muted;
}

bool AudioEngine::anyExternalKiwiAudioEnabled() const
{
    for (const auto& source : m_externalKiwiSources) {
        if (source && externalKiwiSourceProcessing(*source)) {
            return true;
        }
    }
    return false;
}

bool AudioEngine::anyExternalKiwiBufferQueued() const
{
    for (const auto& source : m_externalKiwiSources) {
        if (source && !source->muted
            && (!source->rxBuffer.isEmpty() || !source->rxPackets.empty()
                || !source->outputBuffer.isEmpty())) {
            return true;
        }
    }
    return false;
}

qsizetype AudioEngine::externalKiwiOutputBufferBytes() const
{
    qsizetype maxBytes = 0;
    for (const auto& source : m_externalKiwiSources) {
        if (source && externalKiwiSourceProcessing(*source)
            && !source->prebuffering) {
            maxBytes = std::max(maxBytes, source->outputBuffer.size());
        }
    }
    return maxBytes;
}

AudioEngine::AudioEngine(QObject* parent)
    : QObject(parent)
    // NOTE: initializer order below MUST match member declaration order in
    // AudioEngine.h (m_cwSidetone/m_cwRecordSidetone are declared before the
    // m_clientEq* block) to keep -Wreorder clean (#4031).
    , m_cwSidetone(std::make_unique<CwSidetoneGenerator>(48000))
    , m_cwRecordSidetone(std::make_unique<CwSidetoneGenerator>(DEFAULT_SAMPLE_RATE))
    , m_clientEqRx(std::make_unique<ClientEq>())
    , m_clientEqTx(std::make_unique<ClientEq>())
    , m_clientCompTx(std::make_unique<ClientComp>())
    , m_clientCompRx(std::make_unique<ClientComp>())
    , m_clientGateRx(std::make_unique<ClientGate>())
    , m_clientTubeTx(std::make_unique<ClientTube>())
    , m_clientTubeRx(std::make_unique<ClientTube>())
    , m_clientPuduTx(std::make_unique<ClientPudu>())
    , m_clientPuduRx(std::make_unique<ClientPudu>())
    , m_clientReverbTx(std::make_unique<ClientReverb>())
    , m_clientClarityTx(std::make_unique<ClientClarity>())
    , m_clientCfcTx(std::make_unique<ClientCfc>())
    , m_clientMultibandTx(std::make_unique<ClientMultiband>())
    , m_clientFinalLimiterTx(std::make_unique<ClientFinalLimiter>())
    , m_clientTxTestTone(std::make_unique<ClientTxTestTone>())
    , m_wsprBeacon(std::make_unique<WsprBeacon>())
    , m_clientQuindarTone(std::make_unique<ClientQuindarTone>())
    , m_txVoiceProcessor(std::make_unique<TxVoiceProcessor>())
{
    m_speakerQueue = std::make_shared<SpeakerFrameQueue>(this,
        [this](const PcmFrame& frame) { feedPcmFrame(frame); });
    // Recorder-sidetone generator: always enabled at a fixed, audible level and
    // centre pan so a Client-Side QSO recording captures the operator's sent
    // CW/CWX regardless of the audible monitor's volume/enable state (#2539).
    // Its pitch is mirrored from the audible generator each TX block.
    m_cwRecordSidetone->setEnabled(true);
    m_cwRecordSidetone->setVolume(0.5f);
    m_cwRecordSidetone->setPan(0.5f);
    // TX-side CW decode mirror (#2417).  Plug the sidetone generator's
    // per-block tap into a downsampler + signal emitter; gated on the
    // m_cwDecodeTxTapEnabled atomic so MainWindow can flip TX-decode on
    // and off without rebuilding any audio plumbing.  Runs on the
    // sidetone audio thread.
    m_cwSidetone->setSampleTap(
        [this](const float* mono, int frames, int sampleRateHz) {
            if (!m_cwDecodeTxTapEnabled.load(std::memory_order_relaxed))
                return;
            if (frames <= 0 || sampleRateHz <= 0) return;
            // CwDecoder::feedAudio expects 24 kHz stereo float32 — the
            // same shape the demodulated mix carries on
            // the RX side.  Decimate 48→24 by averaging consecutive
            // pairs; the sidetone is a single sine well below 12 kHz
            // so the cheap two-tap LPF is sufficient for ggmorse.  For
            // sample rates that are not an integer multiple of 24 kHz
            // (rare — only when the device forced a 44.1 kHz negotiation),
            // fall back to nearest-neighbour stepping.
            constexpr int kTargetHz = 24000;
            QByteArray buf;
            if (sampleRateHz == 48000) {
                const int outFrames = frames / 2;
                if (outFrames <= 0) return;
                buf.resize(outFrames * 2 * static_cast<int>(sizeof(float)));
                auto* out = reinterpret_cast<float*>(buf.data());
                for (int i = 0; i < outFrames; ++i) {
                    const float s = 0.5f * (mono[2 * i] + mono[2 * i + 1]);
                    out[2 * i]     = s;  // L
                    out[2 * i + 1] = s;  // R
                }
            } else {
                const double step =
                    static_cast<double>(sampleRateHz) / kTargetHz;
                const int outFrames =
                    static_cast<int>(static_cast<double>(frames) / step);
                if (outFrames <= 0) return;
                buf.resize(outFrames * 2 * static_cast<int>(sizeof(float)));
                auto* out = reinterpret_cast<float*>(buf.data());
                for (int i = 0; i < outFrames; ++i) {
                    const int srcIdx = static_cast<int>(i * step);
                    const float s = mono[std::min(srcIdx, frames - 1)];
                    out[2 * i]     = s;
                    out[2 * i + 1] = s;
                }
            }
            emit txDecodeAudioReady(buf);
        });

    // RX remains radio-native at 24 kHz. TX voice is prepared below through
    // TxVoiceProcessor in its fixed 48 kHz float processing domain.
    m_legacyKiwiClientEffects = std::make_unique<RxClientEffects>();
    m_clientEqRx->prepare(DEFAULT_SAMPLE_RATE);
    m_clientGateRx->prepare(DEFAULT_SAMPLE_RATE);
    m_clientCompRx->prepare(DEFAULT_SAMPLE_RATE);
    m_clientTubeRx->prepare(DEFAULT_SAMPLE_RATE);
    m_clientPuduRx->prepare(DEFAULT_SAMPLE_RATE);
    // txFinalMonitorPcmReady carries a TxAudioSource and this object lives on
    // its own thread, so every connection to it is queued. A queued connection
    // cannot marshal a type Qt has not been told about, and the failure is a
    // runtime warning and a silently dropped signal — no transmit audio, no
    // compile error to catch it.
    qRegisterMetaType<AetherSDR::TxAudioSource>("AetherSDR::TxAudioSource");
    qRegisterMetaType<AetherSDR::TxStripFacts>("AetherSDR::TxStripFacts");
    m_wsprBeacon->prepare(DEFAULT_SAMPLE_RATE);

    TxVoiceProcessor::Processors txProcessors;
    txProcessors.eq = m_clientEqTx.get();
    txProcessors.comp = m_clientCompTx.get();
    txProcessors.tube = m_clientTubeTx.get();
    txProcessors.pudu = m_clientPuduTx.get();
    txProcessors.reverb = m_clientReverbTx.get();
    txProcessors.clarity = m_clientClarityTx.get();
    txProcessors.cfc = m_clientCfcTx.get();
    txProcessors.multiband = m_clientMultibandTx.get();
    txProcessors.finalLimiter = m_clientFinalLimiterTx.get();
    txProcessors.testTone = m_clientTxTestTone.get();
    txProcessors.quindar = m_clientQuindarTone.get();
    txProcessors.eqTapContext = this;
    txProcessors.eqTap = [](void* context, const float* stereo, int frames) {
        auto* engine = static_cast<AudioEngine*>(context);
        engine->tapClientEqTxFloat32(stereo, frames * 2, 2);
    };
    m_txVoiceProcessor->setProcessors(txProcessors);
    m_txVoiceProcessor->prepare(DEFAULT_SAMPLE_RATE, 16384);
    m_generatedPumpTimer = new QTimer(this);
    m_generatedPumpTimer->setTimerType(Qt::PreciseTimer);
    m_generatedPumpTimer->setInterval(5);
    connect(m_generatedPumpTimer, &QTimer::timeout,
            this, &AudioEngine::pumpGeneratedSource);
    loadClientEqSettings();      // restore persisted bands before first audio
    loadClientCompSettings();    // restore persisted comp params + chain order
    loadClientGateRxSettings();  // restore persisted RX gate params
    loadClientCompRxSettings();  // restore persisted RX comp params
    loadClientTubeRxSettings();  // restore persisted RX tube params
    loadClientPuduRxSettings();  // restore persisted RX PUDU params
    loadClientTubeSettings();    // restore persisted tube params
    loadClientPuduSettings();    // restore persisted PUDU params
    loadClientReverbSettings();  // restore persisted reverb params
    loadClientClarityData();
    loadClientClaritySettings();
    loadClientCfcSettings();
    loadClientMultibandSettings();
    loadClientFinalLimiterSettings();  // restore persisted final-limiter params
    loadClientQuindarSettings();       // restore persisted Quindar tone params
    loadClientRxChainOrder();    // restore persisted RX chain order (Phase 0+)
    loadAetherialTubePreampTxSettings(); // restore TX mic pre-amp toggles (#2813)
    migrateRetiredTxStages();    // a TX gate that was on becomes RN2, once
    dropRetiredSettingsKeys();   // tidy keys no build reads any more

    // Restore saved audio device selections
    auto& s = AppSettings::instance();
    QByteArray savedOutId = s.value("AudioOutputDeviceId", "").toByteArray();
    QByteArray savedInId  = s.value("AudioInputDeviceId",  "").toByteArray();

    if (!savedOutId.isEmpty()) {
        for (const auto& dev : QMediaDevices::audioOutputs()) {
            if (dev.id() == savedOutId) { m_outputDevice = dev; break; }
        }
    }
    if (!savedInId.isEmpty()) {
        for (const auto& dev : QMediaDevices::audioInputs()) {
            if (dev.id() == savedInId) { m_inputDevice = dev; break; }
        }
    }
    publishMicCaptureDevice(m_inputDevice.isNull() ? QMediaDevices::defaultAudioInput()
                                                   : m_inputDevice);

    AudioSummaryLogger::logStartupEnvironment(
        DeviceDiagnostics::buildAudioStartupSnapshot(this, QJsonObject{}));
    logNr2WisdomSummary(QStringLiteral("startup"));

    // Opus TX pacing timer — follows a 10 ms wall-clock schedule. The mic
    // callback and RN2 share this event loop, so late timer events drain a
    // small bounded catch-up batch rather than permanently losing ground.
    m_opusTxPaceTimer = new QTimer(this);
    m_opusTxPaceTimer->setTimerType(Qt::PreciseTimer);
    m_opusTxPaceTimer->setInterval(10);
    m_opusTxPaceClock.start();
    connect(m_opusTxPaceTimer, &QTimer::timeout, this, [this]() {
        const qint64 now = m_opusTxPaceClock.elapsed();
        m_opusTxLongestGapMs = std::max(m_opusTxLongestGapMs, now - m_opusTxLastTickMs);
        m_opusTxLastTickMs = now;
        OpusTxPacer::DrainResult drain =
            m_opusTxPacer.takeDue(now,
                                  TxCoordinator::monotonicMs(),
                                  m_txPacketCount);
        for (const OpusTxPacer::Packet& packet : drain.packets) {
            emit txPacketReady(packet.payload, packet.context);
        }
        if (m_opusTxPacer.queueDepth() <= OpusTxPacer::kMaxPacketsPerDrain) {
            m_opusTxLongestGapMs = 0;   // caught up: an older wait explains no later drop
        }
    });
    m_opusTxPaceTimer->start();

    // RX pacing timer -- processes source queues through their RX DSP paths
    // and drains speaker-ready output into QAudioSink at regular intervals.
    // Includes latency management: caps buffer at ~100ms to prevent unbounded
    // growth when network packets arrive in bursts (common on Windows WASAPI
    // with virtual audio routers like Voicemeeter).
    m_rxTimer = new QTimer(this);
    m_rxTimer->setTimerType(Qt::PreciseTimer);
    m_rxTimer->setInterval(kRxDrainIntervalMs);
    m_lineOutDrainClock.start();
    connect(m_rxTimer, &QTimer::timeout, this, [this]() {
        const qint64 elapsedDrainMs = m_lineOutDrainClock.restart();
        retireInvalidPcmSources();
        const bool deviceRunning = m_audioSink && m_audioDevice && m_audioDevice->isOpen()
            && m_audioSink->state() != QAudio::StoppedState;
        m_rxProcessingRunning.store(deviceRunning || m_lineOutCaptureEnabled,
                                    std::memory_order_release);
        if (!deviceRunning) {
            if (m_lineOutCaptureEnabled) {
                const int drainMs = static_cast<int>(std::clamp<qint64>(
                    elapsedDrainMs, kRxDrainIntervalMs,
                    kLineOutMaxDrainCatchUpMs));
                drainRxAudio(audioBytesForMsAtRate(m_rxOutputRate.load(), drainMs));
            }
            return;
        }
        drainRxAudio(m_audioSink->bytesFree());
    });
    m_rxTimer->start();
}

// The device supplies a byte budget; the same queue, DSP and mix path can be
// driven with an in-memory QIODevice without opening audio or radio hardware.
void AudioEngine::drainRxAudio(qsizetype freeBytes)
{
    const qsizetype capacity = m_audioSink ? m_audioSink->bufferSize() : 0;
    const qsizetype queued = std::clamp(capacity - freeBytes,
        qsizetype{0}, std::max(qsizetype{0}, capacity));
    // Only an open device supplies device bytes; the Line Out budget is stereo.
    const int channels =
        (m_audioDevice && m_audioDevice->isOpen()) ? m_rxDeviceChannels.load() : 2;
    drainRxAudio(rxStereoBytesForDevice(freeBytes, channels),
                 rxStereoBytesForDevice(queued, channels));
}

void AudioEngine::drainRxAudio(qsizetype freeBytes, qsizetype playbackQueuedBytes)
{
    if (retireInvalidPcmSources()) {
        // The device was flushed after the caller sampled its queue.
        playbackQueuedBytes = 0;
    }
    if ((!m_audioDevice || !m_audioDevice->isOpen()) && !m_lineOutCaptureEnabled) {
        return;
    }

    // Cap buffer to bound latency. Default 100ms, user-adjustable for
    // high-jitter connections (VPN, SmartLink) where drops cause choppy audio.
    const int sampleRate = m_rxOutputRate.load();
    const bool kiwiAudio = kiwiSdrAudioActive();
    const bool externalKiwiAudio = anyExternalKiwiAudioEnabled();
    const bool anyKiwiAudio = kiwiAudio || externalKiwiAudio;
    const int configuredBufMs = m_rxBufferCapMs.load();
    const int flexPresentationDelayMs =
        m_flexReceivePresentationDelayMs.load(std::memory_order_relaxed);
    const int kiwiPresentationDelayMs =
        m_kiwiReceivePresentationDelayMs.load(std::memory_order_relaxed);
    int externalKiwiPresentationDelayMs = 0;
    for (const auto& source : m_externalKiwiSources) {
        if (source && externalKiwiSourceProcessing(*source)) {
            externalKiwiPresentationDelayMs =
                std::max(externalKiwiPresentationDelayMs,
                         source->presentationDelayMs);
        }
    }
    const int kiwiPresentationBufferMs =
        anyKiwiAudio
            ? std::max(kiwiPresentationDelayMs,
                       externalKiwiPresentationDelayMs)
            : 0;
    const int presentationBufMs =
        std::max(flexPresentationDelayMs, kiwiPresentationBufferMs);
    const int effectiveBufMs =
        std::max({configuredBufMs,
                  m_rxJitterCapMs.load(),
                  anyKiwiAudio ? kKiwiSdrBufferCapMs : configuredBufMs,
                  presentationBufMs > 0 ? presentationBufMs + 100 : 0});
    const qsizetype sourceMaxBufBytes =
        DEFAULT_SAMPLE_RATE * 2 * static_cast<qsizetype>(sizeof(float))
        * effectiveBufMs / 1000;
    const qsizetype outputMaxBufBytes =
        sampleRate * 2 * static_cast<qsizetype>(sizeof(float))
        * effectiveBufMs / 1000;
    trimRxSourceBuffers(
        audioBytesForMsAtRate(m_rxProducerRate.load(), effectiveBufMs), RxDspSource::Main);
    trimRxSourceBuffers(sourceMaxBufBytes, RxDspSource::KiwiSdr);
    for (const auto& source : m_externalKiwiSources) {
        if (!source) {
            continue;
        }
        trimRxSourceBuffers(sourceMaxBufBytes, RxDspSource::KiwiSdr, source.get());
    }
    if (m_decodedRxBuffer.size() > outputMaxBufBytes) {
        m_decodedRxBuffer.remove(0, m_decodedRxBuffer.size() - outputMaxBufBytes);
    }

    if (playbackQueuedBytes > 0) {
        m_rxUnderrunArmed.store(true, std::memory_order_relaxed);
    }
    if (freeBytes > 0 && m_rxBuffer.isEmpty()
        && m_rxPackets.empty()
        && m_kiwiSdrRxBuffer.isEmpty() && m_kiwiSdrRxPackets.empty()
        && m_rxOutputBuffer.isEmpty()
        && m_kiwiSdrOutputBuffer.isEmpty()
        && m_decodedRxBuffer.isEmpty()
        && !anyExternalKiwiBufferQueued()) {
        if (anyKiwiAudio) {
            m_kiwiSdrPrebuffering.store(true, std::memory_order_relaxed);
            for (const auto& source : m_externalKiwiSources) {
                if (source && externalKiwiSourceProcessing(*source)) {
                    source->prebuffering = true;
                }
            }
        } else if (m_rxJitterPrefillMs.load() <= 0 && playbackQueuedBytes <= 0
                   && m_rxUnderrunArmed.exchange(false, std::memory_order_relaxed)) {
            m_rxBufferUnderrunCount.fetch_add(1);
        }
        if (flexPresentationDelayMs > 0) {
            m_rxPresentationPrebuffering.store(true,
                                               std::memory_order_relaxed);
        }
    }

    // Align to stereo float32 frame boundaries before any arithmetic.
    const qsizetype floatBytes = static_cast<qsizetype>(sizeof(float));
    const qsizetype frameBytes = 2 * floatBytes;
    const qsizetype freeFrames = freeBytes / frameBytes;
    const bool nr2PacketMode = m_nr2Enabled.load(std::memory_order_relaxed);
    const qsizetype flexPrebufferBytes =
        m_rxProducerRate.load() * 2 * static_cast<qsizetype>(sizeof(float))
        * flexPresentationDelayMs / 1000;
    const qsizetype kiwiPresentationDelayBytes =
        DEFAULT_SAMPLE_RATE * 2 * static_cast<qsizetype>(sizeof(float))
        * kiwiPresentationDelayMs / 1000;
    const auto externalKiwiPresentationDelayBytes =
        [](const ExternalRxAudioSourceState& source) {
            return DEFAULT_SAMPLE_RATE * 2
                   * static_cast<qsizetype>(sizeof(float))
                   * source.presentationDelayMs / 1000;
        };
    if (flexPresentationDelayMs <= 0) {
        m_rxPresentationPrebuffering.store(false,
                                           std::memory_order_relaxed);
    } else if (m_rxPresentationPrebuffering.load(std::memory_order_relaxed)) {
        const qsizetype flexQueuedBytes =
            nr2PacketMode ? queuedAudioBytes(m_rxPackets) : m_rxBuffer.size();
        if (flexQueuedBytes >= flexPrebufferBytes) {
            m_rxPresentationPrebuffering.store(false,
                                               std::memory_order_relaxed);
        }
    } else if (m_rxBuffer.isEmpty() && m_rxPackets.empty()
               && m_rxOutputBuffer.isEmpty()) {
        m_rxPresentationPrebuffering.store(true,
                                           std::memory_order_relaxed);
    }
    const int jitterPrefillMs = receiveJitterPrefillMs();
    if (jitterPrefillMs > 0) {
        const qsizetype queuedBytes = m_rxBuffer.size() + queuedAudioBytes(m_rxPackets)
            + rawEquivalentAudioBytes(m_rxOutputBuffer.size()
                + std::max(qsizetype{0}, playbackQueuedBytes), sampleRate, m_rxProducerRate.load());
        const qsizetype reservedBytes = audioBytesForMsAtRate(m_rxProducerRate.load(), flexPresentationDelayMs);
        if (queuedBytes <= reservedBytes && !m_rxJitterPrebuffering.exchange(true)
            && m_rxUnderrunArmed.exchange(false, std::memory_order_relaxed)) {
            m_rxBufferUnderrunCount.fetch_add(1);
        }
        if (queuedBytes >= reservedBytes + audioBytesForMsAtRate(m_rxProducerRate.load(), jitterPrefillMs)) {
            m_rxJitterPrebuffering.store(false);
        }
    }
    // The device queue is part of the jitter cushion. An empty software queue
    // while the device is playing must not restart prefill and withhold PCM.
    const bool flexPresentationPrebuffering =
        m_rxPresentationPrebuffering.load(std::memory_order_relaxed)
        || m_rxJitterPrebuffering.load();

    // Zombie sink watchdog: if we have data waiting but the sink reports
    // zero bytes free for ~2 seconds, the WASAPI handle is likely stale
    // (e.g. after screensaver/idle on Windows with USB audio). (#1361)
    if (m_audioSink && freeBytes == 0 && (!m_rxBuffer.isEmpty()
                           || !m_rxPackets.empty()
                           || !m_decodedRxBuffer.isEmpty()
                           || !m_kiwiSdrRxBuffer.isEmpty()
                           || !m_kiwiSdrRxPackets.empty()
                           || !m_rxOutputBuffer.isEmpty()
                           || !m_kiwiSdrOutputBuffer.isEmpty()
                           || anyExternalKiwiBufferQueued())) {
        if (++m_rxZombieTickCount >= kZombieTickThreshold) {
            m_rxZombieTickCount = 0;
            qCWarning(lcAudio) << "AudioEngine: sink appears zombie (bytesFree stuck at 0 for"
                               << kZombieTickThreshold * 10 << "ms), restarting RX (#1361)";
            QMetaObject::invokeMethod(this, [this, generation = m_rxSinkGeneration]() {
                if (!m_audioSink || generation != m_rxSinkGeneration) {
                    return;
                }
                stopRxStream();
                startRxStream();
            }, Qt::QueuedConnection);
            return;
        }
    } else {
        m_rxZombieTickCount = 0;
    }

    // Audio liveness watchdog: if no audio data has arrived via
    // feedAudioData() for ~15 seconds while the sink is still running,
    // the audio backend may have silently stopped (CoreAudio after
    // extended idle, or the radio stopped sending VITA-49 packets).
    // Restart the sink to re-acquire a fresh handle. (#1411)
    // Not while transmitting: receive audio is then rightly silent, and the restart
    // holds this thread, which also sends the microphone, for a few hundred ms.
    if (m_lastAudioFeedTime.isValid() && m_radioTransmitting.load(std::memory_order_acquire)) {
        m_lastAudioFeedTime.start();
    }
    if (m_lastAudioFeedTime.isValid()
        && m_lastAudioFeedTime.elapsed() > kAudioLivenessTimeoutMs
        && m_rxBuffer.isEmpty()
        && m_rxPackets.empty()
        && m_rxOutputBuffer.isEmpty()
        && m_decodedRxBuffer.isEmpty()
        && m_kiwiSdrOutputBuffer.isEmpty()
        && m_kiwiSdrRxBuffer.isEmpty()
        && m_kiwiSdrRxPackets.empty()
        && !anyExternalKiwiBufferQueued()) {
        qCWarning(lcAudio) << "AudioEngine: no audio data received for"
                           << m_lastAudioFeedTime.elapsed() << "ms, restarting RX (#1411)";
        m_lastAudioFeedTime.start();  // prevent repeated rapid restarts
        QMetaObject::invokeMethod(this, [this, generation = m_rxSinkGeneration]() {
            if (!m_audioSink || generation != m_rxSinkGeneration) {
                return;
            }
            stopRxStream();
            startRxStream();
        }, Qt::QueuedConnection);
        return;
    }

    if (nr2PacketMode) {
        std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
        auto queuedRawEquivalent = [this, sampleRate](qsizetype rawBytes,
                                                qsizetype outputBytes) {
            return rawBytes
                   + rawEquivalentAudioBytes(outputBytes, sampleRate, m_rxProducerRate.load());
        };
        while (!flexPresentationPrebuffering
               && !m_rxPackets.empty()
               && (m_rxOutputBuffer.size() / frameBytes) < freeFrames
               && (flexPrebufferBytes <= 0
                   || queuedRawEquivalent(queuedAudioBytes(m_rxPackets),
                                         m_rxOutputBuffer.size())
                          > flexPrebufferBytes)) {
            QByteArray packet = std::move(m_rxPackets.front());
            m_rxPackets.pop_front();
            processMixedRxAudioData(packet, RxDspSource::Main);
        }
        while (kiwiAudio
               && !m_kiwiSdrPrebuffering.load(std::memory_order_relaxed)
               && !m_kiwiSdrRxPackets.empty()
               && (m_kiwiSdrOutputBuffer.size() / frameBytes) < freeFrames
               && queuedAudioBytes(m_kiwiSdrRxPackets)
                      + rawEquivalentAudioBytes(m_kiwiSdrOutputBuffer.size(),
                                                sampleRate)
                      > kiwiPresentationDelayBytes) {
            QByteArray packet = std::move(m_kiwiSdrRxPackets.front());
            m_kiwiSdrRxPackets.pop_front();
            processMixedRxAudioData(packet, RxDspSource::KiwiSdr);
        }
        for (const auto& source : m_externalKiwiSources) {
            if (!source || !externalKiwiSourceProcessing(*source)) {
                continue;
            }
            const qsizetype sourcePresentationDelayBytes =
                externalKiwiPresentationDelayBytes(*source);
            while (!source->prebuffering
                   && !source->rxPackets.empty()
                   && (source->outputBuffer.size() / frameBytes) < freeFrames
                   && queuedAudioBytes(source->rxPackets)
                          + rawEquivalentAudioBytes(source->outputBuffer.size(),
                                                    sampleRate)
                          > sourcePresentationDelayBytes) {
                QByteArray packet = std::move(source->rxPackets.front());
                source->rxPackets.pop_front();
                processMixedRxAudioData(packet, RxDspSource::KiwiSdr, source.get());
            }
        }
    }

    if (kiwiAudio
        && m_kiwiSdrPrebuffering.load(std::memory_order_relaxed)) {
        // KiwiSDR uncompressed audio is observed as 512-sample 12 kHz
        // blocks (~43 ms), but WebSocket delivery bunches frames with
        // >100 ms gaps. Hold only the Kiwi jitter buffer before mixing;
        // the normal Flex RX buffer must keep draining while Kiwi fills.
        const int prebufferMs = std::min(
            std::max(kKiwiSdrJitterTargetMs, kiwiPresentationDelayMs),
            effectiveBufMs);
        const qsizetype prebufferBytes =
            DEFAULT_SAMPLE_RATE * 2 * static_cast<qsizetype>(sizeof(float))
            * prebufferMs / 1000;
        const qsizetype bufferedBytes =
            nr2PacketMode
                ? queuedAudioBytes(m_kiwiSdrRxPackets)
                      + rawEquivalentAudioBytes(m_kiwiSdrOutputBuffer.size(),
                                                sampleRate)
                : m_kiwiSdrRxBuffer.size();
        if (bufferedBytes >= prebufferBytes) {
            m_kiwiSdrPrebuffering.store(false, std::memory_order_relaxed);
        }
    }
    for (const auto& source : m_externalKiwiSources) {
        if (!source || !externalKiwiSourceProcessing(*source)
            || !source->prebuffering) {
            continue;
        }
        const int prebufferMs = std::min(
            std::max(kKiwiSdrJitterTargetMs,
                     source->presentationDelayMs),
            effectiveBufMs);
        const qsizetype prebufferBytes =
            DEFAULT_SAMPLE_RATE * 2 * static_cast<qsizetype>(sizeof(float))
            * prebufferMs / 1000;
        const qsizetype bufferedBytes =
            nr2PacketMode
                ? queuedAudioBytes(source->rxPackets)
                      + rawEquivalentAudioBytes(source->outputBuffer.size(),
                                                sampleRate)
                : source->rxBuffer.size();
        if (bufferedBytes >= prebufferBytes) {
            source->prebuffering = false;
        }
    }

    const bool kiwiNr2PacketMode = kiwiAudio && nr2PacketMode;
    // Queued packets below the delay target are intentional delay growth,
    // not an underrun; keep playback state live while the queue catches up.
    if (kiwiNr2PacketMode
        && !m_kiwiSdrPrebuffering.load(std::memory_order_relaxed)
        && m_kiwiSdrOutputBuffer.isEmpty()
        && m_kiwiSdrRxPackets.empty()) {
        m_kiwiSdrPrebuffering.store(true, std::memory_order_relaxed);
    }
    const bool kiwiMixActive =
        kiwiAudio && !kiwiNr2PacketMode
        && !m_kiwiSdrPrebuffering.load(std::memory_order_relaxed);
    for (const auto& source : m_externalKiwiSources) {
        if (!source || !externalKiwiSourceProcessing(*source)
            || source->prebuffering) {
            continue;
        }
        // Same as the legacy Kiwi path: packets held for presentation delay
        // should not flip an already-live source back into prebuffering.
        const bool sourceEmpty =
            nr2PacketMode
                ? source->outputBuffer.isEmpty()
                      && source->rxPackets.empty()
                : source->rxBuffer.isEmpty();
        if (sourceEmpty) {
            source->prebuffering = true;
        }
    }
    const qsizetype kiwiMixBytes =
        kiwiMixActive
            ? std::max<qsizetype>(
                  0, m_kiwiSdrRxBuffer.size() - kiwiPresentationDelayBytes)
            : 0;
    // Fill each post-DSP FIFO independently. A prebuffered Kiwi FIFO must
    // not make the timer skip Flex processing, otherwise Flex only leaks
    // into the final mix when the Kiwi FIFO briefly drains.
    const qsizetype queuedMainFrames = m_rxOutputBuffer.size() / frameBytes;
    const qsizetype wantedMainOutputFrames =
        freeFrames > queuedMainFrames ? freeFrames - queuedMainFrames : 0;
    const qsizetype wantedMainNativeFrames =
        sampleRate > 0
            ? (wantedMainOutputFrames * m_rxProducerRate.load() + sampleRate - 1) / sampleRate
            : wantedMainOutputFrames;
    const qsizetype wantedMainNativeBytes = wantedMainNativeFrames * frameBytes;
    const qsizetype availableMainBytes =
        (!nr2PacketMode && !flexPresentationPrebuffering)
            ? std::max<qsizetype>(0, m_rxBuffer.size() - flexPrebufferBytes)
            : 0;
    const qsizetype mainBytes =
        (std::min(wantedMainNativeBytes, availableMainBytes) / frameBytes)
        * frameBytes;
    if (mainBytes > 0) {
        const QByteArray mainPcm = m_rxBuffer.left(mainBytes);
        m_rxBuffer.remove(0, mainBytes);
        processMixedRxAudioData(mainPcm, RxDspSource::Main);
    }

    // With NR2 enabled, Kiwi packets reach their Kiwi-only NR2 state in
    // arrival order, from the packet loop above or from an overflow trim
    // that may split one. Raw Kiwi draining below runs only while NR2 is
    // off.
    const qsizetype queuedKiwiFrames = m_kiwiSdrOutputBuffer.size() / frameBytes;
    const qsizetype wantedKiwiOutputFrames =
        freeFrames > queuedKiwiFrames ? freeFrames - queuedKiwiFrames : 0;
    const qsizetype wantedKiwiNativeFrames =
        sampleRate > 0
            ? (wantedKiwiOutputFrames * DEFAULT_SAMPLE_RATE) / sampleRate
            : wantedKiwiOutputFrames;
    const qsizetype wantedKiwiNativeBytes = wantedKiwiNativeFrames * frameBytes;
    const qsizetype kiwiBytes =
        (std::min(wantedKiwiNativeBytes, kiwiMixBytes) / frameBytes)
        * frameBytes;
    if (kiwiBytes > 0) {
        const QByteArray kiwiPcm = m_kiwiSdrRxBuffer.left(kiwiBytes);
        m_kiwiSdrRxBuffer.remove(0, kiwiBytes);
        processMixedRxAudioData(kiwiPcm, RxDspSource::KiwiSdr);
    }

    // Managed Kiwi RX antennas must keep the same per-source output FIFO
    // boundary with NR2 off as they do with NR2 on. If they are collapsed
    // into the legacy applet Kiwi buffer here, the final mixer ignores
    // them unless the applet-level Kiwi Audio toggle is also enabled.
    if (!nr2PacketMode) {
        for (const auto& source : m_externalKiwiSources) {
            if (!source || !externalKiwiSourceProcessing(*source)
                || source->prebuffering) {
                continue;
            }

            const qsizetype queuedSourceFrames =
                source->outputBuffer.size() / frameBytes;
            const qsizetype wantedSourceOutputFrames =
                freeFrames > queuedSourceFrames
                    ? freeFrames - queuedSourceFrames
                    : 0;
            const qsizetype wantedSourceNativeFrames =
                sampleRate > 0
                    ? (wantedSourceOutputFrames * DEFAULT_SAMPLE_RATE) / sampleRate
                    : wantedSourceOutputFrames;
            const qsizetype wantedSourceNativeBytes =
                wantedSourceNativeFrames * frameBytes;
            const qsizetype availableSourceBytes =
                std::max<qsizetype>(
                    0,
                    source->rxBuffer.size()
                        - externalKiwiPresentationDelayBytes(*source));
            const qsizetype sourceBytes =
                (std::min(wantedSourceNativeBytes, availableSourceBytes)
                 / frameBytes) * frameBytes;
            if (sourceBytes <= 0) {
                continue;
            }

            const QByteArray sourcePcm = source->rxBuffer.left(sourceBytes);
            source->rxBuffer.remove(0, sourceBytes);
            processMixedRxAudioData(
                sourcePcm, RxDspSource::KiwiSdr, source.get());
        }
    }

    const qsizetype kiwiOutputBytes =
        (kiwiAudio
         && !m_kiwiSdrPrebuffering.load(std::memory_order_relaxed))
            ? m_kiwiSdrOutputBuffer.size()
            : 0;
    const qsizetype externalKiwiOutputBytes =
        externalKiwiOutputBufferBytes();
    const qsizetype aggregateKiwiOutputBytes =
        std::max(kiwiOutputBytes, externalKiwiOutputBytes);
    qsizetype len = (freeBytes / frameBytes) * frameBytes;
    len = std::min(len, std::max({m_rxOutputBuffer.size(),
                                  aggregateKiwiOutputBytes,
                                  m_decodedRxBuffer.size()}));
    len = (len / frameBytes) * frameBytes;
    if (len > 0)
    {
        QByteArray chunk;
        // While the TX gate silences every Kiwi source, pause the receive-presentation
        // feed on both sides so ramp-zeroed chunks don't pollute the GCC-PHAT delay
        // estimate. A gate stays held through its post-unkey resume hold, so the pause
        // covers that too; it lifts once any source is audible through its gate.
        const bool kiwiTxGateEngaged = kiwiSdrAudioTransmitMuted();
        bool anyKiwiGateHeld = false;
        bool anyKiwiAudibleThroughGate = false;
        for (const auto& s : m_externalKiwiSources) {
            if (!s || !externalKiwiSourceProcessing(*s)) {
                continue;
            }
            const bool held = !s->keepAudioDuringTx
                && (kiwiTxGateEngaged
                    || !s->txResumeDeadline.hasExpired());
            anyKiwiGateHeld = anyKiwiGateHeld || held;
            anyKiwiAudibleThroughGate =
                anyKiwiAudibleThroughGate || !held;
        }
        const bool presentationPausedForTx =
            (kiwiTxGateEngaged || anyKiwiGateHeld)
            && !anyKiwiAudibleThroughGate;
        // Per-frame gate ramp step; depends only on the device rate, so
        // compute it once for the Flex gate and every Kiwi source alike.
        const float gateStep =
            sampleRate > 0
                ? 1000.0f
                      / (static_cast<float>(kKiwiSdrTxGateRampMs)
                         * static_cast<float>(sampleRate))
                : 1.0f;
        // Delayed-Flex transmit gate: with a Receive Sync delay applied,
        // the Flex presentation buffer holds flexDelayMs of pre-key-down
        // RX audio that would keep playing into the transmission — the
        // radio's own TX-time zero-fill only reaches the speaker after
        // the delay. Mirror the Kiwi design: buffers stay warm and
        // aligned, only the mix contribution ramps. Inactive with no
        // delay so undelayed TX monitor audio is untouched, and FDX
        // never engages the TX mute in the first place.
        const float flexGateTarget =
            (kiwiTxGateEngaged && flexPresentationDelayMs > 0)
                ? 0.0f : 1.0f;
        bool flexGateApplied = false;
        auto applyFlexTxGate = [this, flexGateTarget, gateStep,
                                &flexGateApplied](QByteArray& pcm) {
            flexGateApplied = true;
            if (m_flexTxGateGain == 1.0f && flexGateTarget == 1.0f) {
                return;
            }
            auto* samples = reinterpret_cast<float*>(pcm.data());
            const qsizetype count =
                pcm.size() / static_cast<qsizetype>(sizeof(float));
            float gate = m_flexTxGateGain;
            for (qsizetype i = 0; i + 1 < count; i += 2) {
                if (gate < flexGateTarget) {
                    gate = std::min(flexGateTarget, gate + gateStep);
                } else if (gate > flexGateTarget) {
                    gate = std::max(flexGateTarget, gate - gateStep);
                }
                samples[i] *= gate;
                samples[i + 1] *= gate;
            }
            m_flexTxGateGain = gate;
        };
        auto emitOutputSource = [this, sampleRate, anyKiwiAudio](
                                    const QString& source,
                                    const QString& sourceId,
                                    const QByteArray& pcm,
                                    bool txGated = false) {
            if (!pcm.isEmpty()) {
                captureAutomationAudio(QStringLiteral("output"), source,
                                       sourceId, pcm, sampleRate, 2);
                if (!anyKiwiAudio || txGated) {
                    m_receivePresentationOutputSignalSuppressedCount
                        .fetch_add(1, std::memory_order_relaxed);
                    return;
                }

                m_receivePresentationOutputSignalEmitCount.fetch_add(
                    1, std::memory_order_relaxed);
                emit receivePresentationOutputAudioReady(
                    source, sourceId, pcm, sampleRate);
            }
        };
        if (m_decodedRxBuffer.isEmpty() && aggregateKiwiOutputBytes <= 0) {
            // Fast path: no decoded overlay active -- write the
            // already-processed RX output directly.
            chunk = m_rxOutputBuffer.left(len);
            m_rxOutputBuffer.remove(0, chunk.size());
            applyFlexTxGate(chunk);
            emitOutputSource(QStringLiteral("flex"), QString(), chunk,
                             presentationPausedForTx);
        } else if (m_rxOutputBuffer.isEmpty() && m_decodedRxBuffer.isEmpty()
                   && kiwiOutputBytes > 0 && externalKiwiOutputBytes <= 0) {
            // Fast path: only Kiwi decoded audio is active.
            chunk = m_kiwiSdrOutputBuffer.left(len);
            m_kiwiSdrOutputBuffer.remove(0, chunk.size());
            emitOutputSource(QStringLiteral("kiwi"), QString(), chunk,
                             presentationPausedForTx);
        } else {
            // Mix path: add post-DSP Flex, every post-DSP Kiwi stream,
            // and decoded overlay audio sample-wise at the output device rate.
            chunk = QByteArray(len, '\0');
            auto* out = reinterpret_cast<float*>(chunk.data());
            int activeOutputSources = 0;
            constexpr float kOutputSilenceThreshold = 1.0e-6f;

            const qsizetype rxTake =
                (std::min(len, m_rxOutputBuffer.size()) / floatBytes)
                * floatBytes;
            if (rxTake > 0) {
                QByteArray rxChunk = m_rxOutputBuffer.left(rxTake);
                applyFlexTxGate(rxChunk);
                const auto* rx =
                    reinterpret_cast<const float*>(rxChunk.constData());
                const qsizetype rxSamples = rxTake / floatBytes;
                bool sourceActive = false;
                for (qsizetype i = 0; i < rxSamples; ++i) {
                    sourceActive = sourceActive
                        || std::fabs(rx[i]) > kOutputSilenceThreshold;
                    out[i] += rx[i];
                }
                if (sourceActive) {
                    ++activeOutputSources;
                }
                m_rxOutputBuffer.remove(0, rxTake);
                emitOutputSource(QStringLiteral("flex"), QString(), rxChunk,
                                 presentationPausedForTx);
            }

            const qsizetype kiwiTake =
                (std::min(len, kiwiOutputBytes) / floatBytes)
                * floatBytes;
            if (kiwiTake > 0) {
                const QByteArray kiwiChunk =
                    m_kiwiSdrOutputBuffer.left(kiwiTake);
                const auto* kiwi =
                    reinterpret_cast<const float*>(kiwiChunk.constData());
                const qsizetype kiwiSamples = kiwiTake / floatBytes;
                bool sourceActive = false;
                for (qsizetype i = 0; i < kiwiSamples; ++i) {
                    sourceActive = sourceActive
                        || std::fabs(kiwi[i]) > kOutputSilenceThreshold;
                    out[i] += kiwi[i];
                }
                if (sourceActive) {
                    ++activeOutputSources;
                }
                m_kiwiSdrOutputBuffer.remove(0, kiwiTake);
                emitOutputSource(QStringLiteral("kiwi"), QString(), kiwiChunk,
                                 presentationPausedForTx);
            }

            for (const auto& source : m_externalKiwiSources) {
                if (!source) {
                    continue;
                }
                // Transmit gate: the source keeps draining at real-time
                // rate through TX so playback rejoins the live stream at
                // unkey; only its mix contribution ramps to zero. The
                // short ramp avoids a hard-mute click on both edges. A
                // pending resume deadline extends the hold past unkey
                // ("Resume audio after TX delay").
                const bool gateOpen = source->keepAudioDuringTx
                    || (!kiwiSdrAudioTransmitMuted()
                        && source->txResumeDeadline.hasExpired());
                const float gateTarget = gateOpen ? 1.0f : 0.0f;
                if (!externalKiwiSourceProcessing(*source)
                    || source->prebuffering) {
                    // Silent while skipped: snap the gate DOWNWARD only —
                    // a dry tick or prebuffer stretch spanning the unkey
                    // edge holds the gate and finishes the up-ramp on
                    // the next tick with data instead of hard-stepping
                    // to full amplitude. Mid-TX entry with a stale
                    // full-gain gate is closed at the source setters
                    // (enable/unmute snap the gate to zero while the
                    // transmit gate is engaged), since this loop never
                    // runs for a lone prebuffering source.
                    source->txGateGain =
                        std::min(source->txGateGain, gateTarget);
                    continue;
                }
                const qsizetype sourceTake =
                    (std::min(len, source->outputBuffer.size()) / floatBytes)
                    * floatBytes;
                if (sourceTake <= 0) {
                    source->txGateGain =
                        std::min(source->txGateGain, gateTarget);
                    continue;
                }
                QByteArray sourceChunk = source->outputBuffer.left(sourceTake);
                const auto* kiwi =
                    reinterpret_cast<const float*>(sourceChunk.constData());
                auto* capturedKiwi =
                    reinterpret_cast<float*>(sourceChunk.data());
                const qsizetype kiwiSamples = sourceTake / floatBytes;
                // Whole stereo frames only: len and every outputBuffer
                // append are frame-aligned, so kiwiSamples is even and
                // the unrolled per-frame writes below stay in bounds.
                Q_ASSERT((kiwiSamples & 1) == 0);
                float gate = source->txGateGain;
                bool sourceActive = false;
                for (qsizetype i = 0; i + 1 < kiwiSamples; i += 2) {
                    if (gate < gateTarget) {
                        gate = std::min(gateTarget, gate + gateStep);
                    } else if (gate > gateTarget) {
                        gate = std::max(gateTarget, gate - gateStep);
                    }
                    const float scale = source->gain * gate;
                    const float s0 = kiwi[i] * scale;
                    const float s1 = kiwi[i + 1] * scale;
                    sourceActive = sourceActive
                        || std::fabs(s0) > kOutputSilenceThreshold
                        || std::fabs(s1) > kOutputSilenceThreshold;
                    out[i] += s0;
                    out[i + 1] += s1;
                    capturedKiwi[i] = s0;
                    capturedKiwi[i + 1] = s1;
                }
                source->txGateGain = gate;
                if (sourceActive) {
                    ++activeOutputSources;
                }
                source->outputBuffer.remove(0, sourceTake);
                // Suppress the correlator feed exactly while the mix
                // gate holds this source closed — including the
                // post-unkey resume hold, when the chunks above were
                // just ramped to zero.
                emitOutputSource(QStringLiteral("kiwi"), source->id,
                                 sourceChunk, !gateOpen);
            }

            const qsizetype decodedTake = (std::min(len, m_decodedRxBuffer.size()) / floatBytes) * floatBytes;
            if (decodedTake > 0) {
                const auto* decoded = reinterpret_cast<const float*>(m_decodedRxBuffer.constData());
                const qsizetype decodedSamples = decodedTake / floatBytes;
                bool sourceActive = false;
                for (qsizetype i = 0; i < decodedSamples; ++i) {
                    sourceActive = sourceActive
                        || std::fabs(decoded[i]) > kOutputSilenceThreshold;
                    out[i] += decoded[i];
                }
                if (sourceActive) {
                    ++activeOutputSources;
                }
                m_decodedRxBuffer.remove(0, decodedTake);
            }

            // Single gain/clamp pass after all sources are mixed. Use
            // strict 1/N active-source scaling here: 1/sqrt(N) preserves
            // more loudness but still lets three speech streams hard-clip
            // and sound like NR2 static.
            const qsizetype totalSamples = len / floatBytes;
            const float mixGain = activeOutputSources > 1
                ? 1.0f / static_cast<float>(activeOutputSources)
                : 1.0f;
            for (qsizetype i = 0; i < totalSamples; ++i) {
                out[i] = std::clamp(out[i] * mixGain, -1.0f, 1.0f);
            }
        }

        if (!flexGateApplied) {
            // Flex produced nothing this tick: snap its gate downward
            // only, mirroring the per-source skip snap above.
            m_flexTxGateGain = std::min(m_flexTxGateGain, flexGateTarget);
        }

        // Recheck after processing, before exposing a mixed chunk. If an epoch
        // was revoked during DSP, none of that chunk may reach the device.
        if (retireInvalidPcmSources() || (!m_audioDevice && !m_lineOutCaptureEnabled)) {
            return;
        }
        captureLineOutAudio(chunk, sampleRate);
        if (retireInvalidPcmSources()) { return; }
        if (!m_audioDevice || !m_audioDevice->isOpen()) {
            len = chunk.size();
        } else if (m_rxDeviceChannels.load() == 1) {
            const qint64 written = m_audioDevice->write(downmixStereoFloatToMono(chunk));
            len = written > 0 ? rxStereoBytesForDevice(written, 1) : written;
        } else {
            len = m_audioDevice->write(chunk);
        }
        if (len > 0) {
            if (m_audioDevice && m_audioDevice->isOpen()) {
                m_rxUnderrunArmed.store(true, std::memory_order_relaxed);
            }
            const qsizetype capturedBytes =
                alignedStereoFloatBytes(
                    std::min<qsizetype>(len, chunk.size()));
            if (capturedBytes > 0) {
                captureAutomationAudio(
                    QStringLiteral("final"), QStringLiteral("mix"),
                    QString(), chunk.left(capturedBytes),
                    sampleRate, 2);
            }
        }

        // Stale session watchdog: if we're writing data but processedUSecs()
        // hasn't advanced, the WASAPI session is silently discarding audio
        // (e.g. after Teams/Zoom reconfigures the audio endpoint). (#1569)
        qint64 processed = m_audioSink ? m_audioSink->processedUSecs() : m_lastProcessedUSecs + 1;
        if (processed == m_lastProcessedUSecs) {
            if (++m_rxStaleTickCount >= kStaleTickThreshold) {
                m_rxStaleTickCount = 0;
                qCWarning(lcAudio) << "AudioEngine: sink appears stale (processedUSecs stuck at"
                                   << processed << "for" << kStaleTickThreshold * 10
                                   << "ms), restarting RX (#1569)";
                QMetaObject::invokeMethod(this, [this, generation = m_rxSinkGeneration]() {
                    if (!m_audioSink || generation != m_rxSinkGeneration) {
                        return;
                    }
                    stopRxStream();
                    startRxStream();
                }, Qt::QueuedConnection);
                return;
            }
        } else {
            m_rxStaleTickCount = 0;
            m_lastProcessedUSecs = processed;
        }
    }

    if (m_audioSink && sampleRate > 0) {
        const qsizetype sinkBufferBytes =
            rxStereoBytesForDevice(m_audioSink->bufferSize(), m_rxDeviceChannels.load());
        const qsizetype sinkFreeBytes =
            rxStereoBytesForDevice(m_audioSink->bytesFree(), m_rxDeviceChannels.load());
        const qsizetype sinkQueuedBytes =
            std::clamp(sinkBufferBytes - sinkFreeBytes,
                       static_cast<qsizetype>(0),
                       std::max<qsizetype>(0, sinkBufferBytes));
        const int playbackQueuedMs =
            qBound(0, audioBytesToMs(sinkQueuedBytes, sampleRate), 1000);
        m_rxPlaybackQueuedMs.store(playbackQueuedMs,
                                   std::memory_order_relaxed);
    } else {
        m_rxPlaybackQueuedMs.store(0, std::memory_order_relaxed);
    }

    updateRxBufferStats();
}

AudioEngine::~AudioEngine()
{
    m_speakerQueue->close();
    ShutdownTrace destructorTrace("audio.destructor");
    {
        ShutdownTrace trace("audio.dsp_initialization.join");
        std::lock_guard<std::mutex> lock(m_dspInitializationTasksMutex);
        m_dspInitializationStopping = true;
        m_dspInitializationTasks.waitForFinished();
    }
    stopRxStream();
    stopTxStream();
}

QAudioFormat AudioEngine::makeFormat() const
{
    QAudioFormat fmt;
    fmt.setSampleRate(DEFAULT_SAMPLE_RATE);
    fmt.setChannelCount(2);                        // stereo
    fmt.setSampleFormat(QAudioFormat::Float);
    return fmt;
}

bool AudioEngine::txInputNormalizationTo48k() const
{
    return m_txInputRate != TxVoiceProcessor::kDspRate;
}

QJsonArray AudioEngine::audioEndpointDiagnostics() const
{
    QThread* const ownerThread = thread();
    if (ownerThread && ownerThread != QThread::currentThread()) {
        if (!ownerThread->isRunning()) {
            return {};
        }

        QJsonArray endpoints;
        const bool invoked = QMetaObject::invokeMethod(
            const_cast<AudioEngine*>(this),
            [this, &endpoints]() {
                endpoints = audioEndpointDiagnostics();
            },
            Qt::BlockingQueuedConnection);
        return invoked ? endpoints : QJsonArray{};
    }

    const auto outputDescription = [this]() {
        const QAudioDevice dev = m_outputDevice.isNull()
            ? QMediaDevices::defaultAudioOutput()
            : m_outputDevice;
        return dev.isNull() ? QStringLiteral("Unavailable") : dev.description();
    };
    const auto inputDescription = [this]() {
        const QAudioDevice dev = m_inputDevice.isNull()
            ? QMediaDevices::defaultAudioInput()
            : m_inputDevice;
        return dev.isNull() ? QStringLiteral("Unavailable") : dev.description();
    };

    QJsonArray endpoints;

    const bool rxRunning = m_audioSink != nullptr;
    const bool rxDeviceOpen = !m_audioDevice.isNull() && m_audioDevice->isOpen();
    QJsonObject rx;
    rx["name"] = QStringLiteral("RX output");
    rx["direction"] = QStringLiteral("rx");
    rx["kind"] = QStringLiteral("sink");
    rx["backend"] = QStringLiteral("QAudioSink");
    rx["device"] = outputDescription();
    rx["running"] = rxRunning;
    rx["operational"] = rxRunning && rxDeviceOpen;
    rx["device_open"] = rxDeviceOpen;
    rx["state"] = rxRunning ? audioStateName(m_audioSink->state()) : QStringLiteral("Stopped");
    rx["error"] = rxRunning ? audioErrorName(m_audioSink->error()) : QStringLiteral("NoError");
    rx["sample_rate_hz"] = rxRunning ? QJsonValue(m_rxBufferSampleRate.load()) : QJsonValue();
    rx["channel_count"] = rxRunning ? QJsonValue(m_rxDeviceChannels.load()) : QJsonValue();
    rx["sample_format"] = rxRunning ? QStringLiteral("Float") : QString();
    rx["producer_sample_rate"] = m_rxProducerRate.load();
    rx["resampling_active"] = rxRunning ? QJsonValue(m_rxOutputRate.load() != m_rxProducerRate.load()) : QJsonValue();
    rx["buffer_bytes"] = static_cast<double>(m_rxBufferBytes.load());
    rx["buffer_ms"] = m_rxBufferMs.load();
    rx["buffer_capacity_bytes"] = rxRunning
        ? static_cast<double>(m_audioSink->bufferSize()) : 0.0;
    rx["buffer_peak_bytes"] = static_cast<double>(m_rxBufferPeakBytes.load());
    rx["buffer_peak_ms"] = m_rxBufferPeakMs.load();
    rx["underrun_count"] = static_cast<double>(m_rxBufferUnderrunCount.load());
    rx["jitter_prefill_ms"] = receiveJitterPrefillMs();
    rx["jitter_cap_ms"] = m_rxJitterCapMs.load();
    rx["jitter_prebuffering"] = m_rxJitterPrebuffering.load();
    QJsonObject presentation;
    presentation["flex_delay_ms"] =
        m_flexReceivePresentationDelayMs.load(std::memory_order_relaxed);
    presentation["kiwi_sdr_delay_ms"] =
        m_kiwiReceivePresentationDelayMs.load(std::memory_order_relaxed);
    presentation["flex_prebuffering"] =
        m_rxPresentationPrebuffering.load(std::memory_order_relaxed);
    presentation["kiwi_sdr_prebuffering"] =
        m_kiwiSdrPrebuffering.load(std::memory_order_relaxed);
    const ReceivePresentationAudioQueues queues =
        receivePresentationAudioQueues();
    presentation["playback_queued_ms"] = queues.playbackQueuedMs;
    presentation["flex_raw_buffer_ms"] =
        queues.flexRawBufferMs;
    presentation["flex_output_buffer_ms"] =
        queues.flexOutputBufferMs;
    presentation["kiwi_sdr_raw_buffer_ms"] =
        queues.kiwiSdrRawBufferMs;
    presentation["kiwi_sdr_output_buffer_ms"] =
        queues.kiwiSdrOutputBufferMs;
    presentation["external_kiwi_raw_buffer_ms"] =
        queues.externalKiwiRawBufferMs;
    presentation["external_kiwi_output_buffer_ms"] =
        queues.externalKiwiOutputBufferMs;
    rx["receive_presentation"] = presentation;
    endpoints.append(rx);

    const bool txRunning = m_audioSource != nullptr;
#ifdef Q_OS_MACOS
    const bool txDeviceOpen = m_micBuffer && m_micBuffer->isOpen();
#else
    const bool txDeviceOpen = !m_micDevice.isNull() && m_micDevice->isOpen();
#endif
    QJsonObject tx;
    tx["name"] = QStringLiteral("TX input");
    tx["direction"] = QStringLiteral("tx");
    tx["kind"] = QStringLiteral("source");
    tx["backend"] = QStringLiteral("QAudioSource");
    tx["device"] = inputDescription();
    tx["running"] = txRunning;
    tx["operational"] = txRunning && txDeviceOpen;
    tx["device_open"] = txDeviceOpen;
    tx["state"] = txRunning ? audioStateName(m_audioSource->state()) : QStringLiteral("Stopped");
    tx["error"] = txRunning ? audioErrorName(m_audioSource->error()) : QStringLiteral("NoError");
    tx["sample_rate_hz"] = txRunning ? QJsonValue(m_txInputRate) : QJsonValue();
    tx["channel_count"] = txRunning ? QJsonValue(m_txInputChannels) : QJsonValue();
    tx["sample_format"] = txRunning
        ? AudioSummaryLogger::sampleFormatName(m_txInputFormat)
        : QString();
    const DeviceDiagnostics::TxAudioResamplingRoute txResampling =
        DeviceDiagnostics::txAudioResamplingRoute(
            m_radeMode.load(std::memory_order_acquire),
            m_daxTxMode.load(std::memory_order_acquire),
            m_txInputRate != TxVoiceProcessor::kDspRate,
            m_radeTxNeedsResample);
    const QJsonObject txResamplingFields =
        DeviceDiagnostics::txAudioResamplingDiagnostics(txResampling, txRunning);
    for (auto it = txResamplingFields.begin(); it != txResamplingFields.end(); ++it)
        tx.insert(it.key(), it.value());
    tx["note"] = m_txInputMono ? QStringLiteral("mono input promoted to stereo for radio TX") : QString();
    const TxCaptureHealthTracker::Snapshot txHealth =
        m_txCaptureHealth.snapshot(txCaptureNowMs());
    tx["buffer_bytes_available"] = static_cast<double>(txCaptureBufferedBytes());
    tx["buffer_capacity_bytes"] = static_cast<double>(txCaptureBufferCapacityBytes());
    tx["source_was_active"] = txHealth.sourceWasActive;
    tx["saturation_observed"] = txHealth.saturationObserved;
    tx["tci_suppressed_callbacks"] = static_cast<double>(txHealth.tciSuppressedCallbacks);
    tx["full_buffer_during_tci_observations"] =
        static_cast<double>(txHealth.fullBufferDuringTciObservations);
    tx["idle_during_tci_transitions"] = static_cast<double>(txHealth.idleDuringTciTransitions);
    tx["post_tci_local_tx_while_saturated"] =
        static_cast<double>(txHealth.postTciLocalTxWhileSaturated);
    tx["capture_backlog_discards"] = static_cast<double>(txHealth.captureBacklogDiscards);
    tx["capture_backlog_discarded_bytes"] =
        static_cast<double>(txHealth.captureBacklogDiscardedBytes);
    tx["last_mic_read_age_ms"] = txHealth.lastMicReadAgeMs >= 0
        ? QJsonValue(static_cast<double>(txHealth.lastMicReadAgeMs))
        : QJsonValue();
    endpoints.append(tx);

    const bool sidetoneRunning = m_sidetoneSink && m_sidetoneSink->isRunning();
    QJsonObject sidetone;
    sidetone["name"] = QStringLiteral("CW sidetone");
    sidetone["direction"] = QStringLiteral("tx");
    sidetone["kind"] = QStringLiteral("sink");
    sidetone["backend"] = m_sidetoneSink
        ? QString::fromLatin1(m_sidetoneSink->name())
        : QStringLiteral("not initialized");
    sidetone["device"] = m_sidetoneSink && !m_sidetoneSink->deviceDescription().trimmed().isEmpty()
        ? m_sidetoneSink->deviceDescription()
        : outputDescription();
    sidetone["running"] = sidetoneRunning;
    sidetone["operational"] = sidetoneRunning;
    sidetone["device_open"] = sidetoneRunning;
    sidetone["state"] = sidetoneRunning ? QStringLiteral("Active") : QStringLiteral("Stopped");
    sidetone["error"] = QStringLiteral("NoError");
    sidetone["sample_rate_hz"] = sidetoneRunning ? QJsonValue(m_sidetoneSink->actualRateHz()) : QJsonValue();
    sidetone["channel_count"] = sidetoneRunning ? QJsonValue(m_sidetoneSink->channelCount()) : QJsonValue();
    sidetone["sample_format"] = QString();
    sidetone["resampling_active"] = QJsonValue();
    sidetone["note"] = m_sidetoneSink && m_sidetoneSink->fallbackOccurred()
        ? m_sidetoneSink->fallbackReason()
        : QString();
    endpoints.append(sidetone);

    const bool quindarRunning = m_quindarLocalSink && m_quindarLocalSink->isRunning();
    QJsonObject quindar;
    quindar["name"] = QStringLiteral("Quindar local monitor");
    quindar["direction"] = QStringLiteral("tx");
    quindar["kind"] = QStringLiteral("sink");
    quindar["backend"] = QStringLiteral("QAudioSink");
    quindar["device"] = outputDescription();
    quindar["running"] = quindarRunning;
    quindar["operational"] = quindarRunning;
    quindar["device_open"] = quindarRunning;
    quindar["state"] = quindarRunning ? QStringLiteral("Active") : QStringLiteral("Stopped");
    quindar["error"] = QStringLiteral("NoError");
    quindar["sample_rate_hz"] = quindarRunning ? QJsonValue(m_quindarLocalSink->actualRateHz()) : QJsonValue();
    quindar["channel_count"] = quindarRunning ? QJsonValue(m_quindarLocalSink->channelCount()) : QJsonValue();
    quindar["sample_format"] = quindarRunning ? QStringLiteral("Float") : QString();
    quindar["resampling_active"] = quindarRunning
        ? QJsonValue(m_quindarLocalSink->actualRateHz() != 48000)
        : QJsonValue();
    endpoints.append(quindar);

    return endpoints;
}

QJsonObject AudioEngine::startAutomationAudioCapture(
    int durationMs,
    const QStringList& points)
{
    if (!qEnvironmentVariableIsSet("AETHER_AUTOMATION")) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("audioCapture requires AETHER_AUTOMATION=1")},
        };
    }

    QStringList normalizedPoints;
    normalizedPoints.reserve(points.size());
    for (const QString& point : points) {
        const QString normalized = point.trimmed().toLower();
        if (!normalized.isEmpty()) {
            normalizedPoints.append(normalized);
        }
    }

    const bool allPoints =
        normalizedPoints.isEmpty()
        || normalizedPoints.contains(QStringLiteral("all"));
    const bool captureRaw =
        allPoints || normalizedPoints.contains(QStringLiteral("raw"));
    const bool capturePost =
        allPoints || normalizedPoints.contains(QStringLiteral("post"));
    const bool captureOutput =
        allPoints || normalizedPoints.contains(QStringLiteral("output"));
    const bool captureFinal =
        allPoints || normalizedPoints.contains(QStringLiteral("final"));
    if (!captureRaw && !capturePost && !captureOutput && !captureFinal) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("audioCapture start points must include raw, post, output, final, or all")},
        };
    }

    const int boundedDurationMs =
        qBound(100, durationMs, kAutomationAudioCaptureMaxDurationMs);
    const qint64 nowNs = steadyNowNs();

    std::lock_guard<std::mutex> lock(m_automationAudioCaptureMutex);
    m_automationCaptureChunks.clear();
    m_automationCaptureBytes = 0;
    m_automationCaptureMaxBytes = kAutomationAudioCaptureMaxBytes;
    m_automationCaptureRaw = captureRaw;
    m_automationCapturePost = capturePost;
    m_automationCaptureOutput = captureOutput;
    m_automationCaptureFinal = captureFinal;
    m_automationCaptureStartNs = nowNs;
    m_automationCaptureEndNs =
        nowNs + static_cast<qint64>(boundedDurationMs) * 1000000;
    m_automationAudioCaptureActive.store(true, std::memory_order_relaxed);

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("active"), true},
        {QStringLiteral("durationMs"), boundedDurationMs},
        {QStringLiteral("raw"), captureRaw},
        {QStringLiteral("post"), capturePost},
        {QStringLiteral("output"), captureOutput},
        {QStringLiteral("final"), captureFinal},
        {QStringLiteral("maxBytes"),
         static_cast<double>(m_automationCaptureMaxBytes)},
    };
}

QJsonObject AudioEngine::stopAutomationAudioCapture()
{
    m_automationAudioCaptureActive.store(false, std::memory_order_relaxed);
    return automationAudioCaptureSnapshot(false);
}

namespace {

constexpr int kAutomationDspProbeFrames = AudioEngine::DEFAULT_SAMPLE_RATE * 3;
constexpr int kAutomationDspProbeDiscardFrames =
    AudioEngine::DEFAULT_SAMPLE_RATE + AudioEngine::DEFAULT_SAMPLE_RATE / 2;
constexpr int kAutomationDspProbeBlockFrames = 960;
constexpr int kAutomationRn2ProbeMaxBlockPartitions = 64;
constexpr float kAutomationRn2ProbeDryMix = 1.0f;

QByteArray makeAutomationDspStereoProbeInput(int sampleRate = AudioEngine::DEFAULT_SAMPLE_RATE)
{
    const int frames = sampleRate * 3;
    QByteArray input(frames * 2 * static_cast<int>(sizeof(float)), Qt::Uninitialized);
    auto* src = reinterpret_cast<float*>(input.data());
    for (int i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / sampleRate;
        const float envelope =
            static_cast<float>(0.62 + 0.38 * std::sin(2.0 * std::numbers::pi * 4.2 * t));
        const float signal =
            static_cast<float>(envelope * (0.30 * std::sin(2.0 * std::numbers::pi * 720.0 * t) +
                                           0.16 * std::sin(2.0 * std::numbers::pi * 1180.0 * t) +
                                           0.08 * std::sin(2.0 * std::numbers::pi * 1740.0 * t)) +
                               0.03 * std::sin(2.0 * std::numbers::pi * 43.0 * t));
        src[2 * i] = 0.80f * signal;
        src[2 * i + 1] = 0.20f * signal;
    }
    return input;
}

struct AutomationRn2ProbeOptions {
    RNNoiseFilter::RateDomain rateDomain{RNNoiseFilter::RateDomain::Legacy24k};
    RNNoiseFilter::OutputMode outputMode{RNNoiseFilter::OutputMode::PreserveRxStereo};
    QVector<int> blockPartitions{kAutomationDspProbeBlockFrames};
};

QString rn2ProbeRateDomainName(RNNoiseFilter::RateDomain rateDomain)
{
    return rateDomain == RNNoiseFilter::RateDomain::Native48k ? QStringLiteral("Native48k")
                                                              : QStringLiteral("Legacy24k");
}

QString rn2ProbeOutputModeName(RNNoiseFilter::OutputMode outputMode)
{
    return outputMode == RNNoiseFilter::OutputMode::ProcessedMono
               ? QStringLiteral("ProcessedMono")
               : QStringLiteral("PreserveRxStereo");
}

int rn2ProbeSampleRate(RNNoiseFilter::RateDomain rateDomain)
{
    return rateDomain == RNNoiseFilter::RateDomain::Native48k ? 48000
                                                              : AudioEngine::DEFAULT_SAMPLE_RATE;
}

QStringList automationDspProbeTokens(const QString& request)
{
    QStringList tokens;
    QString token;
    const auto appendToken = [&tokens, &token]() {
        if (!token.isEmpty()) {
            tokens.append(token);
            token.clear();
        }
    };

    for (qsizetype i = 0; i < request.size(); ++i) {
        const QChar character = request.at(i);
        if (character.isSpace()) {
            appendToken();
            continue;
        }
        if (character == QLatin1Char(',')) {
            // Commas retain the legacy "RN2,strict" spelling, except inside
            // blocks= where they are the intentionally comma-separated frame list.
            const bool nextIsFrame = i + 1 < request.size() && request.at(i + 1).isDigit();
            if (token.startsWith(QStringLiteral("blocks="), Qt::CaseInsensitive) && nextIsFrame) {
                token.append(character);
            } else {
                appendToken();
            }
            continue;
        }
        token.append(character);
    }
    appendToken();
    return tokens;
}

QJsonObject stereoRmsRatio(const QByteArray& pcm, int startFrame);

bool parseAutomationRn2ProbeOptions(const QStringList& optionTokens,
                                    AutomationRn2ProbeOptions& options, QString& error)
{
    bool sawRate = false;
    bool sawOutput = false;
    bool sawBlocks = false;
    for (const QString& token : optionTokens) {
        const qsizetype separator = token.indexOf(QLatin1Char('='));
        if (separator <= 0 || separator != token.lastIndexOf(QLatin1Char('='))) {
            error = QStringLiteral("RN2 probe options must be key=value tokens");
            return false;
        }
        const QString key = token.left(separator).trimmed().toLower();
        const QString value = token.mid(separator + 1).trimmed();
        if (key == QLatin1String("rate")) {
            if (sawRate) {
                error = QStringLiteral("RN2 probe option rate may appear only once");
                return false;
            }
            sawRate = true;
            if (value.compare(QStringLiteral("Legacy24k"), Qt::CaseInsensitive) == 0) {
                options.rateDomain = RNNoiseFilter::RateDomain::Legacy24k;
            } else if (value.compare(QStringLiteral("Native48k"), Qt::CaseInsensitive) == 0) {
                options.rateDomain = RNNoiseFilter::RateDomain::Native48k;
            } else {
                error = QStringLiteral("RN2 probe rate must be Legacy24k or Native48k");
                return false;
            }
        } else if (key == QLatin1String("output")) {
            if (sawOutput) {
                error = QStringLiteral("RN2 probe option output may appear only once");
                return false;
            }
            sawOutput = true;
            if (value.compare(QStringLiteral("PreserveRxStereo"), Qt::CaseInsensitive) == 0) {
                options.outputMode = RNNoiseFilter::OutputMode::PreserveRxStereo;
            } else if (value.compare(QStringLiteral("ProcessedMono"), Qt::CaseInsensitive) == 0) {
                options.outputMode = RNNoiseFilter::OutputMode::ProcessedMono;
            } else {
                error =
                    QStringLiteral("RN2 probe output must be PreserveRxStereo or ProcessedMono");
                return false;
            }
        } else if (key == QLatin1String("blocks")) {
            if (sawBlocks) {
                error = QStringLiteral("RN2 probe option blocks may appear only once");
                return false;
            }
            sawBlocks = true;
            const QStringList frameTokens = value.split(QLatin1Char(','), Qt::KeepEmptyParts);
            if (frameTokens.isEmpty() ||
                frameTokens.size() > kAutomationRn2ProbeMaxBlockPartitions) {
                error = QStringLiteral("RN2 probe blocks has an excessive partition count");
                return false;
            }
            options.blockPartitions.clear();
            for (const QString& frameToken : frameTokens) {
                bool valid = false;
                const int frames = frameToken.toInt(&valid);
                if (!valid || frames <= 0) {
                    error = QStringLiteral(
                        "RN2 probe blocks must contain positive, bounded frame counts");
                    return false;
                }
                options.blockPartitions.append(frames);
            }
        } else {
            error = QStringLiteral("unknown RN2 probe option: ") + key;
            return false;
        }
    }

    // A rate token may follow blocks. Re-check once the final rate is known.
    const int maxFrames = rn2ProbeSampleRate(options.rateDomain) * 3;
    for (const int frames : options.blockPartitions) {
        if (frames > maxFrames) {
            error = QStringLiteral("RN2 probe blocks exceeds the selected three-second input");
            return false;
        }
    }
    return true;
}

struct AutomationRn2ProbeRun {
    QByteArray output;
    QJsonArray blockResults;
    int inputCoverageFrames{0};
    int outputCoverageFrames{0};
    int firstOutputSizeMismatchBlock{-1};
    bool outputSizeExact{true};
};

AutomationRn2ProbeRun runAutomationRn2Probe(RNNoiseFilter& filter, const QByteArray& input,
                                            const QVector<int>& partitions,
                                            RNNoiseFilter::RateDomain rateDomain)
{
    AutomationRn2ProbeRun run;
    const int frameBytes = 2 * static_cast<int>(sizeof(float));
    const int inputFrames = input.size() / frameBytes;
    run.output.reserve(input.size());
    int offsetFrames = 0;
    int partitionIndex = 0;
    int blockIndex = 0;
    while (offsetFrames < inputFrames) {
        const int requestedFrames = partitions.at(partitionIndex);
        const int blockFrames = std::min(requestedFrames, inputFrames - offsetFrames);
        const QByteArray block = input.mid(offsetFrames * frameBytes, blockFrames * frameBytes);
        QByteArray blockOutput;
        if (rateDomain == RNNoiseFilter::RateDomain::Native48k) {
            filter.process48kStereo(block, blockOutput);
        } else {
            blockOutput = filter.process(block);
        }
        const int outputFrames = blockOutput.size() / frameBytes;
        const bool exact = blockOutput.size() == block.size();
        if (!exact && run.firstOutputSizeMismatchBlock < 0) {
            run.firstOutputSizeMismatchBlock = blockIndex;
        }
        run.output.append(blockOutput);
        run.inputCoverageFrames += blockFrames;
        run.outputCoverageFrames += outputFrames;
        run.outputSizeExact = run.outputSizeExact && exact;
        run.blockResults.append(QJsonObject{
            {QStringLiteral("inputFrames"), blockFrames},
            {QStringLiteral("inputBytes"), block.size()},
            {QStringLiteral("outputFrames"), outputFrames},
            {QStringLiteral("outputBytes"), blockOutput.size()},
            {QStringLiteral("outputSizeExact"), exact},
        });
        offsetFrames += blockFrames;
        partitionIndex = (partitionIndex + 1) % partitions.size();
        ++blockIndex;
    }
    run.outputSizeExact = run.outputSizeExact && run.output.size() == input.size();
    return run;
}

int firstAudibleFrame(const QByteArray& pcm)
{
    constexpr float kAudibleEpsilon = 1.0e-7f;
    const auto* samples = reinterpret_cast<const float*>(pcm.constData());
    const int frames = pcm.size() / (2 * static_cast<int>(sizeof(float)));
    for (int frame = 0; frame < frames; ++frame) {
        if (std::fabs(samples[2 * frame]) > kAudibleEpsilon ||
            std::fabs(samples[2 * frame + 1]) > kAudibleEpsilon) {
            return frame;
        }
    }
    return -1;
}

QJsonObject completedAutomationRn2Probe(const AutomationRn2ProbeOptions& options,
                                        const QByteArray& input,
                                        const AutomationRn2ProbeRun& selected,
                                        const AutomationRn2ProbeRun& reference)
{
    constexpr double kMinOutputInputRmsRatio = 0.02;
    constexpr float kSequenceTolerance = 1.0e-5f;
    constexpr float kDuplicateTolerance = 1.0e-7f;
    const int sampleRate = rn2ProbeSampleRate(options.rateDomain);
    const int discardFrames = sampleRate + sampleRate / 2;
    const QJsonObject inputRms = stereoRmsRatio(input, discardFrames);
    const QJsonObject outputRms = stereoRmsRatio(selected.output, discardFrames);
    const double inputRatio = inputRms.value(QStringLiteral("ratio")).toDouble();
    const double outputRatio = outputRms.value(QStringLiteral("ratio")).toDouble();
    const double ratioError = std::fabs(outputRatio - inputRatio);
    const double leftLevelRatio =
        outputRms.value(QStringLiteral("leftRms")).toDouble() /
        std::max(inputRms.value(QStringLiteral("leftRms")).toDouble(), 1.0e-12);
    const double rightLevelRatio =
        outputRms.value(QStringLiteral("rightRms")).toDouble() /
        std::max(inputRms.value(QStringLiteral("rightRms")).toDouble(), 1.0e-12);
    const bool audible =
        leftLevelRatio >= kMinOutputInputRmsRatio && rightLevelRatio >= kMinOutputInputRmsRatio;
    const bool ratioPreserved = ratioError < 0.08 && audible;
    const int selectedFirstAudible = firstAudibleFrame(selected.output);
    const int referenceFirstAudible = firstAudibleFrame(reference.output);

    const int selectedFrames = selected.output.size() / (2 * static_cast<int>(sizeof(float)));
    const int referenceFrames = reference.output.size() / (2 * static_cast<int>(sizeof(float)));
    int comparisonFrames = 0;
    int firstSequenceMismatchFrame = -1;
    int firstSequenceMismatchChannel = -1;
    float maxSequenceError = -1.0f;
    if (selectedFirstAudible >= 0 && referenceFirstAudible >= 0) {
        comparisonFrames = std::min({sampleRate, selectedFrames - selectedFirstAudible,
                                     referenceFrames - referenceFirstAudible});
        maxSequenceError = 0.0f;
        const auto* selectedSamples = reinterpret_cast<const float*>(selected.output.constData());
        const auto* referenceSamples = reinterpret_cast<const float*>(reference.output.constData());
        for (int frame = 0; frame < comparisonFrames; ++frame) {
            for (int channel = 0; channel < 2; ++channel) {
                const float error = std::fabs(
                    selectedSamples[2 * (selectedFirstAudible + frame) + channel] -
                    referenceSamples[2 * (referenceFirstAudible + frame) + channel]);
                maxSequenceError = std::max(maxSequenceError, error);
                if (error > kSequenceTolerance && firstSequenceMismatchFrame < 0) {
                    firstSequenceMismatchFrame = frame;
                    firstSequenceMismatchChannel = channel;
                }
            }
        }
    }
    const bool sequenceEquivalent =
        comparisonFrames == sampleRate && maxSequenceError <= kSequenceTolerance;
    const bool startupLatencyMeasured =
        selectedFirstAudible >= 0 && referenceFirstAudible >= 0;
    const int startupLatencyDeltaFrames = startupLatencyMeasured
        ? selectedFirstAudible - referenceFirstAudible
        : -1;
    const bool startupLatencyEquivalent =
        startupLatencyMeasured && startupLatencyDeltaFrames == 0;
    const bool fifoOrderPreserved = sequenceEquivalent;
    const bool fifoSequenceEquivalent =
        fifoOrderPreserved && startupLatencyEquivalent;

    float leftRightMaxDelta = 0.0f;
    const auto* outputSamples = reinterpret_cast<const float*>(selected.output.constData());
    for (int frame = 0; frame < selectedFrames; ++frame) {
        leftRightMaxDelta = std::max(
            leftRightMaxDelta, std::fabs(outputSamples[2 * frame] - outputSamples[2 * frame + 1]));
    }
    const bool duplicated = leftRightMaxDelta <= kDuplicateTolerance;
    const bool preserveRxStereo = options.outputMode == RNNoiseFilter::OutputMode::PreserveRxStereo;
    const bool inputCoverageComplete =
        selected.inputCoverageFrames == input.size() / (2 * static_cast<int>(sizeof(float)));
    const bool outputCoverageComplete =
        selected.outputCoverageFrames == input.size() / (2 * static_cast<int>(sizeof(float)));
    const bool ok = preserveRxStereo
                        ? audible && inputCoverageComplete && outputCoverageComplete &&
                              selected.outputSizeExact && ratioPreserved &&
                              startupLatencyMeasured && fifoOrderPreserved
                        : audible && inputCoverageComplete && outputCoverageComplete &&
                              selected.outputSizeExact && duplicated && startupLatencyMeasured &&
                              fifoOrderPreserved;

    QJsonArray partitions;
    for (const int frames : options.blockPartitions) {
        partitions.append(frames);
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("mode"), QStringLiteral("RN2")},
        {QStringLiteral("available"), true},
        {QStringLiteral("skipped"), false},
        {QStringLiteral("tested"), true},
        {QStringLiteral("frames"), selectedFrames},
        {QStringLiteral("discardFrames"), discardFrames},
        {QStringLiteral("input"), inputRms},
        {QStringLiteral("output"), outputRms},
        {QStringLiteral("ratioError"), ratioError},
        {QStringLiteral("leftLevelRatio"), leftLevelRatio},
        {QStringLiteral("rightLevelRatio"), rightLevelRatio},
        {QStringLiteral("minimumLevelRatio"), kMinOutputInputRmsRatio},
        {QStringLiteral("audible"), audible},
        {QStringLiteral("preserved"), ratioPreserved},
        {QStringLiteral("ratioPreserved"), ratioPreserved},
        {QStringLiteral("rateDomain"), rn2ProbeRateDomainName(options.rateDomain)},
        {QStringLiteral("sampleRate"), sampleRate},
        {QStringLiteral("outputMode"), rn2ProbeOutputModeName(options.outputMode)},
        {QStringLiteral("probeDryMix"), kAutomationRn2ProbeDryMix},
        {QStringLiteral("blockPartitions"), partitions},
        {QStringLiteral("config"), QJsonObject{
             {QStringLiteral("rateDomain"), rn2ProbeRateDomainName(options.rateDomain)},
             {QStringLiteral("sampleRate"), sampleRate},
             {QStringLiteral("outputMode"), rn2ProbeOutputModeName(options.outputMode)},
             {QStringLiteral("blockPartitions"), partitions},
         }},
        {QStringLiteral("referenceBlockFrames"),
         options.rateDomain == RNNoiseFilter::RateDomain::Native48k ? 480 : 960},
        {QStringLiteral("inputFrames"),
         input.size() / (2 * static_cast<int>(sizeof(float)))},
        {QStringLiteral("inputBytes"), input.size()},
        {QStringLiteral("outputFrames"), selectedFrames},
        {QStringLiteral("outputBytes"), selected.output.size()},
        {QStringLiteral("inputCoverage"), QJsonObject{
             {QStringLiteral("frames"), selected.inputCoverageFrames},
             {QStringLiteral("bytes"),
              selected.inputCoverageFrames * 2 * static_cast<int>(sizeof(float))},
             {QStringLiteral("complete"), inputCoverageComplete},
         }},
        {QStringLiteral("outputCoverage"), QJsonObject{
             {QStringLiteral("frames"), selected.outputCoverageFrames},
             {QStringLiteral("bytes"),
              selected.outputCoverageFrames * 2 * static_cast<int>(sizeof(float))},
             {QStringLiteral("complete"), outputCoverageComplete},
         }},
        {QStringLiteral("outputSizeExact"), selected.outputSizeExact},
        {QStringLiteral("firstOutputSizeMismatchBlock"),
         selected.firstOutputSizeMismatchBlock},
        {QStringLiteral("inputCoverageComplete"), inputCoverageComplete},
        {QStringLiteral("outputCoverageComplete"), outputCoverageComplete},
        {QStringLiteral("inputCoverageFrames"), selected.inputCoverageFrames},
        {QStringLiteral("inputCoverageBytes"),
         selected.inputCoverageFrames * 2 * static_cast<int>(sizeof(float))},
        {QStringLiteral("outputCoverageFrames"), selected.outputCoverageFrames},
        {QStringLiteral("outputCoverageBytes"),
         selected.outputCoverageFrames * 2 * static_cast<int>(sizeof(float))},
        {QStringLiteral("blockOutput"), selected.blockResults},
        {QStringLiteral("firstAudibleFrame"), selectedFirstAudible},
        {QStringLiteral("firstAudibleMs"),
         selectedFirstAudible < 0 ? -1.0
                                  : 1000.0 * selectedFirstAudible / sampleRate},
        {QStringLiteral("referenceFirstAudibleFrame"), referenceFirstAudible},
        {QStringLiteral("referenceFirstAudibleMs"),
         referenceFirstAudible < 0 ? -1.0
                                   : 1000.0 * referenceFirstAudible / sampleRate},
        {QStringLiteral("startupLatencyMeasured"), startupLatencyMeasured},
        {QStringLiteral("startupLatencyDeltaFrames"), startupLatencyDeltaFrames},
        {QStringLiteral("startupLatencyDeltaMs"),
         startupLatencyMeasured
             ? 1000.0 * startupLatencyDeltaFrames / sampleRate
             : -1.0},
        {QStringLiteral("startupLatencyEquivalent"), startupLatencyEquivalent},
        {QStringLiteral("sequenceComparisonFrames"), comparisonFrames},
        {QStringLiteral("sequenceComparisonCount"), comparisonFrames},
        {QStringLiteral("sequenceMaxError"), maxSequenceError},
        {QStringLiteral("sequenceFirstMismatchFrame"), firstSequenceMismatchFrame},
        {QStringLiteral("sequenceFirstMismatchChannel"), firstSequenceMismatchChannel},
        {QStringLiteral("sequenceEquivalent"), sequenceEquivalent},
        {QStringLiteral("sequenceOrder"), QStringLiteral("firstAudibleAligned")},
        {QStringLiteral("fifoOrderPreserved"), fifoOrderPreserved},
        {QStringLiteral("fifoSequenceEquivalent"), fifoSequenceEquivalent},
        {QStringLiteral("leftRightMaxDelta"), leftRightMaxDelta},
        {QStringLiteral("duplicated"), duplicated},
    };
}

QJsonObject stereoRmsRatio(const QByteArray& pcm, int startFrame)
{
    const auto* samples = reinterpret_cast<const float*>(pcm.constData());
    const int totalFrames = pcm.size() / (2 * static_cast<int>(sizeof(float)));
    const int firstFrame = std::clamp(startFrame, 0, totalFrames);
    double leftSum = 0.0;
    double rightSum = 0.0;
    int count = 0;
    for (int frame = firstFrame; frame < totalFrames; ++frame) {
        const double left = samples[2 * frame];
        const double right = samples[2 * frame + 1];
        leftSum += left * left;
        rightSum += right * right;
        ++count;
    }
    const double leftRms = std::sqrt(leftSum / std::max(count, 1));
    const double rightRms = std::sqrt(rightSum / std::max(count, 1));
    return QJsonObject{
        {QStringLiteral("leftRms"), leftRms},
        {QStringLiteral("rightRms"), rightRms},
        {QStringLiteral("ratio"), leftRms / std::max(rightRms, 1e-12)},
        {QStringLiteral("frames"), count},
    };
}

QByteArray processAutomationDspProbeBlocks(
    const QByteArray& input,
    const std::function<QByteArray(const QByteArray&)>& processBlock)
{
    const int blockBytes =
        kAutomationDspProbeBlockFrames * 2 * static_cast<int>(sizeof(float));
    QByteArray output;
    output.reserve(input.size());
    for (int offset = 0; offset < input.size(); offset += blockBytes) {
        output.append(processBlock(input.mid(offset, blockBytes)));
    }
    return output;
}

QJsonObject unavailableAutomationDspProbe(const QString& mode, const QString& reason)
{
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("mode"), mode},
        {QStringLiteral("available"), false},
        {QStringLiteral("skipped"), true},
        {QStringLiteral("tested"), false},
        {QStringLiteral("reason"), reason},
    };
}

// A fresh, configured filter's block-processing function. The probe runs
// several independent filters, so each run must start from a clean state.
using AutomationDspProcess = std::function<QByteArray(const QByteArray&)>;
using AutomationDspFactory = std::function<AutomationDspProcess()>;

// The probe input with one channel replaced by unrelated content: different
// tones, level and envelope. Used to show the other channel does not hear it.
QByteArray replaceAutomationDspProbeChannel(const QByteArray& input, int channel,
                                            int sampleRate = AudioEngine::DEFAULT_SAMPLE_RATE)
{
    QByteArray replaced = input;
    auto* samples = reinterpret_cast<float*>(replaced.data());
    const int frames = replaced.size() / (2 * static_cast<int>(sizeof(float)));
    for (int i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / sampleRate;
        const double envelope = 0.55 + 0.45 * std::sin(2.0 * std::numbers::pi * 2.7 * t);
        samples[2 * i + channel] = static_cast<float>(
            envelope * (0.25 * std::sin(2.0 * std::numbers::pi * 510.0 * t)
                        + 0.12 * std::sin(2.0 * std::numbers::pi * 1630.0 * t)));
    }
    return replaced;
}

// Largest per-sample difference on one channel; -1 when the lengths differ or
// there is no output to compare, since two empty runs prove nothing.
double automationDspProbeChannelMaxError(const QByteArray& a, const QByteArray& b, int channel)
{
    if (a.isEmpty() || a.size() != b.size()) {
        return -1.0;
    }
    const auto* sa = reinterpret_cast<const float*>(a.constData());
    const auto* sb = reinterpret_cast<const float*>(b.constData());
    const int frames = a.size() / (2 * static_cast<int>(sizeof(float)));
    double maxError = 0.0;
    for (int i = 0; i < frames; ++i) {
        maxError = std::max(maxError, static_cast<double>(
            std::fabs(sa[2 * i + channel] - sb[2 * i + channel])));
    }
    return maxError;
}

// Every client NR method denoises L and R independently. The verdict is that
// contract: each side's output is bit-identical whatever the other side
// carries, and both sides stay audible. The L/R balance is reported but not
// judged: independent level-dependent suppression treats the louder and
// quieter copies of one off-centre signal differently, so balance is not held.
QJsonObject completedAutomationDspProbe(const QString& mode,
                                        const QByteArray& input,
                                        const AutomationDspFactory& makeProcess)
{
    constexpr double kMinOutputInputRmsRatio = 0.02;
    const QByteArray output = processAutomationDspProbeBlocks(input, makeProcess());
    const QByteArray rightReplaced = processAutomationDspProbeBlocks(
        replaceAutomationDspProbeChannel(input, 1), makeProcess());
    const QByteArray leftReplaced = processAutomationDspProbeBlocks(
        replaceAutomationDspProbeChannel(input, 0), makeProcess());
    const double leftIndependenceError =
        automationDspProbeChannelMaxError(output, rightReplaced, 0);
    const double rightIndependenceError =
        automationDspProbeChannelMaxError(output, leftReplaced, 1);
    const bool leftIndependent = leftIndependenceError == 0.0;
    const bool rightIndependent = rightIndependenceError == 0.0;

    const QJsonObject inputRms =
        stereoRmsRatio(input, kAutomationDspProbeDiscardFrames);
    const QJsonObject outputRms =
        stereoRmsRatio(output, kAutomationDspProbeDiscardFrames);
    const double inputRatio = inputRms.value(QStringLiteral("ratio")).toDouble();
    const double outputRatio = outputRms.value(QStringLiteral("ratio")).toDouble();
    const double ratioError = std::fabs(outputRatio - inputRatio);
    const double leftLevelRatio =
        outputRms.value(QStringLiteral("leftRms")).toDouble()
        / std::max(inputRms.value(QStringLiteral("leftRms")).toDouble(), 1.0e-12);
    const double rightLevelRatio =
        outputRms.value(QStringLiteral("rightRms")).toDouble()
        / std::max(inputRms.value(QStringLiteral("rightRms")).toDouble(), 1.0e-12);
    const bool audible =
        leftLevelRatio >= kMinOutputInputRmsRatio
        && rightLevelRatio >= kMinOutputInputRmsRatio;
    const bool independent = leftIndependent && rightIndependent;

    return QJsonObject{
        {QStringLiteral("ok"), independent && audible},
        {QStringLiteral("mode"), mode},
        {QStringLiteral("available"), true},
        {QStringLiteral("skipped"), false},
        {QStringLiteral("tested"), true},
        {QStringLiteral("frames"),
         output.size() / (2 * static_cast<int>(sizeof(float)))},
        {QStringLiteral("discardFrames"), kAutomationDspProbeDiscardFrames},
        {QStringLiteral("input"), inputRms},
        {QStringLiteral("output"), outputRms},
        {QStringLiteral("ratioError"), ratioError},
        {QStringLiteral("leftLevelRatio"), leftLevelRatio},
        {QStringLiteral("rightLevelRatio"), rightLevelRatio},
        {QStringLiteral("minimumLevelRatio"), kMinOutputInputRmsRatio},
        {QStringLiteral("audible"), audible},
        {QStringLiteral("leftIndependent"), leftIndependent},
        {QStringLiteral("rightIndependent"), rightIndependent},
        {QStringLiteral("leftIndependenceMaxError"), leftIndependenceError},
        {QStringLiteral("rightIndependenceMaxError"), rightIndependenceError},
        {QStringLiteral("channelsIndependent"), independent},
    };
}

} // namespace

QJsonObject AudioEngine::automationNr2StereoProbe() const
{
    QJsonObject result = automationDspStereoProbe(QStringLiteral("NR2"));
    result[QStringLiteral("probe")] = QStringLiteral("nr2StereoBalance");
    return result;
}

QJsonObject AudioEngine::automationDspStereoProbe(const QString& mode) const
{
    if (!qEnvironmentVariableIsSet("AETHER_AUTOMATION")) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("audioCapture probeDspStereo requires AETHER_AUTOMATION=1")},
        };
    }

    const QByteArray input = makeAutomationDspStereoProbeInput();
    const QStringList requestTokens = automationDspProbeTokens(mode.trimmed());
    QStringList modeTokens;
    QStringList rn2OptionTokens;
    bool strictCoverage = false;
    for (const QString& token : requestTokens) {
        const QString normalizedToken = token.toUpper();
        if (normalizedToken == QLatin1String("STRICT")) {
            strictCoverage = true;
        } else if (token.contains(QLatin1Char('='))) {
            rn2OptionTokens.append(token);
        } else {
            modeTokens.append(normalizedToken);
        }
    }
    if (modeTokens.size() > 1) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("probeDspStereo accepts one mode or all, plus optional strict")},
        };
    }
    const QString normalizedMode = modeTokens.isEmpty()
        ? QStringLiteral("ALL")
        : modeTokens.constFirst();
    if (!rn2OptionTokens.isEmpty() && normalizedMode != QLatin1String("RN2")) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"),
             QStringLiteral("RN2 probe options require probeDspStereo RN2")},
        };
    }
    AutomationRn2ProbeOptions rn2Options;
    QString rn2OptionError;
    if (normalizedMode == QLatin1String("RN2") &&
        !parseAutomationRn2ProbeOptions(rn2OptionTokens, rn2Options, rn2OptionError)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), rn2OptionError},
        };
    }

    const auto probeOne = [this, &input, &rn2Options](const QString& requestedMode) -> QJsonObject {
        if (requestedMode == QLatin1String("NR2")) {
            if (!createNr2Filter(QStringLiteral("automation probe"))) {
                return QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("mode"), requestedMode},
                    {QStringLiteral("available"), false},
                    {QStringLiteral("skipped"), false},
                    {QStringLiteral("error"), QStringLiteral("NR2 plan creation failed")},
                };
            }
            QJsonObject result = completedAutomationDspProbe(requestedMode, input, [this]() {
                std::shared_ptr<SpectralNR> nr2 =
                    createNr2Filter(QStringLiteral("automation probe"));
                if (!nr2) {
                    // Plan creation failed after the check above succeeded.
                    // An empty result fails the independence comparison.
                    return AutomationDspProcess([](const QByteArray&) { return QByteArray(); });
                }
                applyNr2Settings(*nr2);
                // post2 injects white noise seeded from each instance's own
                // address, so the three probe runs would differ for a reason
                // that has nothing to do with channel independence.
                nr2->setPost2Run(false);
                return AutomationDspProcess([nr2](const QByteArray& block) {
                    QByteArray output;
                    processNr2Stereo(
                        *nr2,
                        reinterpret_cast<const float*>(block.constData()),
                        block.size() / (2 * static_cast<int>(sizeof(float))),
                        output);
                    return output;
                });
            });
            // The measured chain differs from the live one by post2; say so
            // in the result rather than only in the docs.
            result[QStringLiteral("post2Disabled")] = true;
            return result;
        }

        if (requestedMode == QLatin1String("RN2")) {
            const int sampleRate = rn2ProbeSampleRate(rn2Options.rateDomain);
            const QByteArray rn2Input = makeAutomationDspStereoProbeInput(sampleRate);
            RNNoiseFilter rn2(rn2Options.outputMode, rn2Options.rateDomain);
            applyRn2Settings(rn2);
            rn2.setDryMix(kAutomationRn2ProbeDryMix);
            if (!rn2.isValid()) {
                return QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("mode"), requestedMode},
                    {QStringLiteral("available"), false},
                    {QStringLiteral("skipped"), false},
                    {QStringLiteral("error"), QStringLiteral("RN2 initialization failed")},
                };
            }
            const AutomationRn2ProbeRun selected = runAutomationRn2Probe(
                rn2, rn2Input, rn2Options.blockPartitions, rn2Options.rateDomain);

            const int referenceBlockFrames =
                rn2Options.rateDomain == RNNoiseFilter::RateDomain::Native48k ? 480 : 960;
            RNNoiseFilter reference(rn2Options.outputMode, rn2Options.rateDomain);
            applyRn2Settings(reference);
            reference.setDryMix(kAutomationRn2ProbeDryMix);
            if (!reference.isValid()) {
                return QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("mode"), requestedMode},
                    {QStringLiteral("available"), false},
                    {QStringLiteral("skipped"), false},
                    {QStringLiteral("error"),
                     QStringLiteral("RN2 aligned-reference initialization failed")},
                };
            }
            const AutomationRn2ProbeRun alignedReference = runAutomationRn2Probe(
                reference, rn2Input, QVector<int>{referenceBlockFrames}, rn2Options.rateDomain);
            return completedAutomationRn2Probe(rn2Options, rn2Input, selected, alignedReference);
        }

        if (requestedMode == QLatin1String("NR4")) {
#ifdef HAVE_SPECBLEACH
            SpecbleachFilter nr4;
            if (!nr4.isValid()) {
                return unavailableAutomationDspProbe(
                    requestedMode, QStringLiteral("NR4/specbleach unavailable"));
            }
            return completedAutomationDspProbe(requestedMode, input, []() {
                auto nr4 = std::make_shared<SpecbleachFilter>();
                applyNr4SettingsFromAppSettings(*nr4);
                return AutomationDspProcess(
                    [nr4](const QByteArray& block) { return nr4->process(block); });
            });
#else
            return unavailableAutomationDspProbe(
                requestedMode, QStringLiteral("NR4 not built in this configuration"));
#endif
        }

        if (requestedMode == QLatin1String("MNR")) {
#ifdef __APPLE__
            MacNRFilter mnr;
            if (!mnr.isValid()) {
                return unavailableAutomationDspProbe(
                    requestedMode, QStringLiteral("MNR/Accelerate initialization failed"));
            }
            return completedAutomationDspProbe(requestedMode, input, [this]() {
                auto mnr = std::make_shared<MacNRFilter>();
                mnr->setStrength(m_mnrStrength.load());
                return AutomationDspProcess(
                    [mnr](const QByteArray& block) { return mnr->process(block); });
            });
#else
            return unavailableAutomationDspProbe(
                requestedMode, QStringLiteral("MNR is macOS-only"));
#endif
        }

        if (requestedMode == QLatin1String("DFNR")) {
#ifdef HAVE_DFNR
            DeepFilterFilter dfnr;
            if (!dfnr.isValid()) {
                return unavailableAutomationDspProbe(
                    requestedMode, QStringLiteral("DFNR model/runtime unavailable"));
            }
            return completedAutomationDspProbe(requestedMode, input, []() {
                auto dfnr = std::make_shared<DeepFilterFilter>();
                applyDfnrSettingsFromAppSettings(*dfnr);
                return AutomationDspProcess(
                    [dfnr](const QByteArray& block) { return dfnr->process(block); });
            });
#else
            return unavailableAutomationDspProbe(
                requestedMode, QStringLiteral("DFNR not built in this configuration"));
#endif
        }

        if (requestedMode == QLatin1String("BNR")) {
#ifdef HAVE_NVIDIA_AFX
            NvidiaAfxFilter bnr;
            if (!bnr.isValid()) {
                return unavailableAutomationDspProbe(
                    requestedMode,
                    bnr.lastError().isEmpty()
                        ? QStringLiteral("BNR/NVIDIA AFX runtime unavailable")
                        : bnr.lastError());
            }
            return completedAutomationDspProbe(requestedMode, input, []() {
                auto bnr = std::make_shared<NvidiaAfxFilter>();
                bnr->setIntensity(NvidiaBnrSettings::intensity());
                return AutomationDspProcess(
                    [bnr](const QByteArray& block) { return bnr->process(block); });
            });
#else
            return unavailableAutomationDspProbe(
                requestedMode, QStringLiteral("BNR not built in this configuration"));
#endif
        }

        if (requestedMode == QLatin1String("NNR")) {
            // No build guard, unlike its siblings: WDSP ships both trained
            // models in-tree, so NNR is always compiled (CMakeLists CORE_SOURCES).
            NnrFilter nnr;
            if (!nnr.isValid()) {
                return unavailableAutomationDspProbe(
                    requestedMode, QStringLiteral("NNR/WDSP create_nnr() failed"));
            }
            return completedAutomationDspProbe(requestedMode, input, []() {
                auto nnr = std::make_shared<NnrFilter>();
                nnr->setStrength(NnrSettings::strength());
                nnr->setModel(NnrSettings::model());
                nnr->setAlpha(NnrSettings::alpha());
                nnr->setAlphaKnee(NnrSettings::alphaKnee());
                nnr->setTau(NnrSettings::tau());
                nnr->setMaxGain(NnrSettings::maxGain());
                nnr->setSmoothing(NnrSettings::smoothAttackMs(),
                                  NnrSettings::smoothReleaseMs());
                return AutomationDspProcess(
                    [nnr](const QByteArray& block) { return nnr->process(block); });
            });
        }

        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("mode"), requestedMode},
            {QStringLiteral("error"),
             QStringLiteral(
                 "unknown DSP mode; use NR2, RN2, NR4, MNR, DFNR, BNR, NNR, or all")},
        };
    };

    if (normalizedMode != QLatin1String("ALL")) {
        QJsonObject result = probeOne(normalizedMode);
        result[QStringLiteral("probe")] = QStringLiteral("dspStereoBalance");
        const bool skipped = result.value(QStringLiteral("skipped")).toBool();
        result[QStringLiteral("strict")] = strictCoverage;
        result[QStringLiteral("fullCoverage")] = !skipped;
        result[QStringLiteral("coverageStatus")] =
            skipped ? QStringLiteral("skipped") : QStringLiteral("complete");
        if (strictCoverage && skipped) {
            result[QStringLiteral("ok")] = false;
            result[QStringLiteral("coverageError")] =
                QStringLiteral("strict DSP probe skipped requested mode");
        }
        return result;
    }

    const QStringList modes{
        QStringLiteral("NR2"),
        QStringLiteral("RN2"),
        QStringLiteral("NR4"),
        QStringLiteral("MNR"),
        QStringLiteral("DFNR"),
        QStringLiteral("BNR"),
        QStringLiteral("NNR"),
    };
    QJsonArray results;
    bool testedOk = true;
    int skipped = 0;
    int tested = 0;
    for (const QString& oneMode : modes) {
        const QJsonObject result = probeOne(oneMode);
        results.append(result);
        if (result.value(QStringLiteral("skipped")).toBool()) {
            ++skipped;
        } else {
            ++tested;
            testedOk = testedOk && result.value(QStringLiteral("ok")).toBool();
        }
    }
    const bool fullCoverage = skipped == 0;
    const bool ok = testedOk && (!strictCoverage || fullCoverage);

    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("probe"), QStringLiteral("dspStereoBalance")},
        {QStringLiteral("modes"), results},
        {QStringLiteral("strict"), strictCoverage},
        {QStringLiteral("tested"), tested},
        {QStringLiteral("skipped"), skipped},
        {QStringLiteral("testedOk"), testedOk},
        {QStringLiteral("fullCoverage"), fullCoverage},
        {QStringLiteral("coverageStatus"),
         fullCoverage ? QStringLiteral("complete") : QStringLiteral("partial")},
        {QStringLiteral("frames"), kAutomationDspProbeFrames},
        {QStringLiteral("discardFrames"), kAutomationDspProbeDiscardFrames},
    };
}

QJsonObject AudioEngine::automationAudioCaptureSnapshot(bool includePcm) const
{
    const qint64 nowNs = steadyNowNs();
    QVector<AutomationAudioCaptureChunk> chunksCopy;
    bool captureRaw = false;
    bool capturePost = false;
    bool captureOutput = false;
    bool captureFinal = false;
    qint64 captureStartNs = 0;
    qint64 captureEndNs = 0;
    qsizetype captureBytes = 0;
    qsizetype captureMaxBytes = 0;
    {
        std::lock_guard<std::mutex> lock(m_automationAudioCaptureMutex);
        chunksCopy = m_automationCaptureChunks;
        captureRaw = m_automationCaptureRaw;
        capturePost = m_automationCapturePost;
        captureOutput = m_automationCaptureOutput;
        captureFinal = m_automationCaptureFinal;
        captureStartNs = m_automationCaptureStartNs;
        captureEndNs = m_automationCaptureEndNs;
        captureBytes = m_automationCaptureBytes;
        captureMaxBytes = m_automationCaptureMaxBytes;
    }

    QJsonArray chunks;
    for (const AutomationAudioCaptureChunk& chunk : chunksCopy) {
        QJsonObject item{
            {QStringLiteral("point"), chunk.point},
            {QStringLiteral("source"), chunk.source},
            {QStringLiteral("sourceId"), chunk.sourceId},
            {QStringLiteral("sampleRate"), chunk.sampleRate},
            {QStringLiteral("channels"), chunk.channels},
            {QStringLiteral("format"), QStringLiteral("float32le")},
            {QStringLiteral("startNs"), static_cast<double>(chunk.startNs)},
            {QStringLiteral("bytes"), chunk.pcm.size()},
            {QStringLiteral("frames"),
             chunk.channels > 0
                 ? chunk.pcm.size()
                       / (chunk.channels
                          * static_cast<int>(sizeof(float)))
                 : 0},
        };
        if (includePcm) {
            item[QStringLiteral("pcmBase64")] =
                QString::fromLatin1(chunk.pcm.toBase64());
        }
        chunks.append(item);
    }

    const bool active =
        m_automationAudioCaptureActive.load(std::memory_order_relaxed)
        && nowNs < captureEndNs;
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("active"), active},
        {QStringLiteral("raw"), captureRaw},
        {QStringLiteral("post"), capturePost},
        {QStringLiteral("output"), captureOutput},
        {QStringLiteral("final"), captureFinal},
        {QStringLiteral("elapsedMs"),
         captureStartNs > 0
             ? static_cast<double>((nowNs - captureStartNs)
                                   / 1000000)
             : 0.0},
        {QStringLiteral("capturedBytes"),
         static_cast<double>(captureBytes)},
        {QStringLiteral("maxBytes"),
         static_cast<double>(captureMaxBytes)},
        {QStringLiteral("chunkCount"), chunks.size()},
        {QStringLiteral("chunks"), chunks},
    };
}

void AudioEngine::captureAutomationAudio(const QString& point,
                                         const QString& source,
                                         const QString& sourceId,
                                         const QByteArray& pcm,
                                         int sampleRate,
                                         int channels)
{
    if (!m_automationAudioCaptureActive.load(std::memory_order_relaxed)
        || pcm.isEmpty() || channels <= 0 || sampleRate <= 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(m_automationAudioCaptureMutex);
    if (!m_automationAudioCaptureActive.load(std::memory_order_relaxed)) {
        return;
    }
    if ((point == QLatin1String("raw") && !m_automationCaptureRaw)
        || (point == QLatin1String("post") && !m_automationCapturePost)
        || (point == QLatin1String("output") && !m_automationCaptureOutput)
        || (point == QLatin1String("final") && !m_automationCaptureFinal)) {
        return;
    }

    const qint64 nowNs = steadyNowNs();
    if (nowNs >= m_automationCaptureEndNs) {
        m_automationAudioCaptureActive.store(false, std::memory_order_relaxed);
        return;
    }

    const qsizetype frameBytes =
        channels * static_cast<qsizetype>(sizeof(float));
    const qsizetype alignedBytes =
        (std::max<qsizetype>(0, pcm.size()) / frameBytes) * frameBytes;
    const qsizetype remainingBytes =
        m_automationCaptureMaxBytes - m_automationCaptureBytes;
    const qsizetype captureBytes =
        (std::min(alignedBytes, remainingBytes) / frameBytes) * frameBytes;
    if (captureBytes <= 0) {
        m_automationAudioCaptureActive.store(false, std::memory_order_relaxed);
        return;
    }

    m_automationCaptureChunks.append(
        AutomationAudioCaptureChunk{
            .point = point,
            .source = source,
            .sourceId = sourceId,
            .sampleRate = sampleRate,
            .channels = channels,
            .startNs = nowNs - m_automationCaptureStartNs,
            .pcm = pcm.left(captureBytes),
        });
    m_automationCaptureBytes += captureBytes;
    if (m_automationCaptureBytes >= m_automationCaptureMaxBytes) {
        m_automationAudioCaptureActive.store(false, std::memory_order_relaxed);
    }
}

// ─── RX stream ───────────────────────────────────────────────────────────────

bool AudioEngine::startRxStream()
{
    m_rxStreamWanted = true;
    if (m_audioSink) return true;   // already running

    m_rxBuffer.clear();
    m_rxPackets.clear();
    m_kiwiSdrRxBuffer.clear();
    m_kiwiSdrRxPackets.clear();
    m_rxOutputBuffer.clear();
    m_kiwiSdrOutputBuffer.clear();
    m_decodedRxBuffer.clear();
    for (const auto& source : m_externalKiwiSources) {
        if (!source) {
            continue;
        }
        source->rxBuffer.clear();
        source->rxPackets.clear();
        source->outputBuffer.clear();
        source->nr2Output.clear();
        source->rxResampler.reset();
        source->rxResamplerR.reset();
        source->prebuffering = source->enabled;
    }
    m_rxBufferBytes.store(0);
    m_rxBufferPeakBytes.store(0);
    m_rxBufferMs.store(0.0);
    m_rxBufferPeakMs.store(0.0);
    m_rxBufferUnderrunCount.store(0);
    m_rxJitterPrebuffering.store(m_rxJitterPrefillMs.load() > 0);
    m_rxBufferSampleRate.store(DEFAULT_SAMPLE_RATE);
    m_rxZombieTickCount = 0;
    m_rxStaleTickCount = 0;
    m_lastProcessedUSecs = 0;
    m_lastAudioFeedTime.start();  // initialize liveness watchdog (#1411)

    const int producerRate = mainPcmSourceOwnsDisplay()
        ? m_rxProducerRate.load() : DEFAULT_SAMPLE_RATE;
    if (!openRxSink(producerRate)) {
        return false;
    }
    // Open the dedicated sidetone + Quindar local sinks alongside RX. Cheap when
    // disabled (timers write silence to a tiny primed buffer). NOTE: the old
    // Windows branch returned before startQuindarLocalSink(), so the Quindar
    // local monitor never opened on Windows — unifying the path fixes that.
    startSidetoneStream();
    startQuindarLocalSink();
    emit rxStarted();
    return true;
}

bool AudioEngine::openRxSink(int producerRate)
{
    m_rxUnderrunArmed.store(false, std::memory_order_relaxed);
    ++m_rxSinkGeneration;
    m_rxZombieTickCount = 0;
    m_rxStaleTickCount = 0;
    m_lastProcessedUSecs = 0;
    const bool opened = m_rxSinkOpener
        ? m_rxSinkOpener(producerRate) : openRxSinkDevice(producerRate);
    m_rxSinkProducerRate = opened ? producerRate : 0;
    setRxOutputOpen(opened);
    return opened;
}

void AudioEngine::setRxOutputOpen(bool open)
{
    if (m_rxSinkReopening) {
        return;
    }
    if (m_rxOutputOpen.exchange(open) != open) {
        emit rxOutputOpenChanged(open);
    }
}

bool AudioEngine::openRxSinkDevice(int producerRate)
{
    QAudioDevice dev = QMediaDevices::defaultAudioOutput();
    bool rxFallbackOccurred = false;
    QStringList rxFallbackReasons;
    QStringList rxFormatAttempts;
    const auto noteRxFallback = [&rxFallbackOccurred, &rxFallbackReasons](const QString& reason) {
        rxFallbackOccurred = true;
        if (!reason.isEmpty() && !rxFallbackReasons.contains(reason)) {
            rxFallbackReasons << reason;
        }
    };
    const auto noteRxAttempt = [&rxFormatAttempts](const QAudioFormat& format) {
        const QString attempt = formatAudioAttempt(format.sampleRate(),
                                                  format.channelCount(),
                                                  format.sampleFormat());
        if (!rxFormatAttempts.contains(attempt)) {
            rxFormatAttempts << attempt;
        }
    };
    if (!m_outputDevice.isNull()) {
        const auto outputs = QMediaDevices::audioOutputs();
        if (devicePresent(outputs, m_outputDevice)) {
            dev = m_outputDevice;
        } else {
            qCWarning(lcAudio) << "AudioEngine: saved output device is unavailable, using the system default output instead";
            noteRxFallback(QStringLiteral("saved output unavailable -> system default"));
            m_outputDevice = QAudioDevice{};
        }
    }

#ifdef Q_OS_MACOS
    if (!m_allowBluetoothTelephonyOutput.load()) {
        // Only override devices that look like Bluetooth telephony routes.
        // Telephony-only (HFP/SCO) routes cap out at 8-16 kHz and cannot
        // handle our native 24 kHz Float stereo format.  If the device
        // supports 24 kHz it's a normal output and should not be replaced,
        // even if 48 kHz is unsupported (happens on some CoreAudio device
        // types with newer Qt versions) (#1705).
        QAudioFormat nativeFmt = makeFormat();          // 24 kHz Float stereo
        const bool looksLikeTelephony = !dev.isFormatSupported(nativeFmt);

        QAudioFormat preferredFmt = makeFormat();
        preferredFmt.setSampleRate(48000);
        if (looksLikeTelephony && !dev.isFormatSupported(preferredFmt)) {
            const auto supportsPreferredOutput = [&preferredFmt](const QAudioDevice& candidate) {
                return !candidate.isNull() && candidate.isFormatSupported(preferredFmt);
            };

            const QAudioDevice defaultDev = QMediaDevices::defaultAudioOutput();
            if (supportsPreferredOutput(defaultDev)) {
                qCWarning(lcAudio) << "AudioEngine: selected output route looks telephony-only, using default 48k-capable output instead:"
                                   << defaultDev.description();
                noteRxFallback(QStringLiteral("telephony output substituted with default output"));
                dev = defaultDev;
            } else {
                const QString selectedDescription = dev.description();
                for (const QAudioDevice& candidate : QMediaDevices::audioOutputs()) {
                    if (candidate.id() == dev.id()) {
                        continue;
                    }
                    if (candidate.description() == selectedDescription
                        && supportsPreferredOutput(candidate)) {
                        qCWarning(lcAudio) << "AudioEngine: selected output route looks telephony-only, using sibling 48k-capable output instead:"
                                           << candidate.description();
                        noteRxFallback(QStringLiteral("telephony output substituted with sibling output"));
                        dev = candidate;
                        break;
                    }
                }
            }
        }
    }
#endif

    // Negotiate the output format via the consolidated factory (#3306). RX audio
    // is written as Float PCM, so we walk only the Float rungs of the ladder —
    // but the ladder supplies, in ONE place with no per-OS #ifdef: the preferred
    // rate (native 48k producers first; otherwise the existing per-OS 24k
    // producer policy, including Windows/macOS 48k),
    // the universal 44.1 kHz fallback (#3385), and the device preferredFormat
    // catch-all. Each rung is tried with a real start(), so reliable backends and
    // WASAPI's probe-at-open are handled identically.
    const QList<QAudioFormat> rxLadder = AudioDeviceNegotiator::formatLadder(
        dev, AudioFormatNegotiator::Direction::Output,
        AudioFormatNegotiator::ResamplerPolicy::PreservePan,
        AudioFormatNegotiator::hostTargetOs(), producerRate);

    m_audioSink = nullptr;
    m_audioDevice = nullptr;
    QString lastRxError;
    bool triedFloatRung = false;
    for (QAudioFormat candidate : rxLadder) {
        if (candidate.sampleFormat() != QAudioFormat::Float)
            continue;   // RX drain writes Float PCM; Int16 rungs are for other sinks
#ifndef Q_OS_MACOS
        // QAudioSink::start() refuses a stereo format on a mono-only output (a
        // Bluetooth hands-free link); open it mono and the drain downmixes (#7616).
        // macOS keeps its telephony-route policy above (#1705).
        if (dev.maximumChannelCount() == 1)
            candidate.setChannelCount(1);
#endif
        noteRxAttempt(candidate);
        auto* sink = new QAudioSink(dev, candidate, this);
        sink->setVolume(m_muted.load() ? 0.0f : m_rxVolume.load());
#ifdef Q_OS_WIN
        // Constrain the WASAPI shared-mode ring buffer (#3193). Without an explicit
        // size, class-compliant USB interfaces (Scarlett, Focusrite, etc.) inherit
        // their driver's default ring of 100-300 ms, which stacks on top of the
        // app-side m_rxBufferCapMs cap and produces 300-500 ms+ speaker latency.
        // A 50 ms device buffer is comfortably fed by the 10 ms RX drain timer and
        // mirrors the explicit buffers already used for the sidetone/Quindar sinks.
        constexpr int kWinRxDeviceBufferMs = 50;
        const qint64 winRxBufBytes = candidate.bytesForDuration(kWinRxDeviceBufferMs * 1000LL);
        if (winRxBufBytes > 0)
            sink->setBufferSize(static_cast<qsizetype>(winRxBufBytes));
#endif
        QIODevice* io = sink->start();   // push-mode
        if (io) {
            m_audioSink = sink;
            m_audioDevice = io;
            m_rxDeviceChannels.store(candidate.channelCount() == 1 ? 1 : 2);
            setRxDeviceRate(candidate.sampleRate());
            if (triedFloatRung) {
                noteRxFallback(QStringLiteral("preferred RX format unavailable -> %1 Hz")
                                   .arg(candidate.sampleRate()));
            }
            break;
        }
        lastRxError = audioErrorName(sink->error());
        delete sink;
        triedFloatRung = true;
    }

    if (!m_audioDevice) {
        qCWarning(lcAudio) << "AudioEngine: failed to open RX audio sink on any negotiated format";
        logAudioOpenFailure(QStringLiteral("RX sink"),
                            QStringLiteral("QAudioSink"),
                            dev,
                            rxFormatAttempts,
                            QStringLiteral("QAudioSink::start failed on all negotiated formats (%1)")
                                .arg(lastRxError),
                            rxFallbackReasons);
        m_audioSink = nullptr;
        return false;
    }

    // Rebuild cached resamplers if the device rate changed since they were built
    // (e.g. a device swap 48k -> 44.1k), so they target the new device rate.
    if (m_rxResampler && static_cast<int>(m_rxResampler->dstRate()) != m_rxOutputRate.load()) {
        m_rxResampler.reset();
        m_rxResamplerR.reset();
    }
    if (m_decodedRxResampler && static_cast<int>(m_decodedRxResampler->dstRate()) != m_rxOutputRate.load()) {
        m_decodedRxResampler.reset();
        m_decodedRxResamplerR.reset();
    }

    // Guard against the audio backend silently stopping the sink after idle/sleep
    // (#1149 / #1303). IdleState restart removed — it looped on Windows (#1405);
    // the zombie-sink watchdog handles stale WASAPI sessions after idle/sleep.
    connect(m_audioSink, &QAudioSink::stateChanged, this,
            [this, generation = m_rxSinkGeneration](QAudio::State state) {
        if (generation != m_rxSinkGeneration || state != QAudio::StoppedState) {
            return;
        }
        m_audioDevice = nullptr;
        setRxOutputOpen(false);
        if (!m_audioSink) {
            return;   // intentional stop (stopRxStream nulls this)
        }
        const QAudio::Error error = m_audioSink->error();
        if (error != QAudio::NoError) {
            qCWarning(lcAudio) << "AudioEngine: QAudioSink stopped with error, not auto-restarting RX"
                               << error;
            return;
        }
        QMetaObject::invokeMethod(this, [this, generation]() {
            if (!m_audioSink || generation != m_rxSinkGeneration) {
                return;
            }
            qCWarning(lcAudio) << "AudioEngine: QAudioSink stopped unexpectedly, restarting RX (#1303)";
            stopRxStream();
            startRxStream();
        }, Qt::QueuedConnection);
    });
    qCWarning(lcAudio) << "AudioEngine: RX stream started at" << m_rxOutputRate.load() << "Hz"
                       << "ch:" << m_rxDeviceChannels.load() << "device:" << dev.description();
    m_rxBufferSampleRate.store(m_rxOutputRate.load());
    AudioSummaryLogger::RxSinkSummary summary;
    summary.deviceDescription = dev.description();
    summary.sampleRate = m_rxOutputRate.load();
    summary.channelCount = m_rxDeviceChannels.load();
    summary.sampleFormat = QAudioFormat::Float;
    summary.resamplingActive = (m_rxOutputRate.load() != m_rxProducerRate.load());
    summary.fallbackOccurred = rxFallbackOccurred;
    summary.fallbackReason = rxFallbackReasons.join(QStringLiteral("; "));
    AudioSummaryLogger::logRxSink(summary);
    return true;
}

void AudioEngine::requestRxSinkRate()
{
    // Device lifecycle runs only on the existing AudioEngine owner thread.
    // Retirement can also be noticed by an auxiliary ingress caller.
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, &AudioEngine::requestRxSinkRate,
                                  Qt::QueuedConnection);
        return;
    }
    if (!m_audioDevice || m_rxSinkProducerRate == 0) {
        return; // receiving PCM must not start a stopped speaker
    }
    const int producerRate = m_rxProducerRate.load();
    if (producerRate == m_rxSinkProducerRate) {
        m_pendingRxSinkRate.reset();
        return;
    }
    const QList<AudioFormatNegotiator::FormatCandidate> ladder =
        AudioFormatNegotiator::buildLadder(
            AudioFormatNegotiator::hostTargetOs(),
            AudioFormatNegotiator::Direction::Output, {},
            AudioFormatNegotiator::ResamplerPolicy::PreservePan, producerRate);
    if (!ladder.isEmpty() && ladder.first().rate == m_rxOutputRate.load()) {
        // Windows/macOS may already have opened the preferred 48 kHz sink
        // before the first native48 frame arrived. Preserve that live sink.
        m_rxSinkProducerRate = producerRate;
        m_pendingRxSinkRate.reset();
        return;
    }
    RxSinkRateRequest request{producerRate, m_rxSinkGeneration, std::nullopt};
    if (mainPcmSourceOwnsDisplay()) {
        request.lease = m_mainPcmFrame->epochLease();
    }
    m_pendingRxSinkRate = std::move(request);
    if (!m_rxSinkRateChangeQueued) {
        m_rxSinkRateChangeQueued = true;
        QMetaObject::invokeMethod(this, &AudioEngine::applyPendingRxSinkRate,
                                  Qt::QueuedConnection);
    }
}

void AudioEngine::applyPendingRxSinkRate()
{
    m_rxSinkRateChangeQueued = false;
    const std::optional<RxSinkRateRequest> pending = std::move(m_pendingRxSinkRate);
    m_pendingRxSinkRate.reset();
    if (!pending || !m_audioDevice || m_rxSinkProducerRate == 0
        || pending->sinkGeneration != m_rxSinkGeneration
        || pending->producerRate != m_rxProducerRate.load()) {
        return;
    }
    if (pending->lease) {
        if (!pending->lease->current() || !mainPcmSourceOwnsDisplay()
            || pending->lease->stream() != m_mainPcmFrame->stream()) {
            return;
        }
    } else if (mainPcmSourceOwnsDisplay() || pending->producerRate != DEFAULT_SAMPLE_RATE) {
        return;
    }
    // Only the speaker changes format. Dedicated CW/Quindar sinks and their
    // timers remain live; setRxDeviceRate expires old device-domain queues.
    const int previousRate = m_rxSinkProducerRate;
    // Listeners see the outcome, not the close inside the reopen: C-QUAM would
    // otherwise unmute the radio and mute it again.
    m_rxSinkReopening = true;
    const auto report = qScopeGuard([this] {
        m_rxSinkReopening = false;
        setRxOutputOpen(m_rxSinkProducerRate != 0);
    });
    closeRxSink();
    if (openRxSink(pending->producerRate)) {
        return;
    }
    qCWarning(lcAudio) << "AudioEngine: speaker renegotiation failed, retrying previous policy at"
                       << previousRate << "Hz";
    if (openRxSink(previousRate)) {
        // The restored device still resamples the current producer. Remember
        // its accepted domain so later epochs do not repeat this failed reopen.
        m_rxSinkProducerRate = pending->producerRate;
    } else {
        qCWarning(lcAudio) << "AudioEngine: previous speaker policy also failed;"
                             " reconnect or select an output device to retry";
    }
}

void AudioEngine::setLineOutCaptureEnabled(bool enabled)
{
    m_lineOutCaptureEnabled = enabled;
    if (enabled && !m_audioDevice) { setRxDeviceRate(48000); }
    if (!enabled) { resetLineOutCapture(); }
}

void AudioEngine::resetLineOutCapture()
{
    m_lineOutProducer.invalidate();
    m_lineOutProducerStarted = false;
    m_lineOutDeviceRate = 0;
    m_lineOutLeftResampler.reset();
    m_lineOutRightResampler.reset();
}

void AudioEngine::captureLineOutAudio(const QByteArray& pcm, int sampleRate)
{
    constexpr qsizetype frameBytes = 2 * sizeof(float);
    if (!m_lineOutCaptureEnabled || sampleRate < 8000 || sampleRate > 384000 || pcm.isEmpty()
        || pcm.size() % frameBytes != 0 || pcm.size() / frameBytes > PcmFrame::kMaxFrames) { return; }
    const bool transmitting = m_radioTransmitting.load();
    if (m_lineOutDeviceRate != sampleRate || m_lineOutCaptureTransmitting != transmitting) {
        resetLineOutCapture();
        m_lineOutDeviceRate = sampleRate;
        m_lineOutCaptureTransmitting = transmitting;
    }
    QVector<float> samples(pcm.size() / sizeof(float));
    std::memcpy(samples.data(), pcm.constData(), static_cast<std::size_t>(pcm.size()));
    if (!std::ranges::all_of(samples, [](float sample) { return std::isfinite(sample); })) { return; }
    const auto publish = [this, transmitting](QVector<float> output, int rate) {
        const PcmFormat format{rate, PcmLayout::Stereo};
        if (!m_lineOutProducerStarted) {
            if (!m_lineOutProducer.start(PcmPurpose::Speaker, -1, format)) { return; }
            m_lineOutProducerStarted = true;
        }
        const auto frame = m_lineOutProducer.produce(std::move(output));
        if (frame) { emit lineOutPcmReady(*frame, transmitting); }
    };
    if (sampleRate == 24000 || sampleRate == 48000) {
        publish(std::move(samples), sampleRate);
        return;
    }
    constexpr int blockFrames = 4096;
    if (!m_lineOutLeftResampler) {
        m_lineOutLeftResampler = std::make_unique<Resampler>(sampleRate, 48000, blockFrames);
        m_lineOutRightResampler = std::make_unique<Resampler>(sampleRate, 48000, blockFrames);
    }
    const qsizetype frames = samples.size() / 2;
    for (qsizetype offset = 0; offset < frames;) {
        const int count = static_cast<int>(std::min<qsizetype>(blockFrames, frames - offset));
        QVector<float> left(count);
        QVector<float> right(count);
        for (int index = 0; index < count; ++index) {
            left[index] = samples[(offset + index) * 2];
            right[index] = samples[(offset + index) * 2 + 1];
        }
        const QByteArray leftOutput = m_lineOutLeftResampler->process(left.constData(), count);
        const QByteArray rightOutput = m_lineOutRightResampler->process(right.constData(), count);
        if (leftOutput.size() != rightOutput.size()) { resetLineOutCapture(); return; }
        const qsizetype outputFrames = leftOutput.size() / sizeof(float);
        if (outputFrames > 0) {
            QVector<float> output(outputFrames * 2);
            for (qsizetype index = 0; index < outputFrames; ++index) {
                std::memcpy(&output[index * 2], leftOutput.constData() + index * sizeof(float), sizeof(float));
                std::memcpy(&output[index * 2 + 1], rightOutput.constData() + index * sizeof(float), sizeof(float));
            }
            publish(std::move(output), 48000);
        }
        offset += count;
    }
}

void AudioEngine::stopRxStream()
{
    m_rxStreamWanted = false;
    stopSidetoneStream();
    stopQuindarLocalSink();
    if (m_lineOutCaptureEnabled) {
        closeRxSink();
        if (m_rxOutputRate.load() != 48000) { setRxDeviceRate(48000); }
        emit rxStopped();
        return;
    }
    resetRxChainStateForSourceSwitch();
    m_rxBuffer.clear();
    m_rxPackets.clear();
    m_kiwiSdrRxBuffer.clear();
    m_kiwiSdrRxPackets.clear();
    m_rxOutputBuffer.clear();
    m_kiwiSdrOutputBuffer.clear();
    m_decodedRxBuffer.clear();
    for (const auto& source : m_externalKiwiSources) {
        if (!source) {
            continue;
        }
        source->rxBuffer.clear();
        source->rxPackets.clear();
        source->outputBuffer.clear();
        source->nr2Output.clear();
        source->rxResampler.reset();
        source->rxResamplerR.reset();
        source->prebuffering = source->enabled;
    }
    m_rxBufferBytes.store(0);
    m_rxBufferPeakBytes.store(0);
    m_rxBufferMs.store(0.0);
    m_rxBufferPeakMs.store(0.0);
    m_rxBufferSampleRate.store(DEFAULT_SAMPLE_RATE);
    m_rxPlaybackQueuedMs.store(0, std::memory_order_relaxed);

    closeRxSink();
    emit rxStopped();
}

void AudioEngine::closeRxSink()
{
    m_rxUnderrunArmed.store(false, std::memory_order_relaxed);
    resetLineOutCapture();
    ++m_rxSinkGeneration;
    m_pendingRxSinkRate.reset();
    m_rxSinkProducerRate = 0;
    m_audioDevice = nullptr;
    setRxOutputOpen(false);
    m_rxDeviceChannels.store(2);
    m_rxPlaybackQueuedMs.store(0, std::memory_order_relaxed);
    if (m_audioSink) {
        // reset() emits stateChanged(StoppedState) synchronously. Null
        // m_audioSink first so the stateChanged handler reads it as an
        // intentional stop and does not queue another stopRx+startRx (#1441).
        auto* sink = m_audioSink;
        m_audioSink   = nullptr;
        // Guard: same stale-device-handle crash can occur on the RX side (#1059).
        if (sink->state() != QAudio::StoppedState) {
            // Every close discards the queued tail. stop() keeps the backend
            // stream until its queue drains, which a stalled output never
            // does, so each watchdog reopen would leave one stream behind.
            sink->reset();
        }
        delete sink;
    }
}

void AudioEngine::setRxVolume(float v)
{
    m_rxVolume.store(qBound(0.0f, v, 1.0f));
    if (m_audioSink)
        m_audioSink->setVolume(m_muted.load() ? 0.0f : m_rxVolume.load());
}

void AudioEngine::setMuted(bool muted)
{
    const bool prev = m_muted.load();
    m_muted.store(muted);
    if (m_audioSink)
        m_audioSink->setVolume(muted ? 0.0f : m_rxVolume.load());
    if (prev != muted)
        emit mutedChanged(muted);
}

// Pick the sidetone backend from the build flag, the platform and the
// operator's AppSettings override. The rule — including why the default is
// PortAudio on Linux/macOS but QAudioSink on Windows (#5713) — lives in
// CwSidetoneBackendPolicy.h, where it is pinned by
// tests/cw_sidetone_backend_policy_test.cpp.
static std::unique_ptr<CwSidetoneSinkBackend> makeSidetoneBackend(QObject* qparent)
{
#ifdef HAVE_PORTAUDIO
    constexpr bool kPortAudioBuilt = true;
#else
    constexpr bool kPortAudioBuilt = false;
#endif
#ifdef Q_OS_WIN
    constexpr bool kPlatformIsWindows = true;
#else
    constexpr bool kPlatformIsWindows = false;
#endif

    // Held in a local: string_view does not own, and a temporary QByteArray
    // would be gone before the policy read it.
    const QByteArray saved =
        AppSettings::instance().value("CwSidetoneBackend").toString().trimmed().toUtf8();
    const SidetoneBackendChoice choice = sidetoneBackendChoice(
        kPortAudioBuilt,
        kPlatformIsWindows,
        parseSidetoneBackendPreference(
            std::string_view(saved.constData(), static_cast<std::size_t>(saved.size()))));

#ifdef HAVE_PORTAUDIO
    if (choice == SidetoneBackendChoice::PortAudio) {
        return std::unique_ptr<CwSidetoneSinkBackend>(
            new CwSidetonePortAudioSink());
    }
#else
    Q_UNUSED(choice);
#endif
    return std::unique_ptr<CwSidetoneSinkBackend>(
        new CwSidetoneQAudioSink(qparent));
}

bool AudioEngine::startSidetoneStream()
{
    if (m_sidetoneSink && m_sidetoneSink->isRunning()) return true;
    if (!m_cwSidetone) return false;

    QAudioDevice dev = QMediaDevices::defaultAudioOutput();
    bool explicitSelection = false;
    if (!m_outputDevice.isNull()) {
        const auto outputs = QMediaDevices::audioOutputs();
        for (const auto& d : outputs) {
            // Use the freshly enumerated Qt device object so backend-specific
            // handles follow the selected endpoint after hotplug/default churn.
            if (d.id() == m_outputDevice.id()) { dev = d; break; }
        }
        explicitSelection = isExplicitSidetoneSelection(
            /*savedDeviceSet*/ true, /*savedDeviceEnumerable*/ dev.id() == m_outputDevice.id());
        if (!explicitSelection) {
            qCWarning(lcAudio) << "AudioEngine: saved sidetone output device is unavailable, using the backend's default output instead";
        }
    }

    m_sidetoneSink = makeSidetoneBackend(this);
    // For a system-default selection, hand PortAudio a null device so it resolves its
    // own default: Qt and PortAudio device names come from different Linux APIs and
    // can't be name-matched (#4978). QAudioSink attempts keep the concrete device,
    // since that backend flags a null as a fallback. Decision table:
    // CwSidetoneStartPolicy.h, pinned by tests/cw_sidetone_start_policy_test.cpp.
    const bool sidetoneOnPortAudio =
        qstrcmp(m_sidetoneSink->name(), "PortAudio") == 0;
    const QAudioDevice startDev =
        sidetoneStartDevice(explicitSelection, sidetoneOnPortAudio)
                == SidetoneStartDevice::BackendDefault
            ? QAudioDevice()
            : dev;
    bool sidetoneFallbackOccurred = false;
    QStringList sidetoneFallbackReasons;
    QStringList sidetoneAttempts;
    const QString portAudioAttempt = QStringLiteral("PortAudio 48000Hz Float, native-rate fallback if needed");
    const QString qAudioSinkAttempt = QStringLiteral("QAudioSink 48000Hz/44100Hz/24000Hz Float, then Int16");
    sidetoneAttempts << (sidetoneOnPortAudio ? portAudioAttempt : qAudioSinkAttempt);
    if (!m_sidetoneSink->start(startDev, 48000, m_cwSidetone.get())) {
        // Backend failed — try the other one before giving up.  Most likely
        // path: PortAudio init failed on a quirky device, fall back to Qt.
#ifdef HAVE_PORTAUDIO
        if (sidetoneOnPortAudio) {
            qCWarning(lcAudio) << "AudioEngine: PortAudio sidetone failed, falling back to QAudioSink — sidetone will run on the push-model timing path";
            sidetoneFallbackOccurred = true;
            sidetoneFallbackReasons << QStringLiteral("PortAudio failed -> QAudioSink");
            m_sidetoneSink.reset(new CwSidetoneQAudioSink(this));
            sidetoneAttempts << qAudioSinkAttempt;
            if (!m_sidetoneSink->start(dev, 48000, m_cwSidetone.get())) {
                logAudioOpenFailure(QStringLiteral("CW sidetone"),
                                    QStringLiteral("PortAudio -> QAudioSink"),
                                    dev,
                                    sidetoneAttempts,
                                    QStringLiteral("all sidetone backends failed"),
                                    sidetoneFallbackReasons);
                m_sidetoneSink.reset();
                return false;
            }
        } else {
            logAudioOpenFailure(QStringLiteral("CW sidetone"),
                                QString::fromLatin1(m_sidetoneSink->name()),
                                dev,
                                sidetoneAttempts,
                                QStringLiteral("sidetone backend failed"),
                                sidetoneFallbackReasons);
            m_sidetoneSink.reset();
            return false;
        }
#else
        logAudioOpenFailure(QStringLiteral("CW sidetone"),
                            QString::fromLatin1(m_sidetoneSink->name()),
                            dev,
                            sidetoneAttempts,
                            QStringLiteral("sidetone backend failed"),
                            sidetoneFallbackReasons);
        m_sidetoneSink.reset();
        return false;
#endif
    }

    qCInfo(lcAudio) << "AudioEngine: sidetone running on" << m_sidetoneSink->name()
                    << "rate=" << m_sidetoneSink->actualRateHz() << "Hz";
    if (m_sidetoneSink->fallbackOccurred()) {
        sidetoneFallbackOccurred = true;
        if (!m_sidetoneSink->fallbackReason().isEmpty()) {
            sidetoneFallbackReasons << m_sidetoneSink->fallbackReason();
        }
    }
    AudioSummaryLogger::CwSidetoneSummary summary;
    summary.backend = QString::fromLatin1(m_sidetoneSink->name());
    summary.deviceDescription = m_sidetoneSink->deviceDescription();
    summary.sampleRate = m_sidetoneSink->actualRateHz();
    summary.channelCount = m_sidetoneSink->channelCount();
    // Name the timing consequence, not just the backend: pull = the audio
    // system drains the generator on demand (PortAudio callback), push = the
    // 2 ms-timer block writer QAudioSink uses (#4890's timing-race host).
    summary.timingPath = qstrcmp(m_sidetoneSink->name(), "PortAudio") == 0
        ? QStringLiteral("pull")
        : QStringLiteral("push");
    summary.fallbackOccurred = sidetoneFallbackOccurred;
    summary.fallbackReason = sidetoneFallbackReasons.join(QStringLiteral("; "));
    AudioSummaryLogger::logCwSidetone(summary);
    return true;
}

void AudioEngine::stopSidetoneStream()
{
    if (m_sidetoneSink) {
        m_sidetoneSink->stop();
        m_sidetoneSink.reset();
    }
    if (m_cwSidetone) m_cwSidetone->reset();
}

bool AudioEngine::startQuindarLocalSink()
{
    if (m_quindarLocalSink && m_quindarLocalSink->isRunning()) return true;
    if (!m_clientQuindarTone) return false;

    QAudioDevice dev = QMediaDevices::defaultAudioOutput();
    if (!m_outputDevice.isNull()) {
        const auto outputs = QMediaDevices::audioOutputs();
        for (const auto& d : outputs) {
            if (d.id() == m_outputDevice.id()) { dev = m_outputDevice; break; }
        }
    }

    if (!m_quindarLocalSink) {
        m_quindarLocalSink = std::make_unique<QuindarLocalSink>(this);
    }
    if (!m_quindarLocalSink->start(dev, m_clientQuindarTone.get())) {
        m_quindarLocalSink.reset();
        return false;
    }
    return true;
}

void AudioEngine::stopQuindarLocalSink()
{
    if (m_quindarLocalSink) {
        m_quindarLocalSink->stop();
        m_quindarLocalSink.reset();
    }
}

void AudioEngine::setRxPan(int v)
{
    m_rxPan.store(qBound(0, v, 100));
}

// Apply the stored RX pan to a stereo float32 buffer in-place.
// Only called on NR output — the radio itself handles pan when NR is off.
// Pan law: linear, symmetric around centre (50).
//   pan 0-50  → L=1.0,           R=pan/50
//   pan 50-100→ L=(100-pan)/50,  R=1.0
// At pan=50 both gains are 1.0, so it is a true no-op when centred.
// Safety: if nFrames==0 (e.g. empty or partial buffer on an error path),
// the loop body never executes — no UB.
static void applyRxPanInPlace(float* stereo, int nFrames, int pan)
{
    if (pan == 50 || nFrames <= 0) return;
    const float lGain = (pan >= 50) ? (100 - pan) / 50.0f : 1.0f;
    const float rGain = (pan <= 50) ? pan        / 50.0f : 1.0f;
    for (int i = 0; i < nFrames; ++i) {
        stereo[2 * i    ] *= lGain;
        stereo[2 * i + 1] *= rGain;
    }
}

// Resample producer-rate stereo float32 to the device rate via r8brain.
// L and R are processed through separate Resampler instances so that any
// per-channel difference (radio-applied audio_pan) is preserved.
// processStereoToStereo() collapses L+R to mono — do NOT use it here.
QByteArray AudioEngine::resampleStereo(const QByteArray& pcm,
                                       RxDspSource source,
                                       ExternalRxAudioSourceState* externalSource)
{
    // Two independent L/R instances preserve VITA-49 per-channel pan (PreservePan
    // strategy — never collapse to mono here, #2403/#2459). Target the negotiated
    // device rate so 44.1k / 48k devices both work (#3306).
    std::unique_ptr<Resampler>& leftResampler = externalSource
        ? externalSource->rxResampler
        : (source == RxDspSource::KiwiSdr ? m_kiwiSdrRxResampler : m_rxResampler);
    std::unique_ptr<Resampler>& rightResampler = externalSource
        ? externalSource->rxResamplerR
        : (source == RxDspSource::KiwiSdr ? m_kiwiSdrRxResamplerR : m_rxResamplerR);
    const int producerRate = source == RxDspSource::Main
        ? m_rxProducerRate.load() : DEFAULT_SAMPLE_RATE;
    const int deviceRate = m_rxOutputRate.load();
    if (producerRate == deviceRate) {
        return pcm;
    }
    if (!leftResampler || leftResampler->srcRate() != producerRate
        || leftResampler->dstRate() != deviceRate) {
        leftResampler = std::make_unique<Resampler>(producerRate, deviceRate);
    }
    if (!rightResampler || rightResampler->srcRate() != producerRate
        || rightResampler->dstRate() != deviceRate) {
        rightResampler = std::make_unique<Resampler>(producerRate, deviceRate);
    }

    const int frames = pcm.size() / (2 * static_cast<int>(sizeof(float)));
    if (frames <= 0) return {};

    const auto* src = reinterpret_cast<const float*>(pcm.constData());

    std::vector<float> lBuf(frames), rBuf(frames);
    for (int i = 0; i < frames; ++i) {
        lBuf[i] = src[2 * i];
        rBuf[i] = src[2 * i + 1];
    }

    QByteArray lOut = leftResampler->process(lBuf.data(), frames);
    QByteArray rOut = rightResampler->process(rBuf.data(), frames);

    const int outFrames = lOut.size() / static_cast<int>(sizeof(float));
    const int rFrames   = rOut.size() / static_cast<int>(sizeof(float));
    const int commonFrames = std::min(outFrames, rFrames);
    if (commonFrames <= 0) return {};

    QByteArray result(commonFrames * 2 * static_cast<int>(sizeof(float)), Qt::Uninitialized);
    auto*       dst  = reinterpret_cast<float*>(result.data());
    const auto* lSrc = reinterpret_cast<const float*>(lOut.constData());
    const auto* rSrc = reinterpret_cast<const float*>(rOut.constData());
    for (int i = 0; i < commonFrames; ++i) {
        dst[2 * i]     = lSrc[i];
        dst[2 * i + 1] = rSrc[i];
    }
    return result;
}

void AudioEngine::flushRxDevice()
{
    m_rxUnderrunArmed.store(false, std::memory_order_relaxed);
    if (!m_audioSink) {
        return;
    }
    // QAudioSink contains an already mixed stream. It cannot retract just one
    // source, so retirement flushes that short device queue as a whole; the
    // other sources' application FIFOs remain intact.
    {
        const QSignalBlocker blocker(m_audioSink);
        m_audioSink->reset();
        m_audioDevice = m_audioSink->start();
    }
    m_rxPlaybackQueuedMs.store(0);
    if (!m_audioDevice) {
        qCWarning(lcAudio) << "AudioEngine: RX sink restart after PCM retirement failed"
                          << m_audioSink->error();
        // A failed restart must not leave a nonnull sink that makes a later
        // startRxStream() report success while the timer has no device. RX is
        // still wanted, so a device change retries it.
        stopRxStream();
        m_rxStreamWanted = true;
    }
}

bool AudioEngine::prepareMainPcmDsp()
{
    const int rate = m_rxProducerRate.load();
    if (m_nr2Enabled && !m_nr2) {
        m_nr2 = createNr2Filter(QStringLiteral("main RX"),
            m_mainSourceLegacyNr2.load(), rate);
        if (m_nr2) {
            applyNr2Settings(*m_nr2);
        }
    }
    if (m_rn2Enabled && !m_rn2) {
        m_rn2 = createRn2Filter(QStringLiteral("main RX"), rate);
    }
#ifdef HAVE_SPECBLEACH
    if (m_nr4Enabled && !m_nr4) {
        m_nr4 = createNr4Filter(QStringLiteral("main RX"), rate);
        if (m_nr4) {
            applyNr4SettingsFromAppSettings(*m_nr4);
        }
    }
#endif
    if (m_nnrEnabled && !m_nnr) {
        m_nnr = createNnrFilter(QStringLiteral("main RX"), nnrMainRxSlot(), rate);
    }
#ifdef HAVE_DFNR
    if (m_dfnrEnabled && !m_dfnr) {
        m_dfnr = createDfnrFilter(QStringLiteral("main RX"), rate);
        if (m_dfnr) {
            applyDfnrSettingsFromAppSettings(*m_dfnr);
        }
    }
#endif
#ifdef HAVE_NVIDIA_AFX
    if (m_nvAfxEnabled && !m_nvAfx) {
        m_nvAfx = createNvAfxFilter(QStringLiteral("main RX"), rate);
        if (m_nvAfx) {
            m_nvAfx->setIntensity(NvidiaBnrSettings::intensity());
        }
    }
#endif
#ifdef __APPLE__
    if (m_mnrEnabled && !m_mnr) {
        m_mnr = createMnrFilter(QStringLiteral("main RX"), rate);
    }
#endif
    return (!m_nr2Enabled || m_nr2) && (!m_rn2Enabled || m_rn2) && (!m_nnrEnabled || m_nnr)
#ifdef HAVE_SPECBLEACH
        && (!m_nr4Enabled || m_nr4)
#endif
#ifdef HAVE_DFNR
        && (!m_dfnrEnabled || m_dfnr)
#endif
#ifdef HAVE_NVIDIA_AFX
        && (!m_nvAfxEnabled || m_nvAfx)
#endif
#ifdef __APPLE__
        && (!m_mnrEnabled || m_mnr)
#endif
        ;
}

// Whether the main typed source owns the RX display right now. The EQ analyzer
// tap and the auxiliary meter mirror must agree on this: testing only for a
// non-null frame left a revoked-but-not-yet-retired frame counting as live for
// up to one 10 ms drain tick, so the tap stayed suppressed after the meters had
// already handed back to the auxiliary source.
bool AudioEngine::mainPcmSourceOwnsDisplay() const
{
    return m_mainPcmFrame && m_mainPcmFrame->current();
}

void AudioEngine::resetMainPcmDspHistory()
{
    if (m_nr2Enabled && m_nr2) {
        m_nr2->reset();
    }
    if (m_rn2Enabled && m_rn2) {
        m_rn2->clearState();
    }
#ifdef HAVE_SPECBLEACH
    if (m_nr4Enabled && m_nr4) {
        m_nr4->reset();
    }
#endif
#ifdef HAVE_DFNR
    if (m_dfnrEnabled && m_dfnr) {
        m_dfnr->reset();
    }
#endif
    if (m_nnrEnabled && m_nnr) {
        m_nnr->reset();
    }
#ifdef __APPLE__
    if (m_mnrEnabled && m_mnr) {
        m_mnr->reset();
    }
#endif
#ifdef HAVE_NVIDIA_AFX
    if (m_nvAfxEnabled && m_nvAfx) {
        m_nvAfx->reset();
    }
#endif
}

void AudioEngine::clearMainPcmQueues()
{
    m_rxBuffer.clear();
    m_rxPackets.clear();
    m_rxOutputBuffer.clear();
    m_rxJitterPrebuffering.store(m_rxJitterPrefillMs.load() > 0);
    m_nr2Output.clear();
    m_rxResampler.reset();
    m_rxResamplerR.reset();
    {
        std::lock_guard<std::mutex> tapLock(m_clientEqTapMutex);
        std::fill(std::begin(m_clientEqTapRx), std::end(m_clientEqTapRx), 0.0f);
        m_clientEqTapRxWrite = 0;
    }
    m_rxPresentationPrebuffering.store(m_flexReceivePresentationDelayMs.load() > 0);
}

void AudioEngine::resetMainPcmState(int producerRate)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    clearMainPcmQueues();
    m_mainPcmResetPending = false;
    const bool rateChanged = m_rxProducerRate.exchange(producerRate) != producerRate;
    m_recordingProducer.start(PcmPurpose::Speaker, -1, {producerRate, PcmLayout::Stereo});
    m_clientEqRx->prepare(producerRate);
    m_clientGateRx->prepare(producerRate);
    m_clientCompRx->prepare(producerRate);
    m_clientTubeRx->prepare(producerRate);
    m_clientPuduRx->prepare(producerRate);
#ifdef HAVE_SPECBLEACH
    // A noise-profile reset alone does not flush the spectral overlap.
    m_nr4.reset();
#endif
    if (rateChanged) {
        m_nr2.reset();
        m_rn2.reset();
        m_nnr.reset();
        m_kiwiSdrNnr.reset();
#ifdef HAVE_DFNR
        m_dfnr.reset();
#endif
#ifdef HAVE_NVIDIA_AFX
        m_nvAfx.reset();
#endif
#ifdef __APPLE__
        m_mnr.reset();
#endif
    } else {
        resetMainPcmDspHistory();
    }
    // Retry an enabled filter that failed to initialize on the previous epoch.
    if (!prepareMainPcmDsp()) {
        qCWarning(lcAudio) << "AudioEngine: enabled RX processing could not prepare at"
                          << producerRate << "Hz; withholding this source";
    }
    updateRxBufferStats();
}

bool AudioEngine::retireInvalidPcmSources()
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    bool retired = false;
    if (m_mainPcmFrame && !m_mainPcmFrame->current()) {
        m_mainPcmFrame.reset();
        clearMainPcmQueues();
        // Flush audio immediately. Reset the filters once, when the next
        // producer supplies its rate. A DFNR reset reloads the model.
        m_mainPcmResetPending = true;
        retired = true;
    }
    if (m_legacyKiwiPcmFrame && !m_legacyKiwiPcmFrame->current()) {
        m_legacyKiwiPcmFrame.reset();
        m_kiwiSdrRxBuffer.clear();
        m_kiwiSdrRxPackets.clear();
        m_kiwiSdrOutputBuffer.clear();
        m_kiwiSdrRxResampler.reset();
        m_kiwiSdrRxResamplerR.reset();
        resetLegacyKiwiDspState();
        retired = true;
    }
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->pcmFrame && !source->pcmFrame->current()) {
            source->pcmFrame.reset();
            source->rxBuffer.clear();
            source->rxPackets.clear();
            source->outputBuffer.clear();
            source->nr2Output.clear();
            source->rxResampler.reset();
            source->rxResamplerR.reset();
            resetExternalKiwiDspState(*source);
            source->prebuffering = true;
            retired = true;
        }
    }
    if (retired) {
        flushRxDevice();
        updateRxBufferStats();
    }
    // A revoked epoch can be a brief filter/park transition. Keep the sink
    // policy until an accepted replacement or actual legacy PCM adopts a rate.
    return retired;
}

void AudioEngine::setRxDeviceRate(int rate)
{
    // Only already-converted bytes and converter histories belong to the old
    // device format. Raw queues, packet tails and effect/NR histories remain
    // in each producer's domain and survive a speaker-only renegotiation.
    // Full start/stop and source retirement reset their own producer state.
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    m_rxOutputRate.store(rate);
    m_rxBufferSampleRate.store(rate);
    m_rxOutputBuffer.clear();
    m_rxResampler.reset();
    m_rxResamplerR.reset();
    m_decodedRxBuffer.clear();
    m_decodedRxResampler.reset();
    m_decodedRxResamplerR.reset();
    m_kiwiSdrOutputBuffer.clear();
    m_kiwiSdrRxResampler.reset();
    m_kiwiSdrRxResamplerR.reset();
    for (const auto& source : m_externalKiwiSources) {
        if (!source) {
            continue;
        }
        source->outputBuffer.clear();
        source->rxResampler.reset();
        source->rxResamplerR.reset();
    }
    updateRxBufferStats();
}

void AudioEngine::postSpeakerFrame(const PcmFrame& frame)
{
    m_speakerQueue->push(frame);
}

void AudioEngine::setSpeakerPlaybackMuted(bool muted)
{
    m_speakerQueue->mute(muted);
}

void AudioEngine::feedPcmFrame(const PcmFrame& frame)
{
    if (frame.stream().purpose != PcmPurpose::Speaker || !frame.current()
        || !frame.stream().format.valid()) {
        return;
    }
    // A speaker route has one producer. A second live producer must not
    // alternate format/state with it; the route owner retires the old epoch.
    if (m_mainPcmFrame && m_mainPcmFrame->current()
        && m_mainPcmFrame->stream().source != frame.stream().source) {
        return;
    }
    if (!m_pcmIngress.accept(frame)) {
        return;
    }
    const bool transition = !m_mainPcmFrame
        || m_mainPcmFrame->stream() != frame.stream() || frame.discontinuity();
    if (transition) {
        resetMainPcmState(frame.stream().format.sampleRateHz);
        flushRxDevice();
    }
    m_mainPcmFrame = frame;
    if (transition) {
        requestRxSinkRate();
    }
    const int channels = frame.stream().format.channels();
    QByteArray pcm(frame.frameCount() * 2 * sizeof(float), Qt::Uninitialized);
    auto* output = reinterpret_cast<float*>(pcm.data());
    for (qsizetype i = 0; i < frame.frameCount(); ++i) {
        output[i * 2] = frame.samples()[i * channels];
        output[i * 2 + 1] = frame.samples()[i * channels + channels - 1];
    }
    captureAutomationAudio(QStringLiteral("raw"), QStringLiteral("flex"),
                           QString(), pcm, frame.stream().format.sampleRateHz, 2);
    processRxAudioData(pcm, true);
}

void AudioEngine::feedKiwiPcmFrame(const QString& sourceId, const PcmFrame& frame)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (frame.stream().purpose != PcmPurpose::Auxiliary
        || frame.stream().format != PcmFormat{} || !frame.current()) {
        return;
    }
    const QString id = sourceId.trimmed();
    ExternalRxAudioSourceState* source = id.isEmpty() ? nullptr : externalKiwiSource(id, false);
    if (!id.isEmpty() && !source) {
        return; // removed/unregistered route cannot be recreated by queued PCM
    }
    std::optional<PcmFrame>& previous = source ? source->pcmFrame : m_legacyKiwiPcmFrame;
    PcmFrameGate& ingress = source ? source->pcmIngress : m_kiwiPcmIngress;
    // A producer belongs to one intended auxiliary route, even if a caller
    // accidentally binds its signal to multiple profile IDs.
    if ((m_legacyKiwiPcmFrame && !id.isEmpty()
         && m_legacyKiwiPcmFrame->stream().source == frame.stream().source)) {
        return;
    }
    for (const auto& other : m_externalKiwiSources) {
        if (other && other.get() != source && other->pcmFrame
            && other->pcmFrame->stream().source == frame.stream().source) {
            return;
        }
    }
    if (previous && previous->current()
        && previous->stream().source != frame.stream().source) {
        return;
    }
    if (!ingress.accept(frame)) {
        return;
    }
    if (!previous || previous->stream() != frame.stream() || frame.discontinuity()) {
        if (source) {
            source->rxBuffer.clear();
            source->rxPackets.clear();
            source->outputBuffer.clear();
            source->nr2Output.clear();
            source->rxResampler.reset();
            source->rxResamplerR.reset();
            resetExternalKiwiDspState(*source);
            source->prebuffering = true;
        } else {
            m_kiwiSdrRxBuffer.clear();
            m_kiwiSdrRxPackets.clear();
            m_kiwiSdrOutputBuffer.clear();
            m_kiwiSdrRxResampler.reset();
            m_kiwiSdrRxResamplerR.reset();
            resetLegacyKiwiDspState();
        }
        flushRxDevice();
    }
    previous = frame;
    if (id.isEmpty()) {
        queueLegacyKiwiAudioData(frame.legacyStereo24());
    } else {
        queueKiwiAudioData(id, frame.legacyStereo24());
    }
}

void AudioEngine::feedAudioData(const QByteArray& pcm)
{
    retireInvalidPcmSources();
    if (m_mainPcmFrame && m_mainPcmFrame->current()) {
        return; // typed producer already owns the intended speaker route
    }
    if (pcm.size() >= 2 * static_cast<qsizetype>(sizeof(float))) {
        if (m_mainPcmResetPending || m_rxProducerRate.load() != DEFAULT_SAMPLE_RATE) {
            resetMainPcmState(DEFAULT_SAMPLE_RATE);
        }
        requestRxSinkRate();
    }
    captureAutomationAudio(QStringLiteral("raw"), QStringLiteral("flex"),
                           QString(), pcm, DEFAULT_SAMPLE_RATE, 2);
    processRxAudioData(pcm, true);
}

void AudioEngine::feedKiwiSdrAudioData(const QByteArray& pcm24kStereoFloat)
{
    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    retireInvalidPcmSources();
    if (m_legacyKiwiPcmFrame && m_legacyKiwiPcmFrame->current()) {
        return;
    }
    queueLegacyKiwiAudioData(pcm24kStereoFloat);
}

void AudioEngine::queueLegacyKiwiAudioData(const QByteArray& pcm24kStereoFloat)
{
    if (!m_kiwiSdrAudioEnabled.load(std::memory_order_relaxed)) {
        return;
    }
    m_lastAudioFeedTime.start();
    if (kiwiSdrAudioTransmitMuted()) {
        return;
    }

    constexpr qsizetype kFrameBytes =
        2 * static_cast<qsizetype>(sizeof(float));
    const qsizetype alignedBytes =
        (pcm24kStereoFloat.size() / kFrameBytes) * kFrameBytes;
    if (alignedBytes <= 0) {
        return;
    }

    const QByteArray alignedPcm =
        alignedBytes == pcm24kStereoFloat.size()
            ? pcm24kStereoFloat
            : pcm24kStereoFloat.left(alignedBytes);
    captureAutomationAudio(QStringLiteral("raw"), QStringLiteral("kiwi"),
                           QString(), alignedPcm, DEFAULT_SAMPLE_RATE, 2);

    if (m_nr2Enabled.load(std::memory_order_relaxed)) {
        std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
        m_kiwiSdrRxPackets.push_back(alignedPcm);
        retireInvalidPcmSources();
        trimRxSourceBuffers(audioBytesForMsAtRate(
            DEFAULT_SAMPLE_RATE, std::max(kKiwiSdrBufferCapMs,
                m_kiwiReceivePresentationDelayMs.load() + 100)), RxDspSource::KiwiSdr);
        updateRxBufferStats();
        return;
    }

    processRxAudioData(alignedPcm, false, RxAudioBuffer::KiwiSdr);
}

void AudioEngine::feedKiwiSdrAudioData(const QString& sourceId,
                                       const QByteArray& pcm24kStereoFloat)
{
    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    retireInvalidPcmSources();
    const ExternalRxAudioSourceState* source = externalKiwiSource(sourceId, false);
    if (source && source->pcmFrame && source->pcmFrame->current()) {
        return;
    }
    queueKiwiAudioData(sourceId, pcm24kStereoFloat);
}

void AudioEngine::queueKiwiAudioData(const QString& sourceId,
                                   const QByteArray& pcm24kStereoFloat)
{
    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    ExternalRxAudioSourceState* source = externalKiwiSource(sourceId, true);
    if (!source || !source->enabled) {
        return;
    }
    m_lastAudioFeedTime.start();
    if (source->muted) {
        return;
    }

    constexpr qsizetype kFrameBytes =
        2 * static_cast<qsizetype>(sizeof(float));
    const qsizetype alignedBytes =
        (pcm24kStereoFloat.size() / kFrameBytes) * kFrameBytes;
    if (alignedBytes <= 0) {
        return;
    }

    const QByteArray alignedPcm =
        alignedBytes == pcm24kStereoFloat.size()
            ? pcm24kStereoFloat
            : pcm24kStereoFloat.left(alignedBytes);
    captureAutomationAudio(QStringLiteral("raw"), QStringLiteral("kiwi"),
                           sourceId, alignedPcm, DEFAULT_SAMPLE_RATE, 2);

    // Bound the queue even while the sink is stopped. Keep headroom above
    // the presentation delay so the source can reach its prebuffer threshold.
    const int capMs = std::max(kKiwiSdrBufferCapMs,
                               source->presentationDelayMs > 0
                                   ? source->presentationDelayMs + 100
                                   : 0);
    const qsizetype capBytes =
        DEFAULT_SAMPLE_RATE * kFrameBytes * capMs / 1000;
    if (m_nr2Enabled.load(std::memory_order_relaxed)) {
        source->rxPackets.push_back(alignedPcm);
    } else {
        source->rxBuffer.append(alignedPcm);
    }
    retireInvalidPcmSources();
    trimRxSourceBuffers(capBytes, RxDspSource::KiwiSdr, source);
    updateRxBufferStats();
}

void AudioEngine::setKiwiSdrAudioEnabled(bool on)
{
    if (m_kiwiSdrAudioEnabled.exchange(on, std::memory_order_relaxed) == on) {
        return;
    }

    {
        std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
        m_kiwiSdrRxBuffer.clear();
        m_kiwiSdrRxPackets.clear();
        m_kiwiSdrOutputBuffer.clear();
        m_kiwiSdrNr2Output.clear();
        m_kiwiSdrRxResampler.reset();
        m_kiwiSdrRxResamplerR.reset();
        if (!on) {
            clearLegacyKiwiDspState();
        }
        m_kiwiSdrPrebuffering.store(on && !kiwiSdrAudioTransmitMuted(),
                                    std::memory_order_relaxed);
        updateSpeakerBudget();
        updateRxBufferStats();
    }
    if (on) {
        scheduleAllKiwiDspStateInitialization();
    }
}

void AudioEngine::setKiwiSdrAudioSourceEnabled(const QString& sourceId, bool on)
{
    {
        std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
        ExternalRxAudioSourceState* source = externalKiwiSource(sourceId, on);
        if (!source || source->enabled == on) {
            return;
        }

        source->enabled = on;
        qCDebug(lcKiwiSdrAudio).noquote()
            << "Audio source" << (on ? "enabled" : "disabled") << source->id;
        source->rxBuffer.clear();
        source->rxPackets.clear();
        source->outputBuffer.clear();
        source->nr2Output.clear();
        source->rxResampler.reset();
        source->rxResamplerR.reset();
        if (!on) {
            clearExternalKiwiDspState(*source);
        }
        source->prebuffering = on;
        // Entry snap: the mix-loop's downward snap only runs on ticks that
        // reach the mix path, which a lone prebuffering source never does —
        // without this, a source enabled mid-TX would enter the mix at its
        // stale full-gain gate and blip ~8 ms of audio during transmit. The
        // gate stays engaged through a pending post-unkey resume hold
        // ("Resume audio after TX delay"), so cover that window too.
        if (on && !source->keepAudioDuringTx
            && (kiwiSdrAudioTransmitMuted()
                || !source->txResumeDeadline.hasExpired())) {
            source->txGateGain = 0.0f;
        }
        updateSpeakerBudget();
        updateRxBufferStats();
    }
    if (on) {
        scheduleAllKiwiDspStateInitialization();
    }
}

void AudioEngine::setKiwiSdrAudioSourceGain(const QString& sourceId,
                                            float gainPercent)
{
    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    ExternalRxAudioSourceState* source = externalKiwiSource(sourceId, true);
    if (!source) {
        return;
    }

    source->gain = std::clamp(gainPercent, 0.0f, 100.0f) / 100.0f;
}

void AudioEngine::setKiwiSdrAudioSourceMuted(const QString& sourceId,
                                             bool muted)
{
    {
        std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
        ExternalRxAudioSourceState* source = externalKiwiSource(sourceId, true);
        if (!source || source->muted == muted) {
            return;
        }

        source->muted = muted;
        source->rxBuffer.clear();
        source->rxPackets.clear();
        source->outputBuffer.clear();
        source->nr2Output.clear();
        if (muted) {
            clearExternalKiwiDspState(*source);
        }
        source->prebuffering = !muted && source->enabled;
        // Entry snap — same reason as setKiwiSdrAudioSourceEnabled: a source
        // muted before key-down still has txGateGain at 1.0, and unmuting it
        // mid-TX (or during a pending resume hold) must not let it enter the
        // mix at full gain.
        if (!muted && !source->keepAudioDuringTx
            && (kiwiSdrAudioTransmitMuted()
                || !source->txResumeDeadline.hasExpired())) {
            source->txGateGain = 0.0f;
        }
        updateSpeakerBudget();
        updateRxBufferStats();
    }
    if (!muted) {
        scheduleAllKiwiDspStateInitialization();
    }
}

void AudioEngine::setKiwiSdrAudioTransmitMuted(bool muted)
{
    if (m_kiwiSdrAudioTransmitMuted.exchange(
            muted, std::memory_order_relaxed) == muted) {
        return;
    }

    // Presentation-only for managed Kiwi sources: their feed, jitter buffer,
    // and DSP state stay warm through TX, and the final mix ramps each
    // source's contribution to zero instead (unless keepAudioDuringTx). Only
    // the legacy single-stream path keeps the historical wipe-and-reprime,
    // since nothing gates its feed during TX.
    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    if (!muted) {
        // Unkey: sources configured for delayed resume hold their gate
        // closed for the Kiwi chain latency so playback rejoins on audio
        // received after the transmission ended.
        for (const auto& source : m_externalKiwiSources) {
            if (source && source->txResumeHoldMs > 0
                && !source->keepAudioDuringTx) {
                source->txResumeDeadline =
                    QDeadlineTimer(source->txResumeHoldMs);
            }
        }
    }
    m_kiwiSdrRxBuffer.clear();
    m_kiwiSdrRxPackets.clear();
    m_kiwiSdrOutputBuffer.clear();
    m_kiwiSdrNr2Output.clear();
    resetLegacyKiwiDspState();
    m_kiwiSdrPrebuffering.store(
        !muted && m_kiwiSdrAudioEnabled.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
    updateSpeakerBudget();
    updateRxBufferStats();
}

void AudioEngine::setKiwiSdrAudioSourceKeepDuringTx(const QString& sourceId,
                                                    bool keep)
{
    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    ExternalRxAudioSourceState* source = externalKiwiSource(sourceId, true);
    if (!source) {
        return;
    }

    source->keepAudioDuringTx = keep;
}

void AudioEngine::setKiwiSdrAudioSourceResumeHold(const QString& sourceId,
                                                  int holdMs)
{
    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    ExternalRxAudioSourceState* source = externalKiwiSource(sourceId, true);
    if (!source) {
        return;
    }

    source->txResumeHoldMs = std::max(holdMs, 0);
    if (source->txResumeHoldMs == 0) {
        // Hold disabled: disarm any deadline from the last unkey so the
        // gate reopens promptly instead of waiting out a stale hold
        // (default-constructed QDeadlineTimer is already expired).
        source->txResumeDeadline = QDeadlineTimer();
    }
}

void AudioEngine::setKiwiSdrAudioSourcePan(const QString& sourceId, int pan)
{
    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    ExternalRxAudioSourceState* source = externalKiwiSource(sourceId, true);
    if (!source) {
        return;
    }

    source->pan = qBound(0, pan, 100);
}

void AudioEngine::setKiwiSdrAudioSourceCwMode(const QString& sourceId, bool cw)
{
    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    ExternalRxAudioSourceState* source = externalKiwiSource(sourceId, true);
    if (!source || source->cwMode == cw) {
        return;
    }
    source->cwMode = cw;
    if (source->nnr) {
        source->nnr->setModel(Nnr::modelSlotFor(NnrSettings::model(), cw));
    }
}

bool AudioEngine::hasKiwiSdrAudioSource(const QString& sourceId) const
{
    const QString id = sourceId.trimmed();
    if (id.isEmpty()) {
        return false;
    }

    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->id == id) {
            return true;
        }
    }
    return false;
}

void AudioEngine::removeKiwiSdrAudioSource(const QString& sourceId)
{
    const QString id = sourceId.trimmed();
    if (id.isEmpty()) {
        return;
    }

    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    const auto it = std::remove_if(
        m_externalKiwiSources.begin(), m_externalKiwiSources.end(),
        [&id](const std::unique_ptr<ExternalRxAudioSourceState>& source) {
            return source && source->id == id;
        });
    if (it != m_externalKiwiSources.end()) {
        m_externalKiwiSources.erase(it, m_externalKiwiSources.end());
        // Removal can precede the timer's revoked-lease check. Once erased,
        // no retained lease remains to retire this source's submitted audio.
        flushRxDevice();
        qCDebug(lcKiwiSdrAudio).noquote() << "Audio source removed" << id;
        updateSpeakerBudget();
        updateRxBufferStats();
    }
}

void AudioEngine::resetRxChainStateForSourceSwitch()
{
    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);

    m_rxResampler.reset();
    m_rxResamplerR.reset();
    m_rxPackets.clear();
    m_kiwiSdrRxResampler.reset();
    m_kiwiSdrRxResamplerR.reset();
    m_rxChainScratch = RxChainScratch{};
    m_nr2Output.clear();
    m_kiwiSdrNr2Output.clear();
    for (const auto& source : m_externalKiwiSources) {
        if (!source) {
            continue;
        }
        source->rxBuffer.clear();
        source->rxPackets.clear();
        source->outputBuffer.clear();
        source->nr2Output.clear();
        source->rxResampler.reset();
        source->rxResamplerR.reset();
        resetExternalKiwiDspState(*source);
        source->prebuffering = externalKiwiSourceProcessing(*source);
    }

    if (m_clientEqRx) {
        m_clientEqRx->reset();
    }
    if (m_clientGateRx) {
        m_clientGateRx->reset();
    }
    if (m_clientCompRx) {
        m_clientCompRx->reset();
    }
    if (m_clientTubeRx) {
        m_clientTubeRx->reset();
    }
    if (m_clientPuduRx) {
        m_clientPuduRx->reset();
    }
    resetMainPcmDspHistory();
    resetLegacyKiwiDspState();
}

void AudioEngine::processRxAudioData(const QByteArray& pcm, bool emitTncTap,
                                     RxAudioBuffer targetBuffer)
{
    if (!m_audioDevice && !m_lineOutCaptureEnabled) return;
    m_lastAudioFeedTime.start();  // reset liveness watchdog (#1411)

    // Source callbacks queue stereo PCM at their declared producer rate. With NR2 enabled,
    // each receive source keeps whole packet-sized blocks until the timer
    // processes that source through its own NR2/output path. The speaker drain
    // mixes post-DSP output FIFOs at the sink.
    if (emitTncTap && m_tncRxTapEnabled.load(std::memory_order_relaxed)) {
        emitTncRxTapFromFloat32Stereo(pcm, m_rxProducerRate.load());
    }

    constexpr qsizetype kFrameBytes = 2 * static_cast<qsizetype>(sizeof(float));
    const qsizetype alignedBytes = (pcm.size() / kFrameBytes) * kFrameBytes;
    if (alignedBytes <= 0) {
        return;
    }

    const QByteArray alignedPcm =
        alignedBytes == pcm.size() ? pcm : pcm.left(alignedBytes);

    const int producerRate = targetBuffer == RxAudioBuffer::Main
        ? m_rxProducerRate.load() : DEFAULT_SAMPLE_RATE;
    const int capMs = targetBuffer == RxAudioBuffer::Main ? mainRxBufferCapMs()
        : std::max({m_rxBufferCapMs.load(), m_kiwiReceivePresentationDelayMs.load() + 100,
                    kKiwiSdrBufferCapMs});
    const qsizetype cap = audioBytesForMsAtRate(producerRate, capMs);
    if (targetBuffer == RxAudioBuffer::Main
        && m_nr2Enabled.load(std::memory_order_relaxed)) {
        std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
        m_rxPackets.push_back(alignedPcm);
        trimMainRxBuffers(cap);
        updateRxBufferStats();
        return;
    }

    QByteArray& target =
        targetBuffer == RxAudioBuffer::KiwiSdr ? m_kiwiSdrRxBuffer
                                               : m_rxBuffer;
    target.append(alignedPcm);
    if (targetBuffer == RxAudioBuffer::Main) {
        trimMainRxBuffers(cap);
    } else {
        retireInvalidPcmSources();
        trimRxSourceBuffers(cap, RxDspSource::KiwiSdr);
    }
    updateRxBufferStats();
}

void AudioEngine::trimMainRxBuffers(qsizetype targetRawBytes)
{
    retireInvalidPcmSources();
    trimRxSourceBuffers(targetRawBytes, RxDspSource::Main);
}

void AudioEngine::trimRxSourceBuffers(qsizetype targetRawBytes, RxDspSource source,
                                     ExternalRxAudioSourceState* externalSource)
{
    std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
    const bool mainSource = source == RxDspSource::Main;
    QByteArray& rawBuffer = externalSource ? externalSource->rxBuffer
        : mainSource ? m_rxBuffer : m_kiwiSdrRxBuffer;
    std::deque<QByteArray>& rawPackets = externalSource ? externalSource->rxPackets
        : mainSource ? m_rxPackets : m_kiwiSdrRxPackets;
    QByteArray& outputBuffer = externalSource ? externalSource->outputBuffer
        : mainSource ? m_rxOutputBuffer : m_kiwiSdrOutputBuffer;
    const int producerRate = mainSource ? m_rxProducerRate.load() : DEFAULT_SAMPLE_RATE;
    const int outputRate = std::max(1, m_rxOutputRate.load());
    targetRawBytes = alignedStereoFloatBytes(targetRawBytes);
    constexpr qsizetype kFrameBytes = 2 * static_cast<qsizetype>(sizeof(float));
    const auto outputRawBytes = [&]() {
        const qsizetype outputFrames = outputBuffer.size() / kFrameBytes;
        return (outputFrames * producerRate + outputRate - 1) / outputRate * kFrameBytes;
    };
    const auto excessBytes = [&]() {
        return alignedStereoFloatBytes(rawBuffer.size()) + queuedAudioBytes(rawPackets)
            + outputRawBytes() - targetRawBytes;
    };
    constexpr int kMaxTrimBlockMs = 20;
    const qsizetype maxBlockBytes = std::max(
        kFrameBytes, audioBytesForMsAtRate(producerRate, kMaxTrimBlockMs));
    // Covers the 6 ms quiet-point search and the 2 ms fade past the cut.
    constexpr int kRetainedTailMs = 10;
    const qsizetype retainedTailBytes = audioBytesForMsAtRate(producerRate, kRetainedTailMs);
    for (qsizetype excess = excessBytes(); excess > 0; excess = excessBytes()) {
        const bool usePacket = !rawPackets.empty();
        const qsizetype neededForCut = excess + retainedTailBytes - outputRawBytes();
        if (neededForCut > 0 && (usePacket || alignedStereoFloatBytes(rawBuffer.size()) > 0)) {
            // Advance DSP with only the excess and the tail needed for the cut.
            // The rest stays in its producer domain for presentation delay.
            QByteArray& oldest = usePacket ? rawPackets.front() : rawBuffer;
            const qsizetype bytes = std::min({maxBlockBytes, neededForCut,
                                             alignedStereoFloatBytes(oldest.size())});
            const QByteArray pcm = oldest.left(bytes);
            oldest.remove(0, bytes);
            if (usePacket && oldest.isEmpty()) {
                rawPackets.pop_front();
            }
            processMixedRxAudioData(pcm, source, externalSource);
        } else if (!outputBuffer.isEmpty()) {
            const qsizetype outputFrames =
                (excess / kFrameBytes * outputRate + producerRate - 1) / producerRate;
            dropAudioBufferFront(outputBuffer, outputFrames * kFrameBytes, outputRate);
        } else {
            break;
        }
    }
}

void AudioEngine::processMixedRxAudioData(const QByteArray& pcm,
                                          RxDspSource source,
                                          ExternalRxAudioSourceState* externalSource)
{
    if (!m_audioDevice && !m_lineOutCaptureEnabled) return;

    const auto sourcePan = [this, externalSource]() {
        return externalSource ? externalSource->pan : m_rxPan.load();
    };
    // Virtual Kiwi profiles have their own client-side pan. Flex and the
    // legacy Kiwi stream keep the stereo orientation already present in their
    // input; m_rxPan mirrors a Flex radio control and must not retarget Kiwi.
    const bool applyKiwiOutputPan = externalSource != nullptr;

    // While the transmit gate is silencing this source at the final mix,
    // processing still runs (to keep DSP state warm through TX) but the
    // presentation-side telemetry — RX level meter, scopes, EQ FFT tap,
    // receive-presentation post-DSP feed — must stay quiet, or the meters
    // bounce with audio the operator cannot hear. Mirrors the mix gate's
    // closed condition exactly, including the post-unkey resume hold.
    const bool txPresentationGated = externalSource
        && !externalSource->keepAudioDuringTx
        && (kiwiSdrAudioTransmitMuted()
            || !externalSource->txResumeDeadline.hasExpired());

    // TX-time RX-chain bypass (#367/#1505), decided once per packet: non-Kiwi
    // sources bypass the client RX DSP during TX so stateful stages don't
    // adapt to TX silence; managed Kiwi sources are exempt because their
    // input stays live off-air signal through TX. One read of the atomic
    // also keeps every stage in this call on the same side of a mid-packet
    // interlock flip.
    const bool bypassRxChainForTx = m_radioTransmitting && !externalSource;

    // Pre-DSP receive-presentation feed: nothing below has touched `pcm` yet,
    // so this is the one place every source's audio exists without client DSP.
    // It carries the same sink-or-Line-Out-capture and transmit-gate conditions
    // as the post-DSP emit in writeAudio(), so both feeds go quiet together.
    // It does NOT wait on an enabled NR processor that is still preparing (the
    // early returns below) — nothing in this block depends on one.
    //
    // Channels is 2 because every caller hands this function whole interleaved
    // stereo frames at the producer rate; see the drain loops in
    // drainRxAudio() and the frame alignment in the feed paths.
    if (((m_audioDevice && m_audioDevice->isOpen()) || m_lineOutCaptureEnabled)
        && !txPresentationGated) {
        emit receivePresentationPreDspAudioReady(
            source == RxDspSource::KiwiSdr ? QStringLiteral("kiwi")
                                           : QStringLiteral("flex"),
            externalSource ? externalSource->id : QString(),
            pcm,
            source == RxDspSource::Main ? m_rxProducerRate.load()
                                        : DEFAULT_SAMPLE_RATE,
            2);
    }

    bool recordingFed = source != RxDspSource::Main || externalSource
        || !mainPcmSourceOwnsDisplay()
        || m_recordingFeedHeld.load(std::memory_order_acquire);
    const auto feedRecording = [this, &recordingFed](const QByteArray& data) {
        if (recordingFed) {
            return;
        }
        recordingFed = true;
        // A filter still filling its block (NNR) hands back an empty block:
        // nothing to record, and no raw audio in its place.
        const qsizetype sampleCount = data.size() / static_cast<qsizetype>(sizeof(float));
        if (sampleCount <= 0) {
            return;
        }
        QVector<float> samples(sampleCount);
        std::memcpy(samples.data(), data.constData(),
                    static_cast<std::size_t>(sampleCount) * sizeof(float));
        if (const auto frame = m_recordingProducer.produce(std::move(samples))) {
            emit rxRecordingPcmReady(*frame);
        }
    };
    const auto recordUnprocessed = qScopeGuard([&] { feedRecording(pcm); });

    // feedAudioData() handles all remote_audio_rx paths: SSB/CW/digital on any
    // pan, and the zero-filled frames the radio sends for muted slices
    // (audio_mute=1 zeroes the payload; it does NOT suppress packets).
    // The caller supplies exactly one producer-rate stereo source stream:
    // Flex audio, the legacy Kiwi stream, or one virtual Kiwi antenna stream.
    // Stateful NR/output resamplers must never see alternating Flex/Kiwi or
    // different Kiwi endpoints on the same DSP state.
    RxClientEffects* auxiliaryEffects = externalSource
        ? externalSource->clientEffects.get()
        : (source == RxDspSource::KiwiSdr ? m_legacyKiwiClientEffects.get() : nullptr);
    if (auxiliaryEffects) {
        auxiliaryEffects->syncParametersFrom(*m_clientEqRx, *m_clientGateRx,
            *m_clientCompRx, *m_clientTubeRx, *m_clientPuduRx);
    }
    auto writeAudio = [this, source, externalSource, sourcePan, auxiliaryEffects,
                       txPresentationGated, bypassRxChainForTx, &feedRecording](
                          const QByteArray& data,
                          bool applyOutputPan = false) {
        if ((!m_audioDevice || !m_audioDevice->isOpen()) && !m_lineOutCaptureEnabled) return;
        ClientEq* eq = auxiliaryEffects ? &auxiliaryEffects->eq() : m_clientEqRx.get();
        ClientGate* gate = auxiliaryEffects ? &auxiliaryEffects->gate() : m_clientGateRx.get();
        ClientComp* comp = auxiliaryEffects ? &auxiliaryEffects->comp() : m_clientCompRx.get();
        ClientTube* tube = auxiliaryEffects ? &auxiliaryEffects->tube() : m_clientTubeRx.get();
        ClientPudu* pudu = auxiliaryEffects ? &auxiliaryEffects->pudu() : m_clientPuduRx.get();


        // The RX chain, in the operator's stored order. Runs at the source's producer
        // rate after NR, before device-rate conversion and soft boost; skipped when
        // disabled or during TX, except managed Kiwi sources (live during TX). The walk
        // lives in runRxChain() so tests can drive real PCM through real modules. Read
        // the packed order from the atomic, not rxChainStages() (allocates; audio
        // thread). There is no RX de-esser.
        RxChainModules chainModules;
        chainModules.eq = eq;
        chainModules.gate = gate;
        chainModules.comp = comp;
        chainModules.tube = tube;
        chainModules.pudu = pudu;

        // One set of scratch buffers for every source, as before this change:
        // writeAudio runs on the audio thread and each call finishes before
        // the next begins, so a Kiwi block and a main block never share one.
        const QByteArray* postEqSource = nullptr;
        const QByteArray* stageSource = runRxChain(
            m_rxChainPacked.load(std::memory_order_acquire), data, chainModules,
            m_rxChainScratch, bypassRxChainForTx, &postEqSource);
        feedRecording(*stageSource);

        // Tap post-EQ audio into the ring buffer for the editor's FFT
        // analyzer. Runs whether EQ is active or bypassed — the tap shows the
        // signal actually heading to the sink at native 24 kHz — and follows
        // EQ wherever the operator has put it, so it keeps meaning "after the
        // EQ" rather than "after the second stage".
        const int tapFrames =
            postEqSource->size() / (2 * static_cast<int>(sizeof(float)));
        if (tapFrames > 0 && !txPresentationGated
            && (!auxiliaryEffects || !mainPcmSourceOwnsDisplay())) {
            tapClientEqRxStereo(
                reinterpret_cast<const float*>(postEqSource->constData()),
                tapFrames);
        }

        if (auxiliaryEffects && !txPresentationGated && !bypassRxChainForTx
            && !data.isEmpty()) {
            updateAuxiliaryClientEffectMeters(*auxiliaryEffects);
        }

        const int scopeSampleRate = m_rxOutputRate.load();
        const QByteArray& resampled =
            (m_rxOutputRate.load() != (source == RxDspSource::Main
                    ? m_rxProducerRate.load() : DEFAULT_SAMPLE_RATE))
                ? resampleStereo(*stageSource, source, externalSource)
                : *stageSource;
        const QByteArray* output = &resampled;
        QByteArray boosted;
        if (m_rxBoost.load()) {
            // Soft-knee boost — increases perceived loudness without hard clipping.
            // Uses tanh compression: loud signals are gently limited while quiet
            // signals get ~2x gain.  tanh(2*x) ≈ 2*x for small x, ≈ 1.0 for large x.
            boosted.resize(resampled.size());
            const auto* src = reinterpret_cast<const float*>(resampled.constData());
            auto* dst = reinterpret_cast<float*>(boosted.data());
            const int nSamples = resampled.size() / static_cast<int>(sizeof(float));
            for (int i = 0; i < nSamples; ++i) {
                dst[i] = std::tanh(src[i] * 2.0f);
            }
            output = &boosted;
        }
        QByteArray trimmed;
        const float trimDb = m_rxOutputTrimDb.load();
        if (std::fabs(trimDb) > 0.01f) {
            const float gain = std::pow(10.0f, trimDb / 20.0f);
            trimmed.resize(output->size());
            const auto* src = reinterpret_cast<const float*>(output->constData());
            auto* dst = reinterpret_cast<float*>(trimmed.data());
            const int nSamples = output->size() / static_cast<int>(sizeof(float));
            for (int i = 0; i < nSamples; ++i) dst[i] = src[i] * gain;
            output = &trimmed;
        }
        QByteArray panned;
        if (applyOutputPan && sourcePan() != 50) {
            panned = *output;
            applyRxPanInPlace(
                reinterpret_cast<float*>(panned.data()),
                panned.size() / (2 * static_cast<int>(sizeof(float))),
                sourcePan());
            output = &panned;
        }
        QByteArray& outputBuffer = externalSource
            ? externalSource->outputBuffer
            : (source == RxDspSource::KiwiSdr ? m_kiwiSdrOutputBuffer
                                               : m_rxOutputBuffer);
        captureAutomationAudio(
            QStringLiteral("post"),
            source == RxDspSource::KiwiSdr ? QStringLiteral("kiwi")
                                           : QStringLiteral("flex"),
            externalSource ? externalSource->id : QString(),
            *output, scopeSampleRate, 2);
        if (!txPresentationGated) {
            // Same literal the captureAutomationAudio() call just above passes
            // for this same buffer — this path always produces interleaved
            // stereo. A mono RX source changes both, together.
            emit receivePresentationPostDspAudioReady(
                source == RxDspSource::KiwiSdr ? QStringLiteral("kiwi")
                                               : QStringLiteral("flex"),
                externalSource ? externalSource->id : QString(),
                *output, scopeSampleRate, 2);
        }
        outputBuffer.append(*output);
        if (!txPresentationGated) {
            emitScopeFromFloat32Stereo(*output, scopeSampleRate, false);
            emitRxPostChainScopeFromFloat32Stereo(*output, scopeSampleRate);
        }
        updateRxBufferStats();
    };
    const auto writeAudioAndLevel = [this, applyKiwiOutputPan,
                                     txPresentationGated, &writeAudio](
                                        const QByteArray& data) {
        writeAudio(data, applyKiwiOutputPan);
        if (!txPresentationGated) {
            emit levelChanged(computeRMS(data));
        }
    };

    // NR gain reading: post-NR / pre-NR block RMS, main RX path only (Kiwi and
    // external sources run their own filter instances). A block too quiet to divide
    // by reports the previous gain. Overlap-add methods (NR2) emit delayed audio, so
    // the meter twitches for a block or two on onsets; accepted for a meter.
    const bool publishNrGain = (source == RxDspSource::Main) && !externalSource;
    // Computed on first use, not up front: the idle path below never reads it,
    // and for an operator running no NR at all that was a full-buffer RMS pass
    // on the audio thread for every block, thrown away.
    float preNrRms = -1.0f;
    const auto writeNrAudioAndLevel = [this, publishNrGain, &preNrRms, &pcm,
                                       &writeAudioAndLevel](
                                          const QByteArray& processed) {
        if (publishNrGain) {
            if (preNrRms < 0.0f) preNrRms = computeRMS(pcm);
            if (preNrRms > 1.0e-6f) {
                const float gain =
                    std::clamp(computeRMS(processed) / preNrRms, 0.0f, 1.0f);
                m_nrGain.store(gain, std::memory_order_relaxed);
            }
            m_nrGainActive.store(true, std::memory_order_relaxed);
            publishNrGainIfChanged(
                m_nrGain.load(std::memory_order_relaxed), true);
        }
        writeAudioAndLevel(processed);
    };
    // The chain is running dry: no method engaged, or bypassed for TX. Say so
    // rather than publishing a gain of 1.0, which a strip cannot tell apart
    // from a method that is passing everything through.
    const auto writeAudioNrIdle = [this, publishNrGain, &writeAudioAndLevel](
                                      const QByteArray& data) {
        if (publishNrGain) {
            m_nrGainActive.store(false, std::memory_order_relaxed);
            publishNrGainIfChanged(1.0f, false);
        }
        writeAudioAndLevel(data);
    };

    // Bypass client-side DSP during TX (#367, #1505). NR2/RN2/BNR adapt
    // their internal state to silence during TX, causing distorted audio
    // after returning to RX. Use m_radioTransmitting (raw interlock state)
    // so bypass kicks in even when an external app triggers PTT.
    // Managed Kiwi sources are exempt: their input keeps being live off-air
    // signal during TX (the network feed is never TX-gated), so bypassing
    // would cause the very stale-state artifact the bypass exists to prevent.
    // DSP mutex: prevents use-after-free if enable/disable runs concurrently (#502)
    {
        std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
        if (bypassRxChainForTx) {
            writeAudioNrIdle(pcm);
        } else if (m_rn2Enabled) {
            RNNoiseFilter* rn2 = rn2ForSource(source, externalSource);
            if (!rn2 || !rn2->isValid()) {
                return; // enabled processor is still preparing or failed
            }
            QByteArray processed;
            if (source == RxDspSource::Main && m_rxProducerRate.load() == 48000) {
                rn2->process48kStereo(pcm, processed);
            } else {
                processed = rn2->process(pcm);
            }
            writeNrAudioAndLevel(processed);
        } else if (m_nr2Enabled) {
            if (!(externalSource ? externalSource->nr2.get()
                  : (source == RxDspSource::KiwiSdr ? m_kiwiSdrNr2.get() : m_nr2.get()))) {
                return;
            }
            processNr2(pcm, source, externalSource);
            const QByteArray& nr2Output = externalSource
                ? externalSource->nr2Output
                : (source == RxDspSource::KiwiSdr ? m_kiwiSdrNr2Output
                                                   : m_nr2Output);
            writeNrAudioAndLevel(nr2Output);

#ifdef HAVE_SPECBLEACH
        } else if (m_nr4Enabled) {
            SpecbleachFilter* nr4 = nr4ForSource(source, externalSource);
            if (!nr4 || !nr4->isValid()) {
                return; // enabled processor is still preparing or failed
            }
            QByteArray processed = nr4->process(pcm);
            writeNrAudioAndLevel(processed);
#endif
#ifdef HAVE_DFNR
        } else if (m_dfnrEnabled) {
            DeepFilterFilter* dfnr = dfnrForSource(source, externalSource);
            if (!dfnr || !dfnr->isValid()) {
                return; // enabled processor is still preparing or failed
            }
            QByteArray processed = dfnr->process(pcm);
            writeNrAudioAndLevel(processed);
#endif
        } else if (m_nnrEnabled) {
            NnrFilter* nnr = nnrForSource(source, externalSource);
            if (!nnr || !nnr->isValid()) {
                return; // enabled processor is still preparing or failed
            }
            QByteArray processed = nnr->process(pcm);
            // process() applies a pending model switch on this thread, so republish the slot
            // here for nnrModel() and nnrAppliedSlot() to converge. Main RX only. Convergence
            // needs RX audio flowing; nothing is emitted, so a UI must re-read them.
            if (!externalSource && source != RxDspSource::KiwiSdr) {
                m_nnrAppliedSlot.store(nnr->modelSlot(), std::memory_order_relaxed);
            }
            writeNrAudioAndLevel(processed);
#ifdef HAVE_NVIDIA_AFX
        } else if (m_nvAfxEnabled) {
            NvidiaAfxFilter* nvAfx = nvAfxForSource(source, externalSource);
            if (!nvAfx || !nvAfx->isValid()) {
                return; // enabled processor is still preparing or failed
            }
            QByteArray processed = nvAfx->process(pcm);
            writeNrAudioAndLevel(processed);
#endif
#ifdef __APPLE__
        } else if (m_mnrEnabled) {
            MacNRFilter* mnr = mnrForSource(source, externalSource);
            if (!mnr || !mnr->isValid()) {
                return; // enabled processor is still preparing or failed
            }
            QByteArray processed = mnr->process(pcm);
            writeNrAudioAndLevel(processed);
#endif
        } else {
            writeAudioNrIdle(pcm);
        }
    }
}

void AudioEngine::updateAuxiliaryClientEffectMeters(RxClientEffects& source)
{
    // The main source owns the RX display whenever its typed stream is live.
    // With auxiliary-only playback, retain the existing last-presented-source
    // meter behavior without redirecting UI parameter writes to a DSP replica.
    if (mainPcmSourceOwnsDisplay()) {
        return;
    }
    m_clientGateRx->copyMeteringFrom(source.gate());
    m_clientCompRx->copyMeteringFrom(source.comp());
    m_clientTubeRx->copyMeteringFrom(source.tube());
    m_clientPuduRx->copyMeteringFrom(source.pudu());
}

namespace {

// Key builders kept local — settings namespace lives inside AudioEngine.cpp
// so the applet never reaches past these functions to form keys directly.
QString ceqKey(const char* pathTag, const char* leaf)
{
    return QStringLiteral("ClientEq%1%2").arg(pathTag, leaf);
}

QString ceqBandKey(const char* pathTag, int band, const char* leaf)
{
    return QStringLiteral("ClientEq%1_Band%2_%3")
        .arg(pathTag).arg(band).arg(leaf);
}

void loadOne(ClientEq& eq, const char* tag)
{
    auto& s = AppSettings::instance();
    const bool enabled = s.value(ceqKey(tag, "Enabled"), "False").toString() == "True";
    const int savedCount = std::clamp(
        s.value(ceqKey(tag, "BandCount"), "0").toString().toInt(),
        0, ClientEq::kMaxBands);
    const float masterGain = std::clamp(
        s.value(ceqKey(tag, "MasterGain"), "1.0").toString().toFloat(),
        0.0f, 4.0f);
    const int familyIdx = std::clamp(
        s.value(ceqKey(tag, "FilterFamily"), "0").toString().toInt(), 0, 3);
    eq.setEnabled(enabled);
    eq.setMasterGain(masterGain);
    eq.setFilterFamily(static_cast<ClientEq::FilterFamily>(familyIdx));

    // Fixed 8-slot layout.  If the user's saved state has fewer bands,
    // we keep their saved ones in slots [0, savedCount) and pad the
    // remaining slots with the default Logic-Pro-style templates, all
    // disabled.  Existing users migrate in place — their configured
    // bands survive, they just gain a few untouched defaults next to them.
    const int activeCount = ClientEq::kDefaultBandCount;
    eq.setActiveBandCount(activeCount);

    for (int i = 0; i < activeCount; ++i) {
        ClientEq::BandParams p;
        if (i < savedCount) {
            p.freqHz  = s.value(ceqBandKey(tag, i, "Freq"), "1000").toString().toFloat();
            p.gainDb  = s.value(ceqBandKey(tag, i, "Gain"), "0").toString().toFloat();
            p.q       = s.value(ceqBandKey(tag, i, "Q"),    "0.707").toString().toFloat();
            p.type    = static_cast<ClientEq::FilterType>(
                s.value(ceqBandKey(tag, i, "Type"), "0").toString().toInt());
            p.enabled = s.value(ceqBandKey(tag, i, "BandEn"), "True").toString() == "True";
            p.slopeDbPerOct = std::clamp(
                s.value(ceqBandKey(tag, i, "Slope"), "12").toString().toInt(),
                12, 48);
        } else {
            p = ClientEq::defaultBand(i);  // disabled by default
        }
        eq.setBand(i, p);
    }
}

void saveOne(const ClientEq& eq, const char* tag)
{
    auto& s = AppSettings::instance();
    s.setValue(ceqKey(tag, "Enabled"),
               eq.isEnabled() ? "True" : "False");
    s.setValue(ceqKey(tag, "MasterGain"),
               QString::number(eq.masterGain(), 'f', 3));
    s.setValue(ceqKey(tag, "FilterFamily"),
               QString::number(static_cast<int>(eq.filterFamily())));
    const int count = eq.activeBandCount();
    s.setValue(ceqKey(tag, "BandCount"), QString::number(count));
    for (int i = 0; i < count; ++i) {
        const ClientEq::BandParams p = eq.band(i);
        s.setValue(ceqBandKey(tag, i, "Freq"),
                   QString::number(p.freqHz, 'f', 2));
        s.setValue(ceqBandKey(tag, i, "Gain"),
                   QString::number(p.gainDb, 'f', 2));
        s.setValue(ceqBandKey(tag, i, "Q"),
                   QString::number(p.q, 'f', 3));
        s.setValue(ceqBandKey(tag, i, "Type"),
                   QString::number(static_cast<int>(p.type)));
        s.setValue(ceqBandKey(tag, i, "BandEn"),
                   p.enabled ? "True" : "False");
        s.setValue(ceqBandKey(tag, i, "Slope"),
                   QString::number(p.slopeDbPerOct));
    }
}

} // namespace

void AudioEngine::loadClientEqSettings()
{
    if (!m_clientEqRx || !m_clientEqTx) return;
    loadOne(*m_clientEqRx, "Rx");
    loadOne(*m_clientEqTx, "Tx");
}

void AudioEngine::saveClientEqSettings() const
{
    if (!m_clientEqRx || !m_clientEqTx) return;
    saveOne(*m_clientEqRx, "Rx");
    saveOne(*m_clientEqTx, "Tx");
    AppSettings::instance().save();
}

void AudioEngine::tapClientEqRxStereo(const float* stereoInterleaved, int frames)
{
    if (frames <= 0) return;
    // Audio-thread writer: skip silently if UI thread holds the lock —
    // dropping a block of tap samples just produces a one-frame stutter
    // on the FFT display, never an audio glitch.
    std::unique_lock<std::mutex> lk(m_clientEqTapMutex, std::try_to_lock);
    if (!lk.owns_lock()) return;
    int w = m_clientEqTapRxWrite;
    for (int i = 0; i < frames; ++i) {
        const float mono = 0.5f * (stereoInterleaved[i * 2]
                                 + stereoInterleaved[i * 2 + 1]);
        m_clientEqTapRx[w] = mono;
        w = (w + 1) & (kClientEqTapSize - 1);
    }
    m_clientEqTapRxWrite = w;
}

void AudioEngine::tapClientEqTxFloat32(const float* f32, int samples, int channels)
{
    if (samples <= 0 || channels < 1 || channels > 2) return;
    std::unique_lock<std::mutex> lk(m_clientEqTapMutex, std::try_to_lock);
    if (!lk.owns_lock()) return;
    int w = m_clientEqTapTxWrite;
    const int frames = samples / channels;
    for (int i = 0; i < frames; ++i) {
        float mono;
        if (channels == 2) {
            mono = 0.5f * (f32[i * 2] + f32[i * 2 + 1]);
        } else {
            mono = f32[i];
        }
        m_clientEqTapTx[w] = mono;
        w = (w + 1) & (kClientEqTapSize - 1);
    }
    m_clientEqTapTxWrite = w;
}

bool AudioEngine::copyRecentClientEqRxSamples(float* out, int count) const
{
    if (!out || count <= 0 || count > kClientEqTapSize) return false;
    std::lock_guard<std::mutex> lk(m_clientEqTapMutex);
    int w = m_clientEqTapRxWrite;
    for (int i = 0; i < count; ++i) {
        // Fill newest-last: out[count-1] is the most recent sample.
        const int idx = (w - count + i + kClientEqTapSize) & (kClientEqTapSize - 1);
        out[i] = m_clientEqTapRx[idx];
    }
    return true;
}

bool AudioEngine::copyRecentClientEqTxSamples(float* out, int count) const
{
    if (!out || count <= 0 || count > kClientEqTapSize) return false;
    std::lock_guard<std::mutex> lk(m_clientEqTapMutex);
    int w = m_clientEqTapTxWrite;
    for (int i = 0; i < count; ++i) {
        const int idx = (w - count + i + kClientEqTapSize) & (kClientEqTapSize - 1);
        out[i] = m_clientEqTapTx[idx];
    }
    return true;
}

void AudioEngine::applyClientCompRxFloat32(QByteArray& float32)
{
    if (!m_clientCompRx || !m_clientCompRx->isEnabled()) return;
    if (float32.isEmpty()) return;
    const int samples = float32.size() / static_cast<int>(sizeof(float));
    if ((samples & 1) != 0) return;
    const int frames = samples / 2;
    m_clientCompRx->process(reinterpret_cast<float*>(float32.data()),
                            frames, 2);
}

void AudioEngine::applyClientGateRxFloat32(QByteArray& float32)
{
    if (!m_clientGateRx || !m_clientGateRx->isEnabled()) return;
    if (float32.isEmpty()) return;
    const int samples = float32.size() / static_cast<int>(sizeof(float));
    if ((samples & 1) != 0) return;
    const int frames = samples / 2;  // RX path is always stereo
    m_clientGateRx->process(reinterpret_cast<float*>(float32.data()),
                            frames, 2);
}

void AudioEngine::applyClientTubeRxFloat32(QByteArray& float32)
{
    if (!m_clientTubeRx || !m_clientTubeRx->isEnabled()) return;
    if (float32.isEmpty()) return;
    const int samples = float32.size() / static_cast<int>(sizeof(float));
    if ((samples & 1) != 0) return;
    const int frames = samples / 2;
    m_clientTubeRx->process(reinterpret_cast<float*>(float32.data()),
                            frames, 2);
}

void AudioEngine::applyClientPuduRxFloat32(QByteArray& float32)
{
    if (!m_clientPuduRx || !m_clientPuduRx->isEnabled()) return;
    if (float32.isEmpty()) return;
    const int samples = float32.size() / static_cast<int>(sizeof(float));
    if ((samples & 1) != 0) return;
    const int frames = samples / 2;
    m_clientPuduRx->process(reinterpret_cast<float*>(float32.data()),
                            frames, 2);
}


namespace {

// A list that does not fit is a programming error: it asserts in debug and
// warns in release, and the audio thread gets the stages that did fit.
uint64_t packChain(const QVector<AudioEngine::TxChainStage>& stages)
{
    uint64_t packed = 0;
    const bool fits = TxChainLayout::pack(stages, packed);
    if (!fits) {
        qCWarning(lcAudio) << "AudioEngine: TX chain of" << stages.size()
                           << "stages does not fit" << AudioEngine::kMaxTxChainStages
                           << "packed slots; stages were dropped";
    }
    Q_ASSERT_X(fits, "packChain", "TX chain does not fit the packed order");
    return packed;
}

QVector<AudioEngine::TxChainStage> unpackChain(uint64_t v)
{
    return TxChainLayout::unpack<QVector<AudioEngine::TxChainStage>>(v);
}

// Map persisted stage names (human-readable in the XML settings) to
// the enum and back.  Keeping names textual means a settings file can
// be inspected and edited without decoding byte values.
QString stageName(AudioEngine::TxChainStage s)
{
    switch (s) {
        case AudioEngine::TxChainStage::Gate:   return "Gate";
        case AudioEngine::TxChainStage::Eq:     return "Eq";
        case AudioEngine::TxChainStage::DeEss:  return "DeEss";
        case AudioEngine::TxChainStage::Comp:   return "Comp";
        case AudioEngine::TxChainStage::Tube:   return "Tube";
        case AudioEngine::TxChainStage::Enh:    return "Enh";
        case AudioEngine::TxChainStage::Reverb: return "Reverb";
        case AudioEngine::TxChainStage::Cfc:    return "Cfc";
        case AudioEngine::TxChainStage::Multiband: return "Multiband";
        case AudioEngine::TxChainStage::None:   return "";
    }
    return "";
}

// Retired stage names ("Gate", "DeEss") parse as None, as AetherRX's retired
// name does; withoutRetiredTxStages() is the backstop for enum callers.
AudioEngine::TxChainStage stageFromName(const QString& name)
{
    if (name == "Eq")     return AudioEngine::TxChainStage::Eq;
    if (name == "Comp")   return AudioEngine::TxChainStage::Comp;
    if (name == "Tube")   return AudioEngine::TxChainStage::Tube;
    if (name == "Enh")    return AudioEngine::TxChainStage::Enh;
    if (name == "Reverb") return AudioEngine::TxChainStage::Reverb;
    if (name == "Cfc")    return AudioEngine::TxChainStage::Cfc;
    if (name == "Multiband") return AudioEngine::TxChainStage::Multiband;
    return AudioEngine::TxChainStage::None;
}

// Canonical default order for a fresh install — stages appear in the
// order they'll typically be wanted in the signal chain. Every chain gains
// the stages of this list it lacks, so a stage added here that does not fit
// a packed slot fails to compile rather than being dropped at run time.
// Tube leads: it is the mic preamp, and RN2 (which replaced the gate) runs
// ahead of the whole chain, so the tube colors denoised audio.
constexpr AudioEngine::TxChainStage kCanonicalTxChain[] = {
    AudioEngine::TxChainStage::Tube,
    AudioEngine::TxChainStage::Eq,
    AudioEngine::TxChainStage::Multiband,  // broad and slow, ahead of the CFC's fine detail
    AudioEngine::TxChainStage::Cfc,   // ahead of Comp, as WDSP's xtxa() runs CFC before COMP
    AudioEngine::TxChainStage::Comp,
    AudioEngine::TxChainStage::Enh,
    AudioEngine::TxChainStage::Reverb,
};
static_assert(std::size(kCanonicalTxChain) <= TxChainLayout::kSlots,
              "the canonical TX chain must fit the packed order");
static_assert(std::ranges::all_of(kCanonicalTxChain, [](AudioEngine::TxChainStage s) {
                  const auto v = static_cast<unsigned>(s);
                  return v >= 1 && v <= TxChainLayout::kMaxStageValue;
              }),
              "every canonical TX chain stage must fit one packed slot");

// The stages AetherTX no longer has, dropped from any saved or preset order.
QVector<AudioEngine::TxChainStage> withoutRetiredTxStages(
    const QVector<AudioEngine::TxChainStage>& stages)
{
    return TxChainLayout::withoutRetired(
        TxChainLayout::withoutRetired(stages, AudioEngine::TxChainStage::Gate),
        AudioEngine::TxChainStage::DeEss);
}

QVector<AudioEngine::TxChainStage> defaultChain()
{
    return {std::begin(kCanonicalTxChain), std::end(kCanonicalTxChain)};
}

// An order from settings or a preset, completed with the stages it lacks. The
// first five follow the rest, as they always have; Multiband and the CFC go to
// their place behind the EQ, wherever the operator has that.
QVector<AudioEngine::TxChainStage> withEveryTxStage(
    const QVector<AudioEngine::TxChainStage>& stages)
{
    using Stage = AudioEngine::TxChainStage;
    static const QVector<Stage> kFirstFive{Stage::Tube, Stage::Eq, Stage::Comp, Stage::Enh,
                                           Stage::Reverb};
    const QVector<Stage> order = TxChainLayout::withMissingAppended(
        withoutRetiredTxStages(TxChainLayout::withoutDuplicates(stages)), kFirstFive);
    return TxChainLayout::withInsertedAfter(
        TxChainLayout::withInsertedAfter(order, Stage::Multiband, Stage::Eq),
        Stage::Cfc, Stage::Multiband);
}

bool isRetiredTxStageName(const QString& name)
{
    return name == QLatin1String("Gate") || name == QLatin1String("DeEss");
}

// ── RX chain helpers — parallel to the TX functions above ───────────────

uint64_t packRxChain(const QVector<AudioEngine::RxChainStage>& stages)
{
    uint64_t v = 0;
    const int n = std::min(static_cast<int>(stages.size()),
                           AudioEngine::kMaxRxChainStages);
    for (int i = 0; i < n; ++i) {
        v |= static_cast<uint64_t>(static_cast<uint8_t>(stages[i])) << (i * 8);
    }
    return v;
}

QVector<AudioEngine::RxChainStage> unpackRxChain(uint64_t v)
{
    QVector<AudioEngine::RxChainStage> out;
    out.reserve(AudioEngine::kMaxRxChainStages);
    for (int i = 0; i < AudioEngine::kMaxRxChainStages; ++i) {
        const auto s = static_cast<AudioEngine::RxChainStage>((v >> (i * 8)) & 0xFF);
        if (s == AudioEngine::RxChainStage::None) break;
        out.append(s);
    }
    return out;
}

QString rxStageName(AudioEngine::RxChainStage s)
{
    switch (s) {
        case AudioEngine::RxChainStage::Eq:    return "Eq";
        case AudioEngine::RxChainStage::Gate:  return "Gate";
        case AudioEngine::RxChainStage::Comp:  return "Comp";
        case AudioEngine::RxChainStage::Tube:  return "Tube";
        case AudioEngine::RxChainStage::Pudu:  return "Pudu";
        case AudioEngine::RxChainStage::None:  return "";
    }
    return "";
}

// Stage names this build no longer has, but wrote itself in an earlier one.
// Distinct from an unrecognised name: these are dropped from a stored chain
// and the rest of the operator's order is kept.
bool isRetiredRxStageName(const QString& name)
{
    return name.compare(QLatin1String("DeEss"), Qt::CaseInsensitive) == 0;
}

AudioEngine::RxChainStage rxStageFromName(const QString& name)
{
    if (name == "Eq")    return AudioEngine::RxChainStage::Eq;
    if (name == "Gate")  return AudioEngine::RxChainStage::Gate;
    if (name == "Comp")  return AudioEngine::RxChainStage::Comp;
    if (name == "Tube")  return AudioEngine::RxChainStage::Tube;
    if (name == "Pudu")  return AudioEngine::RxChainStage::Pudu;
    return AudioEngine::RxChainStage::None;
}

// Canonical RX chain order (#2425):
//   [RADIO]→[ADSP]→[AGC-T]→[EQ]→[AGC-C]→[DESS]→[TUBE]→[EVO]→[SPEAK]
// RADIO / ADSP / SPEAK are status/launcher tiles handled by the chain
// widget; the audio path only sees the six user-controllable stages
// between them, in the order: Gate, Eq, Comp, DeEss, Tube, Pudu.
QVector<AudioEngine::RxChainStage> defaultRxChain()
{
    return {
        AudioEngine::RxChainStage::Gate,
        AudioEngine::RxChainStage::Eq,
        AudioEngine::RxChainStage::Comp,
        AudioEngine::RxChainStage::Tube,
        AudioEngine::RxChainStage::Pudu,
    };
}

} // namespace

QVector<AudioEngine::TxChainStage> AudioEngine::txChainFromNames(const QStringList& names)
{
    QVector<TxChainStage> stages;
    bool namesRetired = false;
    for (const QString& raw : names) {
        const QString name = raw.trimmed();
        namesRetired = namesRetired || isRetiredTxStageName(name);
        const auto stage = stageFromName(name);
        if (stage != TxChainStage::None) {
            stages.append(stage);
        }
    }
    // The default before the gate and de-esser were retired was Gate, Eq,
    // DeEss, Comp, Tube, Enh, Reverb. Saved with its retired stages, it is an
    // order nobody chose, so it takes today's default and Tube leads.
    static const QVector<TxChainStage> kOldDefaultRest{
        TxChainStage::Eq, TxChainStage::Comp, TxChainStage::Tube,
        TxChainStage::Enh, TxChainStage::Reverb};
    if (namesRetired && TxChainLayout::withoutDuplicates(stages) == kOldDefaultRest) {
        return defaultChain();
    }
    return stages;
}

void AudioEngine::setTxChainStages(const QVector<TxChainStage>& stages)
{
    // Every canonical stage stays in the chain, as on load: a preset saved
    // before a stage existed must not remove it. Persist what was packed, so
    // the settings file and the audio thread agree about the order.
    const uint64_t packed = packChain(withEveryTxStage(stages));
    m_txVoiceProcessor->setStageOrder(packed);
    QStringList names;
    for (auto s : unpackChain(packed)) {
        const QString n = stageName(s);
        if (!n.isEmpty()) names.append(n);
    }
    AppSettings::instance().setValue(
        "ClientCompTxChainStages", names.join(","));
}

QVector<AudioEngine::TxChainStage> AudioEngine::txChainStages() const
{
    return unpackChain(m_txVoiceProcessor->stageOrder());
}

uint64_t AudioEngine::txChainPackedForTest() const noexcept
{
    return m_txVoiceProcessor->stageOrder();
}

bool AudioEngine::isTxBypassed() const
{
    return m_txBypassActive;
}

void AudioEngine::setTxBypassed(bool on)
{
    if (on == isTxBypassed()) return;

    auto setStageEnabled = [this](TxChainStage s, bool enabled) {
        switch (s) {
            case TxChainStage::Eq:
                if (m_clientEqTx) {
                    m_clientEqTx->setEnabled(enabled);
                    saveClientEqSettings();
                }
                break;
            case TxChainStage::Comp:
                if (m_clientCompTx) {
                    m_clientCompTx->setEnabled(enabled);
                    saveClientCompSettings();
                }
                break;
            case TxChainStage::Gate:
                break;  // retired
            case TxChainStage::DeEss:
                break;  // retired
            case TxChainStage::Tube:
                if (m_clientTubeTx) {
                    m_clientTubeTx->setEnabled(enabled);
                    saveClientTubeSettings();
                }
                break;
            case TxChainStage::Enh:   // PUDU
                if (m_clientPuduTx) {
                    m_clientPuduTx->setEnabled(enabled);
                    saveClientPuduSettings();
                }
                break;
            case TxChainStage::Reverb:
                if (m_clientReverbTx) {
                    m_clientReverbTx->setEnabled(enabled);
                    saveClientReverbSettings();
                }
                break;
            case TxChainStage::Cfc:
                if (m_clientCfcTx) {
                    m_clientCfcTx->setEnabled(enabled);
                    saveClientCfcSettings();
                }
                break;
            case TxChainStage::Multiband:
                if (m_clientMultibandTx) {
                    m_clientMultibandTx->setEnabled(enabled);
                    saveClientMultibandSettings();
                }
                break;
            case TxChainStage::None:
                break;
        }
    };

    auto isEnabled = [this](TxChainStage s) -> bool {
        switch (s) {
            case TxChainStage::Eq:     return m_clientEqTx     && m_clientEqTx->isEnabled();
            case TxChainStage::Comp:   return m_clientCompTx   && m_clientCompTx->isEnabled();
            case TxChainStage::Gate:   return false;  // retired
            case TxChainStage::DeEss:  return false;  // retired
            case TxChainStage::Tube:   return m_clientTubeTx   && m_clientTubeTx->isEnabled();
            case TxChainStage::Enh:    return m_clientPuduTx   && m_clientPuduTx->isEnabled();
            case TxChainStage::Reverb: return m_clientReverbTx && m_clientReverbTx->isEnabled();
            case TxChainStage::Cfc:    return m_clientCfcTx    && m_clientCfcTx->isEnabled();
            case TxChainStage::Multiband:
                return m_clientMultibandTx && m_clientMultibandTx->isEnabled();
            case TxChainStage::None:   return false;
        }
        return false;
    };

    static const QVector<TxChainStage> kAllStages{
        TxChainStage::Eq,
        TxChainStage::Comp,
        TxChainStage::Tube,
        TxChainStage::Enh,
        TxChainStage::Reverb,
        TxChainStage::Cfc,
        TxChainStage::Multiband,
    };

    if (on) {
        m_txBypassSnapshot.clear();
        for (auto s : kAllStages) {
            if (isEnabled(s)) {
                m_txBypassSnapshot.append(s);
                setStageEnabled(s, false);
            }
        }
        // RN2 TX is not in TxChainStage but is conceptually part of the
        // chain — it runs on the voice path ahead of the user DSP chain
        // (AudioEngine.cpp onTxAudioReady, #2813).  Without snapshotting
        // it here, BYPASS leaves RN2 actively denoising while every
        // visible stage is off, which makes BYPASS appear to almost
        // work — voice passes (RN2 was trained on it) but other audio
        // is suppressed.  See #3054.
        m_txBypassSnapshotRn2 = rn2TxEnabled();
        if (m_txBypassSnapshotRn2) setRn2TxEnabled(false);
        m_txBypassSnapshotClarity = clientClarityTxEnabled();
        if (m_txBypassSnapshotClarity) setClientClarityTxEnabled(false);
    } else {
        for (auto s : m_txBypassSnapshot) setStageEnabled(s, true);
        m_txBypassSnapshot.clear();
        if (m_txBypassSnapshotRn2) setRn2TxEnabled(true);
        m_txBypassSnapshotRn2 = false;
        if (m_txBypassSnapshotClarity) setClientClarityTxEnabled(true);
        m_txBypassSnapshotClarity = false;
    }

    m_txBypassActive = on;
    emit txBypassChanged(on);
}

bool AudioEngine::isRxBypassed() const
{
    return m_rxBypassActive;
}

void AudioEngine::setRxBypassed(bool on)
{
    if (on == isRxBypassed()) return;

    auto setStageEnabled = [this](RxChainStage s, bool enabled) {
        switch (s) {
            case RxChainStage::Eq:
                if (m_clientEqRx) {
                    m_clientEqRx->setEnabled(enabled);
                    saveClientEqSettings();
                }
                break;
            case RxChainStage::Gate:
                if (m_clientGateRx) {
                    m_clientGateRx->setEnabled(enabled);
                    saveClientGateRxSettings();
                }
                break;
            case RxChainStage::Comp:
                if (m_clientCompRx) {
                    m_clientCompRx->setEnabled(enabled);
                    saveClientCompRxSettings();
                }
                break;
            case RxChainStage::Tube:
                if (m_clientTubeRx) {
                    m_clientTubeRx->setEnabled(enabled);
                    saveClientTubeRxSettings();
                }
                break;
            case RxChainStage::Pudu:
                if (m_clientPuduRx) {
                    m_clientPuduRx->setEnabled(enabled);
                    saveClientPuduRxSettings();
                }
                break;
            case RxChainStage::None:
                break;
        }
    };

    auto isEnabled = [this](RxChainStage s) -> bool {
        switch (s) {
            case RxChainStage::Eq:    return m_clientEqRx    && m_clientEqRx->isEnabled();
            case RxChainStage::Gate:  return m_clientGateRx  && m_clientGateRx->isEnabled();
            case RxChainStage::Comp:  return m_clientCompRx  && m_clientCompRx->isEnabled();
            case RxChainStage::Tube:  return m_clientTubeRx  && m_clientTubeRx->isEnabled();
            case RxChainStage::Pudu:  return m_clientPuduRx  && m_clientPuduRx->isEnabled();
            case RxChainStage::None:  return false;
        }
        return false;
    };

    static const QVector<RxChainStage> kAllStages{
        RxChainStage::Eq,
        RxChainStage::Gate,
        RxChainStage::Comp,
        RxChainStage::Tube,
        RxChainStage::Pudu,
    };

    // The NR cluster lives outside RxChainStage, but BYPASS must still
    // suppress it so the bypassed RX path is genuinely transparent rather
    // than "everything except the noise reduction". The methods are
    // exclusive, so at most one is on; whichever it was comes back on
    // release. NR enable requests during bypass are refused by each setter,
    // so a new method cannot silently run behind the bypass control.
    // Restoring straight through the setters is safe here: a method
    // that was running has already built its state (NR2's FFTW wisdom
    // included), which is the prerequisite the wisdom-prep path exists for.
    struct NrMethod {
        RxBypassNr        bit;
        bool (AudioEngine::*enabled)() const;
        void (AudioEngine::*set)(bool);
    };
    static const NrMethod kNrMethods[] = {
        {RxBypassNr::Nr2,   &AudioEngine::nr2Enabled,   &AudioEngine::setNr2Enabled},
        {RxBypassNr::Nr4,   &AudioEngine::nr4Enabled,   &AudioEngine::setNr4Enabled},
        {RxBypassNr::Mnr,   &AudioEngine::mnrEnabled,   &AudioEngine::setMnrEnabled},
        {RxBypassNr::Dfnr,  &AudioEngine::dfnrEnabled,  &AudioEngine::setDfnrEnabled},
        {RxBypassNr::Rn2,   &AudioEngine::rn2Enabled,   &AudioEngine::setRn2Enabled},
        {RxBypassNr::NvAfx, &AudioEngine::nvAfxEnabled, &AudioEngine::setNvAfxEnabled},
        {RxBypassNr::Nnr,   &AudioEngine::nnrEnabled,   &AudioEngine::setNnrEnabled},
    };

    if (on) {
        m_rxBypassSnapshot.clear();
        for (auto s : kAllStages) {
            if (isEnabled(s)) {
                m_rxBypassSnapshot.append(s);
                setStageEnabled(s, false);
            }
        }
        m_rxBypassSnapshotNr = 0;
        for (const NrMethod& m : kNrMethods) {
            if ((this->*m.enabled)()) {
                m_rxBypassSnapshotNr |= static_cast<unsigned>(m.bit);
                (this->*m.set)(false);
            }
        }
    } else {
        // Release the guard before calling the ordinary NR setters. The
        // snapshot is still intact until all the methods are restored.
        m_rxBypassActive = false;
        for (auto s : m_rxBypassSnapshot) setStageEnabled(s, true);
        m_rxBypassSnapshot.clear();
        for (const NrMethod& m : kNrMethods) {
            if (m_rxBypassSnapshotNr & static_cast<unsigned>(m.bit))
                (this->*m.set)(true);
        }
        m_rxBypassSnapshotNr = 0;
    }

    m_rxBypassActive = on;
    emit rxBypassChanged(on);
}

void AudioEngine::setRxChainStages(const QVector<RxChainStage>& stages)
{
    m_rxChainPacked.store(packRxChain(stages), std::memory_order_release);
    QStringList names;
    for (auto s : stages) {
        const QString n = rxStageName(s);
        if (!n.isEmpty()) names.append(n);
    }
    AppSettings::instance().setValue(
        "ClientRxChainStages", names.join(","));
}

QVector<AudioEngine::RxChainStage> AudioEngine::rxChainStages() const
{
    return unpackRxChain(m_rxChainPacked.load(std::memory_order_acquire));
}

float AudioEngine::rxStaticChainMakeupDb() const
{
    // Same walk as runRxChain(), over the same atomic, so a stage the operator
    // removed from the chain is skipped here exactly as it is skipped there.
    // Read the packed order directly rather than via rxChainStages(), which
    // allocates.
    const uint64_t packed = m_rxChainPacked.load(std::memory_order_acquire);
    float db = 0.0f;
    for (int slot = 0; slot < kMaxRxChainStages; ++slot) {
        const auto stage = static_cast<RxChainStage>((packed >> (slot * 8)) & 0xFF);
        switch (stage) {
            case RxChainStage::None:
                return db;                       // end-of-list marker
            case RxChainStage::Eq:
                if (m_clientEqRx && m_clientEqRx->isEnabled()) {
                    // masterGain is linear and clamps to [0, 4.0]; zero is
                    // -inf dB, which the caller's finite check turns into
                    // "leave the threshold alone" rather than a divide by zero.
                    const float linear = m_clientEqRx->masterGain();
                    db += (linear > 0.0f)
                              ? 20.0f * std::log10(linear)
                              : -std::numeric_limits<float>::infinity();
                }
                break;
            case RxChainStage::Comp:
                if (m_clientCompRx && m_clientCompRx->isEnabled()) {
                    db += m_clientCompRx->makeupDb();
                }
                break;
            case RxChainStage::Tube:
                if (m_clientTubeRx && m_clientTubeRx->isEnabled()) {
                    db += m_clientTubeRx->outputGainDb();
                }
                break;
            // Gain depends on the signal, so there is no number to add: the
            // gate's attenuation, and pudu's drive/harmonics mix.
            case RxChainStage::Gate:
            case RxChainStage::Pudu:
                break;
        }
    }
    return db;
}

// Keys that were written by an earlier build and are read by nothing now.
// Left in place they are harmless, but they accumulate: every operator's
// settings file carries a de-esser that no longer exists and two attack values
// no control can reach. Removed once, on the load that follows the upgrade.
void AudioEngine::dropRetiredSettingsKeys()
{
    static const char* const kRetired[] = {
        // The RX de-esser: the stage went, so its eight parameters went.
        "ClientDeEssRxEnabled",     "ClientDeEssRxThresholdDb",
        "ClientDeEssRxAmountDb",    "ClientDeEssRxFrequencyHz",
        "ClientDeEssRxQ",           "ClientDeEssRxSlopeStages",
        "ClientDeEssRxAttackMs",    "ClientDeEssRxReleaseMs",
        // Gate and tube attack are fixed constants now — see
        // ClientGate::kAttackMs and ClientTube::kAttackMs.
        "ClientGateTxAttackMs",     "ClientGateRxAttackMs",
        "ClientTubeTxAttackMs",     "ClientTubeRxAttackMs",
        // AetherTX's gate and de-esser are retired. The gate's on/off key is
        // migrateRetiredTxStages()'s: it carries over to RN2.
        "ClientGateTxMode",         "ClientGateTxThresholdDb",
        "ClientGateTxReturnDb",     "ClientGateTxRatio",
        "ClientGateTxHoldMs",       "ClientGateTxReleaseMs",
        "ClientGateTxFloorDb",      "ClientGateTxLookaheadMs",
        "ClientDeEssTxEnabled",     "ClientDeEssTxFrequencyHz",
        "ClientDeEssTxQ",           "ClientDeEssTxThresholdDb",
        "ClientDeEssTxAmountDb",    "ClientDeEssTxAttackMs",
        "ClientDeEssTxReleaseMs",   "ClientDeEssTxSlopeStages",
    };
    auto& s = AppSettings::instance();
    bool removedAny = false;
    for (const char* key : kRetired) {
        const QString name = QString::fromLatin1(key);
        if (s.value(name, QString()).toString().isEmpty()) continue;
        s.remove(name);
        removedAny = true;
    }
    if (removedAny) s.save();
}

void AudioEngine::publishNrGainIfChanged(float gain, bool active)
{
    // A hundredth of a dB-ish in linear terms: below anything the strip can
    // draw, and far below anything an operator can see move.
    constexpr float kEpsilon = 0.002f;
    if (m_nrGainEverPublished
        && active == m_lastPublishedNrActive
        && std::fabs(gain - m_lastPublishedNrGain) < kEpsilon) {
        return;
    }
    m_lastPublishedNrGain = gain;
    m_lastPublishedNrActive = active;
    m_nrGainEverPublished = true;
    emit nrGainChanged(gain, active);
}

void AudioEngine::loadClientRxChainOrder()
{
    auto& s = AppSettings::instance();
    QVector<RxChainStage> stages;
    bool sawUnknown = false;
    bool droppedRetired = false;
    const QString stored = s.value("ClientRxChainStages", "").toString();
    if (!stored.isEmpty()) {
        for (const QString& rawName : stored.split(',', Qt::SkipEmptyParts)) {
            const QString name = rawName.trimmed();
            // A stage this build has retired is not an unknown name. "DeEss"
            // is one AetherSDR wrote itself, and every settings file that has
            // ever held an RX chain order contains it — so treating it as
            // foreign threw away the operator's whole ordering on first launch
            // after the stage went, which is a poor welcome to a release that
            // makes the chain drag-reorderable. Drop the entry, keep the rest
            // in the order they were left in, exactly as the preset path
            // already does through rxStageNameToEnum().
            if (isRetiredRxStageName(name)) {
                droppedRetired = true;
                continue;
            }
            const auto stage = rxStageFromName(name);
            if (stage != RxChainStage::None) stages.append(stage);
            else                              sawUnknown = true;
        }
    }
    // A name that is neither current nor knowingly retired is a strong signal
    // that the settings file is from a different (or much older) build. Reset
    // to the canonical default rather than silently filtering it out — that
    // filtering shuffles the remaining stages into a misleading order.
    const bool resetFromStale = sawUnknown;
    if (sawUnknown || stages.isEmpty()) stages = defaultRxChain();

    // Append any canonical stages missing from the loaded list so future
    // phases slot in without a migration.
    for (auto canon : defaultRxChain()) {
        if (!stages.contains(canon)) stages.append(canon);
    }
    m_rxChainPacked.store(packRxChain(stages), std::memory_order_release);

    // Overwrite the stored value when it no longer matches what was loaded:
    // after a reset, and after a retired stage was dropped, so the name does
    // not sit in the file for ever.
    if (resetFromStale || droppedRetired) {
        QStringList names;
        for (auto st : stages) {
            const QString n = rxStageName(st);
            if (!n.isEmpty()) names.append(n);
        }
        s.setValue("ClientRxChainStages", names.join(","));
    }
}

void AudioEngine::saveClientRxChainOrder() const
{
    QStringList names;
    for (auto s : rxChainStages()) {
        const QString n = rxStageName(s);
        if (!n.isEmpty()) names.append(n);
    }
    AppSettings::instance().setValue("ClientRxChainStages", names.join(","));
}

void AudioEngine::setTxChainOrder(TxChainOrder order)
{
    // Legacy two-stage API used by the existing ClientCompEditor combo.
    // Find Eq and Comp in the current chain; swap their relative
    // positions to match the requested order, preserving every other
    // stage's slot.  Falls back to just [Eq, Comp] / [Comp, Eq] if
    // the chain is empty.
    auto stages = txChainStages();
    if (stages.isEmpty()) stages = defaultChain();

    const int eqIdx   = stages.indexOf(TxChainStage::Eq);
    const int compIdx = stages.indexOf(TxChainStage::Comp);
    if (eqIdx >= 0 && compIdx >= 0) {
        const bool compFirst = compIdx < eqIdx;
        const bool wantCompFirst = (order == TxChainOrder::CompThenEq);
        if (compFirst != wantCompFirst) stages.swapItemsAt(eqIdx, compIdx);
    }
    setTxChainStages(stages);
}

AudioEngine::TxChainOrder AudioEngine::txChainOrder() const
{
    const auto stages = txChainStages();
    const int eqIdx   = stages.indexOf(TxChainStage::Eq);
    const int compIdx = stages.indexOf(TxChainStage::Comp);
    if (eqIdx >= 0 && compIdx >= 0 && compIdx < eqIdx) {
        return TxChainOrder::CompThenEq;
    }
    return (eqIdx >= 0 && compIdx >= 0) ? TxChainOrder::EqThenComp
                                        : TxChainOrder::CompThenEq;
}

void AudioEngine::migrateClientCompOffState()
{
    auto& s = AppSettings::instance();
    // The flat key: test builds of this change wrote it.
    if (s.contains(kClientCompTxKey) || s.contains("ClientCompTxVersion")) return;
    ClientCompOffState c;
    c.enabled = s.value("ClientCompTxEnabled", "False").toString() == "True";
    c.ratio = s.value("ClientCompTxRatio", c.ratio).toFloat();
    c.makeupDb = s.value("ClientCompTxMakeupDb", c.makeupDb).toFloat();
    c.driveDb = s.value("ClientCompTxDriveDb", c.driveDb).toFloat();
    c.phaseRotatorStages = s.value("ClientCompTxPhaseRotatorStages", c.phaseRotatorStages).toInt();
    c.limiterEnabled = s.value("ClientCompTxLimEnabled", "True").toString() == "True";
    c.limiterCeilingDb = s.value("ClientCompTxLimCeilingDb", c.limiterCeilingDb).toFloat();
    if (c.usedWhileOff()) {
        qCInfo(lcAudioSummary) << "AetherTX Compressor: off now includes Drive, Phase and the limiter."
                        << "This one was off with them in use, so it is on at 1:1 to sound the"
                        << "same. Before: ratio" << c.ratio << "makeup" << c.makeupDb
                        << "dB, drive" << c.driveDb << "dB (now the makeup)";
        c.keepSound();
        s.setValue("ClientCompTxEnabled", "True");
        s.setValue("ClientCompTxRatio", QString::number(c.ratio));
        s.setValue("ClientCompTxMakeupDb", QString::number(c.makeupDb));
        s.setValue("ClientCompTxDriveDb", QString::number(c.driveDb));
    }
    s.setValue(kClientCompTxKey, QString::fromUtf8(
        QJsonDocument(QJsonObject{{"version", 2}}).toJson(QJsonDocument::Compact)));
    s.save();
}

void AudioEngine::loadClientCompSettings()
{
    if (!m_clientCompTx) return;
    migrateClientCompOffState();
    auto& s = AppSettings::instance();
    m_clientCompTx->setEnabled(
        s.value("ClientCompTxEnabled", "False").toString() == "True");
    m_clientCompTx->setThresholdDb(
        s.value("ClientCompTxThresholdDb", "-18.0").toFloat());
    m_clientCompTx->setRatio(
        s.value("ClientCompTxRatio", "3.0").toFloat());
    m_clientCompTx->setAttackMs(
        s.value("ClientCompTxAttackMs", "20.0").toFloat());
    m_clientCompTx->setReleaseMs(
        s.value("ClientCompTxReleaseMs", "200.0").toFloat());
    m_clientCompTx->setKneeDb(
        s.value("ClientCompTxKneeDb", "6.0").toFloat());
    m_clientCompTx->setMakeupDb(
        s.value("ClientCompTxMakeupDb", "0.0").toFloat());
    m_clientCompTx->setLimiterEnabled(
        s.value("ClientCompTxLimEnabled", "True").toString() == "True");
    m_clientCompTx->setLimiterCeilingDb(
        s.value("ClientCompTxLimCeilingDb", "-1.0").toFloat());
    m_clientCompTx->setDriveDb(
        s.value("ClientCompTxDriveDb", "0.0").toFloat());
    m_clientCompTx->setPhaseRotatorStages(
        s.value("ClientCompTxPhaseRotatorStages", "0").toInt());

    // Load the generalised chain — stored as a comma-separated list of
    // stage names (e.g. "Gate,Eq,DeEss,Comp,Tube,Enh").  Migrate from
    // the older two-state ClientCompTxChainOrder (0 = CompThenEq,
    // 1 = EqThenComp) if present.
    QVector<TxChainStage> stages;
    const QString stored = s.value("ClientCompTxChainStages", "").toString();
    if (!stored.isEmpty()) {
        stages = txChainFromNames(stored.split(',', Qt::SkipEmptyParts));
    } else if (s.contains("ClientCompTxChainOrder")) {
        const int legacy = s.value("ClientCompTxChainOrder", "0").toInt();
        // Preserve the user's Comp-vs-Eq preference from the old two-
        // option setting — bracket it with the default canonical
        // layout for the not-yet-implemented stages.
        stages = (legacy == 1)
            ? QVector<TxChainStage>{TxChainStage::Tube, TxChainStage::Eq,
                                     TxChainStage::Comp, TxChainStage::Enh}
            : QVector<TxChainStage>{TxChainStage::Tube, TxChainStage::Comp,
                                     TxChainStage::Eq, TxChainStage::Enh};
    }
    if (stages.isEmpty()) stages = defaultChain();

    // Every canonical stage is always present, so a stage added by an
    // upgrade appears in the chain widget without a second migration.
    // A saved order may still name the retired gate or de-esser; they are
    // dropped and the rest keep their order.
    stages = withEveryTxStage(stages);

    m_txVoiceProcessor->setStageOrder(packChain(stages));
}

void AudioEngine::saveClientCompSettings() const
{
    if (!m_clientCompTx) return;
    auto& s = AppSettings::instance();
    auto toBool = [](bool on) { return on ? QString("True") : QString("False"); };
    s.setValue("ClientCompTxEnabled",     toBool(m_clientCompTx->isEnabled()));
    s.setValue("ClientCompTxThresholdDb", QString::number(m_clientCompTx->thresholdDb()));
    s.setValue("ClientCompTxRatio",       QString::number(m_clientCompTx->ratio()));
    s.setValue("ClientCompTxAttackMs",    QString::number(m_clientCompTx->attackMs()));
    s.setValue("ClientCompTxReleaseMs",   QString::number(m_clientCompTx->releaseMs()));
    s.setValue("ClientCompTxKneeDb",      QString::number(m_clientCompTx->kneeDb()));
    s.setValue("ClientCompTxMakeupDb",    QString::number(m_clientCompTx->makeupDb()));
    s.setValue("ClientCompTxLimEnabled",  toBool(m_clientCompTx->limiterEnabled()));
    s.setValue("ClientCompTxLimCeilingDb",
               QString::number(m_clientCompTx->limiterCeilingDb()));
    s.setValue("ClientCompTxDriveDb",
               QString::number(m_clientCompTx->driveDb()));
    s.setValue("ClientCompTxPhaseRotatorStages",
               QString::number(m_clientCompTx->phaseRotatorStages()));
    // Chain stages persist as a comma-separated name list — already
    // written live by setTxChainStages() but re-emitted here so a
    // saveClientCompSettings() call dumps everything in sync.
    QStringList names;
    for (auto st : txChainStages()) {
        const QString n = stageName(st);
        if (!n.isEmpty()) names.append(n);
    }
    s.setValue("ClientCompTxChainStages", names.join(","));
}

void AudioEngine::loadClientCompRxSettings()
{
    if (!m_clientCompRx) return;
    auto& s = AppSettings::instance();
    m_clientCompRx->setEnabled(
        s.value("ClientCompRxEnabled", "False").toString() == "True");
    m_clientCompRx->setThresholdDb(
        s.value("ClientCompRxThresholdDb", "-18.0").toFloat());
    m_clientCompRx->setRatio(
        s.value("ClientCompRxRatio", "3.0").toFloat());
    m_clientCompRx->setAttackMs(
        s.value("ClientCompRxAttackMs", "20.0").toFloat());
    m_clientCompRx->setReleaseMs(
        s.value("ClientCompRxReleaseMs", "200.0").toFloat());
    m_clientCompRx->setKneeDb(
        s.value("ClientCompRxKneeDb", "6.0").toFloat());
    m_clientCompRx->setMakeupDb(
        s.value("ClientCompRxMakeupDb", "0.0").toFloat());
    m_clientCompRx->setLimiterEnabled(
        s.value("ClientCompRxLimEnabled", "True").toString() == "True");
    m_clientCompRx->setLimiterCeilingDb(
        s.value("ClientCompRxLimCeilingDb", "-1.0").toFloat());
}

void AudioEngine::saveClientCompRxSettings() const
{
    if (!m_clientCompRx) return;
    auto& s = AppSettings::instance();
    auto toBool = [](bool on) { return on ? QString("True") : QString("False"); };
    s.setValue("ClientCompRxEnabled",     toBool(m_clientCompRx->isEnabled()));
    s.setValue("ClientCompRxThresholdDb", QString::number(m_clientCompRx->thresholdDb()));
    s.setValue("ClientCompRxRatio",       QString::number(m_clientCompRx->ratio()));
    s.setValue("ClientCompRxAttackMs",    QString::number(m_clientCompRx->attackMs()));
    s.setValue("ClientCompRxReleaseMs",   QString::number(m_clientCompRx->releaseMs()));
    s.setValue("ClientCompRxKneeDb",      QString::number(m_clientCompRx->kneeDb()));
    s.setValue("ClientCompRxMakeupDb",    QString::number(m_clientCompRx->makeupDb()));
    s.setValue("ClientCompRxLimEnabled",  toBool(m_clientCompRx->limiterEnabled()));
    s.setValue("ClientCompRxLimCeilingDb",
               QString::number(m_clientCompRx->limiterCeilingDb()));
}

// AetherTX's gate is gone (2026-11-15) and RN2 replaces it: an operator who
// had it on gets RN2 instead. Its on/off key is removed only once that
// hand-off has happened (or the gate was off), so a host where RN2 cannot
// start tries again next launch rather than losing the setting. The gate's
// other keys and the de-esser's go with dropRetiredSettingsKeys().
void AudioEngine::migrateRetiredTxStages()
{
    auto& s = AppSettings::instance();
    const QString key = QStringLiteral("ClientGateTxEnabled");
    if (!s.contains(key)) {
        return;
    }
    const bool gateWasOn = s.value(key, "False").toString() == "True";
    if (gateWasOn && !rn2TxEnabled()) {
        setRn2TxEnabled(true);  // persists through AetherialTubePreampTx
        if (!rn2TxEnabled()) {
            qCWarning(lcAudio) << "AudioEngine: the TX gate is retired and RN2 could not "
                                  "start; keeping the gate's setting to try again";
            return;
        }
        qCInfo(lcAudio) << "AudioEngine: the TX gate is retired; it was on, so RN2 is on";
    }
    s.remove(key);
    s.save();
}

void AudioEngine::loadClientGateRxSettings()
{
    if (!m_clientGateRx) return;
    auto& s = AppSettings::instance();
    m_clientGateRx->setEnabled(
        s.value("ClientGateRxEnabled", "False").toString() == "True");
    const int modeInt = s.value("ClientGateRxMode", "0").toInt();
    m_clientGateRx->setMode(modeInt == 1
        ? ClientGate::Mode::Gate
        : ClientGate::Mode::Expander);
    m_clientGateRx->setThresholdDb(
        s.value("ClientGateRxThresholdDb", "-40.0").toFloat());
    m_clientGateRx->setReturnDb(
        s.value("ClientGateRxReturnDb", "2.0").toFloat());
    m_clientGateRx->setRatio(
        s.value("ClientGateRxRatio", "2.0").toFloat());
    // Fixed, not persisted — see ClientGate::kAttackMs.
    m_clientGateRx->setAttackMs(ClientGate::kAttackMs);
    m_clientGateRx->setHoldMs(
        s.value("ClientGateRxHoldMs", "20.0").toFloat());
    m_clientGateRx->setReleaseMs(
        s.value("ClientGateRxReleaseMs", "100.0").toFloat());
    m_clientGateRx->setFloorDb(
        s.value("ClientGateRxFloorDb", "-15.0").toFloat());
    m_clientGateRx->setLookaheadMs(
        s.value("ClientGateRxLookaheadMs", "0.0").toFloat());
}

void AudioEngine::saveClientGateRxSettings() const
{
    if (!m_clientGateRx) return;
    auto& s = AppSettings::instance();
    auto toBool = [](bool on) { return on ? QString("True") : QString("False"); };
    s.setValue("ClientGateRxEnabled", toBool(m_clientGateRx->isEnabled()));
    s.setValue("ClientGateRxMode",
        QString::number(static_cast<int>(m_clientGateRx->mode())));
    s.setValue("ClientGateRxThresholdDb",
        QString::number(m_clientGateRx->thresholdDb()));
    s.setValue("ClientGateRxReturnDb",
        QString::number(m_clientGateRx->returnDb()));
    s.setValue("ClientGateRxRatio",
        QString::number(m_clientGateRx->ratio()));
    s.setValue("ClientGateRxHoldMs",
        QString::number(m_clientGateRx->holdMs()));
    s.setValue("ClientGateRxReleaseMs",
        QString::number(m_clientGateRx->releaseMs()));
    s.setValue("ClientGateRxFloorDb",
        QString::number(m_clientGateRx->floorDb()));
    s.setValue("ClientGateRxLookaheadMs",
        QString::number(m_clientGateRx->lookaheadMs()));
}

void AudioEngine::loadClientTubeSettings()
{
    if (!m_clientTubeTx) return;
    auto& s = AppSettings::instance();
    m_clientTubeTx->setEnabled(
        s.value("ClientTubeTxEnabled", "False").toString() == "True");
    const int modelInt = s.value("ClientTubeTxModel", "0").toInt();
    m_clientTubeTx->setModel(
        modelInt == 1 ? ClientTube::Model::B :
        modelInt == 2 ? ClientTube::Model::C :
                        ClientTube::Model::A);
    m_clientTubeTx->setDriveDb(
        s.value("ClientTubeTxDriveDb", "0.0").toFloat());
    m_clientTubeTx->setBiasAmount(
        s.value("ClientTubeTxBias", "0.0").toFloat());
    m_clientTubeTx->setTone(
        s.value("ClientTubeTxTone", "0.0").toFloat());
    m_clientTubeTx->setOutputGainDb(
        s.value("ClientTubeTxOutputDb", "0.0").toFloat());
    m_clientTubeTx->setDryWet(
        s.value("ClientTubeTxDryWet", "1.0").toFloat());
    m_clientTubeTx->setEnvelopeAmount(
        s.value("ClientTubeTxEnvelope", "0.0").toFloat());
    // Fixed, not persisted — see ClientTube::kAttackMs.
    m_clientTubeTx->setAttackMs(ClientTube::kAttackMs);
    m_clientTubeTx->setReleaseMs(
        s.value("ClientTubeTxReleaseMs", "35.0").toFloat());
}

void AudioEngine::saveClientTubeSettings() const
{
    if (!m_clientTubeTx) return;
    auto& s = AppSettings::instance();
    auto toBool = [](bool on) { return on ? QString("True") : QString("False"); };
    s.setValue("ClientTubeTxEnabled",  toBool(m_clientTubeTx->isEnabled()));
    s.setValue("ClientTubeTxModel",
        QString::number(static_cast<int>(m_clientTubeTx->model())));
    s.setValue("ClientTubeTxDriveDb",
        QString::number(m_clientTubeTx->driveDb()));
    s.setValue("ClientTubeTxBias",
        QString::number(m_clientTubeTx->biasAmount()));
    s.setValue("ClientTubeTxTone",
        QString::number(m_clientTubeTx->tone()));
    s.setValue("ClientTubeTxOutputDb",
        QString::number(m_clientTubeTx->outputGainDb()));
    s.setValue("ClientTubeTxDryWet",
        QString::number(m_clientTubeTx->dryWet()));
    s.setValue("ClientTubeTxEnvelope",
        QString::number(m_clientTubeTx->envelopeAmount()));
    s.setValue("ClientTubeTxReleaseMs",
        QString::number(m_clientTubeTx->releaseMs()));
}

void AudioEngine::loadClientTubeRxSettings()
{
    if (!m_clientTubeRx) return;
    auto& s = AppSettings::instance();
    m_clientTubeRx->setEnabled(
        s.value("ClientTubeRxEnabled", "False").toString() == "True");
    const int modelInt = s.value("ClientTubeRxModel", "0").toInt();
    m_clientTubeRx->setModel(
        modelInt == 1 ? ClientTube::Model::B :
        modelInt == 2 ? ClientTube::Model::C :
                        ClientTube::Model::A);
    m_clientTubeRx->setDriveDb(
        s.value("ClientTubeRxDriveDb", "0.0").toFloat());
    m_clientTubeRx->setBiasAmount(
        s.value("ClientTubeRxBias", "0.0").toFloat());
    m_clientTubeRx->setTone(
        s.value("ClientTubeRxTone", "0.0").toFloat());
    m_clientTubeRx->setOutputGainDb(
        s.value("ClientTubeRxOutputDb", "0.0").toFloat());
    m_clientTubeRx->setDryWet(
        s.value("ClientTubeRxDryWet", "1.0").toFloat());
    m_clientTubeRx->setEnvelopeAmount(
        s.value("ClientTubeRxEnvelope", "0.0").toFloat());
    // Fixed, not persisted — see ClientTube::kAttackMs.
    m_clientTubeRx->setAttackMs(ClientTube::kAttackMs);
    m_clientTubeRx->setReleaseMs(
        s.value("ClientTubeRxReleaseMs", "35.0").toFloat());
}

void AudioEngine::saveClientTubeRxSettings() const
{
    if (!m_clientTubeRx) return;
    auto& s = AppSettings::instance();
    auto toBool = [](bool on) { return on ? QString("True") : QString("False"); };
    s.setValue("ClientTubeRxEnabled",  toBool(m_clientTubeRx->isEnabled()));
    s.setValue("ClientTubeRxModel",
        QString::number(static_cast<int>(m_clientTubeRx->model())));
    s.setValue("ClientTubeRxDriveDb",
        QString::number(m_clientTubeRx->driveDb()));
    s.setValue("ClientTubeRxBias",
        QString::number(m_clientTubeRx->biasAmount()));
    s.setValue("ClientTubeRxTone",
        QString::number(m_clientTubeRx->tone()));
    s.setValue("ClientTubeRxOutputDb",
        QString::number(m_clientTubeRx->outputGainDb()));
    s.setValue("ClientTubeRxDryWet",
        QString::number(m_clientTubeRx->dryWet()));
    s.setValue("ClientTubeRxEnvelope",
        QString::number(m_clientTubeRx->envelopeAmount()));
    s.setValue("ClientTubeRxReleaseMs",
        QString::number(m_clientTubeRx->releaseMs()));
}

void AudioEngine::loadClientPuduSettings()
{
    if (!m_clientPuduTx) return;
    auto& s = AppSettings::instance();
    m_clientPuduTx->setEnabled(
        s.value("ClientPuduTxEnabled", "False").toString() == "True");
    const int modeInt = s.value("ClientPuduTxMode", "0").toInt();
    m_clientPuduTx->setMode(modeInt == 1
        ? ClientPudu::Mode::Behringer
        : ClientPudu::Mode::Aphex);
    m_clientPuduTx->setPooDriveDb(
        s.value("ClientPuduTxPooDriveDb", "6.0").toFloat());
    m_clientPuduTx->setPooTuneHz(
        s.value("ClientPuduTxPooTuneHz", "100.0").toFloat());
    m_clientPuduTx->setPooMix(
        s.value("ClientPuduTxPooMix", "0.3").toFloat());
    m_clientPuduTx->setDooTuneHz(
        s.value("ClientPuduTxDooTuneHz", "5000.0").toFloat());
    m_clientPuduTx->setDooHarmonicsDb(
        s.value("ClientPuduTxDooHarmonicsDb", "6.0").toFloat());
    m_clientPuduTx->setDooMix(
        s.value("ClientPuduTxDooMix", "0.3").toFloat());
}

void AudioEngine::setTxPostDspMonitor(ClientPuduMonitor* m) noexcept
{
    // Release-store so the audio thread sees the new pointer on its
    // next block via matching acquire-load at the tap site.
    m_txPostDspMonitor.store(m, std::memory_order_release);
}

void AudioEngine::setTxFinalMonitor(ClientPuduMonitor* m) noexcept
{
    m_txFinalMonitor.store(m, std::memory_order_release);
}

void AudioEngine::saveClientPuduSettings() const
{
    if (!m_clientPuduTx) return;
    auto& s = AppSettings::instance();
    auto toBool = [](bool on) { return on ? QString("True") : QString("False"); };
    s.setValue("ClientPuduTxEnabled", toBool(m_clientPuduTx->isEnabled()));
    s.setValue("ClientPuduTxMode",
        QString::number(static_cast<int>(m_clientPuduTx->mode())));
    s.setValue("ClientPuduTxPooDriveDb",
        QString::number(m_clientPuduTx->pooDriveDb()));
    s.setValue("ClientPuduTxPooTuneHz",
        QString::number(m_clientPuduTx->pooTuneHz()));
    s.setValue("ClientPuduTxPooMix",
        QString::number(m_clientPuduTx->pooMix()));
    s.setValue("ClientPuduTxDooTuneHz",
        QString::number(m_clientPuduTx->dooTuneHz()));
    s.setValue("ClientPuduTxDooHarmonicsDb",
        QString::number(m_clientPuduTx->dooHarmonicsDb()));
    s.setValue("ClientPuduTxDooMix",
        QString::number(m_clientPuduTx->dooMix()));
}

void AudioEngine::loadClientPuduRxSettings()
{
    if (!m_clientPuduRx) return;
    auto& s = AppSettings::instance();
    m_clientPuduRx->setEnabled(
        s.value("ClientPuduRxEnabled", "False").toString() == "True");
    const int modeInt = s.value("ClientPuduRxMode", "0").toInt();
    m_clientPuduRx->setMode(modeInt == 1
        ? ClientPudu::Mode::Behringer
        : ClientPudu::Mode::Aphex);
    m_clientPuduRx->setPooDriveDb(
        s.value("ClientPuduRxPooDriveDb", "6.0").toFloat());
    m_clientPuduRx->setPooTuneHz(
        s.value("ClientPuduRxPooTuneHz", "100.0").toFloat());
    m_clientPuduRx->setPooMix(
        s.value("ClientPuduRxPooMix", "0.3").toFloat());
    m_clientPuduRx->setDooTuneHz(
        s.value("ClientPuduRxDooTuneHz", "5000.0").toFloat());
    m_clientPuduRx->setDooHarmonicsDb(
        s.value("ClientPuduRxDooHarmonicsDb", "6.0").toFloat());
    m_clientPuduRx->setDooMix(
        s.value("ClientPuduRxDooMix", "0.3").toFloat());
}

void AudioEngine::saveClientPuduRxSettings() const
{
    if (!m_clientPuduRx) return;
    auto& s = AppSettings::instance();
    auto toBool = [](bool on) { return on ? QString("True") : QString("False"); };
    s.setValue("ClientPuduRxEnabled", toBool(m_clientPuduRx->isEnabled()));
    s.setValue("ClientPuduRxMode",
        QString::number(static_cast<int>(m_clientPuduRx->mode())));
    s.setValue("ClientPuduRxPooDriveDb",
        QString::number(m_clientPuduRx->pooDriveDb()));
    s.setValue("ClientPuduRxPooTuneHz",
        QString::number(m_clientPuduRx->pooTuneHz()));
    s.setValue("ClientPuduRxPooMix",
        QString::number(m_clientPuduRx->pooMix()));
    s.setValue("ClientPuduRxDooTuneHz",
        QString::number(m_clientPuduRx->dooTuneHz()));
    s.setValue("ClientPuduRxDooHarmonicsDb",
        QString::number(m_clientPuduRx->dooHarmonicsDb()));
    s.setValue("ClientPuduRxDooMix",
        QString::number(m_clientPuduRx->dooMix()));
}

void AudioEngine::loadClientReverbSettings()
{
    if (!m_clientReverbTx) return;
    auto& s = AppSettings::instance();
    m_clientReverbTx->setEnabled(
        s.value("ClientReverbTxEnabled", "False").toString() == "True");
    m_clientReverbTx->setSize(
        s.value("ClientReverbTxSize", "0.5").toFloat());
    m_clientReverbTx->setDecayS(
        s.value("ClientReverbTxDecayS", "1.2").toFloat());
    m_clientReverbTx->setDamping(
        s.value("ClientReverbTxDamping", "0.5").toFloat());
    m_clientReverbTx->setPreDelayMs(
        s.value("ClientReverbTxPreDelayMs", "20.0").toFloat());
    m_clientReverbTx->setMix(
        s.value("ClientReverbTxMix", "0.15").toFloat());
}

AudioEngine::ClarityData AudioEngine::loadClientClarityData(const QString& path)
{
    if (!QFile::exists(path)) {
        qCWarning(lcAudio) << "TX AetherVoice is not available: no data file at" << path;
        m_clientClarityData = ClarityData::Missing;
    } else {
        m_clientClarityData = m_clientClarityTx->loadWeights(path) ? ClarityData::Ready
                                                                   : ClarityData::Unusable;
    }
    emit clientClarityStateChanged();
    return m_clientClarityData;
}

void AudioEngine::loadClientCfcSettings()
{
    if (!m_clientCfcTx) return;
    const QString raw = AppSettings::instance().value("ClientCfcTx", "{}").toString();
    QJsonParseError err;
    const auto doc = QJsonDocument::fromJson(raw.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return;  // absent or unreadable: the stage keeps its defaults
    }
    applyClientCfcJson(*m_clientCfcTx, doc.object());
}

void AudioEngine::saveClientCfcSettings()
{
    if (!m_clientCfcTx) return;
    auto& s = AppSettings::instance();
    s.setValue("ClientCfcTx", QString::fromUtf8(
        QJsonDocument(clientCfcToJson(*m_clientCfcTx)).toJson(QJsonDocument::Compact)));
    m_clientCfcTx->collectRetiredBlocks();
    emit clientCfcStateChanged();
}

void AudioEngine::loadClientMultibandSettings()
{
    if (!m_clientMultibandTx) return;
    const QString raw = AppSettings::instance().value("ClientMultibandTx", "{}").toString();
    // Absent or unreadable is an empty object: the stage keeps its defaults.
    applyClientMultibandJson(*m_clientMultibandTx,
                             QJsonDocument::fromJson(raw.toUtf8()).object());
}

void AudioEngine::saveClientMultibandSettings()
{
    if (!m_clientMultibandTx) return;
    AppSettings::instance().setValue("ClientMultibandTx", QString::fromUtf8(
        QJsonDocument(clientMultibandToJson(*m_clientMultibandTx)).toJson(QJsonDocument::Compact)));
    emit clientMultibandStateChanged();
}

void AudioEngine::refreshMultibandOnAir()
{
    if (m_clientMultibandTx) {
        m_clientMultibandTx->setOnAir(
            m_transmitting
            || (m_radioTransmitting.load() && m_radioTxOwnedByUs.load(std::memory_order_acquire)));
    }
}

void AudioEngine::loadClientClaritySettings()
{
    const QByteArray raw =
        AppSettings::instance().value("ClientClarityTx", "{}").toString().toUtf8();
    // Absent or unreadable: an empty object, so the stage keeps its defaults.
    applyClientClarityJson(*m_clientClarityTx, QJsonDocument::fromJson(raw).object());
}

void AudioEngine::saveClientClaritySettings()
{
    AppSettings::instance().setValue("ClientClarityTx", QString::fromUtf8(
        QJsonDocument(clientClarityToJson(*m_clientClarityTx)).toJson(QJsonDocument::Compact)));
    emit clientClarityStateChanged();
}

bool AudioEngine::clientClarityTxEnabled() const
{
    return m_clientClarityTx->isEnabled();
}

void AudioEngine::setClientClarityTxEnabled(bool on)
{
    m_clientClarityTx->setEnabled(on);
    saveClientClaritySettings();
}

int AudioEngine::clientClarityTxPercent() const
{
    return qRound(m_clientClarityTx->amount() * 100.0f);
}

void AudioEngine::setClientClarityTxPercent(int percent)
{
    m_clientClarityTx->setAmount(static_cast<float>(qBound(0, percent, 100)) / 100.0f);
    saveClientClaritySettings();
}

AudioEngine::VoiceMode AudioEngine::clientClarityTxMode() const
{
    return static_cast<VoiceMode>(m_clientClarityTx->mode());
}

void AudioEngine::setClientClarityTxMode(VoiceMode mode)
{
    m_clientClarityTx->setMode(static_cast<ClientClarity::Mode>(mode));
    saveClientClaritySettings();
}

double AudioEngine::clientClarityTxDelayMs() const
{
    return 1000.0 * m_clientClarityTx->latencyFrames() / ClientClarity::kSampleRate;
}

int AudioEngine::txVoiceTailMs() const
{
    if (!voiceProcessorRunning()) {
        return 0;
    }
    return voiceTailMsFor(m_txVoiceProcessor->voiceStageDelayFrames());
}

int AudioEngine::voiceTailMsFor(int frames48)
{
    const double ms = 1000.0 * frames48 / TxVoiceProcessor::kDspRate;
    return 10 * static_cast<int>(std::ceil(ms / 10.0));
}

AudioEngine::AudioBand AudioEngine::clientClarityTxBand() const
{
    const auto band = m_clientClarityTx->outputBand();
    return {band.lowHz, band.highHz};
}

void AudioEngine::setTxAudioPassband(int lowHz, int highHz)
{
    const AudioBand before = txAudioPassband();
    m_clientClarityTx->setRadioFilter(lowHz, highHz);
    if (txAudioPassband() != before) {
        emit clientClarityStateChanged();
    }
}

AudioEngine::AudioBand AudioEngine::txAudioPassband() const
{
    const auto band = m_clientClarityTx->radioFilter();
    return {band.lowHz, band.highHz};
}

bool AudioEngine::clientClarityTxCoversPassband() const
{
    return m_clientClarityTx->coversRadioFilter();
}

bool AudioEngine::clientClarityTxLive(ClarityLive& live) const
{
    return m_clientClarityTx->readLive(live);
}

float AudioEngine::takeClientClarityTxEnvelopeDb()
{
    return m_clientClarityTx->takeEnvelopePeakDb() - m_clientClarityTx->outputDb();
}

bool AudioEngine::clientClarityTxRuns() const
{
    return m_clientClarityTx->isEnabled() && m_clientClarityTx->isReady() && txVoiceMode()
        && m_clientClarityTx->coversRadioFilter();
}

bool AudioEngine::clientClarityTxHoldsPhase() const
{
    return m_txVoiceProcessor->clarityRuns();
}

void AudioEngine::setTxVoiceMode(bool voice)
{
    if (m_txVoiceProcessor->voiceMode() == voice) {
        return;
    }
    m_txVoiceProcessor->setVoiceMode(voice);
    emit clientClarityStateChanged();
}

bool AudioEngine::txVoiceMode() const
{
    return m_txVoiceProcessor->voiceMode();
}

void AudioEngine::saveClientReverbSettings()
{
    if (!m_clientReverbTx) return;
    auto& s = AppSettings::instance();
    auto toBool = [](bool on) { return on ? QString("True") : QString("False"); };
    s.setValue("ClientReverbTxEnabled",    toBool(m_clientReverbTx->isEnabled()));
    s.setValue("ClientReverbTxSize",
        QString::number(m_clientReverbTx->size()));
    s.setValue("ClientReverbTxDecayS",
        QString::number(m_clientReverbTx->decayS()));
    s.setValue("ClientReverbTxDamping",
        QString::number(m_clientReverbTx->damping()));
    s.setValue("ClientReverbTxPreDelayMs",
        QString::number(m_clientReverbTx->preDelayMs()));
    s.setValue("ClientReverbTxMix",
        QString::number(m_clientReverbTx->mix()));
    emit clientReverbStateChanged();
}

namespace {
// The final limiter's configuration, one object under one root key
// (Principle V). The four flat keys it replaces are migrated once.
constexpr auto kFinalLimiterKey = "ClientFinalLimiterTx";
constexpr const char* kLegacyFinalLimiterKeys[] = {
    "ClientFinalLimiterTxEnabled", "ClientFinalLimiterTxCeilingDb",
    "ClientFinalLimiterTxOutputTrimDb", "ClientFinalLimiterTxDcBlock",
};
} // namespace

void AudioEngine::loadClientFinalLimiterSettings()
{
    if (!m_clientFinalLimiterTx) return;
    auto& s = AppSettings::instance();

    // One-time migration from the legacy flat keys: an installation keeps
    // the on/off, ceiling, trim and DC block it saved, and gets the
    // look-ahead default, which had no flat key. Once the object exists it
    // wins, and a flat key that comes back (an older settings import) goes.
    if (s.contains(kFinalLimiterKey)) {
        bool stale = false;
        for (const char* key : kLegacyFinalLimiterKeys) {
            if (s.contains(key)) {
                s.remove(key);
                stale = true;
            }
        }
        if (stale) {
            s.save();
        }
    } else {
        bool anyLegacy = false;
        for (const char* key : kLegacyFinalLimiterKeys) {
            anyLegacy = anyLegacy || s.contains(key);
        }
        if (anyLegacy) {
            QJsonObject migrated;
            if (s.contains("ClientFinalLimiterTxEnabled")) {
                migrated["enabled"] =
                    s.value("ClientFinalLimiterTxEnabled").toString() == "True";
            }
            if (s.contains("ClientFinalLimiterTxCeilingDb")) {
                migrated["ceilingDb"] =
                    s.value("ClientFinalLimiterTxCeilingDb").toDouble();
            }
            if (s.contains("ClientFinalLimiterTxOutputTrimDb")) {
                migrated["outputTrimDb"] =
                    s.value("ClientFinalLimiterTxOutputTrimDb").toDouble();
            }
            if (s.contains("ClientFinalLimiterTxDcBlock")) {
                migrated["dcBlock"] =
                    s.value("ClientFinalLimiterTxDcBlock").toString() == "True";
            }
            s.setValue(kFinalLimiterKey, QString::fromUtf8(
                QJsonDocument(migrated).toJson(QJsonDocument::Compact)));
            for (const char* key : kLegacyFinalLimiterKeys) {
                s.remove(key);
            }
            s.save();
        }
    }

    QJsonObject o;
    const auto doc = QJsonDocument::fromJson(
        s.value(kFinalLimiterKey, "{}").toString().toUtf8());
    if (doc.isObject()) {
        o = doc.object();
    }
    // Default ON at a -0.5 dBFS ceiling with 1.5 ms look-ahead (maintainer
    // ruling 2026-11-15, superseding #3004's default-off). The look-ahead
    // makes it a true brickwall on the 48 kHz samples, and the ceiling sits
    // half a dB under full scale so it costs little drive against SmartSDR.
    // A field the operator saved is read back unchanged.
    m_clientFinalLimiterTx->setEnabled(o.value("enabled").toBool(true));
    m_clientFinalLimiterTx->setCeilingDb(static_cast<float>(
        o.value("ceilingDb").toDouble(ClientFinalLimiter::kDefaultCeilingDb)));
    m_clientFinalLimiterTx->setLookaheadMs(static_cast<float>(
        o.value("lookaheadMs").toDouble(ClientFinalLimiter::kDefaultLookaheadMs)));
    m_clientFinalLimiterTx->setOutputTrimDb(static_cast<float>(
        o.value("outputTrimDb").toDouble(0.0)));
    m_clientFinalLimiterTx->setDcBlockEnabled(o.value("dcBlock").toBool(true));
}

void AudioEngine::saveClientFinalLimiterSettings() const
{
    if (!m_clientFinalLimiterTx) return;
    QJsonObject o;
    o["enabled"]      = m_clientFinalLimiterTx->isEnabled();
    o["ceilingDb"]    = m_clientFinalLimiterTx->ceilingDb();
    o["lookaheadMs"]  = m_clientFinalLimiterTx->lookaheadMs();
    o["outputTrimDb"] = m_clientFinalLimiterTx->outputTrimDb();
    o["dcBlock"]      = m_clientFinalLimiterTx->dcBlockEnabled();
    AppSettings::instance().setValue(kFinalLimiterKey, QString::fromUtf8(
        QJsonDocument(o).toJson(QJsonDocument::Compact)));
}

// Aetherial Tube Pre-Amp TX — nested-JSON persistence (Principle V).
// One AppSettings key holds a JSON object so future mic-preamp toggles
// (high-pass, phase invert, polarity, etc.) can be added without further
// migration.  Shape today: {"rn2": bool}.  (#2813)

void AudioEngine::loadAetherialTubePreampTxSettings()
{
    auto& s = AppSettings::instance();
    const QString raw = s.value("AetherialTubePreampTx", "{}").toString();
    QJsonParseError err;
    const auto doc = QJsonDocument::fromJson(raw.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        // Bad JSON — treat as empty, all defaults off.
        return;
    }
    const auto obj = doc.object();
    if (obj.value("rn2").toBool(false)) {
        // Route through the setter so the lazy-allocation + signal
        // emission both happen exactly as on a user toggle.
        setRn2TxEnabled(true);
    }
}

void AudioEngine::saveAetherialTubePreampTxSettings() const
{
    QJsonObject obj;
    obj["rn2"] = rn2TxEnabled();
    const QString raw = QString::fromUtf8(
        QJsonDocument(obj).toJson(QJsonDocument::Compact));
    auto& s = AppSettings::instance();
    s.setValue("AetherialTubePreampTx", raw);
    s.save();
}

void AudioEngine::loadClientQuindarSettings()
{
    if (!m_clientQuindarTone) return;
    auto& s = AppSettings::instance();
    m_clientQuindarTone->setEnabled(
        s.value("QuindarEnabled", "False").toString() == "True");
    const QString styleStr = s.value("QuindarStyle", "Tone").toString();
    m_clientQuindarTone->setStyle(styleStr == "Morse"
        ? ClientQuindarTone::Style::Morse
        : ClientQuindarTone::Style::Tone);
    m_clientQuindarTone->setLevelDb(
        s.value("QuindarLevelDb", "-6.0").toFloat());
    m_clientQuindarTone->setIntroFreqHz(
        s.value("QuindarIntroFreqHz", "2525.0").toFloat());
    m_clientQuindarTone->setOutroFreqHz(
        s.value("QuindarOutroFreqHz", "2475.0").toFloat());
    m_clientQuindarTone->setDurationMs(
        s.value("QuindarDurationMs", "250").toInt());
    m_clientQuindarTone->setMorseWpm(
        s.value("QuindarMorseWpm", "45").toInt());
    m_clientQuindarTone->setMorsePitchHz(
        s.value("QuindarMorsePitchHz", "750.0").toFloat());
}

void AudioEngine::saveClientQuindarSettings() const
{
    if (!m_clientQuindarTone) return;
    auto& s = AppSettings::instance();
    s.setValue("QuindarEnabled",
        m_clientQuindarTone->isEnabled() ? QString("True") : QString("False"));
    s.setValue("QuindarStyle",
        m_clientQuindarTone->style() == ClientQuindarTone::Style::Morse
            ? QString("Morse") : QString("Tone"));
    s.setValue("QuindarLevelDb",
        QString::number(m_clientQuindarTone->levelDb()));
    s.setValue("QuindarIntroFreqHz",
        QString::number(m_clientQuindarTone->introFreqHz()));
    s.setValue("QuindarOutroFreqHz",
        QString::number(m_clientQuindarTone->outroFreqHz()));
    s.setValue("QuindarDurationMs",
        QString::number(m_clientQuindarTone->durationMs()));
    s.setValue("QuindarMorseWpm",
        QString::number(m_clientQuindarTone->morseWpm()));
    s.setValue("QuindarMorsePitchHz",
        QString::number(m_clientQuindarTone->morsePitchHz()));
}

static QString wisdomDir()
{
#ifdef _WIN32
    // Windows: use %APPDATA%/AetherSDR/
    QString dir = QDir::homePath() + "/AppData/Roaming/AetherSDR/";
#else
    // Singular ~/.config/AetherSDR/ — matches AppSettings, the log dir,
    // and the other ConfigLocation users.  Pre-fix this was the
    // double-nested ~/.config/AetherSDR/AetherSDR/ path, which forced an
    // FFTW wisdom regeneration on first launch after the dir unified.
    QString dir = QDir::homePath() + "/.config/AetherSDR/";
#endif
    QDir().mkpath(dir);
    return dir;
}

QString AudioEngine::wisdomFilePath()
{
    return wisdomDir() + "aethersdr_fftw_wisdom";
}

static QString wisdomFileDetailText(const QFileInfo& info)
{
    if (!info.exists()) {
        return QStringLiteral("path=\"%1\"")
            .arg(QDir::toNativeSeparators(info.absoluteFilePath()));
    }

    return QStringLiteral("path=\"%1\" size=%2B modified=\"%3\"")
        .arg(QDir::toNativeSeparators(info.absoluteFilePath()))
        .arg(info.size())
        .arg(info.lastModified().toString(Qt::ISODateWithMs));
}

static QString wisdomResultText(SpectralNR::WisdomResult result)
{
    switch (result) {
    case SpectralNR::WisdomResult::Ready:     return QStringLiteral("ready");
    case SpectralNR::WisdomResult::Generated: return QStringLiteral("generated");
    case SpectralNR::WisdomResult::Cancelled: return QStringLiteral("cancelled");
    case SpectralNR::WisdomResult::Failed:    return QStringLiteral("failed");
    }
    return QStringLiteral("unknown");
}

static void logNr2WisdomLines(const QStringList& lines, bool warning)
{
    for (const QString& line : lines) {
        if (warning) {
            qCWarning(lcAudioSummary).noquote() << line;
        } else {
            qCInfo(lcAudioSummary).noquote() << line;
        }
    }
}

static void logNr2WisdomSummary(const QString& context)
{
#ifndef HAVE_FFTW3
    QStringList lines;
    lines << QStringLiteral("Audio NR2 wisdom summary:")
          << QStringLiteral("  context=%1 status=unavailable action=runtime-plans reason=\"built without FFTW3\"")
                 .arg(context);
    logNr2WisdomLines(lines, false);
#else
    const QString directory = wisdomDir();
    const QString path = directory + "aethersdr_fftw_wisdom";
    const QFileInfo info(path);

    QString status;
    QString action;
    bool warn = false;

    if (!info.exists()) {
        status = QStringLiteral("missing");
        action = QStringLiteral("train-on-first-enable");
    } else if (!info.isFile()) {
        status = QStringLiteral("invalid");
        action = QStringLiteral("discard-and-regenerate-on-first-enable");
        warn = true;
    } else if (SpectralNR::loadWisdom(directory.toStdString())) {
        status = QStringLiteral("valid");
        action = QStringLiteral("use-cached-wisdom");
    } else {
        status = QStringLiteral("invalid-or-stale");
        action = QStringLiteral("discard-and-regenerate-on-first-enable");
        warn = true;
    }

    QStringList lines;
    lines << QStringLiteral("Audio NR2 wisdom summary:")
          << QStringLiteral("  context=%1 status=%2 action=%3")
                 .arg(context, status, action)
          << QStringLiteral("  %1").arg(wisdomFileDetailText(info));

    logNr2WisdomLines(lines, warn);
    if (warn) {
        qCWarning(lcAudio).noquote()
            << QStringLiteral("AudioEngine: NR2 FFTW wisdom %1; %2 %3")
                   .arg(status, action, wisdomFileDetailText(info));
    }
#endif
}

static void logNr2WisdomGenerationSummary(SpectralNR::WisdomResult result)
{
    const QFileInfo info(AudioEngine::wisdomFilePath());
    QStringList lines;
    lines << QStringLiteral("Audio NR2 wisdom generation summary:")
          << QStringLiteral("  result=%1").arg(wisdomResultText(result))
          << QStringLiteral("  %1").arg(wisdomFileDetailText(info));

    logNr2WisdomLines(lines, result == SpectralNR::WisdomResult::Failed);
}

static void applyNr2Settings(SpectralNR& nr2)
{
    const Nr2SettingsModel::Config config =
        Nr2SettingsModel::instance().config();
    nr2.setGainMax(config.gainMax);
    nr2.setGainFloor(config.gainFloor);
    nr2.setGainSmooth(config.gainSmooth);
    nr2.setQspp(config.qspp);
    nr2.setGainMethod(config.gainMethod);
    nr2.setNpeMethod(config.npeMethod);
    nr2.setAeFilter(config.aeFilter);
    nr2.setPost2Run(config.post2Run);
    nr2.setPost2Factor(config.post2Factor);
    nr2.setPost2Nlevel(config.post2Nlevel);
    nr2.setPost2TaperHz(config.post2TaperHz);
    nr2.setPost2DecaySeconds(config.post2DecaySeconds);
}

// RN2's only user-adjustable parameter. The TX (ProcessedMono) instance is
// deliberately NOT fed this: the dry mix exists so RX gaps between phrases do
// not go dead, which is meaningless for a mic pre-amp.
static void applyRn2Settings(RNNoiseFilter& rn2)
{
    rn2.setDryMix(Rn2SettingsModel::instance().config().rxDryMix);
}

static void copyNr2Settings(const SpectralNR& source, SpectralNR& target)
{
    target.setGainMax(source.gainMax());
    target.setGainFloor(source.gainFloor());
    target.setGainSmooth(source.gainSmooth());
    target.setQspp(source.qspp());
    target.setGainMethod(source.gainMethod());
    target.setNpeMethod(source.npeMethod());
    target.setAeFilter(source.aeFilter());
    target.setPost2Run(source.post2Run());
    target.setPost2Factor(source.post2Factor());
    target.setPost2Nlevel(source.post2Nlevel());
    target.setPost2TaperHz(source.post2TaperHz());
    target.setPost2DecaySeconds(source.post2DecaySeconds());
}

#ifdef HAVE_SPECBLEACH
static void applyNr4SettingsFromAppSettings(SpecbleachFilter& nr4)
{
    auto& s = AppSettings::instance();
    nr4.setReductionAmount(s.value("NR4ReductionAmount", "10.0").toFloat());
    nr4.setSmoothingFactor(s.value("NR4SmoothingFactor", "0.0").toFloat());
    nr4.setWhiteningFactor(s.value("NR4WhiteningFactor", "0.0").toFloat());
    nr4.setAdaptiveNoise(s.value("NR4AdaptiveNoise", "True").toString() == "True");
    nr4.setNoiseEstimationMethod(s.value("NR4NoiseEstimationMethod", "0").toInt());
    nr4.setMaskingDepth(s.value("NR4MaskingDepth", "0.50").toFloat());
    nr4.setSuppressionStrength(
        s.value("NR4SuppressionStrength", "0.50").toFloat());
}

static void copyNr4Settings(const SpecbleachFilter& source,
                            SpecbleachFilter& target)
{
    target.setReductionAmount(source.reductionAmount());
    target.setSmoothingFactor(source.smoothingFactor());
    target.setWhiteningFactor(source.whiteningFactor());
    target.setAdaptiveNoise(source.adaptiveNoise());
    target.setNoiseEstimationMethod(source.noiseEstimationMethod());
    target.setMaskingDepth(source.maskingDepth());
    target.setSuppressionStrength(source.suppressionStrength());
}
#endif

#ifdef HAVE_DFNR
static void applyDfnrSettingsFromAppSettings(DeepFilterFilter& dfnr)
{
    auto& s = AppSettings::instance();
    dfnr.setAttenLimit(s.value("DfnrAttenLimit", "100").toFloat());
    dfnr.setPostFilterBeta(s.value("DfnrPostFilterBeta", "0.0").toFloat());
}

static void copyDfnrSettings(const DeepFilterFilter& source,
                             DeepFilterFilter& target)
{
    target.setAttenLimit(source.attenLimit());
    target.setPostFilterBeta(source.postFilterBeta());
}
#endif

bool AudioEngine::needsWisdomGeneration()
{
#ifndef HAVE_FFTW3
    return false;
#else
    const QString path = wisdomFilePath();
    if (!QFile::exists(path)) {
        logNr2WisdomSummary(QStringLiteral("NR2 enable preflight"));
        return true;
    }

    if (!SpectralNR::loadWisdom(wisdomDir().toStdString())) {
        logNr2WisdomSummary(QStringLiteral("NR2 enable preflight"));
        return true;
    }

    return false;
#endif
}

namespace {

// True while another thread holds either FFTW planner lock. Never called with
// one of them held by this thread (try_lock on an owned std::mutex is UB).
bool fftwPlannerHeldElsewhere()
{
    for (std::mutex* m : {&fftwPlannerMutex(), &fftwfPlannerMutex()}) {
        if (!m->try_lock()) {
            return true;
        }
        m->unlock();
    }
    return false;
}

} // namespace

bool AudioEngine::joinThreadWhilePlannerBusy(QThread& thread, int idleBudgetMs,
                                             const char* phase)
{
    constexpr int kSliceMs = 250;
    constexpr qint64 kLogEveryMs = 5000;
    QElapsedTimer elapsed;
    elapsed.start();
    qint64 nextLogMs = kLogEveryMs;
    int idleMs = 0;
    while (!thread.wait(kSliceMs)) {
        if (fftwPlannerHeldElsewhere()) {
            idleMs = 0;
            if (elapsed.elapsed() >= nextLogMs) {
                QMessageLogger(__FILE__, __LINE__, Q_FUNC_INFO, "aether.shutdown").info()
                    .noquote().nospace()
                    << "phase=" << phase << " event=waiting planner=held elapsed_ms="
                    << elapsed.elapsed();
                nextLogMs += kLogEveryMs;
            }
        } else if ((idleMs += kSliceMs) >= idleBudgetMs) {
            return false;
        }
    }
    return true;
}

SpectralNR::WisdomResult AudioEngine::generateWisdom(
    SpectralNR::WisdomProgressCb progress,
    SpectralNR::WisdomCancelCb shouldCancel)
{
    const auto result = SpectralNR::generateWisdom(wisdomDir().toStdString(),
                                                   std::move(progress),
                                                   std::move(shouldCancel));
    logNr2WisdomGenerationSummary(result);
    return result;
}

void AudioEngine::setNr2Enabled(bool on)
{
    if (on && m_rxBypassActive) {
        emit nr2EnabledChanged(false);
        return;
    }
    if (m_nr2Enabled == on) return;
    std::unique_lock<std::recursive_mutex> lock(m_dspMutex);
    ++m_dspConfigurationGeneration;
    m_rxBuffer.clear();
    m_rxPackets.clear();
    m_rxOutputBuffer.clear();
    m_kiwiSdrRxBuffer.clear();
    m_kiwiSdrRxPackets.clear();
    m_kiwiSdrOutputBuffer.clear();
    m_kiwiSdrRxResampler.reset();
    m_kiwiSdrRxResamplerR.reset();
    m_nr2Output.clear();
    m_kiwiSdrNr2Output.clear();
    m_kiwiSdrPrebuffering.store(kiwiSdrAudioActive(),
                                std::memory_order_relaxed);
    for (const auto& source : m_externalKiwiSources) {
        if (!source) {
            continue;
        }
        source->rxBuffer.clear();
        source->rxPackets.clear();
        source->outputBuffer.clear();
        source->nr2Output.clear();
        source->rxResampler.reset();
        source->rxResamplerR.reset();
        source->prebuffering = externalKiwiSourceProcessing(*source);
    }
    if (on) {
        // Disable all other NR modes — they're mutually exclusive
        if (m_rn2Enabled)  setRn2Enabled(false);
        if (m_nr4Enabled)  setNr4Enabled(false);
        if (m_dfnrEnabled) setDfnrEnabled(false);
        if (m_nvAfxEnabled) setNvAfxEnabled(false);
        if (m_nnrEnabled)  setNnrEnabled(false);
        if (m_mnrEnabled)  setMnrEnabled(false);
        // Wisdom should already be generated by MainWindow::enableNr2WithWisdom().
        // Import only here: full wisdom generation can take minutes and must
        // never run on the audio worker thread.
#ifdef HAVE_FFTW3
        if (!SpectralNR::loadWisdom(wisdomDir().toStdString()))
            qCWarning(lcAudio) << "AudioEngine: NR2 FFTW wisdom unavailable on enable;"
                               << "using runtime FFTW_MEASURE plans";
#endif
        m_nr2 = createNr2Filter(
            QStringLiteral("main RX"),
            m_mainSourceLegacyNr2.load(std::memory_order_relaxed), m_rxProducerRate.load());
        if (!m_nr2) {
            emit nr2EnabledChanged(false);
            return;
        }
        // Restore the feature-owned NR2 configuration.
        applyNr2Settings(*m_nr2);
        m_nr2Enabled = true;
    } else {
        m_nr2Enabled = false;
        m_nr2.reset();
        m_kiwiSdrNr2.reset();
        for (const auto& source : m_externalKiwiSources) {
            if (!source) {
                continue;
            }
            source->nr2.reset();
            source->nr2Output.clear();
            source->outputBuffer.clear();
            source->rxResampler.reset();
            source->rxResamplerR.reset();
            source->prebuffering = externalKiwiSourceProcessing(*source);
        }
    }
    lock.unlock();
    if (on) {
        scheduleAllKiwiDspStateInitialization();
    }
    qCDebug(lcAudio) << "AudioEngine: NR2" << (on ? "enabled" : "disabled");
    emit nr2EnabledChanged(on);
}

void AudioEngine::setRn2DryMix(float value)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_rn2) m_rn2->setDryMix(value);
    if (m_kiwiSdrRn2) m_kiwiSdrRn2->setDryMix(value);
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->rn2) {
            source->rn2->setDryMix(value);
        }
    }
}

void AudioEngine::setNr2GainMax(float v)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nr2) m_nr2->setGainMax(v);
    if (m_kiwiSdrNr2) m_kiwiSdrNr2->setGainMax(v);
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr2) {
            source->nr2->setGainMax(v);
        }
    }
}

void AudioEngine::setNr2GainFloor(float v)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nr2) m_nr2->setGainFloor(v);
    if (m_kiwiSdrNr2) m_kiwiSdrNr2->setGainFloor(v);
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr2) {
            source->nr2->setGainFloor(v);
        }
    }
}

void AudioEngine::setNr2Qspp(float v)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nr2) m_nr2->setQspp(v);
    if (m_kiwiSdrNr2) m_kiwiSdrNr2->setQspp(v);
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr2) {
            source->nr2->setQspp(v);
        }
    }
}

void AudioEngine::setNr2GainSmooth(float v)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nr2) m_nr2->setGainSmooth(v);
    if (m_kiwiSdrNr2) m_kiwiSdrNr2->setGainSmooth(v);
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr2) {
            source->nr2->setGainSmooth(v);
        }
    }
}

void AudioEngine::setNr2GainMethod(int m)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nr2) m_nr2->setGainMethod(m);
    if (m_kiwiSdrNr2) m_kiwiSdrNr2->setGainMethod(m);
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr2) {
            source->nr2->setGainMethod(m);
        }
    }
}

void AudioEngine::setNr2NpeMethod(int m)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nr2) m_nr2->setNpeMethod(m);
    if (m_kiwiSdrNr2) m_kiwiSdrNr2->setNpeMethod(m);
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr2) {
            source->nr2->setNpeMethod(m);
        }
    }
}

QJsonObject AudioEngine::nr2RuntimeDiagnostics() const
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    const auto filterSnapshot = [](const SpectralNR* filter) {
        if (!filter) {
            return QJsonObject{{QStringLiteral("present"), false}};
        }
        return QJsonObject{
            {QStringLiteral("present"), true},
            {QStringLiteral("gainMethod"), filter->gainMethod()},
            {QStringLiteral("npeMethod"), filter->npeMethod()},
            {QStringLiteral("aeFilter"), filter->aeFilter()},
            {QStringLiteral("gainMax"), filter->gainMax()},
            {QStringLiteral("gainFloor"), filter->gainFloor()},
            {QStringLiteral("gainSmooth"), filter->gainSmooth()},
            {QStringLiteral("qspp"), filter->qspp()},
            {QStringLiteral("fftSize"), filter->fftSize()},
            {QStringLiteral("transientResetCount"),
                static_cast<double>(filter->transientResetCount())},
            {QStringLiteral("noiseEstimateResetCount"),
                static_cast<double>(filter->noiseEstimateResetCount())},
            {QStringLiteral("legacyGainMethods"),
                filter->usesLegacyGainMethods()},
        };
    };

    QJsonArray externalKiwi;
    for (const auto& source : m_externalKiwiSources) {
        if (!source) {
            continue;
        }
        QJsonObject snapshot = filterSnapshot(source->nr2.get());
        snapshot[QStringLiteral("sourceId")] = source->id;
        externalKiwi.append(snapshot);
    }

    return QJsonObject{
        {QStringLiteral("main"), filterSnapshot(m_nr2.get())},
        {QStringLiteral("legacyKiwi"), filterSnapshot(m_kiwiSdrNr2.get())},
        {QStringLiteral("externalKiwi"), externalKiwi},
    };
}

void AudioEngine::setNr2AeFilter(bool on)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nr2) m_nr2->setAeFilter(on);
    if (m_kiwiSdrNr2) m_kiwiSdrNr2->setAeFilter(on);
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr2) {
            source->nr2->setAeFilter(on);
        }
    }
}

void AudioEngine::applyNr2Post2Settings()
{
    const Nr2SettingsModel::Config config = Nr2SettingsModel::instance().config();
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    const auto push = [&config](SpectralNR* nr2) {
        if (!nr2) {
            return;
        }
        nr2->setPost2Run(config.post2Run);
        nr2->setPost2Factor(config.post2Factor);
        nr2->setPost2Nlevel(config.post2Nlevel);
        nr2->setPost2TaperHz(config.post2TaperHz);
        nr2->setPost2DecaySeconds(config.post2DecaySeconds);
    };
    push(m_nr2.get());
    push(m_kiwiSdrNr2.get());
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr2) {
            push(source->nr2.get());
        }
    }
}

void AudioEngine::setMainSourceLegacyNr2(bool legacy)
{
    const bool previous =
        m_mainSourceLegacyNr2.exchange(legacy, std::memory_order_relaxed);
    if (previous == legacy) {
        return;
    }
    qCInfo(lcAudio).noquote()
        << "AudioEngine: main-source NR2 geometry ->"
        << (legacy ? "original 256/2 (demo)" : "1024/4 (real radio)");
    // If NR2 is live, rebuild so the main filter picks up the new geometry now.
    if (m_nr2Enabled.load(std::memory_order_relaxed)) {
        setNr2Enabled(false);
        setNr2Enabled(true);
    }
}


#ifdef HAVE_SPECBLEACH

void AudioEngine::setNr4Enabled(bool on)
{
    if (on && m_rxBypassActive) {
        emit nr4EnabledChanged(false);
        return;
    }
    if (m_nr4Enabled == on) return;
    std::unique_lock<std::recursive_mutex> lock(m_dspMutex);
    ++m_dspConfigurationGeneration;
    if (on) {
        if (m_nr2Enabled)  setNr2Enabled(false);
        if (m_rn2Enabled)  setRn2Enabled(false);
        if (m_dfnrEnabled) setDfnrEnabled(false);
        if (m_nvAfxEnabled) setNvAfxEnabled(false);
        if (m_nnrEnabled)  setNnrEnabled(false);
        if (m_mnrEnabled)  setMnrEnabled(false);
        m_nr4 = createNr4Filter(QStringLiteral("Flex"), m_rxProducerRate.load());
        if (!m_nr4) {
            m_nr4.reset();
            emit nr4EnabledChanged(false);
            return;
        }
        applyNr4SettingsFromAppSettings(*m_nr4);
        m_nr4Enabled = true;
    } else {
        m_nr4Enabled = false;
        m_nr4.reset();
        m_kiwiSdrNr4.reset();
        for (const auto& source : m_externalKiwiSources) {
            if (source) {
                source->nr4.reset();
            }
        }
    }
    lock.unlock();
    if (on) {
        scheduleAllKiwiDspStateInitialization();
    }
    qCDebug(lcAudio) << "AudioEngine: NR4" << (on ? "enabled" : "disabled");
    emit nr4EnabledChanged(on);
}

void AudioEngine::setNr4ReductionAmount(float dB)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nr4) {
        m_nr4->setReductionAmount(dB);
    }
    if (m_kiwiSdrNr4) {
        m_kiwiSdrNr4->setReductionAmount(dB);
    }
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr4) {
            source->nr4->setReductionAmount(dB);
        }
    }
}
void AudioEngine::setNr4SmoothingFactor(float pct)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nr4) {
        m_nr4->setSmoothingFactor(pct);
    }
    if (m_kiwiSdrNr4) {
        m_kiwiSdrNr4->setSmoothingFactor(pct);
    }
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr4) {
            source->nr4->setSmoothingFactor(pct);
        }
    }
}
void AudioEngine::setNr4WhiteningFactor(float pct)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nr4) {
        m_nr4->setWhiteningFactor(pct);
    }
    if (m_kiwiSdrNr4) {
        m_kiwiSdrNr4->setWhiteningFactor(pct);
    }
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr4) {
            source->nr4->setWhiteningFactor(pct);
        }
    }
}
void AudioEngine::setNr4AdaptiveNoise(bool on)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nr4) {
        m_nr4->setAdaptiveNoise(on);
    }
    if (m_kiwiSdrNr4) {
        m_kiwiSdrNr4->setAdaptiveNoise(on);
    }
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr4) {
            source->nr4->setAdaptiveNoise(on);
        }
    }
}
void AudioEngine::setNr4NoiseEstimationMethod(int m)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nr4) {
        m_nr4->setNoiseEstimationMethod(m);
    }
    if (m_kiwiSdrNr4) {
        m_kiwiSdrNr4->setNoiseEstimationMethod(m);
    }
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr4) {
            source->nr4->setNoiseEstimationMethod(m);
        }
    }
}
void AudioEngine::setNr4MaskingDepth(float v)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nr4) {
        m_nr4->setMaskingDepth(v);
    }
    if (m_kiwiSdrNr4) {
        m_kiwiSdrNr4->setMaskingDepth(v);
    }
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr4) {
            source->nr4->setMaskingDepth(v);
        }
    }
}
void AudioEngine::setNr4SuppressionStrength(float v)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nr4) {
        m_nr4->setSuppressionStrength(v);
    }
    if (m_kiwiSdrNr4) {
        m_kiwiSdrNr4->setSuppressionStrength(v);
    }
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nr4) {
            source->nr4->setSuppressionStrength(v);
        }
    }
}
#else // !HAVE_SPECBLEACH — stubs
void AudioEngine::setNr4Enabled(bool on) { if (on) emit nr4EnabledChanged(false); }
void AudioEngine::setNr4ReductionAmount(float) {}
void AudioEngine::setNr4SmoothingFactor(float) {}
void AudioEngine::setNr4WhiteningFactor(float) {}
void AudioEngine::setNr4AdaptiveNoise(bool) {}
void AudioEngine::setNr4NoiseEstimationMethod(int) {}
void AudioEngine::setNr4MaskingDepth(float) {}
void AudioEngine::setNr4SuppressionStrength(float) {}
#endif // HAVE_SPECBLEACH

// MNR (macOS MMSE-Wiener noise reduction)
bool AudioEngine::isMnrSupported()
{
#ifdef Q_OS_MACOS
    return true;
#else
    return false;
#endif
}

void AudioEngine::setMnrEnabled(bool on)
{
#ifndef Q_OS_MACOS
    if (on) {
        emit mnrEnabledChanged(false);
    }
    return;
#else
    if (on && m_rxBypassActive) {
        emit mnrEnabledChanged(false);
        return;
    }
    if (m_mnrEnabled == on) return;
    std::unique_lock<std::recursive_mutex> lock(m_dspMutex);
    ++m_dspConfigurationGeneration;
    if (on) {
        // Disable all other noise-reduction modes — they're mutually exclusive
        if (m_nr2Enabled)  setNr2Enabled(false);
        if (m_rn2Enabled)  setRn2Enabled(false);
        if (m_nr4Enabled)  setNr4Enabled(false);
        if (m_dfnrEnabled) setDfnrEnabled(false);
        if (m_nvAfxEnabled) setNvAfxEnabled(false);
        if (m_nnrEnabled)  setNnrEnabled(false);
        // Restore strength from settings (default 1.0 = full suppression)
        m_mnrStrength.store(std::clamp(
            AppSettings::instance().value("MnrStrength", "1.00").toFloat(), 0.0f, 1.0f));
        m_mnr = createMnrFilter(QStringLiteral("Flex"), m_rxProducerRate.load());
        if (!m_mnr) {
            m_mnr.reset();
            emit mnrEnabledChanged(false);
            return;
        }
        m_mnrEnabled = true;
    } else {
        m_mnrEnabled = false;
        m_mnr.reset();
        m_kiwiSdrMnr.reset();
        for (const auto& source : m_externalKiwiSources) {
            if (source) {
                source->mnr.reset();
            }
        }
    }
    lock.unlock();
    if (on) {
        scheduleAllKiwiDspStateInitialization();
    }
    emit mnrEnabledChanged(on);
#endif
}

void AudioEngine::setMnrStrength(float normalized)
{
    m_mnrStrength.store(std::clamp(normalized, 0.0f, 1.0f));
    AppSettings::instance().setValue("MnrStrength",
        QString::number(m_mnrStrength.load(), 'f', 2));
#ifdef __APPLE__
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_mnr) {
        m_mnr->setStrength(m_mnrStrength.load());
    }
    if (m_kiwiSdrMnr) {
        m_kiwiSdrMnr->setStrength(m_mnrStrength.load());
    }
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->mnr) {
            source->mnr->setStrength(m_mnrStrength.load());
        }
    }
#endif
}

float AudioEngine::mnrStrength() const
{
    return m_mnrStrength.load();
}

void AudioEngine::setRn2Enabled(bool on)
{
    if (on && m_rxBypassActive) {
        emit rn2EnabledChanged(false);
        return;
    }
    if (m_rn2Enabled == on) return;
    std::unique_lock<std::recursive_mutex> lock(m_dspMutex);
    ++m_dspConfigurationGeneration;
    if (on) {
        // Disable all other NR modes — they're mutually exclusive
        if (m_nr2Enabled)  setNr2Enabled(false);
        if (m_nr4Enabled)  setNr4Enabled(false);
        if (m_dfnrEnabled) setDfnrEnabled(false);
        if (m_nvAfxEnabled) setNvAfxEnabled(false);
        if (m_nnrEnabled)  setNnrEnabled(false);
        if (m_mnrEnabled)  setMnrEnabled(false);
        m_rn2 = createRn2Filter(QStringLiteral("Flex"), m_rxProducerRate.load());
        if (!m_rn2) {
            m_rn2.reset();
            emit rn2EnabledChanged(false);
            return;
        }
        m_rn2Enabled = true;
    } else {
        m_rn2Enabled = false;
        m_rn2.reset();
        m_kiwiSdrRn2.reset();
        for (const auto& source : m_externalKiwiSources) {
            if (source) {
                source->rn2.reset();
            }
        }
    }
    lock.unlock();
    if (on) {
        scheduleAllKiwiDspStateInitialization();
    }
    qCDebug(lcAudio) << "AudioEngine: RN2 (RNNoise)" << (on ? "enabled" : "disabled");
    emit rn2EnabledChanged(on);
}

// ─── NNR (WDSP 2.2.0 neural noise reduction) ──────────────────────────────────
// Unconditional, unlike DFNR/MNR/BNR: all four trained models are compiled
// into the vendored WDSP, so there is no library to locate and no GPU to
// require. The voice slots attenuate a steady carrier ~28 dB, so the main RX
// moves to the CW-trained slots while rxModeCw() is set; keep NNR off the
// digital modes and the data path.

void AudioEngine::setNnrEnabled(bool on)
{
    if (on && m_rxBypassActive) {
        emit nnrEnabledChanged(false);
        return;
    }
    if (m_nnrEnabled == on) return;
    std::unique_lock<std::recursive_mutex> lock(m_dspMutex);
    ++m_dspConfigurationGeneration;
    if (on) {
        // Disable all other NR modes — they're mutually exclusive
        if (m_nr2Enabled)  setNr2Enabled(false);
        if (m_rn2Enabled)  setRn2Enabled(false);
        if (m_nr4Enabled)  setNr4Enabled(false);
        if (m_dfnrEnabled) setDfnrEnabled(false);
        if (m_nvAfxEnabled) setNvAfxEnabled(false);
        if (m_mnrEnabled)  setMnrEnabled(false);
        m_nnrStrength.store(NnrSettings::strength());
        const int slot = nnrMainRxSlot();
        m_nnrAppliedSlot.store(slot);
        m_nnr = createNnrFilter(QStringLiteral("main RX"), slot, m_rxProducerRate.load());
        if (!m_nnr) {
            m_nnr.reset();
            emit nnrEnabledChanged(false);
            return;
        }
        // WDSP reports the slot it actually selected, which differs from the
        // request when a build has no model there.
        m_nnrAppliedSlot.store(m_nnr->modelSlot());
        m_nnrEnabled = true;
    } else {
        m_nnrEnabled = false;
        m_nnr.reset();
        // Off, the field reports the slot the next enable will seed with.
        m_nnrAppliedSlot.store(nnrMainRxSlot());
        m_kiwiSdrNnr.reset();
        for (const auto& source : m_externalKiwiSources) {
            if (source) {
                source->nnr.reset();
            }
        }
    }
    lock.unlock();
    if (on) {
        scheduleAllKiwiDspStateInitialization();
    }
    qCDebug(lcAudio) << "AudioEngine: NNR" << (on ? "enabled" : "disabled");
    emit nnrEnabledChanged(on);
}

void AudioEngine::setNnrStrength(int strength)
{
    const int clamped = std::clamp(strength, 0, 100);
    m_nnrStrength.store(clamped);
    NnrSettings::setStrength(clamped);
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nnr) {
        m_nnr->setStrength(clamped);
    }
    if (m_kiwiSdrNnr) {
        m_kiwiSdrNnr->setStrength(clamped);
    }
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nnr) {
            source->nnr->setStrength(clamped);
        }
    }
}

void AudioEngine::applyNnrTuning()
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    const auto push = [](NnrFilter* f) {
        if (!f) {
            return;
        }
        f->setAlpha(NnrSettings::alpha());
        f->setAlphaKnee(NnrSettings::alphaKnee());
        f->setTau(NnrSettings::tau());
        f->setMaxGain(NnrSettings::maxGain());
        f->setSmoothing(NnrSettings::smoothAttackMs(), NnrSettings::smoothReleaseMs());
    };
    push(m_nnr.get());
    push(m_kiwiSdrNnr.get());
    for (const auto& source : m_externalKiwiSources) {
        if (source) {
            push(source->nnr.get());
        }
    }
}

void AudioEngine::setNnrModel(int choice)
{
    const int requested = std::clamp(choice, 0, 1);
    NnrSettings::setModel(requested);
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    // The legacy Kiwi path has no assigned slice, so it stays on the voice
    // slot; managed sources follow their own slice's CW flag.
    if (m_kiwiSdrNnr) {
        m_kiwiSdrNnr->setModel(requested);
    }
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nnr) {
            source->nnr->setModel(Nnr::modelSlotFor(requested, source->cwMode));
        }
    }
    applyNnrMainRxSlot();
}

void AudioEngine::setRxModeCw(bool cw)
{
    if (m_rxModeIsCw.exchange(cw, std::memory_order_acq_rel) == cw) {
        return;
    }
    // m_nnr is guarded by m_dspMutex, which the GUI thread must not wait on.
    QMetaObject::invokeMethod(this, [this]() {
        std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
        applyNnrMainRxSlot();
    });
}

// Caller holds m_dspMutex.
void AudioEngine::applyNnrMainRxSlot()
{
    const int slot = nnrMainRxSlot();
    if (m_nnr) {
        m_nnr->setModel(slot);
        // Reports the slot in use, not the one wanted: WDSP can refuse a slot
        // this build has no model for. The switch lands on the audio thread,
        // so this reads the previous slot until the RX path republishes it
        // after the next processed block.
        m_nnrAppliedSlot.store(m_nnr->modelSlot());
    } else {
        m_nnrAppliedSlot.store(slot);
    }
}

// ─── RN2 — TX path (mic pre-amp) ──────────────────────────────────────────────
// The filter is constructed under m_dspMutex on the first enable and kept for
// the engine's lifetime; TxVoiceProcessor holds the enable flag and the
// published pointer.  No mutual-exclusion with other TX-side NR because there
// is none — RN2 is the only neural denoiser on the mic path today.
// Persistence is via the AetherialTubePreampTx nested-JSON key.

bool AudioEngine::rn2TxEnabled() const
{
    return m_txVoiceProcessor->rnnoiseEnabled();
}

void AudioEngine::setRn2TxEnabled(bool on)
{
    if (rn2TxEnabled() == on) return;
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (on) {
        // Construct once and retain for this engine's lifetime. Publishing a
        // raw pointer that the audio thread dereferences every block and then
        // freeing it on disable is what produced the RN2 SIGSEGV twice.
        // Clearing the association first narrows the window but cannot close
        // it: a block that has already loaded the pointer is still inside
        // process48kStereo() when the destructor would run, and this setter
        // holds m_dspMutex — which processRxAudioData() also takes — so it
        // cannot wait on the audio thread to drain without deadlocking.
        // Retaining one filter removes the failure mode instead of racing it.
        if (!m_rn2Tx) {
            m_rn2Tx = std::make_unique<RNNoiseFilter>(
                RNNoiseFilter::OutputMode::ProcessedMono,
                RNNoiseFilter::RateDomain::Native48k);
        }
        if (!m_rn2Tx->isValid()) {
            qCWarning(lcAudio) << "AudioEngine: RN2 TX rnnoise_create() failed — disabling";
            m_txVoiceProcessor->setRnnoise(nullptr);
            m_rn2Tx.reset();
            emit rn2TxEnabledChanged(false);
            return;
        }
        // Each enable starts from a defined state, but not by resetting the
        // filter here: after a quick off/on, a block that loaded the pointer
        // before the disable can still be inside it. The voice processor
        // clears it on its own thread before the next block uses it.
        m_txVoiceProcessor->requestRnnoiseReset();
        m_txVoiceProcessor->setRnnoise(m_rn2Tx.get());
        m_txVoiceProcessor->setRnnoiseEnabled(true);
    } else {
        m_txVoiceProcessor->setRnnoiseEnabled(false);
        // Unpublish only; the filter stays alive. An audio block racing this
        // either sees nullptr and skips RN2, or sees the old pointer and runs
        // through a filter that is still valid. Neither can touch freed memory.
        m_txVoiceProcessor->setRnnoise(nullptr);
    }
    saveAetherialTubePreampTxSettings();
    qCDebug(lcAudio) << "AudioEngine: RN2 TX (RNNoise mic pre-amp)" << (on ? "enabled" : "disabled");
    emit rn2TxEnabledChanged(on);
}

QJsonObject AudioEngine::opusTxPacingDiagnostics() const
{
    return QJsonObject{
        {QStringLiteral("queueDepth"), m_opusTxPacer.queueDepth()},
        {QStringLiteral("maxQueueDepth"), m_opusTxPacer.maxQueueDepth()},
        {QStringLiteral("packetsSent"),
         static_cast<double>(m_opusTxPacer.packetsSent())},
        {QStringLiteral("catchUpPackets"),
         static_cast<double>(m_opusTxPacer.catchUpPackets())},
        {QStringLiteral("droppedPackets"),
         static_cast<double>(m_opusTxPacer.droppedPackets())},
    };
}

// ─── DFNR (DeepFilterNet3 neural noise reduction) ────────────────────────────

#ifdef HAVE_DFNR

void AudioEngine::setDfnrEnabled(bool on)
{
    if (on && m_rxBypassActive) {
        emit dfnrEnabledChanged(false);
        return;
    }
    if (m_dfnrEnabled == on) return;
    std::unique_lock<std::recursive_mutex> lock(m_dspMutex);
    ++m_dspConfigurationGeneration;
    if (on) {
        // Mutual exclusion with all other NR modes
        if (m_nr2Enabled)  setNr2Enabled(false);
        if (m_rn2Enabled)  setRn2Enabled(false);
        if (m_nr4Enabled)  setNr4Enabled(false);
        if (m_mnrEnabled)  setMnrEnabled(false);
        if (m_nvAfxEnabled) setNvAfxEnabled(false);
        if (m_nnrEnabled)  setNnrEnabled(false);
        m_dfnr = createDfnrFilter(QStringLiteral("Flex"), m_rxProducerRate.load());
        if (!m_dfnr) {
            m_dfnr.reset();
            emit dfnrEnabledChanged(false);
            return;
        }
        applyDfnrSettingsFromAppSettings(*m_dfnr);
        m_dfnrEnabled = true;
    } else {
        m_dfnrEnabled = false;
        m_dfnr.reset();
        m_kiwiSdrDfnr.reset();
        for (const auto& source : m_externalKiwiSources) {
            if (source) {
                source->dfnr.reset();
            }
        }
    }
    lock.unlock();
    if (on) {
        scheduleAllKiwiDspStateInitialization();
    }
    qCDebug(lcAudio) << "AudioEngine: DFNR (DeepFilterNet3)" << (on ? "enabled" : "disabled");
    emit dfnrEnabledChanged(on);
}

void AudioEngine::setDfnrAttenLimit(float db)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_dfnr) {
        m_dfnr->setAttenLimit(db);
    }
    if (m_kiwiSdrDfnr) {
        m_kiwiSdrDfnr->setAttenLimit(db);
    }
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->dfnr) {
            source->dfnr->setAttenLimit(db);
        }
    }
}

float AudioEngine::dfnrAttenLimit() const
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    return m_dfnr ? m_dfnr->attenLimit() : 100.0f;
}

void AudioEngine::setDfnrPostFilterBeta(float beta)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_dfnr) {
        m_dfnr->setPostFilterBeta(beta);
    }
    if (m_kiwiSdrDfnr) {
        m_kiwiSdrDfnr->setPostFilterBeta(beta);
    }
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->dfnr) {
            source->dfnr->setPostFilterBeta(beta);
        }
    }
}

#else // !HAVE_DFNR — stubs
void AudioEngine::setDfnrEnabled(bool) {}
void AudioEngine::setDfnrAttenLimit(float) {}
float AudioEngine::dfnrAttenLimit() const { return 100.0f; }
void AudioEngine::setDfnrPostFilterBeta(float) {}
#endif // HAVE_DFNR

// ─── NVIDIA AFX GPU denoiser (optional, runtime-loaded) ──────────────────────

bool AudioEngine::isBnrAvailable()
{
#ifdef HAVE_NVIDIA_AFX
    return NvidiaAfxFilter::isPackPresent();
#else
    return false;
#endif
}

#ifdef HAVE_NVIDIA_AFX

void AudioEngine::setNvAfxEnabled(bool on)
{
    if (on && m_rxBypassActive) {
        emit nvAfxEnabledChanged(false);
        return;
    }
    if (m_nvAfxEnabled == on) return;
    std::unique_lock<std::recursive_mutex> lock(m_dspMutex);
    ++m_dspConfigurationGeneration;
    if (on) {
        // Mutual exclusion with all other NR modes
        if (m_nr2Enabled)  setNr2Enabled(false);
        if (m_rn2Enabled)  setRn2Enabled(false);
        if (m_nr4Enabled)  setNr4Enabled(false);
        if (m_dfnrEnabled) setDfnrEnabled(false);
        if (m_nvAfxEnabled) setNvAfxEnabled(false);
        if (m_nnrEnabled)  setNnrEnabled(false);
        if (m_mnrEnabled)  setMnrEnabled(false);
        m_nvAfx = createNvAfxFilter(QStringLiteral("Flex"), m_rxProducerRate.load());
        if (!m_nvAfx) {
            m_nvAfx.reset();
            emit nvAfxEnabledChanged(false);
            return;
        }
        m_nvAfx->setIntensity(NvidiaBnrSettings::intensity());
        m_nvAfxEnabled = true;
    } else {
        m_nvAfxEnabled = false;
        m_nvAfx.reset();
        m_kiwiSdrNvAfx.reset();
        for (const auto& source : m_externalKiwiSources) {
            if (source) {
                source->nvAfx.reset();
            }
        }
    }
    lock.unlock();
    if (on) {
        scheduleAllKiwiDspStateInitialization();
    }
    qCDebug(lcAudio) << "AudioEngine: NVIDIA AFX denoiser" << (on ? "enabled" : "disabled");
    emit nvAfxEnabledChanged(on);
}

void AudioEngine::setNvAfxIntensity(float ratio)
{
    std::lock_guard<std::recursive_mutex> lock(m_dspMutex);
    if (m_nvAfx) {
        m_nvAfx->setIntensity(ratio);
    }
    if (m_kiwiSdrNvAfx) {
        m_kiwiSdrNvAfx->setIntensity(ratio);
    }
    for (const auto& source : m_externalKiwiSources) {
        if (source && source->nvAfx) {
            source->nvAfx->setIntensity(ratio);
        }
    }
}

#else // !HAVE_NVIDIA_AFX — stubs
void AudioEngine::setNvAfxEnabled(bool) {}
void AudioEngine::setNvAfxIntensity(float) {}
#endif // HAVE_NVIDIA_AFX

void AudioEngine::processNr2(const QByteArray& stereoPcm,
                             RxDspSource source,
                             ExternalRxAudioSourceState* externalSource)
{
    const int totalFloats = stereoPcm.size() / static_cast<int>(sizeof(float));
    const int stereoFrames = totalFloats / 2;
    const auto* src = reinterpret_cast<const float*>(stereoPcm.constData());
    SpectralNR* nr2 = externalSource
        ? externalSource->nr2.get()
        : (source == RxDspSource::KiwiSdr ? m_kiwiSdrNr2.get() : m_nr2.get());
    QByteArray& output = externalSource
        ? externalSource->nr2Output
        : (source == RxDspSource::KiwiSdr ? m_kiwiSdrNr2Output : m_nr2Output);
    if (!nr2) {
        output = stereoPcm;
        return;
    }

    // Each channel gets its own NR2 estimate and mask. Flex remote_audio_rx
    // is already a radio-mixed stereo stream, so the channels carry the
    // per-slice balance (#4035) and, for a hard-panned diversity pair, two
    // antennas whose noise floors have nothing in common.
    processNr2Stereo(*nr2, src, stereoFrames, output);
}

void AudioEngine::processNr2Stereo(SpectralNR& nr2,
                                   const float* src,
                                   int stereoFrames,
                                   QByteArray& output)
{
    // Hard-clamp to ±1.0: if gainMax was tuned above 1.0 (not recommended),
    // unclamped samples would cause digital crackling at the audio sink (#1507).
    const int outBytes = stereoFrames * 2 * static_cast<int>(sizeof(float));
    output.resize(outBytes);
    auto* dst = reinterpret_cast<float*>(output.data());
    nr2.processStereo(src, dst, stereoFrames);
    for (int i = 0; i < stereoFrames * 2; ++i) {
        dst[i] = std::clamp(dst[i], -1.0f, 1.0f);
    }
}

QByteArray AudioEngine::applyBoost(const QByteArray& pcm, float gain) const
{
    const int nSamples = static_cast<int>(pcm.size() / sizeof(int16_t));
    const auto* src = reinterpret_cast<const int16_t*>(pcm.constData());
    QByteArray out(pcm.size(), Qt::Uninitialized);
    auto* dst = reinterpret_cast<int16_t*>(out.data());
    for (int i = 0; i < nSamples; ++i) {
        float s = src[i] * gain;
        // Soft clamp to avoid harsh digital clipping
        if (s > 32767.0f) s = 32767.0f;
        else if (s < -32767.0f) s = -32767.0f;
        dst[i] = static_cast<int16_t>(s);
    }
    return out;
}

float AudioEngine::computeRMS(const QByteArray& pcm) const
{
    const int samples = pcm.size() / static_cast<int>(sizeof(float));
    if (samples == 0) return 0.0f;

    const float* data = reinterpret_cast<const float*>(pcm.constData());
    double sum = 0.0;
    for (int i = 0; i < samples; ++i) {
        sum += static_cast<double>(data[i]) * data[i];
    }
    return static_cast<float>(std::sqrt(sum / samples));
}

void AudioEngine::accumulatePcMicMeterInt16Stereo(const QByteArray& int16stereo)
{
    const auto block = TxMicChannelNormalizer::measureInt16StereoLevelBlock(int16stereo);
    if (block.frames <= 0) {
        return;
    }

    m_pcMicPeak = std::max(m_pcMicPeak, block.peak);
    m_pcMicSumSq += block.sumSq;
    m_pcMicSampleCount += block.frames;
    if (m_pcMicSampleCount >= kMicMeterWindowSamples) {
        const float rms = static_cast<float>(std::sqrt(m_pcMicSumSq / m_pcMicSampleCount));
        emit pcMicLevelChanged(TxMicChannelNormalizer::dbfs(m_pcMicPeak),
                               TxMicChannelNormalizer::dbfs(rms));
        m_pcMicPeak = 0.0f;
        m_pcMicSumSq = 0.0;
        m_pcMicSampleCount = 0;
    }
}

void AudioEngine::publishMicCaptureDevice(const QAudioDevice& dev)
{
    m_micCapturePeak = 0.0f;
    m_micCaptureMs = 0.0;
    bool changed = false;
    {
        const QMutexLocker lock(&m_micCaptureDeviceMutex);
        changed = m_micCaptureDevice.id != dev.id();
        m_micCaptureDevice = {dev.id(), dev.description(), m_micCaptureDevice.session + 1};
    }
    if (changed) {
        emit micCaptureDeviceChanged();
    }
}

AudioEngine::MicCaptureDevice AudioEngine::micCaptureDevice() const
{
    const QMutexLocker lock(&m_micCaptureDeviceMutex);
    return m_micCaptureDevice;
}

void AudioEngine::accumulateMicCapturePeak(const QByteArray& canonical, bool float32,
                                           const TxMicChannelNormalizer::Diagnostics& diagnostics)
{
    const int sampleRate = diagnostics.inputSampleRate;
    const int bytesPerSample = float32 ? int(sizeof(float)) : int(sizeof(int16_t));
    const int frames = int(canonical.size() / (2 * bytesPerSample));
    if (frames <= 0 || sampleRate <= 0) {
        return;
    }
    // Capture also runs on receive for the PC-mic meter; a window starts at the key.
    // RADE encodes the microphone even in DAX TX mode.
    const quint32 txEdge = m_micCaptureTxEdge.load(std::memory_order_acquire);
    const bool daxOwnsTx = m_daxTxMode && !m_radeMode.load(std::memory_order_acquire);
    if (txEdge != m_micCaptureTxEdgeSeen || !m_transmitting.load(std::memory_order_acquire)
        || daxOwnsTx || m_txMicHeld.load(std::memory_order_acquire)) {
        m_micCaptureTxEdgeSeen = txEdge;
        m_micCapturePeak = 0.0f;
        m_micCaptureMs = 0.0;
    }
    if (!m_transmitting.load(std::memory_order_acquire) || daxOwnsTx
        || m_txMicHeld.load(std::memory_order_acquire)) {
        return;
    }
    // The canonical block is the transmitted mono, duplicated: read one side, before any gain.
    float peak = 0.0f;
    if (float32) {
        const auto* samples = reinterpret_cast<const float*>(canonical.constData());
        for (int i = 0; i < frames; ++i) {
            peak = std::max(peak, std::fabs(samples[i * 2]));
        }
    } else {
        const auto* samples = reinterpret_cast<const int16_t*>(canonical.constData());
        for (int i = 0; i < frames; ++i) {
            peak = std::max(peak, std::fabs(samples[i * 2] / 32768.0f));
        }
    }
    m_micCapturePeak = std::max(m_micCapturePeak, peak);
    m_micCaptureMs += 1000.0 * frames / sampleRate;
    if (m_micCaptureMs < kMicCaptureWindowMs) {
        return;
    }
    const TxAudioSource source = m_clientTxTestTone && m_clientTxTestTone->isEnabled()
        ? TxAudioSource::EngineGenerated : TxAudioSource::Microphone;
    const MicCaptureDevice device = micCaptureDevice();
    emit micCapturePeakMeasured(TxMicChannelNormalizer::dbfs(m_micCapturePeak),
                                qRound(m_micCaptureMs), source, device.id, device.name,
                                device.session);
    m_micCapturePeak = 0.0f;
    m_micCaptureMs = 0.0;
}

void AudioEngine::logTxInputChannelDiagnostics(const TxMicChannelNormalizer::Diagnostics& diagnostics,
                                               const char* route)
{
    if (!diagnostics.oneSidedStereo) {
        return;
    }

    QElapsedTimer& throttle = (route && std::strcmp(route, "DAX radio") == 0)
        ? m_lastDaxRadioChannelLog
        : m_lastTxMicChannelLog;
    if (throttle.isValid() && throttle.elapsed() < 1000) {
        return;
    }

    if (throttle.isValid())
        throttle.restart();
    else
        throttle.start();

    qCDebug(lcAudio) << "AudioEngine:" << (route ? route : "TX mic")
                     << "one-sided stereo input"
                     << "leftRmsDbfs:" << TxMicChannelNormalizer::dbfs(diagnostics.leftRms)
                     << "rightRmsDbfs:" << TxMicChannelNormalizer::dbfs(diagnostics.rightRms)
                     << "leftPeakDbfs:" << TxMicChannelNormalizer::dbfs(diagnostics.leftPeak)
                     << "rightPeakDbfs:" << TxMicChannelNormalizer::dbfs(diagnostics.rightPeak)
                     << "selected:"
                     << TxMicChannelNormalizer::channelModeName(diagnostics.selectedMode);
}

TxCaptureHealthTracker::CaptureState AudioEngine::txCaptureState(QAudio::State state)
{
    switch (state) {
    case QAudio::ActiveState:    return TxCaptureHealthTracker::CaptureState::Active;
    case QAudio::IdleState:      return TxCaptureHealthTracker::CaptureState::Idle;
    case QAudio::SuspendedState: return TxCaptureHealthTracker::CaptureState::Suspended;
    case QAudio::StoppedState:   return TxCaptureHealthTracker::CaptureState::Stopped;
    }
    return TxCaptureHealthTracker::CaptureState::Stopped;
}

qint64 AudioEngine::txCaptureBufferedBytes() const
{
#ifdef Q_OS_MACOS
    return m_micBuffer ? m_micBuffer->size() : 0;
#else
    return m_micDevice ? m_micDevice->bytesAvailable() : 0;
#endif
}

qint64 AudioEngine::txCaptureBufferCapacityBytes() const
{
    return m_audioSource ? m_audioSource->bufferSize() : 0;
}

qint64 AudioEngine::txCaptureNowMs() const
{
    return m_txCaptureHealthClock.isValid() ? m_txCaptureHealthClock.elapsed() : 0;
}

bool AudioEngine::tciAudioFresh() const
{
    return m_tciAudioTimer.isValid()
        && m_tciAudioTimer.elapsed() < kTciAudioActiveWindowMs;
}

void AudioEngine::observeTxCaptureState(QAudio::State state)
{
    observeTxCaptureState(state, txCaptureBufferedBytes());
}

void AudioEngine::observeTxCaptureState(QAudio::State state, qint64 bufferedBytes)
{
    const TxCaptureHealthTracker::Event event = m_txCaptureHealth.observeState(
        txCaptureState(state), tciAudioFresh(), bufferedBytes);
    if (event != TxCaptureHealthTracker::Event::None) {
        logTxCaptureHealthEvent(event);
    }
}

void AudioEngine::recordTxCaptureLocalTxAttempt()
{
    if (!m_audioSource) {
        return;
    }

    const TxCaptureHealthTracker::Event event = m_txCaptureHealth.recordLocalTxAttempt(
        txCaptureState(m_audioSource->state()),
        m_transmitting.load(std::memory_order_acquire),
        m_daxTxMode.load(std::memory_order_acquire),
        tciAudioFresh(),
        txCaptureBufferedBytes(),
        txCaptureBufferCapacityBytes());
    if (event != TxCaptureHealthTracker::Event::None) {
        logTxCaptureHealthEvent(event);
    }
}

void AudioEngine::noteTxCaptureBacklogDiscard(qint64 discardedBytes)
{
    const TxCaptureHealthTracker::Event event =
        m_txCaptureHealth.recordBacklogDiscard(discardedBytes);
    if (event == TxCaptureHealthTracker::Event::None) {
        return;
    }
    // Dropping stale capture is deliberate, but it means the backend outran the
    // consumer — worth one warning per lifecycle even without the support
    // debug toggle, since it is the symptom the soak test is looking for.
    qCWarning(lcAudio) << "AudioEngine: discarded stale TX capture backlog"
                       << "bytes:" << discardedBytes;
    logTxCaptureHealthEvent(event);
}

void AudioEngine::logTxCaptureHealthEvent(TxCaptureHealthTracker::Event event)
{
    switch (event) {
    case TxCaptureHealthTracker::Event::BufferSaturatedDuringTci:
        logTxCaptureHealthSummary(QStringLiteral("buffer saturated during TCI suppression"), true);
        break;
    case TxCaptureHealthTracker::Event::LocalTxWhileSaturated:
        logTxCaptureHealthSummary(QStringLiteral("local TX with saturated post-TCI capture"), true);
        break;
    case TxCaptureHealthTracker::Event::CaptureBacklogDiscarded:
        logTxCaptureHealthSummary(QStringLiteral("stale capture backlog discarded"), true);
        break;
    case TxCaptureHealthTracker::Event::None:
        break;
    }
}

void AudioEngine::logTxCaptureHealthSummary(const QString& reason, bool anomaly)
{
    // TCI server diagnostics use lcCat today. Keep these support summaries
    // opt-in with the same Help -> Support debug toggle; warnings must not make
    // the capture-health instrumentation default-on by bypassing that choice.
    if (!lcCat().isDebugEnabled()) {
        return;
    }

    const TxCaptureHealthTracker::Snapshot health =
        m_txCaptureHealth.snapshot(txCaptureNowMs());
    if (!anomaly && health.tciSuppressedCallbacks == 0
        && health.fullBufferDuringTciObservations == 0
        && health.idleDuringTciTransitions == 0
        && health.postTciLocalTxWhileSaturated == 0) {
        return;
    }

    const QAudioDevice device = m_inputDevice.isNull()
        ? QMediaDevices::defaultAudioInput()
        : m_inputDevice;

    AudioSummaryLogger::TxCaptureHealthSummary summary;
    summary.reason = reason;
    summary.deviceDescription = device.description();
    summary.state = m_audioSource
        ? audioStateName(m_audioSource->state())
        : QStringLiteral("Stopped");
    summary.error = m_audioSource
        ? audioErrorName(m_audioSource->error())
        : QStringLiteral("NoError");
    summary.lifecycleMs = health.lifecycleMs;
    summary.bufferedBytes = txCaptureBufferedBytes();
    summary.bufferCapacityBytes = txCaptureBufferCapacityBytes();
    summary.lastMicReadAgeMs = health.lastMicReadAgeMs;
    summary.tciSuppressedCallbacks = health.tciSuppressedCallbacks;
    summary.suppressedBufferPeakBytes = health.suppressedBufferPeakBytes;
    summary.fullBufferDuringTciObservations = health.fullBufferDuringTciObservations;
    summary.idleDuringTciTransitions = health.idleDuringTciTransitions;
    summary.postTciLocalTxWhileSaturated = health.postTciLocalTxWhileSaturated;
    summary.sourceWasActive = health.sourceWasActive;
    summary.saturationObserved = health.saturationObserved;
    AudioSummaryLogger::logTxCaptureHealth(summary, anomaly);
}

// ─── TX stream ────────────────────────────────────────────────────────────────

bool AudioEngine::startTxStream(const QHostAddress& radioAddress, quint16 radioPort)
{
    if (m_audioSource) return true;  // already running

    // WASAPI silent-open recovery (#2929). If the previous open was driven by
    // the silence watchdog, m_txSilentOpenRetryArmed is true; consume it here
    // and stay on the ladder. A fresh (non-watchdog) start rewinds to stage 0,
    // which re-enables the whole recovery budget.
    const bool isWatchdogRetry = m_txSilentOpenRetryArmed;
    m_txSilentOpenRetryArmed = false;
    if (!isWatchdogRetry) {
        m_txOpenStage = 0;
    }
    m_txReceivedAnyBytes = false;

    m_txAddress = radioAddress;
    m_txPort    = radioPort;
    m_txPacketCount = 0;
    m_txAccumulator.clear();
    m_txMicChannelState.reset();
    m_lastTxMicChannelLog.invalidate();

    // Seed values only — every platform branch below overrides format, rate and
    // channel count from its own ladder, so nothing here survives negotiation.
    // Int16 is no longer the assumed mic format: Windows and Linux lead with
    // Float32 so the 48 kHz float voice strip is fed without a round trip, and
    // macOS keeps Int16 (AudioFormatNegotiator::formatOrder). The negotiated
    // value is recorded in m_txInputFormat.
    QAudioFormat fmt;
    fmt.setSampleRate(DEFAULT_SAMPLE_RATE);
    fmt.setChannelCount(2);
    fmt.setSampleFormat(QAudioFormat::Int16);
    QAudioDevice dev = QMediaDevices::defaultAudioInput();
    bool txFallbackOccurred = false;
    QStringList txFallbackReasons;
    QStringList txFormatAttempts;
    const auto noteTxFallback = [&txFallbackOccurred, &txFallbackReasons](const QString& reason) {
        txFallbackOccurred = true;
        if (!reason.isEmpty() && !txFallbackReasons.contains(reason)) {
            txFallbackReasons << reason;
        }
    };
    const auto noteTxAttempt = [&txFormatAttempts](const QAudioFormat& format) {
        const QString attempt = formatAudioAttempt(format.sampleRate(),
                                                  format.channelCount(),
                                                  format.sampleFormat());
        if (!txFormatAttempts.contains(attempt)) {
            txFormatAttempts << attempt;
        }
    };
    if (!m_inputDevice.isNull()) {
        const auto inputs = QMediaDevices::audioInputs();
        if (devicePresent(inputs, m_inputDevice)) {
            dev = m_inputDevice;
        } else {
            qCWarning(lcAudio) << "AudioEngine: saved input device is unavailable, using the system default input instead";
            noteTxFallback(QStringLiteral("saved input unavailable -> system default"));
            m_inputDevice = QAudioDevice{};
        }
    }

    const bool inputDeviceMissing = dev.isNull();
    if (m_txInputDeviceMissing.exchange(inputDeviceMissing) != inputDeviceMissing) {
        emit txInputDeviceMissingChanged(inputDeviceMissing);
    }
    if (inputDeviceMissing) {
        qCWarning(lcAudio) << "AudioEngine: no audio input device available";
        return false;
    }
    publishMicCaptureDevice(dev);

    qCDebug(lcAudio) << "AudioEngine: input device caps:"
        << dev.minimumSampleRate() << "-" << dev.maximumSampleRate() << "Hz"
        << dev.minimumChannelCount() << "-" << dev.maximumChannelCount() << "ch";

    // Negotiate the TX mic input format via the consolidated factory (#3306).
    // The mic is captured as Int16; the factory supplies the per-OS rate ladder
    // in ONE place (macOS preferred/HAL-native-rate-first to dodge the silent
    // 48k-open trap #2930 and the Bluetooth-HFP native rate #2615; Linux native
    // 24k). We walk it preferring stereo across all rates then mono, preserving
    // the existing channel fallback.
    bool formatFound = false;
#ifdef Q_OS_WIN
    // Windows WASAPI shared mode handles rate conversion transparently, but Qt's
    // isFormatSupported() returns false for many valid devices (Voicemeeter,
    // FlexRadio DAX). Default to 48kHz and let WASAPI handle the rate. Clamp the
    // channel count to the device's maximumChannelCount() so mono-only USB PnP
    // mics open as mono on the first attempt — opening them stereo silently
    // returns a non-null QIODevice that delivers zero bytes (#2929). This path
    // already matches the factory's Windows policy (force 48k + probe-at-open);
    // migrating its mono-clamp onto the wrapper is a separate, soakable step.
    constexpr int preferredTxRate = 48000;
    fmt.setSampleRate(48000);
    // Ask WASAPI for Float, its shared-mode currency; if refused, the ladder walks
    // Int16. Rate, format and channel count come from one forward-only cursor
    // (AudioFormatNegotiator::TxOpenCursor): stage 0 is the normal open and records
    // the maximumChannelCount() clamp; a null open advances it inline below and a
    // non-null/no-data open advances it from the watchdog, so a tuple observed
    // silent is never retried.
    const int maxCh = dev.maximumChannelCount();
    if (!isWatchdogRetry) {
        m_txSilentOpenInitialChannels = (maxCh > 0 && maxCh < 2) ? 1 : 2;
    }
    AudioFormatNegotiator::TxOpenCursor txOpenCursor(
        m_txSilentOpenInitialChannels, m_txOpenStage);
    const auto seedAttempt = txOpenCursor.attempt();
    fmt.setSampleRate(seedAttempt.rate);
    fmt.setSampleFormat(
        seedAttempt.fmt == AudioFormatNegotiator::SampleFmt::Int16
            ? QAudioFormat::Int16
            : QAudioFormat::Float);
    fmt.setChannelCount(seedAttempt.channels);
    if (txOpenCursor.stage() > 0) {
        noteTxFallback(
            QStringLiteral("TX open recovery stage %1 -> %2Hz %3ch %4 (#2929)")
                .arg(txOpenCursor.stage())
                .arg(seedAttempt.rate)
                .arg(seedAttempt.channels)
                .arg(AudioSummaryLogger::sampleFormatName(fmt.sampleFormat())));
    }
    noteTxAttempt(fmt);
    formatFound = true;
#else
    bool txBluetoothHfp = false;
    int  txPreferredOverride = 0;
#ifdef Q_OS_MACOS
    // CoreAudio-HAL detection the factory can't derive from QAudioDevice: if this
    // is a Bluetooth-HFP capture route, put its native low rate first (#2615).
    if (const auto nativeRate = macBluetoothNativeInputRate(dev)) {
        txBluetoothHfp = true;
        txPreferredOverride = *nativeRate;
    }
#endif
    const QList<QAudioFormat> txLadder = AudioDeviceNegotiator::formatLadder(
        dev, AudioFormatNegotiator::Direction::Input,
        AudioFormatNegotiator::ResamplerPolicy::PreservePan,
        AudioFormatNegotiator::hostTargetOs(), DEFAULT_SAMPLE_RATE,
        txBluetoothHfp, txPreferredOverride);
    const int preferredTxRate = txLadder.isEmpty() ? 48000 : txLadder.first().sampleRate();
    for (int channels : {2, 1}) {
        for (const QAudioFormat& cand : txLadder) {
            // Honour the rung's sample format instead of forcing Int16. The
            // ladder already ranks Float32 first for the TX voice strip on the
            // platforms this is measured on; dropping every non-Int16 rung here
            // is what previously made FormatPreference::Float32First unreachable.
            fmt.setChannelCount(channels);
            fmt.setSampleRate(cand.sampleRate());
            fmt.setSampleFormat(cand.sampleFormat());
            noteTxAttempt(fmt);
            if (dev.isFormatSupported(fmt)) {
                formatFound = true;
                break;
            }
        }
        if (formatFound) break;
    }
#endif

    if (!formatFound) {
        qCWarning(lcAudio) << "AudioEngine: input device supports no usable format"
            << "(tried preferred platform rates, stereo and mono)";
        logAudioOpenFailure(QStringLiteral("TX source"),
                            QStringLiteral("QAudioSource"),
                            dev,
                            txFormatAttempts,
                            QStringLiteral("input device supports no usable TX format"),
                            txFallbackReasons);
        return false;
    }
    if (fmt.sampleRate() != preferredTxRate || fmt.channelCount() != 2) {
        noteTxFallback(QStringLiteral("negotiated %1Hz %2ch instead of preferred %3Hz stereo")
                           .arg(fmt.sampleRate())
                           .arg(fmt.channelCount())
                           .arg(preferredTxRate));
    }

    qCInfo(lcAudio) << "AudioEngine: selected TX input format:"
        << fmt.sampleRate() << "Hz" << fmt.channelCount() << "ch"
        << AudioSummaryLogger::sampleFormatName(fmt.sampleFormat());

    // Record the negotiated device format. Voice normalizes directly to the
    // 48 kHz DSP island; the legacy 24 kHz resampler below is retained only
    // for the separate RADE branch.
    // ONE place that turns a negotiated format into engine state. It used to
    // be two — here, and again inside the Windows null-open fallback loop —
    // and a rung reached by the fallback path has to end up in byte-identical
    // state to the same rung reached by the initial open, or a watchdog
    // restart lands somewhere subtly different from where it left off.
    const auto applyNegotiatedFormat = [this](const QAudioFormat& f) -> bool {
        m_txInputRate = f.sampleRate();
        m_txInputChannels = f.channelCount();
        m_txInputFormat = f.sampleFormat();
        m_txInputMono = (m_txInputChannels == 1);
        m_radeTxNeedsResample = (m_txInputRate != DEFAULT_SAMPLE_RATE);
        // The RADE path's polyphase resampler for high-quality conversion.
        if (m_radeTxNeedsResample) {
            m_txResampler = std::make_unique<Resampler>(m_txInputRate, DEFAULT_SAMPLE_RATE, 16384);
        } else {
            m_txResampler.reset();
        }
        return m_txVoiceProcessor->prepare(m_txInputRate, 16384);
    };

    if (!applyNegotiatedFormat(fmt)) {
        qCWarning(lcAudio) << "AudioEngine: failed to prepare 48 kHz TX voice processor"
                           << "for input rate" << m_txInputRate;
        return false;
    }

    qCDebug(lcAudio) << "AudioEngine: TX input device:" << dev.description()
             << "id:" << dev.id()
             << "rate:" << fmt.sampleRate() << "ch:" << fmt.channelCount()
             << "voice normalize to 48k:"
             << (m_txInputRate != TxVoiceProcessor::kDspRate)
             << "RADE resample to 24k:" << m_radeTxNeedsResample;

#ifdef Q_OS_MACOS
    // macOS: QAudioSource pull mode broken — use push mode with QBuffer
    const quint64 txLifecycleGeneration = ++m_txLifecycleGeneration;
    m_micBuffer = new QBuffer(this);
    m_micBuffer->open(QIODevice::ReadWrite);
    m_audioSource = new QAudioSource(dev, fmt, this);
    m_audioSource->start(m_micBuffer);

    if (m_audioSource->state() == QAudio::StoppedState) {
        const QString error = audioErrorName(m_audioSource->error());
        qCWarning(lcAudio) << "AudioEngine: failed to start audio source";
        logAudioOpenFailure(QStringLiteral("TX source"),
                            QStringLiteral("QAudioSource"),
                            dev,
                            txFormatAttempts,
                            QStringLiteral("QAudioSource stopped immediately after start (%1)").arg(error),
                            txFallbackReasons);
        delete m_audioSource; m_audioSource = nullptr;
        delete m_micBuffer; m_micBuffer = nullptr;
        return false;
    }

    // Poll push-mode buffer
    m_txPollTimer = new QTimer(this);
    m_txPollTimer->setInterval(5);
    connect(m_txPollTimer, &QTimer::timeout, this, &AudioEngine::onTxAudioReady);
    m_txPollTimer->start();

    // Guard against CoreAudio silently stopping the source after extended
    // runtime (~16h). Detect the silent stop, pause the timer, and restart
    // cleanly so onTxAudioReady never touches a stale m_micBuffer. (#1149)
    connect(m_audioSource, &QAudioSource::stateChanged, this,
            [this, txLifecycleGeneration](QAudio::State state) {
        if (state != QAudio::StoppedState) {
            return;
        }
        if (txLifecycleGeneration != m_txLifecycleGeneration) {
            return;
        }
        if (!m_audioSource || !m_txPollTimer) {
            return;  // intentional stop already handled
        }

        const QAudio::Error error = m_audioSource->error();
        m_txPollTimer->stop();
        if (error != QAudio::NoError) {
            qCWarning(lcAudio) << "AudioEngine: QAudioSource stopped with error, not auto-restarting TX"
                               << error;
            QMetaObject::invokeMethod(this, [this]() {
                if (m_audioSource) {
                    stopTxStream();
                }
            }, Qt::QueuedConnection);
            return;
        }

        const qint64 runtimeMs = m_txSourceStartTime.isValid() ? m_txSourceStartTime.elapsed() : 0;
        if (!m_txSourceStartTime.isValid() || runtimeMs < kTxAutoRestartMinRuntimeMs) {
            qCWarning(lcAudio) << "AudioEngine: QAudioSource stopped too soon, not auto-restarting TX"
                               << runtimeMs << "ms";
            QMetaObject::invokeMethod(this, [this]() {
                if (m_audioSource) {
                    stopTxStream();
                }
            }, Qt::QueuedConnection);
            return;
        }

        QHostAddress addr = m_txAddress;
        quint16 port = m_txPort;
        QMetaObject::invokeMethod(this, [this, addr, port]() {
            qCWarning(lcAudio) << "AudioEngine: QAudioSource stopped silently (#1149), restarting TX";
            stopTxStream();
            startTxStream(addr, port);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
#else
    // Linux/Windows: pull mode works fine
    m_audioSource = new QAudioSource(dev, fmt, this);
    m_micDevice = m_audioSource->start();
    if (!m_micDevice) {
        const QString firstError = audioErrorName(m_audioSource->error());
        qCWarning(lcAudio) << "AudioEngine: failed to open audio source at"
                           << fmt.sampleRate() << "Hz" << fmt.channelCount() << "ch"
                           << "error:" << m_audioSource->error()
                           << "device:" << dev.description();
#ifdef Q_OS_WIN
        // Windows: WASAPI may reject our negotiated format at open time.
        // Advance the SAME cursor the watchdog advances, rather than starting a
        // second, independent rate ladder — that duplication is what let a null
        // open at the recovery ladder's last stage restart at 48 kHz Float
        // stereo, a tuple already observed silent, with no watchdog budget left
        // (round-3 review of PR #5017). A null open and a no-data open are the
        // same statement about a rung, so they take the same transition.
        delete m_audioSource; m_audioSource = nullptr;
        while (txOpenCursor.advance()) {
            const auto next = txOpenCursor.attempt();
            fmt.setSampleRate(next.rate);
            fmt.setChannelCount(next.channels);
            fmt.setSampleFormat(
                next.fmt == AudioFormatNegotiator::SampleFmt::Int16
                    ? QAudioFormat::Int16
                    : QAudioFormat::Float);
            noteTxAttempt(fmt);
            m_audioSource = new QAudioSource(dev, fmt, this);
            m_micDevice = m_audioSource->start();
            if (!m_micDevice) {
                delete m_audioSource; m_audioSource = nullptr;
                continue;
            }
            if (!applyNegotiatedFormat(fmt)) {
                // A rung that cannot prepare is a rung that does not work.
                // Advance past it exactly as a null open does, so it can never
                // be the one the watchdog is later told it is sitting on.
                qCWarning(lcAudio)
                    << "AudioEngine: failed to prepare 48 kHz TX voice processor"
                    << "for fallback input rate" << next.rate;
                delete m_audioSource;
                m_audioSource = nullptr;
                m_micDevice = nullptr;
                continue;
            }
            qCInfo(lcAudio) << "AudioEngine: TX source opened at fallback stage"
                            << txOpenCursor.stage()
                            << next.rate << "Hz" << next.channels << "ch"
                            << AudioSummaryLogger::sampleFormatName(fmt.sampleFormat());
            noteTxFallback(QStringLiteral("initial TX source open failed -> stage %1: %2Hz %3ch %4")
                               .arg(txOpenCursor.stage())
                               .arg(next.rate)
                               .arg(next.channels)
                               .arg(AudioSummaryLogger::sampleFormatName(fmt.sampleFormat())));
            break;
        }
        if (!m_micDevice) {
            qCWarning(lcAudio) << "AudioEngine: all TX source formats failed";
            logAudioOpenFailure(QStringLiteral("TX source"),
                                QStringLiteral("QAudioSource"),
                                dev,
                                txFormatAttempts,
                                QStringLiteral("QAudioSource::start failed for all TX formats (initial %1)")
                                    .arg(firstError),
                                txFallbackReasons);
            return false;
        }
#else
        logAudioOpenFailure(QStringLiteral("TX source"),
                            QStringLiteral("QAudioSource"),
                            dev,
                            txFormatAttempts,
                            QStringLiteral("QAudioSource::start returned null (%1)").arg(firstError),
                            txFallbackReasons);
        delete m_audioSource; m_audioSource = nullptr;
        return false;
#endif
    }
    connect(m_micDevice, &QIODevice::readyRead, this, &AudioEngine::onTxAudioReady);

#ifdef Q_OS_WIN
    // WASAPI silent-open watchdog (#2929): some USB mics accept an unsupported open
    // (stereo, or Float on an Int16 endpoint) and then deliver zero bytes. If no
    // bytes arrive in 1.5 s, advance the same TxOpenCursor the null-open walk uses;
    // armed only while the cursor has a next rung.
    if (txOpenCursor.hasNext()) {
        const quint64 watchdogGen = m_txLifecycleGeneration;
        const QHostAddress watchdogAddr = m_txAddress;
        const quint16 watchdogPort = m_txPort;
        const int nextStage = txOpenCursor.stage() + 1;
        const AudioFormatNegotiator::TxOpenAttempt nextAttempt =
            txOpenCursor.ladder().at(nextStage);
        QTimer::singleShot(1500, this,
                           [this, watchdogGen, watchdogAddr, watchdogPort,
                            nextStage, nextAttempt]() {
            if (!m_audioSource) return;
            if (watchdogGen != m_txLifecycleGeneration) return;
            if (!TxCaptureHealthTracker::openIsSilent(txCaptureState(m_audioSource->state()),
                                                      m_txReceivedAnyBytes,
                                                      txCaptureBufferedBytes())) {
                return;
            }
            qCWarning(lcAudio) << "AudioEngine: TX source opened but produced no bytes in 1.5 s — "
                                  "retrying (WASAPI silent open, #2929)"
                               << "rate:" << m_txInputRate
                               << "ch:" << m_txInputChannels
                               << "-> stage" << nextStage
                               << nextAttempt.rate << "Hz"
                               << AudioFormatNegotiator::toString(nextAttempt.fmt)
                               << nextAttempt.channels << "ch";
            QMetaObject::invokeMethod(this, [this, watchdogGen, watchdogAddr, watchdogPort,
                                             nextStage]() {
                if (!m_audioSource || watchdogGen != m_txLifecycleGeneration) return;
                m_txOpenStage = nextStage;
                m_txSilentOpenRetryArmed = true;
                stopTxStream();
                startTxStream(watchdogAddr, watchdogPort);
            }, Qt::QueuedConnection);
        });
    } else {
        // Terminal rung. The mic is open and may simply never speak, and until
        // now that end state was completely silent in the logs too: no
        // watchdog, no warning, a QAudioSource delivering nothing. Say so
        // once, so the failure is diagnosable instead of merely inaudible.
        const quint64 exhaustedGen = m_txLifecycleGeneration;
        QTimer::singleShot(1500, this, [this, exhaustedGen]() {
            if (!m_audioSource) return;
            if (exhaustedGen != m_txLifecycleGeneration) return;
            if (!TxCaptureHealthTracker::openProducedNothing(m_txReceivedAnyBytes,
                                                             txCaptureBufferedBytes())) {
                return;
            }
            qCWarning(lcAudio)
                << "AudioEngine: TX source produced no bytes in 1.5 s and the open "
                   "ladder is exhausted — capture is silent, no retry left (#2929)"
                << "rate:" << m_txInputRate
                << "ch:" << m_txInputChannels
                << "format:" << AudioSummaryLogger::sampleFormatName(m_txInputFormat);
        });
    }
#endif
#endif

    m_txCaptureHealthClock.restart();
    m_txCaptureHealth.reset(txCaptureState(m_audioSource->state()));
    QAudioSource* const observedSource = m_audioSource;
    connect(observedSource, &QAudioSource::stateChanged, this,
            [this, observedSource](QAudio::State state) {
        if (observedSource != m_audioSource) {
            return;
        }
        observeTxCaptureState(state);
    }, Qt::QueuedConnection);

    m_txSourceStartTime.restart();
    qCWarning(lcAudio) << "AudioEngine: TX stream started ->" << radioAddress.toString()
             << ":" << radioPort << "streamId:" << Qt::hex << m_txStreamId
             << Qt::dec << "device:" << dev.description() << "id:" << dev.id()
             << "rate:" << m_txInputRate << "ch:" << m_txInputChannels
             << "voice normalize to 48k:"
             << (m_txInputRate != TxVoiceProcessor::kDspRate)
             << "RADE resample to 24k:" << m_radeTxNeedsResample;
    AudioSummaryLogger::TxSourceSummary summary;
    summary.deviceDescription = dev.description();
    summary.sampleRate = m_txInputRate;
    summary.channelCount = m_txInputChannels;
    summary.sampleFormat = fmt.sampleFormat();
    summary.normalizingTo48k =
        (m_txInputRate != TxVoiceProcessor::kDspRate);
    summary.radeResamplingTo24k = m_radeTxNeedsResample;
    summary.fallbackOccurred = txFallbackOccurred;
    summary.fallbackReason = txFallbackReasons.join(QStringLiteral("; "));
    AudioSummaryLogger::logTxSource(summary);
    return true;
}

bool AudioEngine::voiceProcessorRunning() const
{
    return !isDaxTxMode() && !isRadeMode()
        && TxCoordinator::monotonicMs() < m_voiceActiveUntil.load();
}

void AudioEngine::stopTxStream()
{
    m_voiceActiveUntil.store(0);
    if (m_audioSource) {
        logTxCaptureHealthSummary(QStringLiteral("source lifecycle ended"), false);
    }
    ++m_txLifecycleGeneration;
#ifdef Q_OS_MACOS
    QTimer* pollTimer = m_txPollTimer;
    m_txPollTimer = nullptr;
    QBuffer* micBuffer = m_micBuffer;
    m_micBuffer = nullptr;
#endif
    QAudioSource* audioSource = m_audioSource;
    m_audioSource = nullptr;
    m_micDevice = nullptr;

#ifdef Q_OS_MACOS
    if (pollTimer) {
        pollTimer->stop();
        delete pollTimer;
    }
#endif
    if (audioSource) {
        // Guard: calling stop() on an already-stopped QAudioSource on macOS causes
        // AudioOutputUnitStop to dereference a stale CoreAudio device handle,
        // producing EXC_ARM_DA_ALIGN / EXC_BAD_ACCESS (#1059).
        if (audioSource->state() != QAudio::StoppedState) {
            audioSource->stop();
        }
        delete audioSource;
    }
#ifdef Q_OS_MACOS
    if (micBuffer) {
        delete micBuffer;
    }
#endif
    m_txSocket.close();
    m_txAccumulator.clear();
    m_txFloatAccumulator.clear();
    m_txResampler.reset();
    m_txInputChannels = 2;
    m_txInputMono = false;
    m_txInputRate = DEFAULT_SAMPLE_RATE;
    m_txInputFormat = QAudioFormat::Int16;
    m_radeTxNeedsResample = false;
    m_txMicChannelState.reset();
    m_lastTxMicChannelLog.invalidate();
    m_txSourceStartTime.invalidate();
}

void AudioEngine::setCwKeyDown(bool down, std::chrono::steady_clock::time_point when)
{
    // Drive the audible sidetone and the recorder-sidetone generator together so
    // the recording's CW envelope matches what the operator hears/sends. Both
    // setKeyDown()s are lock-free atomics, safe to call from the keyer threads.
    if (m_cwSidetone)       m_cwSidetone->setKeyDown(down, when);
    if (m_cwRecordSidetone) m_cwRecordSidetone->setKeyDown(down, when);
    // Latch that this TX over is a CW over (our keyer fired in a CW mode). The
    // record pump gates on this so it captures CW but not voice/DAX/tune overs
    // that never key the sidetone. Aged out by the pump (cwLatchShouldAge),
    // NOT on the radio TX→RX edge — break-in drops that edge in every gap
    // (#4281). The mode gate is load-bearing: sendCwKey has no mode gate, so
    // key edges arrive here during voice overs too (a brushed paddle, a
    // key-line glitch), and those must not claim the recorder.
    if (down && m_txModeIsCw.load(std::memory_order_acquire)) {
        m_cwKeyedThisOver.store(true, std::memory_order_release);
        // If our transmission is already up — attributed to us and not a tune
        // carrier — this over has transmitted. The other direction, the
        // interlock rising after the first element, is handled in
        // setRadioTransmitting, because the radio's edge lags the key by a few ms.
        if (cwOverTxActive(m_radioTransmitting.load(std::memory_order_acquire),
                           m_radioTxOwnedByUs.load(std::memory_order_acquire),
                           m_tuneActive.load(std::memory_order_acquire))) {
            m_cwOverHadTx.store(true, std::memory_order_release);
        }
    }
    // Stamp both edges: the over ends a fixed number of dit units after the LAST
    // edge, not key-down (#4281). Stamp the scheduled `when` that both sidetone
    // generators render at (#4890), not wall-clock delivery, so load can't stretch
    // the hang past its 8-unit budget. Unscheduled callers pass now().
    m_cwLastKeyEdgeNs.store(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            when.time_since_epoch()).count(),
        std::memory_order_release);
}

// ── CW-sidetone record pump (#2539) ──────────────────────────────────────────
// CW has no mic-driven onTxAudioReady, so the recorder's TX side would be silent
// during CW. This free-running audio-thread timer renders our local sidetone to
// the recorder while the radio is keyed for CW. It feeds a COPY destined only for
// the recorder — it never touches the radio TX path.

void AudioEngine::startCwRecordPump()
{
    if (m_cwRecordPump) return;                  // idempotent
    m_cwRecordPump = new QTimer(this);
    m_cwRecordPump->setInterval(10);             // 10 ms → ~240 frames @ 24 kHz
    connect(m_cwRecordPump, &QTimer::timeout, this, &AudioEngine::onCwRecordPump);
    m_cwRecordPump->start();
}

void AudioEngine::onCwRecordPump()
{
    // Active only when WE are sending CW: radio keyed AND our keyer fired this over
    // (not whether PC mic capture is open; #4281). The over ends once no element has
    // been keyed for the over-hang AND cwOverTxActive (our TX, not tune) is false.
    // The stopwatch runs on the pump tick because under break-in the interlock edge
    // falls in every inter-element gap. Rule and residual: cwLatchShouldAge.
    if (m_cwKeyedThisOver.load(std::memory_order_acquire)) {
        const int64_t lastNs = m_cwLastKeyEdgeNs.load(std::memory_order_acquire);
        const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        if (lastNs != 0
            && cwLatchShouldAge(
                   cwOverTxActive(
                       m_radioTransmitting.load(std::memory_order_acquire),
                       m_radioTxOwnedByUs.load(std::memory_order_acquire),
                       m_tuneActive.load(std::memory_order_acquire)),
                   (nowNs - lastNs) / 1000000LL, cwOverHangMs())) {
            m_cwKeyedThisOver.store(false, std::memory_order_release);
            m_cwOverHadTx.store(false, std::memory_order_release);
            // The over is finished, so its speed override dies with it: the
            // next paddle over sizes the hang from the mirror alone (#4281).
            m_cwOverWpm.store(0, std::memory_order_relaxed);
        }
    }

    const TxRecorderSource src = txRecorderSource();
    const bool active = cwRecordPumpOwnsRecorder(src);

    if (active != m_cwPumpActive) {
        m_cwPumpActive = active;
        if (active) m_cwPumpElapsed.restart();
        // Open/close the recorder's TX gate for CW the same way moxChanged does
        // for voice (the recorder MOX-gates feedTxAudio).
        emit cwRecordingActiveChanged(active);
        if (!active) return;
    }
    if (!active) return;

    // No open recording: QsoRecorder::feedTxAudio would discard every block, so
    // render nothing. Deliberately BELOW the gate signal above, which must keep
    // firing — onMoxChanged is what starts an auto-record, so suppressing it
    // here would stop auto-record from ever triggering on a CW over. Restart the
    // clock so the first render after a start measures its own tick rather than
    // the whole skipped span.
    if (!cwRecordPumpShouldRender(
            src, m_qsoRecordingActive.load(std::memory_order_acquire))) {
        m_cwPumpElapsed.restart();
        return;
    }

    // Frame count from elapsed wall-time so morse timing in the WAV tracks real
    // time despite timer jitter on a busy audio thread.
    const qint64 ns = m_cwPumpElapsed.nsecsElapsed();
    m_cwPumpElapsed.restart();
    int frames = static_cast<int>((ns * DEFAULT_SAMPLE_RATE) / 1000000000LL);
    if (frames <= 0) return;
    frames = std::min(frames, DEFAULT_SAMPLE_RATE / 5);   // clamp 200 ms (stall guard)

    if (m_cwSidetone) m_cwRecordSidetone->setPitchHz(m_cwSidetone->pitchHz());
    m_cwRecordSidetoneScratch.assign(static_cast<size_t>(frames) * 2, 0.0f);
    // process() adds tone when keyed, leaves silence in the inter-element gaps —
    // emit either way so the gaps (and thus the morse spacing) are preserved.
    m_cwRecordSidetone->process(m_cwRecordSidetoneScratch.data(), frames);

    QByteArray pcm;
    pcm.resize(frames * 2 * static_cast<int>(sizeof(int16_t)));
    auto* o16 = reinterpret_cast<int16_t*>(pcm.data());
    for (int i = 0; i < frames * 2; ++i)
        o16[i] = static_cast<int16_t>(
            std::clamp(m_cwRecordSidetoneScratch[static_cast<size_t>(i)] * 32768.0f,
                       -32768.0f, 32767.0f));
    emit cwSidetoneRecordPcmReady(pcm);
}

void AudioEngine::setTxRadioHeldFunctions(quint8 mask)
{
    m_txVoiceProcessor->setRadioHeldFunctions(mask);
}

bool AudioEngine::txRadioHoldsCompression() const
{
    return (m_txVoiceProcessor->radioHeldFunctions() >> txIndex(TxVoiceFunction::Compressor)) & 1u;
}

void AudioEngine::setPcMicGain(int level)
{
    m_txVoiceProcessor->setMicGain(qBound(0, level, 100) / 100.0f);
}

int AudioEngine::pcMicGain() const
{
    return qRound(m_txVoiceProcessor->micGain() * 100.0f);
}

void AudioEngine::onTxAudioReady()
{
    // If a TCI client or the DAX bridge is actively feeding TX audio
    // (feedTciTxAudio / feedDaxTxAudio), step the local mic capture aside.
    // Both producers emit txPacketReady; the higher-rate mic stream would
    // otherwise drown out the TCI tone — particularly visible on macOS,
    // where the default CoreAudio input is a real webcam mic that
    // produces continuous ambient packets. The 200 ms window comfortably
    // covers the 50 ms TCI frame cadence.
    if (tciAudioFresh()) {
        // Sample the unread depth BEFORE the drain below empties it. The
        // Active-to-Idle saturation fallback keys off "state went idle while
        // bytes were still unread", so re-reading it afterwards would report
        // zero every time and silently retire that signal.
        const qint64 bufferedBeforeDrain = txCaptureBufferedBytes();
        const TxCaptureHealthTracker::Event event = m_txCaptureHealth.recordSuppressedCallback(
            bufferedBeforeDrain, txCaptureBufferCapacityBytes());
        if (event != TxCaptureHealthTracker::Event::None) {
            logTxCaptureHealthEvent(event);
        }
        // Capture must keep being consumed while TCI owns TX audio, on every
        // platform — all three backends accumulate, just in different memory.
#ifdef Q_OS_MACOS
        // Push mode: QAudioSource writes into m_micBuffer, which only the
        // unsuppressed path below clears. Left alone it grows for the whole TCI
        // session (~192 KB/s at 48 kHz stereo Int16) — the same multi-GB
        // residue WASAPI builds, except it is our own resident memory, which
        // the Store sandbox is least forgiving about.
        if (m_micBuffer && m_micBuffer->isOpen() && m_micBuffer->pos() > 0) {
            m_micBuffer->buffer().clear();
            m_micBuffer->seek(0);
            m_txCaptureHealth.recordMicRead(txCaptureNowMs());
        }
#else
        // Pull mode: an unread Qt/PipeWire ring stops producing readyRead edges
        // (#4230), and Qt/WASAPI appends every unread block to an unbounded
        // residue. The latter crossed 2 GiB after multi-hour TCI sessions and
        // crashed the Int16 normalizer when local mic processing resumed.
        // Discard one bounded block per callback so neither can accumulate.
        if (m_micDevice) {
            const TxCaptureBuffer::BoundedRead drained =
                TxCaptureBuffer::readLatestBounded(m_micDevice.data(),
                                                   m_txInputChannels,
                                                   txInputBytesPerSample());
            if (drained.deliveredBytes()) {
                m_txCaptureHealth.recordMicRead(txCaptureNowMs());
                // Discarded bytes still prove the endpoint works, which is all the WASAPI
                // silent-open watchdog (#2929) asks; otherwise a working mic reads silent while
                // TCI owns TX audio and the ladder is walked off a good rung.
                m_txReceivedAnyBytes = true;
            }
            if (drained.discardedBytes > 0) {
                noteTxCaptureBacklogDiscard(drained.discardedBytes);
            }
        }
#endif
        if (m_audioSource) {
            observeTxCaptureState(m_audioSource->state(), bufferedBeforeDrain);
        }
        // TCI owns TX audio: the voice processor is not on the path.
        m_voiceActiveUntil.store(0);
        TxChainLatency::publishVoiceProcessorFrames(-1);
        return;
    }
#ifdef Q_OS_MACOS
    if (!m_micBuffer || !m_audioSource) return;
    if (m_audioSource->state() == QAudio::StoppedState) return;
    if (!m_micBuffer->isOpen()) return;
    // A host-modulating backend has no Flex stream id and never will; the
    // audio's destination is the local modulator. See setHostModulation().
    if (!m_hostModulation && m_txStreamId == 0 && m_remoteTxStreamId == 0) return;
    qint64 avail = m_micBuffer->pos();
    if (avail <= 0) return;
    QByteArray data = m_micBuffer->data();
    m_micBuffer->buffer().clear();
    m_micBuffer->seek(0);
    if (data.isEmpty()) return;
    // Push mode has no read to bound: the capture callback keeps appending
    // between 5 ms polls, so a stalled audio thread hands over one block as
    // large as the stall. Apply the same drop-to-latest policy the pull path
    // gets, or a stall past ~1.4 s would produce a block the normalizer refuses
    // as oversized and the whole thing would be dropped instead of the stale
    // part of it.
    {
        const qint64 stale = TxCaptureBuffer::trimToLatestBounded(
            data, m_txInputChannels, txInputBytesPerSample());
        if (stale > 0) {
            noteTxCaptureBacklogDiscard(stale);
        }
    }
#else
    if (!m_micDevice
        || (!m_hostModulation && m_txStreamId == 0 && m_remoteTxStreamId == 0)) return;
    // Drop-to-latest: if a residue survived the drain above, transmit the
    // freshest block rather than walking a backlog of hours-old audio onto the
    // air 1.36 s at a time.
    const TxCaptureBuffer::BoundedRead micRead =
        TxCaptureBuffer::readLatestBounded(m_micDevice.data(), m_txInputChannels,
                                          txInputBytesPerSample());
    if (micRead.discardedBytes > 0) {
        noteTxCaptureBacklogDiscard(micRead.discardedBytes);
    }
    // One evidence rule, asked at every place this device is read: the
    // suppressed drain above uses the same call. A read that only DISCARDED
    // still proves the endpoint delivers, and returning early on an empty
    // block before recording that would leave the same blind spot the
    // suppressed branch had.
    if (micRead.deliveredBytes()) {
        m_txReceivedAnyBytes = true;  // disarms the WASAPI silent-open watchdog (#2929)
    }
    QByteArray data = micRead.block;
    if (data.isEmpty()) return;
#endif

    m_txCaptureHealth.recordMicRead(txCaptureNowMs());

    // Canonicalize immediately after capture: TX voice is logically mono
    // carried as stereo int16, so choose/average the real mic channel before
    // any resampling, RADE/DAX branch, test tone, DSP, gain, limiter, or meter.
    TxMicChannelNormalizer::Diagnostics channelDiagnostics;
    const bool capturedFloat32 = txInputIsFloat32();
    data = capturedFloat32
        ? TxMicChannelNormalizer::canonicalizeFloat32ToMonoStereo(
              data,
              m_txInputChannels,
              m_txInputRate,
              m_txMicChannelMode,
              &m_txMicChannelState,
              &channelDiagnostics)
        : TxMicChannelNormalizer::canonicalizeInt16ToMonoStereo(
              data,
              m_txInputChannels,
              m_txInputRate,
              m_txMicChannelMode,
              &m_txMicChannelState,
              &channelDiagnostics);
    if (data.isEmpty()) {
        if (channelDiagnostics.inputRejected) {
            qCWarning(lcAudio) << "AudioEngine: rejected oversized TX mic block"
                               << "bytes:" << channelDiagnostics.inputBytes
                               << "rate:" << channelDiagnostics.inputSampleRate
                               << "channels:" << channelDiagnostics.inputChannels;
        }
        return;
    }
    logTxInputChannelDiagnostics(channelDiagnostics, "TX mic");
    accumulateMicCapturePeak(data, capturedFloat32, channelDiagnostics);

    // RADE remains a fixed 24 kHz island. Voice skips this block and enters
    // TxVoiceProcessor at the negotiated device rate. Do not call
    // processStereoToStereo() here: that helper would average raw mic L/R and
    // reintroduce the one-sided-channel 6.02 dB loss.
    const bool radeMode = m_radeMode.load(std::memory_order_acquire);

    // RADE is a separate fixed 24 kHz island with its own resampler, gain and
    // metering, all Int16-typed. Rather than thread float through a path this
    // change does not claim to improve, collapse to the canonical Int16 form
    // once, here, and leave every RADE line below byte-identical. The SSB voice
    // strip — the path the 48 kHz float domain exists for — keeps its float.
    if (capturedFloat32 && radeMode) {
        const auto* f = reinterpret_cast<const float*>(data.constData());
        const int samples = data.size() / static_cast<int>(sizeof(float));
        QByteArray i16(samples * static_cast<int>(sizeof(int16_t)), Qt::Uninitialized);
        auto* d = reinterpret_cast<int16_t*>(i16.data());
        for (int i = 0; i < samples; ++i) {
            // A NaN passes std::clamp and its cast is undefined.
            const float v = std::isfinite(f[i]) ? f[i] : 0.0f;
            d[i] = static_cast<int16_t>(
                std::clamp(v * 32768.0f, -32768.0f, 32767.0f));
        }
        data = i16;
    }

    if (radeMode && m_radeTxNeedsResample && m_txResampler) {
        // Convert canonical duplicated int16 stereo → float32 mono for the
        // mono-to-stereo resampler.
        const auto* i16 = reinterpret_cast<const int16_t*>(data.constData());
        const int frames = data.size() / static_cast<int>(2 * sizeof(int16_t));
        QByteArray f32(frames * static_cast<int>(sizeof(float)), Qt::Uninitialized);
        auto* fd = reinterpret_cast<float*>(f32.data());
        for (int i = 0; i < frames; ++i)
            fd[i] = i16[i * 2] / 32768.0f;

        f32 = m_txResampler->processMonoToStereo(
            reinterpret_cast<const float*>(f32.constData()),
            f32.size() / static_cast<int>(sizeof(float)));

        // Convert back to int16 for the rest of the TX path
        const auto* rsrc = reinterpret_cast<const float*>(f32.constData());
        const int rcount = f32.size() / static_cast<int>(sizeof(float));
        if (rcount <= 0) return;
        data.resize(rcount * static_cast<int>(sizeof(int16_t)));
        auto* rdst = reinterpret_cast<int16_t*>(data.data());
        for (int i = 0; i < rcount; ++i) {
            const float v = std::isfinite(rsrc[i]) ? rsrc[i] : 0.0f;
            rdst[i] = static_cast<int16_t>(std::clamp(v * 32768.0f, -32768.0f, 32767.0f));
        }
    }

    // RADE mode: apply client-side gain + meter, then convert int16 → float32
    if (radeMode) {
        // Apply client-side mic gain (same int16 gain path as SSB below)
        const float gain = m_txVoiceProcessor->micGain();
        if (gain < 0.999f) {
            auto* pcm = reinterpret_cast<int16_t*>(data.data());
            int sampleCount = data.size() / static_cast<int>(sizeof(int16_t));
            for (int i = 0; i < sampleCount; ++i) {
                pcm[i] = static_cast<int16_t>(std::clamp(
                    static_cast<int>(pcm[i] * gain), -32768, 32767));
            }
        }
        accumulatePcMicMeterInt16Stereo(data);

        // Gate TX audio on PTT (prevents pre-MOX audio leakage into encoder)
        if (!m_transmitting) return;

        const auto* i16 = reinterpret_cast<const int16_t*>(data.constData());
        const int ns = data.size() / static_cast<int>(sizeof(int16_t));
        QByteArray f32(ns * static_cast<int>(sizeof(float)), Qt::Uninitialized);
        auto* fd = reinterpret_cast<float*>(f32.data());
        for (int i = 0; i < ns; ++i)
            fd[i] = i16[i] / 32768.0f;
        if (m_rawMicrophoneContext.permitsDispatch(TxCoordinator::monotonicMs())) {
            emit txRawPcmReady(f32, m_rawMicrophoneContext);
        }
        return;
    }

    // DAX TX mode: VirtualAudioBridge handles TX audio via feedDaxTxAudio().
    // Don't send mic audio — it would conflict with the DAX stream.
    if (m_daxTxMode) {
        // The voice processor is not on the transmit path now, so its latency
        // is not part of the key-down budget. See TxChainLatency.h.
        m_voiceActiveUntil.store(0);
        TxChainLatency::publishVoiceProcessorFrames(-1);
        return;
    }

    if (m_txMicHeld.load(std::memory_order_acquire)) {
        data.fill('\0');
    }

    // ── Fixed-rate TX voice processor ───────────────────────────────────
    // Canonical mic input enters this seam at the negotiated device rate,
    // becomes float once, and stays float through RN2, the user-orderable
    // channel strip, mic gain, Quindar, and the final limiter. One r8brain
    // resampler converts the voice from 48 to 24 kHz inside this voice
    // processor; quantization happens once at its 24 kHz output
    // boundary. That is final for Flex Opus/VITA. Host-modulating backends
    // currently consume the same Int16 seam and may convert onward.
    // Radio-authoritative mode/passband filtering remains downstream.
    // Both routes return the same transport Int16 in `data`, so every tap,
    // monitor, meter and the Opus encoder below are untouched by this branch.
    const quint32 txEdge = m_micCaptureTxEdge.load(std::memory_order_acquire);
    const bool keyDown = txEdge != m_voiceTxEdgeSeen
        && m_transmitting.load(std::memory_order_acquire)
        && !m_keyedByVox.load(std::memory_order_relaxed);
    m_voiceTxEdgeSeen = txEdge;
    if (keyDown) {
        m_txVoiceProcessor->noteKeyDown();
    }
    const bool voiceProcessed = capturedFloat32
        ? m_txVoiceProcessor->processCapturedFloat32(data)
        : m_txVoiceProcessor->processCapturedInt16(data);
    // Per block: RNNoise and the gate can be toggled mid-over. See
    // TxChainLatency.h.
    // Publish per engine. A disconnected or stalled input must age out
    // even when no further callbacks arrive to announce a bypass.
    m_voiceActiveUntil.store(voiceProcessed ? TxCoordinator::monotonicMs() + kTciAudioActiveWindowMs : 0);
    TxChainLatency::publishVoiceProcessorFrames(m_txVoiceProcessor->latencyFrames());
    if (!voiceProcessed) {
        return;
    }

    // The legacy pre-tail monitor currently has no active GUI owner. Keep its
    // feed alive at the stable 24 kHz representation until it is replaced by
    // the explicit 48 kHz postChannelStripFloat48Stereo() measurement seam.
    if (auto* mon = m_txPostDspMonitor.load(std::memory_order_acquire)) {
        mon->feedTxPostDsp(data);
    }

    // ── Final-output monitor tap (+ local CW/CWX sidetone for recording) ──
    // Mirror the post-PUDU monitor at the chain's tail (post-limiter) for the
    // PUDU TX monitor and the Client-Side QSO recorder's VOICE tap (#3556).
    // This path is mic-driven and carries phone/SSB. It also keeps running
    // during a CW over — mic capture is tied to mic_selection, not to mode —
    // so the recorder edge of this signal is gated on the current TX-slot owner
    // in MainWindow. Local CW/CWX sidetone is fed to the recorder separately by
    // the CW record pump (onCwRecordPump, #2539, #4281).
    if (auto* mon = m_txFinalMonitor.load(std::memory_order_acquire)) {
        mon->feedTxPostDsp(data);
    }
    // Expose the post-limiter int16 stream so the QSO recorder captures voice TX
    // for Client-Side recording (#3556). Emitted unconditionally; the recorder
    // slot fast-returns when not recording / not transmitting, so this is cheap.
    // Mic-chain audio: the OPERATOR's level, set with the MIC slider (the PC mic
    // gain applied in TxVoiceProcessor above), with the operator present to hear
    // the result. The backend's ALC stays in play as protection.
    emit txFinalMonitorPcmReady(data, TxAudioSource::Microphone);

    // ── TX post-final-limiter scope tap ─────────────────────────
    // Sampled here, AFTER everything the strip can do to the audio
    // (user chain, PC mic gain, brickwall limiter), so the strip's
    // "Waveform CE-SSB" panel shows the exact int16 stream that gets
    // packetised into VITA-49 and sent to the radio.
    emitTxPostChainScopeFromInt16Stereo(data, DEFAULT_SAMPLE_RATE);

    // ── Client-side PC mic level metering (int16) ───────────────────────
    accumulatePcMicMeterInt16Stereo(data);

    emitScopeFromInt16Stereo(data, DEFAULT_SAMPLE_RATE, true);

    // From here on it is for the radio, which gets nothing said before the key-down.
    if (keyDown && m_txVoiceProcessor->holdsAudioFromBeforeKeyDown()) {
        m_opusTxAccumulator.clear();
        m_opusTxPacer.clear();
    }
    m_txVoiceProcessor->muteBeforeKeyDown(data);

    // Local monitor/recorder/meter delivery above is independent of transport
    // authority. Retain the capture's context through buffering and pacing.
    const TxCoordinator::Context context = m_hostModulation
        ? m_hostMicrophoneContext : m_microphoneContext;
    // The fence is absolute: no stamp, no transport delivery. At most one block can
    // arrive unstamped: setHostMicrophoneContext and onTxAudioReady are both events
    // on this thread, delivered FIFO, so only a block already queued ahead of the
    // install misses it (one dspBlockSize, ~11 ms at 24 kHz, within HL2 keying
    // latency). (#5659)
    if (!selectTxContext(context)) {
        return;
    }
    emit txTransportPcmReady(data, TxAudioSource::Microphone, context,
                             m_txVoiceProcessor->lastStripFacts());

    // ── Opus TX path: always active for remote_audio_tx ────────────────
    // Sends Opus during both RX (VOX/met_in_rx metering) and TX (voice).
    // The radio requires Opus on remote_audio_tx (enforces compression=OPUS).
    // Data is int16 stereo — accumulate directly for Opus encoding.
    if (m_opusTxEnabled) {
        m_opusTxAccumulator.append(data);
        // 240 stereo sample frames × 2 channels × 2 bytes = 960 bytes per 10ms frame
        constexpr int OPUS_FRAME_BYTES = 240 * 2 * sizeof(int16_t);

        while (m_opusTxAccumulator.size() >= OPUS_FRAME_BYTES) {
            if (!m_opusTxCodec) {
                m_opusTxCodec = std::make_unique<OpusCodec>();
                if (!m_opusTxCodec->isValid()) {
                    qCWarning(lcAudio) << "AudioEngine: Opus TX codec init failed, falling back to uncompressed";
                    m_opusTxEnabled = false;
                    m_opusTxCodec.reset();
                    break;
                }
            }

            QByteArray frame = m_opusTxAccumulator.left(OPUS_FRAME_BYTES);
            m_opusTxAccumulator.remove(0, OPUS_FRAME_BYTES);

            QByteArray opus = m_opusTxCodec->encode(frame);
            if (opus.isEmpty()) continue;

            // Build VITA-49 Opus packet matching SmartSDR exactly:
            // Header: 28 bytes + opus payload, NO trailer.
            // FlexLib Opus packets are byte-centric — payload is NOT
            // padded to 32-bit word alignment. Size field in header
            // is still in 32-bit words (rounded up) per VITA-49 spec.
            const int pktBytes = 28 + opus.size();  // exact, no padding
            const int sizeWords = (pktBytes + 3) / 4;  // for header field only
            QByteArray pkt(pktBytes, '\0');
            auto* p = reinterpret_cast<quint32*>(pkt.data());

            // Word 0: type=3 (ExtDataWithStream), C=1, T=0, TSI=3, TSF=1
            p[0] = qToBigEndian<quint32>(
                (3u << 28) | (1u << 27) | (3u << 22) | (1u << 20)
                | sizeWords);
            p[1] = qToBigEndian(m_remoteTxStreamId);    // remote_audio_tx stream
            p[2] = qToBigEndian<quint32>(0x00001C2D);   // OUI (FlexRadio)
            p[3] = qToBigEndian<quint32>(0x534C0000 | 0x8005);  // ICC=0x534C, PCC=0x8005
            p[4] = 0; p[5] = 0; p[6] = 0;              // timestamps (all zero)

            memcpy(pkt.data() + 28, opus.constData(), opus.size());

            // Queue for paced delivery instead of sending immediately.
            // The 10 ms pacer follows elapsed deadlines and drains a bounded
            // catch-up batch after a late timer event. Cap the queue to
            // ~200 ms if the producer still outruns that recovery.
            if (m_opusTxPacer.enqueue({std::move(pkt), context})) {
                ++m_opusTxDropsSinceLog;
                if (!m_opusTxDropLogTimer.isValid()
                    || m_opusTxDropLogTimer.hasExpired(1000)) {
                    qCWarning(lcAudio)
                        << "AudioEngine: Opus TX pacing queue overflow — dropped"
                        << m_opusTxDropsSinceLog
                        << "oldest 10 ms packet(s); queue depth"
                        << m_opusTxPacer.queueDepth()
                        << "; longest wait between sends" << m_opusTxLongestGapMs << "ms; transmitting"
                        << m_transmitting.load(std::memory_order_acquire);
                    m_opusTxLongestGapMs = 0;
                    m_opusTxDropsSinceLog = 0;
                    m_opusTxDropLogTimer.restart();
                }
            }
        }
        return;
    }

    // ── Uncompressed TX path (not used — radio forces Opus) ────────────
    m_txAccumulator.append(data);

    while (m_txAccumulator.size() >= TX_PCM_BYTES_PER_PACKET) {
        const int16_t* pcm = reinterpret_cast<const int16_t*>(m_txAccumulator.constData());

        // Convert int16 → float32 for VITA-49 packet (radio expects float32)
        float floatBuf[TX_SAMPLES_PER_PACKET * 2];
        for (int i = 0; i < TX_SAMPLES_PER_PACKET * 2; ++i)
            floatBuf[i] = pcm[i] / 32768.0f;

        QByteArray packet = buildVitaTxPacket(floatBuf, TX_SAMPLES_PER_PACKET);
        emitDaxTxPacket(packet, context);

        m_txAccumulator.remove(0, TX_PCM_BYTES_PER_PACKET);
    }
}

void AudioEngine::setDaxTxAudioRoute(quint32 streamId, const DaxTxAudioPermit& permit)
{
    const quint32 admittedId = permit.permitsStream(streamId) ? streamId : 0;
    if (!m_daxTxAudioPermit.sameGrant(permit) || m_txStreamId.load() != admittedId) {
        m_txAccumulator.clear();
        m_txFloatAccumulator.clear();
    }
    m_daxTxAudioPermit = permit;
    m_txStreamId.store(admittedId);
}

void AudioEngine::emitDaxTxPacket(const QByteArray& packet, const TxCoordinator::Context& context)
{
    if (m_daxTxAudioPermit.permitsStream(m_txStreamId.load())) {
        m_daxTxFeed.notePacketSent();
        emit txPacketReady(packet, context, m_daxTxAudioPermit);
    } else {
        noteDaxTxFeedDrop(DaxTxFeedDrop::PacketNotPermitted);
    }
}

QByteArray AudioEngine::buildVitaTxPacket(const float* samples, int numStereoSamples)
{
    const int payloadBytes = numStereoSamples * 2 * 4;  // stereo × sizeof(float)
    const int packetWords = (payloadBytes / 4) + VITA_HEADER_WORDS;
    const int packetBytes = packetWords * 4;

    QByteArray packet(packetBytes, '\0');
    quint32* words = reinterpret_cast<quint32*>(packet.data());

    // ── Word 0: Header (DAX TX format, matches FlexLib DAXTXAudioStream) ─
    // Bits 31-28: packet type = 1 (IFDataWithStream)
    // Bit  27:    C = 1 (class ID present)
    // Bit  26:    T = 0 (no trailer)
    // Bits 25-24: reserved = 0
    // Bits 23-22: TSI = 3 (Other)
    // Bits 21-20: TSF = 1 (SampleCount)
    // Bits 19-16: packet count (4-bit)
    // Bits 15-0:  packet size (in 32-bit words)
    quint32 hdr = 0;
    hdr |= (0x1u << 28);          // pkt_type = IFDataWithStream (DAX TX)
    hdr |= (1u << 27);            // C = 1
    // T = 0 (bit 26)
    hdr |= (0x3u << 22);          // TSI = 3 (Other) — matches FlexLib/nDAX
    hdr |= (0x1u << 20);          // TSF = SampleCount
    hdr |= ((m_txPacketCount & 0xF) << 16);
    hdr |= (packetWords & 0xFFFF);
    words[0] = qToBigEndian(hdr);

    // ── Word 1: Stream ID (dax_tx stream for DAX TX audio) ──────────────
    words[1] = qToBigEndian(m_txStreamId.load());

    // ── Word 2: Class ID OUI (24-bit, right-justified in 32-bit word) ────
    words[2] = qToBigEndian(FLEX_OUI);

    // ── Word 3: InformationClassCode (upper 16) | PacketClassCode (lower 16)
    words[3] = qToBigEndian(
        (static_cast<quint32>(FLEX_INFO_CLASS) << 16) | PCC_IF_NARROW);

    // ── Words 4-6: Timestamps ─────────────────────────────────────────────
    // ── Words 4-6: Timestamps ─────────────────────────────────────────────
    words[4] = 0;  // integer timestamp
    words[5] = 0;  // fractional timestamp high
    words[6] = 0;  // fractional timestamp low

    // ── Payload: float32 stereo, big-endian ───────────────────────────────
    quint32* payload = words + VITA_HEADER_WORDS;
    for (int i = 0; i < numStereoSamples * 2; ++i) {
        quint32 raw;
        std::memcpy(&raw, &samples[i], 4);
        payload[i] = qToBigEndian(raw);
    }

    // Increment packet count (4-bit, mod 16)
    m_txPacketCount = (m_txPacketCount + 1) & 0xF;

    return packet;
}

void AudioEngine::sendVoiceTxPacket(const QByteArray& pcmData, quint32 streamId,
                                    const TxCoordinator::Context& context)
{
    if (!selectTxContext(context)) {
        return;
    }
    // Accumulate into a separate buffer for VOX/met_in_rx audio
    m_voxAccumulator.append(pcmData);

    while (m_voxAccumulator.size() >= TX_PCM_BYTES_PER_PACKET) {
        const int16_t* pcm = reinterpret_cast<const int16_t*>(m_voxAccumulator.constData());

        float floatBuf[TX_SAMPLES_PER_PACKET * 2];
        for (int i = 0; i < TX_SAMPLES_PER_PACKET * 2; ++i)
            floatBuf[i] = pcm[i] / 32768.0f;

        // Build packet using the remote_audio_tx stream ID
        quint32 savedId = m_txStreamId;
        m_txStreamId = streamId;
        QByteArray packet = buildVitaTxPacket(floatBuf, TX_SAMPLES_PER_PACKET);
        m_txStreamId = savedId;

        emit txPacketReady(packet, context);
        m_voxAccumulator.remove(0, TX_PCM_BYTES_PER_PACKET);
    }
}

void AudioEngine::setOutputDevice(const QAudioDevice& dev, AudioDeviceSelection selection)
{
    m_outputDevice = dev;
    qCDebug(lcAudio) << "AudioEngine: output device set to" << dev.description();

    if (persistsAudioDeviceSelection(selection)) {
        auto& s = AppSettings::instance();
        s.setValue("AudioOutputDeviceId", dev.id());
        s.save();
    }

    // Restart RX if running, or retry it if its last open failed (#7616).
    if (m_audioSink || m_rxStreamWanted) {
        stopRxStream();
        startRxStream();
    }

    emit outputDeviceChanged();
}

void AudioEngine::setInputDevice(const QAudioDevice& dev, AudioDeviceSelection selection)
{
    m_inputDevice = dev;
    qCDebug(lcAudio) << "AudioEngine: input device set to" << dev.description();
    publishMicCaptureDevice(dev.isNull() ? QMediaDevices::defaultAudioInput() : dev);

    if (persistsAudioDeviceSelection(selection)) {
        auto& s = AppSettings::instance();
        s.setValue("AudioInputDeviceId", dev.id());
        s.save();
    }

    // Restart TX stream if running
    if (m_audioSource) {
        QHostAddress addr = m_txAddress;
        quint16 port = m_txPort;
        stopTxStream();
        startTxStream(addr, port);
    }

    emit inputDeviceChanged();
}

#ifdef Q_OS_MACOS
void AudioEngine::setAllowBluetoothTelephonyOutput(bool on)
{
    const bool changed = (m_allowBluetoothTelephonyOutput.exchange(on) != on);
    if (!changed || (!m_audioSink && !m_rxStreamWanted)) {
        return;
    }

    stopRxStream();
    startRxStream();
}
#endif

// ─── RADE digital voice support ──────────────────────────────────────────────

void AudioEngine::setRadeMode(bool on)
{
    if (m_radeMode.load(std::memory_order_acquire) == on) {
        return;
    }
    if (on) {
        // Voice no longer advances RADE's 24 kHz SRC, so discard its history on the audio
        // thread between callbacks, keeping setRadeMode() synchronous. Best-effort only:
        // never return early on failure, or m_radeMode would disagree with
        // RadeV2Controller, which would key up with no microphone audio.
        QThread* const ownerThread = thread();
        if (ownerThread && ownerThread != QThread::currentThread()) {
            if (!ownerThread->isRunning()) {
                // Nothing is draining the resampler, so there is no stale
                // history to discard in the first place.
                qCWarning(lcAudio)
                    << "AudioEngine: skipping RADE TX resampler reset —"
                       " audio thread is stopped";
            } else if (!QMetaObject::invokeMethod(
                           this,
                           [this]() {
                               if (m_txResampler) {
                                   m_txResampler->reset();
                               }
                           },
                           Qt::BlockingQueuedConnection)) {
                qCWarning(lcAudio)
                    << "AudioEngine: failed to reset RADE TX resampler —"
                       " entering RADE with its previous filter history";
            }
        } else if (m_txResampler) {
            m_txResampler->reset();
        }
    }
    m_radeMode.store(on, std::memory_order_release);
    // While on, onTxAudioReady() emits txRawPcmReady and returns: RADEV2Engine
    // encodes the microphone and the waveform stream carries it to the radio.
    clearTxAccumulators();
}

void AudioEngine::sendModemTxAudio(const QByteArray& float32pcm, const TxCoordinator::Context& context)
{
    // A host-modulating backend (HL2) has no Flex TX stream id; the AFSK goes to the
    // final-monitor tap, so don't gate on m_txStreamId (see setHostModulation() and
    // feedDaxTxAudioInternal()). forceRadioDaxRoute is unused on this arm, passed for
    // symmetry with the WSPR pump. No PTT gate: Hl2Backend::submitTxAudio drops
    // unkeyed audio, and m_transmitting comes from Flex interlock status.
    if (m_hostModulation) {
        // On a host-modulating radio three producers reach this arm: AX.25
        // packet, the client-side voice keyer (#6292) and TX playback of a
        // receive recording (#5913). RADE never does: RAD2 runs only on a Flex.
        // None gets client-side mic gain (an IC-9700 on LAN MOD input still
        // sets their level with the MIC slider, in the radio). The blocks
        // carry passesStrip false, so they bypass the strip and the
        // modulator's voice stages. AX.25 keeps its fixed kTxAfskAmplitude.
        feedDaxTxAudioInternal(float32pcm, /*markExternalSource=*/false,
                               /*forceRadioDaxRoute=*/true,
                               TxAudioSource::Microphone, context);
        return;
    }

    // The modem producers (AX.25, voice keyer, TX playback) are counted
    // with the rest of the DAX path (#4640).
    if (!float32pcm.isEmpty()) { m_daxTxFeed.noteBlock(); }
    if (!m_daxTxAudioPermit.permitsStream(m_txStreamId.load())) {
        noteDaxTxFeedDrop(DaxTxFeedDrop::StreamNotSelected);
        return;
    }
    if (!selectTxContext(context)) {
        noteDaxTxFeedDrop(DaxTxFeedDrop::NoTxContext);
        return;
    }

    // Gate modem audio on PTT (prevents radio pre-buffer build-up)
    if (!m_transmitting) {
        // One line per episode from the counter, not a warning for every block.
        noteDaxTxFeedDrop(DaxTxFeedDrop::RadioNotTransmitting);
        return;
    }

    if (m_radioTransmitting) {
        emitTxPostChainScopeFromFloat32Stereo(float32pcm, DEFAULT_SAMPLE_RATE);
        emitScopeFromFloat32Stereo(float32pcm, DEFAULT_SAMPLE_RATE, true);
    }

    m_txFloatAccumulator.append(float32pcm);

    constexpr int FLOAT_BYTES_PER_PKT = TX_SAMPLES_PER_PACKET * 2 * sizeof(float); // 1024
    while (m_txFloatAccumulator.size() >= FLOAT_BYTES_PER_PKT) {
        auto* samples = reinterpret_cast<const float*>(m_txFloatAccumulator.constData());
        QByteArray pkt = buildVitaTxPacket(samples, TX_SAMPLES_PER_PACKET);
        emitDaxTxPacket(pkt, context);
        m_txFloatAccumulator.remove(0, FLOAT_BYTES_PER_PKT);
    }
}

void AudioEngine::finishModemTxAudio(quint64 token, const TxCoordinator::Context& context)
{
    // Queued onto this thread after every modem PCM block, so it is an ordered
    // barrier behind the txFinalMonitorPcmReady deliveries. Deliberately not fenced
    // on permitsDispatch: it carries no audio, and it is the only path that arms the
    // AX.25 unkey timer (Ax25HfPacketDecodeDialog::handleTxAudioFinished), so fencing
    // could leave PTT asserted. The receiver rejects stale barriers by token.
    emit modemTxAudioFinished(token, context);
}

void AudioEngine::setMicrophoneContext(const TxCoordinator::Context& context)
{
    // Deliberately unguarded, unlike setHostMicrophoneContext: this setter is
    // also the teardown path, and an empty context is how a caller revokes
    // authority. A permitsDispatch()
    // check here would make revocation a silent no-op. selectTxContext()
    // re-validates on every block, so nothing downstream trusts this value.
    if (!m_microphoneContext.sameContext(context)) {
        clearTxAccumulators();
        if (m_txVoiceProcessor) {
            m_txVoiceProcessor->reset();
        }
    }
    m_microphoneContext = context;
}

void AudioEngine::setHostMicrophoneContext(const TxCoordinator::Context& context)
{
    if (!context.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    if (m_hostModulation && !m_hostMicrophoneContext.sameContext(context)) {
        clearTxAccumulators();
        if (m_txVoiceProcessor) {
            m_txVoiceProcessor->reset();
        }
    }
    m_hostMicrophoneContext = context;
}

void AudioEngine::setRawMicrophoneContext(const TxCoordinator::Context& context)
{
    // Unguarded for the same reason as setMicrophoneContext: an empty context
    // revokes. The tap checks permitsDispatch() on every block.
    if (!m_rawMicrophoneContext.sameContext(context) && m_txResampler) {
        m_txResampler->reset();
    }
    m_rawMicrophoneContext = context;
}

bool AudioEngine::selectTxContext(const TxCoordinator::Context& context)
{
    if (!context.permitsDispatch(TxCoordinator::monotonicMs())) {
        return false;
    }
    if (!m_accumulatorContext.sameContext(context)) {
        clearTxAccumulators();
        m_accumulatorContext = context;
    }
    return true;
}

void AudioEngine::setDaxTxMode(bool on)
{
    m_daxTxModeWrites.fetch_add(1);
    const bool previous = m_daxTxMode.exchange(on);
    if (previous != on) {
        qCDebug(lcDax) << "AudioEngine: DAX TX mode"
                       << (on ? "enabled" : "disabled")
                       << "route=" << (m_daxTxUseRadioRoute ? "radio-dax" : "float32-dax-tx")
                       << "stream=0x" + QString::number(m_txStreamId, 16);
        emit daxTxModeChanged(on);
    }
}

void AudioEngine::discardTxMedia(const TxCoordinator::Context& context)
{
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, [this, context] { discardTxMedia(context); }, Qt::QueuedConnection);
        return;
    }
    if (m_accumulatorContext.sameContext(context)) {
        clearTxAccumulators();
    }
}

void AudioEngine::clearTxAccumulators()
{
    // Marshal: a foreign-thread clear can land mid-drain-loop and segfault (#5094).
    if (QThread::currentThread() != thread()) {
        QMetaObject::invokeMethod(this, &AudioEngine::clearTxAccumulators,
                                   Qt::QueuedConnection);
        return;
    }
    m_txAccumulator.clear();
    m_txFloatAccumulator.clear();
    m_daxPreTxBuffer.clear();
    m_opusTxPacer.clear();
    m_opusTxAccumulator.clear();
    m_accumulatorContext = {};
}

void AudioEngine::setTransmitting(bool tx, bool byVox)
{
    if (m_transmitting == tx) return;
    m_keyedByVox.store(byVox, std::memory_order_relaxed);
    m_transmitting = tx;
    refreshMultibandOnAir();
    m_micCaptureTxEdge.fetch_add(1, std::memory_order_acq_rel);

    // A new over always starts with a live mic, whatever ended the last one.
    if (tx) m_txMicHeld.store(false, std::memory_order_release);

    // On unkey: drop any partial packet residue so next burst starts cleanly.
    if (!tx) clearTxAccumulators();
}

void AudioEngine::setRadioTransmitting(bool tx, bool ownedByUs)
{
    // Attribution rides with the state: the interlock parse stores
    // tx_client_handle ownership before emitting radioTransmittingChanged, so
    // the two arrive here as one consistent snapshot (#4281).
    m_radioTxOwnedByUs.store(ownedByUs, std::memory_order_release);
    const bool previous = m_radioTransmitting.exchange(tx);
    refreshMultibandOnAir();
    if (previous == tx)
        return;

    if (tx) {
        // The tx_chain verdict judges audio outcomes newer than this key-up.
        m_daxTxFeed.noteKeyUp();
        // The radio really is transmitting OUR over — attributed to us and not
        // a tune carrier — so if our keyer has fired this over it is a genuine
        // CW over and the pump may own the recorder's TX slot. The interlock's
        // rising edge lags the key by a few ms, which is why this is latched
        // here as well as in setCwKeyDown (#4281). A foreign or tune
        // transmission no longer validates the over: that defeated the had-TX
        // guard (practice sidetone auto-recording off another client's TX).
        if (m_cwKeyedThisOver.load(std::memory_order_acquire)
            && cwOverTxActive(tx, ownedByUs,
                              m_tuneActive.load(std::memory_order_acquire))) {
            m_cwOverHadTx.store(true, std::memory_order_release);
        }
        // radioTransmittingChanged originates on the UI thread while AudioEngine
        // owns its QAudioSource and health tracker on the audio thread. Preserve
        // the existing immediate atomic TX edge, but sample capture state only
        // on the owning thread so diagnostics cannot race readyRead/stateChanged.
        if (thread() == QThread::currentThread()) {
            recordTxCaptureLocalTxAttempt();
        } else {
            QMetaObject::invokeMethod(this, [this]() {
                recordTxCaptureLocalTxAttempt();
            }, Qt::QueuedConnection);
        }
    }

    // Close the CW-record over on unkey so the next over re-arms cleanly (the
    // pump latches on our keyer, clears here). #2539.
    // NOT cleared here any more. Break-in drops the interlock between every CW
    // element, so clearing on this edge destroyed the "this over" latch in every
    // inter-element gap (#4281). The pump ages it out instead: kCwOverHangMs
    // after the last key edge AND with this interlock down — the falling edge
    // is necessary for the over to end, never sufficient (cwLatchShouldAge).

    // TX->RX edge: NR2 is bypassed during TX (#367/#1505), so on RX resume it holds a
    // stale overlap-add ring (#3340) and a maxed startup ramp. resetTransient()
    // flushes the OA ring, gain masks and AGC references and re-arms the ~1 s
    // dry->wet ramp while keeping the converged noise estimate (a full reset forces
    // multi-second reconvergence, #3821; nr2_tx_rx_reset_test measures settling by
    // ~2.5 s). Only NR2 so far; RN2/NR4/DFNR/MNR share the stale-state path.
    if (previous && !tx) {
        std::lock_guard<std::recursive_mutex> dspLock(m_dspMutex);
        if (m_nr2Enabled && m_nr2) m_nr2->resetTransient();
    }

    emit radioTransmittingChanged(tx);
}

void AudioEngine::setDaxTxUseRadioRoute(bool on)
{
    if (m_daxTxUseRadioRoute == on) return;
    m_daxTxUseRadioRoute = on;
    // Switching route changes payload format; drop partial buffered samples.
    clearTxAccumulators();
    m_daxRadioTxChannelState.reset();
    m_lastDaxRadioChannelLog.invalidate();
    qCDebug(lcDax) << "AudioEngine: DAX TX route"
                   << (on ? "radio-dax pcc=0x0123" : "float32 pcc=0x03e3")
                   << "stream=0x" + QString::number(m_txStreamId, 16);
}

void AudioEngine::noteDaxTxFeedDrop(DaxTxFeedDrop drop, const TxMicChannelNormalizer::Diagnostics* input,
                                    quint64 sequence)
{
    if (!m_daxTxFeed.noteDrop(drop, TxCoordinator::monotonicMs(), sequence)) {
        return;
    }
    // One line per episode, not per block; see TxAudioDropCounters.
    QString line = QStringLiteral("AudioEngine: DAX TX audio dropped before the radio,")
        + QLatin1Char(' ') + QStringLiteral("reason=%1").arg(DaxTxFeedCounters::name(drop))
        + QLatin1Char(' ') + QStringLiteral("count=%1").arg(m_daxTxFeed.drops(drop))
        + QLatin1Char(' ') + QStringLiteral("blocks_in=%1").arg(m_daxTxFeed.blocks())
        + QLatin1Char(' ') + QStringLiteral("packets_sent=%1").arg(m_daxTxFeed.packetsSent());
    if (input) {
        line += QStringLiteral(" bytes=%1 rate=%2 channels=%3")
                    .arg(input->inputBytes).arg(input->inputSampleRate).arg(input->inputChannels);
    }
    if (DaxTxFeedCounters::expectedWhenIdle(drop)) { qCInfo(lcDax).noquote() << line; }
    else { qCWarning(lcDax).noquote() << line; }
}

QJsonObject AudioEngine::daxTxFeedDiagnostics() const
{
    QJsonObject feed = m_daxTxFeed.toJson();
    std::shared_ptr<const TciTxAudioCounters> tci;
    {
        QMutexLocker lock(&m_tciTxAudioCountersMutex);
        tci = m_tciTxAudioCounters;
    }
    feed[QStringLiteral("tci")] = tci ? QJsonValue(tci->toJson()) : QJsonValue();
    return feed;
}

void AudioEngine::setTciTxAudioCounters(std::shared_ptr<const TciTxAudioCounters> counters)
{
    QMutexLocker lock(&m_tciTxAudioCountersMutex);
    m_tciTxAudioCounters = std::move(counters);
}

void AudioEngine::feedDaxBridgeTxAudio(const QByteArray& inPcm, const TxCoordinator::Context& context)
{
    if (inPcm.isEmpty()) {
        return;
    }
    // A key-up or a newer audio outcome can overtake the queued block.
    // Order bridge refusals at arrival, while keeping one counter writer.
    const quint64 arrival = nextTxAudioSequence();
    const bool radeAtArrival = isRadeMode();
    const bool enabledAtArrival = isDaxTxMode();
    QMetaObject::invokeMethod(this, [this, inPcm, context, arrival, radeAtArrival, enabledAtArrival] {
        // Both checks must allow the block. RADE takes precedence if it
        // owns transmit audio at either end of the queue.
        const bool rade = radeAtArrival || isRadeMode();
        if (rade || !enabledAtArrival || !isDaxTxMode()) {
            m_daxTxFeed.noteBlock();
            noteDaxTxFeedDrop(rade ? DaxTxFeedDrop::RadeActive : DaxTxFeedDrop::DaxTxModeOff,
                              nullptr, arrival);
            return;
        }
        feedDaxTxAudio(inPcm, context);
    });
}

void AudioEngine::feedTciTxAudio(const QByteArray& inPcm, const TxCoordinator::Context& context)
{
    // Only a frame its over admits opens the window, the same rule as
    // m_tciAudioTimer: a frame still queued after its over closed is dropped
    // downstream as no_tx_context and must not hold the bridge off.
    if (!inPcm.isEmpty() && !(m_wsprBeacon && m_wsprBeacon->isActive())
        && context.permitsDispatch(TxCoordinator::monotonicMs())) {
        m_tciTxSourceTimer.start();
    }
    feedExternalTxAudio(inPcm, context);
}

void AudioEngine::feedDaxTxAudio(const QByteArray& inPcm, const TxCoordinator::Context& context)
{
    // A TCI client feeding this over owns the TX stream. Audio from the DAX
    // bridge meanwhile (on Linux, AetherSDR's own receive audio when its RX
    // output is the aethersdr-tx device) would otherwise be packetized in
    // between the TCI frames, and the radio plays both in turn (#7827).
    if (m_tciTxSourceTimer.isValid() && m_tciTxSourceTimer.elapsed() < kTciAudioActiveWindowMs) {
        if (!inPcm.isEmpty()) {
            m_daxTxFeed.noteBlock();
            noteDaxTxFeedDrop(DaxTxFeedDrop::TciActive);
        }
        return;
    }
    feedExternalTxAudio(inPcm, context);
}

void AudioEngine::feedExternalTxAudio(const QByteArray& inPcm, const TxCoordinator::Context& context)
{
    // The built-in WSPR source owns the DAX TX stream for its one-shot frame.
    // Ignore concurrent external DAX/TCI samples instead of interleaving two
    // unrelated packet producers.
    if (m_wsprBeacon && m_wsprBeacon->isActive()) {
        if (!inPcm.isEmpty()) {
            m_daxTxFeed.noteBlock();
            noteDaxTxFeedDrop(DaxTxFeedDrop::WsprActive);
        }
        return;
    }
    feedDaxTxAudioInternal(inPcm, true, false, TxAudioSource::ClientLeveled, context);
}

void AudioEngine::feedDaxTxAudioInternal(const QByteArray& inPcm,
                                         bool markExternalSource,
                                         bool forceRadioDaxRoute,
                                         TxAudioSource source,
                                         const TxCoordinator::Context& context)
{
    if (inPcm.isEmpty()) return;
    // A host-modulating backend (HL2) has no Flex TX stream id and never will —
    // its modulator runs here, fed from the final-monitor tap below. Gating this
    // path on the stream id dropped every TCI/DAX frame on such a radio, so
    // WSJT-X keyed the rig and transmitted silence. See setHostModulation().
    m_daxTxFeed.noteBlock();
    if (!m_hostModulation && !m_daxTxAudioPermit.permitsStream(m_txStreamId.load())) {
        noteDaxTxFeedDrop(DaxTxFeedDrop::StreamNotSelected);
        return;
    }

    // Mark TCI as the active TX-audio source. While this timer is fresh,
    // onTxAudioReady() suppresses the local mic capture path so the two
    // packet producers don't collide on the same UDP path to the radio.
    if (markExternalSource && context.permitsDispatch(TxCoordinator::monotonicMs())) {
        m_voiceActiveUntil.store(0);
        m_tciAudioTimer.start();
    }

    // Client-side TX DSP (compressor + EQ) is intentionally NOT
    // applied here.  This path is fed exclusively by TCI and DAX
    // (WSJT-X, fldigi, PipeWire bridge, etc.) — digital modes carry
    // pre-shaped tones that would be destroyed by a voice-tuned
    // compressor or EQ.  Mic voice TX goes through onTxAudioReady,
    // which keeps the full DSP chain.
    const QByteArray& float32pcm = inPcm;

    // Measure DAX TX input level and emit via pcMicLevelChanged so the
    // P/CW mic gauge shows DAX audio level regardless of mic profile (#517)
    {
        const auto* src = reinterpret_cast<const float*>(float32pcm.constData());
        const int samples = static_cast<int>(float32pcm.size() / sizeof(float));
        float peak = 0.0f;
        double sumSq = 0.0;
        for (int i = 0; i < samples; ++i) {
            float s = std::abs(src[i]);
            if (s > peak) peak = s;
            sumSq += static_cast<double>(src[i]) * src[i];
        }
        m_pcMicPeak = std::max(m_pcMicPeak, peak);
        m_pcMicSumSq += sumSq;
        m_pcMicSampleCount += samples;
        if (m_pcMicSampleCount >= kMicMeterWindowSamples) {
            float rms = static_cast<float>(std::sqrt(m_pcMicSumSq / m_pcMicSampleCount));
            float peakDb = (m_pcMicPeak > 1e-10f) ? 20.0f * std::log10(m_pcMicPeak) : -150.0f;
            float rmsDb  = (rms > 1e-10f)         ? 20.0f * std::log10(rms)          : -150.0f;
            emit pcMicLevelChanged(peakDb, rmsDb);
            m_pcMicPeak = 0.0f;
            m_pcMicSumSq = 0.0;
            m_pcMicSampleCount = 0;
        }
    }

    const bool daxAudioWillTransmit = m_radioTransmitting
        && (!m_daxTxUseRadioRoute || !(m_transmitting && !m_daxTxMode));
    if (daxAudioWillTransmit) {
        emitTxPostChainScopeFromFloat32Stereo(float32pcm, DEFAULT_SAMPLE_RATE);
        emitScopeFromFloat32Stereo(float32pcm, DEFAULT_SAMPLE_RATE, true);
    }

    // Host-modulated backend (HL2): no VITA-49 plane. Transmit audio goes through the
    // same final-monitor tap as the mic, which MainWindow routes to
    // RadioModel::submitTxAudio() and the QSO recorder. Still a DSP bypass (pre-shaped
    // digital tones). No TX-state gate: m_radioTransmitting comes from Flex interlock
    // status; Hl2Backend::submitTxAudio and QsoRecorder gate themselves.
    if (m_hostModulation) {
        const auto* src = reinterpret_cast<const float*>(float32pcm.constData());
        const int samples = static_cast<int>(float32pcm.size() / sizeof(float));
        QByteArray out(samples * static_cast<int>(sizeof(qint16)), Qt::Uninitialized);
        auto* dst = reinterpret_cast<qint16*>(out.data());
        for (int i = 0; i < samples; ++i) {
            const float v = std::isfinite(src[i]) ? src[i] : 0.0f;
            dst[i] = static_cast<qint16>(
                std::clamp(v * 32768.0f, -32768.0f, 32767.0f));
        }
        // The caller supplies the source tag (see TxAudioSource.h). No PC mic gain
        // here: the MIC slider reaches only the captured microphone, as on a Flex.
        emit txFinalMonitorPcmReady(out, source);
        if (selectTxContext(context)) {
            m_daxTxFeed.noteHostBlock();
            // Past the strip: TCI/DAX, the AX.25 modem, QSO playback, WSPR.
            emit txTransportPcmReady(out, source, context, TxStripFacts{});
        } else {
            noteDaxTxFeedDrop(DaxTxFeedDrop::NoTxContext);
        }
        return;
    }

    if (!selectTxContext(context)) {
        noteDaxTxFeedDrop(DaxTxFeedDrop::NoTxContext);
        return;
    }
    const bool useRadioDaxRoute = forceRadioDaxRoute || m_daxTxUseRadioRoute;
    if (!useRadioDaxRoute) {
        // Low-latency route: keep radio on mic path (dax=0) and packetize
        // exactly like voice TX (PCC 0x03E3 float32 stereo).
        constexpr int FLOAT_BYTES_PER_PKT = TX_SAMPLES_PER_PACKET * 2 * sizeof(float);

        // Gate on raw radio TX state, not ownership. When an external app
        // (WSJT-X) triggers PTT, m_transmitting is false (we don't own TX)
        // but the radio IS transmitting and needs our DAX audio. (#752)
        if (!m_radioTransmitting) {
            m_daxPreTxBuffer.clear();
            m_txFloatAccumulator.clear();
            noteDaxTxFeedDrop(DaxTxFeedDrop::RadioNotTransmitting);
            return;
        }

        m_txFloatAccumulator.append(float32pcm);
        while (m_txFloatAccumulator.size() >= FLOAT_BYTES_PER_PKT) {
            auto* samples = reinterpret_cast<const float*>(m_txFloatAccumulator.constData());
            QByteArray pkt = buildVitaTxPacket(samples, TX_SAMPLES_PER_PACKET);
            emitDaxTxPacket(pkt, context);
            m_txFloatAccumulator.remove(0, FLOAT_BYTES_PER_PKT);
        }
        return;
    }

    // Radio-native DAX route (dax=1): block DAX audio only when mic voice TX is active.
    if (!forceRadioDaxRoute && m_transmitting && !m_daxTxMode) {
        noteDaxTxFeedDrop(DaxTxFeedDrop::MicVoiceActive);
        return;
    }
    m_daxPreTxBuffer.clear();

    // Convert float32 stereo → int16 mono (reduced BW format, PCC 0x0123).
    // This route is still a digital/DAX bypass: no voice DSP, gain, Quindar, or
    // final limiter. The mono collapse only avoids the same one-sided stereo
    // 6.02 dB loss that can affect virtual/aggregate DAX sources.
    TxMicChannelNormalizer::Diagnostics daxDiagnostics;
    QByteArray mono = TxMicChannelNormalizer::collapseFloat32ToInt16MonoBigEndian(
        float32pcm,
        2,
        DEFAULT_SAMPLE_RATE,
        m_daxRadioTxChannelMode,
        &m_daxRadioTxChannelState,
        &daxDiagnostics);
    if (mono.isEmpty()) {
        // Before the block cap an empty return here could only mean "fewer than
        // one whole frame", which is unremarkable. It can now also mean the
        // block was refused as oversized, which is a real fault that would
        // otherwise drop TX audio with nothing in the log at any level.
        if (daxDiagnostics.inputRejected) {
            noteDaxTxFeedDrop(DaxTxFeedDrop::InputRejected, &daxDiagnostics);
        }
        return;
    }
    logTxInputChannelDiagnostics(daxDiagnostics, "DAX radio");

    m_txFloatAccumulator.append(mono);

    // Build and send VITA-49 packets: 128 mono int16 samples per packet
    constexpr int MONO_BYTES_PER_PKT = TX_SAMPLES_PER_PACKET * sizeof(qint16);  // 256 bytes
    while (m_txFloatAccumulator.size() >= MONO_BYTES_PER_PKT) {
        const int payloadBytes = MONO_BYTES_PER_PKT;
        const int packetWords = (payloadBytes / 4) + VITA_HEADER_WORDS;
        const int packetBytes = packetWords * 4;

        QByteArray pkt(packetBytes, '\0');
        quint32* words = reinterpret_cast<quint32*>(pkt.data());

        // Header: IFDataWithStream, C=1, TSI=3(Other), TSF=1(SampleCount)
        quint32 hdr = 0;
        hdr |= (0x1u << 28);          // pkt_type = IFDataWithStream
        hdr |= (1u << 27);            // C = 1 (class ID present)
        hdr |= (0x3u << 22);          // TSI = 3 (Other) — matches FlexLib/nDAX
        hdr |= (0x1u << 20);          // TSF = 1 (SampleCount)
        hdr |= ((m_txPacketCount & 0xF) << 16);
        hdr |= (packetWords & 0xFFFF);
        words[0] = qToBigEndian(hdr);
        words[1] = qToBigEndian(m_txStreamId.load());
        words[2] = qToBigEndian(FLEX_OUI);
        words[3] = qToBigEndian(
            (static_cast<quint32>(FLEX_INFO_CLASS) << 16) | PCC_DAX_REDUCED);
        words[4] = 0;  // integer timestamp (zero)
        words[5] = 0;  // fractional timestamp high (zero)
        words[6] = 0;  // fractional timestamp low (zero)

        // Copy pre-converted big-endian int16 mono payload
        std::memcpy(pkt.data() + VITA_HEADER_BYTES,
                    m_txFloatAccumulator.constData(), payloadBytes);

        m_txPacketCount = (m_txPacketCount + 1) & 0xF;
        emitDaxTxPacket(pkt, context);
        m_txFloatAccumulator.remove(0, MONO_BYTES_PER_PKT);
    }
}

void AudioEngine::startWsprPump(const TxCoordinator::Context& context)
{
    startGeneratedPump(m_wsprBeacon.get(), context);
}

void AudioEngine::stopWsprPumpIfCurrent(const TxCoordinator::Context& context)
{
    stopGeneratedPumpIfCurrent(context);
}

void AudioEngine::stopWsprPump()
{
    // Only the beacon's own pump, never another source's.
    if (m_generatedSource == nullptr || m_generatedSource == m_wsprBeacon.get()) {
        stopGeneratedPump();
    }
}

void AudioEngine::startGeneratedPump(GeneratedTxSource* source, const TxCoordinator::Context& context)
{
    if (source == nullptr || !context.permitsDispatch(TxCoordinator::monotonicMs())) {
        return;
    }
    // One pump, one source: a different source asking while another is being
    // pumped is refused, so two generators can never interleave on one stream.
    if (m_generatedSource != nullptr && m_generatedSource != source
        && m_generatedPumpTimer->isActive()) {
        return;
    }
    m_generatedSource = source;
    m_generatedContext = context;
    // Suppress the local mic capture path for the whole frame. onTxAudioReady()
    // only bails out on m_daxTxMode; the generated feed passes
    // markExternalSource=false (it is not TCI, and claiming so would corrupt
    // the TCI-active diagnostics), so without this the mic path keeps building
    // TX packets that share and advance m_txPacketCount with the generated dax_tx
    // packets — two producers interleaving on one UDP path to the radio, with a
    // scrambled packet-count sequence. The PipeWire DAX route happens to hold
    // the mic silent, which is why this only bites on Windows and on Linux
    // without PipeWire. Save/restore mirrors the AX.25 TX path.
    if (!m_generatedSavedDaxTxMode) {
        m_generatedPreviousDaxTxMode = isDaxTxMode();
        m_generatedSavedDaxTxMode = true;
    }
    setDaxTxMode(true);
    m_generatedPumpedFrames = 0;
    m_generatedPumpClock.start();
    m_generatedPumpTimer->start();
}

void AudioEngine::stopGeneratedPumpIfCurrent(const TxCoordinator::Context& context)
{
    if (m_generatedContext.sameContext(context)) {
        stopGeneratedPump();
    }
}

void AudioEngine::stopGeneratedPump()
{
    m_generatedPumpTimer->stop();
    m_generatedPumpClock.invalidate();
    m_generatedPumpedFrames = 0;
    m_generatedContext = {};
    m_generatedSource = nullptr;
    m_txFloatAccumulator.clear();
    // The forced generated feed buffers in the radio-native int16 route, so drop that
    // residue too — a stop mid-symbol otherwise leaves a partial packet to be
    // prepended to whatever fills the DAX TX stream next.
    m_daxPreTxBuffer.clear();
    // Guarded so the early-return callers in pumpGeneratedSource() (and a queued
    // stop that lands after another one already ran) cannot clobber a genuine
    // DAX TX mode with a stale saved value.
    if (m_generatedSavedDaxTxMode) {
        setDaxTxMode(m_generatedPreviousDaxTxMode);
        m_generatedSavedDaxTxMode = false;
    }
}

void AudioEngine::pumpGeneratedSource()
{
    GeneratedTxSource* const source = m_generatedSource;
    if (source == nullptr || !source->isActive()
        || !m_generatedPumpClock.isValid()
        || !m_generatedContext.permitsDispatch(TxCoordinator::monotonicMs())) {
        stopGeneratedPump();
        return;
    }

    const qint64 targetFrames = GeneratedTxSource::framesForElapsedNanoseconds(
        m_generatedPumpClock.nsecsElapsed(), source->sampleRate());
    const qint64 dueFrames = targetFrames - m_generatedPumpedFrames;
    if (dueFrames <= 0) {
        return;
    }

    // A worker-thread stall is recoverable. The generator is sample-accurate,
    // so emitting the backlog only runs the radio's DAX buffer ahead of the
    // wall clock — it does not shift symbol timing within the frame. This
    // thread also carries the RX DSP chain, where a >100 ms hiccup (model
    // load under m_dspMutex, device change, load spike) is ordinary, and
    // aborting would cost the operator the whole frame plus the wait for the
    // next slot. Only give up once the lag exceeds what the source's decoder
    // tolerates against the slot boundary (WSPR ~1 s).
    if (dueFrames > source->maxRecoverableLagFrames()) {
        qCWarning(lcAudio)
            << "AudioEngine: generated TX pacing deadline missed by"
            << dueFrames << "frames; aborting";
        source->stop();
        stopGeneratedPump();
        return;
    }

    // Drain a backlog over several ticks so one catch-up never bursts more
    // than the source's catch-up limit (WSPR: ~340 ms, half a symbol) of
    // packets at the radio in a single go.
    const int frames = static_cast<int>(
        std::min<qint64>(dueFrames, source->maxCatchUpFrames()));
    // Straight to float. This used to generate int16 and divide by 32768 right
    // back into float, which bought nothing and cost an undithered
    // quantization of a pure tone — the one signal for which quantization
    // error is harmonically correlated rather than noise-like.
    m_generatedFloatScratch.resize(
        frames * 2 * static_cast<int>(sizeof(float)));
    // process() leaves the buffer untouched if the source was stopped from the
    // GUI thread since the isActive() check above, and QByteArray::resize does
    // not initialize the bytes it adds. Clear first so a stop landing inside
    // that window can never put uninitialized memory on the air.
    m_generatedFloatScratch.fill('\0');
    source->process(
        reinterpret_cast<float*>(m_generatedFloatScratch.data()), frames, 2);
    // The one EngineGenerated source in the tree: a WSPR frame keys for 111.6 s
    // with nobody at the microphone, so the mic slider must not move it.
    feedDaxTxAudioInternal(m_generatedFloatScratch, false, true,
                           TxAudioSource::EngineGenerated, m_generatedContext);
    m_generatedPumpedFrames += frames;
}

void AudioEngine::feedDecodedSpeech(const QByteArray& pcm)
{
    if (!m_audioDevice || !m_audioDevice->isOpen()) return;

    // Decoded overlay audio (C-QUAM stereo) has its own output-rate buffer,
    // mixed with m_rxOutputBuffer by the drain timer.
    // L and R are resampled separately: processStereoToStereo() downmixes,
    // which would collapse C-QUAM stereo to mono.
    const int outRate = m_rxOutputRate.load();
    if (outRate != DEFAULT_SAMPLE_RATE) {
        if (!m_decodedRxResampler || !m_decodedRxResamplerR) {
            m_decodedRxResampler = std::make_unique<Resampler>(DEFAULT_SAMPLE_RATE, outRate);
            m_decodedRxResamplerR = std::make_unique<Resampler>(DEFAULT_SAMPLE_RATE, outRate);
        }
        const int frames = static_cast<int>(pcm.size() / (2 * static_cast<int>(sizeof(float))));
        if (frames <= 0) {
            return;
        }
        const auto* src = reinterpret_cast<const float*>(pcm.constData());
        std::vector<float> left(static_cast<size_t>(frames));
        std::vector<float> right(static_cast<size_t>(frames));
        for (int i = 0; i < frames; ++i) {
            left[static_cast<size_t>(i)] = src[2 * i];
            right[static_cast<size_t>(i)] = src[2 * i + 1];
        }
        const QByteArray outL = m_decodedRxResampler->process(left.data(), frames);
        const QByteArray outR = m_decodedRxResamplerR->process(right.data(), frames);
        const qsizetype n = std::min(outL.size(), outR.size()) / static_cast<qsizetype>(sizeof(float));
        QByteArray stereo(n * 2 * static_cast<qsizetype>(sizeof(float)), Qt::Uninitialized);
        const auto* l = reinterpret_cast<const float*>(outL.constData());
        const auto* r = reinterpret_cast<const float*>(outR.constData());
        auto* dst = reinterpret_cast<float*>(stereo.data());
        for (qsizetype i = 0; i < n; ++i) {
            dst[2 * i] = l[i];
            dst[2 * i + 1] = r[i];
        }
        m_decodedRxBuffer.append(stereo);
    } else {
        m_decodedRxBuffer.append(pcm);
    }
}

void AudioEngine::applyBackendAudioCapabilities(
    bool connected, const RadioCapabilities& caps, bool pcAudioEnabled,
    const QHostAddress& address)
{
    const bool wasSeamAudio = m_hostModulation;
    const bool seamAudio = connected && caps.takesTxAudioOverSeam && caps.canTransmit;
    setHostModulation(seamAudio);
    // Only startTxStream() refreshes the missing-input flag. Without a radio,
    // or once the seam route is withdrawn, it describes no capture: clear it so
    // a reconnect does not report NoInputDevice before capture is retried.
    if ((!connected || (wasSeamAudio && !seamAudio))
        && m_txInputDeviceMissing.exchange(false)) {
        emit txInputDeviceMissingChanged(false);
    }
    if (seamAudio && pcAudioEnabled) {
        if (!isTxStreaming()) {
            startTxStream(address, 4991);
        }
        if (caps.hostModulates && !isRxStreaming()) {
            startRxStream();
        }
    } else if ((wasSeamAudio || seamAudio) && isTxStreaming()) {
        // Capability withdrawal must close capture even though canTransmit is
        // now false. Flex-owned streams retain their own lifecycle.
        stopTxStream();
    }
}

} // namespace AetherSDR
