#pragma once

#include "StageView.h"

#include <array>
#include <cstdint>

namespace AetherSDR {

class ClientFinalLimiter;

// The final limiter's picture: the peaks of the last seconds passing under the
// ceiling, which lies across them like a horizon. What leaves for the radio
// presses against it from below; what the limiter held back glows above it.
//
// The ceiling can be dragged. The page's meter beside the picture has the same
// scale and carries the ceiling's handle.
class OutputView : public StageView {
    Q_OBJECT

public:
    explicit OutputView(QWidget* parent = nullptr);

    void setLimiter(ClientFinalLimiter* limiter);

    // Where a level stands between silence (0) and the field's top (1). The
    // scale opens toward the top, where the ceiling is: it follows the square
    // root of the amplitude.
    static double heightOf(double db);
    static constexpr double kTopDb = 5.0;  // a peak can come in over 0 dBFS
    static constexpr int kFieldTop = 4;
    static constexpr int kBottomInset = 18;

    [[nodiscard]] QString spokenState() const override;
    QSize sizeHint() const override { return {420, 190}; }

signals:
    void ceilingChanged(float db);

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
    static constexpr int kColumns = 160;
    static constexpr int kHopsPerColumn = 5;  // 25 ms: four seconds in all

    // The peaks of 25 ms, as heights in the field.
    struct Column {
        float out{0.0f};
        float in{0.0f};
        float ceiling{0.0f};
        bool held{false};
    };

    [[nodiscard]] QRectF plot() const;
    [[nodiscard]] double yOf(double height) const;
    // Column `i`, 0 the oldest.
    [[nodiscard]] const Column& column(int i) const;
    [[nodiscard]] double xOf(double i) const;
    [[nodiscard]] bool overCeiling(const QPointF& pos) const;

    ClientFinalLimiter* m_limiter{nullptr};
    float m_ceilingDb{-0.5f};

    std::uint32_t m_hops{0};
    qint64 m_flowMs{0};      // when audio last came
    std::array<Column, kColumns> m_columns{};
    int m_newest{kColumns - 1};
    int m_inNewest{0};       // hops in the newest column
    int m_quietColumns{kColumns};
    float m_level{0.0f};     // out, now, as a height
    float m_heldDb{0.0f};    // held back now, 0 or more
    float m_deepestDb{0.0f};
    float m_shownDb{0.0f};   // the reading
    float m_loudestDb{-120.0f};
    float m_peakDb{-120.0f};
    qint64 m_shownMs{0};
    bool m_drag{false};
};

}  // namespace AetherSDR
