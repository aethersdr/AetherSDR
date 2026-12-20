#include "gui/HealthApplet.h"
#include "models/MeterModel.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QLabel>
#include <QMetaObject>
#include <QThread>
#include <QTimer>

#include <cmath>
#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void report(const char* name, bool ok, const QString& detail = QString())
{
    std::printf("%s %-58s %s\n",
                ok ? "[ OK ]" : "[FAIL]",
                name,
                qPrintable(detail));
    if (!ok) {
        ++g_failed;
    }
}

void processEventsFor(int milliseconds)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds) {
        QApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
}

qint16 rawMeterValue(float value)
{
    return static_cast<qint16>(std::lround(value * 128.0f));
}

MeterDef txMeter(int index, const QString& name, const QString& unit)
{
    MeterDef def;
    def.index = index;
    def.source = QStringLiteral("TX-");
    def.sourceIndex = 8;
    def.name = name;
    def.unit = unit;
    return def;
}

void defineTxMeters(MeterModel& model)
{
    model.defineMeter(txMeter(1, QStringLiteral("FWDPWR"), QStringLiteral("dBm")));
    model.defineMeter(txMeter(2, QStringLiteral("SWR"), QStringLiteral("SWR")));
}

void sendMeters(MeterModel& model, float powerWatts, float swr)
{
    const float powerDbm = 10.0f * std::log10(std::max(powerWatts, 0.000001f) * 1000.0f);
    model.updateValues({1, 2}, {rawMeterValue(powerDbm), rawMeterValue(swr)});
}

QLabel* healthStatusLabel(HealthApplet& applet)
{
    const QList<QLabel*> labels = applet.findChildren<QLabel*>();
    for (QLabel* label : labels) {
        if (label->toolTip().startsWith(QStringLiteral("Overall antenna health state"))) {
            return label;
        }
    }
    return nullptr;
}

QString statusText(HealthApplet& applet)
{
    QLabel* label = healthStatusLabel(applet);
    return label ? label->text() : QStringLiteral("<missing>");
}

void testUnkeyTransientDoesNotLatchWarning()
{
    MeterModel model;
    defineTxMeters(model);
    HealthApplet applet;
    applet.setMeterModel(&model);
    applet.show();

    sendMeters(model, 25.0f, 1.10f);
    processEventsFor(350);
    report("stable dummy-load sample is healthy",
           statusText(applet) == QStringLiteral("OK"), statusText(applet));

    // 0.001 W is what a radio with no carrier reports: 0 dBm through
    // 10^(dBm/10)/1000. MeterModel snaps the display power to zero there rather
    // than decaying towards it (#4540), so the applet correctly stops calling
    // the sample active and parks at IDLE. The SWR riding that packet is not
    // physically meaningful, and what this case guards is that it cannot latch
    // a WATCH or GROUND? verdict on the way out — IDLE proves that, since a
    // warning state would have to have qualified on power first.
    //
    // Before #4540 the smoothed power lingered for ~3 s after unkey, which kept
    // the sample active and left the pill reading OK; the guard was written
    // against that behaviour. The no-false-warning intent is unchanged.
    sendMeters(model, 0.001f, 3.50f);
    processEventsFor(320);  // headroom over the 4-frame settle for loaded runners
    report("unkey SWR transient does not latch HLTH warning",
           statusText(applet) == QStringLiteral("IDLE"), statusText(applet));
}

void testKeyTransientDoesNotPoisonBaseline()
{
    MeterModel model;
    defineTxMeters(model);
    HealthApplet applet;
    applet.setMeterModel(&model);
    applet.show();

    sendMeters(model, 1.0f, 3.50f);
    processEventsFor(60);
    sendMeters(model, 25.0f, 1.10f);
    processEventsFor(420);

    report("key-up SWR transient does not poison baseline",
           statusText(applet) == QStringLiteral("OK"), statusText(applet));
}

void testIntermittentSwrOutliersDoNotLatchWarning()
{
    MeterModel model;
    defineTxMeters(model);
    HealthApplet applet;
    applet.setMeterModel(&model);
    applet.show();

    const float noisyDummyLoadSamples[] = {
        1.00f, 1.79f, 1.00f, 1.59f, 1.00f, 1.00f, 1.31f, 1.00f,
    };
    for (float swr : noisyDummyLoadSamples) {
        sendMeters(model, 1.4f, swr);
        processEventsFor(70);
    }

    report("intermittent low-power SWR outliers do not latch warning",
           statusText(applet) == QStringLiteral("OK"), statusText(applet));
}

void testSustainedHighSwrStillWarnsAtLowPower()
{
    MeterModel model;
    defineTxMeters(model);
    HealthApplet applet;
    applet.setMeterModel(&model);
    applet.show();

    for (int i = 0; i < 6; ++i) {
        sendMeters(model, 1.0f, 3.00f);
        processEventsFor(70);
    }
    processEventsFor(350);

    report("sustained high SWR still warns at one watt",
           statusText(applet) == QStringLiteral("GROUND?"), statusText(applet));
}

void testRadioPowerStraddlesActiveThreshold()
{
    MeterModel model;
    defineTxMeters(model);
    HealthApplet applet;
    applet.setMeterModel(&model);
    applet.show();

    // Drive exactly two 50 ms frames per slow radio sample, even on a busy runner.
    QTimer* tick = applet.findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
    if (!tick || tick->interval() != 50) {
        report("HLTH frame timer is available", false);
        return;
    }
    tick->stop();
    const auto advance = [tick]() {
        return QMetaObject::invokeMethod(tick, "timeout", Qt::DirectConnection)
            && QMetaObject::invokeMethod(tick, "timeout", Qt::DirectConnection);
    };

    // Each low sample is below the instantaneous SWR threshold. Admit the
    // highs only, without restarting the settle window on every low sample.
    for (int i = 0; i < 17; ++i) {
        if (i > 0) {
            QThread::msleep(100);
        }
        const bool high = i % 2 == 0;
        sendMeters(model, high ? 0.76f : 0.74f, high ? 3.0f : 1.0f);
        if (!advance()) {
            report("HLTH frames advance", false);
            return;
        }
        if (i == 6) {
            report("four qualifying ratios cannot satisfy the five-sample quorum",
                   statusText(applet) == QStringLiteral("OK"), statusText(applet));
        }
    }
    report("HLTH warns across repeated 0.75 W threshold crossings",
           statusText(applet) == QStringLiteral("GROUND?"), statusText(applet));
    sendMeters(model, 0.001f, 3.5f);
    const bool advanced = advance();
    report("unkey immediately ends a qualified warning",
           advanced && statusText(applet) == QStringLiteral("IDLE"), statusText(applet));
}

} // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);

    testUnkeyTransientDoesNotLatchWarning();
    testKeyTransientDoesNotPoisonBaseline();
    testIntermittentSwrOutliersDoNotLatchWarning();
    testSustainedHighSwrStillWarnsAtLowPower();
    testRadioPowerStraddlesActiveThreshold();

    std::printf("\n%d health applet test(s) failed\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
