#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/ThemeManager.h"
#include "core/backends/SliceDelta.h"
#include "gui/RxApplet.h"
#include "gui/VfoDisplayDefaults.h"
#include "gui/TuningIndicatorBar.h"
#include "gui/VfoWidget.h"
#include "models/SliceModel.h"

#include <QApplication>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest>

#include <memory>

using namespace AetherSDR;
using Size = VfoDisplayDefaults::FrequencySize;

Q_DECLARE_METATYPE(AetherSDR::VfoDisplayDefaults::FrequencySize)

namespace {

constexpr int kPanWidth = 1200;

struct Flag {
    explicit Flag(QWidget* pan, int id = 0)
        : slice(std::make_unique<SliceModel>(id)), vfo(new VfoWidget(pan))
    {
        vfo->setSlice(slice.get());
        vfo->show();
    }

    QLabel* label() const { return vfo->freqLabel(); }
    QStackedWidget* stack() const
    {
        return qobject_cast<QStackedWidget*>(label()->parentWidget());
    }
    QLineEdit* edit() const { return qobject_cast<QLineEdit*>(stack()->widget(1)); }
    QLabel* collapsedLabel() const
    {
        const auto labels = vfo->parentWidget()->findChildren<QLabel*>(
            QString(), Qt::FindDirectChildrenOnly);
        for (QLabel* candidate : labels) {
            if (candidate->text().startsWith(label()->text())) {
                return candidate;
            }
        }
        return nullptr;
    }
    QPushButton* closeButton() const
    {
        const auto buttons = vfo->parentWidget()->findChildren<QPushButton*>(
            QString(), Qt::FindDirectChildrenOnly);
        for (QPushButton* candidate : buttons) {
            if (candidate->text() == QStringLiteral("\u2715")) {
                return candidate;
            }
        }
        return nullptr;
    }
    void setInCapture(bool on)
    {
        SliceDelta delta;
        delta.inCapture = on;
        slice->applyChanges(delta);
    }

    std::unique_ptr<SliceModel> slice;
    VfoWidget* vfo;
};

int inkWidth(const QWidget* widget, const QString& text)
{
    return widget->fontMetrics().horizontalAdvance(text);
}

} // namespace

class VfoFrequencySizeTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        qRegisterMetaType<Size>();
        QVERIFY(QFontDatabase::addApplicationFont(QStringLiteral(
                    AETHER_SOURCE_DIR "/third_party/dseg/DSEG7-Modern/DSEG7Modern-Bold.ttf")) >= 0);
    }

    void init()
    {
        AppSettings::instance().remove(QStringLiteral("VfoDisplayDefaults"));
        AppSettings::instance().remove(QStringLiteral("SliceFlagCollapsed_0"));
        AppSettings::instance().remove(QStringLiteral("SliceFlagCollapsed_1"));
    }

    void defaultKeepsTheOriginalFlag()
    {
        QCOMPARE(VfoDisplayDefaults::frequencySize(), Size::Small);
        QWidget pan;
        pan.resize(kPanWidth, 600);
        Flag flag(&pan);
        pan.show();
        for (const double mhz : {7.1, 14.225, 144.3, 1296.1}) {
            flag.slice->setFrequency(mhz);
            QCOMPARE(flag.vfo->width(), 252);
            QCOMPARE(flag.stack()->height(), 30);
            QCOMPARE(flag.label()->fontInfo().pixelSize(), 20);
            QCOMPARE(flag.edit()->fontInfo().pixelSize(), 22);
        }
        flag.vfo->setCollapsed(true);
        QVERIFY(flag.collapsedLabel());
        QCOMPARE(flag.collapsedLabel()->fontInfo().pixelSize(), 14);
    }

    void everyDigitFits_data()
    {
        QTest::addColumn<Size>("size");
        QTest::addColumn<int>("labelPx");
        QTest::addColumn<int>("collapsedPx");
        QTest::addColumn<double>("mhz");
        for (const double mhz : {7.1, 14.225, 144.3, 1296.1, 24192.1, 47088.123456}) {
            const QByteArray name = QByteArray::number(mhz, 'f', 3);
            QTest::addRow("small-%s", name.constData()) << Size::Small << 20 << 14 << mhz;
            QTest::addRow("medium-%s", name.constData()) << Size::Medium << 25 << 18 << mhz;
            QTest::addRow("large-%s", name.constData()) << Size::Large << 30 << 21 << mhz;
        }
    }

    void everyDigitFits()
    {
        QFETCH(Size, size);
        QFETCH(int, labelPx);
        QFETCH(int, collapsedPx);
        QFETCH(double, mhz);

        QWidget pan;
        pan.resize(kPanWidth, 600);
        Flag flag(&pan);
        flag.slice->setFrequency(mhz);
        pan.show();
        flag.vfo->setFrequencySize(size);

        QCOMPARE(flag.label()->fontInfo().pixelSize(), labelPx);
        QVERIFY2(flag.label()->sizeHint().width() <= flag.label()->width(),
                 qPrintable(QStringLiteral("%1 needs %2 px, has %3")
                                .arg(flag.label()->text())
                                .arg(flag.label()->sizeHint().width())
                                .arg(flag.label()->width())));
        QVERIFY(flag.label()->sizeHint().height() <= flag.label()->height());

        const QString editText = QString::number(mhz, 'f', 6);
        QVERIFY(inkWidth(flag.edit(), editText) + 8 <= flag.stack()->width());
        QVERIFY(flag.edit()->minimumSizeHint().height() <= flag.stack()->height());

        const QRect stackInFlag(flag.stack()->mapTo(flag.vfo, QPoint(0, 0)), flag.stack()->size());
        QVERIFY(flag.vfo->rect().contains(stackInFlag));

        flag.vfo->updatePosition(600, 0, VfoWidget::ForceRight);
        flag.vfo->setCollapsed(true);
        QLabel* collapsed = flag.collapsedLabel();
        QVERIFY(collapsed);
        QCOMPARE(collapsed->fontInfo().pixelSize(), collapsedPx);
        QCOMPARE(collapsed->size(), collapsed->sizeHint());
        QVERIFY(collapsed->height() <= flag.vfo->height());

        flag.setInCapture(false);
        QVERIFY(collapsed->text().endsWith(QStringLiteral("OUT OF CAPTURE")));
        QCOMPARE(collapsed->size(), collapsed->sizeHint());

        flag.vfo->setCollapsed(false);
        QVERIFY(flag.label()->sizeHint().width() <= flag.label()->width());
    }

    void readoutFitsBesideTheTuningBar_data() { everyDigitFits_data(); }
    void readoutFitsBesideTheTuningBar()
    {
        QFETCH(Size, size);
        QFETCH(double, mhz);

        QWidget pan;
        pan.resize(kPanWidth, 600);
        Flag flag(&pan);
        flag.slice->setFrequency(mhz);
        pan.show();
        flag.vfo->setFrequencySize(size);
        TuningIndicatorModel::Reading reading;
        reading.state = TuningIndicatorModel::State::Centered;
        flag.vfo->tuningIndicatorBar()->setReading(reading);
        flag.vfo->layout()->activate();

        const QRect stackInFlag(flag.stack()->mapTo(flag.vfo, QPoint(0, 0)), flag.stack()->size());
        QVERIFY2(flag.vfo->rect().contains(stackInFlag),
                 qPrintable(QStringLiteral("readout ends at %1 in a %2 px flag")
                                .arg(stackInFlag.right() + 1).arg(flag.vfo->width())));
    }

    void liveChangeReachesOpenAndLaterFlags()
    {
        QWidget pan;
        pan.resize(kPanWidth, 600);
        Flag left(&pan, 0);
        Flag right(&pan, 1);
        left.slice->setFrequency(14.225);
        right.slice->setFrequency(14.250);
        right.vfo->setCollapsed(true);
        pan.show();
        left.vfo->updatePosition(600, 0, VfoWidget::ForceLeft);
        right.vfo->updatePosition(600, 0, VfoWidget::ForceRight);

        VfoDisplayDefaults::setFrequencySize(Size::Large);
        for (VfoWidget* vfo : pan.findChildren<VfoWidget*>()) {
            vfo->setFrequencySize(VfoDisplayDefaults::frequencySize());
        }
        QCOMPARE(left.label()->fontInfo().pixelSize(), 30);
        QVERIFY(left.vfo->width() > 252);
        QCOMPARE(right.vfo->width(), 34);
        QCOMPARE(right.collapsedLabel()->fontInfo().pixelSize(), 21);
        QCOMPARE(right.collapsedLabel()->size(), right.collapsedLabel()->sizeHint());

        left.vfo->updatePosition(600, 0, VfoWidget::ForceLeft);
        QCOMPARE(left.vfo->geometry().right() + 1, 600);
        QVERIFY(!left.vfo->geometry().intersects(right.vfo->geometry()));

        right.vfo->setCollapsed(false);
        QCOMPARE(right.vfo->width(), left.vfo->width());

        Flag later(&pan, 2);
        QCOMPARE(later.label()->fontInfo().pixelSize(), 30);
        QCOMPARE(later.vfo->width(), left.vfo->width());

        left.vfo->setFrequencySize(Size::Small);
        QCOMPARE(left.vfo->width(), 252);
        QCOMPARE(left.stack()->height(), 30);
    }

    // #3807: Enter on an untouched entry box must not tune back.
    void openEntryFollowsTheSliceUntilEdited()
    {
        QWidget pan;
        pan.resize(kPanWidth, 600);
        Flag flag(&pan);
        flag.slice->setFrequency(14.200);
        pan.show();

        flag.vfo->beginDirectEntry();
        flag.slice->setFrequency(14.250);
        QCOMPARE(flag.edit()->text(), QStringLiteral("14.250000"));
        QCOMPARE(flag.edit()->selectedText(), flag.edit()->text());

        QTest::keyClicks(flag.edit(), QStringLiteral("7.1"));
        flag.slice->setFrequency(14.300);
        QCOMPARE(flag.edit()->text(), QStringLiteral("7.1"));
    }

    // #3807: the RX applet keeps its own entry box.
    void openRxAppletEntryFollowsTheSliceUntilEdited()
    {
        SliceModel slice(0);
        slice.setFrequency(14.200);
        RxApplet rx;
        rx.setSlice(&slice);
        QLineEdit* edit = nullptr;
        for (QLineEdit* candidate : rx.findChildren<QLineEdit*>()) {
            if (candidate->accessibleName() == QStringLiteral("Frequency entry")) {
                edit = candidate;
            }
        }
        QVERIFY(edit);
        auto* stack = qobject_cast<QStackedWidget*>(edit->parentWidget());
        QVERIFY(stack);
        QTest::mouseDClick(stack->widget(0), Qt::LeftButton);
        QCOMPARE(stack->currentWidget(), edit);

        slice.setFrequency(14.250);
        QCOMPARE(edit->text(), QStringLiteral("14.250000"));
        QCOMPARE(edit->selectedText(), edit->text());

        QTest::keyClicks(edit, QStringLiteral("7.1"));
        slice.setFrequency(14.300);
        QCOMPARE(edit->text(), QStringLiteral("7.1"));
        rx.setSlice(nullptr);
    }

    void sideButtonsFollowTheWiderFlag()
    {
        QWidget pan;
        pan.resize(kPanWidth, 600);
        Flag flag(&pan);
        pan.show();
        flag.vfo->updatePosition(300, 0, VfoWidget::ForceRight);
        flag.vfo->setFrequencySize(Size::Large);
        flag.vfo->updatePosition(300, 0, VfoWidget::ForceRight);
        QVERIFY(flag.closeButton());
        QVERIFY(!flag.closeButton()->geometry().intersects(flag.vfo->geometry()));
        QCOMPARE(flag.closeButton()->x(), flag.vfo->x() + flag.vfo->width() + 2);
    }

    void collapsedLabelStaysInsideThePan()
    {
        QWidget pan;
        pan.resize(kPanWidth, 600);
        Flag flag(&pan);
        flag.slice->setFrequency(24192.1);
        flag.setInCapture(false);
        flag.vfo->setFrequencySize(Size::Large);
        flag.vfo->setCollapsed(true);
        pan.show();
        for (const int markerX : {40, 200, 600, 1000, kPanWidth - 40}) {
            for (const auto dir : {VfoWidget::ForceLeft, VfoWidget::ForceRight}) {
                flag.vfo->updatePosition(markerX, 0, dir);
                QVERIFY2(pan.rect().contains(flag.collapsedLabel()->geometry()),
                         qPrintable(QStringLiteral("marker %1").arg(markerX)));
            }
        }
        flag.vfo->updatePosition(-400, 0, VfoWidget::LockLeft);
        QVERIFY(!pan.rect().intersects(flag.collapsedLabel()->geometry()));
    }

    void choiceScalesTheThemeSize()
    {
        ThemeManager& theme = ThemeManager::instance();
        const QString scope = QStringLiteral("spectrum/vfo");
        const QString token = QStringLiteral("font.size.freq");
        QWidget pan;
        pan.resize(kPanWidth, 600);
        Flag flag(&pan);
        flag.slice->setFrequency(1296.1);
        pan.show();
        flag.vfo->setFrequencySize(Size::Large);
        theme.setSizing(scope, token, 28);
        QCOMPARE(flag.label()->fontInfo().pixelSize(), 42);
        QVERIFY(flag.label()->sizeHint().width() <= flag.label()->width());
        QVERIFY(flag.label()->sizeHint().height() <= flag.label()->height());
        flag.vfo->setFrequencySize(Size::Small);
        QCOMPARE(flag.label()->fontInfo().pixelSize(), 28);
        QVERIFY(flag.label()->sizeHint().width() <= flag.label()->width());
        theme.setSizing(scope, token, 20);
        QCOMPARE(flag.vfo->width(), 252);
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("vfo-frequency-size-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    VfoFrequencySizeTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "vfo_frequency_size_test.moc"
