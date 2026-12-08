#pragma once

#include "core/SharedCapturePolicy.h"
#include "core/backends/rtl/RtlRfExtractor.h"
#include "core/dsp/WdspChannel.h"

#include <complex>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace AetherSDR::rtl {

class RtlReceiverRegistry final
{
    struct State;
    struct Executor;

public:
    static constexpr std::size_t kMaxSlots = 8;
    static constexpr std::size_t kMaxRegistries = 4;
    static constexpr std::size_t kMaxInputSamples = 65536;

    using Capture = SharedCapturePolicy::CaptureDescriptor;
    struct Limits {
        std::size_t slotCount = 0;
        std::size_t receiverCapacity = 0;
        std::size_t residentReceiverCapacity = 0;
    };
    struct Handle {
        std::uint64_t session = 0;
        std::uint64_t instance = 0;
        std::int32_t slot = -1;
        bool operator==(const Handle&) const = default;
    };
    struct SampleBlock;
    class AudioSink;
    struct ReceiverSpec {
        Handle handle;
        SharedCapturePolicy::SliceDescriptor passband;
        WdspChannel::Config dsp;
        Capture capture;
        bool extractRf = false;
        bool conjugateIq = false;
        std::uint64_t epoch = 0;
        bool operator==(const ReceiverSpec&) const = default;
    };

    enum class ProcessingFailureReason { NoExtractor, SessionMismatch, Extraction, DspProcess, AudioLattice };
    struct ProcessingFailure {
        ProcessingFailureReason reason = ProcessingFailureReason::Extraction;
        WdspChannel::ProcessResult processResult = WdspChannel::ProcessResult::Ok;
        std::uint64_t expectedCaptureFirst = 0;
        std::uint64_t captureFirst = 0;
        std::uint64_t captureFrames = 0;
        std::uint64_t iqFirst = 0;
        std::uint64_t iqFrames = 0;
        bool hasExpectedCaptureFirst = false;
        bool hasIqFirst = false;
        std::optional<RtlRfExtractor::Failure> extraction;
        bool operator==(const ProcessingFailure&) const = default;
    };

    class Receiver {
    public:
        virtual ~Receiver() = default;
        virtual WdspChannel::ProcessResult processIq(std::span<const float> i,
            std::span<const float> q) noexcept = 0;
        virtual std::span<const float> left() const noexcept = 0;
        virtual std::span<const float> right() const noexcept = 0;
        virtual bool processCapture(const SampleBlock&, AudioSink&) noexcept { return false; }
        virtual std::optional<ProcessingFailure> processingFailure() const noexcept { return std::nullopt; }
        virtual bool outputSettledForTest() const noexcept { return true; }
    };
    class AudioSink {
    public:
        virtual ~AudioSink() = default;
        virtual void audioBlock(const ReceiverSpec& spec, std::uint64_t firstSample,
            std::span<const float> left, std::span<const float> right, bool discontinuity) noexcept = 0;
        virtual void audioBlockWithStatus(const ReceiverSpec& spec, std::uint64_t firstSample,
            std::span<const float> left, std::span<const float> right, bool discontinuity,
            std::optional<AetherSDR::WfmReceptionDiagnostics> reception) noexcept
        {
            (void)reception;
            audioBlock(spec, firstSample, left, right, discontinuity);
        }
    };
    using Prepare = std::function<std::unique_ptr<Receiver>(
        const ReceiverSpec&, WdspChannel::Reservation&, std::string&)>;

    struct ReceiverView {
        const ReceiverSpec* spec = nullptr;
        Receiver* receiver = nullptr;
    };
    struct SampleBlock {
        std::uint64_t session = 0;
        Capture capture;
        std::uint64_t firstSample = 0;
        bool discontinuity = false;
        std::span<const std::complex<float>> samples;
    };
    class BlockProcessor {
    public:
        virtual ~BlockProcessor() = default;
        virtual void process(const SampleBlock& block,
            std::span<const ReceiverView> receivers) noexcept = 0;
    };

    class SampleReader final {
    public:
        SampleReader() = default;
        SampleReader(SampleReader&& other) noexcept;
        SampleReader& operator=(SampleReader&& other) noexcept;
        ~SampleReader();
        SampleReader(const SampleReader&) = delete;
        SampleReader& operator=(const SampleReader&) = delete;
        bool processBlock(const SampleBlock& block, BlockProcessor& processor,
                          std::uint64_t adoptionRevision = 0) noexcept;
        std::uint64_t activeRevision() const noexcept;
        bool outputSettledForTest() const noexcept;
        bool adoptPrepared(std::uint64_t session, const Capture& capture,
                           std::uint64_t revision) noexcept;
        void stop();
        explicit operator bool() const noexcept { return static_cast<bool>(m_state); }

    private:
        friend class RtlReceiverRegistry;
        explicit SampleReader(std::shared_ptr<State> state);
        std::shared_ptr<State> m_state;
        int m_active = -1;
        std::uint64_t m_nextSample = 0;
        bool m_continuous = false;
    };

    enum class Result {
        Accepted, Invalid, Busy, NoSlot, ResourceLimit, PreparationFailed, Closed
    };
    struct Status {
        Result result = Result::Closed;
        std::uint64_t session = 0;
        std::uint64_t requested = 0;
        std::uint64_t prepared = 0;
        std::uint64_t published = 0;
        std::size_t residentReceivers = 0;
        bool preparing = false;
        bool pending = false;
        std::string error;
    };

    explicit RtlReceiverRegistry(Limits limits, Prepare prepare = {});
    ~RtlReceiverRegistry();
    RtlReceiverRegistry(const RtlReceiverRegistry&) = delete;
    RtlReceiverRegistry& operator=(const RtlReceiverRegistry&) = delete;
    explicit operator bool() const noexcept { return static_cast<bool>(m_state); }

    std::uint64_t beginSession(const Capture& capture);
    std::optional<Handle> reserveSlot(std::optional<int> preferred = std::nullopt);
    bool slotAwaitingRetirement(int slot) const;
    Result cancelReservation(Handle handle);
    std::optional<Handle> currentHandle(int slot) const;
    Result submit(const Capture& capture, std::span<const ReceiverSpec> desired);
    Result submitVerifiedRollback(const Capture& capture, std::span<const ReceiverSpec> desired);
    void cancelSession();
    SampleReader attachReader();
    Status service();

private:
    Result submitImpl(const Capture&, std::span<const ReceiverSpec>, bool verifiedRollback);
    static std::shared_ptr<Executor> executor();
    std::shared_ptr<State> m_state;
};

}
