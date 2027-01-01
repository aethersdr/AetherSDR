// HL2 state restore/capture (RFC #4603): verifies the band-key table,
// applyRestoredState's validation boundary, restored-rate/LNA seeding through
// connectRadio, and the currentOperatingState snapshot round-trip including
// per-band maps.
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/RadioSettingsScope.h"
#include "core/RadioStateMemory.h"
#include "core/backends/ReceiveCommand.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/hl2/Hl2Bands.h"
#include "core/backends/hl2/Hl2RxDsp.h"
#include "core/backends/hl2/Hl2TxLevelPolicy.h"

#include "core/backends/SliceDelta.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QEventLoop>
#include <QObject>
#include <QSignalSpy>
#include <QTimer>
#include <QVariantMap>

#include <cmath>
#include <iostream>
#include <map>

namespace AetherSDR::hl2 {

// Runs the link-up push without a radio: connectRadio() here never links.
struct Hl2DspReadbackTestAccess {
    static void pushInitialState(Hl2Backend& backend) { backend.pushInitialState(); }
};

// A busy probe that records where it would ask, and opens nothing.
class PortRecordingProbe : public ReconnectBusyProbe {
public:
    using ReconnectBusyProbe::ReconnectBusyProbe;
    QList<quint16> ports;
    void start(const QHostAddress&, quint16 port, const QByteArray&, Parse, Done done) override
    {
        ports.append(port);
        armForTest(std::move(done));
    }
};

struct Hl2ReconnectPortTestAccess {
    static PortRecordingProbe* installRecordingProbe(Hl2Backend& backend)
    {
        delete backend.m_busyProbe;
        auto* probe = new PortRecordingProbe(&backend);
        backend.m_busyProbe = probe;
        return probe;
    }
};

}  // namespace AetherSDR::hl2

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool condition, const char* label)
{
    std::cout << (condition ? "[ OK ] " : "[FAIL] ") << label << '\n';
    if (!condition) {
        ++g_failures;
    }
}

// A connect request for a given radio, optionally running more than one
// receiver. The SERIAL matters to more than the settings scope now: connectRadio
// seeds the AGC when it changes, so tests that mean "a different radio" have to
// say so, and tests that mean "the same radio again" have to reuse it.
//
// numRx rides in params because that is how RadioModel passes it
// (populateFamilyParams -> m_requestedNumRx -> buildReceivers). Anything above 1
// is what makes the per-receiver cases reachable at all: the constructor builds
// ONE receiver with uiNumber 0, so setSliceAgc(1, ...) on an unconnected backend
// resolves ddcForSlice(1) to -1 and returns without doing anything.
//
// boardMaxRx skips the connect's unicast discovery probe, which would wait out
// its 400 ms timeout and then assume this same shipping-gateware count.
RadioConnectRequest hl2Request(const QString& serial, int numRx = 1)
{
    RadioConnectRequest req;
    req.host = QStringLiteral("192.0.2.1");   // TEST-NET-1, never routable
    req.port = 1024;
    req.serial = serial;
    req.params.insert(QStringLiteral("boardMaxRx"), 4);
    if (numRx > 1)
        req.params.insert(QStringLiteral("numRx"), numRx);
    return req;
}

// Let a connect finish before issuing the next one.
//
// connectRadio() DEFERS while m_pendingConnect is set — a second connect is
// queued behind the still-opening DSP and re-driven from finishDspSetup(). The
// build spans event-loop turns and runs on the I/O thread, so a test that just
// calls connectRadio() twice in a row never executes the second one at all:
// every assertion about the second connect would pass or fail for reasons that
// have nothing to do with it. Pump until dspSetupFinished, with a bound so a
// wedged build fails the test rather than hanging the suite.
void settleConnect(hl2::Hl2Backend& backend)
{
    QEventLoop loop;
    QObject::connect(&backend, &hl2::Hl2Backend::dspSetupFinished, &loop,
                     &QEventLoop::quit);
    QTimer::singleShot(120'000, &loop, &QEventLoop::quit);
    loop.exec();
}

// Per-receiver AGC, read the way the applet reads it.
//
// currentOperatingState() is FLAT by design, so it cannot see the difference
// between "every receiver was seeded" and "only the transmit one was" — the two
// halves of the flat model that most want pinning. sliceChanged carries the pair
// per DDC, which is exactly the surface #4909's third gap was about.
class AgcWatcher : public QObject {
public:
    explicit AgcWatcher(hl2::Hl2Backend& backend)
    {
        QObject::connect(&backend, &IRadioBackend::sliceChanged, this,
                         [this](int id, const SliceDelta& d) {
                             if (d.agcMode.has_value())
                                 m_mode[id] = *d.agcMode;
                             if (d.agcThreshold.has_value())
                                 m_threshold[id] = *d.agcThreshold;
                         });
    }

    // Force a fresh publish for one slice without touching its AGC. A tune is
    // the cheapest such event and it is one of the ~11 sites that now carry the
    // pair. setSliceAudioMute would NOT do — it returns early when the value is
    // unchanged, so it publishes nothing and the reader silently sees stale
    // values.
    void reemit(hl2::Hl2Backend& backend, int sliceId)
    {
        backend.setSliceFrequency(sliceId, 14'074'000.0 + 1'000.0 * sliceId);
    }

    QString mode(int sliceId) const { return m_mode.count(sliceId) ? m_mode.at(sliceId) : QString(); }
    int threshold(int sliceId) const { return m_threshold.count(sliceId) ? m_threshold.at(sliceId) : -1; }

private:
    std::map<int, QString> m_mode;
    std::map<int, int> m_threshold;
};

// The AGC-off level per slice, read from sliceChanged like AgcWatcher.
class OffLevelWatcher : public QObject {
public:
    explicit OffLevelWatcher(hl2::Hl2Backend& backend)
    {
        QObject::connect(&backend, &IRadioBackend::sliceChanged, this,
                         [this](int id, const SliceDelta& d) {
                             if (d.agcOffLevel.has_value())
                                 m_level[id] = *d.agcOffLevel;
                         });
    }
    void reemit(hl2::Hl2Backend& backend, int sliceId)
    {
        backend.setSliceFrequency(sliceId, 14'074'000.0 + 1'000.0 * sliceId);
    }
    int level(int sliceId) const { return m_level.count(sliceId) ? m_level.at(sliceId) : -1; }

private:
    std::map<int, int> m_level;
};

SliceAgcRequest offLevelRequest(int level)
{
    SliceAgcRequest request;
    request.field = SliceAgcRequest::Field::OffLevel;
    request.offLevel = level;
    return request;
}

// The fixed gain the receiver's WDSP channel accepted, in dB; NaN if the
// chain is absent. Settled first, so the cache is behind the queued pushes.
double chainFixedGainDb(hl2::Hl2Backend& backend, int receiver)
{
    backend.settleDspChainsForTest();
    for (const QVariant& v : backend.dspChains()) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("chain")).toString() == QLatin1String("rx-wdsp")
            && m.value(QStringLiteral("receiver")).toInt() == receiver
            && m.contains(QStringLiteral("agcFixedGainDb")))
            return m.value(QStringLiteral("agcFixedGainDb")).toDouble();
    }
    return std::nan("");
}

bool nearDb(double got, double want) { return std::abs(got - want) < 1e-6; }

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-hl2-state-restore-test"));
    if (!profile.isValid()) {
        std::cerr << "[FAIL] create temporary home\n";
        return 1;
    }
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();

    // ---- the band-key table is total and stable ---------------------------
    check(hl2::bandKeyForHz(1'840'000.0) == QStringLiteral("160m"),
          "1.84 MHz maps to 160m");
    check(hl2::bandKeyForHz(3'573'000.0) == QStringLiteral("80m"),
          "3.573 MHz maps to 80m");
    check(hl2::bandKeyForHz(7'074'000.0) == QStringLiteral("40m"),
          "7.074 MHz maps to 40m");
    check(hl2::bandKeyForHz(14'074'000.0) == QStringLiteral("20m"),
          "14.074 MHz maps to 20m");
    check(hl2::bandKeyForHz(28'074'000.0) == QStringLiteral("10m"),
          "28.074 MHz maps to 10m");
    check(hl2::bandKeyForHz(5'000'000.0) == QStringLiteral("60m"),
          "an in-gap frequency lands in its neighborhood's bucket (WWV -> 60m)");
    check(!hl2::bandKeyForHz(100'000.0).isEmpty()
              && !hl2::bandKeyForHz(38'400'000.0).isEmpty(),
          "both extremes of the HL2 tuning range map to a key");

    // ---- applyRestoredState is a validation boundary ----------------------
    {
        hl2::Hl2Backend backend;
        RestoredRadioState bogus;
        bogus.rfFrequencyHz = 99'000'000.0;             // outside 0.1..38.4 MHz
        bogus.mode = QStringLiteral("NOT-A-REAL-MODE-STRING");  // too long
        bogus.filterLowHz = 5'000.0;                    // low >= high
        bogus.filterHighHz = 100.0;
        bogus.sampleRateHz = 12'345;                    // snapped, not rejected
        bogus.agcMode = QStringLiteral("medium");       // not the vocabulary
        bogus.agcThreshold = 4'000;                   // outside 0..100
        bogus.extensionSchemaVersion = 1;
        bogus.extension = QJsonObject{
            {QStringLiteral("rfGain"),
             QJsonObject{{QStringLiteral("defaultDb"), 999},
                         {QStringLiteral("lnaDbByBand"),
                          QJsonObject{{QStringLiteral("40m"), -999}}}}},
            {QStringLiteral("txSetpoints"),
             QJsonObject{{QStringLiteral("defaultPercent"), 500},
                         {QStringLiteral("driveByBand"),
                          QJsonObject{{QStringLiteral("40m"), -5}}}}}};
        backend.applyRestoredState(bogus);

        const RestoredRadioState snapshot = backend.currentOperatingState();
        // The bogus frequency was dropped, so the default stands; the maps
        // were clamped to hardware limits rather than trusted.
        check(snapshot.rfFrequencyHz != 99'000'000.0,
              "an out-of-range restored frequency is dropped");
        const QJsonObject rfGain =
            snapshot.extension.value(QStringLiteral("rfGain")).toObject();
        // INVERTED BY #5829, and the inversion is the point rather than a
        // consequence. This used to read `defaultDb <= 48` -- i.e. the 999 in
        // the document above was clamped and then written back out. The key is
        // no longer read or written at all, so the assertion has to test for
        // its ABSENCE: left as a bound it would pass vacuously, because a
        // missing key also reads 0 through toInt() and 0 is <= 48.
        check(!rfGain.contains(QStringLiteral("defaultDb")),
              "a restored LNA default is neither consulted nor written back: "
              "the key is absent from the capture, not clamped into it");
        check(rfGain.value(QStringLiteral("lnaDbByBand"))
                      .toObject()
                      .value(QStringLiteral("40m"))
                      .toInt()
                  >= -12,
              "a restored per-band LNA clamps to the AD9866's range");
        const QJsonObject tx =
            snapshot.extension.value(QStringLiteral("txSetpoints")).toObject();
        check(tx.value(QStringLiteral("defaultPercent")).toInt() <= 100,
              "a restored drive default clamps to 0..100");
        check(tx.value(QStringLiteral("driveByBand"))
                      .toObject()
                      .value(QStringLiteral("40m"))
                      .toInt()
                  >= 0,
              "a restored per-band drive clamps to 0..100");
        // AGC: DROPPED, not clamped or aliased. "medium" is close enough to
        // the real "med" that wdspAgcMode() would silently accept it as its
        // fallback — the whole reason isKnownAgcModeString() exists — and a
        // clamped 4000 would become an AGC-T of 100 nobody chose.
        check(snapshot.agcMode == QStringLiteral("med"),
              "an AGC mode outside the vocabulary is dropped, not aliased");
        check(snapshot.agcThreshold == 65,
              "an out-of-range AGC threshold is dropped, not clamped");
    }

    // ---- the AGC pair restores, independently ------------------------------
    // #4909: the operator's AGC lived only in the WDSP channel, so every
    // launch reopened it on med/65 and the setting was gone.
    {
        hl2::Hl2Backend backend;
        RestoredRadioState remembered;
        remembered.agcMode = QStringLiteral("slow");
        remembered.agcThreshold = 40;
        backend.applyRestoredState(remembered);
        RadioConnectRequest req = hl2Request(QStringLiteral("AA:BB:CC:DD:EE:FF"));
        backend.connectRadio(req);

        const RestoredRadioState snap = backend.currentOperatingState();
        check(snap.agcMode == QStringLiteral("slow") && snap.agcThreshold == 40,
              "a remembered AGC pair seeds the session (#4909)");
        backend.disconnectRadio();
    }
    {
        // Half a document: the threshold alone applies against the default
        // mode, matching the independent validation in applyRestoredState().
        hl2::Hl2Backend backend;
        RestoredRadioState thresholdOnly;
        thresholdOnly.agcThreshold = 0;   // the sentinel's whole point
        backend.applyRestoredState(thresholdOnly);
        RadioConnectRequest req = hl2Request(QStringLiteral("AA:BB:CC:DD:EE:FF"));
        backend.connectRadio(req);

        const RestoredRadioState snap = backend.currentOperatingState();
        check(snap.agcThreshold == 0,
              "a remembered AGC threshold of 0 is restored, not read as absent");
        check(snap.agcMode == QStringLiteral("med"),
              "the AGC mode keeps its default when the document has none");
        backend.disconnectRadio();
    }
    {
        // The operator's own change is CAPTURED — the half of the bug that
        // made the document empty in the first place.
        hl2::Hl2Backend backend;
        backend.applyRestoredState(RestoredRadioState{});
        RadioConnectRequest req = hl2Request(QStringLiteral("AA:BB:CC:DD:EE:FF"));
        backend.connectRadio(req);
        backend.setSliceAgc(0, QStringLiteral("fast"), 25);

        const RestoredRadioState snap = backend.currentOperatingState();
        check(snap.agcMode == QStringLiteral("fast") && snap.agcThreshold == 25,
              "an operator AGC change reaches the capture snapshot");
        backend.disconnectRadio();
    }
    {
        // A radio swap must not carry the previous radio's AGC: an empty
        // restore is a full reset, and buildReceivers() deliberately keeps
        // receiver state across the rebuild. A swap is a DIFFERENT SERIAL —
        // which is also the identity connectRadio() seeds on, so reusing one
        // serial here would have tested the reconnect path instead.
        hl2::Hl2Backend backend;
        AgcWatcher watch(backend);

        RestoredRadioState radioA;
        radioA.agcMode = QStringLiteral("fast");
        radioA.agcThreshold = 12;
        backend.applyRestoredState(radioA);
        backend.connectRadio(hl2Request(QStringLiteral("AA:BB:CC:DD:EE:FF")));
        settleConnect(backend);
        backend.disconnectRadio();

        backend.applyRestoredState(RestoredRadioState{});   // radio B: no memory
        backend.connectRadio(hl2Request(QStringLiteral("11:22:33:44:55:66")));
        settleConnect(backend);
        const RestoredRadioState snap = backend.currentOperatingState();
        check(snap.agcMode == QStringLiteral("med") && snap.agcThreshold == 65,
              "a memoryless radio comes up on the defaults, never the previous "
              "radio's AGC");
        // And on the RECEIVERS, not only in the capture snapshot: the snapshot
        // reads a member, so it would report the reset even if the receivers
        // still ran radio A's pair and the applet still showed it.
        watch.reemit(backend, 0);
        check(watch.mode(0) == QStringLiteral("med") && watch.threshold(0) == 65,
              "the swap resets the RECEIVER too, not just the capture member");
        backend.disconnectRadio();
    }

    // A receiver that comes up in DIGU/DIGL runs AGC off (#5629).
    // The connect-time restore writes the mode without setSliceMode(), so it
    // needs the data modes' AGC default itself. The remembered AGC stays the
    // operator's: the off must not reach the capture, or SSB returns with it.
    {
        using Access = hl2::Hl2DspReadbackTestAccess;
        const auto restoreIntoDigu = [](hl2::Hl2Backend& backend) {
            RestoredRadioState remembered;
            remembered.mode = QStringLiteral("DIGU");
            remembered.agcMode = QStringLiteral("slow");
            remembered.agcThreshold = 40;
            backend.applyRestoredState(remembered);
            backend.connectRadio(hl2Request(QStringLiteral("AA:BB:CC:DD:EE:FF")));
            settleConnect(backend);
            Access::pushInitialState(backend);   // what the first linkUp runs
        };
        {
            hl2::Hl2Backend backend;
            AgcWatcher watch(backend);
            restoreIntoDigu(backend);
            watch.reemit(backend, 0);
            check(backend.currentOperatingState().mode == QStringLiteral("DIGU"),
                  "the restore brings the receiver up in DIGU");
            check(watch.mode(0) == QStringLiteral("off"),
                  "a restore into DIGU opens the receiver with AGC off");
            check(backend.currentOperatingState().agcMode == QStringLiteral("slow"),
                  "a restore into DIGU keeps the remembered AGC out of the off");
            backend.setSliceMode(0, QStringLiteral("USB"));
            check(watch.mode(0) == QStringLiteral("slow"),
                  "leaving DIGU after a restore returns the remembered AGC");
            check(backend.currentOperatingState().agcMode == QStringLiteral("slow"),
                  "and the remembered AGC is still the operator's");
            backend.disconnectRadio();
        }
        {
            // MetisClient re-emits linkUp after EP6 silence; the default must
            // not be replayed over an AGC the operator chose in the data mode.
            hl2::Hl2Backend backend;
            AgcWatcher watch(backend);
            restoreIntoDigu(backend);
            backend.setSliceAgc(0, QStringLiteral("fast"), 40);
            Access::pushInitialState(backend);
            watch.reemit(backend, 0);
            check(watch.mode(0) == QStringLiteral("fast"),
                  "a later link-up leaves an operator AGC choice in DIGU alone");
            backend.disconnectRadio();
        }
        {
            // The seed, on a receiver already in a data mode when it runs: the
            // mode arrived before connect, and the restore carries no mode.
            hl2::Hl2Backend backend;
            AgcWatcher watch(backend);
            backend.setSliceMode(0, QStringLiteral("DIGL"));
            RestoredRadioState remembered;
            remembered.agcMode = QStringLiteral("slow");
            remembered.agcThreshold = 40;
            backend.applyRestoredState(remembered);
            backend.connectRadio(hl2Request(QStringLiteral("AA:BB:CC:DD:EE:FF")));
            settleConnect(backend);
            watch.reemit(backend, 0);
            check(watch.mode(0) == QStringLiteral("off"),
                  "seeding a receiver that is in DIGL leaves its AGC off");
            check(backend.currentOperatingState().agcMode == QStringLiteral("slow"),
                  "seeding in DIGL primes the capture with the remembered AGC");
            backend.setSliceMode(0, QStringLiteral("LSB"));
            check(watch.mode(0) == QStringLiteral("slow"),
                  "leaving DIGL after the seed returns the remembered AGC");
            backend.disconnectRadio();
        }
    }

    // ---- restored state seeds the session at connect ----------------------
    {
        hl2::Hl2Backend backend;
        RestoredRadioState remembered;
        remembered.rfFrequencyHz = 14'074'000.0;
        remembered.mode = QStringLiteral("USB");
        remembered.sampleRateHz = 192'000;
        remembered.extensionSchemaVersion = 1;
        remembered.extension = QJsonObject{
            {QStringLiteral("rfGain"),
             QJsonObject{{QStringLiteral("defaultDb"), 12},
                         {QStringLiteral("lnaDbByBand"),
                          QJsonObject{{QStringLiteral("20m"), 6}}}}},
            {QStringLiteral("txSetpoints"),
             QJsonObject{{QStringLiteral("driveByBand"),
                          QJsonObject{{QStringLiteral("20m"), 35}}}}}};
        backend.applyRestoredState(remembered);

        // Unroutable target: connectRadio() seeds every pre-link member
        // synchronously before any network I/O succeeds.
        RadioConnectRequest req = hl2Request(QStringLiteral("AA:BB:CC:DD:EE:FF"));
        backend.connectRadio(req);

        const RestoredRadioState snapshot = backend.currentOperatingState();
        check(snapshot.sampleRateHz == 192'000,
              "the restored sample rate seeds the session");
        check(snapshot.rfFrequencyHz == 14'074'000.0,
              "the restored frequency seeds the session");
        // The 20m band's remembered LNA (6 dB) is the session's live gain —
        // visible as the current band's entry in the capture snapshot.
        check(snapshot.extension.value(QStringLiteral("rfGain"))
                      .toObject()
                      .value(QStringLiteral("lnaDbByBand"))
                      .toObject()
                      .value(QStringLiteral("20m"))
                      .toInt()
                  == 6,
              "the start band's remembered LNA is applied at connect");
        backend.disconnectRadio();
    }

    // ---- unvisited band: baseline default, never inheritance --------------
    // (PR #4619 review, bot + Ozy311): set 40 on 20m (bootstraps the
    // baseline), raise 20m to 90, hop to never-visited 40m — the drive must
    // be the 40 baseline, NOT the 90 that happened to be live.
    {
        hl2::Hl2Backend backend;
        backend.applyRestoredState(RestoredRadioState{});   // no memory
        RadioConnectRequest req = hl2Request(QStringLiteral("AA:BB:CC:DD:EE:FF"));
        backend.connectRadio(req);

        backend.setSliceFrequency(0, 14'074'000.0);   // 20m
        backend.setTxPower(40);                       // bootstraps baseline 40
        backend.setTxPower(90);                       // 20m's own value
        backend.setSliceFrequency(0, 7'074'000.0);    // hop to unvisited 40m

        const RestoredRadioState snap = backend.currentOperatingState();
        const QJsonObject drive =
            snap.extension.value(QStringLiteral("txSetpoints"))
                .toObject()
                .value(QStringLiteral("driveByBand"))
                .toObject();
        check(drive.value(QStringLiteral("40m")).toInt() == 40,
              "an unvisited band gets the operator's baseline, not the "
              "previous band's live drive");
        check(drive.value(QStringLiteral("20m")).toInt() == 90,
              "the previous band keeps its own remembered drive");
        backend.disconnectRadio();
    }

    // ---- a truly baseline-less first hop is conservative ------------------
    {
        hl2::Hl2Backend backend;
        backend.applyRestoredState(RestoredRadioState{});
        RadioConnectRequest req = hl2Request(QStringLiteral("AA:BB:CC:DD:EE:FF"));
        backend.connectRadio(req);
        // No setTxPower yet — no baseline. Hop off the start band.
        backend.setSliceFrequency(0, 7'074'000.0);
        const QJsonObject drive =
            backend.currentOperatingState()
                .extension.value(QStringLiteral("txSetpoints"))
                .toObject()
                .value(QStringLiteral("driveByBand"))
                .toObject();
        check(drive.value(QStringLiteral("40m")).toInt() == 0,
              "with no baseline at all, a first band visit sets drive 0 — "
              "conservative once, never hot by inheritance");
        backend.disconnectRadio();
    }

    // ---- radio swap: an empty restore is a full reset ---------------------
    // (PR #4619 review, Ozy311 finding 1): same backend instance, radio A
    // with maps, then applyRestoredState({}) for radio B — nothing of A may
    // survive, including the LIVE members.
    {
        hl2::Hl2Backend backend;
        RestoredRadioState radioA;
        radioA.rfFrequencyHz = 7'074'000.0;
        radioA.sampleRateHz = 192'000;
        radioA.extensionSchemaVersion = 1;
        radioA.extension = QJsonObject{
            {QStringLiteral("rfGain"),
             QJsonObject{{QStringLiteral("defaultDb"), 6},
                         {QStringLiteral("lnaDbByBand"),
                          QJsonObject{{QStringLiteral("40m"), 3}}}}},
            {QStringLiteral("txSetpoints"),
             QJsonObject{{QStringLiteral("defaultPercent"), 25},
                         {QStringLiteral("driveByBand"),
                          QJsonObject{{QStringLiteral("40m"), 25}}}}}};
        backend.applyRestoredState(radioA);

        backend.applyRestoredState(RestoredRadioState{});   // radio B: no memory
        const RestoredRadioState snap = backend.currentOperatingState();
        const QJsonObject rfGain =
            snap.extension.value(QStringLiteral("rfGain")).toObject();
        check(rfGain.value(QStringLiteral("lnaDbByBand"))
                      .toObject()
                      .isEmpty(),
              "radio A's per-band LNA map does not survive the swap");
        // INVERTED BY #5829. This used to read `== 20`, which checked that the
        // swap reset a member that carried the LNA default. There is no such
        // member any more -- hl2::kLnaDefaultGainDb is read directly -- so the
        // property that replaces it is that radio A's stuck 6 cannot appear in
        // radio B's capture at all, because no capture emits the key.
        //
        // SWAP-ISOLATION COVERAGE FOR THIS FIELD IS GONE, NOT MOVED, and this
        // assertion is documentation of that rather than a live guard: it
        // cannot fail on any post-fix build, because no path emits the key on
        // any radio, swapped or not. It is kept so the inversion is visible at
        // the site the old guard occupied. The swap isolation that is still
        // LIVE is the per-band map and the drive baseline either side of it --
        // those have members to leak and are checked here for real.
        check(!rfGain.contains(QStringLiteral("defaultDb")),
              "radio A's persisted LNA default does not survive the swap, and "
              "nothing writes a new one: the key is gone from the capture");
        check(!snap.extension.value(QStringLiteral("txSetpoints"))
                       .toObject()
                       .contains(QStringLiteral("defaultPercent")),
              "radio A's drive baseline does not survive the swap");
        check(snap.sampleRateHz == 48'000,
              "radio A's restored rate resets to the construction default — "
              "radio B never inherits A's span (PR #4619 review)");
    }

    // ---- a corrupt mode string is dropped at the boundary -----------------
    // (PR #4619 review, Ozy311 finding 5)
    {
        hl2::Hl2Backend backend;
        RestoredRadioState corrupt;
        corrupt.mode = QStringLiteral("QRM");   // <= 8 chars, but not a mode
        backend.applyRestoredState(corrupt);
        check(backend.currentOperatingState().mode
                  != QStringLiteral("QRM"),
              "a plausible-length garbage mode never reaches Receiver::mode");
        RestoredRadioState genuine;
        genuine.mode = QStringLiteral("cw");    // case-insensitive, real
        backend.applyRestoredState(genuine);
        // (Applied at pushInitialState on hardware; boundary acceptance is
        // what's provable here: it survived validation into the stash.)
    }

    // ---- the connect-time power push is an echo, not an overwrite ---------
    // (PR #4619 bench, nigelfenton; Ozy311 finding 1): connectRadio seeds the
    // drive from the start band's memory and echoes it upward, so
    // RadioModel's connect push arrives value-identical — and setTxPower's
    // change-gate declines to record it. The stored map must survive.
    {
        hl2::Hl2Backend backend;
        RestoredRadioState remembered;
        remembered.rfFrequencyHz = 7'100'000.0;   // 40m
        remembered.extensionSchemaVersion = 1;
        remembered.extension = QJsonObject{
            {QStringLiteral("txSetpoints"),
             QJsonObject{{QStringLiteral("defaultPercent"), 100},
                         {QStringLiteral("driveByBand"),
                          QJsonObject{{QStringLiteral("40m"), 12}}}}}};
        backend.applyRestoredState(remembered);

        RadioConnectRequest req = hl2Request(QStringLiteral("00:1C:C0:A2:13:DD"));
        backend.connectRadio(req);

        // The seed itself: the snapshot's current-band stamp is 12, and the
        // upward echo carried it (TransmitModel gets seeded pre-push).
        check(backend.currentOperatingState()
                      .extension.value(QStringLiteral("txSetpoints"))
                      .toObject()
                      .value(QStringLiteral("driveByBand"))
                      .toObject()
                      .value(QStringLiteral("40m"))
                      .toInt()
                  == 12,
              "connect seeds the drive from the start band's memory");

        // RadioModel's push, replayed exactly: same value, operator path.
        backend.setTxPower(12);
        const QJsonObject after =
            backend.currentOperatingState()
                .extension.value(QStringLiteral("txSetpoints"))
                .toObject();
        check(after.value(QStringLiteral("driveByBand"))
                      .toObject()
                      .value(QStringLiteral("40m"))
                      .toInt()
                  == 12,
              "the value-identical connect push does not overwrite the map");
        check(after.value(QStringLiteral("defaultPercent")).toInt() == 100,
              "the echo does not re-bootstrap the baseline");

        // A REAL operator change still records.
        backend.setTxPower(25);
        check(backend.currentOperatingState()
                      .extension.value(QStringLiteral("txSetpoints"))
                      .toObject()
                      .value(QStringLiteral("driveByBand"))
                      .toObject()
                      .value(QStringLiteral("40m"))
                      .toInt()
                  == 25,
              "a genuine operator change still records into the band");
        backend.disconnectRadio();
    }

    // ---- a virgin connect echo never claims the baseline ------------------
    // (Ozy311: the model-default push at 100 made the 'deliberate 0' for
    // unvisited bands unreachable in the real app.)
    {
        hl2::Hl2Backend backend;
        backend.applyRestoredState(RestoredRadioState{});
        RadioConnectRequest req = hl2Request(QStringLiteral("AA:BB:CC:DD:EE:FF"));
        backend.connectRadio(req);
        backend.setTxPower(100);   // the model-default connect push, verbatim
        check(!backend.currentOperatingState()
                   .extension.value(QStringLiteral("txSetpoints"))
                   .toObject()
                   .contains(QStringLiteral("defaultPercent")),
              "a virgin connect's default-100 push never claims the baseline");
        backend.disconnectRadio();
    }

    // ---- an explicit param still beats restored state ---------------------
    {
        hl2::Hl2Backend backend;
        RestoredRadioState remembered;
        remembered.sampleRateHz = 192'000;
        backend.applyRestoredState(remembered);

        RadioConnectRequest req = hl2Request(QStringLiteral("AA:BB:CC:DD:EE:FF"));
        req.params.insert(QStringLiteral("sampleRateHz"), 48'000);
        backend.connectRadio(req);
        check(backend.currentOperatingState().sampleRateHz == 48'000,
              "an explicit automation/test param outranks restored state");
        backend.disconnectRadio();
    }

    // ---- the TX passband round-trips, and only once chosen ----------------
    //
    // The eSSB case the persistence exists for: set cuts, restart, and the
    // modulator must come back where the operator left it rather than at the
    // mode default while everything around it restores. (#4609 review)
    {
        hl2::Hl2Backend backend;
        // Nothing chosen yet: the document must NOT carry a passband, or the
        // next connect would read the mode-derived default as an operator
        // override and permanently suppress the per-mode derivation.
        const QJsonObject fresh = backend.currentOperatingState()
                                      .extension.value(QStringLiteral("txSetpoints"))
                                      .toObject();
        check(!fresh.contains(QStringLiteral("filterLowHz"))
                  && !fresh.contains(QStringLiteral("filterHighHz")),
              "an untouched TX passband is not persisted as an override");

        backend.setTxFilter(100, 4000);           // eSSB
        const QJsonObject captured = backend.currentOperatingState()
                                         .extension.value(QStringLiteral("txSetpoints"))
                                         .toObject();
        check(captured.value(QStringLiteral("filterLowHz")).toInt() == 100
                  && captured.value(QStringLiteral("filterHighHz")).toInt() == 4000,
              "an operator TX passband is captured into ext.txSetpoints");

        // Round-trip into a fresh backend, as a restart would.
        hl2::Hl2Backend restored;
        RestoredRadioState state;
        state.extensionSchemaVersion = 1;
        state.extension = QJsonObject{{QStringLiteral("txSetpoints"), captured}};
        restored.applyRestoredState(state);
        const QJsonObject back = restored.currentOperatingState()
                                     .extension.value(QStringLiteral("txSetpoints"))
                                     .toObject();
        check(back.value(QStringLiteral("filterLowHz")).toInt() == 100
                  && back.value(QStringLiteral("filterHighHz")).toInt() == 4000,
              "the restored TX passband survives into the next session");
    }

    // ---- the TX passband is a validation boundary too ---------------------
    {
        // Validated as a PAIR: a half-present or out-of-range document is
        // dropped WHOLE, leaving the mode derivation in charge, rather than
        // restoring one edge against the other's default — a passband the
        // operator never chose.
        struct Case { QJsonObject tx; const char* what; };
        const Case cases[] = {
            {QJsonObject{{QStringLiteral("filterLowHz"), 100}},
             "a TX passband missing its high edge is dropped"},
            {QJsonObject{{QStringLiteral("filterHighHz"), 4000}},
             "a TX passband missing its low edge is dropped"},
            {QJsonObject{{QStringLiteral("filterLowHz"), 4000},
                         {QStringLiteral("filterHighHz"), 100}},
             "an inverted TX passband is dropped"},
            {QJsonObject{{QStringLiteral("filterLowHz"), 100},
                         {QStringLiteral("filterHighHz"), 99000}},
             "a TX passband above the modulator's ceiling is dropped"},
            {QJsonObject{{QStringLiteral("filterLowHz"), -500},
                         {QStringLiteral("filterHighHz"), 2700}},
             "a negative TX low cut is dropped"},
        };
        for (const Case& c : cases) {
            hl2::Hl2Backend backend;
            RestoredRadioState state;
            state.extensionSchemaVersion = 1;
            state.extension = QJsonObject{{QStringLiteral("txSetpoints"), c.tx}};
            backend.applyRestoredState(state);
            const QJsonObject out = backend.currentOperatingState()
                                        .extension.value(QStringLiteral("txSetpoints"))
                                        .toObject();
            check(!out.contains(QStringLiteral("filterLowHz")), c.what);
        }
    }

    // ---- the restored passband is ANNOUNCED, not just applied --------------
    //
    // The modulator learns it from Hl2TxDsp::Config at connect, and nothing else
    // did: TransmitModel — and therefore the Phone applet's cut readout — went on
    // showing its own construction default until the operator happened to press a
    // cut button, so the number on screen disagreed with the transmitter. The
    // backend is authoritative about what it actually applied and has to say so
    // (#4609 review). Same normalized-delta echo as the per-band drive beside it.
    {
        hl2::Hl2Backend backend;
        int echoedLow = -1;
        int echoedHigh = -1;
        QObject::connect(&backend, &IRadioBackend::transmitChanged, &backend,
                         [&](const TransmitDelta& d) {
            if (d.txFilterLow)  echoedLow = *d.txFilterLow;
            if (d.txFilterHigh) echoedHigh = *d.txFilterHigh;
        });

        RestoredRadioState state;
        state.extensionSchemaVersion = 1;
        state.extension = QJsonObject{
            {QStringLiteral("txSetpoints"),
             QJsonObject{{QStringLiteral("filterLowHz"), 100},
                         {QStringLiteral("filterHighHz"), 4000}}}};
        backend.applyRestoredState(state);

        RadioConnectRequest req = hl2Request(QStringLiteral("AA:BB:CC:DD:EE:FF"));
        backend.connectRadio(req);

        check(echoedLow == 100 && echoedHigh == 4000,
              "the restored TX passband is echoed upward at connect");
        backend.disconnectRadio();
    }

    // ---- a same-family swap must not carry radio A's cuts onto radio B ----
    {
        hl2::Hl2Backend backend;
        backend.setTxFilter(100, 4000);
        // RadioModel calls this unconditionally on every engaged connect;
        // an empty state means "this radio has no memory".
        backend.applyRestoredState(RestoredRadioState{});
        const QJsonObject out = backend.currentOperatingState()
                                    .extension.value(QStringLiteral("txSetpoints"))
                                    .toObject();
        check(!out.contains(QStringLiteral("filterLowHz")),
              "a memoryless radio does not inherit the previous radio's TX cuts");
    }

    // ---- pre-#4914 CW passbands are dropped, not replayed ----------------
    //
    // #4914 flipped the CW passband domain from audio-relative ({350, 850} at a
    // 600 Hz pitch) to carrier-relative ({-250, 250}). Passband is a declared
    // clientSettingsDomain, so those old pairs are on operators' disks. Replayed
    // they get the BFO added a second time and the demodulator opens a whole
    // pitch above the marker — silence, which capture then writes back.
    {
        hl2::Hl2Backend backend;
        RestoredRadioState stale;
        stale.mode = QStringLiteral("CWU");
        stale.filterLowHz  = 350.0;    // the old audio-relative domain
        stale.filterHighHz = 850.0;
        backend.applyRestoredState(stale);

        // Assert on the VALIDATED DOCUMENT, not on currentOperatingState():
        // that snapshot reads the receivers, and the receivers are seeded from
        // the document at linkUp — not before. Pre-connect, the snapshot shows
        // construction defaults whatever the validator did, which is how these
        // three checks were born red and shipped that way (#5031).
        const RestoredRadioState& kept = backend.restoredStateForTest();
        check(kept.filterLowHz < 0.0 && kept.filterHighHz > 0.0,
              "a pre-#4914 CW passband is dropped for one that contains the carrier");

        // The same pair under a NON-CW mode is legitimate and must survive:
        // the guard keys on the mode, not on the numbers.
        hl2::Hl2Backend usb;
        RestoredRadioState ssb;
        ssb.mode = QStringLiteral("USB");
        ssb.filterLowHz  = 350.0;
        ssb.filterHighHz = 850.0;
        usb.applyRestoredState(ssb);
        const RestoredRadioState& usbKept = usb.restoredStateForTest();
        check(usbKept.filterLowHz == 350.0 && usbKept.filterHighHz == 850.0,
              "a one-sided passband under USB is untouched by the CW guard");

        // And a NEW-domain CW pair must pass through unchanged, or the guard
        // would be rewriting the operator's own width on every connect.
        hl2::Hl2Backend cw;
        RestoredRadioState fresh;
        fresh.mode = QStringLiteral("CWL");
        fresh.filterLowHz  = -150.0;
        fresh.filterHighHz =  150.0;
        cw.applyRestoredState(fresh);
        const RestoredRadioState& cwKept = cw.restoredStateForTest();
        check(cwKept.filterLowHz == -150.0 && cwKept.filterHighHz == 150.0,
              "a new-domain CW passband survives the guard unchanged");
    }

    // ---- the flat AGC model, across more than one receiver -----------------
    //
    // Every other case here runs a single DDC, so the two halves of the flat
    // design were asserted nowhere: seedReceiverAgc() writing EVERY receiver,
    // and capture following the last receiver the operator touched rather than
    // the transmit one. A refactor that seeded only rx(m_txDdc), or that read
    // capture back off the TX receiver, passed the whole suite.
    //
    // THIS BLOCK MUST CONNECT, and with numRx > 1. The constructor builds one
    // receiver at uiNumber 0, so on an unconnected backend setSliceAgc(1, ...)
    // resolves to no receiver and returns silently — which is exactly how an
    // earlier version of this block asserted nothing at all while reading like
    // coverage.
    {
        hl2::Hl2Backend backend;
        AgcWatcher watch(backend);
        RestoredRadioState remembered;
        remembered.agcMode = QStringLiteral("slow");
        remembered.agcThreshold = 40;
        backend.applyRestoredState(remembered);
        backend.connectRadio(hl2Request(QStringLiteral("AA:BB:CC:DD:EE:F1"), 2));
        settleConnect(backend);

        // Capture before any operator action reports what was restored, not a
        // default.
        const RestoredRadioState seeded = backend.currentOperatingState();
        check(seeded.agcMode == QStringLiteral("slow") && seeded.agcThreshold == 40,
              "a capture before any AGC change reports the restored pair");

        // EVERY receiver, not just the transmit one. This is the half that
        // capture cannot see, because capture is flat.
        watch.reemit(backend, 0);
        watch.reemit(backend, 1);
        check(watch.mode(0) == QStringLiteral("slow") && watch.threshold(0) == 40
                  && watch.mode(1) == QStringLiteral("slow")
                  && watch.threshold(1) == 40,
              "the remembered pair seeds EVERY receiver, not only the TX one");

        // The operator moves AGC on a NON-transmit slice. Capture must follow
        // the action; reading rx(m_txDdc) would report the untouched pair and
        // the change would be silently lost at the next launch.
        backend.setSliceAgc(/*sliceId=*/1, QStringLiteral("fast"), 30);
        const RestoredRadioState after = backend.currentOperatingState();
        check(after.agcMode == QStringLiteral("fast") && after.agcThreshold == 30,
              "capture follows the last AGC the operator set, not the TX receiver");
        // ...and it is genuinely per-receiver at runtime: RX1 keeps slow/40.
        watch.reemit(backend, 0);
        check(watch.mode(0) == QStringLiteral("slow") && watch.threshold(0) == 40,
              "an AGC change on RX2 leaves RX1 alone (the control is per-receiver)");

        // An unknown mode string is refused on the way in, so the capture side
        // can never store something the restore side would drop — and the
        // ECHO keeps the old value too, which is what the DSP is now told to
        // run (setSliceAgc derives the WDSP mode from r->agcMode, not from the
        // caller's string; deriving it from the string left the channel on
        // WDSP's medium fallback while every visible surface said "fast").
        backend.setSliceAgc(/*sliceId=*/1, QStringLiteral("medium"), 30);
        const RestoredRadioState bogusMode = backend.currentOperatingState();
        check(bogusMode.agcMode == QStringLiteral("fast"),
              "an unknown AGC mode string is refused rather than stored");
        watch.reemit(backend, 1);
        check(watch.mode(1) == QStringLiteral("fast"),
              "a refused AGC mode leaves the published pair on the old value");
        backend.disconnectRadio();
    }

    // ---- an auto-reconnect does not flatten live per-receiver AGC ----------
    //
    // RadioModel::handRestoredStateToBackend() re-hands the stored document
    // before EVERY connect, the reconnect timer's included, and buildReceivers()
    // deliberately carries receiver state across the rebuild. Seeding from
    // applyRestoredState() therefore overwrote RX2's live AGC with the flat
    // remembered pair on every dropped link, while its mode and passband
    // survived — a within-session loss on the very path the sibling
    // mode/passband restore engineers around. Seeding now lives at connectRadio()
    // and is keyed on the serial, so the same radio returning is left alone.
    {
        hl2::Hl2Backend backend;
        AgcWatcher watch(backend);
        const QString serial = QStringLiteral("AA:BB:CC:DD:EE:F2");

        RestoredRadioState remembered;
        remembered.agcMode = QStringLiteral("slow");
        remembered.agcThreshold = 40;
        backend.applyRestoredState(remembered);
        backend.connectRadio(hl2Request(serial, 2));
        settleConnect(backend);

        // The operator diverges the two receivers within the session.
        backend.setSliceAgc(0, QStringLiteral("slow"), 40);
        backend.setSliceAgc(1, QStringLiteral("fast"), 30);

        // Exactly what the reconnect timer does: re-hand the (flat) document,
        // then re-drive the connect with the SAME serial. The document holds
        // the last pair the operator set, so an unconditional seed would pull
        // RX1 onto fast/30.
        RestoredRadioState stored;
        stored.agcMode = QStringLiteral("fast");
        stored.agcThreshold = 30;
        backend.applyRestoredState(stored);
        backend.connectRadio(hl2Request(serial, 2));
        settleConnect(backend);

        watch.reemit(backend, 0);
        watch.reemit(backend, 1);
        check(watch.mode(0) == QStringLiteral("slow") && watch.threshold(0) == 40,
              "an auto-reconnect leaves RX1's live AGC alone (#4909 follow-up)");
        check(watch.mode(1) == QStringLiteral("fast") && watch.threshold(1) == 30,
              "an auto-reconnect leaves RX2's live AGC alone");
        backend.disconnectRadio();
    }

    // ---- the mic level is captured into this radio's own document ---------
    // The half of the mic-level memory that a test without a link can reach,
    // and the half that regresses: the operator moves the slider, and the
    // capture snapshot RadioModel persists carries the position.
    //
    // It rides the txSetpoints sub-object of THIS BACKEND'S extension
    // document, not a shared RestoredRadioState field and not a flat
    // AppSettings key, so a family that persists mic gain in the radio (Flex,
    // Icom — neither declares ClientSettingsDomain::TxSetpoints) cannot be
    // written from or restored over. FLAT, not per-band: the right mic level is
    // a property of the operator's voice, not of the band.
    {
        hl2::Hl2Backend backend;
        auto micLevelIn = [](const RestoredRadioState& s) {
            const QJsonObject tx =
                s.extension.value(QStringLiteral("txSetpoints")).toObject();
            return tx.contains(QStringLiteral("micPercent"))
                       ? tx.value(QStringLiteral("micPercent")).toInt(-1)
                       : -1;
        };

        check(micLevelIn(backend.currentOperatingState()) == hl2::kMicLevelDefaultPercent,
              "a radio with nothing stored captures the unity 100 %");

        backend.setMicGain(70);
        check(micLevelIn(backend.currentOperatingState()) == 70,
              "the operator's mic level reaches the capture snapshot");

        // ZERO IS A REAL POSITION, not "absent". 0 is the MUTE on this control
        // (the client attenuator at 0 %), so an operator who parked the slider there
        // must find it there — a capture that filtered 0 out as a default would
        // silently restore them to unity.
        backend.setMicGain(0);
        check(micLevelIn(backend.currentOperatingState()) == 0,
              "a deliberate mic mute is captured, not treated as absent");

        // Out of range at the SETTER is clamped, as it always was — this pins
        // that the capture cannot write a value outside the slider's travel.
        backend.setMicGain(150);
        check(micLevelIn(backend.currentOperatingState()) == 100,
              "an out-of-range level is clamped before it can be captured");

        // THE PERCENT HAS ITS OWN KEY, AND THE OLD KEY IS NOT WRITTEN. A build
        // from before the attenuator reads `micLevel` as a curve-2 position
        // (-20..+40 dB of modulator gain about 50) and takes any curve stamp
        // above 1 as written, so a percent stored there would come back as up
        // to +40 dB on a downgrade. With no `micLevel` in the document such a
        // build stages nothing and keeps its live slider, whose default is
        // unity. Nothing else notices if `micLevel` creeps back in.
        backend.setMicGain(100);
        const QJsonObject written = backend.currentOperatingState()
                                        .extension.value(QStringLiteral("txSetpoints"))
                                        .toObject();
        check(written.value(QStringLiteral("micPercent")).toInt(-1) == 100,
              "the capture stores the percent under micPercent");
        check(!written.contains(QStringLiteral("micLevel")),
              "the capture writes no micLevel, so an older build cannot read a percent as gain");
        check(!written.contains(QStringLiteral("micLevelCurve")),
              "and no micLevelCurve, which only ever described micLevel");
    }

    // ---- a restore does not fake the modulator's mirror --------------------
    // applyRestoredState() STAGES the level rather than adopting it, because it
    // runs before connectRadio() builds m_txDsp. Until pushInitialState()
    // applies it there is no modulator holding the restored value, and the
    // capture must go on reporting what the modulator actually has. Reporting
    // the staged value here would be the readback-agrees-with-the-failure shape
    // in miniature: a snapshot claiming 70 over a chain sitting at 50.
    //
    // NOT COVERED HERE: the connect-time application itself. pushInitialState()
    // runs on link-up, after the first EP6 frame, and this harness connects to
    // TEST-NET-1 with no link — so the setMicGain() + transmitChanged() echo
    // that moves the modulator and the slider is exercised only on hardware.
    {
        hl2::Hl2Backend backend;
        backend.setMicGain(50);

        RestoredRadioState remembered;
        remembered.extensionSchemaVersion = 1;
        remembered.extension = QJsonObject{
            {QStringLiteral("txSetpoints"),
             QJsonObject{{QStringLiteral("micPercent"), 70}}}};
        backend.applyRestoredState(remembered);

        const QJsonObject tx = backend.currentOperatingState()
                                   .extension.value(QStringLiteral("txSetpoints"))
                                   .toObject();
        check(tx.value(QStringLiteral("micPercent")).toInt(-1) == 50,
              "a staged restore does not claim a gain the modulator lacks");
    }

    // ---- an unreadable stored level is DROPPED, never clamped -------------
    // The same rule as the AGC threshold, on a sharper case. This control's
    // floor is the MUTE, so clamping a hand-edited -10 would put the operator
    // silently off the air on a slider reading 0. Dropping leaves the live
    // position standing.
    //
    // Verified through the mirror: a dropped restore leaves the staged sentinel
    // at -1, so the level the operator set before the restore survives it.
    {
        // Both keys: the current micPercent and the legacy micLevel.
        const QJsonArray bogus{-10, 250, QStringLiteral("banana"), QJsonValue()};
        for (const QString key : {QStringLiteral("micPercent"), QStringLiteral("micLevel")}) {
            for (const QJsonValue& value : bogus) {
                hl2::Hl2Backend backend;
                backend.setMicGain(70);
                RestoredRadioState remembered;
                remembered.extensionSchemaVersion = 1;
                remembered.extension = QJsonObject{
                    {QStringLiteral("txSetpoints"), QJsonObject{{key, value}}}};
                backend.applyRestoredState(remembered);
                const QJsonObject tx =
                    backend.currentOperatingState()
                        .extension.value(QStringLiteral("txSetpoints"))
                        .toObject();
                check(tx.value(QStringLiteral("micPercent")).toInt(-1) == 70,
                      "an unreadable stored mic level leaves the live one alone");
            }
        }
    }

    // ---- the AGC-off level is remembered per receiver ----------------------
    // Through the real pipeline: currentOperatingState() -> RadioStateMemory
    // store/load on a radio_settings scope -> applyRestoredState() -> connect.
    {
        using Access = hl2::Hl2DspReadbackTestAccess;
        const QString serial = QStringLiteral("AA:BB:CC:DD:EE:A1");
        const RadioSettingsScope scope(QStringLiteral("hl2"), serial);
        {
            hl2::Hl2Backend backend;
            int captureAsks = 0;
            QObject::connect(&backend, &IRadioBackend::operatingStateChanged,
                             &backend, [&captureAsks] { ++captureAsks; });
            backend.applyRestoredState(RadioStateMemory::load(scope, backend.capabilities()));
            backend.connectRadio(hl2Request(serial, 2));
            settleConnect(backend);
            captureAsks = 0;
            backend.requestSliceAgc(0, offLevelRequest(37));
            backend.requestSliceAgc(1, offLevelRequest(52));
            check(captureAsks == 2, "an AGC-off level change asks for a capture");
            const RestoredRadioState captured = backend.currentOperatingState();
            check(captured.agcOffLevels == QList<int>({37, 52}),
                  "the capture carries each receiver's AGC-off level");
            check(RadioStateMemory::store(scope, backend.capabilities(), captured),
                  "the captured state stores in this radio's document");
            backend.disconnectRadio();
        }
        {
            hl2::Hl2Backend backend;
            OffLevelWatcher watch(backend);
            backend.applyRestoredState(RadioStateMemory::load(scope, backend.capabilities()));
            check(backend.currentOperatingState().agcOffLevels == QList<int>({37, 52}),
                  "a capture before the connect keeps the remembered AGC-off levels");
            backend.connectRadio(hl2Request(serial, 2));
            settleConnect(backend);
            Access::pushInitialState(backend);   // what the first linkUp runs
            watch.reemit(backend, 0);
            watch.reemit(backend, 1);
            check(watch.level(0) == 37 && watch.level(1) == 52,
                  "a new backend restores each receiver's own AGC-off level");
            check(nearDb(chainFixedGainDb(backend, 0),
                         hl2::Hl2RxDsp::agcFixedGainDbForOffLevel(37))
                      && nearDb(chainFixedGainDb(backend, 1),
                                hl2::Hl2RxDsp::agcFixedGainDbForOffLevel(52)),
                  "and each WDSP channel accepted the restored fixed gain");
            check(backend.currentOperatingState().agcOffLevels == QList<int>({37, 52}),
                  "the restored AGC-off levels are captured again unchanged");
            backend.disconnectRadio();

            // A different radio with no memory starts every receiver on the default.
            backend.applyRestoredState({});
            backend.connectRadio(hl2Request(QStringLiteral("AA:BB:CC:DD:EE:A2"), 2));
            settleConnect(backend);
            watch.reemit(backend, 0);
            watch.reemit(backend, 1);
            check(watch.level(0) == hl2::Hl2RxDsp::kDefaultAgcOffLevel
                      && watch.level(1) == hl2::Hl2RxDsp::kDefaultAgcOffLevel,
                  "a radio swap does not carry the AGC-off levels across");
            backend.disconnectRadio();
        }
        {
            // A document written before the field existed.
            const QString oldSerial = QStringLiteral("AA:BB:CC:DD:EE:A3");
            const RadioSettingsScope oldScope(QStringLiteral("hl2"), oldSerial);
            check(oldScope.setFeature(
                      RadioStateMemory::featureName(), RadioStateMemory::kSchemaVersion,
                      QJsonObject{{QStringLiteral("agcMode"), QStringLiteral("slow")},
                                  {QStringLiteral("agcThreshold"), 40}}),
                  "a document without AGC-off levels is planted");
            hl2::Hl2Backend backend;
            OffLevelWatcher watch(backend);
            backend.applyRestoredState(
                RadioStateMemory::load(oldScope, backend.capabilities()));
            backend.connectRadio(hl2Request(oldSerial, 2));
            settleConnect(backend);
            Access::pushInitialState(backend);
            watch.reemit(backend, 0);
            watch.reemit(backend, 1);
            check(watch.level(0) == 10 && watch.level(1) == 10,
                  "a document without the field restores the default level of 10");
            check(nearDb(chainFixedGainDb(backend, 0), 10.0),
                  "and the WDSP channel runs the 10 dB default");
            check(backend.currentOperatingState().agcMode == QStringLiteral("slow"),
                  "the rest of that document still restores");
            backend.disconnectRadio();
        }
        {
            // The validation boundary: an out-of-range entry is dropped, not clamped.
            hl2::Hl2Backend backend;
            OffLevelWatcher watch(backend);
            RestoredRadioState remembered;
            remembered.agcOffLevels = {250, 44};
            backend.applyRestoredState(remembered);
            backend.connectRadio(hl2Request(QStringLiteral("AA:BB:CC:DD:EE:A4"), 2));
            settleConnect(backend);
            watch.reemit(backend, 0);
            watch.reemit(backend, 1);
            check(watch.level(0) == 10 && watch.level(1) == 44,
                  "an out-of-range AGC-off level falls to the default; its neighbour holds");
            backend.disconnectRadio();
        }
    }

    // ---- an automatic reconnect never takes the HL2 from another client ----
    // The gateware decodes commands from any host. An unparseable host stands
    // for the connect itself (startConnect() refuses it at once), so no socket.
    {
        hl2::Hl2Backend backend;
        QSignalSpy errors(&backend, &IRadioBackend::connectionError);
        QSignalSpy warnings(&backend, &IRadioBackend::configurationWarning);
        RadioConnectRequest retry;
        retry.host = QStringLiteral("not-an-address");
        retry.automaticReconnect = true;
        backend.armBusyProbeForTest(retry);
        backend.busyProbeForTest()->answerForTest(true);
        check(errors.isEmpty() && warnings.count() == 1,
              "a busy HL2: no reconnect, and the operator is told once");
        backend.armBusyProbeForTest(retry);
        backend.busyProbeForTest()->answerForTest(false);
        check(errors.count() == 1, "a free HL2: the reconnect goes ahead");
        backend.armBusyProbeForTest(retry);
        backend.busyProbeForTest()->answerForTest(std::nullopt);
        check(errors.count() == 1, "no reply: the HL2 waits (one streaming to another host does not answer)");
        backend.armBusyProbeForTest(retry);
        backend.disconnectRadio();
        backend.busyProbeForTest()->answerForTest(false);
        check(errors.count() == 1, "a disconnect during the probe cancels the reconnect");
    }

    // ---- the reconnect busy probe asks the port the radio was reached on ----
    // A relay listens elsewhere; asking 1024 gets no answer, and silence never
    // proceeds, so every automatic reconnect would wait forever.
    {
        hl2::Hl2Backend backend;
        hl2::PortRecordingProbe* probe = hl2::Hl2ReconnectPortTestAccess::installRecordingProbe(backend);
        RadioConnectRequest retry;
        retry.host = QStringLiteral("192.0.2.30");   // TEST-NET-1; the probe opens nothing
        retry.automaticReconnect = true;
        retry.port = 1030;
        backend.connectRadio(retry);
        retry.port = 0;
        backend.connectRadio(retry);
        check(probe->ports == QList<quint16>({1030, 1024}),
              "the busy probe asks the relay's port, and 1024 when the request names none");
        backend.disconnectRadio();
    }

    return g_failures == 0 ? 0 : 1;
}
