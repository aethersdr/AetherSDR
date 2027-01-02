#pragma once

#include "StageView.h"
#include "models/TerrainAnalysisModel.h"

#include <QList>
#include <QString>

#include <array>

namespace AetherSDR {

// The engine does not model the angles below this one well.
inline constexpr std::size_t kTerrainFirstAngle = 3;
static_assert(TerrainPattern::angleDegrees(kTerrainFirstAngle) == 1.0);

// One pattern in the pictures of Terrain Analysis.
struct TerrainCurve {
    QString name;
    TerrainPattern pattern;
    QString colorToken;
    QList<qreal> dashes;  // empty for a solid line: told apart without color
    bool isReference{false};  // level ground, to compare with
};

// The strongest angle a pattern has, of those shown.
[[nodiscard]] std::size_t strongestTerrainAngle(const TerrainPattern& pattern);
// The curves' top gain, rounded up to the next 5 dBi.
[[nodiscard]] double terrainGainTop(const QList<TerrainCurve>& curves);
// 1, 2 or 5 times a power of ten, for about `lines` grid lines.
[[nodiscard]] double terrainGridStep(double range, int lines);

// What Terrain Analysis's two pictures share: the curves, the first of them the
// terrain in use, which moves from one result to the next, and the angle the
// operator reads, set with the mouse or the keys.
class TerrainView : public StageView {
    Q_OBJECT

public:
    explicit TerrainView(QWidget* parent = nullptr);

    void setCurves(const QList<TerrainCurve>& curves);
    // For a result that no longer matches the inputs.
    void setDimmed(bool dimmed);
    void setMarker(std::size_t angle);
    [[nodiscard]] std::size_t marker() const { return m_marker; }
    // What a screen reader says the picture shows.
    void setSummary(const QString& text);
    [[nodiscard]] QString spokenState() const override { return m_summary; }

signals:
    void markerMoved(std::size_t angle);

protected:
    bool advance(qint64 nowMs) override;
    void settle() override;
    [[nodiscard]] bool wantsFrames() const override { return m_gliding; }
    bool takeSettingsChange() override { return false; }
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

    // The takeoff angle under the mouse, in degrees.
    [[nodiscard]] virtual double angleAt(const QPointF& position) const = 0;
    virtual void curvesChanged() {}

    void moveMarker(double degrees);
    [[nodiscard]] const QList<TerrainCurve>& curves() const { return m_curves; }
    // The first curve, on its way to the newest result.
    [[nodiscard]] const std::array<double, TerrainPattern::kAngles>& shown() const { return m_shown; }
    [[nodiscard]] double top() const { return m_top; }
    // 1 for a smooth curve, 0 for one that jumps at every step: its line is
    // drawn thin and without a glow, which would fill the gaps.
    [[nodiscard]] double calm() const;
    [[nodiscard]] double light() const { return m_dimmed ? 0.35 : 1.0; }
    [[nodiscard]] QPen penFor(const TerrainCurve& curve, double width) const;
    // With a dark edge under it, so that it stands out from the light it crosses.
    void drawCurve(QPainter& p, const Palette& c, const TerrainCurve& curve, const QPolygonF& line) const;

private:
    QList<TerrainCurve> m_curves;
    std::array<double, TerrainPattern::kAngles> m_shown{};
    double m_top{20.0};
    bool m_gliding{false};
    bool m_dimmed{false};
    std::size_t m_marker{kTerrainFirstAngle};
    QString m_summary;
};

// Gain against takeoff angle, to read and compare the curves exactly.
class TerrainGainView final : public TerrainView {
    Q_OBJECT

public:
    explicit TerrainGainView(QWidget* parent = nullptr);

    QSize sizeHint() const override { return {640, 190}; }
    QSize minimumSizeHint() const override { return {360, 120}; }

protected:
    [[nodiscard]] double angleAt(const QPointF& position) const override;
    void curvesChanged() override { invalidateStill(); }
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;

private:
    [[nodiscard]] QList<QRectF> legendRects() const;
    [[nodiscard]] QRectF plotRect() const;
    [[nodiscard]] QPointF at(const QRectF& plot, double degrees, double dbi) const;
};

} // namespace AetherSDR
