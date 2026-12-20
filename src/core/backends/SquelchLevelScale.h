#pragma once

// Where a slice's squelch level (0..100) opens, on the panadapter's vertical
// axis: offsetDb + dbPerStep * level, read as the pan peak of a steady carrier.
// Published as RadioCapabilities::squelchLevelScale. ABSENT means the backend
// publishes no mapping, so the client draws no SQL line and offers no Auto SQL
// (#6092). Kiwi's server-relative squelch is not described by this record.

#include <QString>
#include <QStringList>

#include <algorithm>
#include <optional>

namespace AetherSDR {

struct SquelchLevelScale {
    double offsetDb = 0.0;
    double dbPerStep = 1.0;
    // Slice modes the mapping holds in; empty means every mode.
    QStringList modes;
    // True only where the pan's noise floor plus a margin lands on the gate the
    // radio applies, so Auto SQL may pick the level from pan bins.
    bool autoSquelch = false;
    // The threshold's unit as the operator reads it; empty means dBm.
    QString unit;
    // True only where this record IS the receiver's squelch, not just a place
    // for its line: SQL exists in `modes` and nowhere else, the client keeps
    // each receiver's manual/Auto intent, and Auto starts from the absolute
    // threshold rather than sending a margin. False keeps the #2504 mode rule
    // and the radio-owned squelch state every other family has.
    bool modesExclusive = false;
    // Auto is computed by the receiver, through requestSliceSquelch, rather
    // than from the display FFT. Observed state returns in SliceDelta.
    bool automaticInEngine = false;
    // False when detector and display use different measurement bandwidths.
    bool spectrumComparable = true;
    // Modes where the receiver control is unavailable, independently of the
    // pan-axis mapping. Empty retains the existing family mode policy.
    QStringList controlUnavailableModes = {};
    // The radio restores a separate SQL state on each mode change. Without
    // such memory the client must undo its own data-mode Off override.
    bool perModeMemory = false;

    bool operator==(const SquelchLevelScale&) const = default;

    [[nodiscard]] bool appliesTo(const QString& mode) const
    {
        return modes.isEmpty() || modes.contains(mode, Qt::CaseInsensitive);
    }

    [[nodiscard]] double thresholdDb(int level) const
    {
        return offsetDb + dbPerStep * static_cast<double>(level);
    }

    // The 1..100 level whose threshold is nearest `db`, rounding halves up.
    [[nodiscard]] int levelForThresholdDb(double db) const
    {
        if (!(dbPerStep > 0.0)) {
            return 1;
        }
        const double steps = std::clamp((db - offsetDb) / dbPerStep, -1.0, 101.0);
        return std::clamp(static_cast<int>(steps + 0.5), 1, 100);
    }
};

// Flex's squelch_level map: -160 + level dBm on the pan axis, every mode, with
// Auto SQL. Families with no measured map of their own publish it too, so their
// line and Auto SQL keep the behaviour they always had (#6127).
[[nodiscard]] inline SquelchLevelScale legacyDbmSquelchScale()
{
    // Explicitly initialize unit: omitting it repeats a Clang warning in
    // translation units built with -Wextra.
    return SquelchLevelScale{-160.0, 1.0, {}, true, {}, false};
}

// The published record as it applies to a slice in `mode`: nullopt when the
// backend published none or the mode is not covered. The line and Auto SQL
// both read this, so neither can outlive the other's gate.
[[nodiscard]] inline std::optional<SquelchLevelScale> squelchScaleForMode(
    const std::optional<SquelchLevelScale>& published, const QString& mode)
{
    if (!published || !published->spectrumComparable || !published->appliesTo(mode)) {
        return std::nullopt;
    }
    return published;
}

// The published record when it is the receiver's own gate (modesExclusive),
// else nullptr.
[[nodiscard]] inline const SquelchLevelScale* exclusiveSquelchScale(
    const std::optional<SquelchLevelScale>& published)
{
    return published && published->modesExclusive ? &*published : nullptr;
}

[[nodiscard]] inline std::optional<SquelchLevelScale> exclusiveSquelchScaleValue(
    const std::optional<SquelchLevelScale>& published)
{
    return published && published->modesExclusive ? published : std::nullopt;
}

[[nodiscard]] inline bool autoSquelchAvailable(const std::optional<SquelchLevelScale>& scale)
{
    return scale && scale->autoSquelch;
}

}  // namespace AetherSDR
