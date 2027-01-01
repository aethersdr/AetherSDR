// CI-V 16 67 Digital Pre-Distortion (DPD) codec, backend state machine,
// and TxApplet APD/DPD presentation tests. Socket-free; injects decoded frames.
#include "core/backends/icom/CivCodec.h"
#include "core/backends/icom/IcomCivBackend.h"
#include "core/backends/icom/IcomModels.h"
#include "core/backends/icom/IcomSession.h"
#include "core/backends/icom/IcomStream.h"
#include "core/backends/icom/IcomProtocol.h"
#include "gui/TxApplet.h"
#include "models/RadioModel.h"
#include "models/TransmitModel.h"
#include "TestSettingsProfile.h"

#include <QApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QVariantMap>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <ranges>
#include <vector>

using namespace AetherSDR;
using namespace AetherSDR::icom;

namespace AetherSDR::icom {

struct IcomStreamTestAccess {
    static void capture(IcomStream& stream, std::vector<std::vector<std::uint8_t>>& packets)
    {
        stream.m_testWriter = [&packets](std::span<const std::uint8_t> packet) {
            packets.emplace_back(packet.begin(), packet.end());
        };
        stream.m_ready = true;
    }
};

struct IcomCivBackendTestAccess {
    static inline std::vector<QPointer<IcomSession>> sessions;

    static std::vector<std::vector<std::uint8_t>> captureCivFrames(
        IcomCivBackend& backend,
        std::vector<std::vector<std::uint8_t>>& rawPackets)
    {
        std::vector<std::vector<std::uint8_t>> frames;
        for (const std::vector<std::uint8_t>& pkt : rawPackets) {
            if (pkt.size() <= 0x15) {
                continue;
            }
            const std::span<const std::uint8_t> payload(pkt.data() + 0x15, pkt.size() - 0x15);
            CivReassembler reassembler;
            for (std::vector<std::uint8_t>& frame : reassembler.feed(payload)) {
                frames.push_back(std::move(frame));
            }
        }
        (void)backend;
        return frames;
    }

    static std::vector<std::vector<std::uint8_t>> outboundFrames(const IcomCivBackend& backend)
    {
        std::vector<std::vector<std::uint8_t>> out;
        for (const auto& entry : backend.m_civTrace) {
            if (!entry.outbound) {
                continue;
            }
            std::vector<std::uint8_t> bytes;
            const QStringList parts = entry.hex.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            for (const QString& part : parts) {
                bool ok = false;
                const uint v = part.toUInt(&ok, 16);
                if (ok) {
                    bytes.push_back(static_cast<std::uint8_t>(v));
                }
            }
            if (!bytes.empty()) {
                out.push_back(std::move(bytes));
            }
        }
        return out;
    }

    static void clearTrace(IcomCivBackend& backend)
    {
        backend.m_civTrace.clear();
    }

    static std::uint64_t generation(const IcomCivBackend& backend)
    {
        return backend.m_sessionGeneration;
    }

    static void prepare(IcomCivBackend& backend, std::uint8_t modelId,
                        std::uint8_t busAddress = 0x50,
                        bool keepStartup = false)
    {
        backend.m_session = std::make_unique<IcomSession>();
        sessions.emplace_back(backend.m_session.get());
        backend.m_session->setCivAddress(busAddress);
        backend.m_model = &unknownModel();
        backend.m_deviceName = QStringLiteral("Test Icom");
        backend.m_connected = true;
        backend.m_sessionGeneration = 7;
        backend.m_civReported = 0;
        backend.m_dualInitialized = false;
        emit backend.connected();

        CivFrame identity;
        identity.from = busAddress;
        identity.to = kControllerAddress;
        identity.cmd = cmd::kReadId;
        identity.hasSub = true;
        identity.sub = 0x00;
        identity.data = {modelId};
        backend.onCivFrame(identity, backend.m_sessionGeneration);

        if (!keepStartup) {
            (void)backend.m_civScheduler.reset();
            backend.m_civTrace.clear();
        }
    }

    static void inject(IcomCivBackend& backend, const CivFrame& frame,
                       std::uint64_t gen = 0)
    {
        backend.onCivFrame(frame, gen == 0 ? backend.m_sessionGeneration : gen);
    }

    static void pump(IcomCivBackend& backend, qint64 deltaMs = 40)
    {
        backend.pumpCiv(backend.nowMs() + deltaMs);
    }

    static void pollDual(IcomCivBackend& backend)
    {
        backend.pollDualReceivers();
    }

    static void linkTick(IcomCivBackend& backend)
    {
        backend.onLinkTick();
    }

    static void dropSession(IcomCivBackend& backend)
    {
        backend.onSessionDisconnected(QStringLiteral("transport lost"));
    }

    static void lockDialToMain(IcomCivBackend& backend)
    {
        backend.m_dualTransceiveReceiver = 0;
    }

    static bool hasQueuedDpdRead(const IcomCivBackend& backend)
    {
        return backend.m_civScheduler.hasQueuedOrInFlight("dpd");
    }

    static void resetScheduler(IcomCivBackend& backend)
    {
        (void)backend.m_civScheduler.reset();
        backend.m_civTrace.clear();
    }

    static void drainToDpdRead(IcomCivBackend& backend)
    {
        backend.m_connectHydrating = false;
        backend.updateReadPipelineWidth();
        const qint64 base = backend.nowMs();
        for (int i = 1; i <= 400; ++i) {
            backend.pumpCiv(base + i * 400);
            if (backend.m_civScheduler.awaitingRead("dpd")) {
                return;
            }
        }
    }
};

}  // namespace AetherSDR::icom

namespace {

int g_failed = 0;

void check(bool condition, const char* description)
{
    if (condition) {
        std::printf("  PASS: %s\n", description);
    } else {
        std::printf("  FAIL: %s\n", description);
        ++g_failed;
    }
}

CivFrame makeDpdReply(std::uint8_t from, std::vector<std::uint8_t> data,
                      std::uint8_t to = kControllerAddress)
{
    CivFrame f;
    f.from = from;
    f.to = to;
    f.cmd = cmd::kFunction;
    f.hasSub = true;
    f.sub = func::kDpd;
    f.data = std::move(data);
    return f;
}

CivFrame makeAck(std::uint8_t from, bool ok)
{
    CivFrame f;
    f.from = from;
    f.to = kControllerAddress;
    f.cmd = ok ? kCivOk : kCivNg;
    return f;
}

bool containsFrame(const std::vector<std::vector<std::uint8_t>>& frames,
                   const std::vector<std::uint8_t>& expected)
{
    return std::ranges::any_of(frames, [&](const std::vector<std::uint8_t>& f) {
        return f == expected;
    });
}

int countFrame(const std::vector<std::vector<std::uint8_t>>& frames,
               const std::vector<std::uint8_t>& expected)
{
    return static_cast<int>(std::ranges::count(frames, expected));
}

void testCodec()
{
    std::printf("\n--- CI-V 16 67 codec ---\n");
    check(cmdReadDpd(0x98) == std::vector<std::uint8_t>({0xFE, 0xFE, 0x98, 0xE0, 0x16, 0x67, 0xFD}),
          "cmdReadDpd encodes IC-7610 16 67 read");
    check(cmdSetDpd(0x98, false)
              == std::vector<std::uint8_t>({0xFE, 0xFE, 0x98, 0xE0, 0x16, 0x67, 0x00, 0xFD}),
          "cmdSetDpd(false) encodes IC-7610 16 67 00");
    check(cmdSetDpd(0x98, true)
              == std::vector<std::uint8_t>({0xFE, 0xFE, 0x98, 0xE0, 0x16, 0x67, 0x01, 0xFD}),
          "cmdSetDpd(true) encodes IC-7610 16 67 01");
    check(cmdReadDpd(0xB2) == std::vector<std::uint8_t>({0xFE, 0xFE, 0xB2, 0xE0, 0x16, 0x67, 0xFD}),
          "cmdReadDpd encodes IC-7760 16 67 read");
    check(cmdSetDpd(0xB2, true)
              == std::vector<std::uint8_t>({0xFE, 0xFE, 0xB2, 0xE0, 0x16, 0x67, 0x01, 0xFD}),
          "cmdSetDpd(true) encodes IC-7760 16 67 01");

    const std::array<std::uint8_t, 1> offByte{0x00};
    const std::array<std::uint8_t, 1> onByte{0x01};
    const std::array<std::uint8_t, 1> badTwo{0x02};
    const std::array<std::uint8_t, 1> badFf{0xFF};
    const std::array<std::uint8_t, 2> tooLong{0x01, 0x00};

    check(decodeDpd(offByte) == std::optional<bool>(false), "decodeDpd decodes 00 as OFF");
    check(decodeDpd(onByte) == std::optional<bool>(true), "decodeDpd decodes 01 as ON");
    check(!decodeDpd(std::span<const std::uint8_t>{}).has_value(), "decodeDpd rejects empty payload");
    check(!decodeDpd(badTwo).has_value(), "decodeDpd rejects out-of-range 02");
    check(!decodeDpd(badFf).has_value(), "decodeDpd rejects out-of-range FF");
    check(!decodeDpd(tooLong).has_value(), "decodeDpd rejects multi-byte payload");
}

void testModelSupportMatrix()
{
    std::printf("\n--- Model support matrix ---\n");
    std::vector<std::uint8_t> dpdModels;
    for (const IcomModel& model : knownModels()) {
        if (profileFor(model).supports(IcomFeature::DigitalPredistortion)) {
            dpdModels.push_back(model.civAddress);
        }
    }
    check(dpdModels == std::vector<std::uint8_t>({0x98, 0xB2}),
          "only IC-7610 (0x98) and IC-7760 (0xB2) declare DigitalPredistortion");
    check(!profileFor(*modelForId(0x8E)).supports(IcomFeature::DigitalPredistortion),
          "IC-7851 (0x8E) does not declare DigitalPredistortion");
    check(!profileFor(unknownModel()).supports(IcomFeature::DigitalPredistortion),
          "unknown model does not declare DigitalPredistortion");
}

void testUnsupportedModelsNeverProbeOrWrite()
{
    std::printf("\n--- Unsupported models (IC-7851, IC-705, IC-7300MK2) ---\n");
    for (const std::uint8_t modelId : {std::uint8_t{0x8E}, std::uint8_t{0xA4}, std::uint8_t{0xB6}}) {
        IcomCivBackend backend;
        IcomCivBackendTestAccess::prepare(backend, modelId, modelId, true);
        IcomCivBackendTestAccess::pump(backend, 2000);
        const auto startup = IcomCivBackendTestAccess::outboundFrames(backend);
        check(!containsFrame(startup, cmdReadDpd(modelId))
                  && !containsFrame(startup, cmdSetDpd(modelId, false))
                  && !containsFrame(startup, cmdSetDpd(modelId, true)),
              "unsupported model connect burst emits no 16 67 read or write");
        check(!backend.capabilities().predistortionControl.has_value(),
              "unsupported model does not expose predistortionControl");
        check(!backend.profileMap().value(QStringLiteral("dpd")).toMap()
                   .value(QStringLiteral("modelSupported")).toBool(),
              "unsupported model profileMap marks modelSupported false");

        // Stray 16 67 reply must be ignored on unsupported models.
        QSignalSpy txSpy(&backend, &IRadioBackend::transmitChanged);
        IcomCivBackendTestAccess::inject(backend, makeDpdReply(modelId, {0x01}));
        check(!backend.capabilities().predistortionControl.has_value()
                  && txSpy.isEmpty(),
              "unsupported model ignores stray 16 67 01 reply");

        IcomCivBackendTestAccess::clearTrace(backend);
        using Field = TransmitControlRequest::Field;
        check(backend.requestTransmitControl({Field::ApdEnabled, true})
                  == ReceiveDispatch::Unsupported,
              "unsupported model refuses ApdEnabled");
        check(backend.requestTransmitControl({Field::ApdSampler,
                                              ApdSamplerSetting{QStringLiteral("ANT1"),
                                                                QStringLiteral("RX_A")}})
                  == ReceiveDispatch::Unsupported,
              "unsupported model refuses ApdSampler");
        check(backend.requestTransmitControl({Field::ApdReset, true})
                  == ReceiveDispatch::Unsupported,
              "unsupported model refuses ApdReset");
        IcomCivBackendTestAccess::pump(backend, 200);
        check(IcomCivBackendTestAccess::outboundFrames(backend).empty(),
              "unsupported model emits zero bytes after refused DPD request");
    }
}

void testSupportedFlagshipsLifecycle(std::uint8_t modelId, const char* label)
{
    std::printf("\n--- Supported model %s (0x%02X) lifecycle ---\n", label, modelId);
    const std::uint8_t bus = 0x50;

    // 1. Connect burst queues read-only 16 67, never a write.
    {
        IcomCivBackend backend;
        IcomCivBackendTestAccess::clearTrace(backend);
        IcomCivBackendTestAccess::prepare(backend, modelId, bus, true);
        check(IcomCivBackendTestAccess::hasQueuedDpdRead(backend),
              "connect burst queues read-only 16 67 probe");
        check(!backend.capabilities().predistortionControl.has_value(),
              "predistortionControl stays absent before radio confirms 16 67");

        // Speculative write before confirmation is refused.
        using Field = TransmitControlRequest::Field;
        check(backend.requestTransmitControl({Field::ApdEnabled, true})
                  == ReceiveDispatch::Unsupported,
              "ApdEnabled refused while DPD support is still unknown");

        // Drain until the 16 67 read is in flight, verify no write was ever emitted.
        IcomCivBackendTestAccess::drainToDpdRead(backend);
        const auto frames = IcomCivBackendTestAccess::outboundFrames(backend);
        check(containsFrame(frames, cmdReadDpd(bus)),
              "connect burst dispatches global 16 67 read (not wrapped in 29)");
        check(!containsFrame(frames, cmdSetDpd(bus, false))
                  && !containsFrame(frames, cmdSetDpd(bus, true)),
              "connect burst never writes 16 67");

        // Old firmware (FA / NG on 16 67 read) marks DPD unavailable and stops polling.
        IcomCivBackendTestAccess::inject(backend, makeAck(bus, false));
        const QVariantMap dpdInfo = backend.profileMap().value(QStringLiteral("dpd")).toMap();
        check(dpdInfo.value(QStringLiteral("support")).toString() == QStringLiteral("unavailable"),
              "FA refusal on 16 67 read marks support unavailable");
        check(!backend.capabilities().predistortionControl.has_value(),
              "unavailable firmware keeps predistortionControl absent");
        check(backend.requestTransmitControl({Field::ApdEnabled, true})
                  == ReceiveDispatch::Unsupported,
              "unavailable firmware refuses ApdEnabled writes");

        // Subsequent periodic polls must not re-queue 16 67 reads.
        IcomCivBackendTestAccess::clearTrace(backend);
        for (int i = 0; i < 6; ++i) {
            IcomCivBackendTestAccess::pollDual(backend);
        }
        check(!IcomCivBackendTestAccess::hasQueuedDpdRead(backend),
              "unavailable firmware does not keep polling 16 67");
    }

    {
        IcomCivBackend backend;
        IcomCivBackendTestAccess::prepare(backend, modelId, bus);
        IcomCivBackendTestAccess::inject(backend, makeDpdReply(bus, {0x00}));
        // Identification has already run the first control poll. Count two
        // complete cycles independently of receiver visibility or level reads.
        for (int phase = 2; phase <= 7; ++phase) {
            IcomCivBackendTestAccess::resetScheduler(backend);
            IcomCivBackendTestAccess::pollDual(backend);
            check(IcomCivBackendTestAccess::hasQueuedDpdRead(backend) == (phase == 2 || phase == 5),
                  "confirmed DPD is read every third dual-receiver poll");
        }
    }

    // 2. Malformed replies rejected; valid readback confirms support; ACK != confirmation;
    //    forced OFF and write FA converge without retrying; front-panel & mode changes sync.
    {
        IcomCivBackend backend;
        IcomCivBackendTestAccess::prepare(backend, modelId, bus, false);
        QSignalSpy txSpy(&backend, &IRadioBackend::transmitChanged);

        // Malformed replies must not confirm support or publish state.
        IcomCivBackendTestAccess::inject(backend, makeDpdReply(bus, {}));
        IcomCivBackendTestAccess::inject(backend, makeDpdReply(bus, {0x02}));
        IcomCivBackendTestAccess::inject(backend, makeDpdReply(bus, {0x01, 0x00}));
        check(!backend.capabilities().predistortionControl.has_value() && txSpy.isEmpty(),
              "malformed 16 67 replies do not confirm support or emit TransmitDelta");

        // Valid 16 67 00 confirms support with DPD OFF.
        IcomCivBackendTestAccess::inject(backend, makeDpdReply(bus, {0x00}));
        const auto caps = backend.capabilities();
        check(caps.predistortionControl.has_value()
                  && caps.predistortionControl->label == QStringLiteral("DPD")
                  && !caps.predistortionControl->hasDiagnostics
                  && caps.predistortionControl->confirmedReadback,
              "confirmed 16 67 publishes DPD capability without Flex diagnostics");
        check(txSpy.count() == 1, "initial 16 67 00 emits one TransmitDelta");
        const TransmitDelta initial = txSpy.takeFirst().at(0).value<TransmitDelta>();
        check(initial.apdEnabled == std::optional<bool>(false)
                  && !initial.apdConfigurable.has_value()
                  && !initial.apdEqActive.has_value()
                  && !initial.apdLifecycle.has_value(),
              "initial readback sets only apdEnabled=false, never Flex apdConfigurable/lifecycle");

        const QVariantMap dpdConfirmed = backend.profileMap().value(QStringLiteral("dpd")).toMap();
        check(dpdConfirmed.value(QStringLiteral("support")).toString() == QStringLiteral("confirmed")
                  && dpdConfirmed.value(QStringLiteral("confirmedEnabled")).toBool() == false
                  && dpdConfirmed.value(QStringLiteral("adjustmentStatus")).toString()
                         == QStringLiteral("unknown")
                  && dpdConfirmed.value(QStringLiteral("readbackAgeMs")).toLongLong() >= 0,
              "profileMap separates support, confirmedEnabled, freshness, and unknown adjustment");

        // Flex-only ApdSampler and ApdReset remain Unsupported.
        using Field = TransmitControlRequest::Field;
        check(backend.requestTransmitControl({Field::ApdSampler,
                                              ApdSamplerSetting{QStringLiteral("ANT1"),
                                                                QStringLiteral("RX_A")}})
                  == ReceiveDispatch::Unsupported,
              "confirmed DPD model still refuses ApdSampler");
        check(backend.requestTransmitControl({Field::ApdReset, true})
                  == ReceiveDispatch::Unsupported,
              "confirmed DPD model still refuses ApdReset");

        // Operator enables DPD: sends 16 67 01, then confirmation read 16 67.
        IcomCivBackendTestAccess::clearTrace(backend);
        check(backend.requestTransmitControl({Field::ApdEnabled, true})
                  == ReceiveDispatch::Dispatched,
              "confirmed DPD model dispatches ApdEnabled=true");
        IcomCivBackendTestAccess::pump(backend, 50);
        check(containsFrame(IcomCivBackendTestAccess::outboundFrames(backend), cmdSetDpd(bus, true)),
              "ApdEnabled=true transmits global 16 67 01");

        // FB (ACK) alone must NOT publish apdEnabled=true.
        IcomCivBackendTestAccess::inject(backend, makeAck(bus, true));
        check(txSpy.isEmpty(), "CI-V FB ACK alone does not publish confirmed DPD state");

        // Confirmation read 16 67 is dispatched after FB.
        IcomCivBackendTestAccess::pump(backend, 50);
        check(containsFrame(IcomCivBackendTestAccess::outboundFrames(backend), cmdReadDpd(bus)),
              "confirmation read 16 67 follows 16 67 01 write");

        // Readback 16 67 01 publishes confirmed ON.
        IcomCivBackendTestAccess::inject(backend, makeDpdReply(bus, {0x01}));
        check(txSpy.count() == 1
                  && txSpy.takeFirst().at(0).value<TransmitDelta>().apdEnabled
                         == std::optional<bool>(true),
              "16 67 01 readback publishes confirmed apdEnabled=true");

        // A new TX frequency can also force DPD off. Both the addressed reply and
        // the dial broadcast must refresh it; a repeated frequency must not.
        const auto frequencyReply = [bus](std::uint64_t hz, bool broadcast) {
            CivFrame frame;
            frame.from = bus;
            frame.to = broadcast ? kBroadcastAddress : kControllerAddress;
            frame.cmd = broadcast ? cmd::kSetFreqTrx : 0x25;
            frame.hasSub = !broadcast;
            frame.sub = 0x00;  // MAIN
            frame.data = encodeFreq(hz);
            return frame;
        };
        for (const bool broadcast : {false, true}) {
            const std::uint64_t hz = broadcast ? 14'250'010 : 14'250'000;
            if (broadcast) { IcomCivBackendTestAccess::lockDialToMain(backend); }
            IcomCivBackendTestAccess::resetScheduler(backend);
            IcomCivBackendTestAccess::inject(backend, frequencyReply(hz, broadcast));
            check(IcomCivBackendTestAccess::hasQueuedDpdRead(backend),
                  broadcast ? "TX dial broadcast queues a fresh 16 67 read"
                            : "TX frequency reply queues a fresh 16 67 read");
            IcomCivBackendTestAccess::resetScheduler(backend);
            IcomCivBackendTestAccess::inject(backend, frequencyReply(hz, broadcast));
            check(!IcomCivBackendTestAccess::hasQueuedDpdRead(backend),
                  "an unchanged TX frequency queues no 16 67 read");
        }
        IcomCivBackendTestAccess::inject(backend, makeDpdReply(bus, {0x01}));
        txSpy.clear();

        // Radio forces DPD OFF on mode change (e.g., switch to CW) -> reads 16 67 and converges
        // without retrying enable.
        IcomCivBackendTestAccess::clearTrace(backend);
        CivFrame cwMode;
        cwMode.from = bus;
        cwMode.to = kControllerAddress;
        cwMode.cmd = 0x26;
        cwMode.hasSub = true;
        cwMode.sub = 0x00;  // MAIN
        cwMode.data = {static_cast<std::uint8_t>(CivMode::Cw), 0x00, 0x01};
        IcomCivBackendTestAccess::inject(backend, cwMode);
        check(IcomCivBackendTestAccess::hasQueuedDpdRead(backend),
              "TX receiver mode change queues a fresh 16 67 read");

        IcomCivBackendTestAccess::inject(backend, makeDpdReply(bus, {0x00}));
        check(txSpy.count() == 1
                  && txSpy.takeFirst().at(0).value<TransmitDelta>().apdEnabled
                         == std::optional<bool>(false),
              "radio-forced OFF readback converges to apdEnabled=false");
        IcomCivBackendTestAccess::pump(backend, 100);
        check(countFrame(IcomCivBackendTestAccess::outboundFrames(backend), cmdSetDpd(bus, true)) == 0,
              "radio-forced OFF never retries 16 67 01");

        // Operator tries to enable DPD while in unsupported mode; radio replies FA (write refused).
        // Support stays confirmed, state stays false, no retry write is sent.
        IcomCivBackendTestAccess::resetScheduler(backend);
        check(backend.requestTransmitControl({Field::ApdEnabled, true})
                  == ReceiveDispatch::Dispatched,
              "enable request dispatches write");
        IcomCivBackendTestAccess::pump(backend, 50);
        IcomCivBackendTestAccess::inject(backend, makeAck(bus, false));
        check(backend.capabilities().predistortionControl.has_value(),
              "write FA refusal preserves confirmed DPD support");
        check(txSpy.count() == 1
                  && txSpy.takeFirst().at(0).value<TransmitDelta>().apdEnabled
                         == std::optional<bool>(false),
              "write FA refusal re-publishes confirmed false state");
        IcomCivBackendTestAccess::pump(backend, 50);
        IcomCivBackendTestAccess::inject(backend, makeDpdReply(bus, {0x00}));
        txSpy.clear();
        IcomCivBackendTestAccess::pump(backend, 100);
        check(countFrame(IcomCivBackendTestAccess::outboundFrames(backend), cmdSetDpd(bus, true)) == 1,
              "write FA refusal does not retry 16 67 01");

        // FA has no command header. A late refusal can arrive while the
        // confirmation read is the only outstanding request.
        IcomCivBackendTestAccess::resetScheduler(backend);
        backend.requestTransmitControl({Field::ApdEnabled, true});
        IcomCivBackendTestAccess::pump(backend, 50);
        IcomCivBackendTestAccess::inject(backend, makeAck(bus, true));
        IcomCivBackendTestAccess::pump(backend, 50);
        check(containsFrame(IcomCivBackendTestAccess::outboundFrames(backend), cmdReadDpd(bus)),
              "DPD confirmation read is in flight for the late refusal");
        IcomCivBackendTestAccess::inject(backend, makeAck(bus, false));
        check(backend.capabilities().predistortionControl.has_value() && txSpy.isEmpty(),
              "late FA leaves confirmed support intact without publishing a new state");

        // Unsolicited front-panel toggle ON then OFF converges cleanly.
        IcomCivBackendTestAccess::inject(backend, makeDpdReply(bus, {0x01}, kBroadcastAddress));
        check(txSpy.count() == 1
                  && txSpy.takeFirst().at(0).value<TransmitDelta>().apdEnabled
                         == std::optional<bool>(true),
              "unsolicited broadcast 16 67 01 updates confirmed state");
        IcomCivBackendTestAccess::inject(backend, makeDpdReply(bus, {0x00}, kBroadcastAddress));
        check(txSpy.count() == 1
                  && txSpy.takeFirst().at(0).value<TransmitDelta>().apdEnabled
                         == std::optional<bool>(false),
              "unsolicited broadcast 16 67 00 updates confirmed state");

        // Stale reply from old session generation after disconnect is dropped,
        // and reconnect starts unknown with no cached enable replay.
        const std::uint64_t oldGen = IcomCivBackendTestAccess::generation(backend);
        IcomCivBackendTestAccess::dropSession(backend);
        IcomCivBackendTestAccess::inject(backend, makeDpdReply(bus, {0x01}), oldGen);
        check(!backend.capabilities().predistortionControl.has_value() && txSpy.isEmpty(),
              "stale 16 67 reply from retired session generation is ignored");

        IcomCivBackendTestAccess::clearTrace(backend);
        IcomCivBackendTestAccess::prepare(backend, modelId, bus, true);
        IcomCivBackendTestAccess::drainToDpdRead(backend);
        const auto reconnectFrames = IcomCivBackendTestAccess::outboundFrames(backend);
        check(!containsFrame(reconnectFrames, cmdSetDpd(bus, true))
                  && !containsFrame(reconnectFrames, cmdSetDpd(bus, false)),
              "reconnect never replays cached DPD enable preference");
        check(backend.profileMap().value(QStringLiteral("dpd")).toMap()
                  .value(QStringLiteral("support")).toString() == QStringLiteral("unknown"),
              "reconnect starts with unknown DPD support until fresh readback arrives");
        IcomCivBackendTestAccess::inject(backend, makeDpdReply(bus, {0x01}));
        backend.disconnectRadio();
        const QVariantMap disconnected = backend.profileMap().value(QStringLiteral("dpd")).toMap();
        check(disconnected.value(QStringLiteral("support")).toString() == QStringLiteral("unknown")
                  && !disconnected.value(QStringLiteral("confirmedEnabled")).isValid()
                  && disconnected.value(QStringLiteral("readbackAgeMs")).toLongLong() == -1,
              "explicit disconnect retires the session's DPD support and readback");
    }
}

void testTxAppletButtonRenamingAndConfirmation()
{
    std::printf("\n--- TxApplet DPD button rename & confirmed UI path ---\n");
    RadioModel radio;
    check(radio.rebuildBackendForTest(QStringLiteral("icom")),
          "RadioModel builds production Icom backend wiring");
    auto* icom = dynamic_cast<IcomCivBackend*>(radio.backend());
    check(icom != nullptr, "RadioModel backend is IcomCivBackend");
    if (!icom) {
        return;
    }

    TxApplet applet;
    applet.setRadioModel(&radio);
    applet.setTransmitModel(&radio.transmitModel());
    applet.show();
    QApplication::processEvents();

    auto* apdBtn = applet.findChild<QPushButton*>(QStringLiteral("txApdBtn"));
    auto* diagInset = applet.findChild<QWidget*>(QStringLiteral("atuInset"));
    check(apdBtn != nullptr && diagInset != nullptr,
          "TxApplet exposes txApdBtn and diagnostic inset");
    if (!apdBtn || !diagInset) {
        return;
    }

    // Disconnected default: button says "APD" and row is hidden.
    check(apdBtn->text() == QStringLiteral("APD")
              && apdBtn->accessibleName() == QStringLiteral("APD pre-distortion")
              && !apdBtn->isVisible(),
          "disconnected TxApplet defaults to hidden APD button");

    // Connect IC-7610 and confirm DPD OFF via 16 67 00.
    const std::uint8_t bus = 0x50;
    IcomCivBackendTestAccess::prepare(*icom, 0x98, bus, false);
    IcomCivBackendTestAccess::inject(*icom, makeDpdReply(bus, {0x00}));
    QApplication::processEvents();

    check(apdBtn->isVisible(), "confirmed IC-7610 DPD reveals the button row");
    check(apdBtn->text() == QStringLiteral("DPD")
              && apdBtn->accessibleName() == QStringLiteral("DPD pre-distortion"),
          "confirmed IC-7610 renames APD button to DPD");
    const auto indicators = diagInset->findChildren<QLabel*>();
    check(diagInset->isVisible() && indicators.size() == 3
              && std::ranges::all_of(indicators, [](const QLabel* label) {
                     return label->isVisible() && !label->isEnabled()
                         && label->accessibleDescription().contains(QStringLiteral("DPD"))
                         && label->toolTip() == label->accessibleDescription();
                 }),
          "Icom Active/Cal/Avail stay visible with an accessible reason for unavailability");
    check(!radio.transmitModel().apdConfigurable(),
          "TransmitModel::apdConfigurable stays false for Icom DPD");
    check(!apdBtn->isChecked(), "DPD button starts unchecked after 16 67 00");

    // Clicking the button sends 16 67 01, stays unchecked until radio confirms,
    // then checks on 16 67 01 and unchecks on 16 67 00.
    IcomCivBackendTestAccess::clearTrace(*icom);
    apdBtn->click();
    QApplication::processEvents();
    IcomCivBackendTestAccess::pump(*icom, 50);
    check(containsFrame(IcomCivBackendTestAccess::outboundFrames(*icom), cmdSetDpd(bus, true)),
          "clicking DPD button sends CI-V 16 67 01");
    check(!apdBtn->isChecked() && !radio.transmitModel().apdEnabled(),
          "DPD button stays unchecked until radio readback confirms ON");

    // ACK alone still does not check the button.
    IcomCivBackendTestAccess::inject(*icom, makeAck(bus, true));
    QApplication::processEvents();
    check(!apdBtn->isChecked(), "ACK alone does not check DPD button");

    // Confirmation readback 16 67 01 checks the button.
    IcomCivBackendTestAccess::pump(*icom, 50);
    IcomCivBackendTestAccess::inject(*icom, makeDpdReply(bus, {0x01}));
    QApplication::processEvents();
    check(apdBtn->isChecked() && radio.transmitModel().apdEnabled(),
          "16 67 01 readback checks DPD button");

    // Radio forces DPD OFF -> button unchecks cleanly.
    IcomCivBackendTestAccess::inject(*icom, makeDpdReply(bus, {0x00}));
    QApplication::processEvents();
    check(!apdBtn->isChecked() && !radio.transmitModel().apdEnabled(),
          "16 67 00 readback unchecks DPD button");

    // Disconnect restores APD label and hides row; Flex apdConfigurable restores
    // APD with diagnostic inset visible.
    IcomCivBackendTestAccess::dropSession(*icom);
    QApplication::processEvents();
    check(apdBtn->text() == QStringLiteral("APD")
              && apdBtn->accessibleName() == QStringLiteral("APD pre-distortion")
              && !apdBtn->isVisible(),
          "disconnect restores hidden APD button label");

    TransmitDelta flexApd;
    flexApd.apdConfigurable = true;
    flexApd.apdEnabled = true;
    radio.transmitModel().applyChanges(flexApd);
    applet.setApdVisible(true);
    applet.setRadioSideDspAvailable(true);
    QApplication::processEvents();
    check(apdBtn->isVisible() && apdBtn->text() == QStringLiteral("APD")
              && diagInset->isVisible() && apdBtn->isChecked()
              && std::ranges::all_of(indicators, [](const QLabel* label) {
                     return label->isEnabled()
                         && !label->accessibleDescription().contains(QStringLiteral("DPD"));
                 }),
          "Flex APD preserves APD label, Active/Cal/Avail inset, and checked state");
}

}  // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    const TestSettingsProfile settingsProfile(QStringLiteral("icom_dpd_test"));

    testCodec();
    testModelSupportMatrix();
    testUnsupportedModelsNeverProbeOrWrite();
    testSupportedFlagshipsLifecycle(0x98, "IC-7610");
    testSupportedFlagshipsLifecycle(0xB2, "IC-7760");
    testTxAppletButtonRenamingAndConfirmation();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    check(std::ranges::all_of(IcomCivBackendTestAccess::sessions,
                              [](const QPointer<IcomSession>& session) { return session.isNull(); }),
          "all retired sessions were destroyed before the test exits");

    if (g_failed == 0) {
        std::printf("\nAll Icom DPD tests passed.\n");
        return 0;
    }
    std::printf("\n%d test(s) FAILED.\n", g_failed);
    return 1;
}
