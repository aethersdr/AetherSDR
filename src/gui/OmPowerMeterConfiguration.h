#pragma once
#include "OmPowerCalibration.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <optional>

namespace AetherSDR::OmPowerMeterConfiguration {
struct Configuration {
    int model{3500};
    int avgMs{3000};
    int peakMs{3000};
    OmPowerCalibration::Points points3500 = OmPowerCalibration::defaults(3500);
    OmPowerCalibration::Points points2500;
};
inline QString encode(const Configuration& c)
{
    auto rows = [](const OmPowerCalibration::Points& points) {
        QJsonArray result;
        for (const auto& [raw, watts] : points) result.append(QJsonArray{raw, watts});
        return result;
    };
    return QString::fromUtf8(QJsonDocument(QJsonObject{
        {QStringLiteral("version"), 1}, {QStringLiteral("model"), c.model},
        {QStringLiteral("avgMs"), c.avgMs}, {QStringLiteral("peakMs"), c.peakMs},
        {QStringLiteral("om3500a"), rows(c.points3500)},
        {QStringLiteral("om2500a"), rows(c.points2500)}}).toJson(QJsonDocument::Compact));
}
inline std::optional<Configuration> decode(const QString& json)
{
    if (json.size() > 32768) return std::nullopt;
    const auto doc = QJsonDocument::fromJson(json.toUtf8());
    if (!doc.isObject()) return std::nullopt;
    const auto obj = doc.object();
    if (obj.value(QStringLiteral("version")).toInt(-1) != 1) return std::nullopt;
    Configuration c;
    c.model = obj.value(QStringLiteral("model")).toInt(-1);
    c.avgMs = obj.value(QStringLiteral("avgMs")).toInt(-1);
    c.peakMs = obj.value(QStringLiteral("peakMs")).toInt(-1);
    auto rows = [](const QJsonValue& value, OmPowerCalibration::Points& points) {
        if (!value.isArray() || value.toArray().size() > 128) return false;
        points.clear();
        for (const auto row : value.toArray()) {
            if (!row.isArray() || row.toArray().size() != 2) return false;
            const auto pair = row.toArray();
            points.emplace_back(pair.at(0).toInt(-1), pair.at(1).toInt(-1));
        }
        return OmPowerCalibration::valid(points);
    };
    if ((c.model != 3500 && c.model != 2500) || c.avgMs < 500 || c.avgMs > 10000 ||
        c.peakMs < 500 || c.peakMs > 10000 ||
        !rows(obj.value(QStringLiteral("om3500a")), c.points3500) ||
        !rows(obj.value(QStringLiteral("om2500a")), c.points2500)) return std::nullopt;
    return c;
}
} // namespace AetherSDR::OmPowerMeterConfiguration
