#include "core/backends/hl2/Hl2Settings.h"

#include "core/AppSettings.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {
const QString kRootKey = QStringLiteral("Hl2");

constexpr const char* kFieldSpanMhz = "spanMhz";
constexpr const char* kFieldCwEdgeLeadMs = "cwEdgeLeadMs";

const QString kLowBandwidthKey = QStringLiteral("LowBandwidthConnect");
}

QJsonObject Hl2Settings::readObj()
{
    const QString json =
        AppSettings::instance().value(kRootKey, QString{}).toString();
    if (json.isEmpty())
        return {};
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

double Hl2Settings::spanMhz()
{
    const double v = readObj().value(QLatin1String(kFieldSpanMhz)).toDouble(0.0);
    return v > 0.0 ? v : 0.0;
}

void Hl2Settings::setSpanMhz(double mhz)
{
    if (!(mhz > 0.0))
        return;
    QJsonObject o = readObj();
    o[QLatin1String(kFieldSpanMhz)] = mhz;
    auto& s = AppSettings::instance();
    s.setValue(kRootKey,
               QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
    s.save();
}

int Hl2Settings::cwEdgeLeadMs()
{
    const QJsonValue v = readObj().value(QLatin1String(kFieldCwEdgeLeadMs));
    if (!v.isDouble())
        return kCwEdgeLeadDefaultMs;
    const double ms = v.toDouble();
    if (!std::isfinite(ms))
        return kCwEdgeLeadDefaultMs;
    return clampCwEdgeLeadMs(static_cast<int>(std::clamp(std::round(ms), -1.0, 1.0e6)));
}

int Hl2Settings::setCwEdgeLeadMs(int ms)
{
    const int clamped = clampCwEdgeLeadMs(ms);
    QJsonObject o = readObj();
    o[QLatin1String(kFieldCwEdgeLeadMs)] = clamped;
    auto& s = AppSettings::instance();
    s.setValue(kRootKey,
               QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
    s.save();
    return clamped;
}

bool Hl2Settings::lowBandwidth()
{
    return AppSettings::instance()
               .value(kLowBandwidthKey, QStringLiteral("False"))
               .toString()
           == QLatin1String("True");
}

}
