#pragma once

#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QtGlobal>

#include <algorithm>

// Display > Scrollback: whether the waterfall keeps history, and for how long.
// Pure logic, so the default test build reaches it without the widget.

namespace AetherSDR::WaterfallScrollback {

inline constexpr int kMinMinutes = 1;
inline constexpr int kMaxMinutes = 20;
inline constexpr int kDefaultMinutes = 20;

// Hard row limit: 20 minutes at 25 rows per second, the fastest paced rate. A
// faster stream keeps a shorter span rather than more memory.
inline constexpr int kMaxRows = 30000;

struct Settings {
    bool enabled{true};
    int minutes{kDefaultMinutes};
    bool operator==(const Settings&) const = default;
};

inline int clampMinutes(int minutes)
{
    return std::clamp(minutes, kMinMinutes, kMaxMinutes);
}

inline Settings fromJson(const QString& json)
{
    const QJsonObject object = QJsonDocument::fromJson(json.toUtf8()).object();
    Settings settings;
    settings.enabled = object.value(QStringLiteral("enabled"))
                           .toString(QStringLiteral("True"))
        == QLatin1String("True");
    settings.minutes = clampMinutes(
        object.value(QStringLiteral("minutes")).toInt(kDefaultMinutes));
    return settings;
}

inline QString toJson(const Settings& settings)
{
    const QJsonObject object{
        {QStringLiteral("version"), 1},
        {QStringLiteral("enabled"), settings.enabled ? QStringLiteral("True")
                                                     : QStringLiteral("False")},
        {QStringLiteral("minutes"), clampMinutes(settings.minutes)},
    };
    return QString::fromUtf8(
        QJsonDocument(object).toJson(QJsonDocument::Compact));
}

// Rows to keep of `rowCount`, newest first. `timestampForAge(age)` is a row's
// capture time. Rows past the length go, but never one the viewport can show,
// so a slow waterfall still fills the screen.
template <typename TimestampForAge>
int rowsWithinLength(int rowCount, int minimumRows, int minutes,
                     const TimestampForAge& timestampForAge)
{
    if (rowCount <= 0) {
        return 0;
    }
    const qint64 lengthMs = static_cast<qint64>(clampMinutes(minutes)) * 60'000;
    const qint64 newestMs = timestampForAge(0);
    int keep = rowCount;
    while (keep > std::max(1, minimumRows)
           && newestMs - timestampForAge(keep - 1) > lengthMs) {
        --keep;
    }
    return keep;
}

// Rows kept with scrollback off: enough to redraw the waterfall at any height
// this widget can give it, rounded so a small resize changes nothing.
inline int liveRows(int widgetHeight)
{
    constexpr int kStep = 256;
    const int rows = std::clamp(widgetHeight, 1, kMaxRows);
    return std::min(kMaxRows, (rows + kStep - 1) / kStep * kStep);
}

// Rows that become history when scrollback turns on: the ones on screen. The
// rest of the live rows are redraw reserve the operator could not reach.
inline int rowsWhenTurnedOn(int rowCount, int viewportRows)
{
    return std::clamp(viewportRows, 0, std::max(0, rowCount));
}

// Whether a chunk of a ring holds any of the `rowCount` rows starting at
// `newestRow` and running up through the ring.
inline bool ringRowsTouchChunk(int newestRow, int rowCount, int capacityRows,
                               int chunkFirstRow, int chunkRows)
{
    if (rowCount <= 0 || chunkRows <= 0 || capacityRows <= 0) {
        return false;
    }
    const int chunkLastRow = chunkFirstRow + chunkRows - 1;
    const int end = newestRow + std::min(rowCount, capacityRows);  // exclusive
    return (chunkLastRow >= newestRow && chunkFirstRow < end)
        || chunkFirstRow < end - capacityRows;
}

} // namespace AetherSDR::WaterfallScrollback
