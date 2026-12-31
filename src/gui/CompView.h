#pragma once

#include "StageView.h"

#include <array>
#include <cstdint>

namespace AetherSDR {

class ClientComp;

// The compressor's picture: its curve as a line of light over the input level,
// output level upward. The voice rides on it where the detector stands; the
// wedge between the curve and the straight line it left is the gain reduction,
// its arcs spreading from the knee and fading behind the voice.
//
// Under the curve lie two bars on one scale from quiet to loud: the range the
// voice covered over the last seconds going in, and coming out. The part over
// the threshold is lit, and the light between the bars narrows from one to the
// other as the compressor squeezes it. A dot in each marks this moment.
//
// The threshold's guide line and the knee's ring can be dragged, as on
// ClientCompEditorCanvas.
class CompView : public StageView {
    Q_OBJECT

public:
    explicit CompView(QWidget* parent = nullptr);

    void setComp(ClientComp* comp);

    // The plot's bottom inset, so that the meters beside it line up.
    static constexpr int kBottomInset = 32;

    // Output level for a steady input level: the curve, Makeup, what Drive
    // adds back and the limiter, as ClientComp::process() applies them.
    [[nodiscard]] double outputDb(double inputDb) const;

    // What the curve took out: now, and at its deepest since the last reading,
    // which is the number shown. 0 or more. The page's GR meter shows the same.
    [[nodiscard]] float reductionDb() const { return m_reductionDb; }
    [[nodiscard]] float shownReductionDb() const { return m_shownDb; }
    // How far the voice's part over the threshold reaches, in dB: going in, or
    // coming out.
    [[nodiscard]] float loudSpanDb(bool output) const;

    [[nodiscard]] QString spokenState() const override;
    QSize sizeHint() const override { return {420, 280}; }

signals:
    void thresholdChanged(float db);
    void ratioChanged(float ratio);

protected:
    bool advance(qint64 nowMs) override;
    void settle() override;
    bool takeSettingsChange() override;
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;

    bool event(QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    static constexpr double kMinDb = -60.0;
    static constexpr double kMaxDb = 0.0;
    static constexpr int kBins = 60;  // one per dB
    static constexpr int kTrail = 18;

    enum class Drag { None, Threshold, Ratio };

    struct Settings {
        float thresholdDb{-18.0f};
        float ratio{3.0f};
        float kneeDb{6.0f};
        float makeupDb{0.0f};
        float driveDb{0.0f};
        float ceilingDb{-1.0f};
        bool limiter{true};
        bool operator==(const Settings&) const = default;
    };
    using Bins = std::array<float, kBins>;
    // From the quiet to the loud end of the voice, in dB.
    struct Range {
        float quiet{-60.0f};
        float loud{-60.0f};
    };

    [[nodiscard]] QRectF plot() const;
    [[nodiscard]] QPointF at(double inputDb, double levelDb) const;
    [[nodiscard]] double curveDb(double inputDb) const;  // without the limiter
    [[nodiscard]] double liftDb() const;                 // Makeup and Drive
    [[nodiscard]] QPointF kneeStart() const;             // in dB, both axes
    [[nodiscard]] QPointF ratioHandle() const;
    [[nodiscard]] QPolygonF line(double fromDb, double toDb) const;
    // The arc at `radiusDb` around the knee, from the straight line to the curve.
    [[nodiscard]] QPolygonF arc(double radiusDb) const;
    [[nodiscard]] bool overThreshold(const QPointF& pos) const;
    [[nodiscard]] bool overRatio(const QPointF& pos) const;
    static void addLevel(Bins& bins, float db);
    static Range rangeOf(const Bins& bins);
    // The bar of the voice going in, or coming out.
    [[nodiscard]] QRectF bar(bool output) const;
    // Every row with its label.
    [[nodiscard]] QRectF bars() const;
    void drawBars(QPainter& p, const Palette& c) const;
    void drawBarLabels(QPainter& p, const Palette& c) const;

    ClientComp* m_comp{nullptr};
    Settings m_set;

    std::uint32_t m_hops{0};
    qint64 m_lastVoiceMs{-1};
    bool m_curveOn{false};
    float m_level{-60.0f};      // the detector, on the input axis
    float m_reductionDb{0.0f};  // what process() applied, 0 or more
    float m_deepestDb{0.0f};    // since the last reading
    float m_shownDb{0.0f};      // the reading
    float m_peakDb{0.0f};       // and its recent highest
    float m_outputDb{-60.0f};
    float m_limiterDb{0.0f};
    qint64 m_shownMs{0};
    qint64 m_peakMs{0};
    Bins m_in{};
    Bins m_out{};
    Range m_inRange;
    Range m_outRange;
    float m_heard{0.0f};        // how much of the last seconds was voice, 0..1
    std::array<float, kTrail> m_trail{};  // radii in dB, 0 for none
    int m_trailAt{0};

    Drag m_drag{Drag::None};
    double m_dragY{0.0};
    float m_dragRatio{1.0f};
};

}  // namespace AetherSDR
