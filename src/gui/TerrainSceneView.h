#pragma once

#include "TerrainGainView.h"

#include <QImage>

#include <vector>

namespace AetherSDR {

// Terrain Analysis's large picture: the ground in front of the antenna, and the
// light the antenna throws over it, brighter and further out at the angles where
// it is stronger. Heights may be drawn larger than distances, but the ground and
// the angles share that stretch: a ray that meets a hill here meets it outside.
// Ground the antenna sees is lit, ground behind a hill is not.
class TerrainSceneView final : public TerrainView {
    Q_OBJECT

public:
    explicit TerrainSceneView(QWidget* parent = nullptr);

    // `heightsFt` are the antennas' heights above the ground under them. A
    // vertical stands `uprightFt` tall on its height; others have 0.
    void setTerrain(const QString& name, const std::vector<TerrainPoint>& profile,
                    const std::vector<double>& heightsFt, double uprightFt, bool metric);
    // Stands where the numbers would, while there are none.
    void setMessage(const QString& text);

    QSize sizeHint() const override { return {640, 320}; }
    QSize minimumSizeHint() const override { return {360, 190}; }

protected:
    [[nodiscard]] double angleAt(const QPointF& position) const override;
    void curvesChanged() override { invalidateStill(); }
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    // Where everything stands at this size.
    struct Place {
        double left{0.0}, right{1.0}, top{0.0}, bottom{1.0};
        double perFoot{1.0};    // along the ground, in pixels
        double stretch{1.0};    // heights against distances
        double lowFt{0.0}, lowY{0.0};
        QPointF origin;         // the antenna, or the middle of a stack
        double reachX{1.0}, reachY{1.0};  // the outermost gain line
    };
    void place();
    [[nodiscard]] double yOf(double heightFt) const;
    // On the ray at `degrees`, `share` of the way to the outermost gain line.
    [[nodiscard]] QPointF onRay(double degrees, double share) const;
    [[nodiscard]] double shareOf(double dbi) const;
    [[nodiscard]] QPolygonF lobe(const std::array<double, TerrainPattern::kAngles>& gains) const;
    void paintSky(QPainter& p, const Palette& c);
    void paintGround(QPainter& p, const Palette& c);
    void paintNumbers(QPainter& p, const Palette& c);

    QString m_name;
    QString m_message;
    std::vector<TerrainPoint> m_profile;
    std::vector<double> m_heights;
    double m_uprightFt{0.0};
    bool m_metric{false};
    Place m_place;
    // The light is worked out pixel by pixel: again only when this changes.
    struct SkyKey {
        std::array<double, TerrainPattern::kAngles> gains{};
        std::array<double, 5> scale{};
        QRgb dim{0}, bright{0};
        bool operator==(const SkyKey&) const = default;
    };
    SkyKey m_skyKey;
    QImage m_sky;
};

} // namespace AetherSDR
