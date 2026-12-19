#pragma once

#include <QString>

namespace AetherSDR {

// How favorable a space-weather reading is for HF and VHF. The word on each
// pill or card carries the state; the color repeats it.
enum class PropagationSeverity {
    Unknown,
    Good,
    Improving,
    Fair,
    Unsettled,
    Poor,
    Severe,
};

// The token that marks a reading: the border and tint of its pill, cell or card.
inline QString propagationMarkToken(PropagationSeverity severity)
{
    switch (severity) {
    case PropagationSeverity::Good:
    case PropagationSeverity::Improving:
        return QStringLiteral("color.accent.success");
    case PropagationSeverity::Fair:
    case PropagationSeverity::Unsettled:
        return QStringLiteral("color.accent.warning");
    case PropagationSeverity::Poor:
    case PropagationSeverity::Severe:
        return QStringLiteral("color.accent.danger");
    case PropagationSeverity::Unknown:
        break;
    }
    return QStringLiteral("color.border.strong");
}

// The token for the reading's text. Status colors stay on the marks: the
// light theme's status accents fall below 4.5:1 as text.
inline QString propagationTextToken(PropagationSeverity severity)
{
    return severity == PropagationSeverity::Unknown
        ? QStringLiteral("color.text.secondary")
        : QStringLiteral("color.text.primary");
}

// N0NBH HF band-condition rating.
inline PropagationSeverity bandConditionSeverity(const QString& condition)
{
    if (condition == QLatin1String("Good")) return PropagationSeverity::Good;
    if (condition == QLatin1String("Fair")) return PropagationSeverity::Fair;
    if (condition == QLatin1String("Poor")) return PropagationSeverity::Poor;
    return PropagationSeverity::Unknown;
}

// The alpha of a mark token's tint behind its text.
inline constexpr int kPropagationTintAlpha = 40;

} // namespace AetherSDR
