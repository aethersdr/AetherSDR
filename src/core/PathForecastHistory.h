#pragma once

#include <QString>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

namespace AetherSDR {

// What the path forecast knows about the operator's own past: a plain copy, so
// it can be handed to a worker thread. Hours are whole hours since the Unix
// epoch. Each (band, hour) and each (receiver, band, hour) appears once.
struct PathForecastHistory {
    static constexpr int kHours = 28 * 24;            // used before the issue hour
    static constexpr double kMinDistanceKm = 500.0;   // the model knows longer paths only

    struct Receiver {
        QString id;
        double lat{0.0};
        double lon{0.0};
    };
    // An hour in which somebody, at any distance, reported the operator.
    struct AirHour {
        int bandMeters{0};
        qint64 hour{0};
        int listeners{0};  // stations that reported the operator in the hour
    };
    // Paths of more than kMinDistanceKm only.
    struct Report {
        int receiver{0};  // index into receivers
        int bandMeters{0};
        qint64 hour{0};
        std::optional<double> snrDb;  // best of the hour
    };

    QVector<Receiver> receivers;
    QVector<AirHour> airHours;
    QVector<Report> reports;

    // The distance the model was trained with. NaN for a NaN location.
    static double distanceKm(double lat1, double lon1, double lat2, double lon2)
    {
        constexpr double rad = std::numbers::pi / 180.0;
        const double c1 = std::cos(lat1 * rad);
        const double c2 = std::cos(lat2 * rad);
        const double cosine = c1 * std::cos(lon1 * rad) * c2 * std::cos(lon2 * rad)
            + c1 * std::sin(lon1 * rad) * c2 * std::sin(lon2 * rad)
            + std::sin(lat1 * rad) * std::sin(lat2 * rad);
        return std::acos(std::clamp(cosine, -1.0, 1.0)) * 6371.0;
    }
};

} // namespace AetherSDR
