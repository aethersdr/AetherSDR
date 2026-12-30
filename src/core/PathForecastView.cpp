#include "PathForecastView.h"

#include "CtyDatParser.h"
#include "MaidenheadLocator.h"

#include <QDateTime>
#include <QDir>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <QTimeZone>

#include <algorithm>
#include <cmath>
#include <limits>

namespace AetherSDR {

namespace {

// Kp in thirds to ap, as published by GFZ Potsdam.
constexpr std::array<int, 28> kApOfKpThirds{0,  2,  3,  4,  5,  6,  7,   9,   12,  15,
                                            18, 22, 27, 32, 39, 48, 56,  67,  80,  94,
                                            111, 132, 154, 179, 207, 236, 300, 400};
constexpr double kMaxAp = 400.0;
constexpr double kMaxFlux = 1000.0;

constexpr double kNearCenterKm = 400.0;
constexpr double kClearlyNearest = 2.5;

QDateTime utc(qint64 hour)
{
    return QDateTime::fromSecsSinceEpoch(hour * 3600, QTimeZone::UTC);
}

} // namespace

bool PathForecastConditions::operator==(const PathForecastConditions& other) const
{
    return solar.f107 == other.solar.f107 && solar.dailyAp == other.solar.dailyAp
        && solar.ap3h == other.solar.ap3h && f107Known == other.f107Known
        && dailyApKnown == other.dailyApKnown && latestK == other.latestK;
}

PathForecastConditions PathForecastConditions::from(const PropForecast& current, bool polling,
                                                    const PropForecastDetail& detail)
{
    PathForecastConditions found;
    const int flux = polling && current.sfi > 0 ? current.sfi : detail.solarFlux10cm;
    if (flux > 0 && flux <= kMaxFlux) {
        found.solar.f107 = flux;
        found.f107Known = true;
    }
    if (polling && current.aIndex >= 0 && current.aIndex <= kMaxAp) {
        found.solar.dailyAp = current.aIndex;
        found.dailyApKnown = true;
    }
    if (polling && current.kIndex >= 0.0 && current.kIndex <= 9.0) {
        found.latestK = current.kIndex;
        found.solar.ap3h = kApOfKpThirds[static_cast<size_t>(std::lround(current.kIndex * 3.0))];
    }
    return found;
}

PathForecastLearning PathForecastLearning::from(const PathForecastHistory& history,
                                                const PathReportFile& file, qint64 issueHour,
                                                bool collecting)
{
    QSet<qint64> days;
    qint64 newest = 0;
    for (const PathForecastHistory::AirHour& air : history.airHours) {
        days.insert((issueHour - 1 - air.hour) / 24);
        newest = std::max(newest, air.hour);
    }
    return {collecting, static_cast<int>(history.reports.size()), static_cast<int>(days.size()),
            newest, true, file};
}

PathForecastTable::Opening PathForecastTable::best() const
{
    Opening best;
    best.chance = -1.0;
    for (int band = 0; band < kBands; ++band) {
        for (int hour = 0; hour < kHours; ++hour) {
            if (chance[band][hour] > best.chance) {
                best = {band, hour, hour, hour, chance[band][hour]};
            }
        }
    }
    const double limit = best.chance * kOpeningShare;
    while (best.firstHour > 0 && chance[best.band][best.firstHour - 1] >= limit) {
        --best.firstHour;
    }
    while (best.lastHour < kHours - 1 && chance[best.band][best.lastHour + 1] >= limit) {
        ++best.lastHour;
    }
    return best;
}

std::optional<PathForecastTable> PathForecastTable::forDestination(
    const PathForecast& forecast, const PathForecastPosition& place, qint64 firstHour,
    const std::atomic_bool* cancel)
{
    const PathForecastArea area =
        forecast.areaTable(place.lat, place.lon, firstHour, kHours, cancel);
    if (area.values.size() != kBands * kHours) {
        return std::nullopt;
    }
    PathForecastTable table;
    table.place = place;
    table.receivers = area.receivers;
    table.firstHour = firstHour;
    for (int band = 0; band < kBands; ++band) {
        for (int hour = 0; hour < kHours; ++hour) {
            table.chance[band][hour] = area.values.at(band * kHours + hour).chance;
        }
    }
    return table;
}

QString PathForecastText::Headline::plain() const
{
    return when.isEmpty() ? what : what + QStringLiteral(", ") + when;
}

QString PathForecastText::band(int row)
{
    return tr("%1 m").arg(PathForecast::kBandMeters[static_cast<size_t>(row)]);
}

QString PathForecastText::hour(qint64 hour)
{
    return utc(hour).toString(QStringLiteral("HH:00"));
}

QString PathForecastText::percent(double chance)
{
    return chance < kLowestPercent ? tr("under 1%") : tr("%1%").arg(std::lround(chance * 100.0));
}

QString PathForecastText::cell(int row, qint64 hour, std::optional<double> chance)
{
    const QString when = tr("%1, %2 UTC").arg(band(row), PathForecastText::hour(hour));
    return chance ? tr("%1, %2").arg(when, percent(*chance)) : when;
}

PathForecastText::Headline PathForecastText::headline(const PathForecastTable& table,
                                                      const QString& place)
{
    const PathForecastTable::Opening best = table.best();
    if (best.chance < PathForecastTable::kLowestOpening) {
        const QString limit = percent(PathForecastTable::kLowestOpening);
        const QString chance = percent(best.chance);
        return {tr("No good opening to %1").arg(place),
                tr("best is %1, %2 at %3 UTC")
                    .arg(chance == limit ? tr("under %1").arg(limit) : chance, band(best.band),
                         hour(table.firstHour + best.peakHour))};
    }
    const QString what = tr("%1 is best to %2").arg(band(best.band), place);
    const QString upTo = percent(best.chance);
    if (best.firstHour == 0 && best.lastHour == PathForecastTable::kHours - 1) {
        return {what, tr("all day, up to %1").arg(upTo)};
    }
    return {what, tr("%1–%2 UTC, up to %3")
                      .arg(hour(table.firstHour + best.firstHour),
                           hour(table.firstHour + best.lastHour + 1), upTo)};
}

QString PathForecastText::problem(PathForecastState state, const QString& weightsPath)
{
    switch (state) {
    case PathForecastState::NoWeights:
        return tr("The forecast file is not installed, so there is no forecast. "
                  "It belongs at %1.")
            .arg(QDir::toNativeSeparators(weightsPath));
    case PathForecastState::WrongWeights:
        return tr("The forecast file is damaged or made for another version of AetherSDR, so it "
                  "is not used. Replace %1.")
            .arg(QDir::toNativeSeparators(weightsPath));
    case PathForecastState::NoStation:
        return tr("The map does not know where your station is. Enter your grid under WSPR beacon, "
                  "or connect a radio with GPS.");
    case PathForecastState::Calculating:
        return tr("Calculating the forecast…");
    case PathForecastState::NoDestination:
        return tr("Click the map, or enter a destination, to see the chance for every band and "
                  "hour.");
    case PathForecastState::TooClose:
        return tr("That place is within %1 km of you. The forecast covers longer paths only.")
            .arg(static_cast<int>(PathForecastHistory::kMinDistanceKm));
    case PathForecastState::Off:
    case PathForecastState::Ready:
        break;
    }
    return {};
}

QString PathForecastText::file(const PathReportFile& file)
{
    switch (file.state) {
    case PathReportFile::State::Damaged: {
        const QString what = tr("Your saved report history is damaged and is not used.");
        const QString kept = file.keptAs.isEmpty()
            ? tr("The file is left as it is.")
            : tr("The file is kept as %1, and a new history was started.").arg(file.keptAs);
        return what + QLatin1Char(' ') + kept
            + (file.saveFailed ? QLatin1Char(' ') + tr("New reports could not be saved.")
                               : QString());
    }
    case PathReportFile::State::Unreadable:
        return tr("Your saved report history could not be read. The file is left as it is, and "
                  "new reports are not saved.");
    case PathReportFile::State::Newer:
        return tr("Your saved report history is from a newer version of AetherSDR. The file is "
                  "left as it is, and new reports are not saved.");
    case PathReportFile::State::Good:
        break;
    }
    return file.saveFailed ? tr("New reports could not be saved.") : QString();
}

QString PathForecastText::learning(const PathForecastLearning& learning, qint64 issueHour)
{
    if (!learning.read) {
        return {};
    }
    const QString file = PathForecastText::file(learning.file);
    if (learning.days == 0) {
        return file.isEmpty()
            ? tr("General forecast, not yet learned from your station: no reports of your signal "
                 "are saved yet.")
            : tr("General forecast, not learned from your station.") + QLatin1Char(' ') + file;
    }
    const qint64 age = issueHour - learning.newestHour;
    const QString latest = age <= 1 ? tr("in the last hour")
        : age < 48                  ? tr("%1 hours ago").arg(age)
                                    : tr("%1 days ago").arg(age / 24);
    QString text = tr("Learned from %1 over %2, the latest %3.")
        .arg(learning.reports == 1 ? tr("1 report")
                                   : tr("%1 reports").arg(QLocale().toString(learning.reports)),
             learning.days == 1 ? tr("1 day") : tr("%1 days").arg(learning.days), latest);
    if (!learning.collecting) {
        text += QLatin1Char(' ') + tr("\"Keep my report history\" is off, so nothing new is added.");
    }
    if (!file.isEmpty()) {
        text += QLatin1Char(' ') + file;
    }
    return text;
}

QString PathForecastText::conditions(const PathForecastConditions& conditions)
{
    const auto value = [](bool known, const QString& number) {
        return known ? number : tr("unknown, %1 assumed").arg(number);
    };
    const bool kKnown = conditions.latestK >= 0.0;
    QString text = tr("Solar flux %1. A index %2. K index %3.")
                       .arg(value(conditions.f107Known, QString::number(conditions.solar.f107)),
                            value(conditions.dailyApKnown,
                                  QString::number(conditions.solar.dailyAp)),
                            kKnown ? QString::number(conditions.latestK)
                                   : tr("unknown, quiet assumed"));
    if (!kKnown || !conditions.dailyApKnown) {
        text += QLatin1Char(' ') + tr("View > Propagation Conditions fetches them.");
    }
    if (conditions.storm()) {
        text = tr("Geomagnetic storm: the forecast is less certain, most of all a day ahead.")
            + QLatin1Char(' ') + text;
    }
    return text;
}

QString PathForecastText::watts(double dbm)
{
    const double watts = std::pow(10.0, (dbm - 30.0) / 10.0);
    return tr("%1 W").arg(watts < 9.5 ? QString::number(watts, 'g', 1)
                                      : QString::number(std::lround(watts)));
}

QString PathForecastText::area(const PathForecastTable& table)
{
    const int km = static_cast<int>(PathForecast::kAreaKm);
    const int days = PathForecastHistory::kHours / 24;
    if (table.receivers == 0) {
        return tr("No station within %1 km of there has reported you in the last %2 days. This is "
                  "the chance of one typical station there, if it is listening.")
            .arg(km)
            .arg(days);
    }
    const QString best = table.receivers == 1
        ? tr("the only one that did in the last %1 days.").arg(days)
        : tr("the best of the %1 that did in the last %2 days.").arg(table.receivers).arg(days);
    return tr("The chance that a station within %1 km of there reports you in that hour, if "
              "someone there is listening:")
               .arg(km)
        + QLatin1Char(' ') + best;
}

QString PathForecastText::colors()
{
    return tr("The colors show the chance that a station within %1 km reports you in that hour, "
              "if someone there is listening. Experimental: trained on WSPR beacons and not yet "
              "checked on FT8, so read the percentages as a guide. Voice needs a much stronger "
              "signal.")
        .arg(static_cast<int>(PathForecast::kAreaKm));
}

QString PathForecastText::power(double dbm, bool fromBeacon)
{
    const QString power = fromBeacon
        ? tr("Calculated for %1, the power set for the WSPR beacon.").arg(watts(dbm))
        : tr("Calculated for %1, set here.").arg(watts(dbm));
    return power + QLatin1Char(' ')
        + tr("It assumes that you transmit during the hour, as a WSPR beacon does: at least once, "
             "for about two minutes.");
}

std::optional<PathForecastPosition> PathForecastPlaces::parse(const QString& text)
{
    static const QRegularExpression grid(
        QStringLiteral("\\A[A-R]{2}[0-9]{2}([A-X]{2})?\\z"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression pair(
        QStringLiteral("\\A([+-]?\\d{1,2}(?:\\.\\d+)?)(?:\\s*,\\s*|\\s+)"
                       "([+-]?\\d{1,3}(?:\\.\\d+)?)\\z"));
    const QString trimmed = text.trimmed();
    PathForecastPosition place;
    if (grid.match(trimmed).hasMatch()) {
        MaidenheadLocator::toLatLon(trimmed, place.lat, place.lon);
        return place;
    }
    const QRegularExpressionMatch match = pair.match(trimmed);
    if (!match.hasMatch()) {
        return std::nullopt;
    }
    place = {match.captured(1).toDouble(), match.captured(2).toDouble()};
    if (std::abs(place.lat) > 90.0 || std::abs(place.lon) > 180.0) {
        return std::nullopt;
    }
    return place;
}

QString PathForecastPlaces::locator(const PathForecastPosition& place)
{
    return MaidenheadLocator::toMaidenhead(place.lat, place.lon).left(4);
}

QString PathForecastPlaces::name(const PathForecastPosition& place,
                                 const QList<DxccEntity>& countries)
{
    double nearest = std::numeric_limits<double>::max();
    double second = nearest;
    QString found;
    for (const DxccEntity& country : countries) {
        // A '*' marks a contest-only part of another country.
        if (!country.hasLatLon || country.primaryPrefix.startsWith(QLatin1Char('*'))) {
            continue;
        }
        const double km = MaidenheadLocator::distanceKm(place.lat, place.lon, country.latitude,
                                                        country.longitude);
        if (km < nearest) {
            second = nearest;
            nearest = km;
            found = country.name;
        } else {
            second = std::min(second, km);
        }
    }
    return nearest <= kNearCenterKm && second >= nearest * kClearlyNearest ? found
                                                                           : locator(place);
}

} // namespace AetherSDR
