// The HL2 "TX proc" applet and the surfaces that show who runs each voice
// function, against the real Hl2Backend's txprocessing.* verbs. Socket-free:
// MetisClient is never started, nothing is keyed (the keyed state is a flag).
//
//   T-UI-1  the applet binds only to a backend that declares hl2.txprocessing,
//           and says so (availabilityChanged), as PureSignal does
//   T-UI-2  every control writes this radio's TxProcessing document and reads
//           it back; the EQ row writes the EQ applet's TX bands
//   T-UI-3  a stored change reaches the modulator's wanted set and the stage
//           meters at once (it takes effect from the next over)
//   T-UI-4  refused while keyed: by the backend, and by the applet, which
//           dims every control with the reason; EQ bands wait for unkey
//   T-UI-5  owner chips follow the owner policy, per source: the microphone
//           and TCI voice can differ
//   T-UI-6  dim, never hide: unbound, keyed, Hang and CESSB are dimmed with
//           a stated reason and stay visible; the CFC delay text is true here
//   T-UI-7  accessible names and descriptions on every control
//   T-UI-8  ships off: a radio with no row has every stage off, and switching
//           a stage on and off again leaves nothing wanted
//   T-UI-9  P/CW's Source line (status) and AetherTX's "In use by the radio"
//           row (StageTabBar note)
//   T-UI-10 binding, replies, statuses and reconnects never write a radio's
//           row: two radios keep their own EQ curves; only an operator's band
//           edit is written, to the radio it was made for
//   T-UI-11 the backend advertises voice processing and accepts its settings
//   T-UI-12 dragging an EQ applet band writes the row a bounded few times, not
//           once per slider tick, and the last value is the one stored

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/RadioSettingsScope.h"
#include "core/TxProcessingOwnerView.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "gui/PhoneCwApplet.h"
#include "gui/StageTabBar.h"
#include "gui/TxProcApplet.h"

#include <QApplication>
#include <QCheckBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QLabel>
#include <QPushButton>
#include <QSignalSpy>
#include <QSlider>
#include <QThread>

#include <cstdio>

namespace AetherSDR::hl2 {
struct Hl2TxProcessingVerbTestAccess {
    static void prepare(Hl2Backend& b, const QString& serial) { b.m_radioSerial = serial; }
    static void setKeyed(Hl2Backend& b, bool keyed) { b.m_keyed = keyed; }
    static void setConnected(Hl2Backend& b, bool on) { b.m_connected = on; }
    // What a (re)connect announces for the bound radio.
    static void emitStatus(Hl2Backend& b)
    {
        emit b.extensionStatus(QStringLiteral("hl2"), QStringLiteral("txprocessing"),
                               b.txProcessingFields());
    }
    static const WdspChannel::TxVoiceStages& wanted(const Hl2Backend& b) { return b.m_txStagesWanted; }
    // What the modulator holds as its wanted set, after its queue has run.
    static WdspChannel::TxVoiceStages dspWanted(Hl2Backend& b)
    {
        WdspChannel::TxVoiceStages out;
        QMetaObject::invokeMethod(b.m_txDsp, [&] { out = b.m_txDsp->config().txStages; },
                                  Qt::BlockingQueuedConnection);
        return out;
    }
};
}  // namespace AetherSDR::hl2

using namespace AetherSDR;
using hl2::Hl2Backend;
using Access = hl2::Hl2TxProcessingVerbTestAccess;
using F = TxVoiceFunction;
using O = TxFunctionOwner;

namespace {

int failures = 0;

void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) {
        ++failures;
    }
}

const QString kSerial = QStringLiteral("00:1C:C0:00:7A:01");

TxProcessingSettings stored()
{
    return TxProcessingSettings::load(RadioSettingsScope(QStringLiteral("hl2"), kSerial));
}

template <typename T>
T* child(QWidget& w, const char* name)
{
    return w.findChild<T*>(QString::fromLatin1(name));
}

const char* const kToggles[] = {"txProcRotatorEnable", "txProcEqEnable", "txProcLevelerEnable",
                                "txProcCfcEnable", "txProcCompEnable", "txProcCessbEnable"};
const char* const kSliders[] = {"txProcRotatorCorner", "txProcRotatorStages",
                                "txProcLevelerMaxGain", "txProcLevelerDecay",
                                "txProcCfcPrecomp", "txProcCompLevel"};
const char* const kChips[] = {"txProcRotatorOwner", "txProcEqOwner", "txProcLevelerOwner",
                              "txProcCfcOwner", "txProcCompOwner", "txProcCessbOwner"};

void visibilityAndDimming()
{
    TxProcApplet applet;
    check(!applet.isAvailable(), "T-UI-1: unbound, the applet is not available");
    RadioCapabilities none;
    check(!TxProcApplet::supports(none), "T-UI-1: a radio without hl2.txprocessing is not supported");
    applet.setBackend(nullptr);
    check(!applet.isAvailable(), "T-UI-1: a null backend leaves it unavailable");

    // Unbound: every control is there, dimmed, with the reason.
    bool allThere = true, allDimmed = true, reasons = true;
    for (const char* n : kToggles) {
        auto* b = child<QPushButton>(applet, n);
        allThere = allThere && b && !b->isHidden();
        allDimmed = allDimmed && b && !b->isEnabled();
        reasons = reasons && b && b->accessibleDescription() == QStringLiteral("Hermes-Lite 2 only");
    }
    for (const char* n : kSliders) {
        auto* s = child<QSlider>(applet, n);
        allThere = allThere && s && !s->isHidden();
        allDimmed = allDimmed && s && !s->isEnabled();
        reasons = reasons && s && s->accessibleDescription() == QStringLiteral("Hermes-Lite 2 only");
    }
    check(allThere, "T-UI-6: unbound, every toggle and slider is there and not hidden");
    check(allDimmed && reasons, "T-UI-6: ... dimmed, with the reason on the accessible channel");
    check(applet.statusText() == QStringLiteral("Hermes-Lite 2 only"),
          "T-UI-6: the status line says why");

    auto* hang = child<QSlider>(applet, "txProcLevelerHang");
    auto* hangWhy = child<QLabel>(applet, "txProcLevelerHangReason");
    check(hang && !hang->isHidden() && !hang->isEnabled()
              && hang->accessibleDescription().contains(QStringLiteral("not available in the radio leveler"))
              && hangWhy && hangWhy->text().contains(QStringLiteral("not available in the radio leveler")),
          "T-UI-6: Hang is dimmed, never hidden, with its reason visible and announced");
    auto* cessb = child<QPushButton>(applet, "txProcCessbEnable");
    auto* cessbNote = child<QLabel>(applet, "txProcCessbNote");
    check(cessb && !cessb->isHidden()
              && cessb->property("baseDescription").toString().contains(QStringLiteral("Runs only with COMP"))
              && cessbNote && !cessbNote->isHidden(),
          "T-UI-6: CESSB is a toggle like the others, and says it runs only with COMP");
    auto* delay = child<QLabel>(applet, "txProcCfcDelay");
    check(delay && delay->text().contains(QStringLiteral("75 ms"))
              && delay->text().contains(QStringLiteral("4096")),
          "T-UI-6: the CFC delay text is this branch's (4096 samples, about 75 ms)");

    // T-UI-7: names and descriptions.
    bool named = true;
    for (const char* n : kToggles) {
        auto* b = child<QPushButton>(applet, n);
        named = named && b && !b->accessibleName().isEmpty();
    }
    for (const char* n : kSliders) {
        auto* s = child<QSlider>(applet, n);
        named = named && s && !s->accessibleName().isEmpty();
    }
    for (const char* n : kChips) {
        auto* c = child<QLabel>(applet, n);
        named = named && c && !c->accessibleName().isEmpty() && !c->accessibleDescription().isEmpty();
    }
    check(named, "T-UI-7: every toggle, slider and owner chip has an accessible name (chips a description)");
    auto* curve = applet.findChild<QWidget*>(QStringLiteral("txProcCfcCurve"));
    check(curve && !curve->accessibleName().isEmpty()
              && curve->accessibleDescription().contains(QStringLiteral("Hz")),
          "T-UI-7: the painted CFC curve carries its text equivalent");
    auto* state = child<QLabel>(applet, "txProcState");
    check(state && state->accessibleName() == state->text(),
          "T-UI-7: the status line's text is its accessible name");
    auto* drawer = child<QPushButton>(applet, "txProcSettingsToggle");
    check(drawer && !drawer->accessibleName().isEmpty() && !drawer->accessibleDescription().isEmpty(),
          "T-UI-7: the Settings drawer toggle says expanded or collapsed");
    check(!applet.findChild<QPushButton*>(QStringLiteral("txProcSave"))
              && !applet.findChild<QPushButton*>(QStringLiteral("txProcCopy")),
          "T-UI-6: no Save or Copy-to-another-radio buttons");
}

void writesThroughTheBackend()
{
    Hl2Backend b;
    Access::prepare(b, kSerial);
    TxProcApplet applet;
    QSignalSpy avail(&applet, &TxProcApplet::availabilityChanged);
    applet.setBackend(&b);
    check(applet.isAvailable() && avail.count() == 1 && avail.at(0).at(0).toBool(),
          "T-UI-1: an HL2 backend binds the applet, and it says so");

    // T-UI-8: a radio with no row has every stage off.
    check(applet.settings() == TxProcessingSettings{} && !Access::wanted(b).anyEnabled(),
          "T-UI-8: no row: the applet reads every stage off, and nothing is wanted");
    check(applet.statusText() == QStringLiteral("Ready. Changes apply from the next over."),
          "T-UI-2: the status line says when a change takes effect");

    // T-UI-2: each control writes the document and reads it back.
    auto* comp = child<QPushButton>(applet, "txProcCompEnable");
    comp->click();
    check(stored().compressor.wanted && applet.settings().compressor.wanted && comp->isChecked(),
          "T-UI-2: COMP writes compressor.wanted and shows what was stored");
    child<QSlider>(applet, "txProcCompLevel")->setValue(7);
    check(stored().compressor.gainDb == 7.0 && applet.settings().compressor.gainDb == 7.0,
          "T-UI-2: the compressor level writes gainDb");
    auto* cessbToggle = child<QPushButton>(applet, "txProcCessbEnable");
    cessbToggle->click();
    check(stored().cessb.wanted && applet.settings().cessb.wanted && cessbToggle->isChecked(),
          "T-UI-2: CESSB writes cessb.wanted and shows what was stored");
    check(applet.owners().mic(F::Cessb) == O::Radio,
          "T-UI-2: CESSB with the radio's compressor: the radio runs it");
    applet.setAetherTxRunning(aetherTxRunningMask(false, 0, true, 0.0f, false));
    check(applet.owners().mic(F::Cessb) == O::Off && applet.owners().tciVoice(F::Cessb) == O::Radio,
          "T-UI-2: AetherTX compresses the microphone: no radio CESSB for it, still for TCI voice");
    applet.setAetherTxRunning(0);
    child<QPushButton>(applet, "txProcRotatorEnable")->click();
    child<QSlider>(applet, "txProcRotatorCorner")->setValue(400);
    child<QSlider>(applet, "txProcRotatorStages")->setValue(6);
    check(stored().phaseRotator.wanted && stored().phaseRotator.cornerHz == 400.0
              && stored().phaseRotator.stages == 6,
          "T-UI-2: the phase rotator's switch, corner and stages are written");
    child<QPushButton>(applet, "txProcLevelerEnable")->click();
    child<QSlider>(applet, "txProcLevelerMaxGain")->setValue(12);
    child<QSlider>(applet, "txProcLevelerDecay")->setValue(800);
    check(stored().leveler.wanted && stored().leveler.maxGainDb == 12.0
              && stored().leveler.decayMs == 800,
          "T-UI-2: the leveler's switch, max gain and decay are written");
    child<QPushButton>(applet, "txProcCfcEnable")->click();
    child<QSlider>(applet, "txProcCfcPrecomp")->setValue(4);
    check(stored().cfc.wanted && stored().cfc.precompDb == 4.0,
          "T-UI-2: the CFC's switch and pre-comp are written");
    const std::array<int, 8> bands{1, 2, 3, 4, -1, -2, -3, -4};
    applet.setEqBands(bands);
    check(!stored().eq.wanted && stored().eq.bands == TxProcessingSettings::Eq{}.bands,
          "T-UI-2: EQ bands are not written while the radio's EQ is off");
    child<QPushButton>(applet, "txProcEqEnable")->click();
    check(stored().eq.wanted && stored().eq.bands == TxProcApplet::radioEqBands(bands),
          "T-UI-2: switching the radio's EQ on writes the EQ applet's TX bands with it");
    const std::array<int, 8> flat{};
    applet.setEqBands(flat);
    check(stored().eq.bands == TxProcApplet::radioEqBands(flat),
          "T-UI-2: an EQ applet band change is written while the radio's EQ is on");
    check(stored() == applet.settings(), "T-UI-2: the applet shows exactly what is stored");

    // T-UI-3: the stored change is the modulator's wanted set now.
    const WdspChannel::TxVoiceStages& w = Access::wanted(b);
    check(w.compressor.enabled && w.compressor.gainDb == 7.0 && w.leveler.enabled
              && w.cfc.enabled && w.eq.enabled && w.phaseRotator.enabled,
          "T-UI-3: the backend's wanted set follows the stored document at once");
    const WdspChannel::TxVoiceStages dsp = Access::dspWanted(b);
    check(dsp.compressor.enabled && dsp.leveler.maxGainDb == 12.0 && dsp.eq.enabled,
          "T-UI-3: ... and reaches the modulator (Hl2TxDsp::setTxVoiceStages)");
    {
        Access::setConnected(b, true);
        QSignalSpy defined(&b, &IRadioBackend::meterDefined);
        QSignalSpy removed(&b, &IRadioBackend::meterRemoved);
        child<QPushButton>(applet, "txProcCfcEnable")->click();
        bool cfcRemoved = false;
        for (const auto& args : removed) {
            cfcRemoved = cfcRemoved || args.at(0).toInt() == 15;
        }
        check(!stored().cfc.wanted && cfcRemoved,
              "T-UI-3: switching the CFC off withdraws TX:CFCGAIN while connected");
        removed.clear();
        defined.clear();
        child<QPushButton>(applet, "txProcCfcEnable")->click();
        bool cfcDefined = false;
        for (const auto& args : defined) {
            cfcDefined = cfcDefined || args.at(0).value<MeterDef>().name == QStringLiteral("CFCGAIN");
        }
        check(cfcDefined, "T-UI-3: ... and switching it on declares it again");
        Access::setConnected(b, false);
    }

    // T-UI-4: refused while keyed.
    Access::setKeyed(b, true);
    {
        QSignalSpy errors(&b, &IRadioBackend::extensionError);
        TxProcessingSettings off;
        QJsonObject doc;
        TxProcessingSettings::mergeInto(doc, off);
        b.invokeExtension(QStringLiteral("hl2"), QStringLiteral("txprocessing.set"), 77,
                          doc.toVariantMap());
        check(errors.count() == 1 && stored().compressor.wanted,
              "T-UI-4: the backend refuses a set while keyed, and nothing is written");
    }
    applet.setTransmitting(true);
    bool dimmed = true;
    for (const char* n : kToggles) {
        auto* t = child<QPushButton>(applet, n);
        dimmed = dimmed && !t->isEnabled() && !t->isHidden()
            && t->accessibleDescription() == QStringLiteral("On the air. Unkey to change.");
    }
    check(dimmed && applet.statusText() == QStringLiteral("On the air. Unkey to change."),
          "T-UI-4: keyed, every switch is dimmed (not hidden) with the reason, and the line says it");
    child<QSlider>(applet, "txProcCompLevel")->setValue(15);
    check(stored().compressor.gainDb == 7.0, "T-UI-4: a slider moved while keyed writes nothing");
    const std::array<int, 8> keyedBands{5, 5, 5, 5, 5, 5, 5, 5};
    applet.setEqBands(keyedBands);
    check(stored().eq.bands == TxProcApplet::radioEqBands(flat),
          "T-UI-4: EQ bands changed while keyed are not written yet");
    Access::setKeyed(b, false);
    applet.setTransmitting(false);
    check(stored().eq.bands == TxProcApplet::radioEqBands(keyedBands),
          "T-UI-4: ... and are written at unkey");
    check(applet.statusText() == QStringLiteral("Ready. Changes apply from the next over."),
          "T-UI-4: unkeyed, the line is back to ready");

    // T-UI-5: owner chips, per source.
    auto* compChip = child<QLabel>(applet, "txProcCompOwner");
    auto* eqChip = child<QLabel>(applet, "txProcEqOwner");
    auto* lvlChip = child<QLabel>(applet, "txProcLevelerOwner");
    auto* cessbChip = child<QLabel>(applet, "txProcCessbOwner");
    applet.setAetherTxRunning(0);
    check(compChip->text() == QStringLiteral("Radio") && eqChip->text() == QStringLiteral("Radio")
              && applet.owners().mic(F::Compressor) == O::Radio
              && applet.owners().tciVoice(F::Compressor) == O::Radio,
          "T-UI-5: nothing on in AetherTX: the radio runs what is wanted, for both sources");
    check(cessbChip->text() == QStringLiteral("Radio"),
          "T-UI-5: CESSB wanted (T-UI-2) behind the radio's compressor: Radio");
    applet.setAetherTxRunning(aetherTxRunningMask(true, 0, true, 0.0f, false));
    check(applet.owners().mic(F::Compressor) == O::AetherTx
              && applet.owners().tciVoice(F::Compressor) == O::Radio
              && compChip->text() == QStringLiteral("AetherTX · TCI Radio")
              && compChip->accessibleDescription().contains(QStringLiteral("for TCI voice")),
          "T-UI-5: AetherTX's compressor on: AetherTX for the microphone, the radio for TCI voice");
    check(applet.owners().mic(F::Eq) == O::AetherTx && eqChip->text().startsWith(QStringLiteral("AetherTX")),
          "T-UI-5: AetherTX's EQ on: the EQ chip says AetherTX");
    check(lvlChip->text() == QStringLiteral("Radio"),
          "T-UI-5: AetherTX's LVLR off: the leveler is still the radio's");
    {
        // The strip's CFC, LVLR and Peak control are the radio's CFC, leveler,
        // and compressor + CESSB; Peak control counts with the strip's own
        // compressor off.
        AetherTxStrip strip;
        strip.cfcEnabled = true;
        strip.levelerEnabled = true;
        strip.peakEnabled = true;
        strip.peakOvershootControl = true;
        applet.setAetherTxRunning(aetherTxRunningMask(strip));
        check(applet.owners().mic(F::Cfc) == O::AetherTx && applet.owners().mic(F::Leveler) == O::AetherTx
                  && lvlChip->text().startsWith(QStringLiteral("AetherTX")),
              "T-UI-5: AetherTX's CFC and LVLR on: AetherTX owns the CFC and leveler");
        check(applet.owners().mic(F::Compressor) == O::AetherTx
                  && applet.owners().mic(F::Cessb) == O::AetherTx,
              "T-UI-5: Peak control on, AetherTX's compressor off: AetherTX owns compression and CESSB");
        strip.peakOvershootControl = false;
        applet.setAetherTxRunning(aetherTxRunningMask(strip));
        check(applet.owners().mic(F::Compressor) == O::AetherTx
                  && applet.owners().mic(F::Cessb) == O::Off,
              "T-UI-5: Peak control without overshoot control: compression is AetherTX's, CESSB nobody's");
        applet.setAetherTxRunning(aetherTxRunningMask(true, 0, true, 0.0f, false));
    }
    QSignalSpy ownersMoved(&applet, &TxProcApplet::ownersChanged);
    applet.setAetherTxRunning(0);
    check(ownersMoved.count() == 1 && compChip->text() == QStringLiteral("Radio"),
          "T-UI-5: the chips follow the strip back, and the change is announced once");

    // T-UI-8: everything off again leaves nothing wanted.
    for (const char* n : kToggles) {
        auto* t = child<QPushButton>(applet, n);
        if (t->isChecked()) {
            t->click();
        }
    }
    check(!stored().phaseRotator.wanted && !stored().eq.wanted && !stored().leveler.wanted
              && !stored().cfc.wanted && !stored().compressor.wanted
              && !Access::wanted(b).anyEnabled(),
          "T-UI-8: every switch off again: nothing is wanted from the modulator");
    check(compChip->text() == QStringLiteral("Off"), "T-UI-5: nothing wanted, nothing on: Off");

    applet.setBackend(nullptr);
    check(!applet.isAvailable() && avail.count() == 2 && !avail.at(1).at(0).toBool()
              && applet.settings() == TxProcessingSettings{},
          "T-UI-1: unbinding drops the radio's settings and says so");
}

// T-UI-10: binding, a reply, a status and a reconnect only READ a radio's row.
// Two radios with different enabled EQ curves keep theirs; only an operator's
// band edit is written, and only to the radio it was made for (#7747 review 1).
void bindingIsReadOnly()
{
    const QString serialA = QStringLiteral("00:1C:C0:00:7A:0A");
    const QString serialB = QStringLiteral("00:1C:C0:00:7A:0B");
    const auto rowOf = [](const QString& serial) {
        return TxProcessingSettings::load(RadioSettingsScope(QStringLiteral("hl2"), serial));
    };
    const std::array<int, 8> curveA{3, 3, 3, 3, 0, 0, 0, 0};
    const std::array<int, 8> curveB{0, 0, 0, 0, -4, -4, -4, -4};
    const std::array<int, 8> shared{6, 6, 6, 6, 6, 6, 6, 6};   // the EQ applet's bands now
    for (const auto& [serial, curve] : {std::pair{serialA, curveA}, std::pair{serialB, curveB}}) {
        TxProcessingSettings s;
        s.eq.wanted = true;
        s.eq.bands = TxProcApplet::radioEqBands(curve);
        check(TxProcessingSettings::save(RadioSettingsScope(QStringLiteral("hl2"), serial), s)
                  == TxProcessingSettings::SaveResult::Saved,
              "T-UI-10: a radio's row with its EQ on and its own curve");
    }
    const auto intact = [&] {
        return rowOf(serialA).eq.wanted && rowOf(serialA).eq.bands == TxProcApplet::radioEqBands(curveA)
            && rowOf(serialB).eq.wanted && rowOf(serialB).eq.bands == TxProcApplet::radioEqBands(curveB);
    };

    Hl2Backend b;
    TxProcApplet applet;
    applet.setEqBands(shared);   // what MainWindow hands it before and at bind
    Access::prepare(b, serialA);
    applet.setBackend(&b);
    QCoreApplication::processEvents();
    check(applet.settings().eq.bands == TxProcApplet::radioEqBands(curveA) && intact(),
          "T-UI-10: binding to radio A reads A's curve and writes nothing");
    applet.showEqBands(shared);
    Access::emitStatus(b);   // a reconnect's status
    QCoreApplication::processEvents();
    check(intact(), "T-UI-10: a status (reconnect) for A writes nothing");

    applet.setBackend(nullptr);
    Access::prepare(b, serialB);
    applet.setBackend(&b);
    applet.showEqBands(shared);
    Access::emitStatus(b);
    QCoreApplication::processEvents();
    check(applet.settings().eq.bands == TxProcApplet::radioEqBands(curveB) && intact(),
          "T-UI-10: binding and reconnecting radio B keeps both rows");

    // An operator edit while a request is out, then the radio changes under
    // the binding: the edit is not written to the other radio.
    Access::setKeyed(b, true);
    applet.setTransmitting(true);
    const std::array<int, 8> edit{1, 1, 1, 1, 1, 1, 1, 1};
    applet.setEqBands(edit);
    Access::setKeyed(b, false);
    Access::prepare(b, serialA);
    Access::emitStatus(b);
    applet.setTransmitting(false);
    QCoreApplication::processEvents();
    check(intact(), "T-UI-10: an edit made for radio B is not written to radio A after a switch");

    // And an operator edit for the bound radio is written to it alone.
    applet.setEqBands(edit);
    check(rowOf(serialA).eq.bands == TxProcApplet::radioEqBands(edit)
              && rowOf(serialB).eq.bands == TxProcApplet::radioEqBands(curveB),
          "T-UI-10: an operator band edit writes the bound radio's row, and only it");
    applet.setBackend(nullptr);
}

// T-UI-12: each txprocessing.set saves the store and queues a radio EQ
// redesign on hl2-io (#7747 review 3). A drag of the EQ applet's band slider
// is many ticks: the first is written at once, the rest coalesce to one write
// per TxProcApplet::kEqWriteCoalesceMs, and the last value always lands.
void eqDragCoalesces()
{
    Hl2Backend b;
    Access::prepare(b, kSerial);
    TxProcApplet applet;
    applet.setBackend(&b);
    QCoreApplication::processEvents();
    if (!applet.settings().eq.wanted) {
        child<QPushButton>(applet, "txProcEqEnable")->click();
    }
    check(stored().eq.wanted, "T-UI-12: the radio's EQ is on");
    QSignalSpy writes(&b, &IRadioBackend::extensionResult);
    constexpr int kTicks = 40;
    std::array<int, 8> bands{};
    QElapsedTimer drag;
    drag.start();
    for (int tick = 1; tick <= kTicks; ++tick) {
        bands[2] = -10 + (tick % 21);   // a band dragged up and down
        bands[5] = tick % 7;
        applet.setEqBands(bands);
        QCoreApplication::processEvents();
    }
    const int duringDrag = writes.count();
    // At most one write per coalescing window the drag spanned, plus the first.
    const int bound = 2 + static_cast<int>(drag.elapsed() / TxProcApplet::kEqWriteCoalesceMs);
    check(duringDrag >= 1 && duringDrag <= bound,
          "T-UI-12: a drag's first tick is written at once, the rest coalesce");
    QElapsedTimer wait;
    wait.start();
    while (stored().eq.bands != TxProcApplet::radioEqBands(bands) && wait.elapsed() < 2000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    for (int i = 0; i < 3 * TxProcApplet::kEqWriteCoalesceMs / 20; ++i) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(20);
    }
    check(writes.count() <= bound + 1 && writes.count() < kTicks,
          "T-UI-12: a 40-tick drag writes the row a bounded few times, not 40 times");
    check(stored().eq.bands == TxProcApplet::radioEqBands(bands)
              && applet.settings().eq.bands == TxProcApplet::radioEqBands(bands),
          "T-UI-12: the last value of the drag is stored and shown");
    applet.setBackend(nullptr);
}

// T-UI-11: the backend advertises voice processing and accepts its settings.
void backendOffersVoiceStages()
{
    Hl2Backend b;
    Access::prepare(b, kSerial);
    check(TxProcApplet::supports(b.capabilities()),
          "T-UI-11: hl2.txprocessing is advertised");
    QSignalSpy errors(&b, &IRadioBackend::extensionError);
    TxProcessingSettings on;
    on.compressor.wanted = true;
    QJsonObject doc;
    TxProcessingSettings::mergeInto(doc, on);
    b.invokeExtension(QStringLiteral("hl2"), QStringLiteral("txprocessing.set"), 91, doc.toVariantMap());
    check(errors.isEmpty() && stored().compressor.wanted, "T-UI-11: the set is stored");
    TxProcessingSettings off;
    QJsonObject clear;
    TxProcessingSettings::mergeInto(clear, off);
    b.invokeExtension(QStringLiteral("hl2"), QStringLiteral("txprocessing.set"), 92, clear.toVariantMap());
}

void otherSurfaces()
{
    PhoneCwApplet phone;
    auto* row = phone.findChild<QWidget*>(QStringLiteral("procSourceRow"));
    auto* source = phone.findChild<QWidget*>(QStringLiteral("procSource"));
    auto* reason = child<QLabel>(phone, "procSourceReason");
    check(row && row->isHidden(), "T-UI-9: P/CW's Source line is built hidden (not an HL2)");
    phone.setCompressorSource(O::AetherTx, true);
    check(!row->isHidden() && source->accessibleName() == QStringLiteral("Speech processor source")
              && source->accessibleDescription().startsWith(QStringLiteral("AetherTX"))
              && reason->text() == QStringLiteral("In use by AetherTX: its Compressor is on.")
              && !reason->isHidden(),
          "T-UI-9: AetherTX owns it: the Source line says so in words, with the reason line");
    phone.setCompressorSource(O::Radio, true);
    check(source->accessibleDescription().startsWith(QStringLiteral("Radio")) && reason->isHidden(),
          "T-UI-9: the radio owns it: the status reads Radio");
    phone.setCompressorSource(O::Off, true);
    check(reason->text() == QStringLiteral("Off: no compressor in use."),
          "T-UI-9: off: 'Off: no compressor in use.'");
    phone.setCompressorSource(O::Off, false);
    check(row->isHidden(), "T-UI-9: unbound from an HL2, the line goes with it");

    StageTabBar bar(QStringLiteral("aetherTx"));
    bool on = false;
    StageTabBar::Host host;
    host.isChainStage = [](int) { return true; };
    host.stageEnabled = [&on](int) { return on; };
    host.setStageEnabled = [&on](int, bool v) { on = v; };
    host.chainOrder = [] { return QVector<int>{0}; };
    host.commitChainOrder = [](const QVector<int>&) {};
    bar.setHost(host);
    bar.addStage(0, QStringLiteral("Compressor"));
    auto* tab = child<QPushButton>(bar, "aetherTxTabCompressor");
    auto* box = child<QCheckBox>(bar, "aetherTxEnableCompressor");
    bar.setStageNote(0, QStringLiteral("In use by the radio"), QStringLiteral("why"),
                     QStringLiteral("hands it over"));
    check(tab && tab->text() == QStringLiteral("Compressor\nIn use by the radio") && !tab->isHidden()
              && tab->accessibleDescription() == QStringLiteral("why"),
          "T-UI-9: AetherTX: a radio-run stage stays in its row with 'In use by the radio'");
    check(box && box->isEnabled() && box->accessibleDescription() == QStringLiteral("hands it over"),
          "T-UI-9: ... and its enable box stays usable, saying what it does");
    box->click();
    check(on, "T-UI-9: ... a tick hands the function to AetherTX (the host's setter runs)");
    bar.setStageNote(0, QString(), QString(), QString());
    check(tab->text() == QStringLiteral("Compressor"), "T-UI-9: clearing the note restores the row");
}

}  // namespace

int main(int argc, char** argv)
{
    qputenv("AETHER_AUTOMATION", "1");
    TestSettingsProfile profile(QStringLiteral("tx-proc-applet-test"));
    if (!profile.isValid()) {
        std::printf("[FAIL] no private settings profile\n");
        return 1;
    }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    qRegisterMetaType<MeterDef>();
    visibilityAndDimming();
    writesThroughTheBackend();
    bindingIsReadOnly();
    eqDragCoalesces();
    backendOffersVoiceStages();
    otherSurfaces();
    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
