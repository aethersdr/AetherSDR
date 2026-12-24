// Socket-free widget test of the LP-500/LP-700 applet's AVG and PK bars
// (RFC #8068). Readings are fed straight into setReading(); no meter, no HID
// port and no radio are involved.

#include "TestSettingsProfile.h"
#include "core/Lp500Protocol.h"
#include "gui/HGauge.h"
#include "gui/Lp500MeterApplet.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QLabel>
#include <QThread>

#include <cmath>
#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void report(const char* name, bool ok, const QString& detail = QString())
{
    std::printf("%s %-60s %s\n", ok ? "[ OK ]" : "[FAIL]", name, qPrintable(detail));
    if (!ok) {
        ++g_failed;
    }
}

bool closeTo(double a, double b, double tol = 1e-3)
{
    return std::fabs(a - b) <= tol;
}

// The labels refresh on a 100 ms timer: wait until the PK description reads
// what the reading should produce, with a generous ceiling for slow sanitizer
// runs. A timeout leaves the description stale and the checks report it.
void settleLabels(const HGauge* pk, const QString& expected)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 5000) {
        QApplication::processEvents(QEventLoop::AllEvents, 5);
        if (pk->accessibleDescription() == expected) {
            // One more tick so every label in the same refresh is in.
            QApplication::processEvents();
            return;
        }
        QThread::msleep(2);
    }
}

HGauge* gaugeNamed(Lp500MeterApplet& applet, const QString& name)
{
    // HGauge has no Q_OBJECT, so findChildren<HGauge*> is not available.
    for (auto* w : applet.findChildren<QWidget*>()) {
        auto* g = dynamic_cast<HGauge*>(w);
        if (g && g->accessibleName() == name) {
            return g;
        }
    }
    return nullptr;
}

QLabel* labelWithText(Lp500MeterApplet& applet, const QString& text)
{
    for (auto* l : applet.findChildren<QLabel*>()) {
        if (l->text() == text) {
            return l;
        }
    }
    return nullptr;
}

// The gauge publishes its axis as properties when AETHER_AUTOMATION is set.
double gaugeMax(const HGauge* g)
{
    return g->property("gaugeMax").toDouble();
}

Lp500::Reading reading(double avg, double peak, double held, int fullScale, int mode)
{
    Lp500::Reading r;
    r.avgW = avg;
    r.peakW = peak;
    r.heldW = held;
    r.swr = 1.2;
    r.fullScaleW = fullScale;
    r.range = Lp500::kRangeAuto;
    r.channel = 1;
    r.mode = mode;
    return r;
}

constexpr int kPeakHold = static_cast<int>(Lp500::DisplayMode::PeakHold);
constexpr int kAverage = static_cast<int>(Lp500::DisplayMode::Average);

void run()
{
    Lp500MeterApplet applet;
    applet.resize(260, 200);
    applet.show();

    HGauge* avg = gaugeNamed(applet, QStringLiteral("Average power"));
    HGauge* pk = gaugeNamed(applet, QStringLiteral("Peak power"));
    QLabel* avgCap = labelWithText(applet, QStringLiteral("AVG"));
    QLabel* pkCap = labelWithText(applet, QStringLiteral("PK"));
    QLabel* swrCap = labelWithText(applet, QStringLiteral("SWR"));
    report("AVG and PK gauges and the three captions exist",
           avg && pk && avgCap && pkCap && swrCap);
    if (!avg || !pk || !avgCap || !pkCap || !swrCap) {
        return;
    }
    QLabel* swrValue = nullptr;

    // Offline: no reading yet, so the PK description must not claim a held peak.
    report("offline PK description makes no held-peak claim",
           !pk->accessibleDescription().contains(QStringLiteral("held")),
           pk->accessibleDescription());
    // The info grid dims while offline; the captions must match it.
    QLabel* modeLabel = labelWithText(applet, QStringLiteral("Mode Peak Hold"));
    const QString dimCaption = avgCap->styleSheet();
    report("offline captions take the info grid's dimmed style",
           modeLabel && modeLabel->styleSheet() == dimCaption
               && pkCap->styleSheet() == dimCaption && swrCap->styleSheet() == dimCaption,
           dimCaption);

    applet.setConnected(true);
    applet.setDataFlowing(true);

    // 1. Peak Hold, held > peak > average: PK shows the held peak.
    applet.setReading(reading(23.2, 61.0, 93.6, 100, kPeakHold));
    settleLabels(pk, QStringLiteral("93.6 W held peak, of 100 W full scale"));
    report("Peak Hold: AVG value is the average", closeTo(avg->value(), 23.2f),
           QString::number(avg->value()));
    report("Peak Hold: PK value is the held peak", closeTo(pk->value(), 93.6f),
           QString::number(pk->value()));
    report("Peak Hold: PK range is the 100 W full scale", closeTo(gaugeMax(pk), 100.0),
           QString::number(gaugeMax(pk)));
    report("Peak Hold: PK description names the held peak",
           pk->accessibleDescription() == QStringLiteral("93.6 W held peak, of 100 W full scale"),
           pk->accessibleDescription());
    report("Peak Hold: AVG description names the same peak",
           avg->accessibleDescription().contains(QStringLiteral("93.6 W peak")),
           avg->accessibleDescription());
    QLabel* liveMode = labelWithText(applet, QStringLiteral("Mode Peak Hold"));
    report("live captions take the info grid's live style",
           avgCap->styleSheet() != dimCaption && liveMode
               && liveMode->styleSheet() == avgCap->styleSheet()
               && pkCap->styleSheet() == avgCap->styleSheet(),
           avgCap->styleSheet());

    // 2. The same reading in Average mode: PK shows the live peak.
    applet.setReading(reading(23.2, 61.0, 93.6, 100, kAverage));
    settleLabels(pk, QStringLiteral("61.0 W peak, of 100 W full scale"));
    report("Average: PK value is the live peak", closeTo(pk->value(), 61.0f),
           QString::number(pk->value()));
    report("Average: PK range unchanged", closeTo(gaugeMax(pk), 100.0),
           QString::number(gaugeMax(pk)));
    report("Average: PK description drops 'held'",
           pk->accessibleDescription() == QStringLiteral("61.0 W peak, of 100 W full scale"),
           pk->accessibleDescription());

    // 3. A range change: both bars follow the meter's full scale together.
    applet.setReading(reading(23.2, 61.0, 93.6, 1000, kAverage));
    report("1 kW: PK range follows", closeTo(gaugeMax(pk), 1000.0),
           QString::number(gaugeMax(pk)));
    report("1 kW: AVG range follows", closeTo(gaugeMax(avg), 1000.0),
           QString::number(gaugeMax(avg)));
    report("1 kW: PK fill re-maps to 6.1 %", closeTo(pk->filledFraction(), 0.061, 0.002),
           QString::number(pk->filledFraction()));
    report("1 kW: PK value unchanged", closeTo(pk->value(), 61.0f),
           QString::number(pk->value()));

    // 4. Over full scale: PK's number warns, AVG's does not.
    applet.setReading(reading(80.0, 130.0, 0.0, 100, kAverage));
    settleLabels(pk, QStringLiteral("130 W peak, of 100 W full scale"));
    QLabel* pkValue = labelWithText(applet, QStringLiteral("130 W"));
    QLabel* avgValue = labelWithText(applet, QStringLiteral("80.0 W"));
    swrValue = labelWithText(applet, QStringLiteral("1.20"));
    report("over range: PK range back to 100 W", closeTo(gaugeMax(pk), 100.0),
           QString::number(gaugeMax(pk)));
    report("over range: PK and AVG numbers found", pkValue && avgValue && swrValue);
    if (pkValue && avgValue && swrValue) {
        report("over range: PK number styled apart from AVG and SWR",
               pkValue->styleSheet() != avgValue->styleSheet()
                   && avgValue->styleSheet() == swrValue->styleSheet(),
               pkValue->styleSheet());
    }

    // 5. Stalled: the link is up but no reports, so the captions dim.
    applet.setDataFlowing(false);
    report("stalled: captions dim", avgCap->styleSheet() == dimCaption
           && pkCap->styleSheet() == dimCaption && swrCap->styleSheet() == dimCaption,
           avgCap->styleSheet());
    applet.setDataFlowing(true);
    report("flowing again: captions undim", avgCap->styleSheet() != dimCaption);

    // 6. Disconnect: PK clears and keeps its range; the captions dim.
    applet.setReading(reading(23.2, 61.0, 93.6, 1000, kPeakHold));
    applet.setConnected(false);
    report("disconnect: PK value 0", closeTo(pk->value(), 0.0f), QString::number(pk->value()));
    report("disconnect: PK fill 0", closeTo(pk->filledFraction(), 0.0),
           QString::number(pk->filledFraction()));
    report("disconnect: AVG value 0", closeTo(avg->value(), 0.0f), QString::number(avg->value()));
    report("disconnect: PK range stays on the last full scale", closeTo(gaugeMax(pk), 1000.0),
           QString::number(gaugeMax(pk)));
    report("disconnect: captions dim", avgCap->styleSheet() == dimCaption
           && pkCap->styleSheet() == dimCaption && swrCap->styleSheet() == dimCaption);
    report("disconnect: PK description makes no held-peak claim",
           !pk->accessibleDescription().contains(QStringLiteral("held")),
           pk->accessibleDescription());
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile settingsProfile(QStringLiteral("aether-lp500-applet-test"));
    if (!settingsProfile.isValid()) {
        std::printf("[FAIL] create temporary home\n");
        return 1;
    }
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    // HGauge publishes gaugeMax only with automation on; read once per process.
    qputenv("AETHER_AUTOMATION", "1");

    QApplication app(argc, argv);
    run();

    std::printf("\n%d LP-500 applet test(s) failed\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
