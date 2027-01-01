#pragma once

#include "StageView.h"

#include "models/DiversityModel.h"

#include <QImage>

#include <deque>
#include <optional>

namespace AetherSDR {

// The picture on AetherRX's Diversity page: every setting ESC has, colored by
// what it would have gained over the first antenna in the last seconds, with
// the one in use on it, and beside it the last minute. All of it is calculated
// from the IQ of both antennas; what isn't known is not drawn.
class DiversityView final : public StageView {
    Q_OBJECT

public:
    using Sample = DiversityModel::Sample;

    explicit DiversityView(QWidget* parent = nullptr);

    void setAntennas(const QString& first, const QString& second);
    void setSamples(const std::deque<std::optional<Sample>>& history,
                    const std::optional<Sample>& latest);
    // What ESC is set to, and whether the sound is made with it.
    void setSetting(double phaseRad, double gain, bool inUse);
    // Stands where the map would, while there is none.
    void setMessage(const QString& text);

    // What is heard against the better of both antennas alone.
    [[nodiscard]] std::optional<double> gainDb() const;
    [[nodiscard]] bool hasMap() const { return !m_map.isNull(); }
    [[nodiscard]] QPointF dot() const;  // the setting's place, in the widget

    [[nodiscard]] QString spokenState() const override;
    QSize minimumSizeHint() const override { return {220, 120}; }
    QSize sizeHint() const override { return {460, 260}; }

protected:
    // Drawn again when told.
    bool advance(qint64) override { return false; }
    void settle() override {}
    bool takeSettingsChange() override { return false; }
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;
    void changeEvent(QEvent* event) override;

private:
    [[nodiscard]] QRectF disc() const;
    [[nodiscard]] QRectF side() const;  // empty if there is no room
    [[nodiscard]] QPointF at(double phaseRad, double gain) const;
    void colorMap(const Palette& c);
    void paintHistory(QPainter& p, const Palette& c, const QRectF& r);

    QString m_first;
    QString m_second;
    QString m_message;
    std::deque<std::optional<Sample>> m_history;
    std::optional<Sample> m_latest;
    double m_phase{0.0};
    double m_gain{0.0};
    bool m_inUse{false};
    QImage m_map;
};

}  // namespace AetherSDR
