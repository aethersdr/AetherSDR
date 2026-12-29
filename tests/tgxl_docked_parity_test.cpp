// Docked/expanded parity for the TGXL applet.
//
// The panel work in this area was all done against the expanded presentation,
// which makes it easy for a behaviour to end up gated on m_floating by
// accident. The split is meant to be presentation only: the rail tile shows
// fewer things, but everything it does show behaves the same way.
//
// So this pins the docked side of the behaviours that are NOT presentation —
// the ones a reader of TunerApplet.cpp would have to check `f` for to be sure
// about. What the rail deliberately omits (the port strips, the relay dials,
// the discrete STBY/BYP keys, content scaling) is not asserted here; those are
// the UI surface and are expected to differ.

#include "gui/AccessoryPanelWidgets.h"
#include "gui/HGauge.h"
#include "core/ThemeManager.h"
#include "gui/containers/ContainerTitleBar.h"
#include "gui/TunerApplet.h"
#include "models/TunerModel.h"
#include "models/MeterModel.h"
#include "core/TgxlConnection.h"
#include "core/backends/TunerDelta.h"

#include <QAccessible>
#include <QApplication>
#include <QDeadlineTimer>
#include <QLabel>
#include <QMetaObject>
#include <QFontMetrics>
#include <QImage>
#include <QPushButton>
#include <QScopeGuard>
#include <QTranslator>
#include <QVBoxLayout>

#include <cstdio>
#include <functional>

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
    static void close(TgxlConnection& connection) { connection.onDisconnected(); }
};
}

using namespace AetherSDR;

namespace {

int g_failures = 0;

#define CHECK(cond) do { if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

void settle(int ms = 120)
{
    QDeadlineTimer deadline(ms);
    while (!deadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
}

// Spins until done() or the deadline, returning done()'s last answer.
bool spin(std::function<bool()> done, int timeoutMs = 3000)
{
    QDeadlineTimer deadline(timeoutMs);
    while (!done() && !deadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    return done();
}

// The alert banner, found the way a screen reader would.
QLabel* alertOverlay(QWidget* applet)
{
    for (auto* label : applet->findChildren<QLabel*>()) {
        if (!label->accessibleName().isEmpty()
            && label->accessibleName().contains(QStringLiteral("alert"), Qt::CaseInsensitive)) {
            return label;
        }
    }
    return nullptr;
}

bool aVisibleKeyReads(QWidget* applet, const QString& caption)
{
    for (auto* btn : applet->findChildren<QPushButton*>()) {
        if (btn->isVisible() && btn->text() == caption) return true;
    }
    return false;
}

using Politeness = QAccessible::AnnouncementPoliteness;
struct Announcement {
    QObject* target;
    QString text;
    Politeness politeness;
};
QList<Announcement> announcements;

void recordAnnouncement(QAccessibleEvent* event)
{
    if (event->type() == QAccessible::Announcement) {
        const auto* notice = static_cast<const QAccessibleAnnouncementEvent*>(event);
        announcements.append({notice->object(), notice->message(), notice->politeness()});
    }
}

void attachMeter(MeterModel& meter, TunerApplet& applet)
{
    meter.setTgxlHandle(0x2000);
    MeterDef def;
    def.source = "AMP";
    def.sourceIndex = 0x2000;
    def.index = 17;
    def.name = "FWD";
    def.unit = "dBm";
    meter.defineMeter(def);
    def.index = 18;
    def.name = "RL";
    def.unit = "dB";
    meter.defineMeter(def);
    applet.setMeterModel(&meter);
    QObject::connect(&meter, &MeterModel::tgxlMetersChanged, &applet, &TunerApplet::setRadioMeters);
}

void poweredSample(MeterModel& meter)
{
    settle(5);
    meter.updateValues({17, 18}, {47 * 128, 20 * 128});
}

class RelayTranslator final : public QTranslator {
public:
    bool isEmpty() const override { return false; }
    QString translate(const char*, const char* source, const char*, int) const override
    {
        if (QLatin1String(source) == QLatin1String("Measured SWR: %1:1")) {
            return QStringLiteral("ROS mesuré : %1:1");
        }
        return {};
    }
};

void testTunerAnnouncements()
{
    const bool wasActive = QAccessible::isActive();
    const auto oldHandler = QAccessible::installUpdateHandler(recordAnnouncement);
    const auto restore = qScopeGuard([=]() {
        QAccessible::installUpdateHandler(oldHandler);
        QAccessible::setActive(wasActive);
        announcements.clear();
    });
    QAccessible::setActive(true);
    announcements.clear();

    QWidget window;
    QVBoxLayout layout(&window);
    QPushButton other(QStringLiteral("Other control"), &window);
    TgxlConnection connection;
    TunerModel model;
    MeterModel meter;
    PeripheralConnectionTestAccess::injectTransport(connection);
    TunerDelta initial;
    initial.handle = QStringLiteral("0x2000");
    initial.operate = false;
    initial.bypass = false;
    model.applyChanges(initial);
    model.setDirectConnection(&connection);
    TunerApplet applet(&window);
    attachMeter(meter, applet);
    applet.setTunerModel(&model);
    layout.addWidget(&other);
    layout.addWidget(&applet);
    applet.hide();
    window.show();
    other.setFocus();
    settle(170);
    CHECK(announcements.isEmpty());
    CHECK(!applet.isVisible() && other.hasFocus());

    const auto checkLatest = [&](qsizetype count, const QString& message, Politeness politeness) {
        CHECK(announcements.size() == count);
        if (!announcements.isEmpty()) {
            CHECK(announcements.constLast().target == &window);
            CHECK(announcements.constLast().text == message);
            CHECK(announcements.constLast().politeness == politeness);
        }
    };

    TunerDelta mode;
    mode.operate = true;
    model.applyChanges(mode);
    settle(170);
    checkLatest(1, QStringLiteral("Tuner operating"), Politeness::Polite);
    mode.bypass = true;
    model.applyChanges(mode);
    settle(170);
    checkLatest(2, QStringLiteral("Tuner bypass"), Politeness::Polite);
    mode.operate = false;
    model.applyChanges(mode);
    model.applyChanges(mode);
    settle(170);
    checkLatest(3, QStringLiteral("Tuner standby"), Politeness::Polite);

    const auto deviceMessage = [&](const QString& line) {
        CHECK(QMetaObject::invokeMethod(&connection, "processLine", Qt::DirectConnection,
                                        Q_ARG(QString, line)));
    };
    deviceMessage(QStringLiteral("M|SWR PROTECTION"));
    checkLatest(4, QStringLiteral("SWR PROTECTION"), Politeness::Assertive);
    deviceMessage(QStringLiteral("M|SWR PROTECTION"));
    deviceMessage(QStringLiteral("M|"));
    if (const QLabel* overlay = alertOverlay(&applet)) {
        CHECK(overlay->accessibleDescription().isEmpty());
    } else {
        CHECK(false);
    }
    deviceMessage(QStringLiteral("M|SWR PROTECTION"));
    CHECK(announcements.size() == 4);
    deviceMessage(QStringLiteral("M|Tuned SWR: 1.14:1"));
    checkLatest(5, QStringLiteral("Tuned SWR: 1.14:1"), Politeness::Polite);
    deviceMessage(QStringLiteral("M|"));
    CHECK(announcements.size() == 5);
    settle(1100);
    deviceMessage(QStringLiteral("M|SWR PROTECTION"));
    checkLatest(6, QStringLiteral("SWR PROTECTION"), Politeness::Assertive);
    deviceMessage(QStringLiteral("M|"));

    mode.bypass = false;
    model.applyChanges(mode);
    settle(170);
    model.setOperateAndBypass(true, true, true);
    settle(170);
    checkLatest(7, QStringLiteral("Tuner bypass"), Politeness::Polite);

    const auto tune = [&](bool active) {
        TunerDelta delta;
        delta.tuning = active;
        model.applyChanges(delta);
        if (active) {
            poweredSample(meter);
        }
    };
    tune(true);
    bool stopped = false;
    for (auto* key : applet.findChildren<QPushButton*>()) {
        if (key->text() == QStringLiteral("STOP")) {
            CHECK(key->accessibleName() == QStringLiteral("Tuner auto-tune"));
            key->click();
            stopped = true;
            break;
        }
    }
    CHECK(stopped);
    tune(false);
    settle(650);
    CHECK(announcements.size() == 7);
    tune(true);
    model.setHandle({});
    settle(650);
    CHECK(announcements.size() == 7);

    connection.connectToTgxl(QStringLiteral("192.0.2.2"), 9010);
    PeripheralConnectionTestAccess::finishHandshake(connection);
    settle(170);
    deviceMessage(QStringLiteral("S0|state state=1 bypass=0 tuning=1"));
    settle(170);
    CHECK(announcements.size() == 7);
    PeripheralConnectionTestAccess::close(connection);
    // A separate link-loss notice is allowed. No delayed tune result may follow.
    const auto atClose = announcements.size();
    settle(650);
    CHECK(announcements.size() == atClose);

    RelayTranslator translator;
    CHECK(QCoreApplication::installTranslator(&translator));
    model.applyChanges(initial);
    settle(170);
    announcements.clear();
    tune(true);
    tune(false);
    settle(650);
    checkLatest(1, QStringLiteral("ROS mesuré : 1.22:1"), Politeness::Polite);
    announcements.clear();
    TunerDelta edge;
    edge.tuning = true;
    model.applyChanges(edge);
    settle(5);
    meter.updateValues({17}, {47 * 128});
    edge.tuning = false;
    model.applyChanges(edge);
    settle(650);
    CHECK(announcements.isEmpty());
    tune(true);
    settle(1550);
    tune(false);
    settle(650);
    CHECK(announcements.isEmpty());
    QCoreApplication::removeTranslator(&translator);
}

}  // namespace

int main(int argc, char** argv)
{
    qputenv("AETHER_AUTOMATION", "1");  // HGauge publishes its range for assertions.
    QApplication app(argc, argv);

    testTunerAnnouncements();

    TunerModel model;
    MeterModel meter;
    model.setHandle(QStringLiteral("0x2000"));

    TunerApplet applet;                 // starts docked — the rail's default
    attachMeter(meter, applet);
    applet.setTunerModel(&model);
    applet.resize(300, 150);
    applet.show();
    settle();

    CHECK(!applet.isFloating());

    // The indicator follows the direct connection's authenticated state,
    // while the radio relay can keep the rest of the tuner panel live.
    ContainerStatusLight light;
    applet.setStatusLight(&light);
    light.setBlinkEnabled(false);
    light.show();
    {
        const auto shows = [&light](const char* state) {
            return light.grab().toImage().pixelColor(light.rect().center())
                == ThemeManager::instance().color(&light, QStringLiteral("color.titlebar.applet.link.") + QLatin1String(state));
        };
        CHECK(shows("offline"));
        applet.setRadioConnected(true);
        CHECK(shows("relayed"));
        model.setHandle(QString());
        CHECK(shows("offline"));
        model.setHandle(QStringLiteral("0x2000"));
        CHECK(shows("relayed"));
        applet.setDirectFailureReason(QStringLiteral("Authorization code rejected"));
        CHECK(light.accessibleDescription().contains(QStringLiteral("Authorization code rejected")));
        CHECK(light.toolTip().contains(QStringLiteral("Authorization code rejected")));
        TgxlConnection direct;
        model.setDirectConnection(&direct);
        CHECK(QMetaObject::invokeMethod(&direct, "processLine", Qt::DirectConnection,
                                        Q_ARG(QString, QStringLiteral("V1.2.17"))));
        CHECK(shows("direct"));
        CHECK(!light.toolTip().contains(QStringLiteral("Authorization code rejected")));
        CHECK(light.accessibleName().contains(QStringLiteral("DIRECT")));
        CHECK(QMetaObject::invokeMethod(&direct, "onDisconnected", Qt::DirectConnection));
        CHECK(shows("relayed"));
        CHECK(light.accessibleName().contains(QStringLiteral("RADIO")));
        applet.setRadioConnected(false);
        CHECK(shows("offline"));
        CHECK(light.accessibleName().contains(QStringLiteral("OFFLINE")));
        model.setDirectConnection(nullptr);
    }

    // ── The TUNE key becomes STOP while tuning ────────────────────────────
    // The caption and the action are driven by one flag, so a rail key that
    // still said TUNE would also still start a tune — on a tuner already
    // tuning, with the transmitter keyed.
    CHECK(aVisibleKeyReads(&applet, QStringLiteral("TUNE")));
    {
        TunerDelta d; d.tuning = true;
        model.applyChanges(d);
        settle();
    }
    CHECK(aVisibleKeyReads(&applet, QStringLiteral("STOP")));
    CHECK(!aVisibleKeyReads(&applet, QStringLiteral("TUNE")));
    {
        TunerDelta d; d.tuning = false;
        model.applyChanges(d);
        settle();
    }
    CHECK(aVisibleKeyReads(&applet, QStringLiteral("TUNE")));

    // No meter sample arrived for this tune, so even the delayed notice stays quiet.
    QLabel* overlay = alertOverlay(&applet);
    CHECK(overlay != nullptr);
    if (!overlay) {
        return 1;
    }
    settle(650);
    CHECK(!overlay->isVisible());

    // ── Every state word fits the rail's button, at every rail width ─────
    //
    // The rail's captions are the tuner's own state words and the rail's width
    // belongs to the applet panel, not to this applet — so the caption is
    // shrunk to fit the button it actually gets rather than sized for the rail
    // widths that happen to be tested. "OPERATE" was drawn as "OPERATI" on a
    // narrower rail than the one it was checked against.
    //
    // Measured bold, because bold is what the style sheet draws: the widget's
    // own font is not, and measuring that reports a caption several pixels
    // narrower than the one on screen.
    {
        const char* words[] = {"OPERATE", "BYPASS", "STANDBY"};
        const bool operateFlag[] = {true, true, false};
        const bool bypassFlag[] = {false, true, false};

        for (int railWidth : {150, 180, 240, 300}) {
            applet.resize(railWidth, 150);
            settle();
            for (int i = 0; i < 3; ++i) {
                TunerDelta d;
                d.operate = operateFlag[i];
                d.bypass = bypassFlag[i];
                model.applyChanges(d);
                settle();

                bool found = false;
                for (auto* btn : applet.findChildren<QPushButton*>()) {
                    if (!btn->isVisible() || btn->text() != QLatin1String(words[i])) continue;
                    found = true;

                    // Measured off the size in the style sheet, not off
                    // btn->font(): the fitted size is applied through the
                    // sheet because a sheet's font-size beats setFont, so the
                    // widget's font no longer reports what is drawn. Reading
                    // it here would test the wrong number and pass while the
                    // caption clipped.
                    const QString sheet = btn->styleSheet();
                    const int at = sheet.indexOf(QStringLiteral("font-size:"));
                    CHECK(at >= 0);
                    if (at < 0) continue;
                    const int pixels = sheet.mid(at + 10).trimmed()
                                            .split(QLatin1Char('p')).first().toInt();
                    CHECK(pixels > 0);

                    // WHAT THIS GUARDS, AND WHY IT IS NOT "THE CAPTION FITS".
                    //
                    // The regression was "OPERATE" drawn as "OPERATI":
                    // fittedRailFontPx() left a size on the button that was too
                    // large for it. What catches that is the FIT half below,
                    // qualified by the clamp. MAXIMALITY catches the opposite
                    // defect — a caption shrunk further than it needed to be —
                    // which the old assertion could not see at all. Both
                    // re-evaluate the fitter's own predicate rather than an
                    // absolute width, so they hold whatever fonts the machine
                    // has.
                    //
                    // Asserting the caption fits OUTRIGHT does not hold
                    // everywhere, and asserting it turned main's full suite red
                    // on every run from #5676 until this. fittedRailFontPx()
                    // searches [kRailCaptionMinPx, kRailCaptionMaxPx] and
                    // CLAMPS to the minimum when nothing in range fits —
                    // deliberately, because a caption shrunk past 7px is not
                    // readable. With the project's fonts present the floor is
                    // never reached; in a container falling back to whatever is
                    // installed it is, and the button then legitimately
                    // overflows. CI reported exactly that, one line above the
                    // failure: "ThemeManager: Default Dark also failed to load
                    // — UI will render with compiled-in defaults". That is a
                    // rendering-environment fact, not a defect in the fitter,
                    // and a test that cannot tell them apart reports the wrong
                    // one.
                    //
                    // Mirrors of TunerApplet.cpp's own constants — they live
                    // in an anonymous namespace there, so there is nothing to
                    // include. The padding is the fitter's, not a looser
                    // number, so "fits" here and "fits" there are the same
                    // predicate. Drift is only loud in one direction: if
                    // kRailCaptionPadding DECREASES without a matching edit
                    // here, this copy is tighter than the fitter and the checks
                    // below fail. An INCREASE goes the quiet way — this copy
                    // becomes looser, and drift is then caught only if some
                    // caption happens to land in the gap.
                    constexpr int kFitMinPx = 7;     // kRailCaptionMinPx
                    constexpr int kFitMaxPx = 10;    // kRailCaptionMaxPx
                    constexpr int kFitPadding = 8;   // kRailCaptionPadding
                    CHECK(pixels >= kFitMinPx && pixels <= kFitMaxPx);

                    QFont drawn = btn->font();
                    drawn.setBold(true);      // the sheet draws these bold
                    drawn.setPixelSize(pixels);
                    const int available = btn->width() - kFitPadding;
                    const bool fits =
                        QFontMetrics(drawn).horizontalAdvance(btn->text())
                        <= available;

                    // Both checks re-derive the fitter's own arithmetic on the
                    // same button at the same width, so what they pin is its
                    // CONTRACT, not the rendered pixels. They catch a sheet
                    // that disagrees with fittedRailFontPx() and a fitter that
                    // stops honouring its own search; they are not an
                    // independent "nothing clips on screen" check. That check
                    // is exactly what is unavailable in a container without the
                    // project's fonts — which is what made the outright-fit
                    // assertion red.
                    //
                    // Either it fits, or the fitter exhausted its range and
                    // clamped. Never a size it could still have shrunk.
                    CHECK(fits || pixels == kFitMinPx);

                    // MAXIMALITY, which catches the opposite defect: the
                    // fitter shrinking the caption further than it needed to.
                    // (The clipping regression this test exists for — a caption
                    // too LARGE for its button — is caught above, by `fits`.)
                    // One size larger must NOT fit, or the fitter stopped
                    // short.
                    if (pixels < kFitMaxPx) {
                        QFont bigger = drawn;
                        bigger.setPixelSize(pixels + 1);
                        CHECK(QFontMetrics(bigger).horizontalAdvance(btn->text())
                              > available);
                    }
                }
                CHECK(found);   // the full word, not an abbreviation
            }
        }
        applet.resize(300, 150);
        TunerDelta d; d.operate = true; d.bypass = false;
        model.applyChanges(d);
        settle();
    }

    // ── Tuner alerts reach the rail, full width ───────────────────────────
    CHECK(!overlay->isVisible());

    emit model.alertChanged(QStringLiteral("LOW RF POWER"));
    settle();
    CHECK(overlay->isVisible());
    CHECK(overlay->text() == QLatin1String("LOW RF POWER"));
    // A banner, not a strip: it covers the tile rather than taking a row of
    // it, so a failed tune cannot be missed on a rail full of applets.
    CHECK(overlay->geometry() == applet.rect());
    const QString failureStyle = overlay->styleSheet();

    // The tuner clears it on its own schedule; nothing here second-guesses
    // that with a local timer.
    emit model.alertChanged(QString());
    settle();
    CHECK(!overlay->isVisible());

    // ── And the completion notice, in a different colour ──────────────────
    emit model.alertChanged(QStringLiteral("Tuned SWR: 1.14:1"));
    settle();
    CHECK(overlay->isVisible());
    CHECK(overlay->text() == QLatin1String("Tuned SWR: 1.14:1"));
    CHECK(overlay->geometry() == applet.rect());
    // Success must not be painted in the failure colour. The two are told
    // apart by the text, so this is the assertion that catches the rule being
    // inverted or the styling being applied before the text is classified.
    CHECK(overlay->styleSheet() != failureStyle);

    emit model.alertChanged(QString());
    settle();
    CHECK(!overlay->isVisible());

    // ── Device text is never markup ──────────────────────────────────────
    //
    // The banner shows the body of an M| frame verbatim. Under QLabel's
    // AutoText a tuner sending something markup-shaped would have it rendered
    // as rich text — and a remote <img> would be fetched. The frame is device
    // input, so it is displayed literally (Principle VII).
    {
        CHECK(overlay->textFormat() == Qt::PlainText);
        const QString hostile =
            QStringLiteral("<img src=http://example.invalid/x.png> LOW RF POWER");
        emit model.alertChanged(hostile);
        settle();
        CHECK(overlay->isVisible());
        // Held as given, not parsed into an element.
        CHECK(overlay->text() == hostile);
        CHECK(overlay->textFormat() == Qt::PlainText);
        emit model.alertChanged(QString());
        settle();
        CHECK(!overlay->isVisible());
    }

    // The relay has no verdict. Only a fresh reading from this tune is shown.
    {
        {
            TunerDelta d; d.tuning = true;
            model.applyChanges(d);
            settle();
        }
        poweredSample(meter);
        // Nothing yet — the tune is still running.
        CHECK(!overlay->isVisible());
        {
            TunerDelta d; d.tuning = false;
            model.applyChanges(d);
        }
        // The notice waits for the settled SWR rather than reading the meters
        // at the instant the tune ended.
        CHECK(spin([&] { return overlay->isVisible(); }, 3000));
        CHECK(overlay->text().startsWith(QLatin1String("Measured SWR:")));
        CHECK(overlay->text().contains(QLatin1String("1.22")));
        CHECK(overlay->geometry() == applet.rect());

        // And it takes itself down: there is no device clear on this path.
        CHECK(spin([&] { return !overlay->isVisible(); }, 5000));
    }

    // ── Which meter source drives the gauge ──────────────────────────
    //
    // The tuner reports forward power twice: relayed by the radio, and on its
    // own port-9010 status. Only one can drive the gauge.
    //
    // The direct path must win. It polls at 60 Hz while keyed and carries the
    // device's `peak` field; the relay has neither, and fires only when its
    // value changes. The arbitration used to run the other way -- correct
    // when both sources were ~1 Hz, wrong once the direct one got fast,
    // because one relayed sample suppressed the direct path for 1500 ms and
    // the gauge ran at the relay's rate on any station whose radio relays
    // TGXL meters.
    {
        TunerApplet applet;
        // HGauge has no Q_OBJECT, so findChildren<HGauge*> will not compile
        // and qobject_cast cannot see it either.
        HGauge* gauge = nullptr;
        for (auto* w : applet.findChildren<QWidget*>()) {
            if (auto* g = dynamic_cast<HGauge*>(w);
                g && g->accessibleName() == QLatin1String("Forward power")) {
                gauge = g;
            }
        }
        CHECK(gauge != nullptr);
        if (gauge) {
            // A direct sample, then a relayed one on its heels. This is the
            // case that was broken: the relay overwrote it.
            applet.setDeviceMeters(100.0f, 1.2f, 100.0f);
            CHECK(qFuzzyCompare(gauge->value(), 100.0f));
            applet.setRadioMeters(10.0f, 1.2f);
            CHECK(qFuzzyCompare(gauge->value(), 100.0f));

            // Direct keeps winning for as long as it keeps arriving.
            applet.setDeviceMeters(120.0f, 1.2f, 120.0f);
            applet.setRadioMeters(10.0f, 1.2f);
            CHECK(qFuzzyCompare(gauge->value(), 120.0f));
        }
    }
    {
        // A station with no direct connection, or one that drops mid-session,
        // still needs a meter: direct winning must not mean the relay is dead.
        TunerApplet applet;
        // HGauge has no Q_OBJECT, so findChildren<HGauge*> will not compile
        // and qobject_cast cannot see it either.
        HGauge* gauge = nullptr;
        for (auto* w : applet.findChildren<QWidget*>()) {
            if (auto* g = dynamic_cast<HGauge*>(w);
                g && g->accessibleName() == QLatin1String("Forward power")) {
                gauge = g;
            }
        }
        CHECK(gauge != nullptr);
        if (gauge) {
            // Nothing direct has ever arrived: the relay drives it.
            applet.setRadioMeters(42.0f, 1.5f);
            CHECK(qFuzzyCompare(gauge->value(), 42.0f));

            // And again once a direct sample ages past the freshness window.
            applet.setDeviceMeters(100.0f, 1.2f, 100.0f);
            CHECK(qFuzzyCompare(gauge->value(), 100.0f));
            settle(AetherSDR::kRelayMeterFreshnessMs + 150);
            applet.setRadioMeters(42.0f, 1.5f);
            CHECK(qFuzzyCompare(gauge->value(), 42.0f));
            CHECK(gauge->peakValue() < 90.0f); // stale device peak was retired
        }
    }

    // ── Peak marker: SmartMTR's external-peak mode, not a local hold ─
    //
    // The TGXL reports its own `peak` (a rolling window computed in the
    // device), so the gauge runs MeterExtremes in external-peak mode: the
    // marker tracks the reported peak at the fast peak slew instead of
    // rebuilding a window from the samples we happen to have polled. The
    // contract is therefore "the marker IS the device's peak", with no local
    // hold timer anywhere in the path -- when the device retires its peak,
    // so does the marker, on the very next report.
    {
        TunerApplet applet;
        HGauge* gauge = nullptr;
        for (auto* w : applet.findChildren<QWidget*>()) {
            if (auto* g = dynamic_cast<HGauge*>(w);
                g && g->accessibleName() == QLatin1String("Forward power")) gauge = g;
        }
        CHECK(gauge != nullptr);
        if (gauge) {
            // Instantaneous 10 W, device peak 100 W: the marker follows the
            // PEAK, and stands off above the needle rather than collapsing
            // onto the sample. This is the whole point of reading `peak` --
            // the bug that started this was the bar tracking `fwd` alone.
            applet.setDeviceMeters(10.0f, 1.2f, 100.0f);
            CHECK(spin([&] { return gauge->peakValue() > 90.0f; }, 3000));
            CHECK(gauge->peakHeld());
            CHECK(gauge->peakValue() > gauge->value());
            // And it never overshoots what the device actually reported.
            CHECK(gauge->peakValue() <= 100.5f);

            // No local hold phase: the device retires its peak and the marker
            // follows it straight down, with no timer left to expire here.
            applet.setDeviceMeters(10.0f, 1.2f, 10.0f);
            CHECK(spin([&] { return gauge->peakValue() < 90.0f; }, 3000));
        }
    }
    {
        // Both presentations draw the idle SWR bar on the same flat track as
        // PWR. A track painted with the SWR scale reads as a pegged bar.
        TunerApplet applet;
        HGauge* swr = nullptr;
        HGauge* pwr = nullptr;
        for (auto* w : applet.findChildren<QWidget*>()) {
            if (auto* g = dynamic_cast<HGauge*>(w)) {
                if (g->accessibleName() == QLatin1String("SWR")) swr = g;
                if (g->accessibleName() == QLatin1String("Forward power")) pwr = g;
            }
        }
        CHECK(swr != nullptr && pwr != nullptr);
        if (swr && pwr) {
            for (bool floating : {false, true}) {
                applet.setFloating(floating);
                const QImage swrImg = swr->grab().toImage();
                const QImage pwrImg = pwr->grab().toImage();
                // Sample fractions of the laid-out width: QImage::pixel()
                // returns 0 off the image, so a sample past the edge would
                // match on both gauges.
                CHECK(swrImg.size() == pwrImg.size() && swrImg.width() >= 40);
                for (int x : {swrImg.width() / 10, swrImg.width() / 2,
                              swrImg.width() * 9 / 10}) {
                    const QPoint at(x, swrImg.height() - 6);
                    CHECK(swrImg.pixel(at) == pwrImg.pixel(at));
                }
            }
        }
    }

    if (g_failures == 0) {
        std::printf("tgxl_docked_parity_test: all checks passed\n");
        return 0;
    }
    std::printf("tgxl_docked_parity_test: %d failure(s)\n", g_failures);
    return 1;
}
