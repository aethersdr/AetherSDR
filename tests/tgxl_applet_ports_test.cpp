// TGXL applet: what the port strips claim, and the order the STANDBY
// transition is commanded in.
//
//  * The relay-path status carries no per-port block and no trigger mode, so
//    port B's source cell is left out rather than labelled "RF SENSE" — a
//    guess that is wrong on a PTT-keyed port. Port A names the connected
//    radio while there is one and shows nothing when there is not.
//
//  * BYPASS → STANDBY is two commands. Operate goes first so every status the
//    radio reports in between already reads STANDBY (operate=0); bypass first
//    would report operate=1 bypass=0 and flash OPERATE. The model applies each
//    status exactly as reported (Principle II) — the order is what keeps the
//    display steady, not any filtering of what the radio says.
//
//  * On a TGXL reached by manual IP only, a click that needs both verbs is
//    ONE refusal (TunerModel::setOperateAndBypass), not one per verb. The
//    direct link is marked up with its `connected` signal; no socket opens.
//
// The port strips are checked on the relay path only: the direct port-9010
// path needs a live socket, and its source cell goes through the same
// setSourceVisible pinned in tgxl_panel_widgets_test.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "gui/AccessoryPanelWidgets.h"
#include "gui/TunerApplet.h"
#include "models/TunerModel.h"
#include "core/TgxlConnection.h"
#include "core/backends/TunerDelta.h"

#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QDeadlineTimer>
#include <QLabel>
#include <QPushButton>
#include <QScopeGuard>
#include <QStringList>
#include <QVBoxLayout>

#include <cstdio>

namespace AetherSDR {
struct PeripheralConnectionTestAccess {
    static void injectTransport(TgxlConnection& connection)
    {
        connection.m_connectTransport = [](const QString&, quint16) {};
        connection.m_commandWriter = [](const QByteArray&) {};
    }
    static void finishHandshake(TgxlConnection& connection)
    {
        connection.onConnected();
        connection.processBytes("V1.2.17\n");
    }
    static void receive(TgxlConnection& connection, const QByteArray& bytes)
    {
        connection.processBytes(bytes);
    }
    static void close(TgxlConnection& connection) { connection.onDisconnected(); }
};
}

using namespace AetherSDR;

namespace {

int g_failures = 0;

#define CHECK(cond) do { if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

void settle(int ms = 50)
{
    QDeadlineTimer deadline(ms);
    while (!deadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
}

// A cell that exists but is hidden is not on the panel.
bool rowShowsVisible(const AccessoryPortRow* row, const QString& text)
{
    for (const QLabel* label : row->findChildren<QLabel*>()) {
        if (label->text() == text && !label->isHidden()) return true;
    }
    return false;
}

QPushButton* keyReading(QWidget* applet, const QString& caption)
{
    for (auto* btn : applet->findChildren<QPushButton*>()) {
        if (btn->text() == caption) return btn;
    }
    return nullptr;
}

void seed(TunerModel& model, bool operate, bool bypass)
{
    TunerDelta d;
    d.operate = operate;
    d.bypass = bypass;
    model.applyChanges(d);
}

using Politeness = QAccessible::AnnouncementPoliteness;
QList<QPair<QString, Politeness>> lossAnnouncements;
QObject* announcementTarget = nullptr;

void recordLossAnnouncement(QAccessibleEvent* event)
{
    if (event->type() == QAccessible::Announcement) {
        const auto* notice = static_cast<const QAccessibleAnnouncementEvent*>(event);
        announcementTarget = notice->object();
        lossAnnouncements.append({notice->message(), notice->politeness()});
    }
}

void testDirectLossAnnouncement()
{
    const bool wasActive = QAccessible::isActive();
    const auto oldHandler = QAccessible::installUpdateHandler(recordLossAnnouncement);
    const auto restore = qScopeGuard([=]() {
        QAccessible::installUpdateHandler(oldHandler);
        QAccessible::setActive(wasActive);
        lossAnnouncements.clear();
        announcementTarget = nullptr;
    });
    QAccessible::setActive(true);

    TgxlConnection connection;
    PeripheralConnectionTestAccess::injectTransport(connection);
    TunerModel model;
    model.setDirectConnection(&connection);
    QWidget window;
    QVBoxLayout layout(&window);
    QPushButton other(QStringLiteral("Other control"), &window);
    TunerApplet applet(&window);
    applet.setTunerModel(&model);
    layout.addWidget(&other);
    layout.addWidget(&applet);
    applet.hide();
    window.show();
    other.setFocus();
    settle();
    CHECK(!applet.isVisible() && other.hasFocus());

    const auto connect = [&]() {
        connection.connectToTgxl(QStringLiteral("192.0.2.2"), 9010);
        PeripheralConnectionTestAccess::finishHandshake(connection);
        CHECK(connection.isConnected());
    };
    // A failed initial attempt and an intentional disconnect stay quiet.
    connection.connectToTgxl(QStringLiteral("192.0.2.2"), 9010);
    PeripheralConnectionTestAccess::close(connection);
    connect();
    connection.disconnect();
    PeripheralConnectionTestAccess::close(connection);
    CHECK(lossAnnouncements.isEmpty());

    connect();
    PeripheralConnectionTestAccess::close(connection);
    CHECK(lossAnnouncements.size() == 1);
    CHECK(announcementTarget == &window);
    if (!lossAnnouncements.isEmpty()) {
        CHECK(lossAnnouncements.constLast() ==
              qMakePair(QStringLiteral("Tuner Genius XL connection lost."), Politeness::Assertive));
    }
    connect();
    PeripheralConnectionTestAccess::close(connection);
    CHECK(lossAnnouncements.size() == 1);

    // A hidden top-level panel falls back to the active application window.
    QWidget alternate;
    alternate.show();
    window.hide();
    alternate.activateWindow();
    settle();
    CHECK(QApplication::activeWindow() == &alternate);

    // A surviving radio relay remains usable and changes urgency.
    model.setHandle(QStringLiteral("0x2000"));
    applet.setRadioConnected(true);
    connect();
    PeripheralConnectionTestAccess::close(connection);
    CHECK(lossAnnouncements.size() == 2);
    CHECK(announcementTarget == &alternate);
    if (!lossAnnouncements.isEmpty()) {
        CHECK(lossAnnouncements.constLast() ==
              qMakePair(QStringLiteral("Tuner Genius XL direct connection lost. Control is available through the radio."),
                        Politeness::Polite));
    }

    model.removeRadioRelay();
    CHECK(lossAnnouncements.size() == 3 && lossAnnouncements.last().second == Politeness::Assertive);
    model.setHandle(QStringLiteral("0x2000"));
    settle(1150);
    CHECK(lossAnnouncements.size() == 4 && lossAnnouncements.last() ==
          qMakePair(QStringLiteral("Tuner Genius XL control restored through the radio."), Politeness::Polite));
    model.removeRadioRelay();
    CHECK(lossAnnouncements.size() == 5 && lossAnnouncements.last().second == Politeness::Assertive);
    connect();
    settle(1150);
    CHECK(lossAnnouncements.size() == 6 && lossAnnouncements.last() ==
          qMakePair(QStringLiteral("Tuner Genius XL direct connection restored."), Politeness::Polite));
    PeripheralConnectionTestAccess::close(connection);
    CHECK(lossAnnouncements.size() == 7 && lossAnnouncements.last().second == Politeness::Assertive);
    model.setHandle(QStringLiteral("0x2000"));
    model.setHandle({});
    applet.setRadioConnected(false);
    settle(1150);
    CHECK(lossAnnouncements.size() == 7);
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile settingsProfile(QStringLiteral("tgxl_applet_ports_test"));
    QApplication app(argc, argv);
    AppSettings::instance().load();

    testDirectLossAnnouncement();

    TunerModel model;
    model.setHandle(QStringLiteral("0x2000"));
    seed(model, true, false);

    TunerApplet applet;
    CHECK(!applet.cycleOperateFromShortcut());
    applet.setTunerModel(&model);
    applet.setFloating(true);           // the port strips are the expanded panel's
    applet.resize(420, 360);
    applet.show();
    settle();

    QLabel* sourceIndicator = applet.findChild<QLabel*>(QStringLiteral("tunerConnectionSource"));
    CHECK(sourceIndicator != nullptr);
    if (sourceIndicator) {
        const QPoint at = sourceIndicator->mapTo(&applet, QPoint(0, 0));
        const int bottomInset = applet.height() - at.y() - sourceIndicator->height();
        CHECK(bottomInset >= 6);
        CHECK(bottomInset < 20);
    }

    const auto rows = applet.findChildren<AccessoryPortRow*>();
    CHECK(rows.size() == 2);
    if (rows.size() != 2) return 1;
    AccessoryPortRow* portA = rows.at(0);
    AccessoryPortRow* portB = rows.at(1);

    // ── Relay-path source cells ──────────────────────────────────────────
    applet.setRadioModelName(QStringLiteral("FLEX-8600"));
    applet.setRadioConnected(true);
    settle();
    CHECK(rowShowsVisible(portA, QStringLiteral("FLEX-8600")));
    CHECK(portA->accessibleDescription().contains(QStringLiteral("FLEX-8600")));
    for (const AccessoryPortRow* row : {portA, portB}) {
        CHECK(!rowShowsVisible(row, QStringLiteral("RF SENSE")));
        CHECK(!row->accessibleDescription().contains(QStringLiteral("RF SENSE")));
    }
    // Port B's trigger mode and source are not knowable here: no cell at all,
    // not the placeholder dash and not the connected radio's name.
    CHECK(!rowShowsVisible(portB, QStringLiteral("—")));
    CHECK(!rowShowsVisible(portB, QStringLiteral("FLEX-8600")));
    CHECK(!portB->accessibleDescription().contains(QStringLiteral("FLEX-8600")));

    // Disconnected: port A no longer names a radio, visually or spoken.
    applet.setRadioConnected(false);
    settle();
    CHECK(!rowShowsVisible(portA, QStringLiteral("FLEX-8600")));
    CHECK(!rowShowsVisible(portA, QStringLiteral("NO RADIO")));
    CHECK(!portA->accessibleDescription().contains(QStringLiteral("FLEX-8600")));
    applet.setRadioConnected(true);
    settle();
    CHECK(rowShowsVisible(portA, QStringLiteral("FLEX-8600")));

    // ── BYPASS → STANDBY: operate is commanded first ─────────────────────
    QStringList wire;
    QObject::connect(&model, &TunerModel::operateRequested, &model, [&wire](bool on) {
        wire << QStringLiteral("operate=%1").arg(on ? 1 : 0);
    });
    QObject::connect(&model, &TunerModel::bypassRequested, &model, [&wire](bool on) {
        wire << QStringLiteral("bypass=%1").arg(on ? 1 : 0);
    });

    // Expanded STBY key.
    seed(model, true, true);
    settle();
    QPushButton* stby = keyReading(&applet, QStringLiteral("STBY"));
    CHECK(stby != nullptr);
    if (!stby) return 1;
    wire.clear();
    stby->click();
    CHECK(wire.size() == 2 && wire.value(0) == QStringLiteral("operate=0")
          && wire.value(1) == QStringLiteral("bypass=0"));
    if (wire.value(0) != QStringLiteral("operate=0")) {
        std::fprintf(stderr, "  wire: %s\n", qPrintable(wire.join(QStringLiteral(", "))));
    }

    // The radio's status after the first command. It is applied as reported
    // — the model is not holding bypass against it — and it already reads
    // STANDBY, so nothing in between says OPERATE.
    seed(model, false, true);
    settle();
    CHECK(!model.isOperate() && model.isBypass());
    CHECK(keyReading(&applet, QStringLiteral("STANDBY")) != nullptr);
    CHECK(keyReading(&applet, QStringLiteral("OPERATE")) == nullptr);
    seed(model, false, false);
    settle();
    CHECK(!model.isOperate() && !model.isBypass());
    CHECK(keyReading(&applet, QStringLiteral("STANDBY")) != nullptr);

    // Docked rail: the same transition through cycleOperateState.
    applet.setFloating(false);
    seed(model, true, true);
    settle();
    QPushButton* rail = keyReading(&applet, QStringLiteral("BYPASS"));
    CHECK(rail != nullptr);
    if (!rail) return 1;
    wire.clear();
    rail->click();
    CHECK(wire.size() == 2 && wire.value(0) == QStringLiteral("operate=0")
          && wire.value(1) == QStringLiteral("bypass=0"));
    if (wire.value(0) != QStringLiteral("operate=0")) {
        std::fprintf(stderr, "  wire: %s\n", qPrintable(wire.join(QStringLiteral(", "))));
    }

    // ── Direct-only TGXL: one press, one refusal ───────────────────────────
    // A tuner reached by manual IP alone (no radio relays operate/bypass).
    // STBY, BYP and the rail cycle each need both verbs for one click; they
    // used to call the two setters and log two refusals for one action.
    {
        TunerModel direct;
        TgxlConnection link;
        direct.setDirectConnection(&link);
        CHECK(QMetaObject::invokeMethod(&link, "connected", Qt::DirectConnection));
        int refusals = 0;
        int sent = 0;
        QObject::connect(&direct, &TunerModel::relayedCommandRefused, &direct,
                         [&refusals](const QString&) { ++refusals; });
        QObject::connect(&direct, &TunerModel::operateRequested, &direct,
                         [&sent](bool) { ++sent; });
        QObject::connect(&direct, &TunerModel::bypassRequested, &direct,
                         [&sent](bool) { ++sent; });

        TunerApplet directApplet;
        directApplet.setTunerModel(&direct);
        directApplet.setFloating(true);
        directApplet.resize(420, 360);
        directApplet.show();
        settle();

        for (const char* caption : {"STBY", "BYP"}) {
            QPushButton* key = keyReading(&directApplet, QString::fromLatin1(caption));
            CHECK(key != nullptr);
            if (!key) continue;
            refusals = 0;
            key->click();
            CHECK(refusals == 1);
            if (refusals != 1)
                std::fprintf(stderr, "  %s: %d refusals\n", caption, refusals);
        }

        directApplet.setFloating(false);
        settle();
        QPushButton* railKey = nullptr;
        for (const char* caption : {"STANDBY", "OPERATE", "BYPASS"}) {
            if (!railKey) railKey = keyReading(&directApplet, QString::fromLatin1(caption));
        }
        CHECK(railKey != nullptr);
        if (railKey) {
            refusals = 0;
            railKey->click();
            CHECK(refusals == 1);
        }
        CHECK(sent == 0);   // nothing relayed on any of them
    }

    // ── Direct non-Flex (CAT/CI-V) port display & opt-in tune carrier ────
    {
        TgxlConnection directLink;
        PeripheralConnectionTestAccess::injectTransport(directLink);
        TunerModel directModel;
        directModel.setDirectConnection(&directLink);
        directLink.connectToTgxl(QStringLiteral("192.0.2.2"), 9010);
        PeripheralConnectionTestAccess::finishHandshake(directLink);

        TunerApplet directApplet;
        directApplet.setTunerModel(&directModel);
        directApplet.setFloating(true);
        directApplet.resize(420, 360);
        directApplet.show();
        settle();

        // Feed a direct status frame with CAT/CI-V tracking (modeA=2, 40m),
        // band-specific bypass (bypassA=1, global bypass=0), and a stale Flex
        // nickname in flexA. Port A must show CAT, 7.185.500, 40m, and BYP
        // without leaking the stale Flex name; Port B stays N/A.
        PeripheralConnectionTestAccess::receive(directLink,
            "S10|status fwd=21.42 peak=21.42 max=0.00 swr=-60.0000 "
            "pttA=0 bandA=4 modeA=2 flexA=FLEX-8600 freqA=7185.500 "
            "bypassA=1 bypassRxA=0 antA=0 "
            "pttB=0 bandB=0 modeB=0 flexB=FLEX-8600 freqB=0.000 "
            "bypassB=0 bypassRxB=0 antB=0 "
            "state=1 active=1 tuning=0 bypass=0 ag=0 "
            "relayC1=0 relayL=0 relayC2=0\n");
        settle();

        const auto directRows = directApplet.findChildren<AccessoryPortRow*>();
        CHECK(directRows.size() == 2);
        if (directRows.size() == 2) {
            CHECK(rowShowsVisible(directRows.at(0), QStringLiteral("CAT")));
            CHECK(rowShowsVisible(directRows.at(0), QStringLiteral("7.185.500")));
            CHECK(rowShowsVisible(directRows.at(0), QStringLiteral("40m")));
            CHECK(rowShowsVisible(directRows.at(0), QStringLiteral("BYP")));
            CHECK(!rowShowsVisible(directRows.at(0), QStringLiteral("FLEX-8600")));
            CHECK(!rowShowsVisible(directRows.at(1), QStringLiteral("FLEX-8600")));
            CHECK(rowShowsVisible(directRows.at(1), QStringLiteral("N/A")));
        }

        // Clearing per-band bypass returns Port A to OPR.
        PeripheralConnectionTestAccess::receive(directLink,
            "S11|status fwd=21.42 peak=21.42 max=0.00 swr=-60.0000 "
            "pttA=0 bandA=2 modeA=2 flexA= freqA=3667.700 "
            "bypassA=0 bypassRxA=0 antA=0 "
            "pttB=0 bandB=0 modeB=0 flexB= freqB=0.000 "
            "bypassB=0 bypassRxB=0 antB=0 "
            "state=1 active=1 tuning=0 bypass=0 ag=0 "
            "relayC1=0 relayL=0 relayC2=0\n");
        settle();
        if (directRows.size() == 2) {
            CHECK(rowShowsVisible(directRows.at(0), QStringLiteral("OPR")));
            CHECK(!rowShowsVisible(directRows.at(0), QStringLiteral("BYP")));
        }

        // Operator STOP shows a neutral "Tune stopped" notice and absorbs the
        // expected post-unkey LOW RF POWER alert from TGXL.
        directApplet.notifyCarrierTuneCanceled();
        PeripheralConnectionTestAccess::receive(directLink, "M|LOW RF POWER\n");
        settle();
        QLabel* alertLabel = nullptr;
        for (QLabel* lbl : directApplet.findChildren<QLabel*>()) {
            if (lbl->accessibleName() == QLatin1String("Tuner alert")) {
                alertLabel = lbl;
                break;
            }
        }
        CHECK(alertLabel != nullptr);
        if (alertLabel) {
            CHECK(alertLabel->isVisible());
            CHECK(alertLabel->text() == QLatin1String("Tune stopped"));
        }

        // Consecutive identical M|Tuned notices (without an intervening M| clear)
        // must re-display after a second carrier tune blanks the overlay.
        PeripheralConnectionTestAccess::receive(directLink, "M|Tuned SWR: 1.12:1\n");
        settle();
        if (alertLabel) {
            CHECK(alertLabel->isVisible());
            CHECK(alertLabel->text() == QLatin1String("Tuned SWR: 1.12:1"));
        }
        directApplet.setCarrierTuneActive(true);
        settle();
        if (alertLabel) {
            CHECK(!alertLabel->isVisible());
        }
        PeripheralConnectionTestAccess::receive(directLink, "M|Tuned SWR: 1.12:1\n");
        directApplet.setCarrierTuneActive(false);
        settle();
        if (alertLabel) {
            CHECK(alertLabel->isVisible());
            CHECK(alertLabel->text() == QLatin1String("Tuned SWR: 1.12:1"));
        }

        // Opt-in tune carrier defaults to off (zero impact on existing users).
        QAction* carrierAction = directApplet.findChild<QAction*>(QStringLiteral("tunerSupplyTuneCarrier"));
        CHECK(carrierAction != nullptr);
        if (carrierAction) {
            CHECK(!carrierAction->isChecked());
            CHECK(carrierAction->isEnabled());
            CHECK(!directApplet.supplyTuneCarrier());
            CHECK(!directApplet.usesCarrierTune());

            int carrierStarts = 0;
            int carrierCancels = 0;
            QObject::connect(&directApplet, &TunerApplet::carrierTuneRequested,
                             &directApplet, [&carrierStarts]() { ++carrierStarts; });
            QObject::connect(&directApplet, &TunerApplet::carrierTuneCancelRequested,
                             &directApplet, [&carrierCancels]() { ++carrierCancels; });

            // With opt-in OFF, clicking TUNE does not request a radio carrier.
            QPushButton* tuneBtn = keyReading(&directApplet, QStringLiteral("TUNE"));
            CHECK(tuneBtn != nullptr);
            if (tuneBtn) {
                tuneBtn->click();
                CHECK(carrierStarts == 0);
            }

            // Enabling opt-in routes direct-only TUNE clicks through carrierTuneRequested.
            carrierAction->trigger();
            CHECK(carrierAction->isChecked());
            CHECK(directApplet.supplyTuneCarrier());
            CHECK(directApplet.usesCarrierTune());
            if (tuneBtn) {
                tuneBtn->click();
                CHECK(carrierStarts == 1);
            }

            // While the carrier controller is active, TUNE reads STOP and cancels.
            directApplet.setCarrierTuneActive(true);
            CHECK(keyReading(&directApplet, QStringLiteral("STOP")) != nullptr);
            if (QPushButton* stopBtn = keyReading(&directApplet, QStringLiteral("STOP"))) {
                stopBtn->click();
                CHECK(carrierCancels == 1);
            }
            directApplet.setCarrierTuneActive(false);
            CHECK(keyReading(&directApplet, QStringLiteral("TUNE")) != nullptr);

            // When a FlexRadio relay handle is present, the option is disabled
            // with an explicit reason and never activates carrier tune.
            directModel.setHandle(QStringLiteral("0x2000"));
            settle();
            CHECK(!carrierAction->isEnabled());
            CHECK(!carrierAction->statusTip().isEmpty());
            CHECK(!directApplet.usesCarrierTune());
        }

        // A per-band BYP shown from the direct link does not outlive it: with
        // a radio relay still present, losing the direct link returns the
        // strip to OPR.
        directModel.setHandle(QStringLiteral("0x2000"));
        PeripheralConnectionTestAccess::receive(directLink,
            "S12|status fwd=21.42 peak=21.42 max=0.00 swr=-60.0000 "
            "pttA=0 bandA=4 modeA=2 flexA= freqA=7185.500 "
            "bypassA=1 bypassRxA=0 antA=0 "
            "pttB=0 bandB=0 modeB=0 flexB= freqB=0.000 "
            "bypassB=0 bypassRxB=0 antB=0 "
            "state=1 active=1 tuning=0 bypass=0 ag=0 "
            "relayC1=0 relayL=0 relayC2=0\n");
        settle();
        if (directRows.size() == 2) {
            CHECK(rowShowsVisible(directRows.at(0), QStringLiteral("BYP")));
        }
        PeripheralConnectionTestAccess::close(directLink);
        settle();
        if (directRows.size() == 2) {
            CHECK(!rowShowsVisible(directRows.at(0), QStringLiteral("BYP")));
            CHECK(rowShowsVisible(directRows.at(0), QStringLiteral("OPR")));
        }
    }

    if (g_failures == 0) {
        std::printf("tgxl_applet_ports_test: all checks passed\n");
        return 0;
    }
    std::printf("tgxl_applet_ports_test: %d failure(s)\n", g_failures);
    return 1;
}
