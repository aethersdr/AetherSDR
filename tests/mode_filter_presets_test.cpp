// The width -> passband rule, which used to live inside VfoWidget where nothing
// could reach it. Each clause here was written against a specific radio
// behaviour and several carry issue numbers; this pins them so the move out of
// the widget, and anything after it, has to keep them.

#include "gui/ModeFamily.h"
#include "gui/ModeFilterPresets.h"
#include "core/backends/RadioCapabilities.h"

#include <QtTest>

#include <limits>

using namespace AetherSDR::ModeFilters;

class ModeFilterPresetsTest : public QObject {
    Q_OBJECT

private slots:
    void ssbPinsItsLowCutAndDerivesTheHigh();
    void navtexPresetWidth_data();
    void navtexPresetWidth();
    void navtexOversizedCustomWidth();
    void cwCentresOnTheCarrier();
    void narrowbandBoundsRespectSignedEdges();
    void amAndFmStraddleIt_data();
    void amAndFmStraddleIt();
    void diguCentresOnItsOffsetAndClampsAt95();
    void packetSquelchFollowsCapabilities();
    void rad2PresetsHoldTheModem();
    void rttyStraddlesMarkAndSpace();
    void rttyFloorFollowsTheShift_data();
    void rttyFloorFollowsTheShift();
    void laddersAreNarrowToWide();
    void unknownModesGetTheSsbLadder();
    void fmLaddersRequireDeclaredControl();
    void fmPresetsRespectDeclaredEdges();
    void broadcastFmPresetsRespectDeclaredEdges();
};

void ModeFilterPresetsTest::ssbPinsItsLowCutAndDerivesTheHigh()
{
    // #3292: the label is the passband the operator gets. Sending lo=95,
    // hi=width gave 2805 Hz for the 2.9k preset and left the highlight
    // comparing against off-by-95 widths.
    const Edges usb = edgesForWidth(QStringLiteral("USB"), 2400, {});
    QCOMPARE(usb.lo, 100);
    QCOMPARE(usb.hi, 2500);
    QCOMPARE(widthForEdges(QStringLiteral("USB"), usb.lo, usb.hi), 2400);

    // LSB is the mirror: the edge nearest the carrier is -100.
    const Edges lsb = edgesForWidth(QStringLiteral("LSB"), 2400, {});
    QCOMPARE(lsb.hi, -100);
    QCOMPARE(lsb.lo, -2500);
}

void ModeFilterPresetsTest::navtexPresetWidth_data()
{
    QTest::addColumn<int>("width");
    for (int width : widthsForMode(QStringLiteral("NT"))) {
        QTest::addRow("%d Hz", width) << width;
    }
}

void ModeFilterPresetsTest::navtexPresetWidth()
{
    QFETCH(int, width);
    const QString mode = QStringLiteral("NT");
    const Edges edges = edgesForWidth(mode, width, {});
    QCOMPARE(edges.lo, 95);
    QCOMPARE(edges.hi - edges.lo, width);
    QCOMPARE(widthForEdges(mode, edges.lo, edges.hi), width);
}

void ModeFilterPresetsTest::navtexOversizedCustomWidth()
{
    const int maxEdge = std::numeric_limits<int>::max();
    const Edges edges = edgesForWidth(QStringLiteral("NT"), maxEdge, {});
    QCOMPARE(edges.lo, 95);
    QCOMPARE(edges.hi, maxEdge);
}

void ModeFilterPresetsTest::cwCentresOnTheCarrier()
{
    // The radio's BFO handles the pitch offset, so the filter sits on the
    // carrier rather than on the tone.
    for (const char* mode : {"CW", "CWL", "CWU", "CWR"}) {
        const Edges e = edgesForWidth(QString::fromLatin1(mode), 500, {});
        QCOMPARE(e.lo, -250);
        QCOMPARE(e.hi, 250);
    }
}

void ModeFilterPresetsTest::narrowbandBoundsRespectSignedEdges()
{
    const AetherSDR::ReceiveFilterControl control{
        AetherSDR::SliceFrequencyControl::Authority::Engine,
        {{QStringLiteral("USB"), 0, 11998, 2, 12000, 2, 12000},
         {QStringLiteral("LSB"), -12000, -2, -11998, 0, 2, 12000},
         {QStringLiteral("CW"), -12000, -1, 1, 12000, 2, 24000},
         {QStringLiteral("CWR"), -12000, -1, 1, 12000, 2, 24000}}};
    for (const QString mode : {QStringLiteral("USB"), QStringLiteral("LSB"),
                               QStringLiteral("CW"), QStringLiteral("CWR")}) {
        for (int width : widthsForMode(mode, &control)) {
            const Edges edges = edgesForWidth(mode, width, {});
            QVERIFY(acceptsFilterEdges(mode, &control, false, edges));
            QCOMPARE(widthForEdges(mode, edges.lo, edges.hi), width);
        }
    }
    QVERIFY(acceptsFilterEdges("USB", &control, false, {0, 12000}));
    QVERIFY(!acceptsFilterEdges("USB", &control, false, {-1, 2900}));
    QVERIFY(!acceptsFilterEdges("USB", &control, false, {100, 12001}));
    QVERIFY(acceptsFilterEdges("LSB", &control, false, {-12000, 0}));
    QVERIFY(!acceptsFilterEdges("LSB", &control, false, {-2900, 1}));
    QVERIFY(!acceptsFilterEdges("LSB", &control, false, {-12001, -100}));
    for (const QString mode : {QStringLiteral("CW"), QStringLiteral("CWR")}) {
        QVERIFY(acceptsFilterEdges(mode, &control, false, {-1, 1}));
        QVERIFY(acceptsFilterEdges(mode, &control, false, {-12000, 12000}));
        QVERIFY(!acceptsFilterEdges(mode, &control, false, {0, 500}));
        QVERIFY(!acceptsFilterEdges(mode, &control, false, {-500, 0}));
    }
    QVERIFY(acceptsFilterEdges("USB", nullptr, false, {-1, 12001}));
    QVERIFY(acceptsFilterEdges("AM", &control, false, {-14000, 14000}));
}

void ModeFilterPresetsTest::amAndFmStraddleIt_data()
{
    QTest::addColumn<QString>("mode");
    for (const char* mode : {"AM", "SAM", "DSB", "FM", "NFM", "FMN", "WFM", "DFM"}) {
        QTest::newRow(mode) << QString::fromLatin1(mode);
    }
}

void ModeFilterPresetsTest::amAndFmStraddleIt()
{
    QFETCH(QString, mode);
    const Edges e = edgesForWidth(mode, 8000, {});
    QCOMPARE(e.lo, -4000);
    QCOMPARE(e.hi, 4000);
}

void ModeFilterPresetsTest::diguCentresOnItsOffsetAndClampsAt95()
{
    SliceContext ctx;
    ctx.diguOffset = 1500;

    // Under 3 kHz the filter centres on the offset.
    const Edges narrow = edgesForWidth(QStringLiteral("DIGU"), 1000, ctx);
    QCOMPARE(narrow.lo, 1000);
    QCOMPARE(narrow.hi, 2000);

    // ...and slides up rather than dipping below 95 Hz, keeping its width.
    ctx.diguOffset = 300;
    const Edges clamped = edgesForWidth(QStringLiteral("DIGU"), 1000, ctx);
    QCOMPARE(clamped.lo, 95);
    QCOMPARE(clamped.hi - clamped.lo, 1000);

    // At 3 kHz and above the offset is ignored, as SmartSDR does.
    const Edges wide = edgesForWidth(QStringLiteral("DIGU"), 3000, ctx);
    QCOMPARE(wide.lo, 95);
    QCOMPARE(wide.hi, 3000);
}

void ModeFilterPresetsTest::packetSquelchFollowsCapabilities()
{
    AetherSDR::SquelchLevelScale scale;
    for (const auto& mode : {QStringLiteral("DFM"), QStringLiteral("DAM")}) {
        QVERIFY(squelchAvailableInMode(mode, nullptr, false, false));
        scale.controlUnavailableModes = {mode};
        QVERIFY(!squelchAvailableInMode(mode, &scale, false, false));
    }
    QVERIFY(!squelchAvailableInMode(QStringLiteral("DIGU"), nullptr, false, false));
    QVERIFY(!squelchAvailableInMode(QStringLiteral("RTTYR"), nullptr, false, false));
}

void ModeFilterPresetsTest::rad2PresetsHoldTheModem()
{
    if (!AetherSDR::ModeFamily::usesDiguOffsetPresets(QStringLiteral("RAD2"))) {
        QSKIP("built without RADE V2");
    }
    const QString rad2 = QStringLiteral("RAD2");
    SliceContext ctx;
    // The narrowest preset is the filter the mode registers.
    QCOMPARE(widthsForMode(rad2).first(), 1400);
    const Edges own = edgesForWidth(rad2, 1400, ctx);
    QCOMPARE(own.lo, 800);
    QCOMPARE(own.hi, 2200);

    // No width (shortcut, wheel, saved preset) and no DIG offset, which other
    // digital modes share, may cut the modem.
    for (int offset = 0; offset <= 4000; offset += 100) {
        ctx.diguOffset = offset;
        for (int width = 50; width <= 6000; width += 50) {
            const Edges e = edgesForWidth(rad2, width, ctx);
            const QByteArray at = QStringLiteral("offset %1 width %2: %3..%4")
                .arg(offset).arg(width).arg(e.lo).arg(e.hi).toUtf8();
            QVERIFY2(e.lo >= 95 && e.lo <= 800 && e.hi >= 2200, at.constData());
            // Keeping the asked width stops repeated offset steps widening it.
            if (width >= 1400 && width < 3000) {
                QVERIFY2(e.hi - e.lo == width, at.constData());
            }
        }
    }

    // Within that limit the offset still moves the passband.
    ctx.diguOffset = 1600;
    QCOMPARE(edgesForWidth(rad2, 2000, ctx).lo, 600);
}

void ModeFilterPresetsTest::rttyStraddlesMarkAndSpace()
{
    SliceContext ctx;
    ctx.rttyShift = 170;   // space sits 170 Hz below mark, which is at 0

    const Edges e = edgesForWidth(QStringLiteral("RTTY"), 500, ctx);
    QCOMPARE((e.lo + e.hi) / 2, -85);        // midway between the two tones
    QCOMPARE(e.hi - e.lo, 500);
    QVERIFY(e.lo < -170 && e.hi > 0);        // both tones inside the passband

    ctx.rttyCarrierLowCutHz = 150;
    const Edges lower = edgesForWidth(QStringLiteral("RTTY"), 500, ctx);
    const Edges upper = edgesForWidth(QStringLiteral("RTTYR"), 500, ctx);
    QCOMPARE(lower.lo, -650);
    QCOMPARE(lower.hi, -150);
    QCOMPARE(upper.lo, 150);
    QCOMPARE(upper.hi, 650);

    const Edges drag = edgesForAudioCutoffs(QStringLiteral("RTTY"), 150, 2500, false);
    QCOMPARE(drag.lo, -2500);
    QCOMPARE(drag.hi, -150);
    for (const Edges passThrough : {edgesForAudioCutoffs(QStringLiteral("RTTYR"), 150, 2500, false),
                                    edgesForAudioCutoffs(QStringLiteral("RTTY"), 150, 2500, true)}) {
        QCOMPARE(passThrough.lo, 150);
        QCOMPARE(passThrough.hi, 2500);
    }
    QCOMPARE(edgesForAudioCutoffs(QStringLiteral("FDVL"), 150, 2500, true).hi, -150);
    QCOMPARE(edgesForAudioCutoffs(QStringLiteral("DFM"), 0, 3000, true).lo, -3000);
}

void ModeFilterPresetsTest::rttyFloorFollowsTheShift_data()
{
    QTest::addColumn<int>("shift");
    QTest::addColumn<QVector<int>>("expected");
    QTest::newRow("narrow") << 100 << QVector<int>{250, 300, 350, 400, 500, 1000, 1500, 3000};
    QTest::newRow("equal") << 150 << QVector<int>{250, 300, 350, 400, 500, 1000, 1500, 3000};
    QTest::newRow("standard") << 170 << QVector<int>{270, 300, 350, 400, 500, 1000, 1500, 3000};
    QTest::newRow("on-a-preset") << 200 << QVector<int>{300, 350, 400, 500, 1000, 1500, 3000};
    QTest::newRow("wide") << 850 << QVector<int>{950, 1000, 1500, 3000};
    QTest::newRow("beyond") << 4000 << QVector<int>{4100};
}

void ModeFilterPresetsTest::rttyFloorFollowsTheShift()
{
    QFETCH(int, shift);
    QFETCH(QVector<int>, expected);
    const QString rtty = QStringLiteral("RTTY");
    const AetherSDR::ReceiveFilterControl limited{
        AetherSDR::SliceFrequencyControl::Authority::Radio, {}, 50};
    const AetherSDR::ReceiveFilterControl unlimited{
        AetherSDR::SliceFrequencyControl::Authority::Engine, {}};
    QCOMPARE(raiseRttyFloor(rtty, widthsForMode(rtty), &limited, shift), expected);
    QCOMPARE(raiseRttyFloor(rtty, widthsForMode(rtty), &unlimited, shift), widthsForMode(rtty));
    QCOMPARE(raiseRttyFloor(rtty, widthsForMode(rtty), nullptr, shift), widthsForMode(rtty));
    for (const QString mode : {QStringLiteral("CW"), QStringLiteral("DIGL")}) {
        QCOMPARE(raiseRttyFloor(mode, widthsForMode(mode), &limited, shift), widthsForMode(mode));
    }
    if (expected.first() == shift + 100) {
        SliceContext ctx;
        ctx.rttyShift = shift;
        const Edges edges = edgesForWidth(rtty, expected.first(), ctx);
        QCOMPARE(edges.hi, 50);
        QCOMPARE(edges.lo, -(shift + 50));
    }
}

void ModeFilterPresetsTest::laddersAreNarrowToWide()
{
    for (const char* mode : {"USB", "AM", "CW", "DIGU", "RAD2", "RTTY", "DFM"}) {
        const QVector<int>& ladder = widthsForMode(QString::fromLatin1(mode));
        QVERIFY2(!ladder.isEmpty(), mode);
        for (int i = 1; i < ladder.size(); ++i) {
            QVERIFY2(ladder[i] > ladder[i - 1], mode);
        }
    }
    // FM has no ladder: the radio does not offer one.
    QVERIFY(widthsForMode(QStringLiteral("FM")).isEmpty());
}

void ModeFilterPresetsTest::unknownModesGetTheSsbLadder()
{
    QCOMPARE(widthsForMode(QStringLiteral("NOT-A-MODE")),
             widthsForMode(QStringLiteral("USB")));
}

void ModeFilterPresetsTest::fmLaddersRequireDeclaredControl()
{
    const AetherSDR::ReceiveFilterControl control{
        AetherSDR::SliceFrequencyControl::Authority::Engine,
        {{QStringLiteral("FM"), -21600, -1, 1, 21600, 2, 43200},
         {QStringLiteral("FMN"), -21600, -1, 1, 21600, 2, 43200}}};
    for (const char* spelling : {"FM", "FMN", "NFM"}) {
        const QString mode = QString::fromLatin1(spelling);
        QVERIFY(widthsForMode(mode).isEmpty()); // unchanged fixed-FM default
        const QVector<int> widths = widthsForMode(mode, &control);
        QVERIFY(!widths.isEmpty());
        QVERIFY(widths.contains(16000));
        for (int width : widths) {
            const Edges edges = edgesForWidth(mode, width, {});
            QCOMPARE(edges.lo, -edges.hi);
            QVERIFY(acceptsFmEdges(mode, &control, edges));
        }
    }
    QVERIFY(widthsForMode(QStringLiteral("WFM"), &control).isEmpty());
    QVERIFY(!acceptsFmEdges(QStringLiteral("WFM"), &control, {-8000, 8000}));
    QCOMPARE(widthsForMode(QStringLiteral("USB"), &control),
             widthsForMode(QStringLiteral("USB")));
}

void ModeFilterPresetsTest::fmPresetsRespectDeclaredEdges()
{
    const AetherSDR::ReceiveFilterControl control{
        AetherSDR::SliceFrequencyControl::Authority::Engine,
        {{QStringLiteral("FMN"), -6000, -1, 1, 6000, 2, 12000}}};
    const QVector<int> expected{6000, 8000, 10000, 12000};
    QCOMPARE(widthsForMode(QStringLiteral("FMN"), &control), expected);
    QVERIFY(!acceptsFmEdges(QStringLiteral("FMN"), &control, {95, 8000}));
    QVERIFY(!acceptsFmEdges(QStringLiteral("FMN"), &control, {-8000, 8000}));
    QVERIFY(!acceptsFmEdges(QStringLiteral("FMN"), &control, {1000, -1000}));
    QVERIFY(acceptsFmEdges(QStringLiteral("FMN"), &control, {-4000, 6000}));
}

void ModeFilterPresetsTest::broadcastFmPresetsRespectDeclaredEdges()
{
    const AetherSDR::ReceiveFilterControl control{
        AetherSDR::SliceFrequencyControl::Authority::Engine,
        {{QStringLiteral("WFM"), -90000, -15000, 15000, 80000, 120000, 180000}}};
    const QVector<int> expected{120000, 140000, 160000};
    for (const char* spelling : {"WFM", "WBFM"}) {
        const QString mode = QString::fromLatin1(spelling);
        QVERIFY(widthsForMode(mode).isEmpty());
        QVERIFY(widthsForMode(mode, nullptr).isEmpty());
        QCOMPARE(widthsForMode(mode, &control), expected);
        for (int width : expected) {
            QVERIFY(acceptsFmEdges(mode, &control, edgesForWidth(mode, width, {})));
        }
        QVERIFY(acceptsFmEdges(mode, &control, {-90000, 80000}));
        QVERIFY(!acceptsFmEdges(mode, &control, {-90000, 90000}));
    }
    QVERIFY(widthsForMode(QStringLiteral("FM"), &control).isEmpty());
}

QTEST_MAIN(ModeFilterPresetsTest)
#include "mode_filter_presets_test.moc"
