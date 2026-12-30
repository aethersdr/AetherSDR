// The Linearity page and applet: live first, the test at one press, two views
// over one model, and every figure and reason available as text.
#include "TestSettingsProfile.h"
#include "TxLinearityReplay.h"

#include "core/AppSettings.h"
#include "core/TxKeyingMarker.h"
#include "gui/TxLinearityPanel.h"
#include "gui/TxLinearityReport.h"
#include "gui/TxPowerBar.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QLabel>
#include <QPushButton>
#include <QTextBrowser>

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
QString statusText(QWidget& w) { return find<QLabel>(w, "txLinearityStatus")->text(); }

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
    auto* run = find<QPushButton>(page, "txLinearityRun");
    auto* back = find<QPushButton>(page, "txLinearityBack");
    check(run->isVisible() && !back->isVisible(), "live opens first");
    check(!run->isEnabled() && !run->toolTip().isEmpty() && run->toolTip() == run->accessibleDescription(),
          "without feedback the test is dimmed, with the reason");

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
    // The figures, in the report behind its button.
    find<QPushButton>(page, "txLinearityReportButton")->click();
    const auto reports = [] {
        QList<TxLinearityReportDialog*> open;
        for (QWidget* w : QApplication::topLevelWidgets()) {
            if (auto* d = qobject_cast<TxLinearityReportDialog*>(w); d && d->isVisible()) { open << d; }
        }
        return open;
    };
    check(reports().size() == 1, "one press opens the report");
    auto* text = find<QTextBrowser>(*reports().first(), "txLinearityReportText");
    for (const char* line : {"Your voice", "Below your filter", "Above your filter", "Occupied bandwidth", "Peak over average",
                             "Noise floor", "Splatter bursts", "Two-tone test", "Predistortion (APD)", "TX output"}) {
        check(text->toPlainText().contains(QLatin1String(line)), line);
    }
    save(*reports().first(), "report-live");
    find<QPushButton>(page, "txLinearityReportButton")->click();
    check(reports().size() == 1, "a second press opens no second one");
    find<QPushButton>(*reports().first(), "txLinearityReportCopy")->click();
    check(QGuiApplication::clipboard()->text() == text->toPlainText(), "it can be copied");
    int labels = 0;
    for (const QLabel* l : page.findChildren<QLabel*>()) {
        labels += l->window() == &page && l->isVisible() && !l->text().isEmpty();
    }
    check(labels == 3 && statusText(page).isEmpty(), "beside the picture there are only the names of the lists");

    // Output power.
    auto* bar = find<TxPowerBar>(page, "txLinearityPowerBar");
    auto* source = find<QComboBox>(page, "txLinearityPowerChoice");
    const auto refresh = [] { QElapsedTimer t; t.start(); while (t.elapsed() < 120) { QCoreApplication::processEvents(QEventLoop::AllEvents, 20); } };
    r.sendMeters();
    refresh();
    check(source->currentText() == QLatin1String("Radio") && bar->spokenState().contains(QLatin1String("watts")), "the radio's power is shown");
    source->setCurrentIndex(2);
    emit source->activated(2);
    refresh();
    check(bar->spokenState() == QLatin1String("No LP-100A"), "a source that is not there says so");
    r.model.reportPower(TxLinearityModel::PowerSource::Lp100a, QStringLiteral("LP-100A"), 50.0, 100.0);
    refresh();
    check(bar->spokenState() == QLatin1String("50 watts, peak 50 watts") && bar->fullScale() == 120.0, "and is read when it is");
    check(find<QComboBox>(applet, "txLinearityPowerChoice")->currentIndex() == 2, "both views follow the choice");
    r.model.reportPower(TxLinearityModel::PowerSource::Lp100a, QStringLiteral("LP-100A"), 900.0, 100.0);
    refresh();
    check(bar->fullScale() >= 900.0 && bar->share(900.0) < 1.0, "the scale makes room for more");
    save(page, "power-lp100a");
    source->setCurrentIndex(0);
    emit source->activated(0);

    // The radio's predistortion.
    auto* apd = find<QPushButton>(page, "txLinearityCorrection");
    check(!apd->isEnabled() && !apd->toolTip().isEmpty(), "no predistortion: dimmed, with the reason");
    r.transmitStatus("apd", {{"configurable", "1"}, {"enable", "0"}, {"equalizer_active", "0"}});
    check(apd->isEnabled() && !apd->isChecked() && apd->text() == QLatin1String("APD off"), "off");
    r.backend->writes.clear();
    apd->click();
    check(r.radio.transmitModel().apdEnabled() && r.txCommands.isEmpty(), "one press asks for it, and keys nothing");
    r.transmitStatus("apd", {{"configurable", "1"}, {"enable", "1"}, {"equalizer_active", "1"}});
    check(apd->isChecked() && apd->text() == QLatin1String("APD active")
              && find<QPushButton>(applet, "txLinearityCorrection")->isChecked(), "on and correcting, in both views");
    apd->click();
    check(!r.radio.transmitModel().apdEnabled(), "and off again");
    r.transmitStatus("apd", {{"configurable", "1"}, {"enable", "0"}, {"equalizer_active", "0"}});
    r.key(false);
    for (int i = 0; i < 5; ++i) { r.feedIq(TxLinearityReplay::noise(1.0 / 30.0).data(), TxLinearityReplay::kFrameSamples); r.frame(); }

    check(transmitControlMatch(run) == TransmitControlMatch::Marker, "the automation bridge knows this button keys");
    for (const char* name : {"txLinearityStop", "txLinearityBack", "txLinearityReportButton", "txLinearityCorrection"}) {
        check(transmitControlMatch(find<QAbstractButton>(page, name)) == TransmitControlMatch::None, "and that this one does not");
    }
    check(run->isEnabled() && run->toolTip().contains(QLatin1String("dummy load")) && run->toolTip().contains(QLatin1String("ANT1")),
          "it says that it transmits, and where");
    run->click();
    check(r.txCommands == QStringList({"transmit tune 1"}) && back->isVisible(), "one press transmits");
    check(!run->isEnabled() && !apd->isEnabled() && find<QPushButton>(applet, "txLinearityStop")->isEnabled(), "either view can stop it");
    auto tones = txlin_test::MemoryPolynomialPa(1.0, -0.12, 0.0).apply(txlin_test::twoTone(
        std::size_t(2 * TxLinearityReplay::kRate), TxLinearityReplay::kRate, TxLinearityReplay::kCarrierHz + 710.0,
        TxLinearityReplay::kCarrierHz + 1900.0, 0.4));
    txlin_test::addNoise(tones, 2e-5, 5);
    r.play(tones);
    save(page, "test-page");
    save(applet, "test-applet");
    find<QPushButton>(page, "txLinearityReportButton")->click();
    check(text->toPlainText().contains(QLatin1String("IMD3 upper")) && text->toPlainText().contains(QLatin1String("From PEP")),
          "the report has the products");
    save(*reports().first(), "report-test");
    reports().first()->close();
    check(!statusText(page).isEmpty() && !statusText(page).contains(QLatin1String("compliant"), Qt::CaseInsensitive), "the verdict claims no certification");
    check(!run->isEnabled() && run->text().startsWith(QLatin1String("Next test in")), "the button counts the rest period down");

    for (int i = 0; i < 31 * 30; ++i) { r.frame(); }
    r.feedIq(TxLinearityReplay::noise(1.0 / 30.0).data(), TxLinearityReplay::kFrameSamples);
    r.txCommands.clear();
    refresh();   // the countdown ticks in real time
    check(run->text() == QLatin1String("Two-tone test"), "and is ready again");
    run->click();
    check(r.txCommands == QStringList({"transmit tune 1"}), "a second test runs");
    find<QPushButton>(page, "txLinearityBack")->click();
    check(r.txCommands == QStringList({"transmit tune 1", "transmit tune 0"})
              && !back->isVisible(), "Back to live stops it");
    for (int i = 0; i < 31 * 30; ++i) { r.frame(); }
    r.txCommands.clear();
    refresh();
    run->click();
    page.hide();
    check(r.txCommands == QStringList({"transmit tune 1", "transmit tune 0"}), "closing the view that was clicked stops it too");
    check(r.model.active(), "one view left");
    applet.hide();
    check(!r.model.active(), "none left: nothing runs");
    std::printf("%s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
