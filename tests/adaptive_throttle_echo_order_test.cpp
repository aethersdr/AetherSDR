// Socket-free: the adaptive throttle on a backend that shapes display rates
// locally (HL2's real capability record). Such a backend echoes a cap
// synchronously, so the cap must be announced before it is sent, or the echo
// filter takes it for the operator's value and the lift restores the cap
// (#7794). The filter is the production gate MainWindow uses.
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/backends/IRadioBackend.h"
#include "gui/DisplayStatusGate.h"
#include "models/PanadapterModel.h"
#include "models/RadioModel.h"

#include <QCoreApplication>
#include <QList>
#include <QObject>
#include <QSet>
#include <cstdio>
#include <iterator>
#include <memory>

namespace AetherSDR {

class AdaptiveThrottleEchoTestAccess {
public:
    // Drive one tier transition, the call evaluateNetworkQuality() makes.
    static void transition(RadioModel& radio, int fromCap, int toCap)
    {
        if (toCap == 0) {
            radio.m_lastThrottleEngageMs = 0;  // min-dwell elapsed
        }
        radio.applyAdaptiveFrameRate(state(toCap), state(fromCap));
    }

private:
    static RadioModel::NetState state(int cap)
    {
        switch (cap) {
        case 15: return RadioModel::NetState::Good;
        case 8:  return RadioModel::NetState::Fair;
        case 4:  return RadioModel::NetState::Poor;
        default: return RadioModel::NetState::Excellent;
        }
    }
};

} // namespace AetherSDR

using namespace AetherSDR;

namespace {
int failures = 0;
void check(bool ok, const char* message)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", message);
    failures += !ok;
}

class LocalShapingBackend final : public IRadioBackend {
public:
    RadioCapabilities caps;
    RadioCapabilities capabilities() const override { return caps; }
    bool isConnected() const override { return true; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
};

void capEchoNeverBecomesTheOperatorValue()
{
    AppSettings::instance().setValue("AdaptiveThrottleEnabled", "True");
    RadioModel specimen;
    if (!specimen.rebuildBackendForTest(QStringLiteral("hl2"))) {
        check(false, "the hl2 backend is built into this binary");
        return;
    }
    RadioModel radio;
    auto owned = std::make_unique<LocalShapingBackend>();
    LocalShapingBackend* backend = owned.get();
    backend->caps = specimen.backendCapabilities();
    radio.setBackendForTest(std::move(owned), QStringLiteral("hl2"));
    check(radio.shapesDisplayRatesLocally(), "the HL2 record shapes display rates locally");
    emit backend->panCenterBandwidthChanged(QStringLiteral("hl2-pan"), 14.1, 0.384);
    const QString panId = RadioModel::neutralPanIdStringForTest(0);
    PanadapterModel* pan = radio.panadapter(panId);
    check(pan != nullptr, "the pan is published");
    if (!pan) { return; }

    // MainWindow's state: the adaptiveThrottleChanged handler, and the widget
    // values behind the fpsReported / waterfallLineDurationReported filter.
    // These lambdas mirror, and do not exercise, the handler at
    // MainWindow.cpp:2224 and the filters at MainWindow_Wiring.cpp:3758-3781.
    // Both are same-thread (direct) connections; if either becomes queued or
    // gains a step, update this copy, because this test will not notice.
    bool active = false;
    QSet<int> fpsCapsSent;
    QSet<int> wfRatesSent;
    int widgetFps = 0;
    int widgetWf = 0;
    QList<int> unannouncedEchoes;
    QObject::connect(&radio, &RadioModel::adaptiveThrottleChanged, &radio,
                     [&](bool on, int fpsCap) {
        active = on;
        if (on) {
            fpsCapsSent.insert(fpsCap);
            wfRatesSent.insert(radio.adaptiveWfRateForCap(fpsCap));
        } else {
            fpsCapsSent.clear();
            wfRatesSent.clear();
            radio.requestPanDisplayRates(panId, widgetFps, widgetWf);
        }
    });
    QObject::connect(pan, &PanadapterModel::fpsReported, &radio, [&](int fps) {
        if (fps == 15 || fps == 8 || fps == 4) {
            if (!active || !fpsCapsSent.contains(fps)) { unannouncedEchoes.append(fps); }
        }
        if (applyThrottledDisplayReport(active, fpsCapsSent, fps)) { widgetFps = fps; }
    });
    QObject::connect(pan, &PanadapterModel::waterfallLineDurationReported, &radio, [&](int rate) {
        if (applyThrottledDisplayReport(active, wfRatesSent, rate)) { widgetWf = rate; }
    });

    const int operatorFps = 25;
    const int operatorWf = 50;
    check(!QSet<int>({radio.adaptiveWfRateForCap(15), radio.adaptiveWfRateForCap(8),
                      radio.adaptiveWfRateForCap(4)}).contains(operatorWf),
          "the operator's waterfall rate differs from every cap's rate");
    radio.requestPanDisplayRates(panId, operatorFps, operatorWf);
    check(widgetFps == operatorFps && widgetWf == operatorWf,
          "the operator's rates reach the widget unthrottled");

    const int tiers[] = {0, 15, 8, 4, 8, 15};
    for (size_t i = 1; i < std::size(tiers); ++i) {
        AdaptiveThrottleEchoTestAccess::transition(radio, tiers[i - 1], tiers[i]);
        check(pan->fps() == tiers[i], "the pan runs at the current cap");
    }
    check(unannouncedEchoes.isEmpty(), "every cap is announced before its echo arrives");
    if (!unannouncedEchoes.isEmpty()) {
        for (int fps : unannouncedEchoes) { std::printf("  unannounced echo: %d\n", fps); }
    }
    check(widgetFps == operatorFps && widgetWf == operatorWf,
          "no cap echo became the widget's value while throttled");
    if (widgetFps != operatorFps || widgetWf != operatorWf) {
        std::printf("  widget fps=%d wf=%d\n", widgetFps, widgetWf);
    }

    AdaptiveThrottleEchoTestAccess::transition(radio, 15, 0);
    check(!active, "the throttle lifted");
    check(pan->fps() == operatorFps && pan->waterfallLineDuration() == operatorWf,
          "the lift restores the operator's rates to the pan");
    if (pan->fps() != operatorFps || pan->waterfallLineDuration() != operatorWf) {
        std::printf("  pan fps=%d wf=%d\n", pan->fps(), pan->waterfallLineDuration());
    }
    AppSettings::instance().setValue("AdaptiveThrottleEnabled", "False");
}
} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("adaptive-throttle-echo-order"));
    if (!profile.isValid()) { return 1; }
    QCoreApplication app(argc, argv);
    capEchoNeverBecomesTheOperatorValue();
    std::printf("%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
