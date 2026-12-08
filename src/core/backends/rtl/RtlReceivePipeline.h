#pragma once
#include "RtlAudioMixer.h"
#include "RtlCaptureTransaction.h"
#include "RtlReceiverRegistry.h"
#include "RtlSquelchGate.h"
#include "RtlStartupTrace.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <memory>

namespace AetherSDR::rtl {
class RtlReceivePipeline final : private RtlReceiverRegistry::BlockProcessor,
                                 private RtlReceiverRegistry::AudioSink,
                                 private RtlAudioMixer::Sink {
public:
    using Transaction = RtlCaptureTransaction;
    struct Diagnostics {
        bool observed = false;
        std::uint64_t droppedPackets = 0;
        std::uint64_t mixerLateFrames = 0;
        std::uint64_t mixerRejectedBlocks = 0;
        std::uint64_t mixerConfigurationFailures = 0;
        std::uint64_t droppedTraceEvents = 0;
        std::uint64_t queuedPackets = 0;
        std::uint64_t packetQueueHighWater = 0;
        std::uint64_t packetQueueCapacity = 0;
        std::array<std::uint64_t, 8> receiverWithdrawals{};
        std::uint64_t callbackCount = 0;
        std::uint64_t callbackIqSamples = 0;
        std::uint64_t malformedCallbacks = 0;
        std::uint64_t callbackTotalNs = 0;
        std::uint64_t callbackMaxNs = 0;
        std::uint64_t callbackDeadlineMisses = 0;
        std::uint64_t usbReadStarts = 0;
        std::uint64_t usbCancelRequests = 0;
        std::array<std::uint64_t, 16> callbackDurationBuckets{};
    };
    Diagnostics diagnostics() const noexcept;
    struct Packet {
        Transaction::Token token;
        std::uint64_t captureEpoch = 0;
        std::uint64_t instance = 0;
        std::uint64_t receiverEpoch = 0;
        std::uint64_t enqueuedMonotonicNs = 0;
        std::uint64_t firstSample = 0;
        int slot = -1;
        std::size_t frames = 0;
        int sampleRateHz = 48000;
        int channelCount = 2;
        bool discontinuity = false;
        std::optional<bool> wfmStereoDetected;
        std::optional<AetherSDR::WfmReceptionDiagnostics> wfmReception;
        std::array<float, 2048> samples{};
    };
    struct RfObservation {
        Transaction::Token token;
        std::uint64_t producedMs = 0;
        std::uint64_t generation = 0;
        std::uint8_t mask = 0;
        std::array<float, 8> dbfs{};
    };
    bool takeRfObservation(RfObservation& output) noexcept;
    void setReceiveMetersEnabled(bool enabled) noexcept;
    bool rfObservationIsCurrent(const RfObservation& observation) const noexcept
    {
        const auto generation = m_rfGeneration.load(std::memory_order_acquire);
        return (generation & 1) && observation.generation == generation;
    }
    struct TraceEvent {
        enum class Kind { ReceiverFailure, MixerMissing };
        Kind kind = Kind::ReceiverFailure;
        Transaction::Token token;
        std::uint64_t hardwareGeneration = 0;
        std::uint64_t captureEpoch = 0;
        int slot = -1;
        int stableId = -1;
        std::uint64_t instance = 0;
        std::uint64_t receiverEpoch = 0;
        std::uint64_t captureFirst = 0;
        std::uint64_t captureFrames = 0;
        std::uint64_t captureClock = 0;
        std::uint64_t quantumFirst = 0;
        RtlAudioMixer::MissingMask missingMask{};
        std::optional<RtlReceiverRegistry::ProcessingFailure> failure;
    };
    static constexpr unsigned kTraceEvents = 64;
    bool takeTraceEvent(TraceEvent& output) noexcept;
    static constexpr bool kQualifiedWfmEnabled = true;
    explicit RtlReceivePipeline(std::size_t capacity = 1,
                                bool enableWfm = kQualifiedWfmEnabled);
    enum class Submission { Accepted, RetryRetiringSlot, RetryPlannerBusy, Failed };
    Submission prepareDetailed(const Transaction::State& state, bool resetCapture = false,
                               bool verifiedRollback = false);
    bool prepare(const Transaction::State& state, bool resetCapture = false,
                 bool verifiedRollback = false)
    { return prepareDetailed(state, resetCapture, verifiedRollback) == Submission::Accepted; }
    enum class Preparation { Pending, Ready, Failed };
    Preparation service();
    bool adopt() noexcept;
    bool process(std::uint64_t firstSample, std::span<const std::complex<float>> samples) noexcept;
    void observeSpectrum(std::span<const float> bins, std::uint64_t firstSample) noexcept;
    void stop();
    bool takePacket(Packet& output) noexcept;
    void setMonitor(int slot, int gain, int pan, bool mute) noexcept;
    bool needsRepair() const noexcept { return m_faults.load(std::memory_order_acquire) != 0; }
    bool outputSettledForTest() const noexcept
    { return !needsRepair() && m_reader.outputSettledForTest(); }
    std::uint64_t droppedPackets() const noexcept { return m_drops.load(std::memory_order_relaxed); }
    bool legacy() const noexcept { return m_legacy; }
    void setStartupTrace(RtlStartupTrace* trace) noexcept { m_startupTrace = trace; }
    std::uint64_t startupQueuedPackets() const noexcept
    { return (m_write.load(std::memory_order_acquire) + m_packetSlots - m_read.load(std::memory_order_acquire)) % m_packetSlots; }
private:
    friend struct RtlReceivePipelineTestAccess;
    void process(const RtlReceiverRegistry::SampleBlock&, std::span<const RtlReceiverRegistry::ReceiverView>) noexcept override;
    void audioBlock(const RtlReceiverRegistry::ReceiverSpec&, std::uint64_t,
                    std::span<const float>, std::span<const float>, bool) noexcept override;
    void audioBlockWithStatus(const RtlReceiverRegistry::ReceiverSpec&, std::uint64_t,
                    std::span<const float>, std::span<const float>, bool, std::optional<AetherSDR::WfmReceptionDiagnostics>) noexcept override;
    void speakerBlock(std::uint64_t, std::span<const float>, bool) noexcept override;
    bool enqueue(const Packet&) noexcept;
    void missingFrames(const RtlAudioMixer::Input&, std::uint64_t, std::uint64_t,
                       const RtlAudioMixer::MissingMask&) noexcept override;
    void enqueueTrace(const TraceEvent&) noexcept;
    TraceEvent traceContext() const noexcept;
    RtlStartupTrace* m_startupTrace = nullptr;
    const bool m_enableWfm;
    RtlReceiverRegistry m_registry;
    RtlReceiverRegistry::SampleReader m_reader;
    std::uint64_t m_session = 0;
    std::uint64_t m_prepared = 0;
    Transaction::Token m_nextToken;
    RtlReceiverRegistry::Capture m_nextCapture;
    std::uint64_t m_nextEpoch = 1;
    bool m_nextLegacy = true;
    std::uint8_t m_nextReceivingMask = 0;
    std::array<std::optional<RtlReceiverRegistry::Handle>, 8> m_handles;
    std::array<RtlReceiverRegistry::ReceiverSpec, 8> m_specs;
    std::array<std::uint64_t, 8> m_epochs{};
    Transaction::Token m_token;
    RtlReceiverRegistry::Capture m_capture;
    std::uint64_t m_captureEpoch = 0;
    bool m_legacy = true;
    std::uint8_t m_receivingMask = 0;
    RtlAudioMixer m_mixer;
    std::optional<std::uint64_t> m_mixerOrigin;
    std::array<int, 8> m_traceStableIds{};
    std::uint64_t m_traceCaptureFirst = 0;
    std::uint64_t m_traceCaptureFrames = 0;
    std::uint64_t m_traceCaptureClock = 0;
    std::array<TraceEvent, kTraceEvents> m_traceEvents;
    alignas(64) std::atomic<unsigned> m_traceWrite{0};
    alignas(64) std::atomic<unsigned> m_traceRead{0};
    std::atomic<std::uint64_t> m_traceDrops{0};
    std::atomic<unsigned> m_faults{0};
    std::array<std::atomic<unsigned>, 8> m_monitor;
    std::array<unsigned, 8> m_nextMonitor{};
    struct SquelchConfig {
        bool enabled = false; int level = 20;
        bool automatic = false; int marginDb = 10;
    };
    std::array<SquelchConfig, 8> m_nextSquelch{};
    std::array<SquelchConfig, 8> m_squelchConfig{};
    std::array<RtlSquelchGate, 8> m_squelch;
    std::array<std::uint64_t, 8> m_squelchEpoch{};
    std::array<SharedCapturePolicy::SliceDescriptor, 8> m_nextMeterPassbands{}, m_meterPassbands{};
    std::array<RfObservation, 4> m_rfObservations{};
    std::atomic<std::uint64_t> m_rfGeneration{1};
    alignas(64) std::atomic<unsigned> m_rfWrite{0};
    alignas(64) std::atomic<unsigned> m_rfRead{0};
    std::array<float, 2048> m_spectrum{};
    std::uint64_t m_spectrumFirstSample = 0;
    bool m_spectrumFresh = false;
    const unsigned m_packetSlots;
    std::unique_ptr<Packet[]> m_packets;
    alignas(64) std::atomic<unsigned> m_write{0};
    alignas(64) std::atomic<unsigned> m_read{0};
    std::atomic<std::uint64_t> m_drops{0};
    std::atomic<std::uint64_t> m_packetQueueHighWater{0};
    std::array<std::atomic<std::uint64_t>, 8> m_receiverWithdrawals{};
    std::atomic<std::uint64_t> m_mixerLate{0};
    std::atomic<std::uint64_t> m_mixerRejected{0};
    std::atomic<std::uint64_t> m_mixerConfigurationFailures{0};
    std::atomic<bool> m_observed{false};
};
}
