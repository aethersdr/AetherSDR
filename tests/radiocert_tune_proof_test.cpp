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
#include "core/RadioCertification.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/icom/CivCodec.h"
#include "core/backends/icom/IcomCivBackend.h"
#include "core/backends/icom/IcomModels.h"
#include "core/backends/sim/SimBackend.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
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
        cert.stageSquelchModeConsistency();
    }
    static void stageModeContractAudit(RadioCertification& cert)
    {
        cert.stageModeContractAudit();
    }
};

namespace icom {
struct IcomCivBackendTestAccess {
    static void prepare(IcomCivBackend& backend, std::uint8_t modelId)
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
    bool dropAmDataOnRewrite = false;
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
        m_caps.hasModeIndependentSquelch = false;
        m_caps.squelchLevelScale = legacyDbmSquelchScale();
        m_caps.squelchLevelScale->controlUnavailableModes = {
            QStringLiteral("DIGU"), QStringLiteral("DIGL"), QStringLiteral("RTTY"),
            QStringLiteral("NT"), QStringLiteral("CW"), QStringLiteral("CWU"),
            QStringLiteral("CWL"), QStringLiteral("DFM"), QStringLiteral("DAM"),
        };
    }

    RadioCapabilities capabilities() const override { return m_caps; }
    ReceiveControlPolicy receiveControlPolicy() const override { return ReceiveControlPolicy::Confirmed; }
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
        SliceState& st = m_slices[sliceId];
        const QString u = mode.toUpper();

        if (m_faults.refuseAdvertisedMode && u == QLatin1String("CWL")) {
            publishSlice(sliceId, st);
            return;
        }
        if (!m_advertised.contains(u, Qt::CaseInsensitive)) {
            publishSlice(sliceId, st);
            return;
        }

        const QString prevMode = st.mode;
        const bool isRewrite = (prevMode.compare(u, Qt::CaseInsensitive) == 0);
        st.mode = u;

        if (m_faults.dropAmDataOnRewrite && u == QLatin1String("AM")) {
            st.hwData = 0;
        } else if (!isRewrite) {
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

        if (m_faults.flipSquelchOnAfterDigu && prevMode == QLatin1String("DIGU")
            && u == QLatin1String("USB")) {
            st.squelchOn = true;
        }
        publishSlice(sliceId, st);
    }

    void setSliceFilter(int sliceId, int lowHz, int highHz) override
    {
        SliceState& st = m_slices[sliceId];
        st.lo = lowHz;
        st.hi = highHz;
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
        if (u == QLatin1String("CW") || u == QLatin1String("CWL")) { return {-250, 250}; }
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
        QStringLiteral("CW"),  QStringLiteral("CWL"),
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
          "clean backend: stageModeMap reports zero concerns (including secondary slice)");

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

    // Fault 1: AM starts with hardware DATA=1 (AM-D), and AM rewrite drops it to 0.
    {
        RadioModel radio;
        TuneProofFaults f;
        f.dropAmDataOnRewrite = true;
        auto backend = std::make_unique<TuneProofBackend>(modes, f);
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("AM"), /*hwData=*/1);

        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertificationTestAccess::stageModeMap(cert);
        const QJsonObject modeMap = findStage(cert, QStringLiteral("mode-map"));
        const QString concern = modeMap.value(QStringLiteral("concern")).toString();
        check(concern.contains(QStringLiteral("lost hardware DATA state")),
              "fault injection: stageModeMap catches initial AM-D hardware DATA loss on restore");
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
        f.stickyCwWidthOnDigu = true;
        auto backend = std::make_unique<TuneProofBackend>(modes, f);
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("USB"), 0);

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

    // Fault 5: Current main downstream gaps on DFM and WFM caught by stageModeContractAudit.
    {
        RadioModel radio;
        const QStringList ic705Like{
            QStringLiteral("USB"), QStringLiteral("LSB"), QStringLiteral("CW"),
            QStringLiteral("CWL"), QStringLiteral("AM"),  QStringLiteral("FM"),
            QStringLiteral("DFM"), QStringLiteral("WFM"),
            QStringLiteral("DIGU"), QStringLiteral("DIGL"),
        };
        auto backend = std::make_unique<TuneProofBackend>(ic705Like);
        TuneProofBackend* raw = backend.get();
        radio.setBackendForTest(std::move(backend), QStringLiteral("sim"));
        raw->emitInitialSlice(0, QStringLiteral("USB"), 0);

        RadioCertification cert(&radio, nullptr);
        RadioCertificationTestAccess::setFastSettle(cert);
        RadioCertificationTestAccess::stageModeContractAudit(cert);
        const QString concern = findStage(cert, QStringLiteral("mode-contract-audit"))
                                    .value(QStringLiteral("concern")).toString();
        // Option A baseline pins: these document live main gaps that the fix PR resolves.
        check(concern.contains(QStringLiteral("DFM:"))
                  && concern.contains(QStringLiteral("SliceModel::filterCarrierStraddlingFamily")),
              "baseline proof: stageModeContractAudit catches DFM missing from SliceModel carrier-straddling");
        check(concern.contains(QStringLiteral("DFM:"))
                  && concern.contains(QStringLiteral("SmartCatProtocol::modeToKenwood")),
              "baseline proof: stageModeContractAudit catches DFM falling back to USB in SmartCAT");
        check(concern.contains(QStringLiteral("WFM:"))
                  && concern.contains(QStringLiteral("RigctlProtocol::smartsdrToHamlib"))
                  && concern.contains(QStringLiteral("TciProtocol::smartsdrToTci")),
              "baseline proof: stageModeContractAudit catches WFM falling back to USB in Rigctl/TCI");
    }
}

// ---------------------------------------------------------------------------
// Part 2: All-Icom-Models Bidirectional Wire Audit (Option A baseline proof)
// ---------------------------------------------------------------------------
void testAllIcomModelsWireAudit()
{
    int vfoModeModelsChecked = 0;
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
            icom::IcomCivBackendTestAccess::prepare(backend, model.civAddress);

            QString lastPublishedMode;
            std::optional<int> lastPublishedHwData;
            QObject::connect(&backend, &IRadioBackend::sliceChanged, &backend,
                             [&](int sliceId, const SliceDelta& d) {
                if (sliceId != rx) { return; }
                if (d.mode) { lastPublishedMode = *d.mode; }
                if (d.hardwareDataMode) { lastPublishedHwData = *d.hardwareDataMode; }
            });

            // 1. Existing clean DATA pairs (USB/DIGU, LSB/DIGL, FM/DFM) must preserve DATA.
            const std::uint8_t dataLevel = isDual ? 2 : 1;  // D2 on dual-RX, ON on single-RX
            for (const icom::CivMode base : {icom::CivMode::Usb, icom::CivMode::Lsb, icom::CivMode::Fm}) {
                lastPublishedMode.clear();
                lastPublishedHwData.reset();
                icom::IcomCivBackendTestAccess::clearTrace(backend);
                icom::IcomCivBackendTestAccess::injectVfoMode(
                    backend, model.civAddress, rx, base, dataLevel, 1);
                check(!lastPublishedMode.isEmpty() && lastPublishedHwData == static_cast<int>(dataLevel),
                      "Icom VfoMode publishes mode and hardwareDataMode for USB-D/LSB-D/FM-D");
                icom::IcomCivBackendTestAccess::clearTrace(backend);
                backend.setSliceMode(rx, lastPublishedMode);
                const auto written = icom::IcomCivBackendTestAccess::lastVfoModeWrite(backend, rx);
                check(written.size() == 3 && written[0] == static_cast<std::uint8_t>(base)
                          && written[1] == dataLevel,
                      "Icom VfoMode rewrite preserves mode and DATA (including D2 on dual-RX)");
            }

            // 2. Option A baseline proof of #7449 (AM-D): injecting AM + DATA publishes "AM"
            //    with hardwareDataMode > 0, and rewriting "AM" clears wire DATA to 00.
            {
                lastPublishedMode.clear();
                lastPublishedHwData.reset();
                icom::IcomCivBackendTestAccess::clearTrace(backend);
                icom::IcomCivBackendTestAccess::injectVfoMode(
                    backend, model.civAddress, rx, icom::CivMode::Am, dataLevel, 1);
                check(lastPublishedMode == QLatin1String("AM")
                          && lastPublishedHwData == static_cast<int>(dataLevel),
                      "baseline #7449: AM-D publishes plain AM while radio hardware DATA is on");
                icom::IcomCivBackendTestAccess::clearTrace(backend);
                backend.setSliceMode(rx, lastPublishedMode);
                const auto written = icom::IcomCivBackendTestAccess::lastVfoModeWrite(backend, rx);
                check(written.size() == 3 && written[0] == static_cast<std::uint8_t>(icom::CivMode::Am)
                          && written[1] == 0,
                      "baseline #7449: rewriting published AM clears wire DATA to 00");
            }

            // 3. Option A baseline proof of native RTTY / RTTY-R lossy collapse:
            //    injecting RTTY (0x04) / RTTY-R (0x08) publishes DIGL/DIGU and
            //    rewriting sends LSB-D / USB-D (0x00/0x01 with DATA on).
            {
                lastPublishedMode.clear();
                icom::IcomCivBackendTestAccess::clearTrace(backend);
                icom::IcomCivBackendTestAccess::injectVfoMode(
                    backend, model.civAddress, rx, icom::CivMode::Rtty, 0, 1);
                check(lastPublishedMode == QLatin1String("DIGL"),
                      "baseline RTTY: native FSK RTTY (0x04) currently reads back as DIGL");
                icom::IcomCivBackendTestAccess::clearTrace(backend);
                backend.setSliceMode(rx, lastPublishedMode);
                const auto written = icom::IcomCivBackendTestAccess::lastVfoModeWrite(backend, rx);
                check(written.size() == 3 && written[0] == static_cast<std::uint8_t>(icom::CivMode::Lsb)
                          && written[1] >= 1,
                      "baseline RTTY: rewriting published DIGL mutates RTTY into LSB-D on the wire");
            }

            icom::IcomCivBackendTestAccess::teardown(backend);
        }
    }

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
    testAllIcomModelsWireAudit();

    std::printf("\nradiocert_tune_proof_test: %d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
