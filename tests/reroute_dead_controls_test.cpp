#include "FlexCommandTestSupport.h"
// Controls that were silently dead on a radio with no Flex command plane
// (HL2, ANAN, Icom, RTL), although the radio could do what they ask through a
// path another control already uses. Each case below pins one reroute or one
// refusal at the model/seam level, against a backend with NO command plane and
// a call log in place of hardware.
//
// The Flex half of every change is pinned too, as wire text: where a caller
// used to write `slice set ...` by hand and now calls a SliceModel setter, the
// setter's output -- commandReady, plus the receive intents a real FlexBackend
// encodes -- is compared with the exact strings the hand written version
// produced. That is the claim "a Flex sees the same commands",
// checked rather than asserted -- with one deliberate exception, pinned as
// such: a net filter stored with positive lower-sideband edges is now mirrored
// by setFilterWidth() before it is sent.
//
// Socket-free: an injected stub backend, an unopened RadioConnection where a
// command plane has to exist, and no transport, DSP or radio of any kind.
// Nothing is keyed.

#include "ModelControlWireSpy.h"
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AutomationServer.h"
#include "core/BandStackSettings.h"
#include "core/RigctlProtocol.h"
#include "core/SmartCatProtocol.h"
#include "core/TciProtocol.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/MeterDef.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/RadioConnection.h"
#include "models/EqualizerModel.h"
#include "models/MeterModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"

#include <QCoreApplication>
#include <QDirIterator>
#include <QFile>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStringList>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <vector>

namespace AetherSDR {
class RerouteDeadControlsTestAccess
{
public:
    // An unopened RadioConnection: no socket, no thread, no peer. Its presence
    // is exactly what hasCommandPlane() asks about.
    static void useCommandPlane(RadioModel& radio, RadioConnection* connection)
    {
        FlexCommandTestAccess::inject(radio, connection);
    }
};

// handleLine() is private; AutomationServer befriends this name for its tests.
class AutomationServerTestAccess
{
public:
    static QJsonObject handleLine(AutomationServer& server, const QByteArray& line)
    {
        return server.handleLine(line, nullptr);
    }
};
} // namespace AetherSDR

using namespace AetherSDR;

namespace {

int g_failed = 0;

void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) {
        ++g_failed;
    }
}

// The HL2's shape where it matters: no command plane, host noise blanker, no
// radio-side DSP, no AM carrier control. Individual cases flip one field.
class LoggingBackend final : public InertSessionBackend<IRadioBackend>
{
public:
    RadioCapabilities caps;
    ReceiveControlPolicy policy{ReceiveControlPolicy::Optimistic};
    bool connected{true};

    struct Agc { int slice; QString mode; int threshold; };
    struct Toggle { int slice; bool on; int level; };
    std::vector<Agc> agc;
    std::vector<Toggle> nb;
    std::vector<Toggle> nr;
    std::vector<Toggle> anf;
    std::vector<Toggle> apf;
    std::vector<Toggle> filter;   // on unused; level = low, stored twice below
    std::vector<int> filterHigh;

    LoggingBackend()
    {
        caps.hasRadioSideDsp = false;
        caps.hasHostNoiseBlanker = true;
        caps.hasAmCarrierLevel = false;
    }

    RadioCapabilities capabilities() const override { return caps; }
    ReceiveControlPolicy receiveControlPolicy() const override { return policy; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override { connected = false; }
    bool isConnected() const override { return connected; }
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int s, int lo, int hi) override
    {
        filter.push_back({s, true, lo});
        filterHigh.push_back(hi);
    }
    void setSliceAgc(int s, const QString& mode, int threshold) override
    {
        agc.push_back({s, mode, threshold});
    }
    // Records the kind as the bool every other consumer of this seam reads:
    // anything but Off is on. These rows assert the intent reaches the backend,
    // not which of the two blankers it picked.
    void setSliceNoiseBlanker(int s, NoiseBlankerKind kind, int level,
                              NoiseBlankerFill fill) override
    {
        Q_UNUSED(fill);
        nb.push_back({s, kind != NoiseBlankerKind::Off, level});
    }
    void setSliceNoiseReduction(int s, bool on, int level) override { nr.push_back({s, on, level}); }
    void setSliceAutoNotch(int s, bool on) override { anf.push_back({s, on, 0}); }
    // AGC and filter intents reach the backend as requests (#5904). The base
    // adapters log them through setSliceAgc/setSliceFilter above; a
    // Flex-shaped case also has a real FlexBackend encode them as wire text.
    void requestSliceFilter(int s, const SliceFilterRequest& r) override
    {
        if (flex) flex->requestSliceFilter(s, r);
        IRadioBackend::requestSliceFilter(s, r);
    }
    void requestSliceAgc(int s, const SliceAgcRequest& r) override
    {
        if (flex) flex->requestSliceAgc(s, r);
        IRadioBackend::requestSliceAgc(s, r);
    }
    std::vector<Toggle> squelch;
    ReceiveDispatch requestSliceSquelch(int s, const SliceSquelchRequest& r) override
    {
        squelch.push_back({s, r.enabled, r.level});
        return ReceiveDispatch::Dispatched;
    }
    std::unique_ptr<FlexBackend> flex;
    ReceiveDispatch requestSliceDsp(int s, const SliceDspRequest& r) override
    {
        if (flex) { return flex->requestSliceDsp(s, r); }
        switch (r.feature) {
        case SliceDspRequest::Feature::Nb:
            setSliceNoiseBlanker(s, r.requestedBlanker(), r.level, r.fill); break;
        case SliceDspRequest::Feature::Nr: setSliceNoiseReduction(s, r.enabled, r.level); break;
        case SliceDspRequest::Feature::Anf: setSliceAutoNotch(s, r.enabled); break;
        case SliceDspRequest::Feature::Apf: apf.push_back({s, r.enabled, r.level}); break;
        default: return ReceiveDispatch::Unsupported;
        }
        return ReceiveDispatch::Dispatched;
    }
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&,
                   const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
};

struct Fixture {
    RadioModel radio;
    LoggingBackend* backend{nullptr};
    SliceModel* slice{nullptr};

    explicit Fixture(void (*configure)(RadioCapabilities&) = nullptr,
                     ReceiveControlPolicy policy = ReceiveControlPolicy::Optimistic)
    {
        auto owned = std::make_unique<LoggingBackend>();
        backend = owned.get();
        backend->policy = policy;
        if (configure) {
            configure(backend->caps);
        }
        radio.setBackendForTest(std::move(owned), QStringLiteral("reroute-test"));
        // A pan first, so the slice's first delta lands on a pane that exists;
        // the first delta then materialises the slice through the production
        // non-Flex path, with every seam intent it wires.
        const QString opaquePan = QStringLiteral("reroute/pan0");
        emit backend->panCenterBandwidthChanged(opaquePan, 14.2, 0.1);
        SliceDelta delta;
        delta.panId = opaquePan;
        delta.frequency = 14.2;
        delta.mode = QStringLiteral("USB");
        delta.filterLow = 100;
        delta.filterHigh = 2900;
        delta.inUse = true;
        emit backend->sliceChanged(0, delta);
        slice = radio.slice(0);
        if (!slice) {
            std::fprintf(stderr, "FATAL: the non-Flex slice was not materialised\n");
            std::exit(2);
        }
    }
};

// The Flex wire text in send order: the slice's commandReady and the receive
// intents a real FlexBackend encodes through its slice sink.
struct FlexWire {
    QStringList lines;
    explicit FlexWire(Fixture& f)
    {
        f.backend->flex = std::make_unique<FlexBackend>();
        f.backend->flex->setSliceCommandSinkForTest(
            [this](const QString& c) { lines.append(c); });
        QObject::connect(f.slice, &SliceModel::commandReady,
                         [this](const QString& c) { lines.append(c); });
    }
};

QStringList wireOf(const QList<QList<QVariant>>& spy)
{
    QStringList out;
    for (const QList<QVariant>& args : spy) {
        out << args.at(0).toString();
    }
    return out;
}

// ── Row 2, 14 (step half) and the RX applet STEP: a client-owned step ──────

void testStepIsClientOwnedWithoutCommandPlane()
{
    Fixture f;
    QSignalSpy dropped(&f.radio, &RadioModel::commandDropped);
    QSignalSpy stepChanged(f.slice, &SliceModel::stepChanged);
    check(!f.radio.hasCommandPlane(), "step: the fixture has no command plane");
    check(f.radio.applyClientOwnedSliceStep(0, 500),
          "step: handled on the client when there is no command plane");
    check(f.slice->stepHz() == 500, "step: the slice's step is the one asked for");
    check(stepChanged.size() == 1,
          "step: stepChanged fires, which the RX applet and tuning wheel follow");
    check(dropped.isEmpty(), "step: nothing is dropped, so no false 'unsupported' notice");
}

void testStepStaysRadioOwnedWithCommandPlane()
{
    Fixture f;
    RadioConnection unopened;
    RerouteDeadControlsTestAccess::useCommandPlane(f.radio, &unopened);
    const int before = f.slice->stepHz();
    check(f.radio.hasCommandPlane(), "step/flex: the fixture has a command plane");
    check(!f.radio.applyClientOwnedSliceStep(0, 500),
          "step/flex: declined, so the caller sends its wire text as before");
    check(f.slice->stepHz() == before,
          "step/flex: the client does not assert a radio-owned step (Principle II)");
    RerouteDeadControlsTestAccess::useCommandPlane(f.radio, nullptr);
}

void testRigctlSetTsReachesTheSlice()
{
    Fixture f;
    QSignalSpy dropped(&f.radio, &RadioModel::commandDropped);
    RigctlProtocol port(&f.radio);
    port.setSliceIndex(0);
    const QString reply = port.handleLine(QStringLiteral("\\set_ts 1000")).trimmed();
    QCoreApplication::processEvents();   // set_ts applies on a queued hop
    check(reply == QLatin1String("RPRT 0"), "CAT set_ts: answered RPRT 0");
    check(f.slice->stepHz() == 1000,
          "CAT set_ts: the slice step is what the client asked for (was: dropped)");
    check(dropped.isEmpty(), "CAT set_ts: no command was dropped");
    const QString readBack = port.handleLine(QStringLiteral("\\get_ts")).trimmed();
    check(readBack == QLatin1String("1000"), "CAT get_ts reads back the step set_ts set");
}

void testRigctlSetTsRefusesZero()
{
    // Hamlib's step is a positive number of Hz; the 0 in `set_ts ?` is its
    // RIG_TS_ANY marker ("any step"), not a step. set_ts 0 used to answer
    // RPRT 0 and, without a command plane, change nothing.
    Fixture f;
    RigctlProtocol port(&f.radio);
    port.setSliceIndex(0);
    f.radio.applyClientOwnedSliceStep(0, 250);
    const QString reply = port.handleLine(QStringLiteral("\\set_ts 0")).trimmed();
    QCoreApplication::processEvents();
    check(reply == QLatin1String("RPRT -1"), "CAT set_ts 0: refused as RIG_EINVAL (was: RPRT 0)");
    check(f.slice->stepHz() == 250, "CAT set_ts 0: the step is unchanged");
}

// ── Rows 3, 4, 8: the radio's own NR / ANF ─────────────────────────────────

void testRadioNrAndAnfRefuseWithoutRadioDsp()
{
    Fixture f;
    check(!f.radio.radioSideNoiseReductionAvailable(f.slice->mode()),
          "NR: a radio with no radio-side DSP reports none (nr_cycle skips its NR step)");
    check(!f.radio.requestRadioNoiseReduction(f.slice, true),
          "NR: a MIDI/controller request is refused, for the caller to announce");
    check(!f.slice->nrOn(), "NR: the model is not marked on (no phantom 'NR on')");
    check(f.backend->nr.empty(), "NR: nothing reached the seam");
    check(!f.radio.requestRadioAutoNotch(f.slice, true), "ANF: refused the same way");
    check(!f.slice->anfOn() && f.backend->anf.empty(), "ANF: no phantom, nothing sent");
    // A momentary MIDI button sends 0 on release: OFF is already true, so it
    // is accepted rather than announced as unsupported a second time.
    check(f.radio.requestRadioNoiseReduction(f.slice, false) && !f.slice->nrOn(),
          "NR: OFF is accepted (no second notice on a button release)");
    check(f.radio.requestRadioAutoNotch(f.slice, false) && !f.slice->anfOn(),
          "ANF: OFF is accepted the same way");
}

void testRadioNrAndAnfRouteWhereTheRadioHasThem()
{
    // Icom's shape: radio-side NR and ANF behind seam verbs.
    Fixture f([](RadioCapabilities& c) { c.hasRadioSideDsp = true; });
    check(f.radio.radioSideNoiseReductionAvailable(f.slice->mode()), "NR/icom: available");
    check(f.radio.requestRadioNoiseReduction(f.slice, true), "NR/icom: accepted");
    check(f.slice->nrOn() && f.backend->nr.size() == 1 && f.backend->nr.back().on,
          "NR/icom: reaches setSliceNoiseReduction");
    check(f.radio.requestRadioAutoNotch(f.slice, true), "ANF/icom: accepted");
    check(f.backend->anf.size() == 1 && f.backend->anf.back().on,
          "ANF/icom: reaches setSliceAutoNotch");
}

void testAnfStillReachesTheDemoCommandPlane()
{
    // Demo's shape retains ANF availability without radio-side NR. The intent
    // reaches the typed adapter; the receive-contract test pins its generator.
    Fixture f;
    RadioConnection unopened;
    RerouteDeadControlsTestAccess::useCommandPlane(f.radio, &unopened);
    QSignalSpy intent(f.slice, &SliceModel::receiveDspRequested);
    check(f.radio.requestRadioAutoNotch(f.slice, true),
          "ANF/demo: remains available");
    check(intent.size() == 1
              && qvariant_cast<SliceDspRequest>(intent.first().at(0)).feature == SliceDspRequest::Feature::Anf
              && qvariant_cast<SliceDspRequest>(intent.first().at(0)).enabled
              && f.backend->anf.size() == 1 && f.backend->anf.back().on,
          "ANF/demo: typed enable reaches the backend without a legacy wire path");
    check(!f.radio.requestRadioNoiseReduction(f.slice, true) && !f.slice->nrOn(),
          "NR/demo: still refused, no phantom");
    RerouteDeadControlsTestAccess::useCommandPlane(f.radio, nullptr);
}

// The remote-control surfaces reach SliceModel::setNr/setAnf too: CAT
// (rigctld set_func, SmartSDR-CAT ZZNR/NR/NT), TCI and the automation bridge.
// Each refuses ON in its own protocol's terms where the radio has no
// radio-side NR/ANF, leaving no phantom "on"; OFF, already the truth there, is
// answered as before; and a radio that has them is unchanged.
void testRemoteSurfacesRefuseRadioNrAndAnfWithoutRadioDsp()
{
    Fixture f;
    auto noPhantom = [&f]() {
        QCoreApplication::processEvents();   // rigctl/TCI apply on a queued hop
        auto anyOn = [](const std::vector<LoggingBackend::Toggle>& log) {
            return std::any_of(log.begin(), log.end(),
                               [](const LoggingBackend::Toggle& t) { return t.on; });
        };
        return !f.slice->nrOn() && !f.slice->anfOn()
            && !anyOn(f.backend->nr) && !anyOn(f.backend->anf);
    };

    RigctlProtocol rig(&f.radio);
    rig.setSliceIndex(0);
    check(rig.handleLine(QStringLiteral("\\set_func NR 1")).trimmed() == QLatin1String("RPRT -11"),
          "remote/rigctl: set_func NR 1 answers RIG_ENAVAIL (was: RPRT 0)");
    check(rig.handleLine(QStringLiteral("\\set_func ANF 1")).trimmed() == QLatin1String("RPRT -11"),
          "remote/rigctl: set_func ANF 1 answers RIG_ENAVAIL");
    check(noPhantom(), "remote/rigctl: no phantom NR/ANF, no ON reached the seam");
    check(rig.handleLine(QStringLiteral("\\set_func NR 0")).trimmed() == QLatin1String("RPRT 0"),
          "remote/rigctl: set_func NR 0 is still answered RPRT 0");

    TciProtocol tci(&f.radio);
    (void)tci.handleCommand(QStringLiteral("rx_nr_enable:0,true"));
    check(tci.pendingNotification() == QLatin1String("rx_nr_enable:0,false;"),
          "remote/TCI: rx_nr_enable true is answered with the truth, false");
    (void)tci.handleCommand(QStringLiteral("rx_anf_enable:0,true"));
    check(tci.pendingNotification() == QLatin1String("rx_anf_enable:0,false;"),
          "remote/TCI: rx_anf_enable true is answered with the truth, false");
    check(noPhantom(), "remote/TCI: no phantom NR/ANF, no ON reached the seam");

    SmartCatProtocol cat(&f.radio, 0);
    check(cat.processCommand(QStringLiteral("ZZNR1")) == QLatin1String("?;"),
          "remote/SmartCAT: ZZNR1 refused with ?;");
    check(cat.processCommand(QStringLiteral("NR1")) == QLatin1String("?;"),
          "remote/SmartCAT: NR1 refused with ?;");
    check(cat.processCommand(QStringLiteral("NT1")) == QLatin1String("?;"),
          "remote/SmartCAT: NT1 refused with ?;");
    check(noPhantom(), "remote/SmartCAT: no phantom NR/ANF, no ON reached the seam");
    check(cat.processCommand(QStringLiteral("NR0")).isEmpty(),
          "remote/SmartCAT: NR0 is accepted as before");

    AutomationServer bridge;
    bridge.setRadioModel(&f.radio);
    const QJsonObject nr =
        AutomationServerTestAccess::handleLine(bridge, QByteArrayLiteral("slice dsp nr on"));
    const QJsonObject anf =
        AutomationServerTestAccess::handleLine(bridge, QByteArrayLiteral("slice dsp anf on"));
    check(!nr.value(QStringLiteral("ok")).toBool() && !anf.value(QStringLiteral("ok")).toBool(),
          "remote/bridge: slice dsp nr|anf on is refused");
    check(noPhantom(), "remote/bridge: no phantom NR/ANF, no ON reached the seam");
}

void testRemoteSurfacesStillReachRadioNrWhereItExists()
{
    Fixture f([](RadioCapabilities& c) { c.hasRadioSideDsp = true; });
    RigctlProtocol rig(&f.radio);
    rig.setSliceIndex(0);
    check(rig.handleLine(QStringLiteral("\\set_func NR 1")).trimmed() == QLatin1String("RPRT 0"),
          "remote/icom: set_func NR 1 accepted");
    TciProtocol tci(&f.radio);
    (void)tci.handleCommand(QStringLiteral("rx_anf_enable:0,true"));
    check(tci.pendingNotification() == QLatin1String("rx_anf_enable:0,true;"),
          "remote/icom: TCI rx_anf_enable accepted as before");
    QCoreApplication::processEvents();
    check(f.slice->nrOn() && !f.backend->nr.empty() && f.backend->nr.back().on,
          "remote/icom: NR reaches setSliceNoiseReduction");
    check(f.slice->anfOn() && !f.backend->anf.empty() && f.backend->anf.back().on,
          "remote/icom: ANF reaches setSliceAutoNotch");
}

// ── APF on rigctld and TCI: the APF control actions' rule ───────────────────
// APF ON, and a rigctld APF level, need the radio's peaking filter and a CW
// slice. A refusal leaves the slice alone: rigctld answers RIG_ENAVAIL, TCI
// tells peers the slice's real state. OFF is accepted everywhere.

void setMode(Fixture& f, const char* mode)
{
    SliceDelta delta;
    delta.mode = QString::fromLatin1(mode);
    emit f.backend->sliceChanged(0, delta);
    if (f.slice->mode() != delta.mode) {
        std::fprintf(stderr, "FATAL: the slice did not take mode %s\n", mode);
        std::exit(2);
    }
}

void expectApfRefused(Fixture& f, const char* label)
{
    const QString l = QString::fromLatin1(label);
    const int level = f.slice->apfLevel();
    RigctlProtocol rig(&f.radio);
    rig.setSliceIndex(0);
    check(rig.handleLine(QStringLiteral("\\set_func APF 1")).trimmed() == QLatin1String("RPRT -11"),
          qPrintable(l + QStringLiteral(": rigctl set_func APF 1 answers RIG_ENAVAIL")));
    check(rig.handleLine(QStringLiteral("\\set_level APF 0.8")).trimmed() == QLatin1String("RPRT -11"),
          qPrintable(l + QStringLiteral(": rigctl set_level APF answers RIG_ENAVAIL")));
    TciProtocol tci(&f.radio);
    (void)tci.handleCommand(QStringLiteral("rx_apf_enable:0,true"));
    check(tci.pendingNotification() == QLatin1String("rx_apf_enable:0,false;"),
          qPrintable(l + QStringLiteral(": TCI rx_apf_enable true is answered with the real state, false")));
    QCoreApplication::processEvents();   // rigctl/TCI apply on a queued hop
    check(!f.slice->apfOn() && f.slice->apfLevel() == level && f.backend->apf.empty(),
          qPrintable(l + QStringLiteral(": APF stays off at its level, nothing reached the seam")));
    check(rig.handleLine(QStringLiteral("\\set_func APF 0")).trimmed() == QLatin1String("RPRT 0"),
          qPrintable(l + QStringLiteral(": rigctl set_func APF 0 is still answered RPRT 0")));
    (void)tci.handleCommand(QStringLiteral("rx_apf_enable:0,false"));
    check(tci.pendingNotification() == QLatin1String("rx_apf_enable:0,false;"),
          qPrintable(l + QStringLiteral(": TCI rx_apf_enable false is still accepted")));
}

void testRemoteSurfacesRefuseApfWhereUnavailable()
{
    Fixture noFilter;   // Icom's and the demo's shape: no peaking filter
    setMode(noFilter, "CW");
    expectApfRefused(noFilter, "APF/no filter, CW");

    Fixture notCw([](RadioCapabilities& c) { c.hasAudioPeakingFilter = true; });
    expectApfRefused(notCw, "APF/filter, USB");
}

void testRemoteSurfacesReachApfInCw()
{
    Fixture f([](RadioCapabilities& c) { c.hasAudioPeakingFilter = true; });
    setMode(f, "CW");
    RigctlProtocol rig(&f.radio);
    rig.setSliceIndex(0);
    check(rig.handleLine(QStringLiteral("\\set_func APF 1")).trimmed() == QLatin1String("RPRT 0"),
          "APF/CW: rigctl set_func APF 1 accepted");
    check(rig.handleLine(QStringLiteral("\\set_level APF 0.8")).trimmed() == QLatin1String("RPRT 0"),
          "APF/CW: rigctl set_level APF accepted");
    QCoreApplication::processEvents();
    check(f.slice->apfOn() && f.slice->apfLevel() == 80
              && !f.backend->apf.empty() && f.backend->apf.back().on,
          "APF/CW: on at level 80, and the intent reached the seam");
    TciProtocol tci(&f.radio);
    (void)tci.handleCommand(QStringLiteral("rx_apf_enable:0,true"));
    check(tci.pendingNotification() == QLatin1String("rx_apf_enable:0,true;"),
          "APF/CW: TCI rx_apf_enable true accepted as before");

    // Leaving CW keeps the slice's APF state; a refused ON reports it as it is.
    QCoreApplication::processEvents();
    const std::size_t sent = f.backend->apf.size();
    setMode(f, "USB");
    (void)tci.handleCommand(QStringLiteral("rx_apf_enable:0,true"));
    check(tci.pendingNotification() == QLatin1String("rx_apf_enable:0,true;"),
          "APF/USB: a refused TCI ON reports the slice's real state, still on");
    check(rig.handleLine(QStringLiteral("\\set_func APF 1")).trimmed() == QLatin1String("RPRT -11"),
          "APF/USB: rigctl set_func APF 1 answers RIG_ENAVAIL");
    QCoreApplication::processEvents();
    check(f.backend->apf.size() == sent, "APF/USB: nothing more reached the seam");
}

// MainWindow cannot be built here, so its controller paths are pinned from
// source: each HID/FlexControl APF branch asks the rule before it writes.
void testControllerApfBranchesAskTheRule()
{
    QFile file(QStringLiteral(AETHER_SOURCE_DIR "/src/gui/MainWindow_Controllers.cpp"));
    const bool opened = file.open(QIODevice::ReadOnly | QIODevice::Text);
    check(opened, "controllers: MainWindow_Controllers.cpp is readable");
    const QString text = opened ? QString::fromUtf8(file.readAll()) : QString();
    int branches = 0;
    int gated = 0;
    for (const QString& marker : {QStringLiteral("== \"ToggleApf\""),
                                  QStringLiteral("== \"WheelApf\"")}) {
        for (qsizetype at = text.indexOf(marker); at >= 0;
             at = text.indexOf(marker, at + marker.size())) {
            const qsizetype end = text.indexOf(QStringLiteral("} else if ("), at);
            const QString body = text.mid(at, end < 0 ? -1 : end - at);
            const qsizetype gate = body.indexOf(QStringLiteral("apfActionAvailable("));
            const qsizetype write = body.indexOf(QStringLiteral("->setApf"));
            ++branches;
            if (gate >= 0 && write > gate) {
                ++gated;
            } else {
                std::printf("       ungated APF branch at offset %lld\n",
                            static_cast<long long>(at));
            }
        }
    }
    check(branches == 3, "controllers: the three APF dispatch branches are found");
    check(gated == branches, "controllers: each asks apfActionAvailable before writing APF");
}

// TCI sql_enable and sql_level each send the pair, applied on a queued hop. A
// client that sends both in one burst must not have the second command read
// the slice's old value for the first one's half and undo it (#6172).
// sql_level is spec dB; this backend publishes no scale, so -160 + level maps
// it: -130 dB is level 30, -125 dB level 35, -110 dB level 50.
void testTciSquelchBurstKeepsBothHalves()
{
    Fixture f;
    TciProtocol tci(&f.radio);
    (void)tci.handleCommand(QStringLiteral("sql_enable:0,true"));
    (void)tci.handleCommand(QStringLiteral("sql_level:0,-130"));
    QCoreApplication::processEvents();
    const auto& sent = f.backend->squelch;
    check(!sent.empty() && sent.back().on && sent.back().level == 30,
          "TCI: sql_enable true then sql_level -130 dB in one burst requests on at 30");
    check(std::all_of(sent.begin(), sent.end(),
                      [](const LoggingBackend::Toggle& t) { return t.on; }),
          "TCI: no request in that burst turns squelch off");

    f.backend->squelch.clear();
    (void)tci.handleCommand(QStringLiteral("sql_level:0,-125"));
    (void)tci.handleCommand(QStringLiteral("sql_enable:0,false"));
    QCoreApplication::processEvents();
    check(!sent.empty() && !sent.back().on && sent.back().level == 35,
          "TCI: sql_level -125 dB then sql_enable false in one burst keeps level 35");

    // The held half ends with its burst: a later command reads the slice again.
    f.backend->squelch.clear();
    const bool sliceOn = f.slice->receiveSquelchOn();
    (void)tci.handleCommand(QStringLiteral("sql_level:0,-110"));
    QCoreApplication::processEvents();
    check(!sent.empty() && sent.back().on == sliceOn && sent.back().level == 50,
          "TCI: a lone sql_level after the burst uses the slice's own enable");
}

// ── Row 5: AM carrier ───────────────────────────────────────────────────────

void testAmCarrierFollowsTheCapability()
{
    {
        Fixture f;
        ModelControlWireSpy wire(&f.radio.transmitModel());
        const int before = f.radio.transmitModel().amCarrierLevel();
        check(!f.radio.requestAmCarrierLevel(before == 30 ? 31 : 30),
              "AM carrier: refused on a radio that declares no AM carrier control");
        check(f.radio.transmitModel().amCarrierLevel() == before && wire.isEmpty(),
              "AM carrier: no optimistic value, no wire text");
    }
    {
        Fixture f([](RadioCapabilities& c) { c.hasAmCarrierLevel = true; });
        ModelControlWireSpy wire(&f.radio.transmitModel());
        check(f.radio.requestAmCarrierLevel(30), "AM carrier/flex: accepted where declared");
        check(wireOf(wire) == QStringList{QStringLiteral("transmit set am_carrier=30")},
              "AM carrier/flex: the same wire text as before");
    }
}

// ── Row 6: graphic EQ ───────────────────────────────────────────────────────

void testGraphicEqIsNotReportedAsUnsupported()
{
    Fixture f;
    QSignalSpy dropped(&f.radio, &RadioModel::commandDropped);
    QSignalSpy txState(&f.radio.equalizerModel(), &EqualizerModel::txStateChanged);
    f.radio.equalizerModel().setTxEnabled(true);
    f.radio.equalizerModel().setTxBand(EqualizerModel::B1k, 5);
    check(f.radio.equalizerModel().txBand(EqualizerModel::B1k) == 5,
          "EQ: the model holds the band a MIDI knob set");
    check(txState.size() == 2,
          "EQ: txStateChanged fires, which drives the ClientEq mapping");
    check(dropped.isEmpty(),
          "EQ: the Flex `eq` text is not sent into a drop that says 'unsupported'");
}

// ── Row 11: the S-meter's TX Level face ─────────────────────────────────────

MeterDef txMeter(int index, const char* name)
{
    MeterDef d;
    d.index = index;
    d.source = QStringLiteral("TX");
    d.name = QString::fromLatin1(name);
    d.unit = QStringLiteral("dBFS");
    d.low = -100.0;
    d.high = 0.0;
    return d;
}

void testLevelFaceReadsMicPeakWhereThereIsNoMicMeter()
{
    MeterModel hl2;
    hl2.defineMeter(txMeter(6, "MICPEAK"));   // Hl2Backend's meter 6, and no MIC
    check(!hl2.hasMicLevelMeter() && hl2.hasMicPeakMeter(),
          "S-meter: the HL2 shape defines MICPEAK only");
    check(hl2.transmitLevelFaceValue(-50.0f, -12.5f) == -12.5f,
          "S-meter: the Level face reads MICPEAK there (was: pinned at -50)");

    MeterModel flex;
    flex.defineMeter(txMeter(20, "MICPEAK"));
    flex.defineMeter(txMeter(21, "MIC"));
    check(flex.transmitLevelFaceValue(-31.0f, -12.5f) == -31.0f,
          "S-meter/flex: a radio defining MIC still shows MIC");

    MeterModel none;
    check(none.transmitLevelFaceValue(-50.0f, -12.5f) == -50.0f,
          "S-meter: a radio with neither meter is unchanged");
}

// Every consumer of micMetersChanged shows a "transmit level": the S-meter's
// Level face, the VFO SmartMTR, the Phone/CW Level gauge and TCI tx_sensors.
// They must agree, so each has to pass the level through the one helper. Read
// as source text because the three GUI consumers are lambdas in MainWindow,
// which this test cannot construct; a new consumer that forgets the helper
// fails here too.
void testEveryTransmitLevelConsumerUsesTheHelper()
{
    const QString marker = QStringLiteral("&MeterModel::micMetersChanged");
    int consumers = 0;
    int usingHelper = 0;
    QDirIterator it(QStringLiteral(AETHER_SOURCE_DIR "/src"), {QStringLiteral("*.cpp")},
                    QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            continue;
        }
        const QString text = QString::fromUtf8(file.readAll());
        for (qsizetype at = text.indexOf(marker); at >= 0;
             at = text.indexOf(marker, at + marker.size())) {
            const qsizetype end = text.indexOf(QStringLiteral("});"), at);
            const QString body = text.mid(at, end < 0 ? -1 : end - at);
            ++consumers;
            if (body.contains(QStringLiteral("transmitLevelFaceValue("))) {
                ++usingHelper;
            } else {
                std::printf("       no transmitLevelFaceValue in the consumer at %s\n",
                            qPrintable(path));
            }
        }
    }
    check(consumers >= 4, "level face: the four micMetersChanged consumers are found");
    check(consumers == usingHelper,
          "level face: every consumer shows MICPEAK where there is no MIC (VFO, Phone/CW, TCI too)");
}

// ── Rows 12/13: band-stack bookmark recall ──────────────────────────────────

BandStackEntry bookmark()
{
    BandStackEntry e;
    e.frequencyMhz = 14.2;
    e.mode = QStringLiteral("USB");
    e.agcMode = QStringLiteral("fast");
    e.agcThreshold = 70;
    e.nbOn = true;
    e.nbLevel = 30;
    e.nrOn = true;
    e.nrLevel = 40;
    return e;
}

void testBandStackRecallReachesTheSeam()
{
    Fixture f;
    QSignalSpy dropped(&f.radio, &RadioModel::commandDropped);
    f.radio.recallBandStack(f.slice, bookmark(), [](SliceModel*, double) {});
    check(!f.backend->agc.empty() && f.backend->agc.back().mode == QLatin1String("fast")
              && f.backend->agc.back().threshold == 70,
          "band stack: AGC mode and threshold reach setSliceAgc (was: dropped)");
    check(!f.backend->nb.empty() && f.backend->nb.back().on && f.backend->nb.back().level == 30,
          "band stack: NB on and level reach setSliceNoiseBlanker (was: dropped)");
    check(f.backend->nr.empty() && !f.slice->nrOn(),
          "band stack: NR is not planted on a radio with no radio-side NR");
    check(dropped.isEmpty(), "band stack: nothing dropped, no false notice");
}

void testBandStackRecallWritesTheSameFlexWireText()
{
    // Radio-side DSP declared, as a Flex does. Compare what a Flex receives
    // with the text the recall used to write by hand, in the order it wrote it.
    Fixture f([](RadioCapabilities& c) { c.hasRadioSideDsp = true; });
    FlexWire wire(f);
    f.radio.recallBandStack(f.slice, bookmark(), [](SliceModel*, double) {});
    const QStringList expected{
        QStringLiteral("slice set 0 agc_mode=fast"),
        QStringLiteral("slice set 0 agc_threshold=70"),
        QStringLiteral("slice set 0 nb=1"),
        QStringLiteral("slice set 0 nb_level=30"),
        QStringLiteral("slice set 0 nr=1"),
        QStringLiteral("slice set 0 nr_level=40"),
    };
    check(wire.lines == expected,
          "band stack/flex: byte-for-byte the wire text the hand-written recall sent");

    // And a recall that matches the slice sends nothing, as before.
    wire.lines.clear();
    f.radio.recallBandStack(f.slice, bookmark(), [](SliceModel*, double) {});
    check(wire.lines.isEmpty(), "band stack/flex: an already-matching recall sends no slice settings");
}

void testBandStackRecallLeavesTheKiwiAgcAlone()
{
    // While KiwiSDR external receive audio replaces a slice, SliceModel's AGC
    // setters write the KiwiSDR AGC. The bookmark holds the RADIO's AGC, so the
    // recall routes that AGC directly to the radio through the typed backend.
    Fixture f([](RadioCapabilities& c) { c.hasRadioSideDsp = true; });
    f.slice->setExternalReceiveAudioReplacementMute(true);
    const QString kiwiMode = f.slice->receiveAgcMode();
    const int kiwiThreshold = f.slice->receiveAgcThreshold();
    f.backend->agc.clear();
    FlexWire wire(f);
    f.radio.recallBandStack(f.slice, bookmark(), [](SliceModel*, double) {});
    check(f.slice->receiveAgcMode() == kiwiMode
              && f.slice->receiveAgcThreshold() == kiwiThreshold,
          "band stack/kiwi: the KiwiSDR AGC is not overwritten with the radio's");
    check(f.backend->agc.size() == 2 && f.backend->agc.front().mode == QLatin1String("fast")
              && f.backend->agc.back().threshold == 70,
          "band stack/kiwi: the bookmark AGC reaches the radio backend");
    const QStringList expected{
        QStringLiteral("slice set 0 agc_mode=fast"),
        QStringLiteral("slice set 0 agc_threshold=70"),
        QStringLiteral("slice set 0 nb=1"),
        QStringLiteral("slice set 0 nb_level=30"),
        QStringLiteral("slice set 0 nr=1"),
        QStringLiteral("slice set 0 nr_level=40"),
    };
    check(wire.lines == expected, "band stack/kiwi: radio AGC precedes NB and NR on the wire");
}

// ── Rows 3, 4, 8, 12/13: NR / ANF from a receive-DSP record, by mode ────────

void declareHostNrAndAnf(RadioCapabilities& caps)
{
    caps.receiveDspControl = ReceiveDspControl{
        {QStringLiteral("USB"), QStringLiteral("AM")},
        {ReceiveDspControl::Feature::Nr, ReceiveDspControl::Feature::Anf},
        {{ReceiveDspControl::Feature::Nr, {QStringLiteral("USB")}},
         {ReceiveDspControl::Feature::Anf, {QStringLiteral("USB")}}}};
}

void expectNrAndAnfOnEverySurface(Fixture& f, bool accepted, const char* label)
{
    enum class Feature { Nr, Anf };
    const auto expect = [&f, accepted, label](Feature feature, const char* surface,
                                              const auto& requestOn) {
        f.slice->setNr(false);
        f.slice->setAnf(false);
        f.backend->nr.clear();
        f.backend->anf.clear();
        const bool answered = requestOn();
        QCoreApplication::processEvents();
        const bool nr = feature == Feature::Nr;
        const auto& log = nr ? f.backend->nr : f.backend->anf;
        const bool on = nr ? f.slice->nrOn() : f.slice->anfOn();
        const bool applied = on == accepted
            && (accepted ? !log.empty() && log.back().on : log.empty());
        check(answered && applied, qPrintable(QStringLiteral("%1: %2")
            .arg(QString::fromLatin1(label), QString::fromLatin1(surface))));
    };

    expect(Feature::Nr, "controller NR", [&] {
        return f.radio.requestRadioNoiseReduction(f.slice, true) == accepted;
    });
    expect(Feature::Anf, "controller and shortcut ANF", [&] {
        return f.radio.requestRadioAutoNotch(f.slice, true) == accepted;
    });

    RigctlProtocol rig(&f.radio);
    rig.setSliceIndex(0);
    const QString rprt = accepted ? QStringLiteral("RPRT 0") : QStringLiteral("RPRT -11");
    expect(Feature::Nr, "rigctl set_func NR 1", [&] {
        return rig.handleLine(QStringLiteral("\\set_func NR 1")).trimmed() == rprt;
    });
    expect(Feature::Anf, "rigctl set_func ANF 1", [&] {
        return rig.handleLine(QStringLiteral("\\set_func ANF 1")).trimmed() == rprt;
    });

    TciProtocol tci(&f.radio);
    const QString state = accepted ? QStringLiteral("true;") : QStringLiteral("false;");
    expect(Feature::Nr, "TCI rx_nr_enable", [&] {
        (void)tci.handleCommand(QStringLiteral("rx_nr_enable:0,true"));
        return tci.pendingNotification() == QStringLiteral("rx_nr_enable:0,") + state;
    });
    expect(Feature::Anf, "TCI rx_anf_enable", [&] {
        (void)tci.handleCommand(QStringLiteral("rx_anf_enable:0,true"));
        return tci.pendingNotification() == QStringLiteral("rx_anf_enable:0,") + state;
    });

    SmartCatProtocol cat(&f.radio, 0);
    const QString reply = accepted ? QString() : QStringLiteral("?;");
    expect(Feature::Nr, "SmartCAT ZZNR1", [&] {
        return cat.processCommand(QStringLiteral("ZZNR1")) == reply;
    });
    expect(Feature::Nr, "SmartCAT NR1", [&] {
        return cat.processCommand(QStringLiteral("NR1")) == reply;
    });
    expect(Feature::Anf, "SmartCAT NT1", [&] {
        return cat.processCommand(QStringLiteral("NT1")) == reply;
    });

    AutomationServer bridge;
    bridge.setRadioModel(&f.radio);
    const auto bridgeOk = [&bridge](const QByteArray& line) {
        return AutomationServerTestAccess::handleLine(bridge, line)
            .value(QStringLiteral("ok")).toBool();
    };
    expect(Feature::Nr, "bridge slice dsp nr on", [&] {
        return bridgeOk(QByteArrayLiteral("slice dsp nr on")) == accepted;
    });
    expect(Feature::Anf, "bridge slice dsp anf on", [&] {
        return bridgeOk(QByteArrayLiteral("slice dsp anf on")) == accepted;
    });
}

void testReceiveDspRecordDecidesNrAndAnfInTheSliceMode()
{
    Fixture host(declareHostNrAndAnf);
    expectNrAndAnfOnEverySurface(host, true, "record, declared mode");
    setMode(host, "AM");
    expectNrAndAnfOnEverySurface(host, false, "record, undeclared mode");

    Fixture narrowed([](RadioCapabilities& c) {
        c.hasRadioSideDsp = true;
        c.receiveDspControl = ReceiveDspControl{
            {QStringLiteral("USB")}, {ReceiveDspControl::Feature::Agc}, {}};
    });
    RadioConnection unopened;
    RerouteDeadControlsTestAccess::useCommandPlane(narrowed.radio, &unopened);
    expectNrAndAnfOnEverySurface(narrowed, false, "record without NR/ANF over legacy flags");
    RerouteDeadControlsTestAccess::useCommandPlane(narrowed.radio, nullptr);
}

void testTciRefusalReportsTheSliceState()
{
    Fixture f(declareHostNrAndAnf);
    TciProtocol tci(&f.radio);
    const auto told = [&tci](const char* command) {
        (void)tci.handleCommand(QString::fromLatin1(command));
        QCoreApplication::processEvents();
        return tci.pendingNotification();
    };
    f.slice->setNr(true);
    f.slice->setAnf(true);
    setMode(f, "AM");
    check(told("rx_nr_enable:0,true") == QStringLiteral("rx_nr_enable:0,true;") && f.slice->nrOn(),
          "TCI: a refused NR ON tells peers NR is still set on the slice");
    check(told("rx_anf_enable:0,true") == QStringLiteral("rx_anf_enable:0,true;")
              && f.slice->anfOn(),
          "TCI: a refused ANF ON tells peers ANF is still set on the slice");
    check(told("rx_nr_enable:0,false") == QStringLiteral("rx_nr_enable:0,false;")
              && !f.slice->nrOn(),
          "TCI: NR OFF is accepted in a mode without NR");
    check(told("rx_anf_enable:0,false") == QStringLiteral("rx_anf_enable:0,false;")
              && !f.slice->anfOn(),
          "TCI: ANF OFF is accepted in a mode without ANF");
}

void testBandStackRecallRestoresNrInTheRecalledMode()
{
    const auto recalled = [](const char* from, const char* to, ReceiveControlPolicy policy) {
        Fixture f(declareHostNrAndAnf, policy);
        setMode(f, from);
        BandStackEntry entry = bookmark();
        entry.mode = QString::fromLatin1(to);
        f.radio.recallBandStack(f.slice, entry, [](SliceModel*, double) {});
        const auto& log = f.backend->nr;
        return std::any_of(log.begin(), log.end(),
                           [](const LoggingBackend::Toggle& t) { return t.on; })
            && std::any_of(log.begin(), log.end(), [&entry](const LoggingBackend::Toggle& t) {
                   return t.level == entry.nrLevel;
               });
    };
    check(recalled("USB", "USB", ReceiveControlPolicy::Optimistic),
          "band stack/record: NR and its level reach the seam in a declared mode");
    check(!recalled("AM", "AM", ReceiveControlPolicy::Optimistic),
          "band stack/record: NR stays out in an undeclared mode");
    check(recalled("AM", "USB", ReceiveControlPolicy::Confirmed),
          "band stack/record: the recalled mode decides before the radio confirms it");
    check(!recalled("USB", "AM", ReceiveControlPolicy::Confirmed),
          "band stack/record: a pending undeclared mode keeps NR out");
}

// ── Row 14 (filter half): a net's filter on Tune Now ────────────────────────

void testNetFilterReachesTheSeam()
{
    // tuneToNet now calls SliceModel::setFilterWidth instead of writing `filt`.
    Fixture f;
    FlexWire wire(f);
    f.slice->setFilterWidth(200, 2600);
    check(!f.backend->filter.empty() && f.backend->filter.back().level == 200
              && f.backend->filterHigh.back() == 2600,
          "net Tune Now: the filter reaches setSliceFilter (was: `filt` dropped)");
    check(wire.lines == QStringList{QStringLiteral("filt 0 200 2600")},
          "net Tune Now/flex: the same `filt` text a Flex received before");
}

void testNetFilterIsNormalisedForLowerSideband()
{
    // The one place the Flex wire text of this branch DIFFERS from before, on
    // purpose. A net preset can carry lower-sideband edges stored positive
    // (the pre-mirror convention, #3434). The hand-written `filt` sent them
    // as stored; setFilterWidth() mirrors them across the carrier first, the
    // same normalisation every other filter caller already gets. Canonical
    // (negative) LSB edges pass through unchanged.
    Fixture f;
    f.slice->setMode(QStringLiteral("LSB"));
    FlexWire wire(f);
    f.slice->setFilterWidth(100, 2900);
    check(wire.lines == QStringList{QStringLiteral("filt 0 -2900 -100")},
          "net Tune Now/LSB: positive stored edges are mirrored (raw text sent `filt 0 100 2900`)");
    check(f.slice->filterLow() == -2900 && f.slice->filterHigh() == -100,
          "net Tune Now/LSB: the model holds the canonical edges");
    check(!f.backend->filter.empty() && f.backend->filter.back().level == -2900
              && f.backend->filterHigh.back() == -100,
          "net Tune Now/LSB: the seam receives the canonical edges");

    wire.lines.clear();
    f.slice->setFilterWidth(-2700, -300);
    check(wire.lines == QStringList{QStringLiteral("filt 0 -2700 -300")},
          "net Tune Now/LSB: canonical edges are sent exactly as stored");
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-reroute-dead-controls-test"));
    qputenv("AETHER_AUTOMATION", "1");
    QCoreApplication app(argc, argv);
    check(profile.isValid(), "isolated settings profile is available");
    AppSettings::instance().load();

    testStepIsClientOwnedWithoutCommandPlane();
    testStepStaysRadioOwnedWithCommandPlane();
    testRigctlSetTsReachesTheSlice();
    testRigctlSetTsRefusesZero();
    testRadioNrAndAnfRefuseWithoutRadioDsp();
    testRadioNrAndAnfRouteWhereTheRadioHasThem();
    testAnfStillReachesTheDemoCommandPlane();
    testRemoteSurfacesRefuseRadioNrAndAnfWithoutRadioDsp();
    testRemoteSurfacesStillReachRadioNrWhereItExists();
    testRemoteSurfacesRefuseApfWhereUnavailable();
    testRemoteSurfacesReachApfInCw();
    testControllerApfBranchesAskTheRule();
    testTciSquelchBurstKeepsBothHalves();
    testAmCarrierFollowsTheCapability();
    testGraphicEqIsNotReportedAsUnsupported();
    testLevelFaceReadsMicPeakWhereThereIsNoMicMeter();
    testEveryTransmitLevelConsumerUsesTheHelper();
    testBandStackRecallReachesTheSeam();
    testBandStackRecallWritesTheSameFlexWireText();
    testBandStackRecallLeavesTheKiwiAgcAlone();
    testReceiveDspRecordDecidesNrAndAnfInTheSliceMode();
    testTciRefusalReportsTheSliceState();
    testBandStackRecallRestoresNrInTheRecalledMode();
    testNetFilterReachesTheSeam();
    testNetFilterIsNormalisedForLowerSideband();

    if (g_failed == 0) {
        std::printf("reroute_dead_controls_test: all checks passed\n");
        return 0;
    }
    std::printf("reroute_dead_controls_test: %d failure(s)\n", g_failed);
    return 1;
}
