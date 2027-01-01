#pragma once

#include "StageView.h"

#include "core/txlinearity/LiveSnapshot.h"

#include <QPointF>
#include <QPolygonF>
#include <QRegion>

#include <vector>

namespace AetherSDR {

// The band around the operator's transmission: the signal between the walls of
// the transmit filter, and the splatter on each side of it. Drawn from a
// txlin::LiveSnapshot and nothing else. Spill over the ARRL two-tone limits is
// red. That is a guide and no verdict: the limits are for two steady tones.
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
    [[nodiscard]] const std::vector<float>& shownDb() const;   // the trace that is painted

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
        double lowHz{-10000.0};
        double highHz{13000.0};
        double filterLowHz{0.0};
        double filterHighHz{0.0};
        double floorDb{-90.0};   // the foot of the scale
        bool filter{false};
        bool others{false};      // another signal was on the port
        bool orders{false};      // the mode has intermodulation to mark

        bool operator==(const Frame&) const = default;
    };
    [[nodiscard]] QRectF plot() const;
    [[nodiscard]] bool hasFigures() const;
    [[nodiscard]] bool isTrusted() const;
    [[nodiscard]] Frame wantedFrame() const;
    [[nodiscard]] QPolygonF outline(const std::vector<float>& db) const;
    void paintOrders(QPainter& p, const Palette& c) const;
    // The two-tone limits: each order's from the end of the one before it, or
    // from the filter, to its own.
    struct Limit {
        double lowHz{0.0};
        double highHz{0.0};
        double db{0.0};
    };
    [[nodiscard]] std::vector<Limit> limits() const;
    void paintLimits(QPainter& p, const Palette& c) const;
    // Where the picture is over them, other stations left out.
    [[nodiscard]] QRegion overLimits() const;
    void paintReadings(QPainter& p, const Palette& c) const;
    void paintHeadline(QPainter& p, const Palette& c) const;

    txlin::LiveSnapshot m_now;
    txlin::LiveSnapshot m_said;   // the figures as printed, four times a second
    Frame m_frame;
};

} // namespace AetherSDR
