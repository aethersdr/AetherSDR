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
#include <QScrollArea>
#include <QScrollBar>
#include <QTextBrowser>
#include <QWheelEvent>
#include <QTest>
#include <QSignalSpy>
#include <QListView>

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
    auto* report = find<QPushButton>(page, "txLinearityReportButton");
    auto* clear = find<QPushButton>(page, "txLinearityClear");
    check(!report->isEnabled() && !clear->isEnabled() && !report->toolTip().isEmpty(), "nothing measured: no report, and nothing to clear");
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
    check(report->isEnabled() && clear->isEnabled(), "live figures can be reported and cleared");
    r.key(false);
    r.bandPlan.setSegmentsForTest({{14.0, 14.116, {}, {}, {}}});
    emit r.bandPlan.planChanged();
    check(run->isEnabled() && run->toolTip().contains(QLatin1String("band edge"))
              && run->accessibleDescription() == run->toolTip(), "near the band edge the test button says so");
    r.bandPlan.setSegmentsForTest({{14.0, 14.35, {}, {}, {}}});
    emit r.bandPlan.planChanged();
    check(!run->toolTip().contains(QLatin1String("band edge")), "and no longer than it is so");
    r.key(true);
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
    check(qobject_cast<CanonWindow*>(static_cast<QWidget*>(reports().first()))
              && find<QLabel>(*reports().first(), "canonHeaderTitle")->text() == QLatin1String("TX Linearity report"),
          "in the same window as AetherTX");
    auto* text = find<QTextBrowser>(*reports().first(), "txLinearityReportText");
    for (const char* line : {"Voice", "Spill below your filter", "Spill above your filter", "Occupied bandwidth",
                             "Peak over average", "Noise floor", "Splatter bursts", "Setup", "TX output", "APD"}) {
        check(text->toPlainText().contains(QLatin1String(line)), line);
    }
    save(*reports().first(), "report-live");
    find<QPushButton>(page, "txLinearityReportButton")->click();
    check(reports().size() == 1, "a second press opens no second one");
    find<QPushButton>(*reports().first(), "txLinearityReportCopy")->click();
    check(QGuiApplication::clipboard()->text().contains(QLatin1String("Occupied bandwidth\t")), "it can be copied");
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
    check(source->count() == 1, "and nothing that is not there is offered");
    using Kind = TxLinearityModel::PowerKind;
    const TxLinearityModel::PowerSource lp100{QStringLiteral("lp100a"), QStringLiteral("LP-100A"), Kind::Wattmeter};
    r.model.setPowerDevice({QStringLiteral("spe"), QStringLiteral("SPE 1.5K-FA"), Kind::Amplifier});
    r.model.setPowerDevice({QStringLiteral("tgxl"), QStringLiteral("TGXL"), Kind::Tuner});
    r.model.setPowerDevice(lp100);
    refresh();
    check(source->count() == 4 && source->itemText(1) == QLatin1String("SPE 1.5K-FA") && source->currentIndex() == 0,
          "devices join the list by name, and the choice stays");
    source->setCurrentIndex(3);
    emit source->activated(3);
    refresh();
    check(bar->spokenState() == QLatin1String("No reading"), "a source that is silent says so");
    r.model.removePowerDevice(lp100.id);
    refresh();
    check(source->count() == 3 && source->currentIndex() == 0, "one that goes leaves the list, and the radio stands in");
    r.model.setPowerDevice(lp100);
    refresh();
    check(source->currentIndex() == 3, "and back, it is chosen again");
    r.model.reportPower(lp100.id, 50.0, 100.0);
    refresh();
    check(bar->spokenState() == QLatin1String("50 watts, peak 50 watts") && bar->fullScale() == 120.0, "and is read when it is");
    check(find<TxPowerBar>(applet, "txLinearityPowerBar")->spokenState() == bar->spokenState(), "the applet's meter follows the choice");
    check(applet.findChildren<QComboBox*>().isEmpty() && applet.findChildren<QPushButton*>().isEmpty(),
          "the applet has no controls");
    r.model.reportPower(lp100.id, 900.0, 100.0);
    refresh();
    check(bar->fullScale() >= 900.0 && bar->share(900.0) < 1.0, "the scale makes room for more");
    save(page, "power-lp100a");
    check(bar->height() == source->height()
              && bar->mapTo(&page, QPoint()).y() == source->mapTo(&page, QPoint()).y(), "the bar lines up with the list beside it");
    {
        // Up and down through every value in between, quickly, and not past it.
        TxPowerBar meter;
        meter.resize(500, 24);
        TxLinearityModel::PowerReading reading{true, 100.0, 100.0, 100.0, 100.0};
        meter.setReading(reading, {});
        check(meter.pillCount() > 100 && meter.lit() < 0.1, "a reading doesn't make the row jump");
        const auto runs = [&meter](double to) {
            bool smooth = true;
            const double way = std::abs(to - meter.lit());
            const bool up = to > meter.lit();
            for (int ms = 0; ms < 250; ms += 8) {
                const double was = meter.lit();
                meter.advance(8.0);
                const double step = up ? meter.lit() - was : was - meter.lit();
                smooth = smooth && step >= 0.0 && step < 0.15 * way && (up ? meter.lit() <= to : meter.lit() >= to);
                if (ms == 120) {
                    smooth = smooth && std::abs(meter.lit() - to) < 0.1 * way;
                }
            }
            return smooth && meter.lit() == to;
        };
        check(runs(meter.share(100.0)), "it runs up to it");
        reading.nowWatts = 1.0;   // the steady figure has not followed yet
        meter.setReading(reading, {});
        check(runs(meter.share(1.0)) && meter.spokenState().startsWith(QLatin1String("100 watts")), "and down again");
        reading.watts.reset();
        meter.setReading(reading, QStringLiteral("No reading"));
        check(runs(0.0) && meter.spokenState() == QLatin1String("No reading"), "no reading lights nothing");
    }

    // The open list is AetherTX's own, and the keyboard works in it.
    page.activateWindow();
    source->setFocus();
    QSignalSpy chosen(source, &QComboBox::activated);
    QTest::keyClick(source, Qt::Key_F4);
    QWidget* popup = QApplication::activePopupWidget();
    check(popup && popup->objectName() == QLatin1String("aetherComboPopup") && !source->view()->isVisible(), "the list opens, and it is not the platform's");
    if (popup) {
        auto* list = popup->findChild<QListView*>();
        check(list && list->currentIndex().row() == 3 && list->accessibleName() == source->accessibleName(), "on the choice in use, with its name");
        refresh();
        refresh();
        save(*popup, "combo-open");
        QTest::keyClick(list, Qt::Key_Up);
        QTest::keyClick(list, Qt::Key_Escape);
        check(!popup->isVisible() && chosen.isEmpty() && source->currentIndex() == 3, "Escape leaves it as it was");
        source->showPopup();
        QTest::keyClick(list, Qt::Key_Up);
        QTest::keyClick(list, Qt::Key_Return);
        check(!popup->isVisible() && chosen.size() == 1 && source->currentIndex() == 2
                  && r.model.powerSource() == QLatin1String("tgxl"), "Return takes the pointed one");
        source->showPopup();
        QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualRect(list->model()->index(3, 0)).center());
        check(!popup->isVisible() && chosen.size() == 2 && source->currentIndex() == 3, "and so does a click");
        source->showPopup();
        source->setEnabled(false);
        check(!popup->isVisible(), "a list that is dimmed closes");
        source->setEnabled(true);
        QWheelEvent wheel(QPointF(5, 5), source->mapToGlobal(QPointF(5, 5)), {}, {0, 120}, Qt::NoButton, {}, Qt::NoScrollPhase, false);
        QApplication::sendEvent(source, &wheel);
        check(source->currentIndex() == 3, "the wheel over a closed one changes nothing");
    }
    source->setCurrentIndex(0);
    emit source->activated(0);

    // Two runs, each with a voice of its own.
    auto* runA = find<QPushButton>(page, "txLinearityRunA");
    auto* runB = find<QPushButton>(page, "txLinearityRunB");
    QStringList chain{QStringLiteral("EQ")};
    r.model.setChainProvider([&chain] { return chain; });
    r.txCommands.clear();
    const auto over = [&](unsigned seed, double drive, double watts) {
        r.key(false);
        r.play(TxLinearityReplay::noise(2.5));
        r.key(true);
        auto x = txlin_test::voiceLike(std::size_t(6 * TxLinearityReplay::kRate), TxLinearityReplay::kRate,
            TxLinearityReplay::kCarrierHz + 300.0, TxLinearityReplay::kCarrierHz + 2700.0, 0.2, seed);
        x = txlin_test::MemoryPolynomialPa(1.0, drive, 0.0).apply(x);
        txlin_test::addNoise(x, 2e-5, seed + 1);
        for (int part = 0; part < 6; ++part) {
            r.model.reportPower(lp100.id, watts, 100.0);
            const auto from = x.begin() + part * TxLinearityReplay::kRate;
            r.play(TxLinearityReplay::Samples(from, from + TxLinearityReplay::kRate));
        }
    };
    runA->click();
    check(runA->isChecked() && !runB->isChecked() && !r.model.run(TxLinearityModel::RunSlot::A), "Run A records, with nothing yet");
    over(11, -0.35, 40.0);
    refresh();
    check(runA->text().startsWith(QStringLiteral("\u25cf 0:0")), "the button shows how long");
    chain << QStringLiteral("AetherVoice 75 %");
    runB->click();
    check(!runA->isChecked() && runB->isChecked() && runA->text() == QStringLiteral("Run A \u2713"), "Run B finishes Run A");
    over(11, -0.10, 80.0);
    runB->click();
    const TxLinearityRun* a = r.model.run(TxLinearityModel::RunSlot::A);
    const TxLinearityRun* b = r.model.run(TxLinearityModel::RunSlot::B);
    check(a && b && a->hasVoice() && b->hasVoice() && !r.model.recordingRun(), "two runs");
    check(r.txCommands.isEmpty(), "and neither ever keyed");
    if (a && b) {
        check(a->voiceSeconds > 5.0 && a->voiceSeconds < 6.5, "as long as the transmission");
        check(std::abs(TxLinearityRun::powerOf(a->voicePower, lp100.id)->watts.mean() - 40.0) < 0.1
                  && std::abs(TxLinearityRun::powerOf(b->voicePower, lp100.id)->watts.mean() - 80.0) < 0.1,
              "each with its own power");
        check(a->spillDb[1].mean() > b->spillDb[1].mean() + 5.0, "the cleaner one spills less");
        check(!a->setupChanged && a->setup && a->setup->chain.size() == 1 && b->setup && b->setup->chain.size() == 2,
              "and its own settings");
    }
    refresh();
    find<QPushButton>(page, "txLinearityReportButton")->click();
    check(text->toPlainText().contains(QLatin1String("+3.0 dB")) && text->toPlainText().contains(QLatin1String("changed")),
          "the report has what changed from A to B");
    save(*reports().first(), "report-runs");
    find<QPushButton>(*reports().first(), "txLinearityReportAsText")->click();
    check(text->isVisible(), "and shows it as text on request");
    find<QPushButton>(*reports().first(), "txLinearityReportAsText")->click();
    save(page, "runs-page");
    page.resize(380, 400);   // in AetherTX's smallest window
    QCoreApplication::processEvents();
    const QPushButton* before = nullptr;
    for (const char* name : {"txLinearityRunA", "txLinearityRunB", "txLinearityReportButton", "txLinearityClear",
                             "txLinearityCorrection", "txLinearityRun"}) {
        const auto* b = find<QPushButton>(page, name);
        check(b->width() >= b->sizeHint().width() && (!before || b->x() > before->geometry().right())
                  && b->geometry().right() < page.width(), "the buttons fit beside each other");
        before = b;
    }
    save(page, "runs-small");
    const auto even = [](QWidget& view) {
        const QSize size = find<QPushButton>(view, "txLinearityRunA")->size();
        bool same = true;
        for (const char* name : {"txLinearityRunB", "txLinearityReportButton", "txLinearityClear"}) {
            const QSize other = find<QPushButton>(view, name)->size();
            same = same && other.height() == size.height() && std::abs(other.width() - size.width()) <= 1;
        }
        return same && std::abs(find<QComboBox>(view, "txLinearityOutputChoice")->width()
                                - find<QComboBox>(view, "txLinearityFeedbackChoice")->width()) <= 1;
    };
    check(even(page), "the four buttons are of one size, and so are the two lists");
    page.resize(760, 560);
    save(applet, "runs-applet");
    r.key(false);
    runA->click();
    runA->click();
    check(r.model.run(TxLinearityModel::RunSlot::A) == a && a && a->hasVoice(), "a run without a transmission replaces nothing");
    r.key(true);

    // The radio's predistortion.
    auto* apd = find<QPushButton>(page, "txLinearityCorrection");
    check(apd->toolTip().contains("SmartSignal") && apd->toolTip().contains("offline")
              && apd->accessibleDescription() == apd->toolTip(),
          "the radio control identifies its owner and explains desktop availability");
    check(!apd->isEnabled() && !apd->toolTip().isEmpty(), "no predistortion: dimmed, with the reason");
    r.transmitStatus("apd", {{"configurable", "1"}, {"enable", "0"}, {"equalizer_active", "0"}});
    check(apd->isEnabled() && !apd->isChecked() && apd->text() == QLatin1String("APD off"), "off");
    r.backend->writes.clear();
    apd->click();
    check(r.radio.transmitModel().apdEnabled() && r.txCommands.isEmpty(), "one press asks for it, and keys nothing");
    r.transmitStatus("apd", {{"configurable", "1"}, {"enable", "1"}, {"equalizer_active", "1"}});
    check(apd->isChecked() && apd->text() == QLatin1String("APD active"), "on and correcting");
    apd->click();
    check(!r.radio.transmitModel().apdEnabled(), "and off again");
    r.transmitStatus("apd", {{"configurable", "1"}, {"enable", "0"}, {"equalizer_active", "0"}});
    r.key(false);
    for (int i = 0; i < 5; ++i) { r.feedIq(TxLinearityReplay::noise(1.0 / 30.0).data(), TxLinearityReplay::kFrameSamples); r.frame(); }

    check(transmitControlMatch(run) == TransmitControlMatch::Marker, "the automation bridge knows this button keys");
    for (const char* name : {"txLinearityStop", "txLinearityBack", "txLinearityReportButton", "txLinearityCorrection",
                             "txLinearityRunA", "txLinearityRunB", "txLinearityClear"}) {
        check(transmitControlMatch(find<QAbstractButton>(page, name)) == TransmitControlMatch::None, "and that this one does not");
    }
    check(run->isEnabled() && run->toolTip().contains(QLatin1String("dummy load")) && run->toolTip().contains(QLatin1String("ANT1")),
          "it says that it transmits, and where");
    runB->click();   // this run is a two-tone test
    run->click();
    check(r.txCommands == QStringList({"transmit tune 1"}) && back->isVisible(), "one press transmits");
    check(!run->isEnabled() && !apd->isEnabled(), "nothing else can be started meanwhile");
    auto tones = txlin_test::MemoryPolynomialPa(1.0, -0.12, 0.0).apply(txlin_test::twoTone(
        std::size_t(2 * TxLinearityReplay::kRate), TxLinearityReplay::kRate, TxLinearityReplay::kCarrierHz + 710.0,
        TxLinearityReplay::kCarrierHz + 1900.0, 0.4));
    txlin_test::addNoise(tones, 2e-5, 5);
    r.play(tones);
    refresh();
    save(page, "test-running");
    save(applet, "test-running-applet");
    find<QPushButton>(page, "txLinearityStop")->click();
    check(r.txCommands == QStringList({"transmit tune 1", "transmit tune 0"}), "it transmits until Stop");
    save(page, "test-page");
    save(applet, "test-applet");
    find<QPushButton>(page, "txLinearityReportButton")->click();
    check(text->toPlainText().contains(QLatin1String("IMD3 upper")) && text->toPlainText().contains(QLatin1String("from PEP")),
          "the report has the products");
    check(runB->isChecked() && r.model.run(TxLinearityModel::RunSlot::B) && r.model.run(TxLinearityModel::RunSlot::B)->hasTones()
              && !r.model.run(TxLinearityModel::RunSlot::B)->hasVoice(), "a run takes in the two-tone test");
    if (auto* bar = find<QScrollArea>(*reports().first(), "txLinearityReportScroll")->verticalScrollBar()) { bar->setValue(230); }
    save(*reports().first(), "report-test");
    runB->click();
    reports().first()->close();
    check(!statusText(page).isEmpty() && !statusText(page).contains(QLatin1String("compliant"), Qt::CaseInsensitive), "the verdict claims no certification");
    check(run->isEnabled() && run->text() == QLatin1String("Two-tone test"), "and it is ready again at once");

    // Clear forgets all of it, also in an open report.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);   // the one just closed
    find<QPushButton>(page, "txLinearityRunA")->click();
    report->click();
    const auto* shown = find<QTextBrowser>(*reports().first(), "txLinearityReportText");
    r.txCommands.clear();
    clear->click();
    check(!r.model.run(TxLinearityModel::RunSlot::A) && !r.model.run(TxLinearityModel::RunSlot::B) && !r.model.recordingRun()
              && !r.model.diagnostic().latest && !r.model.hasResults(), "Clear forgets the runs, the test and the live figures");
    check(!report->isEnabled() && !clear->isEnabled()
              && runA->text() == QLatin1String("Run A") && !back->isVisible(), "and the page starts fresh");
    refresh();
    r.feedIq(TxLinearityReplay::noise(1.0 / 30.0).data(), TxLinearityReplay::kFrameSamples);
    r.frame();
    check(!r.model.hasResults() && shown->toPlainText().contains(QLatin1String("Nothing measured yet"))
              && !shown->toPlainText().contains(QLatin1String("IMD3")), "so does the report that is open");
    save(page, "cleared-page");
    check(r.txCommands.isEmpty(), "and nothing keyed");
    reports().first()->close();
    r.feedIq(TxLinearityReplay::noise(1.0 / 30.0).data(), TxLinearityReplay::kFrameSamples);
    r.txCommands.clear();
    run->click();
    check(r.txCommands == QStringList({"transmit tune 1"}), "a second test runs");
    find<QPushButton>(page, "txLinearityBack")->click();
    check(r.txCommands == QStringList({"transmit tune 1", "transmit tune 0"})
              && !back->isVisible(), "Back to live stops it");
    r.txCommands.clear();
    run->click();
    find<QPushButton>(page, "txLinearityRunB")->click();
    page.hide();
    check(r.txCommands == QStringList({"transmit tune 1", "transmit tune 0"}), "closing the view that was clicked stops it too");
    check(r.model.active(), "one view left");
    applet.hide();
    check(!r.model.active() && !r.model.recordingRun(), "none left: nothing runs, and nothing records");
    {
        // The main window lets the model go first, with a page still open.
        TxLinearityPanel late(TxLinearityPanel::Layout::Page);
        {
            RadioModel radio;
            TxLinearityModel gone(radio);
            late.setModel(&gone);
            late.show();
            QCoreApplication::processEvents();
            check(gone.active(), "a page is open");
        }
        QCoreApplication::processEvents();
        late.hide();
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    std::printf("%s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
