#pragma once

#include "ClientCompKnob.h"
#include "ClientCompLimiterButton.h"
#include "ClientCompMeter.h"
#include "ClientCompThresholdFader.h"
#include "ClientLevelMeter.h"
#include "StageLight.h"

class QHBoxLayout;

// The controls of AetherTX's stage pages, drawn in the light of their pictures
// (StageView). Each is the control AetherRX and the docked applets use, with
// its own paintEvent() and nothing else: same values, mouse, keys and
// accessible interface. They declare no Q_OBJECT, so accessibility, the
// automation bridge and CompactMetrics go on seeing the class they know.
namespace AetherSDR {

// How a panel that AetherTX and AetherRX share is drawn.
enum class StageLook {
    Classic,
    Light,
};

class LightKnob final : public ClientCompKnob {
public:
    explicit LightKnob(const QString& label, QWidget* parent = nullptr);

    // Whether the stage runs; a knob of a stage that is off is dormant, and
    // still turns.
    void setLit(bool lit);

    QSize sizeHint() const override { return {80, 76}; }

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    bool m_lit{true};
};

class LightThresholdFader final : public ClientCompThresholdFader {
public:
    explicit LightThresholdFader(QWidget* parent = nullptr);
    void setInputPeakDb(float db) override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    int m_drawnPx{-1};
    int m_calls{0};
};

// The gain reduction, or the output level with the makeup gain's handle on it.
class LightCompMeter final : public ClientCompMeter {
public:
    // The bar's insets are CompView's, so the curve's output axis and the bar
    // are one scale.
    explicit LightCompMeter(Mode mode, QWidget* parent = nullptr);
    // The number under a gain reduction, which the page's picture shows too.
    void setReductionReadout(float db);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void paintReduction(QPainter& p, const stagelight::Palette& c);

    float m_reductionReadout{0.0f};
};

class LightLevelMeter final : public ClientLevelMeter {
public:
    explicit LightLevelMeter(QWidget* parent = nullptr);
    void setPeakDb(float peakDb) override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    int m_drawnPx{-1};
    int m_calls{0};
};

class LightLimiterButton final : public ClientCompLimiterButton {
public:
    using ClientCompLimiterButton::ClientCompLimiterButton;

protected:
    void paintEvent(QPaintEvent* event) override;
};

namespace stagelight {

// For checkable buttons on a page's toolbar.
void styleToggle(QWidget* button);
// A row of knobs that share the page's width.
QHBoxLayout* makeKnobRow();

}  // namespace stagelight

}  // namespace AetherSDR
