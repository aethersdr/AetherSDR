#pragma once

#include "ClientCompKnob.h"
#include "ClientCompLimiterButton.h"
#include "ClientCompMeter.h"
#include "ClientCompThresholdFader.h"
#include "ClientLevelMeter.h"
#include "StageLight.h"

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
    // The page's main control: as large as it is given room, its value in the
    // middle and its name in the ring's gap.
    void setMain();

    QSize sizeHint() const override { return m_main ? QSize(124, 124) : QSize(80, 76); }

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void placeValue();

    bool m_lit{true};
    bool m_main{false};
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
    // As an operator would, within the range.
    void setGain(float db) { commitMakeup(db); }
    [[nodiscard]] float lowestGainDb() const { return m_makeupMinDb; }
    [[nodiscard]] float highestGainDb() const { return m_makeupMaxDb; }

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

// A level's handle across an upright track.
void drawHandle(QPainter& p, const Palette& c, double x, double y, bool focused);
// One tick of an upright scale, its number beside it.
void drawTick(QPainter& p, const Palette& c, double y, double textLeft, double textWidth,
              Qt::Alignment align, const QString& text, double lineFrom, double lineTo);

// For checkable buttons on a page's toolbar.
void styleToggle(QWidget* button);
// The same as a row of narrow chips. `on` names the theme token that lights a
// checked one.
void styleChip(QWidget* button, const QString& on = QStringLiteral("color.canon.cyan"));
// A chip that only shows a state: quiet, or lit in `on`.
void styleLamp(QWidget* lamp, bool lit, const QString& on);
// For a number field.
void styleField(QWidget* field);
// The app's slider style with a visible keyboard focus.
void styleSlider(QWidget* slider);

}  // namespace stagelight

}  // namespace AetherSDR
