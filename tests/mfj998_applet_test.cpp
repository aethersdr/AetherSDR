// Mfj998Applet against the snapshots Mfj998Connection publishes: which keys
// are dimmed and why, and what the meters and tiles show. With
// MFJ998_RENDER_DIR set, each state is also saved there as a PNG.

#include "core/ThemeManager.h"
#include "gui/Mfj998Applet.h"

#include <QApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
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
 "lastTune":{"result":"finished","durationMs":38516,"swr":1.0,"agoMs":120000},
 "lastOver":{"fwd":848,"ref":14,"flags":"1C","noValue":false,"watts":84.8,"refWatts":1.4,"swr":1.30},
 "lc":{"cPf":186,"lUh":0.85,"cSteps":12,"lSteps":9,"cSide":"transmitter","antenna":1,"ampRelay":true,"mode":"auto","agoMs":2000},
 "telemetryMs":200,"controlAllowed":true,"tuneAllowed":true,"readsEnabled":true,
 "port":"COM12","lastCommand":{"what":"C up","result":"ok: 186 pF -> 201 pF","ok":true,"agoMs":900},
 "overDone":{"n":214,"max":393.0,"avg":67.5,"refMax":14.5}})js";

// SSB over in progress: live reading, the over's sampled peak and average.
const char* kKeyed = R"js({"type":"tuner","model":"MFJ-998","connected":true,"awake":true,"tuning":false,
 "antenna":1,"network":"in","stickyTune":false,
 "live":{"fwd":3930,"ref":40,"flags":"1C","noValue":false,"watts":393.0,"refWatts":4.0,"swr":1.22},
 "lc":{"cPf":186,"lUh":0.85,"antenna":1,"ampRelay":true,"mode":"auto","agoMs":9000},
 "telemetryMs":200,"controlAllowed":true,"tuneAllowed":true,
 "over":{"n":120,"max":393.0,"avg":67.5,"refMax":4.0}})js";

// Bypassed with BYPASS (05 00), in SEMI: L and C read 0 / 0, the match
// in use before it saved for RESTORE.
const char* kBypass = R"js({"type":"tuner","model":"MFJ-998","connected":true,"awake":false,"tuning":false,
 "antenna":1,"network":"bypass","stickyTune":false,
 "saved":{"cSteps":12,"lSteps":9,"cPf":186,"lUh":0.85,"cSide":"transmitter"},
 "lc":{"cPf":0,"lUh":0.0,"cSteps":0,"lSteps":0,"cSide":"transmitter","antenna":1,"ampRelay":true,"mode":"semi","agoMs":500},
 "telemetryMs":200,"controlAllowed":true,"tuneAllowed":true,
 "lastCommand":{"what":"bypass","result":"ok: bypassed, C 0 / L 0; saved C 186 pF (12 steps), L 0.85 uH (9 steps), transmitter side","ok":true,"agoMs":1500}})js";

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
           key(applet, "Bypass the tuner") && !key(applet, "Restore the saved match") && key(applet, "Capacitor side")
           && !key(applet, "Power telemetry A, 200 ms") && !key(applet, "Diagnostic logging of raw readings")
           && !key(applet, "Inductance") && label(applet, "Inductance") && label(applet, "Capacitance"));
    report("no MATCH tile; StickyTune tile", !label(applet, "Match") && label(applet, "StickyTune"));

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
           && label(applet, "Saved match")->text() == "Saved match: none");
    report("idle: C side key shows C TX, usable", key(applet, "Capacitor side")->text() == "C TX"
           && key(applet, "Capacitor side")->isEnabled());
    report("idle: step counts in the L / C tooltips", label(applet, "Inductance")->toolTip().contains("9 steps")
           && label(applet, "Capacitance")->toolTip().contains("12 steps"));
    report("idle: StickyTune off (bit 2 set)", label(applet, "StickyTune")->text() == "STICKY OFF");
    report("idle: last tune tile", label(applet, "Last tune")->text() == "TUNE 1.0");
    save(&frame, "mfj998-idle");

    applet->setSnapshot(json(kKeyed));
    report("keyed: pill RF", label(applet, "Tuner state")->text() == "RF");
    report("keyed: antenna dimmed (receive only)", !key(applet, "Antenna 2")->isEnabled());
    report("keyed: L / C steps usable (20 W rule judged by the connection)",
           key(applet, "Capacitance up one step")->isEnabled() && key(applet, "Inductance up one step")->isEnabled());
    key(applet, "Inductance up one step")->click();
    key(applet, "Inductance down one step")->click();
    report("keyed: L keys ask for lUp / lDown", requested == QStringList{"lUp", "lDown"});
    report("keyed: TUNE usable", key(applet, "Ask the tuner to tune")->isEnabled());
    report("keyed: BYPASS and C side dimmed (receive only)", !key(applet, "Bypass the tuner")->isEnabled()
           && !key(applet, "Capacitor side")->isEnabled());
    save(&frame, "mfj998-keyed");

    applet->setSnapshot(json(kBypass));
    report("bypass: L / C read 0", label(applet, "Inductance")->text().contains("0.00")
                                   && label(applet, "Capacitance")->text() == "C 0 pF");
    report("bypass: NET BYP", label(applet, "Matching network")->text() == "NET BYP");
    report("bypass: SEMI", key(applet, "Tuning mode")->text() == "SEMI");
    report("bypass: the key reads RESTORE and is usable", key(applet, "Restore the saved match")
           && !key(applet, "Bypass the tuner") && key(applet, "Restore the saved match")->text() == "RESTORE"
           && key(applet, "Restore the saved match")->isEnabled()
           && key(applet, "Restore the saved match")->toolTip().contains("Saved: C 186 pF (12 steps)"));
    report("bypass: saved match shown", label(applet, "Saved match")->text().contains("186 pF")
           && label(applet, "Saved match")->text().contains(QString::fromUtf8("0.85 \xc2\xb5H \xc2\xb7 TX side")));
    key(applet, "Restore the saved match")->click();
    report("bypass: RESTORE asks for restore", requested.last() == "restore");
    key(applet, "Capacitor side")->click();
    report("C side key asks for cSide", requested.last() == "cSide");
    save(&frame, "mfj998-bypass");

    applet->setSnapshot(json(kPanelBypass));
    report("front-panel bypass: RESTORE dimmed, none saved", key(applet, "Restore the saved match")
           && !key(applet, "Restore the saved match")->isEnabled()
           && key(applet, "Restore the saved match")->toolTip().contains("No saved match")
           && key(applet, "Capacitor side")->text() == "C ANT");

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

    applet->showRefusal(QStringLiteral("power"));
    report("refusal text", label(applet, "Why the tuner refused")->text().contains("20 W"));

    std::printf("%s\n", g_failed ? "FAILED" : "ALL PASSED");
    return g_failed ? 1 : 0;
}
