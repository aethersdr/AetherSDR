// The PGXL front-panel presentation — what AmpApplet switches to when it is
// popped out or placed on the workspace canvas.
//
// The split is presentation only: both presentations read the same AmpModel,
// so what is pinned here is which controls each one shows, and that the port
// strips report what the amplifier actually said rather than a plausible
// filling-in.
//
// Driven through PgxlConnection with the transport injected, because the
// per-port block only exists on the direct port-9008 status — the
// radio-relayed object carries none of it. No socket or synthetic amplifier
// peer is involved.

#include "TestSettingsProfile.h"

#include "gui/AmpApplet.h"
#include "gui/AccessoryPanelWidgets.h"
#include "models/AmpModel.h"
#include "core/PgxlConnection.h"
#include "core/backends/AmpDelta.h"

#include <QApplication>
#include <QAccessible>
#include <QScopeGuard>
#include <QComboBox>
#include <QFontDatabase>
#include <QFontMetrics>
#include <algorithm>
#include <cstdlib>
#include <QLayout>
#include <QDeadlineTimer>
#include <QLabel>
#include <QPushButton>
#include <QSignalSpy>

#include <cstdio>
#include <functional>
#include "gui/AppletRailMetrics.h"

// A fit check at the rail's own 260 px can pass while the real docked width
// clips: the scrollbar track comes off it.
static constexpr int kDockedAppletWidth = AetherSDR::AppletRailMetrics::kStackedApplet;

namespace AetherSDR {
// Stands in for the socket: inbound bytes go to the reader readyRead would
// call, and command lines (status polls) go nowhere.
struct PeripheralConnectionTestAccess {
    static void injectTransport(PgxlConnection& conn, int& opened)
    {
        conn.m_connectTransport = [&opened](const QString&, quint16) { ++opened; };
        conn.m_commandWriter = [](const QByteArray&) {};
    }
    static void receive(PgxlConnection& conn, const QByteArray& bytes) { conn.processBytes(bytes); }
    static void tcpClosed(PgxlConnection& conn) { conn.onDisconnected(); }
};
}  // namespace AetherSDR

using namespace AetherSDR;

namespace {

int g_failures = 0;

#define CHECK(cond) do { if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

bool spin(std::function<bool()> done, int timeoutMs = 5000)
{
    QDeadlineTimer deadline(timeoutMs);
    while (!done() && !deadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return done();
}

// The status reply off a PGXL on firmware 3.8.9, with the state word
// substituted.
//
// `fwd` is dBm, NOT watts. This fixture read fwd=1148.0 until a live capture
// showed the amplifier's own FWD meter declared at 30.0..63.0 dBm and its
// direct status resting at exactly 30.0 with nothing being transmitted —
// 1148 was a watts figure in a dBm field, which no PGXL can emit. 60.6 dBm is
// the same 1148 W the fixture always meant, encoded the way the device does,
// and it stays consistent with the drain figures beside it: 51.9 V x 39.0 A is
// 2024 W in for 1148 W out, about 57% efficient.
//
// `swr` is return loss in dB and the direct status reports it NEGATIVE
// (-60.0 at rest on the captured unit); the relayed RL meter reports the same
// quantity positive.
QByteArray statusReply(const char* state)
{
    return QByteArray("R9|0|state=") + state +
        " bandA=40 bandB=0 bsrcA=FLEX bsrcB=FLEX flexA=FLEX-8600 flexB=FLEX-8600"
        " vac=245 vdd=51.9 id=39.0 fwd=60.6 swr=-20.0 temp=22.4 hltemp=23.0"
        " biasA=RADIO_AAB biasB=RADIO_AB fanmode=STANDARD meffa=STANDBY\n";
}

// The strip keeps its readings in child labels; find one by the text it shows.
bool rowShows(const AccessoryPortRow* row, const QString& text)
{
    const auto labels = row->findChildren<QLabel*>();
    for (const QLabel* label : labels) {
        if (label->text() == text) return true;
    }
    return false;
}

// A cell that exists but is hidden is not on the panel.
bool rowShowsVisible(const AccessoryPortRow* row, const QString& text)
{
    const auto labels = row->findChildren<QLabel*>();
    for (const QLabel* label : labels) {
        if (label->text() == text && !label->isHidden()) return true;
    }
    return false;
}

QLabel* standbyBanner(AmpApplet& applet)
{
    const auto labels = applet.findChildren<QLabel*>();
    for (QLabel* label : labels) {
        if (label->text() == QStringLiteral("STANDBY")) return label;
    }
    return nullptr;
}

}  // namespace

int main(int argc, char** argv)
{
    // A scratch settings store, not the operator's own. AmpApplet reads and
    // writes the C/F preference through AppSettings on construction, and a
    // test has no business touching the store the running app uses.
    TestSettingsProfile settingsProfile(QStringLiteral("aether-pgxl-panel-test"));
    if (!settingsProfile.isValid()) {
        std::fprintf(stderr, "could not create a temporary home — skipping\n");
        return 77;
    }
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QApplication app(argc, argv);

    // Standalone widget tests bypass main.cpp's bundled-font registration.
    // Windows offscreen can otherwise measure missing-glyph boxes as text.
    for (const char* font : {":/fonts/Inter-Regular.ttf", ":/fonts/Inter-Bold.ttf"}) {
        if (QFontDatabase::addApplicationFont(QString::fromLatin1(font)) < 0) {
            std::fprintf(stderr, "Could not load bundled test font: %s\n", font);
            return 1;
        }
    }
    CHECK(QFontMetrics(QApplication::font()).inFontUcs4(U'A'));
    if (g_failures != 0) {
        return 1;
    }

    PgxlConnection conn;
    int opened = 0;
    PeripheralConnectionTestAccess::injectTransport(conn, opened);
    auto receive = [&conn](const QByteArray& bytes) {
        PeripheralConnectionTestAccess::receive(conn, bytes);
    };
    AmpModel model;
    model.setDirectConnection(&conn);

    // The relayed object supplies the antenna → output map; the direct
    // connection supplies the per-port block. The panel needs both.
    AmpDelta d;
    d.handle = QStringLiteral("0x6F21EAB0");
    d.detectedModel = QStringLiteral("PowerGeniusXL");
    d.ip = QStringLiteral("127.0.0.1");
    d.operate = true;
    d.telemetry.insert(QStringLiteral("ant"), QStringLiteral("ANT1:PORTA,ANT2:PORTB"));
    model.applyChanges(d);

    conn.connectToPgxl(QStringLiteral("127.0.0.1"));
    CHECK(opened == 1);
    receive("V3.8.9\n");
    CHECK(conn.isConnected());
    receive(statusReply("IDLE"));
    CHECK(model.hasPortInfo());

    // In a host with a zero-margin layout rather than as a top-level window:
    // an offscreen top-level does not reliably take a resize(), and a panel
    // whose whole behaviour is "what does it do at this size" cannot be
    // measured through a size it may not have been given.
    QWidget host;
    auto* hostLayout = new QVBoxLayout(&host);
    hostLayout->setContentsMargins(0, 0, 0, 0);
    AmpApplet applet;
    hostLayout->addWidget(&applet);

    applet.setAmpModel(&model);
    applet.setDirectConnected(true);
    host.resize(560, 380);
    host.show();
    QCoreApplication::processEvents();

    auto settle = [&](QSize box) {
        // setFixedSize, not resize: an offscreen top-level does not reliably
        // take a plain resize, and a panel whose whole behaviour is "what does
        // it do at this size" cannot be measured through a size it may not
        // have been given.
        host.setFixedSize(box);
        for (int i = 0; i < 6; ++i) {
            QCoreApplication::processEvents();
            host.layout()->activate();
            applet.layout()->activate();
        }
    };
    settle(QSize(560, 380));

    const auto rows = applet.findChildren<AccessoryPortRow*>();
    CHECK(rows.size() == 2);
    if (rows.size() != 2) return 1;
    AccessoryPortRow* portA = rows.at(0);
    AccessoryPortRow* portB = rows.at(1);

    // ── Docked: the compact tile ──────────────────────────────────────
    //
    // The rail stacks every applet at one width, so the strips are not on it
    // — there is no room for them without squeezing the gauges that are the
    // reason the tile exists.
    // isVisible(), not isHidden(): the strips are taken off the panel by
    // hiding the box that holds them, so their own hidden flag never moves.
    CHECK(!applet.isFloating());
    CHECK(!portA->isVisible());
    CHECK(!portB->isVisible());

    // Fan speed only exists on the direct connection. Until the amplifier has
    // reported a mode, the rail's pull-down is up but disabled and shows no
    // mode: it keeps the row's shape without asserting a setting.
    QComboBox* fanCombo = applet.findChild<QComboBox*>(QStringLiteral("ampFanModeCombo"));
    CHECK(fanCombo != nullptr);
    if (fanCombo) {
        CHECK(fanCombo->isVisible());
        CHECK(!fanCombo->isEnabled());
        CHECK(fanCombo->currentIndex() == -1);
    }

    // ── Expanded ──────────────────────────────────────────────────────
    applet.setFloating(true);
    QCoreApplication::processEvents();
    CHECK(portA->isVisible());
    CHECK(portB->isVisible());

    // Exactly one operate control is up at a time, and it is the one that
    // belongs to the presentation.
    {
        QPushButton* rail = nullptr;
        PanelKey* key = nullptr;
        for (QPushButton* btn : applet.findChildren<QPushButton*>()) {
            if (auto* panelKey = qobject_cast<PanelKey*>(btn)) key = panelKey;
            else if (btn->text() == QStringLiteral("OPERATE")
                     || btn->text() == QStringLiteral("STANDBY")) rail = btn;
        }
        CHECK(key != nullptr);
        CHECK(rail != nullptr);
        if (key && rail) {
            CHECK(!key->isHidden());
            CHECK(rail->isHidden());

            // The key commands the state the amplifier is NOT in. Operating,
            // it asks for standby.
            QSignalSpy operate(&applet, &AmpApplet::operateToggled);
            key->click();
            CHECK(operate.count() == 1);
            if (operate.count() == 1) {
                CHECK(operate.takeFirst().at(0).toBool() == false);
            }
        }
    }

    // ── Fan speed ─────────────────────────────────────────────────────
    //
    // The rail keeps the pull-down (#3905 — three modes listed rather than
    // clicked through blind); the panel gets a one-letter key, because the
    // control row there is keys. Exactly one is up at a time.
    {
        PanelKey* fanKey = nullptr;
        PanelKey* stbyKey = nullptr;
        for (PanelKey* k : applet.findChildren<PanelKey*>()) {
            if (k->accessibleName().contains(QStringLiteral("Fan"))) fanKey = k;
            else stbyKey = k;
        }
        CHECK(fanKey != nullptr);
        CHECK(stbyKey != nullptr);
        if (fanKey && stbyKey && fanCombo) {
            // No mode reported yet — still nothing up, in either presentation.
            CHECK(!fanKey->isVisible());

            applet.setFanMode(QStringLiteral("STANDARD"));
            QCoreApplication::processEvents();
            CHECK(fanKey->isVisible());
            CHECK(!fanCombo->isVisible());   // the rail's control, not the panel's
            CHECK(fanKey->text() == QStringLiteral("S"));
            // The letter is the caption, not the whole story: the mode's name
            // is on the tooltip and in the accessible name, so nothing is
            // available only as an initial.
            CHECK(fanKey->accessibleName().contains(QStringLiteral("STANDARD")));
            CHECK(fanKey->toolTip().contains(QStringLiteral("STANDARD")));

            // Square, and exactly as tall as the key beside it.
            CHECK(fanKey->sizeHint().width() == fanKey->sizeHint().height());
            CHECK(fanKey->sizeHint().height() == stbyKey->sizeHint().height());

            // One press cycles to the next mode and commands it once.
            QSignalSpy fan(&applet, &AmpApplet::fanModeChanged);
            fanKey->click();
            QCoreApplication::processEvents();
            CHECK(fan.count() == 1);
            if (fan.count() == 1) {
                CHECK(fan.takeFirst().at(0).toString() == QStringLiteral("CONTEST"));
            }
            CHECK(fanKey->text() == QStringLiteral("C"));
            fanKey->click();
            CHECK(fanKey->text() == QStringLiteral("B"));
            // And wraps, so every mode is reachable from every other.
            fanKey->click();
            CHECK(fanKey->text() == QStringLiteral("S"));

            // The key and the pull-down are two faces of one mode, so a status
            // from the amplifier moves both — and must not echo a command back.
            QSignalSpy echo(&applet, &AmpApplet::fanModeChanged);
            applet.setFanMode(QStringLiteral("BROADCAST"));
            CHECK(echo.count() == 0);
            CHECK(fanKey->text() == QStringLiteral("B"));
            CHECK(fanCombo->currentData().toString() == QStringLiteral("BROADCAST"));
            applet.setFanMode(QStringLiteral("STANDARD"));
        }
    }

    // ── What the strips show ──────────────────────────────────────────
    //
    // Port A is on 40m with the AAB bias profile, fed by a FLEX-8600. Port B
    // has no band, which is how the amplifier reports a port nothing is
    // driving — so the band cell reads N/A while the configuration cells
    // still describe how the port is set up.
    CHECK(rowShows(portA, QStringLiteral("40")));
    CHECK(rowShows(portA, QStringLiteral("AAB")));
    CHECK(rowShows(portB, QStringLiteral("N/A")));
    CHECK(rowShows(portB, QStringLiteral("AB")));
    // The source radio is configuration, so it is on the panel — visibly, and
    // in the spoken sentence — on both ports. The strip widget is shared with
    // the tuner, which hides this cell when it cannot say what is on a port;
    // that must not leak into the amplifier's strips.
    for (const AccessoryPortRow* row : {portA, portB}) {
        CHECK(rowShowsVisible(row, QStringLiteral("FLEX-8600")));
        CHECK(row->accessibleDescription().contains(QStringLiteral("FLEX-8600")));
    }

    // The frequency cell is not on an amplifier's strip at all. The PGXL
    // reports no frequency per port, and a cell standing at N/A forever would
    // say a reading is missing rather than that there is none to take. The
    // tuner's strips, which do have one, keep it.
    for (const AccessoryPortRow* row : {portA, portB}) {
        const auto labels = row->findChildren<QLabel*>();
        int visibleNa = 0;
        for (const QLabel* label : labels) {
            if (label->text() == QStringLiteral("N/A") && !label->isHidden()) ++visibleNa;
        }
        // Port B's band is the only N/A that may be showing; port A has none.
        CHECK(visibleNa <= 1);
    }
    CHECK(!rowShowsVisible(portA, QStringLiteral("N/A")));

    // The spoken description reads as a sentence in the amplifier's normal
    // case too, where the state cell is deliberately empty — a separator left
    // standing around an empty piece speaks as ", ,".
    CHECK(!portA->accessibleDescription().contains(QStringLiteral(", ,")));
    CHECK(!portB->accessibleDescription().contains(QStringLiteral(", ,")));
    CHECK(portA->accessibleDescription().contains(QStringLiteral("band 40")));

    // ── Which port transmits ──────────────────────────────────────────
    //
    // From the amplifier's antenna → output map, not from the state word:
    // the word only distinguishes the ports once RF is already flowing.
    applet.setTxAntenna(QStringLiteral("ANT1"));
    QCoreApplication::processEvents();
    CHECK(portA->accessibleDescription().contains(QStringLiteral("transmit port")));
    CHECK(!portB->accessibleDescription().contains(QStringLiteral("transmit port")));

    applet.setTxAntenna(QStringLiteral("ANT2"));
    QCoreApplication::processEvents();
    CHECK(!portA->accessibleDescription().contains(QStringLiteral("transmit port")));
    CHECK(portB->accessibleDescription().contains(QStringLiteral("transmit port")));

    // An antenna that does not run through the amplifier outlines neither
    // port. Outlining one would claim RF passes through it.
    applet.setTxAntenna(QStringLiteral("XVTR"));
    QCoreApplication::processEvents();
    CHECK(!portA->accessibleDescription().contains(QStringLiteral("transmit port")));
    CHECK(!portB->accessibleDescription().contains(QStringLiteral("transmit port")));

    // ── The state cell speaks only when it has something to say ───────
    //
    // Operating is the normal condition and carries no word for it — the
    // amplifier's own panel has none — and keying is already on the PTT lamp,
    // so neither puts anything in the cell.
    CHECK(!rowShowsVisible(portA, QStringLiteral("OPR")));
    receive(statusReply("TRANSMIT_A"));
    CHECK(model.portA().ptt);
    QCoreApplication::processEvents();
    CHECK(!rowShowsVisible(portA, QStringLiteral("TX")));
    CHECK(!rowShowsVisible(portB, QStringLiteral("OPR")));

    // A fault does: it is the one thing on this strip an operator has to act
    // on, and it is named rather than left to the absence of a word.
    receive(statusReply("FAULT"));
    CHECK(model.stateText() == QLatin1String("FAULT"));
    QCoreApplication::processEvents();
    CHECK(rowShowsVisible(portA, QStringLiteral("FAULT")));
    // And a fault is NOT standby. Read as one, the banner covers the strips
    // and tells the operator the amplifier is out of circuit by choice at the
    // moment it has tripped — hiding the cell that just said FAULT.
    CHECK(portA->isVisible());
    {
        QLabel* banner = standbyBanner(applet);
        if (banner) CHECK(!banner->isVisible());
    }

    // ── Coming up, and tripped ────────────────────────────────────────
    //
    // POWERUP, SELFCHECK and FAULT are none of standby, operating, or each
    // other. The one reading that must not happen is any of them shown as
    // OPERATE in the operating colour — and the press must not be inverted
    // by the same mistake. Before the panel existed the rail button was fed a
    // derived operate() flag, which is false for all three; POWERUP and
    // SELFCHECK have to keep asking for operate, and only FAULT changes, to
    // ask for standby instead of insisting a tripped amplifier operate.
    {
        PanelKey* key = nullptr;
        for (PanelKey* k : applet.findChildren<PanelKey*>()) {
            // By name, not by "whichever is not the fan key": the panel
            // carries a third key now (MEffA) and a fourth would silently
            // become the one this picked up.
            if (k->accessibleName().contains(QStringLiteral("STBY"))) key = k;
        }
        QPushButton* rail = nullptr;
        for (QPushButton* b : applet.findChildren<QPushButton*>()) {
            if (!qobject_cast<PanelKey*>(b)
                    && b->objectName() != QStringLiteral("ampTempUnitButton")
                    && b->objectName() != QStringLiteral("ampHlTempButton")) rail = b;
        }
        CHECK(key != nullptr);
        CHECK(rail != nullptr);

        struct Case { const char* word; const char* caption; bool wantsOperate; };
        const Case cases[] = {
            {"POWERUP",   "PWRUP",   true},
            {"SELFCHECK", "CHECK",   true},
            {"FAULT",     "FAULT",   false},
            {"STANDBY",   "STANDBY", true},
            {"IDLE",      "OPERATE", false},
        };
        for (const Case& c : cases) {
            receive(statusReply(c.word));
            CHECK(model.stateText() == QLatin1String(c.word));
            QCoreApplication::processEvents();
            if (rail) {
                CHECK(rail->text() == QLatin1String(c.caption));
            }
            if (key) {
                QSignalSpy operate(&applet, &AmpApplet::operateToggled);
                key->click();
                CHECK(operate.count() == 1);
                if (operate.count() == 1) {
                    CHECK(operate.takeFirst().at(0).toBool() == c.wantsOperate);
                }
            }
        }
        // And the rail button and the panel key can never disagree — they run
        // through the same decision.
        receive(statusReply("POWERUP"));
        CHECK(model.stateText() == QLatin1String("POWERUP"));
        if (rail) {
            QSignalSpy operate(&applet, &AmpApplet::operateToggled);
            rail->click();
            CHECK(operate.count() == 1);
            if (operate.count() == 1) CHECK(operate.takeFirst().at(0).toBool());
        }
    }

    // ── Standby ───────────────────────────────────────────────────────
    //
    // Out of circuit there is no per-port reading left, so the banner takes
    // the whole area rather than leaving two strips of stale cells up.
    receive(statusReply("STANDBY"));
    CHECK(spin([&] { return !rows.at(0)->isVisible(); }));
    QLabel* banner = standbyBanner(applet);
    CHECK(banner != nullptr);
    if (banner) CHECK(banner->isVisible());
    // It reports a state and takes no clicks, so it is not drawn as the lit
    // STBY key (#5939).
    if (banner) CHECK(banner->styleSheet().contains(QStringLiteral("dashed")));

    // The banner replaces the strips beside the keys, never the keys: pressing
    // STBY is how the amplifier comes back out of standby, so it has to
    // survive the state it is the exit from.
    for (PanelKey* k : applet.findChildren<PanelKey*>()) {
        CHECK(k->isVisible());
    }

    {
        // In standby the key asks for operate — the opposite of what it asked
        // for a moment ago, from the same press.
        PanelKey* key = nullptr;
        for (PanelKey* k : applet.findChildren<PanelKey*>()) {
            // By name, not by "whichever is not the fan key": the panel
            // carries a third key now (MEffA) and a fourth would silently
            // become the one this picked up.
            if (k->accessibleName().contains(QStringLiteral("STBY"))) key = k;
        }
        CHECK(key != nullptr);
        if (key) {
            QSignalSpy operate(&applet, &AmpApplet::operateToggled);
            key->click();
            CHECK(operate.count() == 1);
            if (operate.count() == 1) {
                CHECK(operate.takeFirst().at(0).toBool() == true);
            }
        }
    }

    // ── The readouts reflow with the presentation ─────────────────────
    //
    // A 2x2 grid in both presentations: temperatures in the first column,
    // voltages in the second. Docked, the connection indicator ends the
    // second row; floating, it is the column's last line. The grid cells are
    // the same widgets in both presentations.
    {
        QPushButton* temp = applet.findChild<QPushButton*>(QStringLiteral("ampTempUnitButton"));
        QPushButton* hl = applet.findChild<QPushButton*>(QStringLiteral("ampHlTempButton"));
        QLabel* vac = applet.findChild<QLabel*>(QStringLiteral("ampMainsVoltage"));
        QLabel* vdd = applet.findChild<QLabel*>(QStringLiteral("ampDrainVoltage"));
        QLabel* source = applet.findChild<QLabel*>(QStringLiteral("ampConnectionSource"));
        CHECK(temp && hl && vac && vdd && source);
        if (temp && hl && vac && vdd && source) {
            // Abreast is an overlap rather than an identical y: the cells are
            // vertically Fixed, so a shorter one is centred in the row rather
            // than stretched to it.
            auto abreast = [](QWidget* a, QWidget* b) {
                const QPoint pa = a->mapTo(a->window(), QPoint(0, 0));
                const QPoint pb = b->mapTo(b->window(), QPoint(0, 0));
                return pa.y() < pb.y() + b->height() && pb.y() < pa.y() + a->height();
            };
            auto at = [&applet](QWidget* w) { return w->mapTo(&applet, QPoint(0, 0)); };
            // The grid, in both presentations: PA over HL, Vac over Vdd, the
            // voltages in a second column that starts at one x.
            auto gridHolds = [&] {
                CHECK(at(hl).y() >= at(temp).y() + temp->height());
                CHECK(at(temp).x() == at(hl).x());
                CHECK(abreast(temp, vac));
                CHECK(abreast(hl, vdd));
                CHECK(at(vac).x() == at(vdd).x());
                CHECK(at(vac).x() > at(temp).x() + temp->width());
            };

            settle(QSize(560, 380));
            CHECK(applet.isFloating());
            gridHolds();
            // Floating: the indicator on its own line, bottom-right.
            CHECK(at(source).y() > at(vdd).y() + vdd->height());
            CHECK(applet.width() - at(source).x() - source->width() < 20);
            const int floatInset = applet.height() - at(source).y() - source->height();
            CHECK(floatInset >= 6);
            CHECK(floatInset < 20);

            // Docked, at the width a stacked applet actually gets — the rail
            // is 260 px but the scrollbar track comes off it, so 260 here
            // passed while the real docked width clipped (#7077).
            applet.setFloating(false);
            settle(QSize(kDockedAppletWidth, 380));
            gridHolds();
            CHECK(abreast(vdd, source));
            CHECK(applet.width() - at(source).x() - source->width() < 20);
            CHECK(at(source).x() >= at(vdd).x() + vdd->width());
            // Same height as Vdd, so centring puts both texts on one line: a
            // box a pixel shorter needs a half-pixel offset, which rounds
            // away and lifts the indicator's text above Vdd's.
            CHECK(source->height() == vdd->height());
            CHECK(at(source).y() == at(vdd).y());

            // Nothing is squeezed below the width its text needs.
            QPushButton* meffa = applet.findChild<QPushButton*>(QStringLiteral("ampMeffaButton"));
            QComboBox* fan = applet.findChild<QComboBox*>(QStringLiteral("ampFanModeCombo"));
            QPushButton* operate = nullptr;
            for (QPushButton* b : applet.findChildren<QPushButton*>()) {
                if (b->isVisible() && (b->text() == QStringLiteral("OPERATE")
                                       || b->text() == QStringLiteral("STANDBY"))) {
                    operate = b;
                }
            }
            CHECK(operate != nullptr);
            for (QWidget* w : std::initializer_list<QWidget*>{temp, hl, vac, vdd, source,
                                                              meffa, fan, operate}) {
                if (w && w->isVisible()) {
                    CHECK(w->width() >= w->sizeHint().width());
                }
            }
            // The controls share one height.
            for (QWidget* w : std::initializer_list<QWidget*>{meffa, fan}) {
                if (w && w->isVisible() && operate) {
                    CHECK(w->height() == operate->height());
                }
            }
            if (operate) {
                // The row's edges are the tallest control's: they differ in
                // height, and a shorter one is centred in the row.
                int controlsTop = at(operate).y();
                int controlsBottom = 0;
                for (QWidget* w : std::initializer_list<QWidget*>{meffa, fan, operate}) {
                    if (w && w->isVisible()) {
                        controlsTop = std::min(controlsTop, at(w).y());
                        controlsBottom = std::max(controlsBottom, at(w).y() + w->height());
                    }
                }
                // Controls first, then the readings, with as much space above
                // them as below.
                const int readingsTop = at(temp).y();
                CHECK(readingsTop >= controlsBottom);
                const int readingsBottom = std::max({at(hl).y() + hl->height(),
                                                     at(vdd).y() + vdd->height(),
                                                     at(source).y() + source->height()});
                CHECK(std::abs((readingsTop - controlsBottom)
                               - (applet.height() - readingsBottom)) <= 2);
                // And the controls stand apart from the Id gauge above them.
                QWidget* idGauge = nullptr;
                for (QWidget* w : applet.findChildren<QWidget*>()) {
                    if (w->accessibleName() == QStringLiteral("Drain current")) idGauge = w;
                }
                CHECK(idGauge != nullptr);
                if (idGauge) {
                    CHECK(controlsTop - (at(idGauge).y() + idGauge->height()) >= 8);
                }
            }
            // Still the same widgets, still inside the applet.
            CHECK(temp->parentWidget() == vdd->parentWidget());

            applet.setFloating(true);
            settle(QSize(560, 380));
            gridHolds();
            CHECK(at(source).y() > at(vdd).y() + vdd->height());
        }
    }

    // ── The pad gives up everything before anything else resizes ──────
    //
    // The bottom pad is the only item in the column that may change height.
    // Dragging the panel shorter drains it to its minimum first; only then
    // does the scale start shrinking the contents. Without that, the readings
    // and the keys begin moving while there is still an inch of empty space
    // under them.
    receive(statusReply("IDLE"));
    CHECK(model.stateText() == QLatin1String("IDLE"));
    {
        PanelKey* key = nullptr;
        for (PanelKey* k : applet.findChildren<PanelKey*>()) {
            // By name, not by "whichever is not the fan key": the panel
            // carries a third key now (MEffA) and a fourth would silently
            // become the one this picked up.
            if (k->accessibleName().contains(QStringLiteral("STBY"))) key = k;
        }
        CHECK(key != nullptr);
        if (key) {
            // Both of these are width-limited: the contents are at the same
            // scale and the extra height is all pad.
            settle(QSize(420, 400));
            const QSize tall = key->size();

            // The floor has to reflect what the column actually costs. It is
            // derived from a measurement of the laid-out panel, and that
            // measurement is only right once Qt has applied the style sheets
            // that decide the type's size — which it does over the turns
            // AFTER they are set, not on the call. Taken too early the column
            // reads a third taller than it ever is, the floor rises with it,
            // and the panel starts shrinking its contents while there is still
            // an inch of empty space under them.
            //
            // 420x400 is width-limited, so the panel is at scale 1.0 here and
            // its size hint IS what the column costs.
            const int settledCost = applet.sizeHint().height();
            const int honestFloor = qRound(settledCost * kPanelMinScale) + kPanelBottomGap;
            CHECK(applet.minimumSizeHint().height() <= honestFloor + 12);

            // The heights are taken FROM the measured column rather than
            // written down. What is being pinned is where the pad gives way
            // relative to what the contents cost: slack above the contents is
            // pad, and the pad gives way first. Add a gauge row and any fixed
            // number here would silently start testing the old row count.
            settle(QSize(420, settledCost + 50));
            CHECK(key->size() == tall);
            settle(QSize(420, settledCost + kPanelBottomGap + 20));
            CHECK(key->size() == tall);

            // Past the point where the pad has drained, height becomes the
            // limit and the contents finally give way — and only then.
            settle(QSize(420, honestFloor - 13));
            CHECK(key->height() < tall.height());

            // And the slack goes UNDER the contents, not around them. With
            // nothing in the column able to expand, a box layout spreads the
            // leftover between the rows instead, and the readings drift apart
            // down a tall panel.
            settle(QSize(420, 400));
            QLabel* pwr = nullptr;
            for (QLabel* l : applet.findChildren<QLabel*>()) {
                if (l->text().startsWith(QStringLiteral("PWR"))) pwr = l;
            }
            CHECK(pwr != nullptr);
            if (pwr) CHECK(pwr->mapTo(&applet, QPoint(0, 0)).y() < 24);
        }
    }

    // ── The floor does not ratchet ────────────────────────────────────
    //
    // The minimum comes from the minimum scale, not from the children the
    // current scale has just sized. Derived from the layout instead, a panel
    // enlarged once could never be made small again.
    const QSize floorBefore = applet.minimumSizeHint();
    settle(QSize(900, 700));
    CHECK(applet.minimumSizeHint() == floorBefore);
    settle(QSize(360, 260));
    CHECK(applet.minimumSizeHint() == floorBefore);
    CHECK(applet.size().width() == 360 && applet.size().height() == 260);

    // ── The alert banner ──────────────────────────────────────────────
    receive("M|PA OVERTEMP\n");
    CHECK(!model.alert().isEmpty());
    QCoreApplication::processEvents();
    {
        QLabel* overlay = nullptr;
        for (QLabel* label : applet.findChildren<QLabel*>()) {
            if (label->text() == QStringLiteral("PA OVERTEMP")) overlay = label;
        }
        CHECK(overlay != nullptr);
        if (overlay) {
            CHECK(!overlay->isHidden());
            // It covers the applet rather than sharing a row with the
            // readings: a fault is missable tucked above them.
            CHECK(overlay->geometry() == applet.rect());
            // Device text, rendered literally. AutoText would treat anything
            // markup-shaped as rich text and fetch a remote <img> from it.
            CHECK(overlay->textFormat() == Qt::PlainText);
        }
    }

    // The amplifier clears it on its own schedule; there is no local timer to
    // get out of step with the device.
    receive("M|\n");
    CHECK(model.alert().isEmpty());
    QCoreApplication::processEvents();
    for (QLabel* label : applet.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("PA OVERTEMP")) CHECK(label->isHidden());
    }

    // ── Losing the amplifier ──────────────────────────────────────────
    //
    // The strips stop being refreshed, so they are emptied rather than left
    // claiming a band the amplifier may have moved off.
    using Politeness = QAccessible::AnnouncementPoliteness;
    static QList<QPair<QString, Politeness>> notices;
    const bool wasActive = QAccessible::isActive();
    const auto oldHandler = QAccessible::installUpdateHandler([](QAccessibleEvent* event) {
        if (event->type() == QAccessible::Announcement) {
            const auto* notice = static_cast<const QAccessibleAnnouncementEvent*>(event);
            notices.append({notice->message(), notice->politeness()});
        }
    });
    const auto restore = qScopeGuard([=]() {
        QAccessible::installUpdateHandler(oldHandler);
        QAccessible::setActive(wasActive);
    });
    QAccessible::setActive(true);
    PeripheralConnectionTestAccess::tcpClosed(conn);
    CHECK(notices.size() == 1 && notices.first() ==
          qMakePair(QStringLiteral("Power Genius XL connection lost."), Politeness::Assertive));
    CHECK(!model.hasPortInfo());
    QCoreApplication::processEvents();
    CHECK(!rowShows(portA, QStringLiteral("40")));
    CHECK(!rowShows(portA, QStringLiteral("AAB")));

    // Fan speed goes with it: it is commandable only over the direct
    // connection, so the key comes down rather than standing there unable to
    // do anything.
    applet.setDirectConnected(false);
    QCoreApplication::processEvents();
    for (PanelKey* k : applet.findChildren<PanelKey*>()) {
        if (k->accessibleName().contains(QStringLiteral("Fan")))
            CHECK(!k->isVisible());
    }

    const auto reconnect = [&] {
        conn.connectToPgxl(QStringLiteral("127.0.0.1"));
        receive("V3.8.9\n");
        CHECK(conn.isConnected());
    };
    applet.setRadioConnected(true);
    reconnect();
    PeripheralConnectionTestAccess::tcpClosed(conn);
    CHECK(notices.size() == 2 && notices.last() ==
          qMakePair(QStringLiteral("Power Genius XL direct connection lost. Control is available through the radio."),
                    Politeness::Polite));
    reconnect();
    PeripheralConnectionTestAccess::tcpClosed(conn);
    CHECK(notices.size() == 2);
    AmpDelta removed;
    removed.handle = d.handle;
    removed.removed = true;
    model.applyChanges(removed);
    CHECK(notices.size() == 3 && notices.last().second == Politeness::Assertive);
    model.applyChanges(d);
    CHECK(spin([&] { return notices.size() == 4; }));
    CHECK(notices.size() == 4 && notices.last() ==
          qMakePair(QStringLiteral("Power Genius XL control restored through the radio."), Politeness::Polite));
    model.applyChanges(removed);
    CHECK(notices.size() == 5 && notices.last().second == Politeness::Assertive);
    applet.setRadioConnected(false);
    reconnect();
    conn.disconnect();
    PeripheralConnectionTestAccess::tcpClosed(conn);
    CHECK(notices.size() == 5);

    if (g_failures == 0) {
        std::printf("pgxl_panel_test: all checks passed\n");
        return 0;
    }
    std::printf("pgxl_panel_test: %d failure(s)\n", g_failures);
    return 1;
}
