// The "+" / "−" duplex marker (#7702) sits inside the VFO flag's frequency box.
// In the frequency row it shared the space with the CW/RTTY tuning bar, and the
// two together pushed the frequency off the flag's right edge, so the readout
// must keep the same place with the marker shown as without it.
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/SliceDelta.h"
#include "gui/TuningIndicatorBar.h"
#include "gui/VfoWidget.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QApplication>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QtTest>

using namespace AetherSDR;

namespace {

// No sockets: a connected radio whose duplex is VFO-wide, as on an IC-705.
class DuplexBackend final : public IRadioBackend {
public:
    DuplexBackend()
    {
        caps.hasFmRepeaterOffset = true;
        caps.vfoWideRepeaterDuplex =
            RadioCapabilities::VfoWideRepeaterDuplex{QStringLiteral("CI-V 0F")};
    }
    RadioCapabilities capabilities() const override { return caps; }
    bool isConnected() const override { return connected; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override {}
    void setTune(bool, int, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override {}
    void setAtu(bool, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override {}
    void setCwKeying(bool, bool, int, const TxCoordinator::Operation&,
                     const TxCoordinator::Completion&) override {}
    QString sendCwText(const QString&, const TxCoordinator::Operation&,
                       const TxCoordinator::Completion&) override { return {}; }
    void abortCwText(const TxCoordinator::Operation&, const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}

    RadioCapabilities caps;
    bool connected{false};
};

QRect inFlag(const VfoWidget& flag, const QWidget* w)
{
    return QRect(w->mapTo(&flag, QPoint(0, 0)), w->size());
}

} // namespace

class VfoDuplexBadgeTest : public QObject
{
    Q_OBJECT

private:
    void apply(const QString& mode, const QString& dir, double mhz = 14.030, double shift = 0.5)
    {
        SliceDelta d;
        d.mode = mode;
        d.frequency = mhz;
        d.repeaterOffsetDir = dir;
        d.fmRepeaterOffsetFreq = shift;
        d.txOffsetFreq = dir == QLatin1String("up") ? shift
                       : dir == QLatin1String("down") ? -shift : 0.0;
        m_slice->applyChanges(d);
        TuningIndicatorModel::Reading reading; // Hidden: takes no width
        if (mode == QLatin1String("CW") || mode == QLatin1String("RTTY")) {
            reading.state = TuningIndicatorModel::State::Centered;
            reading.segmentsPerSide = 3;
        }
        m_flag->tuningIndicatorBar()->setReading(reading);
        QTest::qWait(50); // let the row lay out
    }

    std::unique_ptr<RadioModel> m_radio;
    std::unique_ptr<VfoWidget> m_flag;
    SliceModel* m_slice{nullptr};
    QLabel* m_freq{nullptr};
    QPushButton* m_badge{nullptr};

private slots:
    void init()
    {
        m_radio = std::make_unique<RadioModel>();
        auto backend = std::make_unique<DuplexBackend>();
        DuplexBackend* raw = backend.get();
        m_radio->setBackendForTest(std::move(backend), QStringLiteral("test"));
        m_radio->automationApplySliceFixture(0, QStringLiteral("A"));
        raw->connected = true;
        m_slice = m_radio->slice(0);
        QVERIFY(m_slice);
        m_flag = std::make_unique<VfoWidget>();
        m_flag->setRadioModel(m_radio.get());
        m_flag->setSlice(m_slice);
        m_flag->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_flag.get()));
        for (QLabel* l : m_flag->findChildren<QLabel*>()) {
            if (l->accessibleName() == QLatin1String("Frequency display")) { m_freq = l; }
        }
        m_badge = m_flag->findChild<QPushButton*>(QStringLiteral("vfoDuplexBadge"));
        QVERIFY(m_freq);
        QVERIFY(m_badge);
    }

    void cleanup()
    {
        m_flag.reset();
        m_radio.reset();
        m_slice = nullptr;
        m_freq = nullptr;
        m_badge = nullptr;
    }

    void markerNeverMovesTheFrequency_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<QString>("dir");
        QTest::addColumn<double>("mhz");
        for (const char* mode : {"USB", "CW", "RTTY"}) {
            for (const char* dir : {"up", "down"}) {
                for (const double mhz : {14.030, 144.050}) {
                    QTest::addRow("%s %s %.3f", mode, dir, mhz) << QString(mode) << QString(dir) << mhz;
                }
            }
        }
    }

    void markerNeverMovesTheFrequency()
    {
        QFETCH(QString, mode);
        QFETCH(QString, dir);
        QFETCH(double, mhz);
        apply(mode, QStringLiteral("simplex"), mhz);
        QVERIFY(!m_badge->isVisible());
        const QRect before = inFlag(*m_flag, m_freq);
        const QRect barBefore = inFlag(*m_flag, m_flag->tuningIndicatorBar());

        apply(mode, dir, mhz);
        QVERIFY(m_badge->isVisible());
        const QRect after = inFlag(*m_flag, m_freq);
        QVERIFY2(after == before,
                 qPrintable(QStringLiteral("frequency box moved from x=%1 to x=%2")
                                .arg(before.x()).arg(after.x())));
        QCOMPARE(inFlag(*m_flag, m_flag->tuningIndicatorBar()), barBefore);

        const QRect badge = inFlag(*m_flag, m_badge);
        QVERIFY(after.contains(badge));
        // The digits are right-aligned; the marker stays clear of them.
        m_freq->ensurePolished();
        const int digits = m_freq->fontMetrics().horizontalAdvance(m_freq->text());
        QVERIFY2(badge.right() < m_freq->mapTo(m_flag.get(), m_freq->contentsRect().topRight()).x() - digits,
                 qPrintable(QStringLiteral("marker ends at %1, digits are %2 px wide")
                                .arg(badge.right()).arg(digits)));
    }

    void markerShowsTheDirection()
    {
        apply(QStringLiteral("CW"), QStringLiteral("up"));
        QCOMPARE(m_badge->text(), QStringLiteral("+"));
        QVERIFY(m_badge->accessibleName().contains(QLatin1String("plus")));
        QCOMPARE(m_badge->toolTip(), QStringLiteral(
            "Duplex +0.5 MHz: transmits on 14.530000 MHz. Click to set simplex."));
        apply(QStringLiteral("CW"), QStringLiteral("down"), 439.0, 6.0);
        QCOMPARE(m_badge->text(), QString::fromUtf8("\xe2\x88\x92"));
        QVERIFY(m_badge->accessibleName().contains(QLatin1String("minus")));
        QCOMPARE(m_badge->toolTip(), QString::fromUtf8(
            "Duplex \xe2\x88\x92" "6 MHz: transmits on 433.000000 MHz. Click to set simplex."));
        apply(QStringLiteral("CW"), QStringLiteral("down"), 145.0, 0.6);
        QVERIFY(m_badge->toolTip().contains(QString::fromUtf8("\xe2\x88\x92" "0.6 MHz")));
        apply(QStringLiteral("CW"), QStringLiteral("up"), 145.0, 0.0);
        QCOMPARE(m_badge->toolTip(), QStringLiteral(
            "Duplex +: the radio reports no offset. Click to set simplex."));
        apply(QStringLiteral("FM"), QStringLiteral("down"));
        QVERIFY(!m_badge->isVisible()); // the FM row shows it there
    }

    // With XIT on, the transmit frequency includes it; the shift does not.
    void hoverTextIncludesXitInTheTransmitFrequency()
    {
        apply(QStringLiteral("CW"), QStringLiteral("up"));
        SliceDelta d;
        d.xitOn = true;
        d.xitFreq = 100;
        m_slice->applyChanges(d);
        QCOMPARE(m_badge->toolTip(), QStringLiteral(
            "Duplex +0.5 MHz: transmits on 14.530100 MHz. Click to set simplex."));
    }

    // Clicks land where the operator sees the marker, not on the label under it.
    void clickAsksForSimplexAndDoesNotOpenTheEditor()
    {
        apply(QStringLiteral("CW"), QStringLiteral("up"));
        const QPoint at = inFlag(*m_flag, m_badge).center();
        QCOMPARE(m_flag->childAt(at), m_badge);
        QTest::mouseDClick(m_badge, Qt::LeftButton);
        QVERIFY(m_freq->isVisible());
        apply(QStringLiteral("CW"), QStringLiteral("up"));
        QTest::mouseClick(m_badge, Qt::LeftButton);
        QCOMPARE(m_slice->repeaterOffsetDir(), QStringLiteral("simplex"));
        QCOMPARE(m_slice->txOffsetFreq(), 0.0);
        QVERIFY(!m_badge->isVisible());
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("vfo-duplex-badge"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    VfoDuplexBadgeTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "vfo_duplex_badge_test.moc"
