// The Linearity tab's pictures: they put a signal where it was measured, show
// spill without judging it, move only while there is something to see, and
// give way to Stop while the test transmits.
#include "TestSettingsProfile.h"
#include "TxLinearityReplay.h"

#include "core/AppSettings.h"
#include "core/ThemeManager.h"
#include "core/txlinearity/ReferenceLimits.h"
#include "gui/TxLinearityLiveView.h"
#include "gui/TxLinearityPanel.h"
#include "gui/TxLinearityReport.h"
#include "gui/TxLinearitySpectrumView.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFontDatabase>
#include <QImage>
#include <QLabel>
#include <QPalette>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QTest>

#include <cstdio>
#include <numbers>
#include <random>

using namespace AetherSDR;
using Replay = TxLinearityReplay;

namespace {

// A flat signal inside a 100 to 2900 Hz filter over a -70 dB floor, with a
// shelf of spill above the filter.
txlin::LiveSnapshot signal(double spillDb)
{
    txlin::LiveSnapshot s;
    s.sequence = 1;
    s.source = txlin::LiveSource::RadioOutput;
    s.state = txlin::LiveState::Valid;
    s.keyed = true;
    s.startHz = -9900.0;
    s.stepHz = 40.0;
    s.filterLowHz = 100.0;
    s.filterHighHz = 2900.0;
    for (int i = 0; i < 570; ++i) {
        const double hz = s.startHz + i * s.stepHz;
        const bool inside = hz >= 100.0 && hz <= 2900.0;
        const bool spill = hz > 2900.0 && hz < 5000.0;
        s.currentDb.push_back(static_cast<float>(inside ? 0.0 : spill ? spillDb : -70.0));
    }
    s.averageDb = s.heldDb = s.currentDb;
    s.baselineDb.assign(s.currentDb.size(), -70.0f);
    s.figuresValid = true;
    s.measuredAtMs = 1;
    s.occupiedLowHz = 120.0;
    s.occupiedHighHz = 2880.0;
    s.noiseFloorDb = -70.0;
    s.lower = {.valid = true, .limitedByFloor = true, .shoulderDb = -70.0, .shoulderHz = 100.0};
    s.upper = {.valid = true, .shoulderDb = spillDb, .shoulderHz = 3600.0};
    s.neededSeconds = 1.5;
    s.speechSeconds = 3.0;
    return s;
}

QColor pixel(const QImage& image, const QPointF& at)
{
    return image.pixelColor((at * image.devicePixelRatio()).toPoint());
}

template <class T>
T* named(const QWidget& w, const char* name)
{
    T* const found = w.findChild<T*>(QString::fromLatin1(name));
    Q_ASSERT(found);
    return found;
}

Replay::Samples twoTones(double thirdOrder, double seconds = 2.0)
{
    auto tones = txlin_test::MemoryPolynomialPa(1.0, thirdOrder, 0.0).apply(txlin_test::twoTone(
        std::size_t(seconds * Replay::kRate), Replay::kRate, Replay::kCarrierHz + 710.0,
        Replay::kCarrierHz + 1900.0, 0.4));
    txlin_test::addNoise(tones, 2e-5, 5);
    return tones;
}

}  // namespace

class TxLinearityPictureTest : public QObject {
    Q_OBJECT

private slots:
    void everythingStandsWhereItWasMeasured();
    void bandOnBothSides();
    void ordersAreMarkedWhereTheyEnd();
    void spillOverTheLimitIsRed();
    void anUntrustedSpectrumIsGray();
    void onlyTheOperatorsSignalMovesThePicture();
    void whatIsPrintedIsWhatWasMeasured();
    void theFiguresBesideItAgree();
    void burstsGoWithTheFigures();
    void productsStandAtTheirLevels();
    void aProductUnderTheNoiseGetsNoLevel();
    void stopOutranksEverything_data();
    void stopOutranksEverything();
    void stopStops();
    void closingTheViewThatStartedItEndsTheTest();
};

void TxLinearityPictureTest::everythingStandsWhereItWasMeasured()
{
    TxLinearityLiveView view;
    view.resize(480, 260);
    view.setSnapshot(signal(-35.0));
    const QImage shot = view.grab().toImage();
    const auto lit = [&](double hz, double db) {
        const QColor at = pixel(shot, {view.xFor(hz), view.yFor(db)});
        return at.red() + at.green() + at.blue();
    };
    QVERIFY(view.xFor(100.0) < view.xFor(2900.0) - 40.0);
    QVERIFY(view.yFor(-60.0) > view.yFor(-20.0) + 40.0);
    // Inside the filter up to 0 dB, above it to -35 dB, below it nothing.
    const int nothing = lit(-3000.0, -25.0);
    QVERIFY(lit(1500.0, -12.0) > nothing + 80);
    QVERIFY(lit(4400.0, -42.0) > nothing + 80);
    QVERIFY(std::abs(lit(4400.0, -25.0) - nothing) < 40);
    QVERIFY(std::abs(lit(-3000.0, -48.0) - nothing) < 40);
}

void TxLinearityPictureTest::bandOnBothSides()
{
    TxLinearityLiveView view;
    view.resize(480, 260);
    view.setSnapshot(signal(-35.0));
    (void)view.grab();
    // Evenly spaced, with the neighbors on both sides in sight.
    QVERIFY(std::abs((view.xFor(4000.0) - view.xFor(2000.0)) - (view.xFor(2000.0) - view.xFor(0.0))) < 0.5);
    QVERIFY(view.xFor(-3000.0) > view.xFor(-5000.0) && view.xFor(-3000.0) < view.xFor(0.0) - 20.0);
}

void TxLinearityPictureTest::ordersAreMarkedWhereTheyEnd()
{
    // 6 kHz: three widths on each side are in the picture, with a mark at each.
    TxLinearityLiveView view;
    view.resize(700, 260);
    auto wide = signal(-35.0);
    wide.filterLowHz = 50.0;
    wide.filterHighHz = 6050.0;
    wide.currentDb.clear();
    wide.figuresValid = false;
    view.setSnapshot(wide);
    const QImage shot = view.grab().toImage();
    auto plain = wide;
    plain.mode = txlin::LiveMode::Fm;
    plain.sequence = 100;
    view.setSnapshot(plain);
    const QImage none = view.grab().toImage();
    const auto marked = [&](double hz) {
        for (double db = -60.0; db < -45.0; db += 0.5) {
            for (double dx = -1.0; dx <= 1.0; dx += 1.0) {
                const QPointF at(view.xFor(hz) + dx, view.yFor(db));
                if (pixel(shot, at) != pixel(none, at)) {
                    return true;
                }
            }
        }
        return false;
    };
    for (const double hz : {-5950.0, -11950.0, -17950.0, 12050.0, 18050.0, 24050.0}) {
        QVERIFY(view.xFor(hz) > 30.0 && view.xFor(hz) < view.width() - 6.0);
        QVERIFY2(marked(hz), qPrintable(QString::number(hz)));
    }
    QVERIFY(!marked(9000.0));
}

void TxLinearityPictureTest::spillOverTheLimitIsRed()
{
    TxLinearityLiveView view;
    view.resize(480, 260);
    const auto lineAt = [&view](const QImage& shot, double hz, double db) {
        // The line's own pixel: the one that stands out most within its width.
        QColor best = Qt::black;
        for (double dy = -1.5; dy <= 1.5; dy += 0.5) {
            const QColor at = pixel(shot, {view.xFor(hz), view.yFor(db) + dy});
            best = std::max({at.red(), at.green(), at.blue()}) > std::max({best.red(), best.green(), best.blue()}) ? at : best;
        }
        return best;
    };
    const auto isRed = [](const QColor& at) { return at.red() > at.blue() + 80 && at.red() > at.green() + 80; };
    // From the filter to IMD3 the limit is -36 dB, then -42, then -48.
    struct Case { double hz; double spill; bool over; };
    quint64 sequence = 0;
    for (const Case& now : {Case{4400.0, -38.0, false}, {4400.0, -34.0, true}, {4400.0, -8.0, true},
                            {7000.0, -44.0, false}, {7000.0, -40.0, true}, {9800.0, -50.0, false}, {9800.0, -46.0, true},
                            {-4000.0, -44.0, false}, {-4000.0, -40.0, true}, {12000.0, -10.0, false}}) {
        auto next = signal(-70.0);
        next.sequence = sequence += 100;
        for (std::size_t i = 0; i < next.currentDb.size(); ++i) {
            if (std::abs(next.startHz + double(i) * next.stepHz - now.hz) < 500.0) {
                next.currentDb[i] = next.averageDb[i] = float(now.spill);
            }
        }
        view.setSnapshot(next);
        const QColor line = lineAt(view.grab().toImage(), now.hz, now.spill);
        QVERIFY2(isRed(line) == now.over, qPrintable(QStringLiteral("%1 Hz %2 dB: %3").arg(now.hz).arg(now.spill).arg(line.name())));
        // Said as well as painted.
        QCOMPARE(view.spokenState().contains(QLatin1String("over the limit lines")), now.over);
    }
    // Only the part that is over.
    auto next = signal(-20.0);
    next.sequence = sequence += 100;
    view.setSnapshot(next);
    const QImage shot = view.grab().toImage();
    QVERIFY(isRed(lineAt(shot, 4400.0, -20.0)) && !isRed(lineAt(shot, 1500.0, 0.0)));
    // The filter's own slope is not spill, on either side.
    auto clean = signal(-70.0);
    clean.sequence = sequence += 100;
    for (std::size_t i = 0; i < clean.currentDb.size(); ++i) {
        const double hz = clean.startHz + double(i) * clean.stepHz;
        const double off = std::max(clean.filterLowHz - hz, hz - clean.filterHighHz);
        if (off > 0.0) {
            clean.currentDb[i] = float(std::max(-70.0, -off * 0.25));   // -37.5 dB at 150 Hz
        }
    }
    for (const int width : {480, 270, 700}) {
        view.resize(width, 260);
        view.setSnapshot(clean);
        const QImage steep = view.grab().toImage();
        for (int y = int(view.yFor(10.0)) + 1; y < int(view.yFor(-68.0)); ++y) {
            for (int x = int(view.xFor(-9000.0)); x < int(view.xFor(12000.0)); ++x) {
                QVERIFY2(!isRed(pixel(steep, QPointF(x, y))), qPrintable(QStringLiteral("%1 px: %2, %3").arg(width).arg(x).arg(y)));
            }
        }
    }
    view.resize(480, 260);
    // What was on the port before is not the operator's.
    for (std::size_t i = 0; i < next.baselineDb.size(); ++i) {
        const double hz = next.startHz + double(i) * next.stepHz;
        if (hz > 3500.0 && hz < 5000.0) {
            next.baselineDb[i] = -20.0f;
        }
    }
    next.upper.otherSignals = true;
    next.sequence = sequence += 100;
    view.setSnapshot(next);
    QVERIFY(!isRed(lineAt(view.grab().toImage(), 4400.0, -20.0)));
    // Without orders there is no limit for them.
    auto keyed = signal(-20.0);
    keyed.mode = txlin::LiveMode::Cw;
    keyed.sequence = sequence += 100;
    view.setSnapshot(keyed);
    QVERIFY(!isRed(lineAt(view.grab().toImage(), 4400.0, -20.0)));
}

void TxLinearityPictureTest::anUntrustedSpectrumIsGray()
{
    TxLinearityLiveView view;
    view.resize(480, 260);
    auto loud = signal(-20.0);
    loud.state = txlin::LiveState::Overloaded;
    loud.figuresValid = false;
    view.setSnapshot(loud);
    const QImage shot = view.grab().toImage();
    const QColor inside = pixel(shot, {view.xFor(700.0), view.yFor(0.0)});
    QVERIFY(inside.green() < inside.red() + 40);
    QCOMPARE(view.spokenState(), QStringLiteral("Too strong to measure"));
    for (const auto& [state, words] : std::initializer_list<std::pair<txlin::LiveState, QString>>{
             {txlin::LiveState::Unavailable, QStringLiteral("Nothing to measure")},
             {txlin::LiveState::Idle, QStringLiteral("Transmit to see your signal")},
             {txlin::LiveState::NoSignal, QStringLiteral("No signal from the radio")},
             {txlin::LiveState::TooLow, QStringLiteral("Too weak to measure")}}) {
        loud.state = state;
        view.setSnapshot(loud);
        QCOMPARE(view.headline(), words);
        QCOMPARE(view.isRunning(), state != txlin::LiveState::Unavailable);
    }
}

void TxLinearityPictureTest::onlyTheOperatorsSignalMovesThePicture()
{
    TxLinearityLiveView view;
    view.resize(480, 260);
    QVERIFY(!view.isPolling());
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    view.setSnapshot(signal(-35.0));
    view.frame(1000);
    QVERIFY(view.isAnimating());
    auto over = signal(-35.0);
    over.keyed = false;
    over.state = txlin::LiveState::Held;
    view.setSnapshot(over);
    view.frame(1040);
    QVERIFY(!view.isAnimating());
    QVERIFY(view.spokenState().startsWith(QStringLiteral("Last transmission.")));
    view.hide();
    QVERIFY(!view.isPolling());
}

void TxLinearityPictureTest::whatIsPrintedIsWhatWasMeasured()
{
    TxLinearityLiveView view;
    view.resize(480, 260);
    view.setSnapshot(signal(-35.0));
    QCOMPARE(view.spokenState(),
             QStringLiteral("99 % of the power in 2760 Hz. Spill below your filter: nothing above the noise. "
                            "Above: \u221235 dB"));
    auto next = signal(-20.0);
    next.sequence = 4;   // too soon to read
    view.setSnapshot(next);
    QVERIFY(view.spokenState().endsWith(QStringLiteral("\u221235 dB")));
    next.sequence = 9;
    view.setSnapshot(next);
    QVERIFY(view.spokenState().endsWith(QStringLiteral("\u221220 dB")));
}

void TxLinearityPictureTest::theFiguresBesideItAgree()
{
    Replay r;
    TxLinearityPanel page(TxLinearityPanel::Layout::Page);
    page.setModel(&r.model);
    page.resize(480, 400);
    page.show();
    r.connectFeedback();
    r.play(Replay::noise(1.0));
    r.key(true);
    const auto* view = page.findChild<TxLinearityLiveView*>();
    std::mt19937 random(3);
    std::normal_distribution<double> normal(0.0, 0.05);
    QSet<QString> seen;
    // A band whose width changes, in short pieces.
    for (int piece = 0; piece < 150; ++piece) {
        Replay::Samples x(std::size_t(0.05 * Replay::kRate));
        const double tone = 400.0 + 15.0 * piece;
        for (std::size_t i = 0; i < x.size(); ++i) {
            const double t = 2.0 * std::numbers::pi * (piece * 0.05 + double(i) / Replay::kRate);
            x[i] = 0.2 * (std::polar(1.0, t * (Replay::kCarrierHz + 300.0))
                          + std::polar(1.0, t * (Replay::kCarrierHz + tone)))
                + 1e-3 * std::complex<double>(normal(random), normal(random));
        }
        r.play(x);
        if (view->said().figuresValid) {
            const QString width = QStringLiteral("Occupied bandwidth\t%1 Hz").arg(qRound(view->said().occupiedHz()));
            QVERIFY(txLinearityReport(r.model, view->said()).text().contains(width));
            QVERIFY(view->spokenState().contains(
                QStringLiteral("%1 Hz").arg(qRound(view->said().occupiedHz()))));
            seen << width;
        }
    }
    QVERIFY2(seen.size() > 3, qPrintable(QStringLiteral("%1 widths; %2").arg(seen.size()).arg(view->headline())));
}

void TxLinearityPictureTest::burstsGoWithTheFigures()
{
    Replay r;
    TxLinearityPanel page(TxLinearityPanel::Layout::Page);
    page.setModel(&r.model);
    page.resize(480, 400);
    page.show();
    r.connectFeedback();
    r.play(Replay::noise(2.5));
    r.key(true);
    const auto* view = page.findChild<TxLinearityLiveView*>();
    const auto report = [&] { return txLinearityReport(r.model, view->said()).text(); };
    QVERIFY(!report().contains(QStringLiteral("Splatter bursts")));
    // Speech, and 100 ms of wide noise over the filter near its end.
    auto x = txlin_test::voiceLike(std::size_t(6.0 * Replay::kRate), Replay::kRate,
                                   Replay::kCarrierHz + 300.0, Replay::kCarrierHz + 2700.0, 0.2, 31);
    txlin_test::addNoise(x, 2e-5, 32);
    const auto wide = txlin_test::voiceLike(std::size_t(0.5 * Replay::kRate), Replay::kRate,
                                            Replay::kCarrierHz + 3500.0, Replay::kCarrierHz + 6000.0, 0.05, 33);
    for (std::size_t i = 0; i < std::size_t(0.1 * Replay::kRate); ++i) {
        const double fade = 0.5 - 0.5 * std::cos(20.0 * std::numbers::pi * double(i) / Replay::kRate);
        x[std::size_t(5.3 * Replay::kRate) + i] += fade * wide[std::size_t(0.2 * Replay::kRate) + i];
    }
    r.play(x);
    QVERIFY2(report().contains(QStringLiteral("1 in 10 s")), qPrintable(report()));

    // The feedback goes silent: no figures, so no bursts either, though they
    // are a second old.
    r.play(Replay::Samples(std::size_t(1.0 * Replay::kRate)));
    QVERIFY(!r.model.live().figuresValid && !r.model.live().events.empty());
    QVERIFY(!report().contains(QStringLiteral("Splatter bursts")));
}

void TxLinearityPictureTest::productsStandAtTheirLevels()
{
    Replay r;
    TxLinearityPanel page(TxLinearityPanel::Layout::Page);
    page.setModel(&r.model);
    page.resize(640, 560);
    page.show();
    r.connectFeedback();
    r.play(Replay::noise(1.0));
    named<QPushButton>(page, "txLinearityRun")->click();
    r.play(twoTones(-0.12));
    QVERIFY(r.model.diagnostic().latest.has_value());
    const auto& result = r.model.diagnostic().latest->measurement;
    QVERIFY(result.valid);

    auto* view = page.findChild<TxLinearitySpectrumView*>();
    QVERIFY(view->isVisible());
    const QImage shot = view->grab().toImage();
    const auto brightness = [&](double hz, double db) {
        const QColor at = pixel(shot, {view->xFor(hz), view->yFor(db)});
        return at.red() + at.green() + at.blue();
    };
    int seen = 0;
    for (const txlin::ImdProduct& product : result.products) {
        if (product.limitedByNoiseFloor) {
            continue;
        }
        ++seen;
        QVERIFY(brightness(product.freqHz, product.dbcPerTone - 3.0)
                > brightness(product.freqHz, product.dbcPerTone + 12.0) + 150);
    }
    QVERIFY(seen >= 2);
    named<QPushButton>(page, "txLinearityStop")->click();
    QVERIFY(view->spokenState().contains(QStringLiteral("Upper IMD3")));
}

void TxLinearityPictureTest::aProductUnderTheNoiseGetsNoLevel()
{
    txlin::LinearityResult result;
    result.valid = true;
    result.sampleRateHz = 192000.0;
    result.binHz = 11.72;
    result.tone1 = {true, 710.0, -10.0};
    result.tone2 = {true, 1900.0, -10.0};
    result.toneSpacingHz = 1190.0;
    result.noiseFloorDb = -80.0;
    result.products = {{.order = 3, .upper = true, .freqHz = 3090.0, .powerDb = -50.0, .dbcPerTone = -40.0}};
    TxLinearitySpectrumView view;
    view.resize(480, 260);
    view.setResult(result);
    const QPointF at(view.xFor(3090.0), view.yFor(-50.0));
    const int drawn = pixel(view.grab().toImage(), at).lightness();
    result.products[0].limitedByNoiseFloor = true;
    view.setResult(result);
    const int left = pixel(view.grab().toImage(), at).lightness();
    QVERIFY2(drawn > left + 60, qPrintable(QStringLiteral("%1 against %2").arg(drawn).arg(left)));
    QVERIFY(view.spokenState().contains(QStringLiteral("Upper IMD3 below the noise floor")));
}

void TxLinearityPictureTest::stopOutranksEverything_data()
{
    QTest::addColumn<bool>("applet");
    QTest::addColumn<QSize>("size");
    QTest::addColumn<bool>("onTestPage");
    QTest::newRow("page") << false << QSize(480, 400) << true;
    QTest::newRow("smallest page") << false << QSize(350, 320) << true;
    QTest::newRow("largest page") << false << QSize(860, 680) << true;
    QTest::newRow("page, live open") << false << QSize(480, 400) << false;
    QTest::newRow("applet") << true << QSize(260, 700) << true;
    QTest::newRow("applet, live open") << true << QSize(260, 700) << false;
}

void TxLinearityPictureTest::stopOutranksEverything()
{
    QFETCH(bool, applet);
    QFETCH(QSize, size);
    QFETCH(bool, onTestPage);
    Replay r;
    TxLinearityPanel other(TxLinearityPanel::Layout::Page);
    TxLinearityPanel panel(applet ? TxLinearityPanel::Layout::Applet : TxLinearityPanel::Layout::Page);
    for (TxLinearityPanel* p : {&other, &panel}) {
        p->setModel(&r.model);
        p->resize(size);
        p->show();
    }
    auto* stop = named<QPushButton>(panel, "txLinearityStop");
    QVERIFY(!stop->isVisible());
    r.connectFeedback();
    r.play(Replay::noise(1.0));
    named<QPushButton>(onTestPage ? panel : other, "txLinearityRun")->click();
    QCoreApplication::processEvents();
    QCOMPARE(r.model.diagnostic().state, TxLinearityModel::TestState::Running);

    QVERIFY(stop->isVisible() && stop->isEnabled());
    QVERIFY(stop->width() > panel.width() - 40);
    QVERIFY(stop->height() >= 44);
    QVERIFY(stop->mapTo(&panel, QPoint()).y() < 20);
    QVERIFY(panel.rect().contains(QRect(stop->mapTo(&panel, QPoint()), stop->size())));
    for (const QPushButton* button : panel.findChildren<QPushButton*>()) {
        if (button != stop && button->isVisible()) {
            QVERIFY(button->width() * button->height() * 2 < stop->width() * stop->height());
        }
    }
    // Red, with a caption that can be read on it, in both themes.
    const auto luminance = [](const QColor& color) {
        const auto linear = [](double v) {
            return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF())
            + 0.0722 * linear(color.blueF());
    };
    ThemeManager& themes = ThemeManager::instance();
    const QString before = themes.activeTheme();
    for (const char* theme : {"Default Light", "AetherSDR 2026"}) {
        themes.setActiveTheme(QString::fromLatin1(theme));
        QCOMPARE(themes.activeTheme(), QString::fromLatin1(theme));
        const QImage shot = stop->grab().toImage();
        const QColor face = pixel(shot, {12.0, stop->height() / 2.0});
        QVERIFY(face.red() > face.green() + 80 && face.red() > face.blue() + 80);
        double contrast = 1.0;
        const QRect middle(stop->width() / 2 - 25, stop->height() / 2 - 10, 50, 20);
        for (int y = middle.top(); y <= middle.bottom(); ++y) {
            for (int x = middle.left(); x <= middle.right(); ++x) {
                const double a = luminance(face) + 0.05;
                const double b = luminance(pixel(shot, QPointF(x, y))) + 0.05;
                contrast = std::max(contrast, std::max(a, b) / std::min(a, b));
            }
        }
        QVERIFY2(contrast >= 4.5, qPrintable(QStringLiteral("%1: %2").arg(theme).arg(contrast)));
    }
    themes.setActiveTheme(before);

    stop->click();
    QVERIFY(r.txCommands.contains(QStringLiteral("transmit tune 0")));
    QCoreApplication::sendPostedEvents();
    r.frame();
    QVERIFY(!stop->isVisible());
}

void TxLinearityPictureTest::stopStops()
{
    // The key that started the test ends it, and a scrolled column brings the
    // button into sight.
    Replay r;
    QScrollArea column;
    column.setWidgetResizable(true);
    auto* applet = new TxLinearityPanel(TxLinearityPanel::Layout::Applet);
    column.setWidget(applet);
    applet->setModel(&r.model);
    column.resize(270, 200);
    column.show();
    QVERIFY(QTest::qWaitForWindowActive(&column));
    r.connectFeedback();
    r.play(Replay::noise(1.0));
    auto* run = named<QPushButton>(*applet, "txLinearityRun");
    auto* stop = named<QPushButton>(*applet, "txLinearityStop");
    column.ensureWidgetVisible(run);
    run->setFocus();
    QTest::keyClick(run, Qt::Key_Space);
    QCoreApplication::processEvents();
    QCOMPARE(r.model.diagnostic().state, TxLinearityModel::TestState::Running);
    const QRect seen(stop->mapTo(column.viewport(), QPoint()), stop->size());
    QVERIFY2(applet->width() <= column.viewport()->width(), "the applet is no wider than its column");
    QVERIFY(column.viewport()->rect().contains(seen));
    QVERIFY(stop->hasFocus());
    QTest::keyClick(stop, Qt::Key_Space);
    QVERIFY(r.txCommands.contains(QStringLiteral("transmit tune 0")));
}

void TxLinearityPictureTest::closingTheViewThatStartedItEndsTheTest()
{
    Replay r;
    TxLinearityPanel page(TxLinearityPanel::Layout::Page);
    TxLinearityPanel applet(TxLinearityPanel::Layout::Applet);
    for (TxLinearityPanel* p : {&page, &applet}) {
        p->setModel(&r.model);
        p->show();
    }
    r.connectFeedback();
    r.play(Replay::noise(1.0));
    named<QPushButton>(page, "txLinearityRun")->click();
    QCoreApplication::processEvents();
    QCOMPARE(r.model.diagnostic().state, TxLinearityModel::TestState::Running);
    page.hide();
    QVERIFY(r.txCommands.contains(QStringLiteral("transmit tune 0")));
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-tx-linearity-picture"));
    QApplication app(argc, argv);
    // Standalone widget tests bypass main.cpp's bundled-font registration, and
    // widths depend on the font: without Inter they are another font's.
    for (const char* font : {":/fonts/Inter-Regular.ttf", ":/fonts/Inter-Bold.ttf"}) {
        if (QFontDatabase::addApplicationFont(QString::fromLatin1(font)) < 0) {
            std::fprintf(stderr, "Could not load bundled test font: %s\n", font);
            return 1;
        }
    }
    AppSettings::instance().load();
    // What the AetherTX window lays under the pictures: they are translucent.
    QPalette dark = QApplication::palette();
    dark.setColor(QPalette::Window, Qt::black);
    QApplication::setPalette(dark);
    DaxIqModel::setPactlRunnerForTest([](const QStringList&) { return quint32{0}; });
    TxLinearityPictureTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tx_linearity_picture_test.moc"
