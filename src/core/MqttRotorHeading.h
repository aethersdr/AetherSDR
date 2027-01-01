#pragma once

#include <QByteArray>
#include <QMap>
#include <QString>

#include <optional>

namespace AetherSDR {

// The beam heading a station controller publishes on kRotorHeadingTopic
// (core/MqttSettings.h): `135`, or `{"heading":135,"band":"2m"}` for a rotator
// that serves one band.
class MqttRotorHeading {
public:
    // False if the payload holds no heading, or a band there isn't; what was
    // known stays.
    bool receive(const QByteArray& payload);
    // The heading for that band; failing that, the one sent without a band.
    [[nodiscard]] std::optional<double> heading(const QString& band) const;
    void clear() { m_byBand.clear(); }

private:
    QMap<QString, double> m_byBand;
};

} // namespace AetherSDR
