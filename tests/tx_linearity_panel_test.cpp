// The Linearity page and applet: live first, the test behind a button, two
// views over one model, and every figure and reason available as text.
#include "TestSettingsProfile.h"
#include "TxLinearityReplay.h"

#include "core/AppSettings.h"
#include "core/TxKeyingMarker.h"
#include "gui/TxLinearityPanel.h"

#include <QApplication>
#include <QCheckBox>
#include <QLabel>
#include <QPushButton>
#include <QStackedWidget>

#include <cstdio>

using namespace AetherSDR;

namespace {
int failures = 0;
void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}
template<class T>
T* find(QWidget& w, const char* name)
{
    T* found = w.findChild<T*>(QString::fromLatin1(name));
    Q_ASSERT(found);
    return found;
}
QString text(QWidget& w, const char* name) { return find<QLabel>(w, name)->text(); }

void settle(TxLinearityReplay& r)
{
    QElapsedTimer t;   // the figures refresh four times a second of real time
    t.start();
    while (t.elapsed() < 270) { QCoreApplication::processEvents(QEventLoop::AllEvents, 20); }
    r.feedIq(TxLinearityReplay::noise(1.0 / 30.0).data(), TxLinearityReplay::kFrameSamples);
    r.frame();
}

void save(QWidget& w, const char* name)
{
    const QString dir = qEnvironmentVariable("AETHER_TEST_SHOTS");
    if (!dir.isEmpty()) { w.grab().save(dir + QLatin1Char('/') + QLatin1String(name) + QStringLiteral(".png")); }
}
} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-tx-linearity-panel"));
    QApplication app(argc, argv);
    AppSettings::instance().load();
    DaxIqModel::setPactlRunnerForTest([](const QStringList&) { return quint32{0}; });

    TxLinearityReplay r;
    TxLinearityPanel page(TxLinearityPanel::Layout::Page);
    TxLinearityPanel applet(TxLinearityPanel::Layout::Applet);
    page.setModel(&r.model);
    applet.setModel(&r.model);
    check(!r.model.active(), "views that are not shown measure nothing");
    page.resize(760, 560);
    page.show();
    applet.resize(270, 520);
    applet.show();
    QCoreApplication::processEvents();
    check(r.model.active(), "a shown view starts the measurement");
    check(find<QPushButton>(page, "txLinearityOpenTest")->isVisible()
              && !find<QPushButton>(page, "txLinearityRun")->isVisible(), "live opens first, the test is behind a button");

    r.connectFeedback();
    r.play(TxLinearityReplay::noise(2.5));
    r.key(true);
    auto voice = txlin_test::voiceLike(std::size_t(8 * TxLinearityReplay::kRate), TxLinearityReplay::kRate,
        TxLinearityReplay::kCarrierHz + 300.0, TxLinearityReplay::kCarrierHz + 2700.0, 0.2, 3);
    voice = txlin_test::MemoryPolynomialPa(1.0, -0.35, 0.0).apply(voice);
    txlin_test::addNoise(voice, 2e-5, 4);
    r.play(voice);
    settle(r);
    save(page, "live-page");
    save(applet, "live-applet");
    check(find<QLabel>(page, "txLinearityBandwidth")->text().contains(QLatin1String("Hz"))
              && text(page, "txLinearityBandwidth") == text(applet, "txLinearityBandwidth"), "both views show the same figures");
    check(find<QLabel>(page, "txLinearityAbove")->accessibleDescription() == text(page, "txLinearityAbove")
              && !find<QLabel>(page, "txLinearityAbove")->accessibleName().isEmpty(), "each figure is named and spoken");
    r.key(false);
    for (int i = 0; i < 5; ++i) { r.feedIq(TxLinearityReplay::noise(1.0 / 30.0).data(), TxLinearityReplay::kFrameSamples); r.frame(); }

    auto* open = find<QPushButton>(page, "txLinearityOpenTest");
    auto* run = find<QPushButton>(page, "txLinearityRun");
    auto* confirm = find<QCheckBox>(page, "txLinearityLoadConfirmed");
    check(transmitControlMatch(run) == TransmitControlMatch::Marker, "the automation bridge knows this button keys");
    for (const char* name : {"txLinearityOpenTest", "txLinearityStop", "txLinearityFeedbackButton", "txLinearityLoadConfirmed", "txLinearityCorrection"}) {
        check(transmitControlMatch(find<QAbstractButton>(page, name)) == TransmitControlMatch::None, "and that this one does not");
    }
    open->click();
    check(r.txCommands.isEmpty() && run->isVisible(), "opening the test transmits nothing");
    check(!run->isEnabled() && !run->accessibleDescription().isEmpty() && !run->toolTip().isEmpty(),
          "without confirmation it is dimmed, with the reason");
    confirm->click();
    check(run->isEnabled() && find<QCheckBox>(applet, "txLinearityLoadConfirmed")->isChecked(), "one confirmation, seen by both views");
    run->click();
    check(r.txCommands == QStringList({"transmit tune 1"}), "the click transmits");
    check(!run->isEnabled() && find<QPushButton>(applet, "txLinearityStop")->isEnabled(), "either view can stop it");
    auto tones = txlin_test::MemoryPolynomialPa(1.0, -0.12, 0.0).apply(txlin_test::twoTone(
        std::size_t(2 * TxLinearityReplay::kRate), TxLinearityReplay::kRate, TxLinearityReplay::kCarrierHz + 710.0,
        TxLinearityReplay::kCarrierHz + 1900.0, 0.4));
    txlin_test::addNoise(tones, 2e-5, 5);
    r.play(tones);
    save(page, "test-page");
    find<QPushButton>(applet, "txLinearityOpenTest")->click();
    save(applet, "test-applet");
    check(text(page, "txLinearityProducts").contains(QLatin1String("IMD3"))
              && text(page, "txLinearityProducts") == text(applet, "txLinearityProducts"), "both show the result");
    check(!text(page, "txLinearityVerdict").contains(QLatin1String("compliant"), Qt::CaseInsensitive), "without claiming a certification");
    check(!confirm->isChecked(), "and the next test needs a new confirmation");
    std::printf("[INFO] %s\n%s\n", qPrintable(text(page, "txLinearityVerdict")), qPrintable(text(page, "txLinearityProducts")));

    for (int i = 0; i < 31 * 30; ++i) { r.frame(); }
    r.feedIq(TxLinearityReplay::noise(1.0 / 30.0).data(), TxLinearityReplay::kFrameSamples);
    r.txCommands.clear();
    confirm->click();
    run->click();
    check(r.txCommands == QStringList({"transmit tune 1"}), "a second test runs");
    find<QPushButton>(page, "txLinearityBack")->click();
    check(r.txCommands == QStringList({"transmit tune 1", "transmit tune 0"})
              && find<QPushButton>(page, "txLinearityOpenTest")->isVisible(), "Back to live stops it");
    for (int i = 0; i < 31 * 30; ++i) { r.frame(); }
    r.txCommands.clear();
    open->click();
    confirm->click();
    run->click();
    page.hide();
    check(r.txCommands == QStringList({"transmit tune 1", "transmit tune 0"}), "closing the view that was clicked stops it too");
    check(r.model.active(), "one view left");
    applet.hide();
    check(!r.model.active(), "none left: nothing runs");
    std::printf("%s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
