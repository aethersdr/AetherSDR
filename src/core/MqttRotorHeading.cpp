#include "MqttRotorHeading.h"

#include "models/BandDefs.h"

#include <QJsonDocument>
#include <QJsonObject>

#include <cmath>

namespace AetherSDR {

namespace {
// As the program calls it; empty if it is none.
QString known(const QString& name)
{
    const QString band = name.trimmed().toLower();
    if (band == QLatin1String("70cm")) { return QStringLiteral("440"); }
    for (const BandDef& def : kBands) {
        if (band == QLatin1String(def.name)) { return band; }
    }
    return {};
}
} // namespace

bool MqttRotorHeading::receive(const QByteArray& payload)
{
    const QByteArray text = payload.trimmed();
    QString band;
    bool ok = false;
    double degrees = text.toDouble(&ok);
    if (!ok) {
        const QJsonObject message = QJsonDocument::fromJson(text).object();
        const QJsonValue value = message[QStringLiteral("heading")];
        ok = value.isDouble();
        degrees = ok ? value.toDouble() : value.toString().toDouble(&ok);
        if (message.contains(QStringLiteral("band"))) {
            band = known(message[QStringLiteral("band")].toString());
            ok = ok && !band.isEmpty();
        }
    }
    // A rotator with overlap reports past a full turn, or below zero.
    if (!ok || !std::isfinite(degrees) || degrees < -360.0 || degrees > 720.0) { return false; }
    m_byBand[band] = std::fmod(degrees + 360.0, 360.0);
    return true;
}

std::optional<double> MqttRotorHeading::heading(const QString& band) const
{
    auto found = m_byBand.constFind(band.toLower());
    if (found == m_byBand.constEnd()) { found = m_byBand.constFind(QString()); }
    return found == m_byBand.constEnd() ? std::nullopt : std::optional<double>(*found);
}

} // namespace AetherSDR
