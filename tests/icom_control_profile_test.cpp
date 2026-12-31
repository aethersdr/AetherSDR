// Focused recovery of PR #5436's deterministic control coverage after the
// broader radio_capability_gating_test retirement (#5452, recovery #5443).
// No connectRadio(), event-loop waits, sockets or firmware peer: the session
// is unstarted and frames/state are injected through the existing test seam.
#include "core/backends/ModelControlRequest.h"
#include "core/backends/icom/IcomCivBackend.h"
#include "core/backends/icom/IcomScope.h"
#include "core/backends/icom/IcomSession.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "TestSettingsProfile.h"
#include "TxTestAuthority.h"

#include <QCoreApplication>
#include <QString>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

using namespace AetherSDR;

namespace AetherSDR::icom {
struct IcomCivBackendTestAccess {
    static void selectModel(IcomCivBackend& backend, const IcomModel& model)
    {
        backend.m_model = &model;
    }

    static void frequencyReply(IcomCivBackend& backend, std::uint64_t hz)
    {
        backend.m_sessionGeneration = 1;
        CivFrame frame;
        frame.cmd = cmd::kReadFreq;
        frame.data = encodeFreq(hz);
        backend.onCivFrame(frame, 1);
    }

    static void deliverCwPitch(IcomCivBackend& backend, int raw)
    {
        backend.m_connected = true;
        backend.m_sessionGeneration = 1;
        CivFrame frame;
        frame.from = backend.m_model->civAddress;
        frame.to = kControllerAddress;
        frame.cmd = 0x14;
        frame.hasSub = true;
        frame.sub = 0x09;
        frame.data = {static_cast<std::uint8_t>(raw / 100),
                      static_cast<std::uint8_t>(((raw % 100) / 10) * 16 + raw % 10)};
        backend.onCivFrame(frame, 1);
    }

    static void deliverDataBandwidth(IcomCivBackend& backend, int item, int packed)
    {
        backend.m_connected = true;
        backend.m_sessionGeneration = 1;
        backend.m_dataMode = true;
        CivFrame frame;
        frame.cmd = 0x1a;
        frame.hasSub = true;
        frame.sub = 0x05;
        frame.data = {0, static_cast<std::uint8_t>((item / 10) * 16 + item % 10),
                      static_cast<std::uint8_t>(packed)};
        backend.onCivFrame(frame, 1);
    }

    static bool queuesNativeControlPolls(IcomCivBackend& backend, int expectedDataTbwItem = 17)
    {
        backend.m_controlPollPhase = 2;
        backend.m_dataMode = true;
        backend.onLinkTick();
        const auto queued = [&](const std::vector<std::uint8_t>& frame) {
            return queuedFrame(backend, frame);
        };
        const std::uint8_t address = backend.m_session->civAddress();
        return queued(cmdReadLevel(address, level::kSquelch))
            && queued(cmdReadLevel(address, level::kCwPitch))
            && queued(cmdReadLevel(address, level::kKeySpeed))
            && queued(cmdReadFunction(address, func::kTxBandwidth))
            && queued(cmdReadSetting(address, expectedDataTbwItem));
    }

    static std::optional<IcomCivScheduler::Priority> queuedPriority(
        const IcomCivBackend& backend, const std::vector<std::uint8_t>& frame)
    {
        for (const auto& queued : backend.m_civScheduler.m_queue) {
            if (queued.request.frame == frame) {
                return queued.request.priority;
            }
        }
        return std::nullopt;
    }

    static void triggerConnectBurst(IcomCivBackend& backend)
    {
        backend.sendConnectReadBurst();
    }

    static void setMode(IcomCivBackend& backend, CivMode mode)
    {
        backend.m_mode = mode;
    }

    static void setXfcReleaseRequired(IcomCivBackend& backend, bool required)
    {
        backend.m_xfcReleaseRequired = required;
    }

    static void triggerMeterTick(IcomCivBackend& backend)
    {
        backend.m_lastPttPollMs = -1000;
        backend.onMeterTick();
    }

    static void triggerLinkTick(IcomCivBackend& backend, int phaseBefore)
    {
        backend.m_controlPollPhase = phaseBefore;
        backend.onLinkTick();
    }

    static void clearQueue(IcomCivBackend& backend)
    {
        (void)backend.m_civScheduler.reset();
    }

    static void controlReply(IcomCivBackend& backend, std::uint8_t sub, std::uint8_t value)
    {
        CivFrame frame;
        frame.from = backend.m_session->civAddress();
        frame.to = kControllerAddress;
        frame.cmd = cmd::kControl;
        frame.hasSub = true;
        frame.sub = sub;
        frame.data = {value};
        backend.onCivFrame(frame, backend.m_sessionGeneration);
    }

    static void acknowledge(IcomCivBackend& backend, std::uint8_t code)
    {
        CivFrame frame;
        frame.from = backend.m_session->civAddress();
        frame.to = kControllerAddress;
        frame.cmd = code;
        backend.onCivFrame(frame, backend.m_sessionGeneration);
    }

    static bool rejectTunerRead(IcomCivBackend& backend)
    {
        clearQueue(backend);
        const std::uint8_t addr = backend.m_session->civAddress();
        backend.queueTunerReadIfSupported(addr, IcomCivScheduler::Priority::Control);
        const auto request = backend.m_civScheduler.takeNext(backend.nowMs());
        if (!request || request->frame != cmdReadTuner(addr)) {
            return false;
        }
        acknowledge(backend, kCivNg);
        return backend.m_civScheduler.idle();
    }

    static bool pollsTuner(IcomCivBackend& backend)
    {
        clearQueue(backend);
        triggerLinkTick(backend, 1);
        return queuedFrame(backend, cmdReadTuner(backend.m_session->civAddress()));
    }

    enum class TunerCase { RefusedBypass, Timeout, RefusedRead, Confirmed, InProgress };

    static bool tunerRecovers(const IcomModel& model, TunerCase scenario)
    {
        TxTestAuthority authority;
        IcomCivBackend backend;
        prepareSession(backend, model);
        backend.setTransmitContext(authority.context);
        const bool start = scenario != TunerCase::RefusedBypass;
        if (!start) {
            if (!rejectTunerRead(backend)) {
                return false;
            }
            // Retain the backend's backoff but reset the 25 ms dispatch slot.
            clearQueue(backend);
        }
        const std::uint8_t addr = model.civAddress;
        backend.setAtu(start, authority.operation);
        dispatchReady(backend);
        IcomCivScheduler& scheduler = backend.m_civScheduler;
        if (scheduler.m_inFlight.size() != 1
            || scheduler.m_inFlight.front().request.frame != cmdSetTuner(addr, start ? 2 : 0)) {
            return false;
        }
        acknowledge(backend, scenario == TunerCase::InProgress ? kCivOk : kCivNg);
        const qint64 now = backend.nowMs() + 100;
        const auto confirmation = scheduler.takeNext(now);
        if (!confirmation || confirmation->frame != cmdReadTuner(addr)) {
            return false;
        }
        if (scenario == TunerCase::Timeout || scenario == TunerCase::RefusedBypass) {
            (void)scheduler.takeNext(now + IcomCivScheduler::kReadTimeoutMs + 1);
            if (scheduler.stats().lastTimeoutKey != "tuner") {
                return false;
            }
        } else if (scenario == TunerCase::RefusedRead) {
            acknowledge(backend, kCivNg);
        } else if (scenario == TunerCase::InProgress) {
            controlReply(backend, control::kTuner, 2);
            if (!rejectTunerRead(backend)) {
                return false;
            }
        } else {
            controlReply(backend, control::kTuner, 0);
        }
        if (!pollsTuner(backend)) {
            return false;
        }
        controlReply(backend, control::kTuner, 1);
        return rejectTunerRead(backend) && !pollsTuner(backend);
    }

    static bool pollsByPhase(IcomCivBackend& backend)
    {
        const std::uint8_t addr = backend.m_session->civAddress();
        for (int phase = 1; phase <= 6; ++phase) {
            clearQueue(backend);
            backend.onLinkTick();
            const auto due = [&](const std::vector<std::uint8_t>& frame, int group) {
                return queuedFrame(backend, frame) == (phase % 3 == group);
            };
            if (!due(cmdReadLevel(addr, level::kSquelch), 0)
                || !due(cmdReadFunction(addr, func::kTxBandwidth), 0)
                || !due(cmdReadFunction(addr, func::kPreamp), 2)
                || !due(cmdReadFunction(addr, func::kAgc), 2)
                || !due(cmdReadAttenuator(addr), 2) || !due(cmdReadTuner(addr), 2)) {
                return false;
            }
            for (std::uint8_t levelId : {level::kRf, level::kMicGain, level::kMonitor,
                                        level::kVoxGain, level::kNotchPos, level::kNrLevel,
                                        level::kNbLevel, level::kRfPower}) {
                if (!due(cmdReadLevel(addr, levelId), 1)) {
                    return false;
                }
            }
            for (std::uint8_t sub : {tuneOffset::kFrequency, tuneOffset::kRitOnOff,
                                     tuneOffset::kXitOnOff}) {
                if (!due(cmdReadTuneOffset(addr, sub), 2)) {
                    return false;
                }
            }
        }
        // The control polls pause while keyed or tuning, but RF power is
        // still read on one tick in three: during TUNE the reply is the
        // carrier's level, which the client transverter Max Power checks
        // (#6472). Nothing else is read then.
        const auto readsOnlyRfPowerInThree = [&](bool tuning) {
            int reads = 0;
            for (int tick = 0; tick < 3; ++tick) {
                clearQueue(backend);
                (tuning ? backend.m_tuning : backend.m_keyed) = true;
                backend.onLinkTick();
                (tuning ? backend.m_tuning : backend.m_keyed) = false;
                reads += queuedFrame(backend, cmdReadLevel(addr, level::kRfPower));
                if (queuedFrame(backend, cmdReadLevel(addr, level::kRfPower))
                    && !queuedAllowedDuringTx(backend, cmdReadLevel(addr, level::kRfPower))) {
                    return false;   // the scheduler would hold it until unkey
                }
                if (queuedFrame(backend, cmdReadLevel(addr, level::kMicGain))
                    || queuedFrame(backend, cmdReadLevel(addr, level::kSquelch))) {
                    return false;
                }
            }
            return reads == 1;
        };
        return readsOnlyRfPowerInThree(true) && readsOnlyRfPowerInThree(false);
    }

    static void selectCwMode(IcomCivBackend& backend, bool reverse)
    {
        backend.m_mode = reverse ? CivMode::CwR : CivMode::Cw;
        backend.m_dataMode = false;
    }

    static bool tuning(const IcomCivBackend& backend) { return backend.m_tuning; }
    static int power(const IcomCivBackend& backend) { return backend.m_txPowerPercent; }

    static void prepareSession(IcomCivBackend& backend,
                               const IcomModel& model)
    {
        backend.m_model = &model;
        backend.m_connected = true;
        backend.m_session = std::make_unique<IcomSession>();
        backend.m_session->setCivAddress(model.civAddress);
        // Routine polling waits for a VERIFIED CI-V identity (#5164), so a
        // fixture that only sets m_model would see onLinkTick() return before
        // queueing anything. A real session reaches this state by way of a
        // 19 00 reply, which is what these two fields record; the table's
        // civAddress is that model's factory-default address and model ID.
        backend.m_civReported = model.civAddress;
        backend.m_civModelId = model.civAddress;
    }

    static void antennaReply(IcomCivBackend& b, std::uint8_t sub,
                             std::vector<std::uint8_t> data, std::uint64_t generation = 1)
    {
        b.m_sessionGeneration = 1;
        CivFrame frame;
        frame.cmd = cmd::kRxAntenna;
        frame.hasSub = true;
        frame.sub = sub;
        frame.data = std::move(data);
        b.onCivFrame(frame, generation);
    }
    static void duplexReply(IcomCivBackend& b, std::vector<std::uint8_t> data,
                            std::uint8_t command = cmd::kDuplex)
    {
        b.m_sessionGeneration = 1;
        CivFrame frame;
        frame.from = b.m_model->civAddress;
        frame.to = kControllerAddress;
        frame.cmd = command;
        frame.data = std::move(data);
        b.onCivFrame(frame, 1);
    }
    static bool antennaReads(IcomCivBackend& b, bool startup)
    {
        b.m_controlPollPhase = 2; // next tick is the three-second controls group
        if (startup) { b.sendConnectReadBurst(); }
        else { b.onLinkTick(); }
        const auto read = cmdReadRxAntenna(b.m_session->civAddress());
        return std::any_of(b.m_civScheduler.m_queue.begin(), b.m_civScheduler.m_queue.end(),
            [&](const auto& request) { return request.request.frame == read; });
    }
    static bool antennaReplyCompletesRead(IcomCivBackend& b)
    {
        b.queueRead(cmdReadRxAntenna(b.m_session->civAddress()), "rx.antenna",
                    IcomCivScheduler::Priority::Control);
        const auto now = b.m_civScheduler.m_queue.front().enqueuedAtMs;
        if (!b.m_civScheduler.takeNext(now)) { return false; }
        CivFrame reply;
        reply.cmd = cmd::kRxAntenna;
        reply.hasSub = true;
        reply.sub = 0;
        reply.data = {1};
        return b.m_civScheduler.observe(reply, now + 5) == IcomCivScheduler::Observation::Accepted
            && !b.m_civScheduler.stats().readInFlight
            && b.m_civScheduler.stats().timeouts == 0;
    }

    static void publishControls(IcomCivBackend& b) { b.publishModelControls(); }

    static bool antennaConfirmation(IcomCivBackend& b)
    {
        const auto write = cmdSetRxAntenna(b.m_session->civAddress(), true);
        const auto read = cmdReadRxAntenna(b.m_session->civAddress());
        return b.confirmationFor(write) == read && b.semanticKey(write) == b.semanticKey(read);
    }

    static bool queuedFrame(const IcomCivBackend& backend, const std::vector<std::uint8_t>& frame)
    {
        const auto match = [&](const auto& request) { return request.request.frame == frame; };
        return std::any_of(backend.m_civScheduler.m_queue.begin(),
                           backend.m_civScheduler.m_queue.end(), match)
            || std::any_of(backend.m_civScheduler.m_inFlight.begin(),
                           backend.m_civScheduler.m_inFlight.end(), match);
    }

    // A matching queued read the scheduler sends while transmitting.
    static bool queuedAllowedDuringTx(const IcomCivBackend& backend,
                                      const std::vector<std::uint8_t>& frame)
    {
        const auto match = [&](const auto& queued) {
            return queued.request.frame == frame && queued.request.allowDuringTx;
        };
        return std::any_of(backend.m_civScheduler.m_queue.begin(),
                           backend.m_civScheduler.m_queue.end(), match)
            || std::any_of(backend.m_civScheduler.m_inFlight.begin(),
                           backend.m_civScheduler.m_inFlight.end(), match);
    }

    // Longest holdoff for a matching read. A range transition can already have queued an immediate read.
    static std::int64_t queuedHoldOffMs(const IcomCivBackend& backend,
                                        const std::vector<std::uint8_t>& frame)
    {
        std::int64_t holdoff = -1;
        for (const auto& entry : backend.m_civScheduler.m_queue) {
            if (entry.request.frame == frame) {
                holdoff = std::max(holdoff, entry.request.notBeforeMs - entry.enqueuedAtMs);
            }
        }
        return holdoff;
    }

    static bool interlockReadSurvivesEarlierRead(const IcomModel& model,
                                                 bool attenuatorWrite, bool inFlight)
    {
        IcomCivBackend backend;
        prepareSession(backend, model);
        backend.m_frequencyHz = 14'200'000;
        const std::vector<std::uint8_t> read = attenuatorWrite
            ? cmdReadFunction(model.civAddress, func::kPreamp)
            : cmdReadAttenuator(model.civAddress);
        backend.queueRead(read, backend.semanticKey(read), IcomCivScheduler::Priority::Operator);
        if (inFlight && !backend.m_civScheduler.takeNext(backend.nowMs())) {
            return false;
        }
        if (attenuatorWrite) {
            backend.setPanAttenuator(QString(), 1);
        } else {
            backend.setPanPreamp(QString(), 1);
        }
        return std::any_of(backend.m_civScheduler.m_queue.begin(),
                           backend.m_civScheduler.m_queue.end(), [&](const auto& entry) {
            return entry.request.frame == read
                && entry.request.notBeforeMs - entry.enqueuedAtMs >= 50;
        });
    }

    static QString lastOutboundCiv(const IcomCivBackend& backend)
    {
        return backend.m_lastOutboundCiv;
    }

    static void dispatchReady(IcomCivBackend& backend)
    {
        // sendUserCommand samples its pump time before enqueue samples its own
        // deadline. Crossing a millisecond leaves the write for the next tick.
        // Drive that tick explicitly; this fixture never runs the event loop.
        backend.pumpCiv(backend.nowMs());
    }

    static void deliverSquelch(IcomCivBackend& backend, int raw)
    {
        backend.m_sessionGeneration = 1;
        CivFrame frame;
        frame.cmd = cmd::kLevel;
        frame.hasSub = true;
        frame.sub = level::kSquelch;
        frame.data = {static_cast<std::uint8_t>(raw / 100),
                      static_cast<std::uint8_t>(((raw % 100) / 10) * 16 + raw % 10)};
        backend.onCivFrame(frame, 1);
    }

    static void setConnected(IcomCivBackend& backend, bool connected)
    {
        backend.m_connected = connected;
    }

    static std::size_t queuedRequestCount(const IcomCivBackend& backend)
    {
        return backend.m_civScheduler.m_queue.size();
    }

    static bool noTunerActivity(const IcomCivBackend& backend)
    {
        return backend.m_civScheduler.idle()
            && backend.m_lastOutboundCiv.isEmpty()
            && !backend.m_tunerStatusPending;
    }
};
} // namespace AetherSDR::icom

static int g_failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

class IcomWithoutTextKeying final : public icom::IcomCivBackend {
public:
    RadioCapabilities capabilities() const override
    {
        RadioCapabilities caps = IcomCivBackend::capabilities();
        caps.hasRadioSideCwKeyer = false;
        return caps;
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("icom_control_profile_test"));
    if (!settings.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    using namespace AetherSDR::icom;
    {
        using Field = TransmitControlRequest::Field;
        struct Setting {
            TransmitControlRequest request;
            const char* frame;
        };
        const Setting commands[] = {
            {{Field::CwSpeed, 28}, "14 0c 01 34"},
            {{Field::CwPitch, 600}, "14 09 01 28"},
            {{Field::CwBreakIn, true}, "16 47 01"},
        };
        const IcomModel* model = modelForName("IC-9700");
        check(model != nullptr, "the IC-9700 resolves for physical CW settings");
        if (model) {
            for (const Setting& setting : commands) {
                IcomWithoutTextKeying backend;
                IcomCivBackendTestAccess::prepareSession(backend, *model);
                check(backend.requestTransmitControl(setting.request, TunePowerContext::Deferred)
                          == ReceiveDispatch::Dispatched,
                      "physical CW settings are dispatched when text keying is unavailable");
                IcomCivBackendTestAccess::dispatchReady(backend);
                check(IcomCivBackendTestAccess::lastOutboundCiv(backend)
                          == QString::fromLatin1(setting.frame),
                      "physical CW settings send the documented CI-V command");
            }
        }

        for (const char* name : {"IC-705", "IC-9700", "IC-7610", "IC-7760",
                                 "IC-7851", "IC-7300", "IC-7300MK2", "IC-905"}) {
            const IcomModel* supported = modelForName(name);
            check(supported != nullptr, "documented physical CW model resolves");
            if (!supported) { continue; }
            IcomCivBackend backend;
            IcomCivBackendTestAccess::selectModel(backend, *supported);
            const RadioCapabilities caps = backend.capabilities();
            const auto limits = caps.cwControlLimits();
            check(caps.cwKeyerControl && caps.receiveCwPitchControl
                      && caps.hasRadioSideCwKeyer && limits.minimumWpm == 6
                      && limits.maximumWpm == 48 && limits.minimumPitchHz == 300
                      && limits.maximumPitchHz == 900,
                  "documented models declare the physical CW limits independently of CWK");
        }

        const IcomModel* receiveOnly = modelForName("IC-7110");
        check(receiveOnly != nullptr, "the IC-7110 resolves for receive pitch");
        if (receiveOnly) {
            for (const Setting& setting : commands) {
                IcomCivBackend backend;
                IcomCivBackendTestAccess::prepareSession(backend, *receiveOnly);
                const bool receivePitch = setting.request.field == Field::CwPitch;
                const auto expected = receivePitch ? ReceiveDispatch::Dispatched
                                                   : ReceiveDispatch::Unsupported;
                check(backend.requestTransmitControl(setting.request, TunePowerContext::Deferred)
                          == expected,
                      "the receive-only IC-7110 accepts CW pitch alone");
                IcomCivBackendTestAccess::dispatchReady(backend);
                const auto frame = receivePitch ? QString::fromLatin1(setting.frame) : QString{};
                check(IcomCivBackendTestAccess::lastOutboundCiv(backend) == frame,
                      "the receive-only profile writes only the CI-V pitch setting");
            }

            IcomCivBackend backend;
            IcomCivBackendTestAccess::prepareSession(backend, *receiveOnly);
            const RadioCapabilities caps = backend.capabilities();
            check(!caps.cwKeyerControl && !caps.hasRadioSideCwKeyer && !caps.canTransmit
                      && caps.receiveCwPitchControl
                      && caps.receiveCwPitchControl->stepHz == 5,
                  "the IC-7110 declares receive pitch without TX keyer controls");
            int pitch = -1;
            QObject::connect(&backend, &IRadioBackend::transmitChanged,
                             [&pitch](const TransmitDelta& delta) {
                if (delta.cwPitch) { pitch = *delta.cwPitch; }
            });
            check(backend.requestTransmitControl({Field::CwPitch, 605}, TunePowerContext::Deferred)
                      == ReceiveDispatch::Dispatched,
                  "the IC-7110 accepts a 5 Hz pitch detent");
            IcomCivBackendTestAccess::dispatchReady(backend);
            check(IcomCivBackendTestAccess::lastOutboundCiv(backend) == QStringLiteral("14 09 01 30"),
                  "IC-7110 pitch is encoded on the documented register");
            const auto pitchRead = cmdReadLevel(receiveOnly->civAddress, level::kCwPitch);
            check(IcomCivBackendTestAccess::queuedFrame(backend, pitchRead),
                  "the IC-7110 pitch write schedules a readback");
            IcomCivBackendTestAccess::deliverCwPitch(backend, 130);
            check(pitch == 605, "IC-7110 pitch readback preserves the 5 Hz detent");
            IcomCivBackendTestAccess::deliverCwPitch(backend, 256);
            check(pitch == 605, "IC-7110 ignores pitch readback outside the documented range");
            IcomCivBackend startup;
            IcomCivBackendTestAccess::prepareSession(startup, *receiveOnly);
            IcomCivBackendTestAccess::triggerConnectBurst(startup);
            check(IcomCivBackendTestAccess::queuedFrame(startup, pitchRead),
                  "the IC-7110 startup reads the radio's current CW pitch");
        }
    }
    {
        FlexBackend flex;
        const RadioCapabilities caps = flex.capabilities();
        check(caps.canCreateSlices, "Flex retains independent ordinary slice creation");
        check(caps.hasAgcThreshold && caps.hasAmCarrierLevel && caps.voxControl
                  && caps.voxControl->hasDelay,
              "Flex retains AGC threshold, AM carrier, and VOX delay");
        check(caps.txMonitorControl && caps.speechProcessorControl
                  && caps.speechProcessorControl->levelMaximum == 2
                  && caps.speechProcessorControl->label == QStringLiteral("PROC"),
              "Flex declares its monitor and its NOR/DX/DX+ PROC");
        check(!caps.hasModeIndependentSquelch, "Flex retains its mode-specific SQL policy");
        check(caps.cwSpeedMinWpm == 5 && caps.cwSpeedMaxWpm == 100
                  && caps.cwPitchMinHz == 100 && caps.cwPitchMaxHz == 6000
                  && caps.cwPitchStepHz == 10,
              "Flex retains its existing CW control ranges");
        hl2::Hl2Backend hl2Backend;
        check(!hl2Backend.capabilities().canCreateSlices,
              "HL2 paired receiver/pan topology does not expose independent creation");
        check(hl2Backend.capabilities().hasAgcThreshold, "HL2 retains host AGC threshold");
        check(!hl2Backend.capabilities().speechProcessorControl
                  && !hl2Backend.capabilities().voxControl
                  && !hl2Backend.capabilities().txMonitorControl,
              "HL2 declares no radio-side PROC, VOX or monitor (its PROC is ClientComp)");
    }
    {
        const IcomModel* ic705 = modelForName("IC-705");
        check(ic705 != nullptr, "the IC-705 resolves from the Icom model table");
        if (ic705) {
            for (const std::uint64_t hz : {3'668'000ULL, 50'000'000ULL, 70'000'000ULL, 74'799'999ULL}) {
                const auto labels = preampLabelsFor(*ic705, hz);
                check(labels.size() == 3 && labels[2] == "P.AMP2",
                      "IC-705 retains both preamps below 74.800 MHz");
            }
            for (const std::uint64_t hz : {0ULL, 74'800'000ULL, 144'300'000ULL, 442'000'000ULL}) {
                const auto labels = preampLabelsFor(*ic705, hz);
                check(labels.size() == 2 && labels[0] == "OFF" && labels[1] == "P.AMP1",
                      "IC-705 offers only shared stages at unknown or higher frequency");
            }
            for (const char* name : {"IC-9700", "IC-7300MK2"}) {
                const auto& model = *modelForName(name);
                check(std::ranges::equal(preampLabelsFor(model, 14'100'000), preampLabelsFor(model, 442'000'000)),
                      "other verified model ladders remain frequency independent");
            }
            IcomCivBackend att;
            IcomCivBackendTestAccess::prepareSession(att, *ic705);
            QList<int> labelCounts;
            int writes = 0;
            QObject::connect(&att, &IRadioBackend::panAttenuatorInfoChanged,
                [&](const QString&, const QStringList& labels) { labelCounts.append(labels.size()); });
            QObject::connect(&att, &IRadioBackend::panAttenuatorChanged,
                [&](const QString&, int) { ++writes; });
            att.setPanAttenuator({}, 1);
            check(writes == 0 && IcomCivBackendTestAccess::queuedRequestCount(att) == 0,
                  "unknown IC-705 frequency declines an ATT write");
            for (const auto hz : {74'799'999ULL, 74'800'000ULL, 145'500'000ULL, 14'200'000ULL}) {
                IcomCivBackendTestAccess::frequencyReply(att, hz);
                IcomCivBackendTestAccess::clearQueue(att);
                att.setPanAttenuator({}, 1);
                const bool available = hz < 74'800'000;
                const bool attQueued = IcomCivBackendTestAccess::queuedFrame(
                    att, cmdSetAttenuator(ic705->civAddress, 20));
                check(writes == 0 && attQueued == available,
                      "ATT writes follow confirmed IC-705 receive range without optimistic emission");
            }
            check(labelCounts == QList<int>{2, 1, 2},
                  "ATT availability changes once per confirmed range crossing");
            const auto& mk2 = *modelForName("IC-7300MK2");
            check(attenStepsFor(mk2, 0).size() == 2 && attenStepsFor(mk2, 145'500'000).size() == 2,
                  "IC-7300MK2 retains its model-wide ATT ladder");
            int pitch = -1;
            IcomCivBackend backend;
            IcomCivBackendTestAccess::selectModel(backend, *ic705);
            const RadioCapabilities caps = backend.capabilities();
            check(!caps.canCreateSlices, "Icom fixed receivers do not expose independent slice creation");
            check(caps.txPowerBands.size() == 1
                      && caps.txPowerMaxWattsAt(14'200'000.0) == 10.0,
                  "IC-705 alone declares its continuous 10 W rated-output range");
            QObject::connect(&backend, &IRadioBackend::transmitChanged,
                             [&pitch](const TransmitDelta& delta) {
                if (delta.cwPitch) {
                    pitch = *delta.cwPitch;
                }
            });
            IcomCivBackendTestAccess::deliverCwPitch(backend, 128);
            check(pitch == 601 && caps.cwPitchStepHz == 10,
                  "IC-705 retains its existing pitch conversion and step");
            check(!caps.hasModeIndependentSquelch, "IC-705 SQL policy remains unchanged");
            check(caps.hasFmRepeaterOffset, "IC-705 retains native repeater offsets");
            check(caps.vfoWideRepeaterDuplex.has_value(),
                  "IC-705 duplex is VFO-wide, so DUP+/DUP- outside FM is shown (#7702)");
            check(caps.hasCwTune, "IC-705 CW Tune policy remains unchanged");
            check(!caps.twoToneGenerator,
                  "no Icom declares a two-tone generator it does not have");
        }

        const IcomModel* ic7300Mk2 = modelForName("IC-7300MK2");
        check(ic7300Mk2 != nullptr,
              "the IC-7300MK2 resolves from the Icom model table");
        if (ic7300Mk2) {
            int pitch = -1;
            IcomCivBackend backend;
            IcomCivBackendTestAccess::selectModel(backend, *ic7300Mk2);
            const RadioCapabilities caps = backend.capabilities();
            check(caps.txPowerBands.isEmpty()
                      && caps.txPowerMaxWattsAt(14'200'000.0) == 100.0,
                  "IC-7300MK2 retains its unbanded 100 W capability path");
            check(!caps.hasAgcThreshold && !caps.hasAmCarrierLevel && caps.voxControl
                      && caps.voxControl->hasDelay,
                  "IC-7300MK2 declares unimplemented controls unavailable and VOX delay available");
            if (const IcomModel* ic9700 = modelForName("IC-9700")) {
                IcomCivBackend b9700;
                IcomCivBackendTestAccess::selectModel(b9700, *ic9700);
                const RadioCapabilities c9700 = b9700.capabilities();
                check(c9700.voxControl && !c9700.voxControl->hasDelay,
                      "IC-9700 keeps VOX delay disabled when voxDelayItem is unset");
            }
            check(caps.txMonitorControl && caps.speechProcessorControl
                      && caps.speechProcessorControl->levelMaximum == 10
                      && caps.speechProcessorControl->label == QStringLiteral("COMP"),
                  "IC-7300MK2 declares its VOX, monitor and radio-native COMP 0..10");
            IcomCivBackendTestAccess::prepareSession(backend, *ic7300Mk2);
            const auto queued = IcomCivBackendTestAccess::queuedRequestCount(backend);
            backend.setSliceAgc(0, QStringLiteral("off"), 0);
            check(!caps.agcModes.contains("off")
                      && IcomCivBackendTestAccess::queuedRequestCount(backend) == queued
                      && IcomCivBackendTestAccess::lastOutboundCiv(backend).isEmpty(),
                  "unsupported Icom AGC Off never writes Fast to the radio");
            check(caps.hasModeIndependentSquelch,
                  "IC-7300MK2 allows its native squelch in data and CW modes");
            check(!caps.hasPaTemperatureTelemetry,
                  "IC-7300MK2 does not declare PA temperature telemetry");
            check(caps.fmTonePresentation == FmTonePresentation::Ctcss
                      && caps.fmToneModes.contains(QStringLiteral("ctcss_tx"))
                      && caps.fmToneModes.contains(QStringLiteral("ctcss_txrx"))
                      && caps.fmDtcsCodes.isEmpty(),
                  "IC-7300MK2 offers Basic TONE and TSQL without Extended DTCS");
            check(!caps.hasFmRepeaterOffset, "MK2 does not advertise absent duplex commands");
            check(!caps.vfoWideRepeaterDuplex.has_value(),
                  "MK2 without duplex commands shows no duplex badge");
            check(!caps.hasCwTune, "MK2 does not advertise an unimplemented CW tune carrier");
            check(!caps.twoToneGenerator,
                  "MK2 setTune() is one sine wave and must not claim otherwise");
            {
                IcomCivBackend polled;
                IcomCivBackendTestAccess::prepareSession(polled, *ic7300Mk2);
                check(IcomCivBackendTestAccess::queuesNativeControlPolls(polled),
                      "MK2 periodic polling includes CW, squelch and active data TBW");
            }
            for (const bool reverse : {false, true}) {
                TxTestAuthority authority;
                IcomCivBackend cwBackend;
                cwBackend.setTransmitContext(authority.context);
                IcomCivBackendTestAccess::prepareSession(cwBackend, *ic7300Mk2);
                IcomCivBackendTestAccess::selectCwMode(cwBackend, reverse);
                const int power = IcomCivBackendTestAccess::power(cwBackend);
                cwBackend.setTune(true, 3, authority.operation);
                check(!IcomCivBackendTestAccess::tuning(cwBackend)
                          && IcomCivBackendTestAccess::power(cwBackend) == power
                          && IcomCivBackendTestAccess::lastOutboundCiv(cwBackend).isEmpty(),
                      "CW Tune refusal precedes power change, tone and PTT dispatch");
            }
            backend.setSliceRepeaterOffsetDir(0, QStringLiteral("up"));
            backend.setSliceFmRepeaterOffset(0, 600000);
            check(IcomCivBackendTestAccess::lastOutboundCiv(backend).isEmpty(),
                  "MK2 refuses undocumented repeater writes");
            check(caps.cwSpeedMinWpm == 6 && caps.cwSpeedMaxWpm == 48
                      && caps.cwPitchMinHz == 300 && caps.cwPitchMaxHz == 900,
                  "IC-7300MK2 CW ranges match CI-V endpoints");
            QObject::connect(&backend, &IRadioBackend::transmitChanged,
                             [&pitch](const TransmitDelta& delta) {
                if (delta.cwPitch) {
                    pitch = *delta.cwPitch;
                }
            });
            IcomCivBackendTestAccess::deliverCwPitch(backend, 128);
            check(pitch == 600 && caps.cwPitchStepHz == 5,
                  "IC-7300MK2 midpoint decodes to 600 Hz with 5 Hz controls");
            IcomCivBackendTestAccess::deliverCwPitch(backend, 0);
            check(pitch == 300, "IC-7300MK2 pitch minimum is 300 Hz");
            IcomCivBackendTestAccess::deliverCwPitch(backend, 255);
            check(pitch == 900, "IC-7300MK2 pitch maximum is 900 Hz");
        }

        const IcomModel* ic7851 = modelForName("IC-7851");
        check(ic7851 != nullptr, "the IC-7851 resolves from the Icom model table");
        if (ic7851) {
            IcomCivBackend backend;
            IcomCivBackendTestAccess::selectModel(backend, *ic7851);
            const RadioCapabilities caps = backend.capabilities();
            check(caps.hasSupplyVoltageTelemetry && caps.hasPaCurrentTelemetry
                      && caps.hasRadioDialLock && caps.txPowerMaxWatts == 200.0,
                  "IC-7851 publishes calibrated Vd/Id telemetry, dial lock, and 200 W max power");
            check(caps.cwPitchStepHz == 5 && caps.speechProcessorControl
                      && caps.speechProcessorControl->levelMaximum == 10
                      && caps.speechProcessorControl->label == QStringLiteral("COMP"),
                  "IC-7851 publishes 5 Hz CW pitch steps and 0..10 COMP");
            check(caps.fmTonePresentation == FmTonePresentation::Ctcss
                      && caps.fmToneModes.contains(QStringLiteral("ctcss_tx"))
                      && caps.fmToneModes.contains(QStringLiteral("ctcss_txrx"))
                      && caps.fmDtcsCodes.isEmpty(),
                  "IC-7851 offers Basic TONE and TSQL without Extended DTCS");
            check(caps.canRefreshMemories && caps.compressionMaximumDb == 30.0f,
                  "IC-7851 supports native DATA recall and reports 30 dB COMP");
            check(preampLabelsFor(*ic7851).size() == 3 && attenStepsFor(*ic7851).size() == 8,
                  "IC-7851 exposes 3 preamp labels and 8 attenuator steps");
        }

        // Official diagrams: the upper nibble is HIGH, the lower is LOW.
        // Exercise every pair through the actual reply handler, independently
        // of the writer so matching encoder/decoder mistakes cannot cancel out.
        for (const char* name : {"IC-7300MK2", "IC-705"}) {
            const IcomModel* model = modelForName(name);
            check(model != nullptr, "TBW model resolves");
            if (!model) {
                continue;
            }
            const auto profile = txBandwidthProfileFor(*model);
            check(profile.has_value(), "model has an official TBW profile");
            if (!profile) {
                continue;
            }
            int low = -1;
            int high = -1;
            IcomCivBackend backend;
            IcomCivBackendTestAccess::selectModel(backend, *model);
            QObject::connect(&backend, &IRadioBackend::transmitChanged,
                             [&](const TransmitDelta& delta) {
                if (delta.txFilterLow) {
                    low = *delta.txFilterLow;
                }
                if (delta.txFilterHigh) {
                    high = *delta.txFilterHigh;
                }
            });
            for (std::size_t h = 0; h < profile->highEdgesHz.size(); ++h) {
                for (std::size_t l = 0; l < profile->lowEdgesHz.size(); ++l) {
                    low = high = -1;
                    IcomCivBackendTestAccess::deliverDataBandwidth(
                        backend, profile->dataItem, static_cast<int>((h << 4) | l));
                    check(low == profile->lowEdgesHz[l] && high == profile->highEdgesHz[h],
                          "TBW reply respects official high/low nibble order");
                    IcomCivBackend writer;
                    IcomCivBackendTestAccess::prepareSession(writer, *model);
                    IcomCivBackendTestAccess::deliverDataBandwidth(writer, profile->dataItem, 0x30);
                    writer.setTxFilter(profile->lowEdgesHz[l], profile->highEdgesHz[h]);
                    IcomCivBackendTestAccess::dispatchReady(writer);
                    const QString expected = QStringLiteral("1a 05 00 %1 %2")
                        .arg((profile->dataItem / 10) * 16 + profile->dataItem % 10,
                             2, 16, QLatin1Char('0'))
                        .arg(static_cast<int>((h << 4) | l), 2, 16, QLatin1Char('0'));
                    check(IcomCivBackendTestAccess::lastOutboundCiv(writer) == expected,
                          "TBW writer sends the official high/low nibble order");
                }
            }
        }

    }
    // The radio interlocks preamp and ATT and reports neither side effect, so
    // a write to one stage must read the other back, or its button keeps the
    // old position until the next controls poll.
    for (const char* name : {"IC-7300MK2", "IC-705", "IC-9700"}) {
        const auto* model = modelForName(name);
        check(model != nullptr, "front-end interlock model resolves");
        if (!model) { continue; }
        const std::uint8_t address = model->civAddress;
        const bool hasAttenuator = !attenStepsFor(*model).empty();
        IcomCivBackend attWrite;
        IcomCivBackendTestAccess::prepareSession(attWrite, *model);
        if (hasAttenuator) { IcomCivBackendTestAccess::frequencyReply(attWrite, 14'200'000); }
        attWrite.setPanAttenuator(QString(), 1);
        if (hasAttenuator) {
            // Held behind the write, like its confirmation read: the radio
            // applies the interlock with the write, not before it.
            check(IcomCivBackendTestAccess::queuedHoldOffMs(
                      attWrite, cmdReadFunction(address, func::kPreamp)) >= 50,
                  "an ATT write reads the preamp back after the write");
        } else {
            check(IcomCivBackendTestAccess::queuedRequestCount(attWrite) == 0,
                  "an ATT write on a model with no attenuator sends nothing");
        }
        IcomCivBackend preampWrite;
        IcomCivBackendTestAccess::prepareSession(preampWrite, *model);
        if (hasAttenuator) { IcomCivBackendTestAccess::frequencyReply(preampWrite, 14'200'000); }
        preampWrite.setPanPreamp(QString(), 1);
        const std::int64_t attHoldOff =
            IcomCivBackendTestAccess::queuedHoldOffMs(preampWrite, cmdReadAttenuator(address));
        check(hasAttenuator ? attHoldOff >= 50 : attHoldOff == -1,
              "a preamp write reads ATT back after the write, where the model has one");
    }
    for (const char* name : {"IC-7300MK2", "IC-705"}) {
        const IcomModel* model = modelForName(name);
        if (!model) {
            continue;
        }
        for (const bool attenuatorWrite : {false, true}) {
            for (const bool inFlight : {false, true}) {
                check(IcomCivBackendTestAccess::interlockReadSurvivesEarlierRead(
                          *model, attenuatorWrite, inFlight),
                      "interlock read survives an earlier queued or in-flight stage read");
            }
        }
    }
    // The IC-7300MK2's S-meter squelch on the pan (#6180): measured carrier
    // pan peaks at the 14 03 value where 15 01 reads closed. Flex's
    // -160 + level scale missed the 1480 kHz point by 6 dB and the slope by
    // half, so the legacy record must not satisfy these checks.
    {
        const auto* mk2 = modelForName("IC-7300MK2");
        check(mk2 != nullptr, "the IC-7300MK2 resolves for the squelch scale");
        if (mk2) {
            IcomCivBackend backend;
            IcomCivBackendTestAccess::selectModel(backend, *mk2);
            const auto sql = backend.capabilities().squelchLevelScale;
            check(sql.has_value(), "the IC-7300MK2 publishes a squelch scale");
            if (sql) {
                // Level 63 writes 14 03 = 161 and level 78 writes 199; the
                // radio closed on carriers peaking at -103.2 (raw 160) and
                // -78.5 dBm (raw 199) on the pan.
                check(std::abs(sql->thresholdDb(63) - -103.2) < 2.5
                          && std::abs(sql->thresholdDb(78) - -78.5) < 1.5,
                      "the MK2 SQL line lands on the measured gate");
                check(!(*sql == legacyDbmSquelchScale()), "the MK2 no longer uses Flex's scale");
                check(!sql->autoSquelch, "MK2 Auto SQL is withdrawn: the gate reads the S-meter");
                check(sql->appliesTo(QStringLiteral("USB"))
                          && sql->appliesTo(QStringLiteral("LSB"))
                          && sql->appliesTo(QStringLiteral("CW"))
                          && sql->appliesTo(QStringLiteral("CWU"))
                          && sql->appliesTo(QStringLiteral("CWL"))
                          && sql->appliesTo(QStringLiteral("AM"))
                          && sql->appliesTo(QStringLiteral("DIGU"))
                          && sql->appliesTo(QStringLiteral("DIGL")),
                      "the MK2 SQL line covers its S-meter squelch modes");
                check(!sql->appliesTo(QStringLiteral("FM")) && !sql->appliesTo(QStringLiteral("DFM"))
                          && !sql->appliesTo(QStringLiteral("WFM")),
                      "FM noise squelch and WFM have no dB place on the MK2");
            }
            // The record is in the pan's dBm, and that axis is ScopeCalibration's
            // ESTIMATE. If the estimate moves, the measured line must move with it.
            const ScopeCalibration mk2Pan;
            check(mk2Pan.floorDbm == -140.0 && mk2Pan.spanDb == 80.0 && !mk2Pan.measured,
                  "the MK2 SQL record still matches the pan axis it was measured on");
        }
        for (const char* name : {"IC-705", "IC-9700"}) {
            const auto* model = modelForName(name);
            check(model != nullptr, "an unmeasured Icom resolves for the squelch scale");
            if (!model) { continue; }
            IcomCivBackend backend;
            IcomCivBackendTestAccess::selectModel(backend, *model);
            check(backend.capabilities().squelchLevelScale == legacyDbmSquelchScale(),
                  "an unmeasured Icom keeps Flex's squelch scale");
        }
    }
    check(cmdReadRxAntenna(0xB6) == std::vector<std::uint8_t>({0xFE,0xFE,0xB6,0xE0,0x12,0xFD}),
          "MK2 antenna read uses observed bare 12 form");
    for (const std::vector<uint8_t>& payload : {std::vector<uint8_t>{}, {2}, {0, 1}}) {
        IcomCivBackend backend;
        IcomCivBackendTestAccess::prepareSession(backend, *modelForName("IC-7300MK2"));
        const ControlSpec* antennaSpec = nullptr;
        for (const auto& spec : controlSpecs()) {
            if (spec.id == "rx.antenna") { antennaSpec = &spec; }
        }
        check(antennaSpec != nullptr, "antenna registry row exists");
        if (antennaSpec) {
            check(!backend.scrubDrive(*antennaSpec), "unread antenna cannot be scrubbed");
            IcomCivBackendTestAccess::antennaReply(backend, 0, payload);
            check(!backend.scrubDrive(*antennaSpec), "malformed first antenna reply cannot seed scrub");
            check(IcomCivBackendTestAccess::lastOutboundCiv(backend).isEmpty(),
                  "malformed antenna reply cannot cause a default antenna write");
        }
    }
    {
        const IcomModel* ic9700 = modelForName("IC-9700");
        check(ic9700 != nullptr, "the IC-9700 resolves from the Icom model table");
        if (ic9700) {
            IcomCivBackend backend;
            IcomCivBackendTestAccess::selectModel(backend, *ic9700);
            const auto proc = backend.capabilities().speechProcessorControl;
            check(proc && proc->levelMaximum == 100 && proc->label == QStringLiteral("COMP"),
                  "IC-9700 publishes its continuous COMP through the PROC record");
        }
        IcomCivBackend unknown;
        IcomCivBackendTestAccess::selectModel(unknown, unknownModel());
        const RadioCapabilities caps = unknown.capabilities();
        check(!caps.canTransmit && !caps.speechProcessorControl && !caps.voxControl
                  && !caps.txMonitorControl,
              "an unidentified (receive-only) Icom declares no PROC, VOX or monitor");
    }
    // #8151: with DUP off, an IC-9700 answers the 0F read with 0F 00. Its
    // profile says so, and 0F 00 is simplex from the first reply. The IC-705's
    // answer has not been captured, so it takes 0F 00 as simplex only after
    // reporting a shift in the same session.
    for (const char* name : {"IC-705", "IC-9700"}) {
        const auto* model = modelForName(name);
        check(model != nullptr, "duplex read test model resolves");
        if (!model) { continue; }
        const bool offReadsSplitOff = std::string_view(name) == "IC-9700";
        check(profileFor(*model).fmRepeater->duplexOffReadsSplitOff == offReadsSplitOff,
              "only the IC-9700 profile reads 0F 00 as DUP off from the first reply");
        IcomCivBackend b;
        IcomCivBackendTestAccess::prepareSession(b, *model);
        QString direction;
        std::optional<double> txOffset;
        int publications = 0;
        QObject::connect(&b, &IRadioBackend::sliceChanged, [&](int, const SliceDelta& delta) {
            if (delta.repeaterOffsetDir) { direction = *delta.repeaterOffsetDir; ++publications; }
            if (delta.txOffsetFreq) { txOffset = *delta.txOffsetFreq; }
        });
        IcomCivBackendTestAccess::duplexReply(b, {0x00});
        if (offReadsSplitOff) {
            check(publications == 1 && direction == "simplex",
                  "IC-9700: 0F 00 is DUP off before any shift is reported");
        } else {
            check(publications == 0,
                  "IC-705: 0F 00 says nothing about duplex before a shift is reported");
        }
        IcomCivBackendTestAccess::duplexReply(b, {0x12});
        check(direction == "up", "0F 12 is DUP+");
        IcomCivBackendTestAccess::duplexReply(b, {0x00, 0x00, 0x05}, cmd::kReadRepeaterOffset);
        check(txOffset && *txOffset == 5.0, "a 5 MHz offset reply under DUP+ is +5 MHz");
        IcomCivBackendTestAccess::duplexReply(b, {0x00});
        check(direction == "simplex" && txOffset && *txOffset == 0.0,
              "0F 00 after a reported shift is DUP off and clears the TX offset");
        txOffset.reset();
        IcomCivBackendTestAccess::duplexReply(b, {0x00, 0x00, 0x05}, cmd::kReadRepeaterOffset);
        check(txOffset && *txOffset == 0.0,
              "an offset reply after 0F 00 keeps the TX offset at 0");
        IcomCivBackendTestAccess::duplexReply(b, {0x11});
        check(direction == "down", "0F 11 is DUP-");
        IcomCivBackendTestAccess::duplexReply(b, {0x10});
        check(direction == "simplex", "0F 10 is still simplex");
        IcomCivBackendTestAccess::duplexReply(b, {0x12});
        int before = publications;
        IcomCivBackendTestAccess::duplexReply(b, {0x01});
        IcomCivBackendTestAccess::duplexReply(b, {0x00, 0x00});
        IcomCivBackendTestAccess::duplexReply(b, {});
        check(publications == before && direction == "up",
              "split-on and malformed 0F replies leave the shift alone");
        // DUP turned off on the panel while the link was down: the slice still
        // shows the old shift when the new session starts.
        // The startup reads ask 0F, then 0C.
        b.disconnectRadio();
        IcomCivBackendTestAccess::prepareSession(b, *model);
        IcomCivBackendTestAccess::duplexReply(b, {0x00});
        txOffset.reset();
        IcomCivBackendTestAccess::duplexReply(b, {0x00, 0x00, 0x05}, cmd::kReadRepeaterOffset);
        if (offReadsSplitOff) {
            check(publications == before + 1 && direction == "simplex"
                      && txOffset && *txOffset == 0.0,
                  "IC-9700: 0F 00 after a reconnect is DUP off and the TX offset 0");
        } else {
            check(publications == before && !txOffset,
                  "IC-705: a new session must see a shift again before 0F 00 counts");
        }
        // A DUP+ write the radio refuses: the backend caches it before the
        // radio confirms, and the radio keeps answering 0F 00.
        b.disconnectRadio();
        IcomCivBackendTestAccess::prepareSession(b, *model);
        b.setSliceRepeaterOffsetDir(0, QStringLiteral("up"));
        before = publications;
        IcomCivBackendTestAccess::duplexReply(b, {0x00});
        txOffset.reset();
        IcomCivBackendTestAccess::duplexReply(b, {0x00, 0x00, 0x05}, cmd::kReadRepeaterOffset);
        if (offReadsSplitOff) {
            check(publications == before + 1 && direction == "simplex"
                      && txOffset && *txOffset == 0.0,
                  "IC-9700: 0F 00 overrides a refused DUP+ write");
        } else {
            check(publications == before && txOffset && *txOffset == 5.0,
                  "IC-705: 0F 00 before a reported shift leaves the cached write");
        }
    }
    for (const char* name : {"IC-7300MK2", "IC-705", "IC-9700"}) {
        const auto* model = modelForName(name);
        check(model != nullptr, "antenna test model resolves");
        if (!model) { continue; }
        const bool supported = std::string(name) == "IC-7300MK2";
        IcomCivBackend b;
        IcomCivBackendTestAccess::prepareSession(b, *model);
        QString antenna;
        int publications = 0;
        QObject::connect(&b, &IRadioBackend::sliceChanged, [&](int, const SliceDelta& delta) {
            if (delta.rxAntenna) { antenna = *delta.rxAntenna; ++publications; }
        });
        IcomCivBackendTestAccess::antennaReply(b, 0, {1});
        check(supported ? antenna == "RX-ANT" : antenna.isEmpty(), "antenna adoption is model gated");
        const int before = publications;
        IcomCivBackendTestAccess::antennaReply(b, 0, {});
        IcomCivBackendTestAccess::antennaReply(b, 0, {2});
        IcomCivBackendTestAccess::antennaReply(b, 1, {0});
        IcomCivBackendTestAccess::antennaReply(b, 0, {0, 1});
        IcomCivBackendTestAccess::antennaReply(b, 0, {0}, 0);
        check(publications == before, "invalid and stale antenna replies cannot publish");
        IcomCivBackendTestAccess::antennaReply(b, 0, {0});
        check(supported ? antenna == "ANT1" : antenna.isEmpty(), "radio ANT1 return adopted");
        check(IcomCivBackendTestAccess::lastOutboundCiv(b).isEmpty(), "passive antenna adoption writes nothing");
        check(IcomCivBackendTestAccess::antennaReads(b, false) == supported, "periodic antenna read is model gated");
        IcomCivBackend startup;
        IcomCivBackendTestAccess::prepareSession(startup, *model);
        check(IcomCivBackendTestAccess::antennaReads(startup, true) == supported, "startup antenna read is model gated");
        if (supported) {
            check(IcomCivBackendTestAccess::antennaConfirmation(b), "antenna write confirmation shares generation");
            IcomCivBackend transaction;
            IcomCivBackendTestAccess::prepareSession(transaction, *model);
            check(IcomCivBackendTestAccess::antennaReplyCompletesRead(transaction),
                  "bare antenna read completes on subcommand-bearing reply without timeout");
        }
        {
            IcomCivBackend pub;
            IcomCivBackendTestAccess::prepareSession(pub, *model);
            QStringList rxList;
            QStringList txList;
            QObject::connect(&pub, &IRadioBackend::sliceChanged, [&](int, const SliceDelta& delta) {
                if (delta.rxAntennaList) { rxList = *delta.rxAntennaList; }
                if (delta.txAntennaList) { txList = *delta.txAntennaList; }
            });
            IcomCivBackendTestAccess::publishControls(pub);
            if (supported) {
                check(rxList == QStringList({QStringLiteral("ANT1"), QStringLiteral("RX-ANT")})
                          && txList == QStringList({QStringLiteral("ANT1")}),
                      "IC-7300MK2 publishes ANT1 and RX-ANT");
            } else {
                check(rxList == QStringList({QStringLiteral("ANT1")})
                          && txList == QStringList({QStringLiteral("ANT1")}),
                      "single-port Icom publishes only ANT1 so unsupported RX-ANT writes refuse");
            }
        }
    }
    // Icom has no squelch enable: the 14 03 threshold is the control. The
    // readback of our own "on at 0" write must not read as Off, or every
    // later setSquelch(receiveSquelchOn(), level) writes 0 again (#6172).
    for (const char* name : {"IC-7300MK2", "IC-705", "IC-9700"}) {
        const auto* model = modelForName(name);
        check(model != nullptr, "squelch test model resolves");
        if (!model) { continue; }
        IcomCivBackend b;
        IcomCivBackendTestAccess::prepareSession(b, *model);
        std::optional<bool> on;
        std::optional<int> level;
        QObject::connect(&b, &IRadioBackend::sliceChanged, [&](int, const SliceDelta& delta) {
            if (delta.squelchOn) { on = *delta.squelchOn; }
            if (delta.squelchLevel) { level = *delta.squelchLevel; }
        });
        IcomCivBackendTestAccess::deliverSquelch(b, 0);
        check(on == false && !level,
              "a connect-time 0 threshold reads as squelch off and publishes no level");
        b.setSliceSquelch(0, true, 0);
        IcomCivBackendTestAccess::deliverSquelch(b, 0);
        check(on == true && level == 0,
              "the readback of an on-at-0 write keeps squelch on");
        IcomCivBackendTestAccess::deliverSquelch(b, 0);
        check(on == true, "a periodic 0 poll after an on-at-0 write stays on");
        b.setSliceSquelch(0, true, 20);
        IcomCivBackendTestAccess::deliverSquelch(b, 51);
        check(on == true && level == 20, "a non-zero threshold reads as squelch on");
        IcomCivBackendTestAccess::deliverSquelch(b, 0);
        check(on == false, "a radio-side return to 0 after a non-zero threshold reads as off");
        b.setSliceSquelch(0, true, 0);
        b.setSliceSquelch(0, false, 40);
        IcomCivBackendTestAccess::deliverSquelch(b, 0);
        check(on == false, "an explicit Off write reads back as off");
        b.setSliceSquelch(0, true, 40);
        IcomCivBackendTestAccess::deliverSquelch(b, 102);
        check(on == true && level == 40, "an on write at 40 reads back on at 40");
        b.setSliceSquelch(0, false, 40);
        IcomCivBackendTestAccess::deliverSquelch(b, 0);
        check(on == false && level == 40,
              "an Off readback publishes no level, so the remembered 40 survives");

        // The controls scrub re-asserts on-at-0 as on, so it cannot re-arm the trap.
        const ControlSpec* squelchSpec = nullptr;
        for (const auto& spec : controlSpecs()) {
            if (spec.id == "squelch") { squelchSpec = &spec; }
        }
        check(squelchSpec != nullptr, "squelch registry row exists");
        b.setSliceSquelch(0, true, 0);
        IcomCivBackendTestAccess::deliverSquelch(b, 0);
        if (squelchSpec) {
            check(b.scrubDrive(*squelchSpec), "a known squelch row can be scrubbed");
            IcomCivBackendTestAccess::deliverSquelch(b, 0);
            check(on == true, "scrubbing an on-at-0 squelch keeps it on");
        }

        // The on/off decision reads the raw threshold: raw 1..2 round to 0 %
        // but the radio is gating, and that value ends an on-at-0 write.
        b.setSliceSquelch(0, true, 0);
        IcomCivBackendTestAccess::deliverSquelch(b, 1);
        check(on == true && level == 0, "a raw 1 threshold reads as squelch on at 0 %");
        IcomCivBackendTestAccess::deliverSquelch(b, 0);
        check(on == false, "a radio-side 0 after a raw 1 threshold reads as off");
        IcomCivBackendTestAccess::deliverSquelch(b, 2);
        if (squelchSpec) {
            check(b.scrubDrive(*squelchSpec), "a raw 2 squelch row can be scrubbed");
            IcomCivBackendTestAccess::deliverSquelch(b, 0);
            check(on == true, "scrubbing a raw 2 squelch re-asserts it as on");
        }

        // A write while the session is not connected never reaches the radio,
        // so it must not make the next real 0 readback read as on.
        b.setSliceSquelch(0, false, 0);
        IcomCivBackendTestAccess::deliverSquelch(b, 0);
        IcomCivBackendTestAccess::setConnected(b, false);
        b.setSliceSquelch(0, true, 0);
        IcomCivBackendTestAccess::setConnected(b, true);
        IcomCivBackendTestAccess::deliverSquelch(b, 0);
        check(on == false, "an on-at-0 write dropped while disconnected leaves a 0 readback off");

        // An operator disconnect (stop(), no disconnected() signal) forgets
        // the flag: the next session's connect-time 0 is not our write.
        b.disconnectRadio();
        IcomCivBackendTestAccess::prepareSession(b, *model);
        IcomCivBackendTestAccess::deliverSquelch(b, 0);
        check(on == false, "after an operator disconnect, a connect-time 0 reads as off");
    }

    if (const IcomModel* ic705 = modelForName("IC-705")) {
        {
            IcomCivBackend startup;
            IcomCivBackendTestAccess::prepareSession(startup, *ic705);
            IcomCivBackendTestAccess::triggerConnectBurst(startup);
            const std::uint8_t addr = ic705->civAddress;
            check(IcomCivBackendTestAccess::queuedPriority(startup, cmdReadId(addr))
                      == IcomCivScheduler::Priority::Control
                      && IcomCivBackendTestAccess::queuedPriority(startup, cmdReadMode(addr))
                      == IcomCivScheduler::Priority::Control,
                  "directed identity and basic mode reads have Control priority");
            check(IcomCivBackendTestAccess::queuedFrame(startup, cmdReadRepeaterAccess(addr))
                      && IcomCivBackendTestAccess::queuedFrame(startup, cmdReadTransmitFrequencyCheck(addr)),
                  "the initial snapshot includes repeater and XFC state in USB");
            check(IcomCivBackendTestAccess::queuedPriority(startup, cmdReadFrequency(addr))
                      == IcomCivScheduler::Priority::Control,
                  "IC-705 startup frequency read is queued at Control priority");
            check(IcomCivBackendTestAccess::queuedPriority(startup, cmdReadVfoMode(addr))
                      == IcomCivScheduler::Priority::Control,
                  "IC-705 startup VFO mode read is queued at Control priority");
            check(IcomCivBackendTestAccess::queuedPriority(startup, cmdReadLevel(addr, level::kRfPower))
                      == IcomCivScheduler::Priority::Control,
                  "IC-705 startup RF power read is queued at Control priority");
            check(IcomCivBackendTestAccess::queuedPriority(startup, cmdReadFunction(addr, func::kAgc))
                      == IcomCivScheduler::Priority::Control,
                  "IC-705 startup AGC read is queued at Control priority");
            check(IcomCivBackendTestAccess::queuedPriority(startup, cmdReadLevel(addr, level::kMicGain))
                      == IcomCivScheduler::Priority::Maintenance,
                  "IC-705 non-gating startup level reads stay at Maintenance priority");
        }
        {
            IcomCivBackend polled;
            IcomCivBackendTestAccess::prepareSession(polled, *ic705);
            check(IcomCivBackendTestAccess::queuesNativeControlPolls(polled, 22),
                  "IC-705 periodic polling includes squelch, CW, and active DATA TBW (SET 0022)");
        }
    }

    using Access = IcomCivBackendTestAccess;
    for (const char* name : {"IC-705", "IC-9700", "IC-7300MK2"}) {
        const IcomModel* model = modelForName(name);
        check(model != nullptr, "polling fixture model resolves");
        if (!model) {
            continue;
        }
        const std::uint8_t addr = model->civAddress;
        const auto xfc = cmdReadTransmitFrequencyCheck(addr);
        const bool hasTuner = std::string_view(name) != "IC-9700";
        IcomCivBackend startup;
        Access::prepareSession(startup, *model);
        const RadioCapabilities caps = startup.capabilities();
        check(caps.hasTuner == hasTuner && !caps.hasTunerMemories,
              "Icom advertises a tuner only on equipped profiles and never Flex tuner memories");
        Access::triggerConnectBurst(startup);
        const auto tunerStartupPriority =
            Access::queuedPriority(startup, cmdReadTuner(addr));
        check(tunerStartupPriority == (hasTuner
                  ? std::optional{IcomCivScheduler::Priority::Maintenance} : std::nullopt),
              "startup queues tuner status at Maintenance priority only on equipped profiles");

        IcomCivBackend modePolls;
        Access::prepareSession(modePolls, *model);
        Access::setMode(modePolls, CivMode::Usb);
        Access::triggerMeterTick(modePolls);
        check(!Access::queuedFrame(modePolls, xfc), "idle USB suppresses fast XFC polling");
        Access::triggerLinkTick(modePolls, 1);
        check(Access::queuedFrame(modePolls, xfc), "USB still samples front-panel XFC on link ticks");
        check(!Access::queuedFrame(modePolls, cmdReadRepeaterAccess(addr))
                  && !Access::queuedFrame(modePolls, cmdReadRepeaterOffsetDirection(addr)),
              "USB suppresses fast repeater polls");
        Access::clearQueue(modePolls);
        Access::setXfcReleaseRequired(modePolls, true);
        Access::triggerMeterTick(modePolls);
        check(Access::queuedFrame(modePolls, xfc), "pending XFC release keeps fast polling in USB");
        Access::clearQueue(modePolls);
        Access::setXfcReleaseRequired(modePolls, false);
        Access::controlReply(modePolls, control::kXfc, 1);
        Access::triggerMeterTick(modePolls);
        check(Access::queuedFrame(modePolls, xfc), "radio-reported XFC alone keeps fast polling");
        Access::clearQueue(modePolls);
        Access::controlReply(modePolls, control::kXfc, 0);
        Access::triggerMeterTick(modePolls);
        check(!Access::queuedFrame(modePolls, xfc), "radio-reported release restores idle polling");
        Access::clearQueue(modePolls);
        Access::triggerLinkTick(modePolls, 8);
        const bool duplex = std::string_view(name) != "IC-7300MK2";
        check(Access::queuedFrame(modePolls, cmdReadRepeaterOffsetDirection(addr)) == duplex
                  && Access::queuedFrame(modePolls, cmdReadRepeaterOffset(addr)) == duplex,
              "slow duplex refresh outside FM follows the model profile");
        Access::clearQueue(modePolls);
        Access::setMode(modePolls, CivMode::Fm);
        Access::triggerMeterTick(modePolls);
        check(Access::queuedFrame(modePolls, xfc), "FM polls XFC at the fast rate");
        Access::triggerLinkTick(modePolls, 1);
        const auto access = duplex ? cmdReadRepeaterAccess(addr)
                                   : cmdReadFunction(addr, func::kRepeaterTone);
        check(Access::queuedFrame(modePolls, access)
                  && Access::queuedFrame(modePolls, cmdReadRepeaterOffsetDirection(addr)) == duplex,
              "FM polls repeater access and supported duplex state");

        if (!hasTuner) {
            check(!Access::pollsTuner(modePolls), "a tunerless profile never polls the tuner");
            constexpr quint64 kTunerRequestId = 9700;
            quint64 refusedId = 0;
            IcomCivBackend legacy;
            Access::prepareSession(legacy, *model);
            QObject::connect(&legacy, &IRadioBackend::extensionError,
                             [&refusedId](quint64 id, const QString&) { refusedId = id; });
            legacy.invokeExtension(QStringLiteral("icom"), QStringLiteral("tuner.start"),
                                   kTunerRequestId, {});
            check(refusedId == kTunerRequestId && Access::noTunerActivity(legacy),
                  "IC-9700 refuses the retired tuner extension before scheduling CI-V");

            TxTestAuthority authority;
            for (const bool start : {true, false}) {
                IcomCivBackend tuner;
                Access::prepareSession(tuner, *model);
                tuner.setTransmitContext(authority.context);
                tuner.setAtu(start, authority.operation);
                Access::dispatchReady(tuner);
                check(Access::noTunerActivity(tuner),
                      start ? "IC-9700 tuner start leaves no transaction or pending tune"
                            : "IC-9700 tuner bypass leaves no transaction or pending tune");
            }
            continue;
        }
        IcomCivBackend groups;
        Access::prepareSession(groups, *model);
        check(Access::pollsByPhase(groups), "two full poll cycles keep all three groups and the tuning guard");
        using Case = Access::TunerCase;
        check(Access::tunerRecovers(*model, Case::RefusedBypass), "a refused bypass write cannot suppress reads");
        check(Access::tunerRecovers(*model, Case::Timeout), "refused start and lost confirmation retain polling");
        check(Access::tunerRecovers(*model, Case::RefusedRead), "a rejected confirmation retains polling");
        check(Access::tunerRecovers(*model, Case::Confirmed), "terminal readback restores idle polling policy");
        check(Access::tunerRecovers(*model, Case::InProgress), "a rejected mid-cycle read retains polling");

        IcomCivBackend idle;
        Access::prepareSession(idle, *model);
        Access::acknowledge(idle, kCivNg);
        check(Access::pollsTuner(idle), "unmatched FA leaves tuner polling enabled");
        check(Access::rejectTunerRead(idle), "idle tuner query receives FA");
        for (int i = 1; i < 20; ++i) {
            check(!Access::pollsTuner(idle), "idle rejection skips the next 19 tuner slots");
        }
        check(Access::pollsTuner(idle), "idle tuner read retries on the twentieth slot");
        check(Access::rejectTunerRead(idle), "repeated rejection renews backoff");
        Access::controlReply(idle, control::kTuner, 3);
        check(!Access::pollsTuner(idle), "invalid status cannot clear tuner backoff");
        Access::controlReply(idle, control::kTuner, 0);
        check(Access::pollsTuner(idle), "valid tuner status immediately restores polling");
        Access::controlReply(idle, control::kTuner, 2);
        Access::controlReply(idle, control::kTuner, 3);
        check(Access::rejectTunerRead(idle) && Access::pollsTuner(idle),
              "a front-panel tune retains polling across malformed and refused replies");
        Access::controlReply(idle, control::kTuner, 0);
        check(Access::rejectTunerRead(idle), "another rejection starts backoff");
        idle.disconnectRadio();
        Access::prepareSession(idle, *model);
        check(Access::pollsTuner(idle), "disconnect clears the previous session's backoff");
    }
    {
        const auto rangeOf = [](const QVariantList& rows, const QString& id) {
            for (const QVariant& row : rows) {
                const QVariantMap map = row.toMap();
                if (map.value(QStringLiteral("id")).toString() == id) {
                    return map.value(QStringLiteral("neutralRange")).toString();
                }
            }
            return QString();
        };
        IcomCivBackend backend;
        check(rangeOf(backend.controlMap(), QStringLiteral("freq")) == QStringLiteral("0..0 Hz"),
              "the controls map publishes no frequency range before the radio identifies itself");
        const IcomModel* ic905 = modelForId(0xAC);
        const IcomModel* ic9700 = modelForId(0xA2);
        const IcomModel* euIc7110 = modelForId(0xBA, "EU");
        check(ic905 && ic9700 && euIc7110, "the IC-905, IC-9700 and European IC-7110 resolve");
        if (ic905 && ic9700 && euIc7110) {
            IcomCivBackendTestAccess::selectModel(backend, *ic905);
            check(rangeOf(backend.controlMap(), QStringLiteral("freq"))
                      == QStringLiteral("144000000..10500000000 Hz"),
                  "the IC-905 controls map reaches the CX-10G's 10.5 GHz without truncation");
            IcomCivBackendTestAccess::selectModel(backend, *ic9700);
            const QVariantList ic9700Rows = backend.controlMap();
            check(rangeOf(ic9700Rows, QStringLiteral("freq")) == QStringLiteral("144000000..1300000000 Hz")
                      && rangeOf(ic9700Rows, QStringLiteral("repeater.tx.frequency"))
                             == QStringLiteral("0..0 Hz"),
                  "the IC-9700 controls map publishes its receive span and leaves the TX frequency row alone");
            check(rangeOf(ic9700Rows, QStringLiteral("comp.level")) == QStringLiteral("0..100 %"),
                  "the IC-9700 controls map publishes compressor level as a percentage");
            IcomCivBackendTestAccess::selectModel(backend, *euIc7110);
            check(rangeOf(backend.controlMap(), QStringLiteral("freq")) == QStringLiteral("30000..450000000 Hz"),
                  "a European IC-7110 publishes the readback envelope across all regions");
        }
        const IcomModel* ic7851 = modelForName("IC-7851");
        check(ic7851 != nullptr, "the IC-7851 resolves for compressor controls");
        if (ic7851) {
            IcomCivBackendTestAccess::selectModel(backend, *ic7851);
            check(rangeOf(backend.controlMap(), QStringLiteral("comp.level")) == QStringLiteral("0..10 step"),
                  "the IC-7851 controls map publishes its native compressor steps");
        }
    }
    return g_failures ? 1 : 0;
}
