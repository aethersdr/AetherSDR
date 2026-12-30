#pragma once

#include "StageView.h"

#include "core/txlinearity/LiveSnapshot.h"

#include <QPointF>
#include <QPolygonF>

#include <vector>

namespace AetherSDR {

// The operator's own signal between the walls of the transmit filter, and what
// spills over them on each side. Drawn from a txlin::LiveSnapshot and nothing
// else. The spill is shown and never judged: it has one color at any level,
// because no published limit fits speech.
// AetherTX's own output is audio, and its frequencies are spaced as on the
// other stages. The radio's output lies on both sides of the carrier, where
// there are no octaves: that one is spaced evenly in Hz.
class TxLinearityLiveView : public StageView
{
    Q_OBJECT
public:
    explicit TxLinearityLiveView(QWidget* parent = nullptr);
    // True when the printed figures were renewed: everything that is read,
    // here and beside the picture, comes from said().
    bool setSnapshot(const txlin::LiveSnapshot& snapshot);
    const txlin::LiveSnapshot& said() const { return m_said; }

    [[nodiscard]] QString spokenState() const override;

    QSize minimumSizeHint() const override { return {180, 130}; }
    QSize sizeHint() const override { return {480, 220}; }

    // Where the picture puts things.
    [[nodiscard]] double xFor(double hz) const;
    [[nodiscard]] double yFor(double db) const;
    // The state in a few words, over the picture; empty while it speaks for
    // itself.
    [[nodiscard]] QString headline() const;

protected:
    bool advance(qint64 nowMs) override;
    void settle() override {}
    bool takeSettingsChange() override;
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;

private:
    // What the still part depends on.
    struct Frame {
        double lowHz{-5000.0};
        double highHz{8000.0};
        double filterLowHz{0.0};
        double filterHighHz{0.0};
        double floorDb{-90.0};   // the foot of the scale
        bool filter{false};
        bool octaves{false};     // audio: evenly spaced in octaves, as on the EQ
        bool others{false};      // another signal was on the port

        bool operator==(const Frame&) const = default;
    };
    [[nodiscard]] QRectF plot() const;
    [[nodiscard]] bool hasFigures() const;
    [[nodiscard]] bool isTrusted() const;
    [[nodiscard]] Frame wantedFrame() const;
    [[nodiscard]] QPolygonF outline(const std::vector<float>& db) const;
    void paintReadings(QPainter& p, const Palette& c) const;
    void paintHeadline(QPainter& p, const Palette& c) const;

    txlin::LiveSnapshot m_now;
    txlin::LiveSnapshot m_said;   // the figures as printed, four times a second
    Frame m_frame;
};

} // namespace AetherSDR
