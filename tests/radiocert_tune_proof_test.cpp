// Socket-free proof pipeline for RadioCertification::Phase::Tune (#7449 and
// cross-radio mode/passband/squelch/protocol contracts).
//
// Part 1: Exercises RadioCertification's tune stages directly against
//   in-process compliant and fault-injected backends to prove every detector
//   passes on healthy state and fires on regressions.
// Part 2: Walks every Icom VfoMode model in icom::knownModels() (single-RX,
//   selected-band dualwatch, and dual-RX D1..D3) to prove bidirectional
//   wire round-trips and pin current baseline defects before the fix PR.

#include "TestSettingsProfile.h"
#include "core/DigitalVoiceModeRegistry.h"
#include "core/RadioCertification.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/icom/CivCodec.h"
#include "core/backends/icom/IcomCivBackend.h"
#include "core/backends/icom/IcomModels.h"
#include "core/backends/sim/SimBackend.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"

#include <QCoreApplication>
#include <QEvent>
#include <QPointer>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QMap>
#include <QMetaObject>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

namespace AetherSDR {

class RadioCertificationTestAccess {
public:
    static void setFastSettle(RadioCertification& cert) { cert.m_modeSettleMs = 0; }
    static QJsonArray stages(const RadioCertification& cert) { return cert.m_stages; }
    static void stageModeMap(RadioCertification& cert) { cert.stageModeMap(); }
    static void stagePassbandTuning(RadioCertification& cert, const RadioCertification::Options& o)
    {
        cert.stagePassbandTuning(o);
    }
    static void stageSquelchModeConsistency(RadioCertification& cert)
    {
        cert.stageSquelchModeConsistency({});
    }
    static void stageModeContractAudit(RadioCertification& cert)
    {
        cert.stageModeContractAudit();
    }
};

namespace icom {
struct IcomCivBackendTestAccess {
    static IcomSession* prepare(IcomCivBackend& backend, std::uint8_t modelId)
    {
        backend.m_model = modelForId(modelId);
        backend.m_session = std::make_unique<IcomSession>();
        backend.m_session->setCivAddress(modelId);
        backend.m_civModelId = modelId;
        backend.m_civReported = modelId;
        backend.m_connected = true;
        if (profileFor(*backend.m_model).selectedBandDualwatch) {
            backend.m_confirmedScopeSource = 0;
            backend.m_mainModeConfirmed = true;
        }
        if (profileFor(*backend.m_model).dualReceiver) {
            for (int rx = 0; rx < 2; ++rx) {
                auto& st = backend.m_receivers[rx];
                st.mode = CivMode::Usb;
                st.data = 0;
                st.filter = 1;
                st.modeKnown = true;
                st.visible = true;
            }
        }
        return backend.m_session.get();
    }
    static void teardown(IcomCivBackend& backend)
    {
        backend.m_connected = false;
    }
    static void injectVfoMode(IcomCivBackend& backend, std::uint8_t modelId,
                              int receiver, CivMode mode, std::uint8_t data, int filter)
    {
        const std::array<std::uint8_t, 3> body{
            static_cast<std::uint8_t>(mode), data, static_cast<std::uint8_t>(filter)};
        CivFrame frame;
        frame.to = kControllerAddress;
        frame.from = modelId;
        frame.cmd = cmd::kVfoMode;
        frame.hasSub = true;
        frame.sub = static_cast<std::uint8_t>(receiver);
        frame.data.assign(body.begin(), body.end());
        backend.onCivFrame(frame, backend.m_sessionGeneration);
    }
    static void clearTrace(IcomCivBackend& backend)
    {
        backend.m_civTrace.clear();
        backend.m_civScheduler.m_queue.clear();
        if (backend.m_model && profileFor(*backend.m_model).selectedBandDualwatch) {
            backend.m_pendingMainVfoEdit.reset();
            backend.m_mainModeConfirmed = true;
        }
    }
    static std::vector<std::uint8_t> lastVfoModeWrite(const IcomCivBackend& backend, int receiver)
    {
        std::vector<std::uint8_t> value;
        const auto inspect = [&](const std::vector<std::uint8_t>& bytes) {
            if (const auto f = parseFrame(bytes); f && f->cmd == cmd::kVfoMode && f->hasSub
                && f->sub == receiver && f->data.size() == 3) {
                value = f->data;
            }
        };
        for (const auto& trace : backend.m_civTrace) {
            if (!trace.outbound) { continue; }
            const QByteArray raw = QByteArray::fromHex(trace.hex.toLatin1());
            inspect(std::vector<std::uint8_t>(raw.cbegin(), raw.cend()));
        }
        for (const auto& queued : backend.m_civScheduler.m_queue) {
            inspect(queued.request.frame);
        }
        return value;
    }
};
}  // namespace icom

}  // namespace AetherSDR

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool condition, const char* what)
{
    std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", what);
    std::fflush(stdout);
    if (!condition) {
        ++g_failures;
    }
}

QJsonObject findStage(const RadioCertification& cert, const QString& id)
{
    const QJsonArray stages = RadioCertificationTestAccess::stages(cert);
    for (const QJsonValue& v : stages) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("id")).toString() == id) {
            return o;
        }
    }
    return {};
}

struct TuneProofFaults {
    enum class WidthReply { Combined, Missing, BeforeMode, LowOnly, Queued };
    WidthReply widthReply = WidthReply::Combined;
    bool ignoreFilters = false;
    bool savedFilterSlot = false;
    bool refuseRestore = false;
    bool ignoreModes = false;
    bool silentRewrite = false;
    bool cwuAlias = false;
    bool modeOnlyRewrite = false;
    bool silentRefusal = false;
    bool genericSquelch = false;
    bool usbSquelchOn = false;
    bool refuseAdvertisedMode = false;
    bool oneSidedAmPassband = false;
    bool stickyCwWidthOnDigu = false;
    bool flipSquelchOnAfterDigu = false;
    bool reportHardwareData = true;
};

// Configurable in-process backend subclassing SimBackend with zero sockets.
class TuneProofBackend final : public SimBackend {
public:
    explicit TuneProofBackend(QStringList advertisedModes, TuneProofFaults faults = {})
        : m_advertised(std::move(advertisedModes)), m_faults(faults)
    {
        m_caps.canTransmit = false;
        if (faults.savedFilterSlot) {
            // A different receiver can own the focused (default) controls.
            m_caps.sliceFilterControls[0].presets = {{1, "FIL1", 2400}, {2, "FIL2", 1800}};
        }
        m_caps.hasModeIndependentSquelch = false;
        m_caps.squelchLevelScale = legacyDbmSquelchScale();
        m_caps.squelchLevelScale->controlUnavailableModes = {
            QStringLiteral("DIGU"), QStringLiteral("DIGL"), QStringLiteral("RTTY"),
            QStringLiteral("NT"), QStringLiteral("CW"), QStringLiteral("CWU"),
            QStringLiteral("CWL"), QStringLiteral("DFM"), QStringLiteral("DAM"),
        };
        if (faults.genericSquelch) { m_caps.squelchLevelScale->controlUnavailableModes.clear(); }
    }

    RadioCapabilities capabilities() const override { return m_caps; }
    ReceiveControlPolicy receiveControlPolicy() const override
    {
        return m_faults.ignoreFilters || m_faults.ignoreModes || m_faults.silentRewrite
            ? ReceiveControlPolicy::Optimistic : ReceiveControlPolicy::Confirmed;
    }
    int modeWrites = 0;
    QStringList modesRequested;
    std::function<void(int)> onModeWrite;
    std::function<void(int, int)> onFilterWrite;
    QString firstRequestedMode;
    int filterWrites = 0;
    int secondaryWrites = 0;
    bool isConnected() const override { return true; }

    void emitInitialSlice(int id, const QString& mode, int hwData = 0)
    {
        SliceState& st = m_slices[id];
        st.mode = mode;
        st.hwData = hwData;
        const auto [lo, hi] = defaultPassband(mode);
        st.lo = lo;
        st.hi = hi;
        st.squelchOn = false;
        SliceDelta d;
        d.inUse = true;
        d.active = (id == 0);
        d.frequency = 14.200;
        d.mode = st.mode;
        if (m_faults.reportHardwareData) {
            d.hardwareDataMode = st.hwData;
        }
        d.filterLow = st.lo;
        d.filterHigh = st.hi;
        d.modeList = m_advertised;
        d.squelchOn = st.squelchOn;
        d.squelchLevel = 0;
        emit sliceChanged(id, d);
    }

    void setSliceMode(int sliceId, const QString& mode) override
    {
        ++modeWrites;
        modesRequested << mode;
        if (onModeWrite) { onModeWrite(modeWrites); }
        if (modeWrites == 1) { firstRequestedMode = mode; }
        if (sliceId != 0) { ++secondaryWrites; }
        if (m_faults.ignoreModes) {
            SliceDelta preview;
            preview.mode = mode;
            preview.modeFilterReport = SliceDelta::ModeFilterReport::Snapshot;
            emit sliceChanged(sliceId, preview);
            return;
        }
        SliceState& st = m_slices[sliceId];
        const QString u = m_faults.cwuAlias && mode == "CWU" ? QStringLiteral("CW") : mode.toUpper();

        if (m_faults.refuseAdvertisedMode && u == QLatin1String("CWL")) {
            publishSlice(sliceId, st);
            return;
        }
        if (!m_advertised.contains(u, Qt::CaseInsensitive)) {
            if (m_faults.silentRefusal) { return; }
            publishSlice(sliceId, st);
            return;
        }

        const QString prevMode = st.mode;
        const bool isRewrite = (prevMode.compare(u, Qt::CaseInsensitive) == 0);
        if (isRewrite && m_faults.silentRewrite) { return; }
        if (isRewrite && m_faults.modeOnlyRewrite) {
            SliceDelta reply;
            reply.mode = st.mode;
            reply.hardwareDataMode = st.hwData;
            reply.modeFilterReport = SliceDelta::ModeFilterReport::ModeOnly;
            emit sliceChanged(sliceId, reply);
            return;
        }
        st.mode = u;

        if (!isRewrite) {
            st.hwData = (u == QLatin1String("DIGU") || u == QLatin1String("DIGL")
                         || u == QLatin1String("DFM") || u == QLatin1String("DAM")) ? 1 : 0;
        }

        if (m_faults.stickyCwWidthOnDigu && prevMode == QLatin1String("CW")
            && u == QLatin1String("DIGU")) {
            // Keep narrow CW width (200..700 = 500 Hz) to simulate sticky passband.
            st.lo = 200;
            st.hi = 700;
        } else {
            const auto [lo, hi] = defaultPassband(u);
            st.lo = lo;
            st.hi = hi;
        }

        if (m_faults.usbSquelchOn) {
            st.squelchOn = u == QLatin1String("USB");
        }
        if (m_faults.flipSquelchOnAfterDigu && prevMode == QLatin1String("DIGU")
            && u == QLatin1String("USB")) {
            st.squelchOn = true;
        }
        publishSlice(sliceId, st);
    }

    void setSliceFilter(int sliceId, int lowHz, int highHz) override
    {
        ++filterWrites;
        if (onFilterWrite) { onFilterWrite(lowHz, highHz); }
        SliceState& st = m_slices[sliceId];
        if (m_faults.ignoreFilters) {
            SliceDelta preview;
            preview.filterLow = lowHz;
            preview.filterHigh = highHz;
            preview.modeFilterReport = SliceDelta::ModeFilterReport::Snapshot;
            emit sliceChanged(sliceId, preview);
            return;
        }
        if (!m_faults.refuseRestore || filterWrites != 3) {
            st.lo = lowHz;
            st.hi = highHz;
        }
        SliceDelta d;
        d.filterLow = st.lo;
        d.filterHigh = st.hi;
        emit sliceChanged(sliceId, d);
    }

private:
    struct SliceState {
        QString mode{QStringLiteral("USB")};
        int hwData{0};
        int lo{100};
        int hi{2900};
        bool squelchOn{false};
    };

    std::pair<int, int> defaultPassband(const QString& mode) const
    {
        const QString u = mode.toUpper();
        if (u == QLatin1String("USB") || u == QLatin1String("DIGU")) { return {100, 2900}; }
        if (u == QLatin1String("LSB") || u == QLatin1String("DIGL")) { return {-2900, -100}; }
        if (u == QLatin1String("CW")) { return {200, 700}; }
        if (u == QLatin1String("CWL")) { return {-250, 250}; }
        if (u == QLatin1String("AM") || u == QLatin1String("SAM") || u == QLatin1String("DAM")) {
            if (m_faults.oneSidedAmPassband && u == QLatin1String("AM")) {
                return {100, 2900};
            }
            return {-3000, 3000};
        }
        if (u == QLatin1String("FM") || u == QLatin1String("NFM") || u == QLatin1String("DFM")) {
            return {-5000, 5000};
        }
        if (u == QLatin1String("WFM")) { return {-100000, 100000}; }
        if (u == QLatin1String("RTTY")) { return {-285, 115}; }
        return {100, 2900};
    }

    void publishSlice(int sliceId, const SliceState& st)
    {
        SliceDelta d;
        d.mode = st.mode;
        if (m_faults.reportHardwareData) {
            d.hardwareDataMode = st.hwData;
        }
        d.filterLow = st.lo;
        d.filterHigh = st.hi;
        d.squelchOn = st.squelchOn;
        using Reply = TuneProofFaults::WidthReply;
        if (m_faults.widthReply != Reply::Combined) {
            SliceDelta width;
            width.modeFilterReport = SliceDelta::ModeFilterReport::WidthOnly;
            width.filterLow = st.lo;
            width.filterHigh = st.hi;
            if (m_faults.widthReply == Reply::BeforeMode) {
                emit sliceChanged(sliceId, width);
            }
            // The mode report includes plausible table edges before IF readback.
            d.modeFilterReport = SliceDelta::ModeFilterReport::ModeOnly;
            emit sliceChanged(sliceId, d);
            if (m_faults.widthReply == Reply::LowOnly) {
                width.filterHigh.reset();
                emit sliceChanged(sliceId, width);
            } else if (m_faults.widthReply == Reply::Queued) {
                QMetaObject::invokeMethod(this, [this, sliceId, width] {
                    emit sliceChanged(sliceId, width);
                }, Qt::QueuedConnection);
            }
            return;
        }
        emit sliceChanged(sliceId, d);
    }

    RadioCapabilities m_caps;
    QStringList m_advertised;
    TuneProofFaults m_faults;
    QMap<int, SliceState> m_slices;
};

// ---------------------------------------------------------------------------
// Part 1: RadioCertification::Phase::Tune stages against clean & faulty fakes
// ---------------------------------------------------------------------------
void testCleanTuneStages()
{
    RadioModel radio;
    // Modes that already satisfy every downstream contract cleanly on main.
    const QStringList cleanModes{
        QStringLiteral("USB"), QStringLiteral("LSB"),
        QStringLiteral("CW"),
        QStringLiteral("AM"),  QStringLiteral("FM"),
        QStringLiteral("DIGU"), QStringLiteral("DIGL"),
        QStringLiteral("RTTY"),
    };
    auto backend = std::make_unique<TuneProofBackend>(cleanModes);
    TuneProofBackend* raw = backend.get();
    radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
    raw->emitInitialSlice(0, QStringLiteral("USB"), 0);
    raw->emitInitialSlice(1, QStringLiteral("LSB"), 0);

    RadioCertification cert(&radio, nullptr);
    RadioCertificationTestAccess::setFastSettle(cert);
    RadioCertification::Options o;
    o.phase = RadioCertification::Phase::Tune;
    RadioCertificationTestAccess::stageModeMap(cert);
    RadioCertificationTestAccess::stagePassbandTuning(cert, o);
    RadioCertificationTestAccess::stageSquelchModeConsistency(cert);
    RadioCertificationTestAccess::stageModeContractAudit(cert);

    const QJsonObject modeMap = findStage(cert, QStringLiteral("mode-map"));
    check(!modeMap.isEmpty() && modeMap.value(QStringLiteral("concern")).toString().isEmpty(),
          "clean backend: stageModeMap reports zero concerns");
    check(raw->secondaryWrites == 0 && radio.slice(1) && radio.slice(1)->mode() == QLatin1String("LSB"),
          "mode probes never change or restore a secondary receiver");

    const QJsonObject pb = findStage(cert, QStringLiteral("passband-tuning"));
    check(!pb.isEmpty() && pb.value(QStringLiteral("concern")).toString().isEmpty(),
          "clean backend: stagePassbandTuning reports zero concerns");

    const QJsonObject sql = findStage(cert, QStringLiteral("squelch-mode-consistency"));
    check(!sql.isEmpty() && sql.value(QStringLiteral("concern")).toString().isEmpty(),
          "clean backend: stageSquelchModeConsistency reports zero concerns");

    const QJsonObject contract = findStage(cert, QStringLiteral("mode-contract-audit"));
    check(!contract.isEmpty() && contract.value(QStringLiteral("concern")).toString().isEmpty(),
          "clean backend: stageModeContractAudit reports zero concerns");
}

void testFaultInjectionDetection()
{
    const QStringList modes{
        QStringLiteral("USB"), QStringLiteral("LSB"),
        QStringLiteral("CW"),  QStringLiteral("CWL"),
        QStringLiteral("AM"),  QStringLiteral("FM"),
        QStringLiteral("DIGU"), QStringLiteral("DIGL"),
    };

    // Unchanged modes may produce no echo or a mode report without IF width.
    for (bool silent : {true, false}) {
        RadioModel radio;
        const QStringList offered = silent ? QStringList{"LSB", "USB", "CW"}
                                            : QStringList{"USB", "LSB", "CW"};
        auto backend = std::make_unique<TuneProofBackend>(offered, TuneProofFaults{
            .silentRewrite = silent, .modeOnlyRewrite = !silent, .silentRefusal = true});
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, offered.first());
        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertificationTestAccess::stageModeMap(cert);
        const QJsonObject stage = findStage(cert, QStringLiteral("mode-map"));
        const QJsonObject results = stage["measured"].toObject()["modes"].toObject();
        check(raw->firstRequestedMode == offered.at(1) && radio.slice(0)->mode() == offered.first(),
              "the sweep starts with a real change and restores the first advertised mode");
        for (const QString& mode : offered) {
            const QJsonObject row = results[mode].toObject();
            check(row["class"] == "retained" && row["passbandGeometry"] == "valid"
                      && (silent ? row["rewritePreserved"].isNull() : row["rewritePreserved"].toBool()),
                  "fresh passbands survive a silent or mode-only rewrite and later modes are still probed");
        }
        const QString concern = stage["concern"].toString();
        check(results["SAM"].toObject()["class"] == "inconclusive" && !concern.contains("SAM")
                  && (silent ? concern.contains("LSB rewrite") : concern.isEmpty()),
              "a silent unadvertised refusal stays visible without a missing-report concern");
    }
    {
        RadioModel radio;
        auto backend = std::make_unique<TuneProofBackend>(QStringList{"USB"},
                                                         TuneProofFaults{.silentRewrite = true});
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("USB"));
        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertificationTestAccess::stageModeMap(cert);
        const QJsonObject stage = findStage(cert, QStringLiteral("mode-map"));
        const QJsonObject results = stage["measured"].toObject()["modes"].toObject();
        check(raw->firstRequestedMode == "USB" && results["USB"].toObject()["class"] == "inconclusive"
                  && stage["concern"].toString().contains("USB") && results.contains("RTTYR"),
              "a silent singleton remains inconclusive and the canonical probes still run");
    }
    {
        RadioModel radio;
        auto backend = std::make_unique<TuneProofBackend>(QStringList{"CWU", "CW", "LSB", "USB"},
                           TuneProofFaults{.silentRewrite = true, .cwuAlias = true});
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("USB"));
        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertificationTestAccess::stageModeMap(cert);
        const QJsonObject stage = findStage(cert, QStringLiteral("mode-map"));
        const QJsonObject results = stage["measured"].toObject()["modes"].toObject();
        const QJsonObject cw = results["CW"].toObject();
        check(results["CWU"].toObject()["readback"] == "CW" && cw["class"] == "retained"
                  && cw["passbandGeometry"] == "valid" && cw["rewritePreserved"].isNull()
                  && results["LSB"].toObject()["class"] == "retained",
              "a CWU alias immediately before CW still permits a fresh CW measurement");
    }
    {
        RadioModel radio;
        auto backend = std::make_unique<TuneProofBackend>(QStringList{"USB", "DIGU", "DFM"},
                                                         TuneProofFaults{.genericSquelch = true});
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("USB"));
        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertificationTestAccess::stageSquelchModeConsistency(cert);
        const QJsonObject sql = findStage(cert, QStringLiteral("squelch-mode-consistency"));
        const QJsonObject byMode = sql["measured"].toObject()["policyByMode"].toObject();
        check(byMode["DFM"].toObject()["effectiveDisabled"] == false
                  && byMode["DIGU"].toObject()["effectiveDisabled"] == true
                  && byMode["DFM"].toObject()["matchesDigu"] == false
                  && sql["concern"].toString().isEmpty(),
              "DFM and DIGU squelch policy differences are recorded without a policy judgement");
        const int before = raw->modeWrites;
        RadioCertificationTestAccess::stageModeContractAudit(cert);
        const QJsonObject audit = findStage(cert, QStringLiteral("mode-contract-audit"));
        const QJsonObject dfm = audit["measured"].toObject()["DFM"].toObject();
        check(dfm["rigctlEcho"] == "DFM" && dfm["tciEcho"] == "FM"
                  && !audit["concern"].toString().contains("DFM -> FM -> FM")
                  && audit["concern"].toString().contains("DFM -> fm -> FM")
                  && raw->modeWrites == before,
              "protocol audit distinguishes rigctl preservation from TCI data loss without writing a mode");
    }

    // An unsupported restore must stop the whole tune run, including control-plane.
    for (const auto& [mode, data] : {std::pair{QStringLiteral("AM"), 1},
                                    std::pair{QStringLiteral("DIGU"), 2},
                                    std::pair{QStringLiteral("DIGL"), 3}}) {
        RadioModel radio;
        auto backend = std::make_unique<TuneProofBackend>(modes);
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, mode, data);
        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertification::Options options;
        for (const auto phase : {RadioCertification::Phase::Tune, RadioCertification::Phase::All}) {
            options.phase = phase;
            cert.run(options);
            check(!raw->modeWrites && !raw->filterWrites && radio.slice(0)->hardwareDataMode() == data
                      && findStage(cert, QStringLiteral("control-plane")).value(QStringLiteral("status"))
                             .toString() == QLatin1String("skipped"),
                  "unrestorable initial DATA state skips tune and all before control-plane setup");
        }
    }

    {
        RadioModel radio;
        TuneProofFaults faults;
        faults.ignoreFilters = true;
        faults.usbSquelchOn = true;
        auto backend = std::make_unique<TuneProofBackend>(modes, faults);
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("LSB"));
        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertificationTestAccess::stageSquelchModeConsistency(cert);
        const auto sql = findStage(cert, QStringLiteral("squelch-mode-consistency"));
        check(sql.value(QStringLiteral("concern")).toString().isEmpty()
                  && sql.value(QStringLiteral("measured")).toObject().value(QStringLiteral("transitionCheck"))
                         .toObject().contains(QStringLiteral("skippedReason")),
              "USB with stored squelch on is skipped even when the initial LSB gate is off");
        RadioCertificationTestAccess::stagePassbandTuning(cert, {});
        const auto pb = findStage(cert, QStringLiteral("passband-tuning"));
        check(pb.value(QStringLiteral("concern")).toString().contains(QStringLiteral("INCONCLUSIVE"))
                  && !pb.value(QStringLiteral("measured")).toObject().value(QStringLiteral("widthTuning"))
                          .toObject().contains(QStringLiteral("monotonic")),
              "an optimistic filter write without radio reports cannot pass the width probe");
    }
    {
        RadioModel radio;
        auto backend = std::make_unique<TuneProofBackend>(modes, TuneProofFaults{.ignoreModes = true});
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("LSB"));
        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertificationTestAccess::stageModeMap(cert);
        const auto stage = findStage(cert, QStringLiteral("mode-map"));
        check(stage.value(QStringLiteral("concern")).toString().contains(QStringLiteral("INCONCLUSIVE"))
                  && stage["measured"].toObject()["modes"].toObject().size() == 1
                  && stage.value(QStringLiteral("measured")).toObject().value(QStringLiteral("modes"))
                         .toObject().value(QStringLiteral("USB")).toObject().value(QStringLiteral("class"))
                         .toString() == QLatin1String("inconclusive"),
              "a genuine advertised change without a report stops the sweep and cannot count as retained");
    }

    for (bool savedSlot : {true, false}) {
        RadioModel radio;
        auto backend = std::make_unique<TuneProofBackend>(modes,
            TuneProofFaults{.savedFilterSlot = savedSlot, .refuseRestore = !savedSlot});
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("USB"));
        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertificationTestAccess::stagePassbandTuning(cert, {});
        const QJsonObject stage = findStage(cert, QStringLiteral("passband-tuning"));
        const QJsonObject width = stage["measured"].toObject()["widthTuning"].toObject();
        if (savedSlot) {
            check(raw->filterWrites == 0 && width["result"] == "skipped",
                  "a width probe must never edit a receiver's saved filter slot");
        } else {
            check(raw->filterWrites == 3 && width["restored"] == false
                      && width["requestedRestore"] == "100..2900" && width["readbackRestore"] == "100..2800"
                      && stage["concern"].toString().contains("restoration mismatch"),
                  "a fresh report of the wide filter does not confirm restoration");
        }
    }

    using Reply = TuneProofFaults::WidthReply;
    for (Reply reply : {Reply::Missing, Reply::BeforeMode, Reply::LowOnly, Reply::Queued}) {
        RadioModel radio;
        auto backend = std::make_unique<TuneProofBackend>(modes, TuneProofFaults{.widthReply = reply});
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("LSB"));
        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertificationTestAccess::stageModeMap(cert);
        const auto usb = findStage(cert, QStringLiteral("mode-map")).value(QStringLiteral("measured"))
                             .toObject().value(QStringLiteral("modes")).toObject().value(QStringLiteral("USB")).toObject();
        const bool complete = reply == Reply::Queued;
        check(usb.value(QStringLiteral("class")).toString() == QLatin1String("retained")
                  && usb.value(QStringLiteral("passbandGeometry")).toString()
                         == (complete ? QLatin1String("valid") : QLatin1String("inconclusive")),
              "mode readback alone cannot confirm table passbands, but a queued IF report can");
        RadioCertificationTestAccess::stagePassbandTuning(cert, {});
        const auto measured = findStage(cert, QStringLiteral("passband-tuning")).value(QStringLiteral("measured")).toObject();
        const auto transitions = measured.value(QStringLiteral("transitions")).toObject();
        for (const QString& key : {QStringLiteral("USB->LSB"), QStringLiteral("USB->AM"), QStringLiteral("CW->DIGU")}) {
            check(transitions.value(key).toObject().value(QStringLiteral("result")).toString()
                      == (complete ? QLatin1String("valid") : QLatin1String("inconclusive")),
                  "polarity, carrier and CW edge checks need both filter edges after the mode report");
        }
        check(complete ? raw->filterWrites == 3 : raw->filterWrites == 0,
              "width tuning only writes when both original edges are confirmed for restoration");
    }

    // Fault 2: Refused advertised mode + one-sided AM passband.
    {
        RadioModel radio;
        TuneProofFaults f;
        f.refuseAdvertisedMode = true;
        f.oneSidedAmPassband = true;
        auto backend = std::make_unique<TuneProofBackend>(modes, f);
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("USB"), 0);

        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertificationTestAccess::stageModeMap(cert);
        const QString concern = findStage(cert, QStringLiteral("mode-map"))
                                    .value(QStringLiteral("concern")).toString();
        check(concern.contains(QStringLiteral("advertised modes failed"))
                  && concern.contains(QStringLiteral("CWL")),
              "fault injection: stageModeMap catches refused advertised mode");
        check(concern.contains(QStringLiteral("invalid passband geometry"))
                  && concern.contains(QStringLiteral("missing-carrier-straddle")),
              "fault injection: stageModeMap catches one-sided AM passband");
    }

    // Fault 3: Sticky CW narrow passband surviving into DIGU.
    {
        RadioModel radio;
        TuneProofFaults f;
        f.silentRewrite = true;
        f.stickyCwWidthOnDigu = true;
        auto backend = std::make_unique<TuneProofBackend>(modes, f);
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("CW"), 0);

        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertification::Options o;
        RadioCertificationTestAccess::stagePassbandTuning(cert, o);
        const QString concern = findStage(cert, QStringLiteral("passband-tuning"))
                                    .value(QStringLiteral("concern")).toString();
        check(concern.contains(QStringLiteral("CW->DIGU"))
                  && concern.contains(QStringLiteral("did-not-widen")),
              "fault injection: stagePassbandTuning catches sticky CW->DIGU passband");
    }

    // Fault 4: Squelch unexpectedly activates when leaving DIGU back to USB.
    {
        RadioModel radio;
        TuneProofFaults f;
        f.flipSquelchOnAfterDigu = true;
        auto backend = std::make_unique<TuneProofBackend>(modes, f);
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("USB"), 0);

        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertificationTestAccess::stageSquelchModeConsistency(cert);
        const QString concern = findStage(cert, QStringLiteral("squelch-mode-consistency"))
                                    .value(QStringLiteral("concern")).toString();
        check(concern.contains(QStringLiteral("unexpected squelch activation"))
                  && concern.contains(QStringLiteral("USB->DIGU->USB")),
              "fault injection: stageSquelchModeConsistency catches DIGU->USB squelch activation");
    }

    // The Icom vocabulary round-trips over rigctl. TCI has fewer mode names.
    {
        RadioModel radio;
        const QStringList ic705Full{
            QStringLiteral("USB"), QStringLiteral("LSB"), QStringLiteral("CW"),
            QStringLiteral("CWL"), QStringLiteral("AM"),  QStringLiteral("DAM"),
            QStringLiteral("FM"),  QStringLiteral("DFM"), QStringLiteral("WFM"),
            QStringLiteral("DIGU"), QStringLiteral("DIGL"),
            QStringLiteral("RTTY"), QStringLiteral("RTTYR"),
        };
        auto backend = std::make_unique<TuneProofBackend>(ic705Full);
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("USB"), 0);

        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertificationTestAccess::stageModeContractAudit(cert);
        const auto audit = findStage(cert, QStringLiteral("mode-contract-audit"));
        const QMap<QString, QString> tciAliases{
            {"DAM", "AM"}, {"DFM", "FM"}, {"WFM", "FM"}, {"RTTYR", "RTTY"},
        };
        for (const QString& m : ic705Full) {
            const QJsonObject row = audit["measured"].toObject()[m].toObject();
            check(row["rigctlEcho"] == m, "rigctl preserves every advertised Icom mode on its return path");
            const QString tciMode = tciAliases.value(m, m);
            const QJsonArray problems = row["problems"].toArray();
            check(row["tciEcho"] == tciMode
                      && (tciMode == m ? problems.isEmpty()
                                       : problems.size() == 1 && problems.first().toString().startsWith("TCI mode echo")),
                  "the Icom mode audit flags only the four documented lossy TCI aliases");
        }
    }
}

// ---------------------------------------------------------------------------
// Part 2: All-Icom-Models Bidirectional Wire Audit (Option A baseline proof)
// ---------------------------------------------------------------------------
// A key-down during the tune stages is the operator going on the air.
// ---------------------------------------------------------------------------
void testTuneStopsWhenKeyed()
{
    const QStringList modes{QStringLiteral("USB"), QStringLiteral("LSB"), QStringLiteral("CW"),
                            QStringLiteral("AM"), QStringLiteral("FM"), QStringLiteral("DIGU")};
    RadioCertification::Options options;
    options.phase = RadioCertification::Phase::Tune;
    {
        RadioModel radio;
        auto backend = std::make_unique<TuneProofBackend>(modes);
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("USB"), 0);
        radio.transmitModel().setTransmitting(true);
        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        cert.run(options);
        check(!raw->modeWrites && !raw->filterWrites
                  && findStage(cert, QStringLiteral("mode-map")).value(QStringLiteral("observation"))
                         .toString().contains(QStringLiteral("keyed")),
              "tune does not start while the transmitter is keyed");
        check(radio.transmitModel().isTransmitting(), "the refused run leaves the over alone");
    }
    for (const auto phase : {RadioCertification::Phase::Tune, RadioCertification::Phase::All}) {
        options.phase = phase;
        RadioModel radio;
        auto backend = std::make_unique<TuneProofBackend>(modes);
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("USB"), 0);
        int writesWhileKeyed = 0;
        bool unkeyedByOperator = false;
        raw->onModeWrite = [&](int count) {
            if (radio.transmitModel().isTransmitting()) { ++writesWhileKeyed; }
            if (count != 2) { return; }
            radio.transmitModel().setTransmitting(true);
            QTimer::singleShot(250, &radio, [&] {
                unkeyedByOperator = radio.transmitModel().isTransmitting();
                radio.transmitModel().setTransmitting(false);
            });
        };
        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        cert.run(options);
        check(raw->modeWrites == 3 && writesWhileKeyed == 0 && raw->filterWrites == 0,
              "a key-down ends the sweep, and nothing is written during the over");
        check(unkeyedByOperator, "the diagnostic does not end the operator's over");
        check(raw->modesRequested.last() == QLatin1String("USB")
                  && radio.slice(0)->mode() == QLatin1String("USB"),
              "the starting mode returns after the over");
        check(findStage(cert, QStringLiteral("mode-map")).value(QStringLiteral("concern")).toString()
                  .contains(QStringLiteral("the transmitter was keyed")),
              "the report says why the sweep stopped");
    }
    {
        RadioModel radio;
        auto backend = std::make_unique<TuneProofBackend>(modes);
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("USB"), 0);
        std::vector<std::pair<int, int>> filters;
        raw->onFilterWrite = [&](int low, int high) {
            filters.emplace_back(low, high);
            if (filters.size() != 1) { return; }
            radio.transmitModel().setTransmitting(true);
            QTimer::singleShot(250, &radio, [&] { radio.transmitModel().setTransmitting(false); });
        };
        options.phase = RadioCertification::Phase::Tune;
        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        const int low = radio.slice(0)->filterLow();
        const int high = radio.slice(0)->filterHigh();
        cert.run(options);
        check(filters.size() == 2 && filters.front() == std::pair{100, 1900}
                  && filters.back() == std::pair{low, high},
              "a key-down in the width probe still returns the filter after the over");
    }
}

#ifdef AETHER_ENABLE_RADE_V2
// Digital voice belongs to one slice. The sweep must not take it from another.
void testDigitalVoiceStaysWithItsSlice()
{
    auto& registry = DigitalVoiceModeRegistry::instance();
    registry.activateMode(DigitalVoiceModeId::RadeV2);
    for (const bool heldBySecond : {true, false}) {
        RadioModel radio;
        const QStringList modes{QStringLiteral("RAD2"), QStringLiteral("USB"), QStringLiteral("LSB"),
                                QStringLiteral("CW"), QStringLiteral("DIGU")};
        // Only an optimistic receiver such as a Flex hands digital voice over.
        TuneProofFaults faults;
        faults.silentRewrite = true;
        auto backend = std::make_unique<TuneProofBackend>(modes, faults);
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("USB"), 0);
        raw->emitInitialSlice(1, heldBySecond ? QStringLiteral("RAD2") : QStringLiteral("LSB"), 0);
        check(registry.activeSliceId() == (heldBySecond ? 1 : -1), "digital voice starts as arranged");

        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertificationTestAccess::stageModeMap(cert);
        const QJsonObject row = findStage(cert, QStringLiteral("mode-map"))["measured"]
                                    .toObject()["modes"].toObject()["RAD2"].toObject();
        if (heldBySecond) {
            check(radio.slice(1)->mode() == QLatin1String("RAD2") && registry.activeSliceId() == 1
                      && raw->secondaryWrites == 0,
                  "the other slice keeps RAD2 and its claim through the sweep");
            check(row["class"].toString() == QLatin1String("skipped")
                      && !raw->modesRequested.contains(QStringLiteral("RAD2")),
                  "the omitted mode is reported as skipped");
        } else {
            check(raw->modesRequested.contains(QStringLiteral("RAD2"))
                      && row["class"].toString() != QLatin1String("skipped"),
                  "RAD2 is still probed when no other slice holds it");
        }
        RadioCertificationTestAccess::stageModeContractAudit(cert);
        check(findStage(cert, QStringLiteral("mode-contract-audit"))["measured"].toObject()["RAD2"]
                      .toObject()["tciEcho"].toString() == QLatin1String("RAD2"),
              "the TCI audit follows the real echo rule for RAD2");
    }
    registry.deactivateMode(DigitalVoiceModeId::RadeV2);
}
#endif

void testAllIcomModelsWireAudit()
{
    int vfoModeModelsChecked = 0;
    QList<QPointer<icom::IcomSession>> sessions;
    for (const icom::IcomModel& model : icom::knownModels()) {
        const icom::IcomModelProfile& profile = icom::profileFor(model);
        if (!profile.supports(icom::IcomFeature::VfoMode)) {
            continue;
        }
        ++vfoModeModelsChecked;
        const bool isDual = profile.dualReceiver.has_value();
        const int receivers = isDual ? 2 : 1;

        for (int rx = 0; rx < receivers; ++rx) {
            icom::IcomCivBackend backend;
            sessions.append(icom::IcomCivBackendTestAccess::prepare(backend, model.civAddress));

            QString lastPublishedMode;
            std::optional<int> lastPublishedHwData;
            QObject::connect(&backend, &IRadioBackend::sliceChanged, &backend,
                             [&](int sliceId, const SliceDelta& d) {
                if (sliceId != rx) { return; }
                if (d.mode) { lastPublishedMode = *d.mode; }
                if (d.hardwareDataMode) { lastPublishedHwData = *d.hardwareDataMode; }
            });

            // 1. All four DATA-capable base modes (USB/DIGU, LSB/DIGL, FM/DFM,
            //    AM/DAM) must publish distinct spellings with hardwareDataMode
            //    and preserve exact mode + DATA (including D2 on dual-RX) on rewrite.
            const std::uint8_t dataLevel = isDual ? 2 : 1;  // D2 on dual-RX, ON on single-RX
            for (const icom::CivMode base : {icom::CivMode::Usb, icom::CivMode::Lsb,
                                             icom::CivMode::Fm, icom::CivMode::Am}) {
                lastPublishedMode.clear();
                lastPublishedHwData.reset();
                icom::IcomCivBackendTestAccess::clearTrace(backend);
                icom::IcomCivBackendTestAccess::injectVfoMode(
                    backend, model.civAddress, rx, base, dataLevel, 1);
                const QString expectedDataName = base == icom::CivMode::Usb ? QStringLiteral("DIGU")
                    : base == icom::CivMode::Lsb ? QStringLiteral("DIGL")
                    : base == icom::CivMode::Fm  ? QStringLiteral("DFM")
                                                 : QStringLiteral("DAM");
                check(lastPublishedMode == expectedDataName
                          && lastPublishedHwData == static_cast<int>(dataLevel),
                      "Icom VfoMode publishes distinct data mode and hardwareDataMode (USB-D/LSB-D/FM-D/AM-D)");
                icom::IcomCivBackendTestAccess::clearTrace(backend);
                backend.setSliceMode(rx, lastPublishedMode);
                const auto written = icom::IcomCivBackendTestAccess::lastVfoModeWrite(backend, rx);
                check(written.size() == 3 && written[0] == static_cast<std::uint8_t>(base)
                          && written[1] == dataLevel,
                      "Icom VfoMode rewrite preserves mode and DATA (including AM-D and D2 on dual-RX)");
            }

            // 2. Plain AM (DATA=0) stays distinct from DAM and keeps DATA=0 on rewrite.
            {
                lastPublishedMode.clear();
                lastPublishedHwData.reset();
                icom::IcomCivBackendTestAccess::clearTrace(backend);
                icom::IcomCivBackendTestAccess::injectVfoMode(
                    backend, model.civAddress, rx, icom::CivMode::Am, 0, 1);
                check(lastPublishedMode == QLatin1String("AM") && lastPublishedHwData == 0,
                      "plain AM publishes AM with hardwareDataMode == 0");
                icom::IcomCivBackendTestAccess::clearTrace(backend);
                backend.setSliceMode(rx, lastPublishedMode);
                const auto written = icom::IcomCivBackendTestAccess::lastVfoModeWrite(backend, rx);
                check(written.size() == 3 && written[0] == static_cast<std::uint8_t>(icom::CivMode::Am)
                          && written[1] == 0,
                      "rewriting plain AM keeps wire DATA == 0");
            }

            // 3. Native FSK RTTY (0x04) and RTTY-R (0x08) round-trip cleanly with DATA=0.
            for (const auto [wireMode, expectedName] :
                 std::array<std::pair<icom::CivMode, const char*>, 2>{{
                     {icom::CivMode::Rtty, "RTTY"},
                     {icom::CivMode::RttyR, "RTTYR"},
                 }}) {
                lastPublishedMode.clear();
                lastPublishedHwData.reset();
                icom::IcomCivBackendTestAccess::clearTrace(backend);
                icom::IcomCivBackendTestAccess::injectVfoMode(
                    backend, model.civAddress, rx, wireMode, 0, 1);
                check(lastPublishedMode == QLatin1String(expectedName) && lastPublishedHwData == 0,
                      "native FSK RTTY / RTTY-R publishes its own neutral mode with hardwareDataMode == 0");
                icom::IcomCivBackendTestAccess::clearTrace(backend);
                backend.setSliceMode(rx, lastPublishedMode);
                const auto written = icom::IcomCivBackendTestAccess::lastVfoModeWrite(backend, rx);
                check(written.size() == 3 && written[0] == static_cast<std::uint8_t>(wireMode)
                          && written[1] == 0,
                      "rewriting RTTY / RTTYR preserves native FSK wire mode and DATA == 0");
            }

            icom::IcomCivBackendTestAccess::teardown(backend);
        }
    }

    // Sessions without a worker are retired with deleteLater().
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    check(std::ranges::all_of(sessions, [](const auto& session) { return session.isNull(); }),
          "all injected Icom sessions were destroyed");
    check(vfoModeModelsChecked == 7,
          "all seven VfoMode Icom models audited (IC-705, IC-7110, IC-9700, IC-7300MK2, IC-7610, IC-7760, IC-7851)");
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("radiocert-tune-proof"));
    QCoreApplication app(argc, argv);
    if (!profile.isValid()) {
        std::fprintf(stderr, "FAIL: could not initialize isolated settings profile\n");
        return 1;
    }

    testCleanTuneStages();
    testFaultInjectionDetection();
    testTuneStopsWhenKeyed();
#ifdef AETHER_ENABLE_RADE_V2
    testDigitalVoiceStaysWithItsSlice();
#endif
    testAllIcomModelsWireAudit();

    std::printf("\nradiocert_tune_proof_test: %d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
