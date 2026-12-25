// Socket-free tests for automatic networked Icom modulation input routing (#7658, #6474).
// Uses an unstarted IcomSession; outbound frames are read from the backend trace
// and inbound CI-V replies enter onCivFrame directly.

#include "TestSettingsProfile.h"

#include "core/AppSettings.h"
#include "core/NetworkModulationSettings.h"
#include "core/RadioSettingsScope.h"
#include "core/Resampler.h"
#include "core/backends/icom/CivCodec.h"
#include "core/backends/icom/IcomCivBackend.h"
#include "core/backends/icom/IcomModels.h"
#include "core/backends/icom/IcomSession.h"

#include <QCoreApplication>
#include <QSignalSpy>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace AetherSDR;
using namespace AetherSDR::icom;

namespace AetherSDR::icom {

struct IcomCivBackendTestAccess {
    static void prepare(IcomCivBackend& b, std::string_view modelName,
                        std::uint8_t address = 0)
    {
        const IcomModel* m = modelName.empty() ? &unknownModel() : modelForName(modelName);
        b.m_model = m ? m : &unknownModel();
        b.m_session = std::make_unique<IcomSession>();
        const std::uint8_t civ = address ? address : b.m_model->civAddress;
        b.m_session->setCivAddress(civ);
        b.m_session->m_connected = true;
        b.m_session->m_linkHealthy = true;
        b.m_connected = true;
        b.m_civReported = civ;
        b.m_civModelId = b.m_model->civAddress;
        b.m_sessionGeneration = 1;
        b.resetModInputSessionState();
        b.m_pcAudioEnabled.reset();
        b.m_civTrace.clear();
        (void)b.m_civScheduler.reset();
        if (b.hasDualReceivers()) {
            b.m_dualInitialized = true;
            b.m_receivers = {};
            b.m_dualSplit.reset();
            b.m_dualTxReceiver = 0;
        }
    }

    static void deliver(IcomCivBackend& b, CivFrame f)
    {
        if (f.from == 0 && b.m_session) {
            f.from = b.m_session->civAddress();
        }
        if (f.to == 0) {
            f.to = kControllerAddress;
        }
        b.onCivFrame(f, b.m_sessionGeneration);
    }

    static void deliverOk(IcomCivBackend& b)
    {
        CivFrame ok;
        ok.cmd = kCivOk;
        deliver(b, ok);
        pumpNext(b);
    }

    static void deliverNg(IcomCivBackend& b)
    {
        CivFrame ng;
        ng.cmd = kCivNg;
        deliver(b, ng);
        pumpNext(b);
    }

    static void pumpNext(IcomCivBackend& b)
    {
        const qint64 next = std::max<qint64>(b.nowMs(),
                                             b.m_civScheduler.stats().lastDispatchMs
                                                 + IcomCivScheduler::kSlotMs);
        b.pumpCiv(next);
    }

    static std::string inFlightKey(const IcomCivBackend& b)
    {
        return b.m_civScheduler.stats().inFlightKey;
    }

    static bool schedulerIdle(const IcomCivBackend& b)
    {
        return b.m_civScheduler.idle();
    }

    static std::string settingKey(const IcomCivBackend& b, int item)
    {
        const std::uint8_t addr = b.m_session ? b.m_session->civAddress() : 0xA4;
        return b.semanticKey(cmdReadSetting(addr, item));
    }

    static std::vector<CivFrame> issued(const IcomCivBackend& b)
    {
        std::vector<CivFrame> out;
        for (const auto& entry : b.m_civTrace) {
            if (!entry.outbound) {
                continue;
            }
            const QByteArray bytes = QByteArray::fromHex(entry.hex.toLatin1());
            std::vector<std::uint8_t> raw(bytes.begin(), bytes.end());
            if (const auto parsed = parseFrame(raw)) {
                out.push_back(*parsed);
            }
        }
        return out;
    }

    static void forget(IcomCivBackend& b)
    {
        b.m_civTrace.clear();
    }

    static bool hasOwnedRestore(const IcomCivBackend& b)
    {
        return b.hasOwnedModInputsToRestore();
    }

    static void setDataMode(IcomCivBackend& b, bool data)
    {
        b.m_dataMode = data;
        b.checkModInput();
    }

    static void simulateLinkDrop(IcomCivBackend& b)
    {
        b.onSessionDisconnected(QStringLiteral("transport lost"));
    }

    static bool restoreConfirmed(IcomCivBackend& b)
    {
        return b.restoreModInputsConfirmed();
    }
};

} // namespace AetherSDR::icom

namespace {

using Access = IcomCivBackendTestAccess;

int g_failures = 0;

void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

CivFrame settingReply(int item, std::uint8_t value)
{
    CivFrame f;
    f.cmd = cmd::kSetting;
    f.hasSub = true;
    f.sub = settingSub::kMenu;
    f.data = {encodeBcdByte(item / 100), encodeBcdByte(item % 100), value};
    return f;
}

CivFrame pttReply(bool keyed)
{
    CivFrame f;
    f.cmd = cmd::kControl;
    f.hasSub = true;
    f.sub = control::kPtt;
    f.data = {static_cast<std::uint8_t>(keyed ? 1 : 0)};
    return f;
}

std::vector<int> settingWritesTo(const std::vector<CivFrame>& frames, int item)
{
    std::vector<int> values;
    for (const CivFrame& f : frames) {
        if (f.cmd == cmd::kSetting && f.hasSub && f.sub == settingSub::kMenu
            && f.data.size() == 3
            && decodeBcdByte(f.data[0]) * 100 + decodeBcdByte(f.data[1]) == item) {
            values.push_back(f.data[2]);
        }
    }
    return values;
}

bool hasSettingRead(const std::vector<CivFrame>& frames, int item)
{
    return std::ranges::any_of(frames, [item](const CivFrame& f) {
        return f.cmd == cmd::kSetting && f.hasSub && f.sub == settingSub::kMenu
            && f.data.size() == 2
            && decodeBcdByte(f.data[0]) * 100 + decodeBcdByte(f.data[1]) == item;
    });
}

bool hasKeyOnWrite(const std::vector<CivFrame>& frames)
{
    return std::ranges::any_of(frames, [](const CivFrame& f) {
        return f.cmd == cmd::kControl && f.hasSub && f.sub == control::kPtt
            && f.data == std::vector<std::uint8_t>{0x01};
    });
}

// Drain queued CI-V transactions cleanly, answering unrelated reads (such as
// extended-FM XFC/TX-freq reads or dual-receiver passband reads) with FA/timeout
// and answering each expected 1A 05 write with FB and its readback with value.
void acknowledgeAndConfirmWrites(IcomCivBackend& backend,
                                 const std::vector<std::pair<int, std::uint8_t>>& steps)
{
    for (const auto& [item, readbackValue] : steps) {
        const std::string targetKey = Access::settingKey(backend, item);
        for (int guard = 0; guard < 16 && !Access::schedulerIdle(backend); ++guard) {
            if (Access::inFlightKey(backend) == targetKey) {
                break;
            }
            if (Access::inFlightKey(backend).empty()) {
                Access::pumpNext(backend);
                continue;
            }
            Access::deliverOk(backend);
        }
        if (Access::inFlightKey(backend) == targetKey) {
            Access::deliverOk(backend);
        }
        for (int guard = 0; guard < 16 && !Access::schedulerIdle(backend); ++guard) {
            if (Access::inFlightKey(backend) == targetKey) {
                break;
            }
            if (Access::inFlightKey(backend).empty()) {
                Access::pumpNext(backend);
                continue;
            }
            Access::deliverOk(backend);
        }
        if (Access::inFlightKey(backend) == targetKey) {
            Access::deliver(backend, settingReply(item, readbackValue));
            Access::pumpNext(backend);
        }
    }
}

void testIdleConnectSwitchesAndRestoresSingleReceiver()
{
    struct ModelCase {
        const char* name;
        int dataOffItem;
        int dataItem;
        std::uint8_t netValue;
        std::uint8_t origOff;
        std::uint8_t origData;
        const char* netLabel;
    };
    const std::vector<ModelCase> cases{
        {"IC-705", 118, 119, 0x03, 0x01, 0x00, "WLAN"},
        {"IC-7300MK2", 84, 85, 0x05, 0x00, 0x02, "LAN"},
        {"IC-9700", 115, 116, 0x05, 0x02, 0x01, "LAN"},
    };

    for (const ModelCase& tc : cases) {
        IcomCivBackend backend;
        Access::prepare(backend, tc.name);
        const RadioCapabilities caps = backend.capabilities();
        check(caps.networkModulationRouting.has_value()
                  && caps.networkModulationRouting->networkSourceLabel
                         == QString::fromLatin1(tc.netLabel),
              "supported single-receiver model declares networkModulationRouting");

        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
        Access::deliver(backend, settingReply(tc.dataOffItem, tc.origOff));
        Access::deliver(backend, settingReply(tc.dataItem, tc.origData));
        check(settingWritesTo(Access::issued(backend), tc.dataOffItem).empty()
                  && settingWritesTo(Access::issued(backend), tc.dataItem).empty(),
              "no modulation writes before transmitter idle is confirmed");

        Access::deliver(backend, pttReply(true));
        check(settingWritesTo(Access::issued(backend), tc.dataOffItem).empty()
                  && settingWritesTo(Access::issued(backend), tc.dataItem).empty(),
              "no modulation writes while transmitter is keyed");

        Access::deliver(backend, pttReply(false));
        acknowledgeAndConfirmWrites(backend,
                                    {{tc.dataOffItem, tc.netValue},
                                     {tc.dataItem, tc.netValue}});
        const auto setupFrames = Access::issued(backend);
        check(settingWritesTo(setupFrames, tc.dataOffItem) == std::vector<int>{tc.netValue},
              "idle connect switches DATA OFF MOD to network source");
        check(settingWritesTo(setupFrames, tc.dataItem) == std::vector<int>{tc.netValue},
              "idle connect switches DATA MOD to network source");
        check(hasSettingRead(setupFrames, tc.dataOffItem)
                  && hasSettingRead(setupFrames, tc.dataItem),
              "each modulation write is confirmed by readback");
        check(!hasKeyOnWrite(setupFrames), "setup never keys the radio");
        check(Access::hasOwnedRestore(backend), "confirmed writes are owned for restore");

        Access::forget(backend);
        QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
        // Simulate radio replying keyed once, then idle, then confirming both restores.
        QTimer::singleShot(15, &backend, [&backend] { Access::deliver(backend, pttReply(true)); });
        QTimer::singleShot(130, &backend, [&backend] { Access::deliver(backend, pttReply(false)); });
        QTimer::singleShot(170, &backend, [&backend, tc] {
            acknowledgeAndConfirmWrites(backend,
                                        {{tc.dataOffItem, tc.origOff},
                                         {tc.dataItem, tc.origData}});
        });
        const bool restored = Access::restoreConfirmed(backend);
        const auto restoreFrames = Access::issued(backend);
        check(restored, "orderly disconnect restores owned modulation inputs with readback");
        check(settingWritesTo(restoreFrames, tc.dataOffItem) == std::vector<int>{tc.origOff},
              "disconnect restores original DATA OFF MOD");
        check(settingWritesTo(restoreFrames, tc.dataItem) == std::vector<int>{tc.origData},
              "disconnect restores original DATA MOD");
        check(!hasKeyOnWrite(restoreFrames), "restore never keys the radio");
        check(warnings.isEmpty(), "confirmed restore emits no warning");
        check(!Access::hasOwnedRestore(backend), "ownership clears after restore");
        backend.disconnectRadio();
    }
}

void testAlreadyOnNetworkSourceDoesNothing()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    Access::deliver(backend, settingReply(118, 0x03));
    Access::deliver(backend, settingReply(119, 0x03));
    Access::deliver(backend, pttReply(false));

    const auto frames = Access::issued(backend);
    check(settingWritesTo(frames, 118).empty() && settingWritesTo(frames, 119).empty(),
          "inputs already on WLAN receive no writes");
    check(!Access::hasOwnedRestore(backend),
          "inputs already on WLAN are not owned or restored at disconnect");
    backend.disconnectRadio();
}

void testPerRadioOptOutAndManualPcAudioClick()
{
    const RadioSettingsScope scopeA(QStringLiteral("icom"), QStringLiteral("icom:192.0.2.10"));
    const RadioSettingsScope scopeB(QStringLiteral("icom"), QStringLiteral("icom:192.0.2.20"));
    check(NetworkModulationSettings::autoSelectEnabled(scopeA),
          "per-radio network modulation routing defaults on");
    check(NetworkModulationSettings::setAutoSelectEnabled(scopeA, false),
          "per-radio opt-out persists");
    check(!NetworkModulationSettings::autoSelectEnabled(scopeA)
              && NetworkModulationSettings::autoSelectEnabled(scopeB),
          "opt-out is isolated per radio scope");

    IcomCivBackend backend;
    backend.configureSettingsScope(scopeA, {});
    Access::prepare(backend, "IC-705");
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    Access::deliver(backend, settingReply(118, 0x01)); // USB
    Access::deliver(backend, settingReply(119, 0x00)); // MIC
    Access::deliver(backend, pttReply(false));

    check(settingWritesTo(Access::issued(backend), 118).empty()
              && settingWritesTo(Access::issued(backend), 119).empty(),
          "opted-out radio receives no automatic modulation writes");

    Access::forget(backend);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 0, true);
    acknowledgeAndConfirmWrites(backend, {{118, 0x03}});
    check(settingWritesTo(Access::issued(backend), 118) == std::vector<int>{0x03},
          "manual PC Audio click still writes DATA OFF MOD on opted-out radio");
    check(settingWritesTo(Access::issued(backend), 119).empty(),
          "manual PC Audio click never writes DATA MOD");

    Access::forget(backend);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 0, false);
    acknowledgeAndConfirmWrites(backend, {{118, 0x01}});
    check(settingWritesTo(Access::issued(backend), 118) == std::vector<int>{0x01},
          "manual PC Audio off restores latched USB input");
    check(!Access::hasOwnedRestore(backend),
          "PC Audio off clears ownership so disconnect does not write again");
    backend.disconnectRadio();

    check(NetworkModulationSettings::setAutoSelectEnabled(scopeA, true),
          "opt-out can be re-enabled");
}

void testOperatorExternalChangeRelinquishesOwnership()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    Access::deliver(backend, settingReply(118, 0x01));
    Access::deliver(backend, settingReply(119, 0x00));
    Access::deliver(backend, pttReply(false));
    acknowledgeAndConfirmWrites(backend, {{118, 0x03}, {119, 0x03}});

    Access::forget(backend);
    // Operator changes DATA OFF MOD on the front panel to MIC (0x00).
    Access::deliver(backend, settingReply(118, 0x00));
    Access::deliver(backend, pttReply(false));
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    check(settingWritesTo(Access::issued(backend), 118).empty(),
          "external front-panel change is never automatically overwritten");

    Access::forget(backend);
    QTimer::singleShot(15, &backend, [&backend] { Access::deliver(backend, pttReply(false)); });
    QTimer::singleShot(50, &backend, [&backend] {
        acknowledgeAndConfirmWrites(backend, {{119, 0x00}});
    });
    check(Access::restoreConfirmed(backend),
          "disconnect restores remaining owned DATA MOD input");
    const auto restored = Access::issued(backend);
    check(settingWritesTo(restored, 118).empty(),
          "disconnect does not restore over an operator front-panel change");
    check(settingWritesTo(restored, 119) == std::vector<int>{0x00},
          "disconnect still restores DATA MOD that remained owned");
    backend.disconnectRadio();
}

void testRefusedWriteWarnsAndClearsOwnership()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-7300MK2");
    QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    Access::deliver(backend, settingReply(84, 0x00));
    Access::deliver(backend, settingReply(85, 0x05)); // DATA MOD already LAN
    Access::deliver(backend, pttReply(false));

    // Radio refuses the DATA OFF MOD write with FA (NG).
    Access::deliverNg(backend);
    check(!warnings.isEmpty(), "refused automatic write emits a warning");
    const QString msg = warnings.first().first().toString();
    check(msg.contains(QStringLiteral("DATA OFF MOD"))
              && msg.contains(QStringLiteral("LAN"))
              && msg.contains(QStringLiteral("MENU > SET > Connectors > MOD Input"))
              && msg.contains(QStringLiteral("DATA MOD")),
          "refused write warning names affected input, source, and recovery menu for both inputs");
    check(!Access::hasOwnedRestore(backend),
          "refused write clears ownership so disconnect does not restore");
    backend.disconnectRadio();
}

void testReadbackMismatchWarnsAndClearsOwnership()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, false);
    Access::deliver(backend, settingReply(118, 0x00));
    Access::deliver(backend, settingReply(119, 0x00));
    Access::deliver(backend, pttReply(false));

    // Radio ACKs DATA MOD write but reads back MIC (0x00) instead of WLAN (0x03).
    acknowledgeAndConfirmWrites(backend, {{119, 0x00}});
    check(!warnings.isEmpty(), "readback mismatch emits a warning");
    const QString msg = warnings.first().first().toString();
    check(msg.contains(QStringLiteral("DATA MOD"))
              && msg.contains(QStringLiteral("MIC"))
              && msg.contains(QStringLiteral("WLAN"))
              && msg.contains(QStringLiteral("MENU > SET > Connectors > MOD Input"))
              && msg.contains(QStringLiteral("DATA OFF MOD")),
          "readback mismatch warning names affected input, mismatch, and recovery menu");
    check(!Access::hasOwnedRestore(backend),
          "readback mismatch clears ownership so disconnect does not restore");
    backend.disconnectRadio();
}

void testReconnectStartsFreshSession()
{
    IcomCivBackend backend;
    for (int session = 0; session < 2; ++session) {
        Access::prepare(backend, "IC-705");
        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
        Access::deliver(backend, settingReply(118, 0x01));
        Access::deliver(backend, settingReply(119, 0x00));
        Access::deliver(backend, pttReply(false));
        acknowledgeAndConfirmWrites(backend, {{118, 0x03}, {119, 0x03}});
        check(settingWritesTo(Access::issued(backend), 118) == std::vector<int>{0x03}
                  && settingWritesTo(Access::issued(backend), 119) == std::vector<int>{0x03},
              "each reconnect runs automatic setup fresh");

        Access::forget(backend);
        QTimer::singleShot(15, &backend, [&backend] { Access::deliver(backend, pttReply(false)); });
        QTimer::singleShot(50, &backend, [&backend] {
            acknowledgeAndConfirmWrites(backend, {{118, 0x01}, {119, 0x00}});
        });
        check(Access::restoreConfirmed(backend), "each session restores on disconnect");
        backend.disconnectRadio();
    }
}

void testModelWithoutProfileRefused()
{
    for (const char* model : {"IC-7110", "IC-7300", "IC-905", ""}) {
        IcomCivBackend backend;
        Access::prepare(backend, model, 0x94);
        check(!backend.capabilities().networkModulationRouting.has_value(),
              "model without modulation profile does not declare networkModulationRouting");
        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
        Access::deliver(backend, pttReply(false));
        check(Access::issued(backend).empty(),
              "model without modulation profile writes nothing automatically");

        QSignalSpy errors(&backend, &IRadioBackend::extensionError);
        QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 7, true);
        check(errors.count() == 1 && warnings.count() == 1,
              "model without modulation profile refuses PC Audio click");
        backend.disconnectRadio();
    }
}

void testPcAudioOffAtConnectAndSharedLatch()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, false);
    Access::deliver(backend, settingReply(118, 0x01)); // USB
    Access::deliver(backend, settingReply(119, 0x00)); // MIC
    Access::deliver(backend, pttReply(false));
    acknowledgeAndConfirmWrites(backend, {{119, 0x03}});

    const auto atConnect = Access::issued(backend);
    check(settingWritesTo(atConnect, 118).empty(),
          "PC Audio off at connect leaves DATA OFF MOD untouched");
    check(settingWritesTo(atConnect, 119) == std::vector<int>{0x03},
          "PC Audio off at connect still moves DATA MOD to WLAN");

    // Operator clicks PC Audio ON -> captures USB in the shared latch.
    Access::forget(backend);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 0, true);
    acknowledgeAndConfirmWrites(backend, {{118, 0x03}});
    check(settingWritesTo(Access::issued(backend), 118) == std::vector<int>{0x03},
          "later PC Audio ON switches DATA OFF MOD to WLAN");

    // Operator clicks PC Audio OFF -> restores USB from the shared latch.
    Access::forget(backend);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 0, false);
    acknowledgeAndConfirmWrites(backend, {{118, 0x01}});
    check(settingWritesTo(Access::issued(backend), 118) == std::vector<int>{0x01},
          "PC Audio OFF restores latched USB");

    // Orderly disconnect restores only DATA MOD (DATA OFF MOD was already restored).
    Access::forget(backend);
    QTimer::singleShot(15, &backend, [&backend] { Access::deliver(backend, pttReply(false)); });
    QTimer::singleShot(50, &backend, [&backend] {
        acknowledgeAndConfirmWrites(backend, {{119, 0x00}});
    });
    check(Access::restoreConfirmed(backend), "disconnect restores DATA MOD only");
    const auto atDisconnect = Access::issued(backend);
    check(settingWritesTo(atDisconnect, 118).empty(),
          "disconnect does not rewrite DATA OFF MOD already restored by PC Audio OFF");
    check(settingWritesTo(atDisconnect, 119) == std::vector<int>{0x00},
          "disconnect restores DATA MOD to MIC");
    backend.disconnectRadio();

    // Reverse: auto-setup latches USB -> PC Audio OFF restores USB from the SAME latch.
    IcomCivBackend shared;
    Access::prepare(shared, "IC-705");
    shared.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    Access::deliver(shared, settingReply(118, 0x01));
    Access::deliver(shared, settingReply(119, 0x03));
    Access::deliver(shared, pttReply(false));
    acknowledgeAndConfirmWrites(shared, {{118, 0x03}});
    Access::forget(shared);
    shared.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc"), 0, false);
    acknowledgeAndConfirmWrites(shared, {{118, 0x01}});
    check(settingWritesTo(Access::issued(shared), 118) == std::vector<int>{0x01},
          "PC Audio OFF shares the latch captured by automatic connect setup");
    check(!Access::hasOwnedRestore(shared),
          "after PC Audio OFF restores shared latch, disconnect has nothing left to restore");
    shared.disconnectRadio();
}

void testDualReceiverActiveDataVariantOnly()
{
    struct DualCase {
        const char* name;
        int dataOffItem;
        std::array<int, 3> dataItems;
        std::uint8_t lanValue;
    };
    const std::vector<DualCase> cases{
        {"IC-7610", 91, {92, 93, 94}, 0x05},
        {"IC-7760", 129, {130, 131, 132}, 0x09},
        {"IC-7851", 63, {64, 65, 66}, 0x09},
    };

    for (const DualCase& tc : cases) {
        IcomCivBackend backend;
        Access::prepare(backend, tc.name);
        const RadioCapabilities caps = backend.capabilities();
        check(caps.networkModulationRouting.has_value()
                  && caps.networkModulationRouting->networkSourceLabel == QStringLiteral("LAN"),
              "dual-receiver model declares LAN networkModulationRouting");

        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
        // Split off -> MAIN is TX; MAIN in plain USB (data = 0).
        CivFrame splitOff;
        splitOff.cmd = cmd::kDuplex;
        splitOff.data = {0x00};
        Access::deliver(backend, splitOff);
        CivFrame mainUsb;
        mainUsb.cmd = 0x26;
        mainUsb.hasSub = true;
        mainUsb.sub = 0;
        mainUsb.data = {static_cast<std::uint8_t>(CivMode::Usb), 0x00, 0x01};
        Access::deliver(backend, mainUsb);

        Access::deliver(backend, settingReply(tc.dataOffItem, 0x00));
        Access::deliver(backend, settingReply(tc.dataItems[0], 0x01));
        Access::deliver(backend, settingReply(tc.dataItems[1], 0x03));
        Access::deliver(backend, settingReply(tc.dataItems[2], 0x00));
        Access::deliver(backend, pttReply(false));
        acknowledgeAndConfirmWrites(backend, {{tc.dataOffItem, tc.lanValue}});

        const auto initial = Access::issued(backend);
        check(settingWritesTo(initial, tc.dataOffItem) == std::vector<int>{tc.lanValue},
              "dual-receiver connect switches DATA OFF MOD to LAN when PC Audio is on");
        check(settingWritesTo(initial, tc.dataItems[0]).empty()
                  && settingWritesTo(initial, tc.dataItems[1]).empty()
                  && settingWritesTo(initial, tc.dataItems[2]).empty(),
              "dual-receiver not in DATA mode writes no DATA1-3 inputs at connect");

        // Enter DATA2 on MAIN -> only DATA2 MOD is switched to LAN.
        Access::forget(backend);
        CivFrame mainData2 = mainUsb;
        mainData2.data = {static_cast<std::uint8_t>(CivMode::Usb), 0x02, 0x01};
        Access::deliver(backend, mainData2);
        acknowledgeAndConfirmWrites(backend, {{tc.dataItems[1], tc.lanValue}});

        const auto data2Frames = Access::issued(backend);
        check(settingWritesTo(data2Frames, tc.dataItems[0]).empty(),
              "DATA1 MOD remains untouched when DATA2 is active");
        check(settingWritesTo(data2Frames, tc.dataItems[1]) == std::vector<int>{tc.lanValue},
              "active DATA2 MOD is switched to LAN on first use");
        check(settingWritesTo(data2Frames, tc.dataItems[2]).empty(),
              "DATA3 MOD remains untouched when DATA2 is active");

        // Orderly disconnect restores only DATA OFF MOD and DATA2 MOD.
        Access::forget(backend);
        QTimer::singleShot(15, &backend, [&backend] { Access::deliver(backend, pttReply(false)); });
        QTimer::singleShot(50, &backend, [&backend, tc] {
            acknowledgeAndConfirmWrites(backend,
                                        {{tc.dataOffItem, 0x00},
                                         {tc.dataItems[1], 0x03}});
        });
        check(Access::restoreConfirmed(backend),
              "dual-receiver disconnect restores owned DATA OFF MOD and DATA2 MOD");
        const auto restored = Access::issued(backend);
        check(settingWritesTo(restored, tc.dataOffItem) == std::vector<int>{0x00}
                  && settingWritesTo(restored, tc.dataItems[1]) == std::vector<int>{0x03}
                  && settingWritesTo(restored, tc.dataItems[0]).empty()
                  && settingWritesTo(restored, tc.dataItems[2]).empty(),
              "dual-receiver restore touches only DATA OFF MOD and active DATA2 MOD");
        backend.disconnectRadio();
    }
}

void testDataModWarningPointsToFrontPanelNotPcAudio()
{
    IcomCivBackend backend;
    Access::prepare(backend, "IC-705");
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.auto_mod_input"), 0, false);
    backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
    QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
    Access::deliver(backend, settingReply(118, 0x03)); // DATA OFF MOD = WLAN
    Access::deliver(backend, settingReply(119, 0x00)); // DATA MOD = MIC
    Access::setDataMode(backend, true);

    check(!warnings.isEmpty(), "wrong DATA MOD on opted-out IC-705 emits a warning");
    const QString msg = warnings.last().first().toString();
    check(msg.contains(QStringLiteral("DATA MOD is MIC"))
              && msg.contains(QStringLiteral("MENU > SET > Connectors > MOD Input"))
              && msg.contains(QStringLiteral("PC Audio selects DATA OFF MOD only"))
              && !msg.contains(QStringLiteral("Toggle PC Audio")),
          "DATA MOD warning points to front-panel menu and never advises toggling PC Audio (#6474)");
    backend.disconnectRadio();
}

void testLinkDropAndUnconfirmedRestoreWarn()
{
    // Link drop while owning both inputs.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-705");
        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
        Access::deliver(backend, settingReply(118, 0x01));
        Access::deliver(backend, settingReply(119, 0x00));
        Access::deliver(backend, pttReply(false));
        acknowledgeAndConfirmWrites(backend, {{118, 0x03}, {119, 0x03}});

        QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
        Access::simulateLinkDrop(backend);
        check(!warnings.isEmpty(), "link drop while owning inputs emits recovery warning");
        const QString msg = warnings.first().first().toString();
        check(msg.contains(QStringLiteral("DATA OFF MOD"))
                  && msg.contains(QStringLiteral("DATA MOD"))
                  && msg.contains(QStringLiteral("WLAN"))
                  && msg.contains(QStringLiteral("MENU > SET > Connectors > MOD Input")),
              "link-drop warning names both inputs, WLAN, and front-panel recovery path");
    }

    // Restore write refused (FA NG) on DATA OFF MOD while DATA MOD succeeds.
    {
        IcomCivBackend backend;
        Access::prepare(backend, "IC-7300MK2");
        backend.invokeExtension(QStringLiteral("icom"), QStringLiteral("audio.pc.state"), 0, true);
        Access::deliver(backend, settingReply(84, 0x00));
        Access::deliver(backend, settingReply(85, 0x02));
        Access::deliver(backend, pttReply(false));
        acknowledgeAndConfirmWrites(backend, {{84, 0x05}, {85, 0x05}});

        QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
        QTimer::singleShot(15, &backend, [&backend] { Access::deliver(backend, pttReply(false)); });
        QTimer::singleShot(50, &backend, [&backend] {
            Access::deliverNg(backend); // refuse DATA OFF MOD restore
            acknowledgeAndConfirmWrites(backend, {{85, 0x02}}); // confirm DATA MOD restore
        });
        check(!Access::restoreConfirmed(backend),
              "partial restore refusal reports unconfirmed");
        check(!warnings.isEmpty(), "unconfirmed restore emits warning");
        const QString msg = warnings.first().first().toString();
        check(msg.contains(QStringLiteral("DATA OFF MOD"))
                  && msg.contains(QStringLiteral("LAN"))
                  && msg.contains(QStringLiteral("MENU > SET > Connectors > MOD Input"))
                  && msg.contains(QStringLiteral("DATA MOD")),
              "unconfirmed restore warning names affected input and recovery menu");
        backend.disconnectRadio();
    }
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("icom-modulation-routing-test"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();

    testIdleConnectSwitchesAndRestoresSingleReceiver();
    testAlreadyOnNetworkSourceDoesNothing();
    testPerRadioOptOutAndManualPcAudioClick();
    testOperatorExternalChangeRelinquishesOwnership();
    testRefusedWriteWarnsAndClearsOwnership();
    testReadbackMismatchWarnsAndClearsOwnership();
    testReconnectStartsFreshSession();
    testModelWithoutProfileRefused();
    testPcAudioOffAtConnectAndSharedLatch();
    testDualReceiverActiveDataVariantOnly();
    testDataModWarningPointsToFrontPanelNotPcAudio();
    testLinkDropAndUnconfirmedRestoreWarn();

    if (g_failures == 0) {
        std::printf("icom_modulation_routing_test: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
