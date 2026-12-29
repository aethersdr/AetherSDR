// The VFO's DAX list names a channel held by a program on the radio, such as
// the WSPR receiver (#7139), and still offers it. Socket-free: statuses are
// injected into a real RadioModel; no connect, peer or radio.
#include "FlexSliceStatusTestSupport.h"
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/ThemeManager.h"
#include "gui/CenterMarkSlider.h"
#include "gui/TuningIndicatorBar.h"
#include "gui/VfoWidget.h"
#include "models/RadioModel.h"

#include <QAccessible>
#include <QApplication>
#include <QComboBox>
#include <QImage>
#include <QSlider>
#include <QtTest>

using namespace AetherSDR;

class VfoDaxReservedTest : public QObject
{
    Q_OBJECT
private slots:
    void tuningIndicatorDisclosesInput()
    {
        using State = TuningIndicatorModel::State;
        using Status = DecoderAudioModel::RouteStatus;
        VfoWidget vfo;
        TuningIndicatorBar* bar = vfo.tuningIndicatorBar();
        QVERIFY(bar);
        QCOMPARE(bar->sizeHint().width(), 0);

        TuningIndicatorModel::Reading reading;
        reading.state = State::NoSignal;
        reading.routeStatus = Status::SharedRxAudio;
        bar->setReading(reading);
        QVERIFY(bar->sizeHint().width() > 0);
        QVERIFY(bar->toolTip().startsWith(QStringLiteral("no signal. RX: shared audio.")));
        QVERIFY(bar->toolTip().contains(QStringLiteral("mixes every audible slice")));
        QCOMPARE(bar->accessibleDescription(), bar->toolTip());

        reading.routeStatus = Status::DaxTransportUnavailable;
        bar->setReading(reading);
        QVERIFY(bar->toolTip().startsWith(QStringLiteral("no signal. RX: unavailable.")));
        QCOMPARE(bar->accessibleDescription(), bar->toolTip());

        reading.routeStatus = Status::Bound;
        reading.state = State::Off;
        reading.offsetHz = -31;
        bar->setReading(reading);
        QCOMPARE(bar->toolTip(), QStringLiteral("tuned 31 Hz low"));
        reading.offsetHz = 32;
        bar->setReading(reading);
        QCOMPARE(bar->toolTip(), QStringLiteral("tuned 32 Hz high"));
        QCOMPARE(bar->accessibleDescription(), QStringLiteral("tuned 31 Hz low"));
        QTRY_COMPARE(bar->accessibleDescription(), bar->toolTip());

        reading.state = State::Centered;
        bar->setReading(reading);
        QCOMPARE(bar->toolTip(), QStringLiteral("centered"));
        bar->setReading({});
        QCOMPARE(bar->accessibleDescription(), QString());
        QCOMPARE(bar->sizeHint().width(), 0);
    }

    // Beside the duplex badge the bar gives up its width and its text, keeps
    // its reading, and comes back unchanged (#7702).
    void tuningIndicatorSuppressedBesideDuplexBadge()
    {
        using State = TuningIndicatorModel::State;
        VfoWidget vfo;
        TuningIndicatorBar* bar = vfo.tuningIndicatorBar();
        QVERIFY(bar);
        TuningIndicatorModel::Reading reading;
        reading.state = State::Centered;
        bar->setReading(reading);
        const int shownWidth = bar->sizeHint().width();
        QVERIFY(shownWidth > 0);
        QCOMPARE(bar->toolTip(), QStringLiteral("centered"));

        bar->setSuppressed(true);
        QVERIFY(!bar->isShown());
        QCOMPARE(bar->sizeHint().width(), 0);
        QCOMPARE(bar->toolTip(), QString());
        QCOMPARE(bar->accessibleDescription(), QString());
        QAccessibleInterface* accessible = QAccessible::queryAccessibleInterface(bar);
        QVERIFY(accessible);
        QCOMPARE(accessible->text(QAccessible::Value), QString());

        // A reading that arrives while suppressed is kept, not shown.
        reading.state = State::Off;
        reading.offsetHz = 40;
        bar->setReading(reading);
        QCOMPARE(bar->sizeHint().width(), 0);
        QCOMPARE(bar->toolTip(), QString());

        bar->setSuppressed(false);
        QVERIFY(bar->isShown());
        QCOMPARE(bar->sizeHint().width(), shownWidth);
        QCOMPARE(bar->toolTip(), QStringLiteral("tuned 40 Hz high"));
        QCOMPARE(bar->accessibleDescription(), bar->toolTip());
    }

    void tuningIndicatorRttyText()
    {
        using State = TuningIndicatorModel::State;
        VfoWidget vfo;
        TuningIndicatorBar* bar = vfo.tuningIndicatorBar();
        QVERIFY(bar);
        TuningIndicatorModel::Reading reading;
        reading.state = State::NoSignal;
        reading.segmentsPerSide = 3;
        reading.routeStatus = DecoderAudioModel::RouteStatus::Bound;
        bar->setReading(reading);
        const int cwWidth = bar->sizeHint().width();

        reading.rtty = true;
        reading.segmentsPerSide = 1;
        bar->setReading(reading);
        QCOMPARE(bar->sizeHint().width(), cwWidth); // the CW bar's footprint
        QCOMPARE(bar->toolTip(), QStringLiteral("no signal"));

        reading.state = State::Centered;
        reading.offsetHz = 2;
        reading.lower = {State::Centered, -5, 0};
        reading.upper = {State::Centered, 8, 0};
        bar->setReading(reading);
        QCOMPARE(bar->toolTip(), QStringLiteral("centered"));

        reading.state = State::Off;
        reading.offsetHz = 30;
        reading.lower = {State::Off, 25, 1};
        reading.upper = {State::Off, 35, 1};
        bar->setReading(reading);
        QCOMPARE(bar->toolTip(), QStringLiteral("tuned 30 Hz high")); // both blocks in one box: their mean

        reading.offsetHz = -40;
        reading.lower = {State::Off, -35, -1};
        reading.upper = {State::Off, -45, -1};
        bar->setReading(reading);
        QCOMPARE(bar->toolTip(), QStringLiteral("tuned 40 Hz low"));

        reading.offsetHz = 15;
        reading.lower = {State::Off, 30, 1};
        reading.upper = {State::Centered, 0, 0};
        bar->setReading(reading);
        QCOMPARE(bar->toolTip(), QStringLiteral("lower tone tuned 30 Hz high, upper tone centered"));

        reading.offsetHz = 0;
        reading.lower = {State::Off, -30, -1};
        reading.upper = {State::Off, 30, 1};
        bar->setReading(reading);
        QCOMPARE(bar->toolTip(), QStringLiteral("lower tone tuned 30 Hz low, upper tone tuned 30 Hz high"));

        reading.lower = {};
        reading.upper = {State::Centered, 3, 0};
        bar->setReading(reading);
        QCOMPARE(bar->toolTip(), QStringLiteral("lower tone no signal, upper tone centered"));
        QTRY_COMPARE(bar->accessibleDescription(), bar->toolTip());
    }

    void tuningIndicatorRttyDrawing()
    {
        using State = TuningIndicatorModel::State;
        VfoWidget vfo;
        TuningIndicatorBar* bar = vfo.tuningIndicatorBar();
        QVERIFY(bar);
        vfo.show();
        QVERIFY(QTest::qWaitForWindowExposed(&vfo));
        TuningIndicatorModel::Reading reading;
        reading.routeStatus = DecoderAudioModel::RouteStatus::Bound;
        reading.rtty = true;
        reading.segmentsPerSide = 1;
        reading.state = State::Off;
        reading.offsetHz = 19;
        reading.lower = {State::Centered, 3, 0};
        reading.upper = {State::Off, 35, 1};
        bar->setReading(reading);
        QTRY_COMPARE(bar->size(), bar->sizeHint());

        // 7 slots of 5 px with 2 px gaps: slot k's middle column is 23 + 7k, its middle row 9.
        const ThemeManager& theme = ThemeManager::instance();
        const QRgb dim = theme.color(bar, QStringLiteral("color.accent.dim")).rgba();
        const QRgb green = theme.color(bar, QStringLiteral("color.accent.success")).rgba();
        const QRgb amber = theme.color(bar, QStringLiteral("color.accent.warning")).rgba();
        QImage image = bar->grab().toImage();
        const auto slot = [&image](int k) { return image.pixel(23 + 7 * k, 9); };
        QCOMPARE(slot(-3), dim);
        QCOMPARE(slot(-2), green); // the lower tone is centered: green in its middle box, though the bar reads off
        QCOMPARE(slot(-1), dim);
        QVERIFY(slot(0) != dim && slot(0) != green && slot(0) != amber); // the middle slot stays empty
        QCOMPARE(slot(1), dim);
        QCOMPARE(slot(2), dim);
        QCOMPARE(slot(3), amber); // the upper tone, one box high

        // A tone's block moving while the bar's overall state and block stay the same still repaints
        // (CONSTRUCTED readings: the bar draws what it is given).
        struct PaintCounter : QObject {
            int paints = 0;
            bool eventFilter(QObject*, QEvent* event) override
            {
                paints += event->type() == QEvent::Paint ? 1 : 0;
                return false;
            }
        } counter;
        QTest::qWait(100);
        bar->installEventFilter(&counter);
        reading.lower = {State::Off, 30, 1};
        bar->setReading(reading);
        QTRY_VERIFY(counter.paints > 0);
        image = bar->grab().toImage();
        QCOMPARE(slot(-2), dim);
        QCOMPARE(slot(-1), amber);
    }

    void reservedChannelIsNamedAndSelectable()
    {
        RadioModel radio;
        VfoWidget vfo;
        vfo.setRadioModel(&radio);
        auto* dax = vfo.findChild<QComboBox*>(QStringLiteral("vfoDaxChannel"));
        QVERIFY(dax);
        QVERIFY(dax->count() >= 3);
        QCOMPARE(dax->itemText(2), QStringLiteral("2"));

        radio.reserveSlice(3, QStringLiteral("WSPR receiver"));
        applyFlexSliceStatus(radio, 3, {{QStringLiteral("dax"), QStringLiteral("2")}});
        QCOMPARE(dax->itemText(2), QStringLiteral("2 (WSPR receiver)"));
        QCOMPARE(dax->itemText(1), QStringLiteral("1"));
        const QModelIndex held = dax->model()->index(2, 0);
        QVERIFY(dax->model()->flags(held).testFlag(Qt::ItemIsEnabled));
        QVERIFY(dax->model()->flags(held).testFlag(Qt::ItemIsSelectable));

        // The program moves to another channel, then the radio removes its slice.
        applyFlexSliceStatus(radio, 3, {{QStringLiteral("dax"), QStringLiteral("1")}});
        QCOMPARE(dax->itemText(1), QStringLiteral("1 (WSPR receiver)"));
        QCOMPARE(dax->itemText(2), QStringLiteral("2"));
        applyFlexSliceStatus(radio, 3, {{QStringLiteral("in_use"), QStringLiteral("0")}}, true);
        QCOMPARE(dax->itemText(1), QStringLiteral("1"));
    }

    // The audio tab's pan has an accessible Value (C, L30, R30); without a
    // name a screen reader announces that value with nothing to attach it to.
    void audioPanIsNamed()
    {
        VfoWidget vfo;
        // CenterMarkSlider has no Q_OBJECT, so find it among the sliders.
        QStringList panNames;
        const auto sliders = vfo.findChildren<QSlider*>();
        for (QSlider* slider : sliders) {
            if (dynamic_cast<CenterMarkSlider*>(slider))
                panNames << slider->accessibleName();
        }
        QCOMPARE(panNames, QStringList{QStringLiteral("Audio pan")});
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("vfo-dax-reserved"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    VfoDaxReservedTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "vfo_dax_reserved_test.moc"
