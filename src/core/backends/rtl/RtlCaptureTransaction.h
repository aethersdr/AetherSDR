#pragma once

#include "core/SharedCapturePolicy.h"
#include "core/backends/NoiseBlankerKind.h"
#include "RtlTrackingNotches.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace AetherSDR::rtl {

// What is known of the path to the dongle. USB reads its settings back; an
// rtl_tcp server only streams.
struct RtlLinkStatus {
    bool confirmsSettings = true;
    int rateMismatch = 0;               // -1 slower than requested, 1 faster
    std::uint32_t measuredRateHz = 0;   // 0 until measured
    bool operator==(const RtlLinkStatus&) const = default;
};

class RtlCaptureTransaction final {
public:
    enum class Mode { Am, Sam, Fm, Fmn, Wfm, Usb, Lsb, Cw, Cwr };
    struct Hardware {
        std::uint32_t centerHz = 95'200'000;
        std::uint32_t sampleRateHz = 2'400'000;
        int directSampling = 0;
        int offsetTuning = 0;
        int ppm = 0;
        int gainTenths = 240;
        bool operator==(const Hardware&) const = default;
    };
    struct Receiver {
        SharedCapturePolicy::SliceDescriptor passband;
        Mode mode = Mode::Wfm;
        int audioGain = 100;
        int audioPan = 50;
        bool audioMute = false;
        bool squelchEnabled = false;
        int squelchLevel = 20;
        int wfmDeemphasisUs = 75;
        bool wfmForceMono = false;
        bool automaticSquelch = false;
        int automaticSquelchMarginDb = 10;
        int agcMode = 3;
        int agcThreshold = 65;
        int agcOffLevel = 10;
        int cwPitchHz = 600;
        bool ritEnabled = false;
        int ritOffsetHz = 0;
        NoiseBlankerKind nbKind = NoiseBlankerKind::Off;
        int nbLevel = 50;
        NoiseBlankerFill nbFill = NoiseBlankerFill::Zero;
        bool apfEnabled = false;
        int apfLevel = 50;
        bool nrEnabled = false;
        int nrLevel = 50;
        bool anfEnabled = false;
        int anfLevel = 50;
        bool mnEnabled = false;
        int mnLevel = 50;

        bool operator==(const Receiver&) const = default;
    };
    struct Desired {
        struct CenteredView {
            double centerHz = 0;
            double spanHz = 0;
        };
        Hardware hardware;
        std::vector<Receiver> receivers;
        RtlTrackingNotches trackingNotches;
        bool automaticDirectSampling = true;
        bool dcSuppression = false;
        bool avoidDc = false;
        std::optional<int> followReceiverId;
        std::optional<CenteredView> centeredView;
    };
    struct Token {
        std::uint64_t session = 0;
        std::uint64_t revision = 0;
        bool operator==(const Token&) const = default;
    };
    struct State {
        Token token;
        Hardware hardware;
        SharedCapturePolicy::CaptureDescriptor capture;
        std::vector<int> receivingIds;
        std::vector<Receiver> receivers;
        RtlTrackingNotches trackingNotches;
        bool automaticDirectSampling = true;
        bool dcSuppression = false;
    };
    struct Work {
        Token token;
        State target;
        std::optional<State> before;
        bool hardwareChanged = false;
        bool compensation = false;
        std::uint64_t operation = 0;
    };
    enum class Control { DirectSampling, SampleRate, Ppm, OffsetTuning, Center, Gain };
    class DeviceOperations {
    public:
        virtual ~DeviceOperations() = default;
        virtual bool set(Control control, std::int64_t value) = 0;
        virtual std::optional<Hardware> read() = 0;
    };
    enum class ResultCode { Applied, Restored, Invalid };
    struct Result {
        Token token;
        ResultCode code = ResultCode::Invalid;
        std::optional<State> actual;
        std::uint64_t operation = 0;
    };
    enum class Completion { Ignored, Published, Failed, Compensating, Invalidated };
    struct Submission {
        Token token;
        SharedCapturePolicy::Error error = SharedCapturePolicy::Error::None;
        explicit operator bool() const { return token.revision != 0; }
    };

    explicit RtlCaptureTransaction(SharedCapturePolicy::ReceiverLimits limits);
    std::uint64_t beginSession();
    void endSession();
    Submission submit(const Desired& desired);
    std::optional<Work> takeWork();
    Completion complete(const Result& result);
    const std::optional<State>& confirmed() const { return m_confirmed; }
    std::size_t pendingCount() const { return m_pending ? 1 : 0; }
    bool busy() const { return m_active.has_value() || m_pending.has_value(); }
    Token requested() const { return {m_session, m_revision}; }

    static Result execute(const Work& work, DeviceOperations& device);
    static constexpr double kDcSeparationHz = 48'000;
    static bool dcClear(const State& state);

private:
    SharedCapturePolicy::ReceiverLimits m_limits;
    std::uint64_t m_session = 0;
    std::uint64_t m_revision = 0;
    std::optional<State> m_confirmed;
    std::optional<State> m_pending;
    std::optional<Work> m_active;
    bool m_open = false;
    bool m_dispatched = false;
    std::uint64_t m_operation = 0;
};

}
