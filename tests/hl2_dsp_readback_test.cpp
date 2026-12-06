// The DSP read-back: does it report the DSP, or does it report the request?
//
// §8's first "still missing" item exists because `get_state` answers from the
// MODEL, so a control that moves the model and never reaches the DSP reads as
// "the control does nothing" — the hardest symptom to act on, because it is
// indistinguishable from the operator having misunderstood the control.
//
// A read-back is only worth having if it can FAIL to agree with the request.
// So these cases are not "the accessor returns something": they are that the
// value MOVES when the DSP is reconfigured, and that it does NOT move when
// only the request does. A read-back that returned its own input would pass a
// test written the first way and be worthless.

#include "TestSettingsProfile.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/hl2/MetisClient.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "core/backends/hl2/Hl2TxLevelPolicy.h"

#include <QCoreApplication>
#include <QEvent>
#include <QJsonObject>
#include <QVariantList>
#include <QVariantMap>

#include <cmath>
#include <cstdio>
#include <string>

namespace AetherSDR::hl2 {

// Seeds only the real modulator, on its owning thread. No connectRadio(),
// discovery, WDSP RX opens, transport start or TX audio processing occurs.
struct Hl2DspReadbackTestAccess {
    static bool configure(Hl2Backend& backend, Qt::ConnectionType type = Qt::BlockingQueuedConnection)
    {
        return QMetaObject::invokeMethod(backend.m_txDsp, [&backend] {
            backend.m_txDsp->configure(Hl2TxDsp::Config{});
        }, type);
    }
    static void tearDown(Hl2Backend& backend) { backend.tearDownReceivers(); }
    static void linkDown(Hl2Backend& backend)
    {
        QMetaObject::invokeMethod(backend.m_metis, "linkDown", Qt::BlockingQueuedConnection);
        QCoreApplication::sendPostedEvents(&backend, QEvent::MetaCall);
    }
    static void linkUp(Hl2Backend& backend)
    {
        // The main-thread session startup handler stays queued and is removed
        // at destruction. A wire transition alone does not reconfigure DSP.
        QMetaObject::invokeMethod(backend.m_metis, "linkUp", Qt::BlockingQueuedConnection);
    }
    static void pushInitialState(Hl2Backend& backend) { backend.pushInitialState(); }
    static int micLevel(const Hl2Backend& backend) { return backend.m_micLevel; }
    static void connectFailed(Hl2Backend& backend)
    {
        QMetaObject::invokeMethod(backend.m_metis, "connectFailed", Qt::BlockingQueuedConnection,
                                  Q_ARG(QString, QStringLiteral("injected failure")));
        QCoreApplication::sendPostedEvents(&backend, QEvent::MetaCall);
    }
};

}  // namespace AetherSDR::hl2

using AetherSDR::hl2::Hl2Backend;
using AetherSDR::hl2::Hl2TxDsp;

static int g_failures = 0;
static void check(bool ok, const char* what)
{
    std::printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        ++g_failures;
    }
}
static bool near(double a, double b) { return std::abs(a - b) < 1e-9; }

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("hl2-dsp-readback-test"));
    QCoreApplication app(argc, argv);
    check(profile.isValid(), "settings are isolated");
    std::printf("\n  DSP read-back — reports the DSP, not the request\n\n");

    Hl2TxDsp dsp;
    const auto unconfigured = [](const QVariantList& chains) {
        return chains.size() == 1
            && chains.first().toMap() == QVariantMap{
                {QStringLiteral("chain"), QStringLiteral("hl2-tx")},
                {QStringLiteral("level"), QStringLiteral("not-configured")}};
    };
    check(!dsp.isConfigured() && unconfigured(Hl2Backend::gatherDspChains({}, &dsp)),
          "a fresh modulator reports no configuration fields");

    // 1. What it was configured with is what it reports.
    Hl2TxDsp::Config a;
    a.inputSampleRateHz = 24000;
    a.outputSampleRateHz = 48000;
    a.dspBlockSize = 512;
    a.filterLowHz = 300.0;
    a.filterHighHz = 2700.0;
    a.alcTargetPeak = 0.85;
    a.alcReleaseSec = 0.500;
    std::string err;
    check(dsp.configure(a, &err), "the modulator accepts a configuration");
    check(dsp.config().filterLowHz == 300.0 && dsp.config().filterHighHz == 2700.0,
          "the read-back reports the passband it was configured with");
    // Was the ALC "quartet" until alcMaxGainDb and alcHoldBelowDbfs were deleted
    // with the stage's makeup half; the remaining fields are the target and the
    // two time constants, and the pair below is what case 2 then moves.
    check(near(dsp.config().alcTargetPeak, 0.85)
              && near(dsp.config().alcReleaseSec, 0.500),
          "the read-back reports the ALC fields it was configured with");
    check(dsp.config().dspBlockSize == 512 && dsp.config().outputSampleRateHz == 48000,
          "the read-back reports rates and block size");

    // 2. IT MOVES. A read-back that returns a constant would satisfy case 1
    //    and prove nothing, so reconfigure and require the value to change.
    Hl2TxDsp::Config b = a;
    b.filterLowHz = 150.0;
    b.filterHighHz = 3000.0;
    b.alcReleaseSec = 0.250;
    check(dsp.configure(b, &err), "the modulator accepts a second configuration");
    check(dsp.config().filterLowHz == 150.0 && dsp.config().filterHighHz == 3000.0,
          "the read-back MOVED when the DSP was reconfigured");
    check(near(dsp.config().alcReleaseSec, 0.250),
          "the ALC release constant moved with it");

    // 3. THE DEAD-SLIDER CASE, which is the whole reason the verb exists.
    //    Change the REQUEST without reaching the DSP, and the read-back must
    //    keep reporting what the DSP actually has. Here the request is a local
    //    Config the caller has edited and not applied — exactly the shape of a
    //    control that updates the model and never crosses the seam.
    Hl2TxDsp::Config requested = b;
    requested.filterLowHz = 100.0;
    requested.filterHighHz = 3900.0;
    check(requested.filterLowHz != dsp.config().filterLowHz,
          "the request and the DSP now disagree, which is the defect's shape");
    check(dsp.config().filterLowHz == 150.0,
          "the read-back still reports the DSP, NOT the unapplied request");

    // 4. And once the request IS applied, the disagreement closes. Without
    //    this, case 3 could pass on a read-back that had simply stuck.
    check(dsp.configure(requested, &err), "applying the request succeeds");
    check(dsp.config().filterLowHz == 100.0 && dsp.config().filterHighHz == 3900.0,
          "applying it closes the disagreement");

    // ---- ownership: the gather answers from the snapshot it is handed -----
    //
    // Hl2Backend::dspChains() runs its gather on the I/O thread, and m_rx is
    // declared GUI THREAD ONLY: createPanadapter()'s push_back reallocates and
    // removePanadapter()'s erase shifts, either of which can pull the storage
    // out from under a reader midway. The first version iterated m_rx and
    // review caught it (#5401).
    //
    // The invariant is now enforced where it cannot rot: gatherDspChains() is a
    // STATIC member over the two lists it may read, so it has no `this` and the
    // whole body is unable to name m_rx — through a rename, a helper, or an
    // alias alike. That is the compiler's job, not a test's, and it replaces
    // the source scan an earlier revision of this file used.
    //
    // What is left for a test is the behavioural half: that the answer is a
    // function of the snapshot passed in and of nothing else. Substitute the
    // snapshot, and the reply must follow it — in length, in index, and in the
    // values it reports. A gather reading some other list would keep answering
    // the same thing while the argument changed.
    {
        check(Hl2Backend::gatherDspChains({}, nullptr).isEmpty(),
              "an empty snapshot with no TX chain gathers nothing");

        // Length and index come from the snapshot. Null entries are deliberate:
        // a receiver that exists with no channel behind it is a state worth
        // seeing, and it keeps this case free of any WDSP channel.
        const QVariantList three = Hl2Backend::gatherDspChains(
            {nullptr, nullptr, nullptr}, nullptr);
        check(three.size() == 3, "three receivers in gives three chains out");
        const QVariantList one = Hl2Backend::gatherDspChains({nullptr}, nullptr);
        check(one.size() == 1,
              "and ONE receiver in gives one — the count follows the argument");
        bool indexed = true;
        for (int i = 0; i < three.size(); ++i) {
            const QVariantMap e = three.at(i).toMap();
            indexed = indexed
                      && e.value(QStringLiteral("chain")).toString()
                             == QLatin1String("rx-wdsp")
                      && e.value(QStringLiteral("receiver")).toInt() == i
                      && e.value(QStringLiteral("level")).toString()
                             == QLatin1String("not-configured");
        }
        check(indexed,
              "each entry is indexed by its position in the snapshot, and an "
              "empty slot reports not-configured rather than vanishing");

        // The TX chain's VALUES come from the modulator handed in, and move
        // when it does. `dsp` above is configured with the passband from case
        // 4 (100/3900), so this also pins that the gather reads the DSP's own
        // config rather than a copy taken earlier.
        const QVariantList tx = Hl2Backend::gatherDspChains({}, &dsp);
        check(tx.size() == 1, "a modulator with no receivers gathers one chain");
        const QVariantMap t = tx.isEmpty() ? QVariantMap{} : tx.at(0).toMap();
        check(t.value(QStringLiteral("chain")).toString() == QLatin1String("hl2-tx")
                  && t.value(QStringLiteral("level")).toString()
                         == QLatin1String(AETHER_HL2_TX_TXA ? "channel-config" : "dsp-config"),
              "it is named and levelled as the TX chain");
        check(near(t.value(QStringLiteral("filterLowHz")).toDouble(), 100.0)
                  && near(t.value(QStringLiteral("filterHighHz")).toDouble(), 3900.0),
              "and reports the modulator's CURRENT passband");

        // WHICH MODULATOR PRODUCED THE SIGNAL. There is no runtime switch --
        // AETHER_HL2_TX_TXA decides it at build time and the other chain is not
        // in the process -- so this is not a control, it is the readback that
        // makes a transmit bug report actionable. Checked against the macro
        // rather than against a literal, so the day the default flips this
        // fails to compile a wrong expectation rather than passing quietly.
        check(t.value(QStringLiteral("modulator")).toString()
                  == QLatin1String(AETHER_HL2_TX_TXA ? "wdsp-txa" : "phasing"),
              "the TX chain names the modulator this binary was built with");
        // The level-4 reads exist exactly where a WDSP channel does, and the
        // fault counter is present WHENEVER the channel is -- including at
        // zero. "No blocks were dropped" and "nobody counted" must not look the
        // same: that they did is the whole reason the prior TXA attempt failed
        // silently, and the reason this is a build flag at all.
        if (AETHER_HL2_TX_TXA) {
            check(t.value(QStringLiteral("dspBlockSize")).toInt() == 1024
                      && t.value(QStringLiteral("inputBlockSize")).toInt() == 512,
                  "TXA readback distinguishes DSP-rate and input-rate block sizes");
            check(t.value(QStringLiteral("wdspChannelId")).toInt() >= 0,
                  "the TXA modulator reports the channel WDSP allocated");
            check(t.contains(QStringLiteral("modulatorFaultBlocks")),
                  "and reports dropped blocks even when there are none");
        } else {
            check(!t.contains(QStringLiteral("wdspChannelId")),
                  "the phasing modulator claims no WDSP channel");
        }

        dsp.setMode(WdspChannel::Mode::Lsb);
        const QVariantMap lsb = Hl2Backend::gatherDspChains({}, &dsp).last().toMap();
        check(near(lsb.value(QStringLiteral("filterLowHz")).toDouble(),
                   AETHER_HL2_TX_TXA ? -3900.0 : 100.0)
                  && near(lsb.value(QStringLiteral("filterHighHz")).toDouble(),
                          AETHER_HL2_TX_TXA ? -100.0 : 3900.0),
              "LSB reports the signed passband accepted by the TXA channel");
        if (AETHER_HL2_TX_TXA) {
            dsp.setFilter(0.0, 0.0); // Refused by WdspChannel; readback stays applied.
            const QVariantMap refused = Hl2Backend::gatherDspChains({}, &dsp).last().toMap();
            check(near(refused.value(QStringLiteral("filterLowHz")).toDouble(), -3900.0)
                      && near(refused.value(QStringLiteral("filterHighHz")).toDouble(), -100.0),
                  "a refused filter request does not overwrite applied readback");
            dsp.setFilter(100.0, 3900.0);
        }
        dsp.setMode(WdspChannel::Mode::Usb);
        const QVariantMap usb = Hl2Backend::gatherDspChains({}, &dsp).last().toMap();
        check(near(usb.value(QStringLiteral("filterLowHz")).toDouble(), 100.0)
                  && near(usb.value(QStringLiteral("filterHighHz")).toDouble(), 3900.0),
              "USB readback follows the running channel back to positive edges");

        Hl2TxDsp::Config moved = dsp.config();
        moved.filterLowHz = 200.0;
        moved.filterHighHz = 2800.0;
        check(dsp.configure(moved, &err), "the modulator takes a further change");
        const QVariantList after = Hl2Backend::gatherDspChains({}, &dsp);
        const QVariantMap t2 = after.isEmpty() ? QVariantMap{} : after.at(0).toMap();
        check(near(t2.value(QStringLiteral("filterLowHz")).toDouble(), 200.0)
                  && near(t2.value(QStringLiteral("filterHighHz")).toDouble(), 2800.0),
              "which the gather reports — the values track the object passed in");

        // Both halves at once, in order: receivers first, TX last.
        const QVariantList both = Hl2Backend::gatherDspChains({nullptr, nullptr},
                                                              &dsp);
        check(both.size() == 3, "two receivers and a modulator gather three chains");
        check(!both.isEmpty()
                  && both.last().toMap().value(QStringLiteral("chain")).toString()
                         == QLatin1String("hl2-tx"),
              "with the TX chain last, after the receivers");
    }

    // Refusal invalidates read-back; ordinary unkey/reset does not.
    check(dsp.isConfigured(), "successful configuration marks the chain valid");
    dsp.reset();
    check(dsp.isConfigured()
              && !unconfigured(Hl2Backend::gatherDspChains({}, &dsp)),
          "unkey reset preserves the configured chain");
    Hl2TxDsp::Config invalid = a;
    invalid.inputSampleRateHz = 0;
    check(!dsp.configure(invalid, &err)
              && unconfigured(Hl2Backend::gatherDspChains({}, &dsp)),
          "invalid rates withdraw a previously valid configuration");
    check(dsp.configure(a, &err), "a valid retry restores configuration");
    invalid = a;
    invalid.outputSampleRateHz = 48001;
    check(!dsp.configure(invalid, &err)
              && unconfigured(Hl2Backend::gatherDspChains({}, &dsp)),
          "a refused non-integer ratio also withdraws configuration");
    check(dsp.configure(a, &err), "configuration can be restored after refusal");
    dsp.invalidateConfiguration();
    check(unconfigured(Hl2Backend::gatherDspChains({}, &dsp)),
          "session deactivation hides all previous-session values");

    // Actual backend lifecycle, without ever starting a transport. dspChains()
    // answers from a cache the I/O thread publishes into: a configure is seen
    // once settled, and every withdrawal is seen AT ONCE, with no settle, then
    // again after the I/O queue has drained behind it.
    {
        using Access = AetherSDR::hl2::Hl2DspReadbackTestAccess;
        Hl2Backend backend;
        const auto settled = [&backend] {
            backend.settleDspChainsForTest();
            return backend.dspChains();
        };
        check(unconfigured(backend.dspChains()), "fresh backend reports TX not-configured");
        check(unconfigured(settled()), "and a fresh gather agrees");
        check(Access::configure(backend) && !unconfigured(settled()),
              "backend reads its configured I/O-owned modulator");
        backend.disconnectRadio();
        check(unconfigured(backend.dspChains()), "disconnect withdraws the session config");
        check(unconfigured(settled()), "and the I/O thread's next publish agrees");
        check(Access::configure(backend, Qt::QueuedConnection), "queue a new configuration");
        backend.disconnectRadio();
        check(unconfigured(backend.dspChains()),
              "cancellation withdraws a configuration already queued");
        check(unconfigured(settled()),
              "cancellation invalidation runs after a configuration already queued");
        check(Access::configure(backend), "restore before receiver teardown");
        check(!unconfigured(settled()), "restored");
        Access::tearDown(backend);
        check(unconfigured(backend.dspChains()), "receiver teardown withdraws TX read-back");
        check(unconfigured(settled()), "and stays withdrawn once the I/O queue drains");
        check(Access::configure(backend), "restore before injected link loss");
        check(!unconfigured(settled()), "restored before link loss");
        Access::linkDown(backend);
        check(!unconfigured(backend.dspChains()),
              "link loss preserves the applied configuration of retained DSP");
        check(!unconfigured(settled()), "and the I/O thread still reports it");
        check(Access::configure(backend), "restore before injected connection failure");
        check(!unconfigured(settled()), "restored before connection failure");
        Access::connectFailed(backend);
        check(unconfigured(backend.dspChains()), "connection failure withdraws TX read-back");
        check(unconfigured(settled()), "and stays withdrawn once the I/O queue drains");
        check(Access::configure(backend), "restore before transient link loss");
        check(!unconfigured(settled()), "restored before transient link loss");
        Access::linkDown(backend);
        check(!unconfigured(settled()), "transient silence retains config");
        Access::linkUp(backend);
        check(!unconfigured(settled()), "link resume preserves the same valid config");
    }

    // A restored MIC level is a one-shot connect seed. MetisClient re-emits
    // linkUp after transient EP6 silence without a new connectRadio(), so
    // leaving the staged value armed would replay stale disk state over an
    // operator change made during the live session.
    {
        using Access = AetherSDR::hl2::Hl2DspReadbackTestAccess;
        Hl2Backend backend;
        AetherSDR::RestoredRadioState restored;
        restored.extensionSchemaVersion = 1;
        // Under micPercent, as every document this build writes is, so the
        // case about the seed being one-shot does not silently become a
        // migration case as well.
        restored.extension = QJsonObject{
            {QStringLiteral("txSetpoints"),
             QJsonObject{{QStringLiteral("micPercent"), 70}}}};
        backend.applyRestoredState(restored);

        Access::pushInitialState(backend);
        check(Access::micLevel(backend) == 70,
              "the stored MIC level seeds the first link-up");

        backend.setMicGain(80);
        Access::pushInitialState(backend);
        check(Access::micLevel(backend) == 80,
              "a transient link-up does not replay stale MIC state");
    }

    // The percent lives under micPercent and is taken as written. A document
    // without it is a legacy one: micLevel means what its curve said. A curve-2
    // level above unity (modulator gain) has no attenuator equivalent and
    // becomes 100 %; at or below unity it becomes the percent with the same
    // attenuation; 0 stays a mute. Curve 1 (unstamped) goes through curve 2
    // first. A legacy micLevel stamped curve 3 was already a percent (builds of
    // this change before the key moved). The migrated level is written back
    // under micPercent, so the migration is one-shot.
    {
        using Access = AetherSDR::hl2::Hl2DspReadbackTestAccess;
        // A fresh backend per row: applyRestoredState arms a one-shot seed.
        const auto restoredLevel = [](const QJsonObject& txSetpoints) {
            Hl2Backend backend;
            backend.setMicGain(77);   // a live level the restore must replace
            AetherSDR::RestoredRadioState restored;
            restored.extensionSchemaVersion = 1;
            restored.extension =
                QJsonObject{{QStringLiteral("txSetpoints"), txSetpoints}};
            backend.applyRestoredState(restored);
            Access::pushInitialState(backend);
            return Access::micLevel(backend);
        };
        struct Row { int stored; int percent; };
        // Curve 2 -> percent: 100 * 10^((L - 50) * 0.4 / 20), nearest.
        const Row curve2[] = {{0, 0},   {1, 10},  {10, 16},  {25, 32},  {40, 63},
                              {49, 95}, {50, 100}, {51, 100}, {75, 100}, {100, 100}};
        for (const Row& row : curve2) {
            const int got = restoredLevel(QJsonObject{
                {QStringLiteral("micLevel"), row.stored},
                {QStringLiteral("micLevelCurve"), 2}});
            std::printf("  mic curve 2: %3d restores as %3d %% (want %3d)\n",
                        row.stored, got, row.percent);
            check(got == row.percent, "a curve-2 level migrates to the client attenuator");
        }
        // Curve 1 (no stamp): 70 was +8 dB, 30 was -8 dB.
        const Row curve1[] = {{0, 0}, {30, 40}, {50, 100}, {70, 100}, {100, 100}};
        for (const Row& row : curve1) {
            const int got = restoredLevel(
                QJsonObject{{QStringLiteral("micLevel"), row.stored}});
            std::printf("  mic curve 1: %3d restores as %3d %% (want %3d)\n",
                        row.stored, got, row.percent);
            check(got == row.percent, "an unstamped (curve-1) level migrates too");
        }
        check(restoredLevel(QJsonObject{
                  {QStringLiteral("micLevel"), 70},
                  {QStringLiteral("micLevelCurve"),
                   AetherSDR::hl2::kMicLevelCurve}}) == 70,
              "a legacy level stamped curve 3 is a percent and taken as written");
        // micPercent is read as written: 40 would migrate to 63 as curve 1.
        for (const int percent : {0, 1, 40, 70, 100}) {
            const int got = restoredLevel(
                QJsonObject{{QStringLiteral("micPercent"), percent}});
            std::printf("  micPercent: %3d restores as %3d %%\n", percent, got);
            check(got == percent, "a stored micPercent is taken as written");
        }
        check(restoredLevel(QJsonObject{
                  {QStringLiteral("micPercent"), 30},
                  {QStringLiteral("micLevel"), 100},
                  {QStringLiteral("micLevelCurve"), 2}}) == 30,
              "micPercent wins over a legacy micLevel in the same document");
        check(restoredLevel(QJsonObject{
                  {QStringLiteral("micPercent"), 250},
                  {QStringLiteral("micLevel"), 40},
                  {QStringLiteral("micLevelCurve"), 2}}) == 77,
              "an unreadable micPercent is dropped, not replaced by the legacy key");
        check(restoredLevel(QJsonObject{
                  {QStringLiteral("filterLowHz"), 300}}) == 100,
              "a radio with no stored level starts at 100 %, the Flex PC default");
    }

    if (g_failures == 0) {
        std::printf("\nALL PASS\n");
        return 0;
    }
    std::printf("\nFAILURES PRESENT\n");
    return 1;
}
