#pragma once

#include "StageView.h"

#include "core/AgcTCalibrator.h"

namespace AetherSDR {

// The picture on AetherRX's AGC page for the radio's AGC: how loud the noise
// came out at each AGC-T of the last sweep, and the knee. Every dot is a
// measurement; before a sweep there are none, and it says so.
class AgcKneeView final : public StageView {
    Q_OBJECT

public:
    explicit AgcKneeView(QWidget* parent = nullptr);

    void setCurve(const QVector<AgcTCalibrator::Point>& points);
    void setKnee(int value);                // -1: none
    // What the knob stands at, and what to call it.
    void setCurrent(int value, const QString& caption);
    void setSweeping(bool sweeping);

    [[nodiscard]] const QVector<AgcTCalibrator::Point>& curve() const { return m_curve; }
    [[nodiscard]] int knee() const { return m_knee; }

    [[nodiscard]] QString spokenState() const override;
    QSize minimumSizeHint() const override { return {220, 100}; }
    QSize sizeHint() const override { return {420, 190}; }

protected:
    // Nothing here moves with the audio: it is drawn again when told.
    bool advance(qint64) override { return false; }
    void settle() override {}
    bool takeSettingsChange() override { return false; }
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;

private:
    [[nodiscard]] QRectF field() const;
    [[nodiscard]] double xOf(int value) const;
    [[nodiscard]] double yOf(float db) const;

    QVector<AgcTCalibrator::Point> m_curve;
    QString m_caption;
    float m_lowDb{-80.0f};
    float m_highDb{-20.0f};
    int m_knee{-1};
    int m_current{-1};
    bool m_sweeping{false};
};

}  // namespace AetherSDR
