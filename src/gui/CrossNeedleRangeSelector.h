#pragma once

#include <QVector>
#include <QtGlobal>

namespace AetherSDR {

// Range switch for the cross-needle power/SWR meter (#6433). It picks the
// range from the measured power on both needles, so the crossing clears the
// face's lower mask and the reflected needle stays off its end stop. The
// policy (ceiling, thresholds, hold, signal floor) and its measurements are
// D4 in docs/cross-needle-meter-math.md. Pure state: time is passed in.
class CrossNeedleRangeSelector {
  public:
    static constexpr double kUpRangeFraction = 0.95;
    static constexpr double kDownRangeHeadroom = 0.90;
    static constexpr qint64 kDownRangeHoldMs = 1500;
    static constexpr double kSignalFloorWatts = 0.5;

    CrossNeedleRangeSelector();
    CrossNeedleRangeSelector(QVector<double> ladder, double forwardFullScaleWatts);

    double multiplier() const;
    double ceilingMultiplier() const;
    const QVector<double> &ladder() const { return m_ladder; }
    bool holdPending() const { return m_holdStartMs >= 0; }
    // How long a down-range waits; kDownRangeHoldMs unless set. Setting it
    // cancels any pending hold, so no hold runs under two lengths. At least
    // 1 ms.
    qint64 holdMs() const { return m_holdMs; }
    void setHoldMs(qint64 holdMs);
    // Milliseconds until a pending down-range is due at nowMs; 0 when due or
    // when no hold is pending.
    qint64 holdRemainingMs(qint64 nowMs) const;

    // Returns true when the active range changed. Re-asserting an unchanged
    // ceiling is a no-op and leaves a pending down-range running.
    bool setCeiling(int maxWatts, bool amplifierActive);
    // reflectedDemandWatts is the reflected power in forward units (reflected x
    // forward full scale / reflected full scale); 0 ranges on forward power
    // alone. The forward sample alone decides whether the sample carries
    // information (kSignalFloorWatts).
    bool observe(double forwardWatts, qint64 nowMs) { return observe(forwardWatts, 0.0, nowMs); }
    bool observe(double forwardWatts, double reflectedDemandWatts, qint64 nowMs);
    void cancelHold();

  private:
    // Smallest range index up to `limit` whose full scale, times headroom,
    // holds `watts`; `limit` when none does.
    int fittingIndex(double watts, double headroom, int limit) const;
    // The range both needles need at this headroom: forward capped at the
    // ceiling, reflected demand at the top of the ladder.
    int neededIndex(double forwardWatts, double reflectedDemandWatts, double headroom) const;
    double fullScaleAt(int index) const;

    QVector<double> m_ladder;
    double m_forwardFullScaleWatts{20.0};
    int m_index{0};
    int m_ceilingIndex{0};
    bool m_observed{false};
    qint64 m_holdMs{kDownRangeHoldMs};
    qint64 m_holdStartMs{-1};
    int m_holdIndex{-1};
};

} // namespace AetherSDR
