// Mfj998Applet against the snapshots Mfj998Connection publishes: which keys
// are dimmed and why, and what the meters and tiles show. With
// MFJ998_RENDER_DIR set, each state is also saved there as a PNG.

#include "core/ThemeManager.h"
#include "gui/Mfj998Applet.h"

#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void report(const char* name, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok) {
        ++g_failed;
    }
}

QJsonObject json(const char* text)
{
    return QJsonDocument::fromJson(QByteArray(text)).object();
}

QPushButton* key(QWidget* root, const QString& accessibleName)
{
    for (QPushButton* b : root->findChildren<QPushButton*>()) {
        if (b->accessibleName() == accessibleName) {
            return b;
        }
    }
    return nullptr;
}

QWidget* widget(QWidget* root, const QString& accessibleName)
{
    for (QWidget* w : root->findChildren<QWidget*>()) {
        if (w->accessibleName() == accessibleName) {
            return w;
        }
    }
    return nullptr;
}

QLabel* label(QWidget* root, const QString& accessibleName)
{
    for (QLabel* l : root->findChildren<QLabel*>()) {
        if (l->accessibleName() == accessibleName) {
            return l;
        }
    }
    return nullptr;
}

void save(QWidget* frame, const char* name)
{
    const QByteArray dir = qgetenv("MFJ998_RENDER_DIR");
    if (dir.isEmpty()) {
        return;
    }
    frame->adjustSize();
    QApplication::processEvents();
    frame->grab().save(QDir(QString::fromLocal8Bit(dir)).filePath(QString::fromLatin1(name) + ".png"));
}

// Idle on 80 m after a tune: L / C read, control on, last write confirmed.
const char* kIdle = R"js({"type":"tuner","model":"MFJ-998","connected":true,"awake":false,"tuning":false,
 "antenna":1,"network":"in","stickyTune":false,"tunesCompleted":1,
 "lastTune":{"result":"finished","durationMs":38516,"raw":"00 10","swr":1.0,"agoMs":120000},
 "frequency":{"kHz":14225,"agoMs":120000},"ampFlags":{"bit2":true,"bit3":true},
 "lastOver":{"fwd":848,"ref":14,"flags":"1C","noValue":false,"watts":84.8,"refWatts":1.4,"swr":1.30},
 "lc":{"cPf":186,"lUh":0.85,"cSteps":12,"lSteps":9,"cSide":"transmitter","antenna":1,"ampRelay":true,"mode":"auto","agoMs":2000},
 "telemetryMs":200,"controlAllowed":true,"tuneAllowed":true,"readsEnabled":true,
 "port":"COM12","lastCommand":{"what":"C up","result":"ok: 186 pF -> 201 pF","ok":true,"agoMs":900},
 "overDone":{"n":214,"max":393.0,"avg":67.5,"refMax":14.5}})js";

// SSB over in progress: live reading, the over's sampled peak and average.
const char* kKeyed = R"js({"type":"tuner","model":"MFJ-998","connected":true,"awake":true,"tuning":false,
 "antenna":1,"network":"in","stickyTune":false,
 "live":{"fwd":3930,"ref":40,"flags":"1C","noValue":false,"watts":393.0,"refWatts":4.0,"swr":1.22},
 "swrRead":{"swr":1.3,"agoMs":400},"frequency":{"kHz":14225,"agoMs":0},
 "lc":{"cPf":186,"lUh":0.85,"antenna":1,"ampRelay":true,"mode":"auto","agoMs":9000},
 "telemetryMs":200,"controlAllowed":true,"tuneAllowed":true,"tuneReady":"tunehigh",
 "over":{"n":120,"max":393.0,"avg":67.5,"refMax":4.0}})js";

// An AUTO tune in progress (the tuner started it at key-down).
const char* kAutoTuning = R"js({"type":"tuner","model":"MFJ-998","connected":true,"awake":true,"tuning":true,
 "tuneBy":"auto","tuneElapsedMs":4200,"antenna":1,"network":"in","stickyTune":false,
 "live":{"fwd":150,"ref":20,"flags":"18","noValue":false,"watts":15.0,"refWatts":2.0,"swr":2.13},
 "frequency":{"kHz":7150,"agoMs":0},
 "lc":{"cPf":186,"lUh":0.85,"antenna":1,"ampRelay":true,"mode":"auto","agoMs":9000},
 "telemetryMs":200,"controlAllowed":true,"tuneAllowed":true,"tuneReady":"tuning"})js";

// A 15 W carrier with the Amplifier Bypass Control on: the manual's TUNE
// conditions hold, the TUNE key is lit.
const char* kTuneReady = R"js({"type":"tuner","model":"MFJ-998","connected":true,"awake":true,"tuning":false,
 "antenna":1,"network":"in","stickyTune":false,
 "live":{"fwd":150,"ref":20,"flags":"1C","noValue":false,"watts":15.0,"refWatts":2.0,"swr":2.13},
 "swrRead":{"swr":2.1,"agoMs":300},"frequency":{"kHz":7150,"agoMs":0},
 "lc":{"cPf":186,"lUh":0.85,"antenna":1,"ampRelay":true,"mode":"semi","agoMs":9000},
 "telemetryMs":200,"controlAllowed":true,"tuneAllowed":true,"tuneReady":"",
 "over":{"n":12,"max":15.0,"avg":15.0,"refMax":2.0}})js";

// Bypassed with BYPASS (05 01), in SEMI: the snapshot is still
// eligible for RESTORE.
const char* kBypass = R"js({"type":"tuner","model":"MFJ-998","connected":true,"awake":false,"tuning":false,
 "antenna":1,"network":"bypass","stickyTune":false,
 "bypassSnapshot":{"cPf":186,"lUh":0.85,"cSide":"transmitter","antenna":1,"flags":"1C","agoMs":1500,"restoreAvailable":true},
 "lc":{"cPf":0,"lUh":0.0,"cSteps":0,"lSteps":0,"cSide":"transmitter","antenna":1,"ampRelay":true,"mode":"semi","agoMs":500},
 "telemetryMs":200,"controlAllowed":true,"tuneAllowed":true,
 "lastCommand":{"what":"bypass","result":"ok: bypassed (network reads bypassed, C 0 / L 0); snapshot C 186 pF, L 0.85 uH, transmitter side, ANT 1","ok":true,"agoMs":1500}})js";

// The same after an over: RF ended RESTORE's eligibility; the snapshot stays.
const char* kBypassInvalid = R"js({"type":"tuner","model":"MFJ-998","connected":true,"awake":false,"tuning":false,
 "antenna":1,"network":"bypass","stickyTune":false,
 "bypassSnapshot":{"cPf":186,"lUh":0.85,"cSide":"transmitter","antenna":1,"flags":"1C","agoMs":60000,
   "restoreAvailable":false,"blockedBy":"RF since the bypass"},
 "lc":{"cPf":0,"lUh":0.0,"antenna":1,"ampRelay":true,"mode":"semi","agoMs":500},
 "telemetryMs":200,"controlAllowed":true,"tuneAllowed":true})js";

// Bypassed from the front panel: L and C read 0 / 0, nothing saved here.
const char* kPanelBypass = R"js({"type":"tuner","model":"MFJ-998","connected":true,"awake":false,"tuning":false,
 "antenna":1,"network":"bypass",
 "lc":{"cPf":0,"lUh":0.0,"cSteps":0,"lSteps":0,"cSide":"antenna","antenna":1,"ampRelay":true,"mode":"auto","agoMs":500},
 "telemetryMs":200,"controlAllowed":true,"tuneAllowed":true})js";

// Control writes off (the default): reads only.
const char* kReadOnly = R"js({"type":"tuner","model":"MFJ-998","connected":true,"awake":false,"tuning":false,
 "antenna":1,"network":"in",
 "lc":{"cPf":186,"lUh":0.85,"antenna":1,"ampRelay":true,"mode":"auto","agoMs":2000},
 "telemetryMs":200,"controlAllowed":false,"tuneAllowed":false})js";

const char* kOffline = R"js({"type":"tuner","model":"MFJ-998","connected":false,"awake":false,"tuning":false,
 "port":"COM12","error":"The system cannot find the file specified."})js";

}  // namespace

int main(int argc, char** argv)
{
    qputenv("AETHER_AUTOMATION", "1");  // the gauges publish their scale
    QApplication app(argc, argv);

    QWidget frame;
    frame.setObjectName(QStringLiteral("renderFrame"));
    ThemeManager::instance().applyStyleSheet(&frame,
        "QWidget#renderFrame { background: {{color.background.0}}; }");
    frame.setAttribute(Qt::WA_StyledBackground, true);
    auto* layout = new QVBoxLayout(&frame);
    layout->setContentsMargins(6, 6, 6, 6);
    auto* applet = new Mfj998Applet(&frame);
    layout->addWidget(applet);
    frame.setFixedWidth(300);
    frame.show();

    QStringList requested;
    QObject::connect(applet, &Mfj998Applet::controlRequested, &frame,
                     [&requested](const QString& action, double) { requested << action; });

    report("one BYPASS / RESTORE key, a C side key; no TEL or DIAG keys, L / C not typed",
           key(applet, "Bypass the tuner") && !key(applet, "Restore the match from before BYPASS") && key(applet, "Capacitor side")
           && !key(applet, "Power telemetry A, 200 ms") && !key(applet, "Diagnostic logging of raw readings")
           && !key(applet, "Inductance") && label(applet, "Inductance") && label(applet, "Capacitance"));
    report("no MATCH tile; StickyTune tile", !label(applet, "Match") && key(applet, "StickyTune"));

    applet->setSnapshot(json(kIdle));
    report("idle: L / C shown read only", label(applet, "Inductance")->text().contains("0.85")
                                          && label(applet, "Capacitance")->text() == "C 186 pF");
    report("idle: TUNE dimmed, needs RF", !key(applet, "Ask the tuner to tune")->isEnabled()
                                          && key(applet, "Ask the tuner to tune")->toolTip().contains("RF on the line"));
    report("idle: L / C keys and antenna usable (03 / 02 steps work with no RF)",
           key(applet, "Inductance up one step")->isEnabled() && key(applet, "Capacitance up one step")->isEnabled()
           && key(applet, "Antenna 2")->isEnabled());
    report("idle: the key reads BYPASS and is usable", key(applet, "Bypass the tuner")->isEnabled()
           && key(applet, "Bypass the tuner")->text() == "BYPASS"
           && label(applet, "Bypass snapshot")->text() == "Bypass snapshot: none");
    report("idle: C side key shows C TX, usable", key(applet, "Capacitor side")->text() == "C TX"
           && key(applet, "Capacitor side")->isEnabled());
    report("idle: relay step counts in the L / C tooltips", label(applet, "Inductance")->toolTip().contains("L relay steps: 9")
           && label(applet, "Capacitance")->toolTip().contains("C relay steps: 12"));
    report("idle: last measured frequency", label(applet, "Last measured frequency")->text() == "Last measured 14.225 MHz");
    report("idle: STICKY from 11 05", key(applet, "StickyTune")->toolTip().contains("11 05"));
    report("idle: amp bits shown as provisional", key(applet, "Amplifier relay")->toolTip().contains("provisional"));
    report("idle: StickyTune off (bit 2 set)", key(applet, "StickyTune")->text() == "STICKY OFF");
    report("idle: last tune tile, its SWR and the raw result in the tooltip", label(applet, "Last tune")->text() == "TUNED 1.0"
           && label(applet, "Last tune")->property("tone").toString() == "good"
           && label(applet, "Last tune")->toolTip().contains("00 10 (raw)"));
    save(&frame, "mfj998-idle");

    // The last tune by its final SWR, in the manual's SWR beep bands.
    const auto tuned = [&](double swr) {
        QJsonObject o = json(kIdle);
        QJsonObject t = o["lastTune"].toObject();
        t.remove("swr");
        if (swr > 0) {
            t["swr"] = swr;
        }
        o["lastTune"] = t;
        applet->setSnapshot(o);
        return label(applet, "Last tune")->text() + QLatin1Char('/') + label(applet, "Last tune")->property("tone").toString();
    };
    const QStringList bands { tuned(1.5), tuned(1.6), tuned(3.0), tuned(3.1), tuned(25.5), tuned(0) };
    report("last tune: green to 1.5, amber to 3.0, HIGH SWR above, neutral when not readable",
           bands == QStringList { "TUNED 1.5/good", "TUNED 1.6/warn", "TUNED 3.0/warn", "HIGH SWR/bad", "HIGH SWR/bad", "TUNE DONE/" });
    // Relay setting on, permission bit clear (flags 18): held off.
    {
        QJsonObject o = json(kIdle);
        {
            QJsonObject semi = o["lc"].toObject();
            semi["mode"] = QStringLiteral("semi");  // in AUTO the AMP key is dimmed
            o["lc"] = semi;
        }
        o["ampFlags"] = QJsonObject { { "bit2", false }, { "bit3", true } };
        QJsonObject t = o["lastTune"].toObject();
        t["raw"] = QStringLiteral("00 26");
        t["swr"] = 2.6;
        o["lastTune"] = t;
        applet->setSnapshot(o);
        QPushButton* amp = key(applet, "Amplifier relay");
        report("amp held off: AMP HELD, still usable, the reason in the tooltip", amp->text() == "AMP HELD"
               && amp->property("held").toBool() && amp->isEnabled() && amp->toolTip().contains("held off"));
        save(&frame, "mfj998-amp-held");
        o["ampFlags"] = QJsonObject { { "bit2", false }, { "bit3", false } };
        QJsonObject lc = o["lc"].toObject();
        lc["ampRelay"] = false;
        o["lc"] = lc;
        applet->setSnapshot(o);
        report("amp relay setting off: AMP OFF, not HELD", amp->text() == "AMP OFF" && !amp->property("held").toBool());
        applet->setSnapshot(json(kIdle));
        report("amp free again: AMP ON", amp->text() == "AMP ON" && !amp->property("held").toBool());
    }

    applet->setSnapshot(json(kKeyed));
    report("keyed: pill RF", label(applet, "Tuner state")->text() == "RF");
    report("keyed: SWR read from the tuner (10 40)", widget(applet, "Tuner SWR")
           && widget(applet, "Tuner SWR")->toolTip().contains("10 40"));
    report("keyed: antenna dimmed (receive only)", !key(applet, "Antenna 2")->isEnabled());
    report("keyed, not the radio's TUNE carrier: L / C steps dimmed with the reason (RFC #8030 condition 1)",
           !key(applet, "Capacitance up one step")->isEnabled() && !key(applet, "Inductance up one step")->isEnabled()
           && key(applet, "Inductance up one step")->toolTip().contains("TUNE carrier"));
    {
        QJsonObject k = json(kKeyed);
        k["radioTune"] = true;
        applet->setSnapshot(k);
    }
    report("keyed during the radio's TUNE carrier: L / C steps usable (20 W rule judged by the connection)",
           key(applet, "Capacitance up one step")->isEnabled() && key(applet, "Inductance up one step")->isEnabled());
    key(applet, "Inductance up one step")->click();
    key(applet, "Inductance down one step")->click();
    report("keyed: L keys ask for lUp / lDown", requested == QStringList{"lUp", "lDown"});
    applet->setSnapshot(json(kKeyed));
    report("keyed at 393 W: TUNE dark and dimmed, the manual's 100 W limit in the tooltip",
           !key(applet, "Ask the tuner to tune")->isEnabled() && !key(applet, "Ask the tuner to tune")->property("lit").toBool()
           && key(applet, "Ask the tuner to tune")->toolTip().contains("100 W"));
    report("keyed: BYPASS and C side dimmed (receive only)", !key(applet, "Bypass the tuner")->isEnabled()
           && !key(applet, "Capacitor side")->isEnabled());
    save(&frame, "mfj998-keyed");

    applet->setSnapshot(json(kTuneReady));
    report("15 W, amp bypass control on: TUNE lit and usable", key(applet, "Ask the tuner to tune")->isEnabled()
           && key(applet, "Ask the tuner to tune")->property("lit").toBool()
           && key(applet, "Ask the tuner to tune")->accessibleDescription().contains("Ready to tune"));
    save(&frame, "mfj998-tune-ready");
    applet->setSnapshot(json(kAutoTuning));
    report("AUTO tune: pill AUTO TUNING with the source", label(applet, "Tuner state")->text() == "AUTO TUNING 4 s"
           && label(applet, "Tuner state")->toolTip().contains("AUTO mode") && label(applet, "Last tune")->text() == "TUNING");
    report("AUTO tune: TUNE and L / C dimmed, the tuner is tuning", !key(applet, "Ask the tuner to tune")->isEnabled()
           && !key(applet, "Capacitance up one step")->isEnabled());
    auto wait = [](int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    };
    QLabel* pill = label(applet, "Tuner state");
    report("AUTO tune: the state box is solid amber, the tile amber", pill->property("tone").toString() == "alert"
           && label(applet, "Last tune")->property("tone").toString() == "warn");
    save(&frame, "mfj998-autotuning");
    int changes = 0;
    QString tone = pill->property("tone").toString();
    for (int i = 0; i < 100; ++i) {
        wait(20);
        applet->setSnapshot(json(kAutoTuning));  // snapshots do not disturb the flashing
        if (pill->property("tone").toString() != tone) {
            tone = pill->property("tone").toString();
            ++changes;
        }
    }
    report("AUTO tune: the state box flashes, at most three times a second", changes >= 4 && changes <= 12);
    // A tune shorter than the time between two snapshots.
    applet->setSnapshot(json(kIdle));
    wait(2100);
    report("idle: no amber", pill->text() == "IDLE" && pill->property("tone").toString().isEmpty());
    QJsonObject quick = json(kIdle);
    quick["tunesCompleted"] = 2;
    QJsonObject quickTune = quick["lastTune"].toObject();
    quickTune["by"] = QStringLiteral("auto");
    quickTune["durationMs"] = 300;
    quick["lastTune"] = quickTune;
    applet->setSnapshot(quick);
    report("a tune seen only by its end: AUTO TUNING 0.3 s in amber, the tile shows its result",
           pill->text() == "AUTO TUNING 0.3 s" && pill->property("tone").toString() == "alert"
               && label(applet, "Last tune")->text().startsWith("TUNE"));
    wait(1500);
    applet->setSnapshot(quick);
    report("a short tune: still shown after 1.5 s", pill->text() == "AUTO TUNING 0.3 s");
    wait(800);
    report("a short tune: gone after 2 s", pill->text() == "IDLE" && pill->property("tone").toString().isEmpty());
    quick["tunesCompleted"] = 3;
    applet->setSnapshot(quick);
    applet->setSnapshot(json(kOffline));
    report("the tuner disconnects: OFFLINE at once", pill->text() == "OFFLINE" && pill->property("tone").toString() == "bad");
    wait(400);
    report("the tuner disconnects: no more flashing", pill->property("tone").toString() == "bad");
    applet->setSnapshot(quick);
    report("connecting: an earlier tune is not flashed", pill->text() == "IDLE");
    QJsonObject ours = json(kAutoTuning);
    ours["tuneBy"] = QStringLiteral("aethersdr");
    applet->setSnapshot(ours);
    report("our tune: pill TUNING, source AetherSDR", label(applet, "Tuner state")->text() == "TUNING 4 s"
           && label(applet, "Tuner state")->toolTip().contains("AetherSDR's TUNE key"));
    QJsonObject done = json(kIdle);
    QJsonObject lt = done["lastTune"].toObject();
    lt["by"] = QStringLiteral("auto");
    done["lastTune"] = lt;
    applet->setSnapshot(done);
    report("last tune tooltip names the source", label(applet, "Last tune")->toolTip().contains("Started by the tuner's AUTO mode"));
    // STORE: "sending", then the tuner's acknowledgement: the key flashes ACK'D.
    QJsonObject st = json(kTuneReady);
    QJsonObject c;
    c["what"] = QStringLiteral("store memory");
    c["result"] = QStringLiteral("sending");
    c["ok"] = true;
    st["lastCommand"] = c;
    applet->setSnapshot(st);
    report("STORE sending: no flash yet", key(applet, "Store L and C for this frequency")->text() == "STORE");
    c["result"] = QStringLiteral("done");
    st["lastCommand"] = c;
    applet->setSnapshot(st);
    report("STORE acknowledged: key flashes green ACK'D", key(applet, "Store L and C for this frequency")->text() == "ACK'D"
           && key(applet, "Store L and C for this frequency")->property("flash").toString() == "good"
           && key(applet, "Store L and C for this frequency")->accessibleDescription().contains("acknowledged"));
    save(&frame, "mfj998-store-ackd");
    report("message line in plain words", label(applet, "Last tuner command")->text() == "Store memory: done");
    applet->setSnapshot(st);  // the same result again: no new flash state change
    report("STORE: the same result does not flash again", key(applet, "Store L and C for this frequency")->text() == "ACK'D");
    c["result"] = QStringLiteral("sending");
    st["lastCommand"] = c;
    applet->setSnapshot(st);
    c["result"] = QStringLiteral("sent, no reply - not sent again; there is no read-back for it");
    c["ok"] = false;
    st["lastCommand"] = c;
    applet->setSnapshot(st);
    report("STORE no reply: key flashes red NO REPLY", key(applet, "Store L and C for this frequency")->text() == "NO REPLY"
           && key(applet, "Store L and C for this frequency")->property("flash").toString() == "bad");
    save(&frame, "mfj998-store-noreply");
    for (int i = 0; i < 200 && key(applet, "Store L and C for this frequency")->text() != "STORE"; ++i) {
        QEventLoop wait;  // 3 s, longer on a busy machine
        QTimer::singleShot(50, &wait, &QEventLoop::quit);
        wait.exec();
    }
    report("STORE flash ends by itself", key(applet, "Store L and C for this frequency")->text() == "STORE"
           && key(applet, "Store L and C for this frequency")->property("flash").toString().isEmpty());
    {
        QJsonObject n = json(kIdle);
        n["noPower"] = true;
        n["controlAllowed"] = true;
        applet->setSnapshot(n);
        const QString text = QStringLiteral("Tuner sees no power. Unkey, press BYPASS, then tune.");
        report("no power: said on the panel and on TUNE", label(applet, "Tuner sees no power")->isVisible()
               && label(applet, "Tuner sees no power")->text() == text && key(applet, "Ask the tuner to tune")->toolTip().contains(text));
        save(&frame, "mfj998-no-power");
        n["noPower"] = false;
        applet->setSnapshot(n);
        report("no power: gone when it ends", !label(applet, "Tuner sees no power")->isVisible());
    }
    QJsonObject ampOff = json(kTuneReady);
    ampOff["tuneReady"] = QStringLiteral("ampbypassoff");
    applet->setSnapshot(ampOff);
    report("amp bypass control off: TUNE dark, reason given", !key(applet, "Ask the tuner to tune")->isEnabled()
           && !key(applet, "Ask the tuner to tune")->property("lit").toBool()
           && key(applet, "Ask the tuner to tune")->accessibleDescription().contains("Amplifier Bypass Control is off"));

    QJsonObject mox = json(kTuneReady);
    mox["tuneReady"] = QStringLiteral("tuneradio");
    mox["radioTune"] = false;
    applet->setSnapshot(mox);
    report("MOX: TUNE and the L / C keys dark, reason given", !key(applet, "Ask the tuner to tune")->isEnabled()
           && key(applet, "Ask the tuner to tune")->accessibleDescription().contains("not during MOX")
           && !key(applet, "Inductance up one step")->isEnabled() && !key(applet, "Capacitance down one step")->isEnabled());

    applet->setSnapshot(json(kBypass));
    report("bypass: L / C read 0", label(applet, "Inductance")->text().contains("0.00")
                                   && label(applet, "Capacitance")->text() == "C 0 pF");
    report("bypass: NET BYP", label(applet, "Matching network")->text() == "NET BYP");
    report("bypass: SEMI", key(applet, "Tuning mode")->text() == "SEMI");
    report("bypass: the key reads RESTORE and is usable", key(applet, "Restore the match from before BYPASS")
           && !key(applet, "Bypass the tuner") && key(applet, "Restore the match from before BYPASS")->text() == "RESTORE"
           && key(applet, "Restore the match from before BYPASS")->isEnabled()
           && key(applet, "Restore the match from before BYPASS")->toolTip().contains("Snapshot: C 186 pF"));
    report("bypass: snapshot shown, RESTORE available", label(applet, "Bypass snapshot")->text().contains("186 pF")
           && label(applet, "Bypass snapshot")->text().contains(QString::fromUtf8("0.85 \xc2\xb5H \xc2\xb7 TX side \xc2\xb7 ANT 1"))
           && label(applet, "Bypass snapshot")->text().contains("RESTORE available"));
    key(applet, "Restore the match from before BYPASS")->click();
    report("bypass: RESTORE asks for restore", requested.last() == "restore");
    key(applet, "Capacitor side")->click();
    report("C side key asks for cSide", requested.last() == "cSide");
    save(&frame, "mfj998-bypass");

    applet->setSnapshot(json(kBypassInvalid));
    report("after RF: RESTORE dimmed with the reason, snapshot kept", key(applet, "Restore the match from before BYPASS")
           && !key(applet, "Restore the match from before BYPASS")->isEnabled()
           && key(applet, "Restore the match from before BYPASS")->toolTip().contains("RF since the bypass")
           && label(applet, "Bypass snapshot")->text().contains("RESTORE not available: RF since the bypass"));
    save(&frame, "mfj998-bypass-invalid");

    applet->setSnapshot(json(kPanelBypass));
    report("bypass without a snapshot: the key reads BYPASSED, dimmed, never RESTORE",
           !key(applet, "Restore the match from before BYPASS") && key(applet, "The tuner is bypassed")
           && key(applet, "The tuner is bypassed")->text() == "BYPASSED" && !key(applet, "The tuner is bypassed")->isEnabled()
           && key(applet, "The tuner is bypassed")->toolTip().contains("no earlier match to restore")
           && key(applet, "Capacitor side")->text() == "C ANT");
    {
        // Keys the connection would refuse are dimmed with the reason.
        QJsonObject o = json(kPanelBypass);
        o["storeBlocked"] = QStringLiteral("storebypass");
        applet->setSnapshot(o);
        QPushButton* store = key(applet, "Store L and C for this frequency");
        QPushButton* amp = key(applet, "Amplifier relay");
        QPushButton* mode = key(applet, "Tuning mode");
        report("dimmed: STORE while bypassed", !store->isEnabled() && store->toolTip().contains("no match to store"));
        save(&frame, "mfj998-bypassed");
        report("dimmed: AMP off while in AUTO; AUTO / SEMI usable", !amp->isEnabled() && amp->toolTip().contains("Select SEMI first")
               && mode->isEnabled());
        QJsonObject lc = o["lc"].toObject();
        lc["mode"] = QStringLiteral("semi");
        o["lc"] = lc;
        o.remove("storeBlocked");
        applet->setSnapshot(o);
        report("usable: AMP in SEMI, AUTO with AMP on, STORE with a match", amp->isEnabled() && mode->isEnabled() && store->isEnabled());
        lc["ampRelay"] = false;
        o["lc"] = lc;
        applet->setSnapshot(o);
        report("dimmed: AUTO while AMP is off; AMP usable", !mode->isEnabled() && mode->toolTip().contains("Turn it on first")
               && amp->isEnabled());
        lc.remove("ampRelay");
        o["lc"] = lc;
        applet->setSnapshot(o);
        report("dimmed: AUTO until the AMP setting is read", !mode->isEnabled() && mode->toolTip().contains("not been read"));
    }

    applet->setSnapshot(json(kReadOnly));
    report("read-only: control keys dimmed with the reason",
           !key(applet, "Capacitance up one step")->isEnabled()
           && key(applet, "Capacitance up one step")->toolTip().contains("Radio Setup"));
    report("read-only: BYPASS dimmed with the reason", !key(applet, "Bypass the tuner")->isEnabled()
           && key(applet, "Bypass the tuner")->toolTip().contains("Radio Setup"));
    report("read-only: TUNE says it is off", key(applet, "Ask the tuner to tune")->toolTip().contains("TUNE is off"));
    save(&frame, "mfj998-readonly");

    applet->setSnapshot(json(kOffline));
    report("offline: pill", label(applet, "Tuner state")->text() == "OFFLINE");
    report("offline: everything dimmed", !key(applet, "Antenna 1")->isEnabled() && !key(applet, "Store L and C for this frequency")->isEnabled());
    save(&frame, "mfj998-offline");

    // RF box: the SWR bands of the manual's beeps.
    applet->setSnapshot(json(kOffline));
    auto rf = [&](double swr) {
        QJsonObject k = json(kKeyed);
        QJsonObject rd;
        rd["swr"] = swr;
        rd["agoMs"] = 100;
        k["swrRead"] = rd;
        applet->setSnapshot(k);
        return label(applet, "Tuner state")->text() + label(applet, "Tuner state")->property("tone").toString();
    };
    report("RF box: green to 1.5, amber to 3.0, red above", rf(1.0) == "RFgood" && rf(1.5) == "RFgood" && rf(1.6) == "RFwarn"
           && rf(3.0) == "RFwarn" && rf(3.1) == "RFbad");
    rf(1.1);
    save(&frame, "mfj998-rf-good");
    QJsonObject old = json(kIdle);
    QJsonObject oldTune = old["lastTune"].toObject();
    oldTune["result"] = QStringLiteral("finished");
    oldTune["swr"] = 2.2;
    old["lastTune"] = oldTune;
    applet->setSnapshot(old);
    report("last tune: 2.2 in amber", label(applet, "Last tune")->text() == "TUNED 2.2" && label(applet, "Last tune")->property("tone").toString() == "warn");
    oldTune["earlier"] = true;
    old["lastTune"] = oldTune;
    applet->setSnapshot(old);
    report("last tune: no colour from the next over on", label(applet, "Last tune")->text() == "TUNED 2.2" && label(applet, "Last tune")->property("tone").toString().isEmpty());
    oldTune["matchChanged"] = true;
    old["lastTune"] = oldTune;
    applet->setSnapshot(old);
    report("last tune: cleared when the match changed", label(applet, "Last tune")->text() == QString::fromUtf8("TUNE \xe2\x80\x94")
           && label(applet, "Last tune")->property("tone").toString().isEmpty());

    QJsonObject sticky = json(kIdle);
    applet->setSnapshot(sticky);
    requested.clear();
    key(applet, "StickyTune")->click();
    report("STICKY OFF: a press asks for it", requested == QStringList{"sticky"} && key(applet, "StickyTune")->toolTip().contains("keyed with at least 5 W"));
    QJsonObject slc = sticky["lc"].toObject();
    slc["ampRelay"] = false;
    sticky["lc"] = slc;
    applet->setSnapshot(sticky);
    report("STICKY OFF with the amp relay off: dimmed with the reason", !key(applet, "StickyTune")->isEnabled()
           && key(applet, "StickyTune")->toolTip().contains("Amplifier Bypass Control"));
    sticky["stickyTune"] = true;
    applet->setSnapshot(sticky);
    report("STICKY ON with the amp relay off: can be turned off", key(applet, "StickyTune")->isEnabled());
    applet->setSnapshot(json(kKeyed));
    report("keyed: STICKY dimmed", !key(applet, "StickyTune")->isEnabled());

    // PWR: the manual's auto range.
    auto scale = [&]() { return widget(applet, "Tuner forward power")->property("gaugeMax").toInt(); };
    auto showPower = [&](double w) {
        QJsonObject k = json(kKeyed);
        k["live"] = QJsonObject{{"watts", w}, {"noValue", false}, {"swr", 1.2}};
        k["over"] = QJsonObject{{"n", 5}, {"max", w}, {"avg", w}};
        applet->setSnapshot(k);
    };
    auto pause = [](int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    };
    pause(3100);
    showPower(12);
    pause(4000);  // the bar and the peak marker settle
    showPower(12);
    pause(300);
    report("PWR: 0-300 W at low power", scale() == 300);
    report("PWR: 12 W is drawn at 4 % of the bar", qAbs(widget(applet, "Tuner forward power")->property("gaugeFraction").toDouble() - 0.04) < 0.005);
    save(&frame, "mfj998-pwr-low");
    showPower(300);
    report("PWR: 300 W is still the low scale", scale() == 300);
    showPower(301);
    report("PWR: over 300 W the high scale", scale() == 2000);
    showPower(20);
    report("PWR: a pause in speech keeps the high scale", scale() == 2000);
    pause(2000);
    showPower(260);
    pause(2000);
    showPower(20);
    report("PWR: 250 W or more keeps the high scale", scale() == 2000);
    pause(1300);
    showPower(20);
    report("PWR: back to the low scale after 3 s under 250 W", scale() == 300);
    QJsonObject off = json(kIdle);
    off["overDone"] = QJsonObject{{"n", 5}, {"max", 600.0}, {"avg", 200.0}};
    applet->setSnapshot(off);
    report("PWR: S.PK over 300 W shows on the high scale", scale() == 2000);

    applet->showRefusal(QStringLiteral("power"));
    report("refusal text", label(applet, "Why the tuner refused")->text().contains("20 W"));
    applet->showRefusal(QStringLiteral("notunecarrier"));
    report("refusal text: steps outside the radio's TUNE carrier", label(applet, "Why the tuner refused")->text().contains("TUNE carrier"));
    applet->showRefusal(QStringLiteral("storebypass"));
    report("refusal text: STORE at C 0 / L 0", label(applet, "Why the tuner refused")->text().contains("bypass"));

    std::printf("%s\n", g_failed ? "FAILED" : "ALL PASSED");
    return g_failed ? 1 : 0;
}
