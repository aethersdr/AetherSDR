#include "models/EscMemory.h"

#include "models/BandSettings.h"

#include <QJsonArray>

#include <cmath>
#include <numbers>

namespace AetherSDR {

namespace {
const QString kPhase = QStringLiteral("phaseDeg");
const QString kGain = QStringLiteral("gain");
const QString kSecond = QStringLiteral("secondAlone");
const QString kHeading = QStringLiteral("heading");

std::optional<double> headingOf(const QJsonObject& entry)
{
    const QJsonValue value = entry[kHeading];
    return value.isDouble() ? std::optional<double>(value.toDouble()) : std::nullopt;
}

std::optional<EscMemory::Entry> read(const QJsonObject& entry)
{
    const double phase = entry[kPhase].toDouble(-1.0);
    const double gain = entry[kGain].toDouble(-1.0);
    if (!(phase >= 0.0 && phase <= 360.0 && gain >= 0.0 && gain <= 2.0)) { return std::nullopt; }
    return EscMemory::Entry{phase * std::numbers::pi / 180.0, gain, entry[kSecond].toBool()};
}
} // namespace

QString EscMemory::place(double frequencyMhz, const QString& first, const QString& second)
{
    const QString band = BandSettings::bandForFrequency(frequencyMhz);
    // Outside the bands it would be one place from long wave to VHF.
    if (band == QLatin1String("GEN") || first.isEmpty() || second.isEmpty()) { return {}; }
    return band + QLatin1Char('|') + first + QLatin1Char('|') + second;
}

double EscMemory::apart(double a, double b)
{
    return std::abs(std::remainder(a - b, 360.0));
}

std::optional<EscMemory::Entry> EscMemory::recallNear(const QString& place, double heading, double within) const
{
    std::optional<Entry> found;
    for (const QJsonValue& value : m_document[place].toArray()) {
        const QJsonObject entry = value.toObject();
        const auto its = headingOf(entry);
        if (!its || apart(*its, heading) > within) { continue; }
        if (const auto good = read(entry)) {
            within = apart(*its, heading);
            found = good;
        }
    }
    return found;
}

std::optional<EscMemory::Entry> EscMemory::recall(const QString& place, std::optional<double> heading) const
{
    if (heading) {
        if (const auto found = recallNear(place, *heading, kNearHeading)) { return found; }
    }
    for (const QJsonValue& value : m_document[place].toArray()) {
        const QJsonObject entry = value.toObject();
        if (headingOf(entry)) { continue; }
        if (const auto good = read(entry)) { return good; }
    }
    return std::nullopt;
}

bool EscMemory::remember(const QString& place, std::optional<double> heading, const Entry& entry)
{
    if (place.isEmpty()) { return false; }
    QJsonObject kept{{kPhase, std::round(entry.phaseRad * 1800.0 / std::numbers::pi) / 10.0},
                     {kGain, std::round(entry.gain * 100.0) / 100.0}, {kSecond, entry.second}};
    if (heading) { kept[kHeading] = std::round(*heading); }
    QJsonArray entries;
    for (const QJsonValue& value : m_document[place].toArray()) {
        const auto its = headingOf(value.toObject());
        const bool same = its && heading ? apart(*its, *heading) <= kSameHeading : !its && !heading;
        if (!same) { entries.append(value); }
    }
    entries.append(kept);
    if (m_document[place].toArray() == entries) { return false; }
    m_document[place] = entries;
    return true;
}

} // namespace AetherSDR
