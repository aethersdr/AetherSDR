#pragma once

#include <QWidget>

#include <vector>

class QSpinBox;

namespace AetherSDR {

// The antennas on their mast, beside Terrain Analysis's picture: drag one to
// change its height. The height knobs do the same with the keys.
class TerrainMast final : public QWidget {
    Q_OBJECT

public:
    struct Antenna {
        int id{0};
        double heightFt{0.0};
        bool reversed{false};
    };

    explicit TerrainMast(QWidget* parent = nullptr);

    void setAntennas(const std::vector<Antenna>& antennas, bool metric);

    QSize sizeHint() const override { return {64, 320}; }

signals:
    void heightDragged(int id, double heightFt);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    [[nodiscard]] double yOf(double heightFt) const;
    [[nodiscard]] double fullScale() const;  // in the units shown
    void drag(double y);

    std::vector<Antenna> m_antennas;
    bool m_metric{false};
    double m_scale{100.0};  // the mast's top, in the units shown
    int m_dragging{-1};
};

// The bearing as a compass: turn it, or type in the field at its middle, which
// is an ordinary number field for the keys, a screen reader and the bridge.
class TerrainCompass final : public QWidget {
    Q_OBJECT

public:
    explicit TerrainCompass(QWidget* parent = nullptr);

    [[nodiscard]] QSpinBox* field() const { return m_field; }

    QSize sizeHint() const override { return {158, 158}; }
    QSize minimumSizeHint() const override { return {120, 120}; }

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;

private:
    [[nodiscard]] QRectF dial() const;
    void turnTo(const QPointF& position);

    QSpinBox* m_field{nullptr};
};

} // namespace AetherSDR
