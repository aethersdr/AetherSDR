#pragma once

#include "StageView.h"

#include <QPixmap>

#include <optional>
#include <vector>

namespace AetherSDR {

// The picture on AetherRX's Diversity page without ESC: how strong both antennas
// have been in the last seconds, as the radio's S-meters say, the gap between
// them in the color of the stronger one.
class DiversityLevelsView final : public StageView {
    Q_OBJECT

public:
    struct Level {
        qint64 atMs{0};  // steady_clock
        float firstDbm{0.0f};
        float secondDbm{0.0f};
    };
    struct Side {
        QString antenna;
        QString heard;  // where its sound goes
        bool operator==(const Side&) const = default;
    };
    struct Balance {
        double firstDbm{0.0};   // over the last second
        double secondDbm{0.0};
        double firstShare{0.0};  // of the time measured, in which it was the stronger one
        double secondShare{0.0};  // the rest: neither was
        double seconds{0.0};     // that is
        [[nodiscard]] double leadDb() const { return firstDbm - secondDbm; }
    };
    static constexpr double kEqualDb = 1.0;  // less than this is no lead

    explicit DiversityLevelsView(QWidget* parent = nullptr);

    void setSides(const Side& first, const Side& second);
    void setLevels(std::vector<Level> levels, qint64 spanMs);  // oldest first
    // Stands in the picture while there are no levels.
    void setMessage(const QString& text);
    [[nodiscard]] const std::optional<Balance>& balance() const { return m_balance; }

    [[nodiscard]] QString spokenState() const override;
    QSize minimumSizeHint() const override { return {220, 120}; }
    QSize sizeHint() const override { return {460, 260}; }

protected:
    bool advance(qint64 nowMs) override;
    void changeEvent(QEvent* event) override;
    void settle() override {}
    bool takeSettingsChange() override { return false; }
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;

private:
    [[nodiscard]] QRectF plot() const;
    void weigh();
    void smooth();
    [[nodiscard]] QSizeF curvesSize(const QRectF& plot) const;
    void renderCurves(const Palette& c, const QRectF& plot);
    void paintReadout(QPainter& p, const Palette& c, bool second) const;
    void paintLead(QPainter& p, const Palette& c) const;

    Side m_sides[2];
    QString m_message;
    std::vector<Level> m_levels;
    std::vector<Level> m_line;  // as drawn
    QPixmap m_curves;
    std::optional<Balance> m_balance;
    qint64 m_spanMs{30000};
    qint64 m_weighedMs{0};
    double m_low{-121.0};
    double m_high{-73.0};
};

}  // namespace AetherSDR
