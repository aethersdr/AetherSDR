#pragma once

#include "core/backends/Predistortion.h"

#include <QObject>
#include <QString>

#include <tuple>

namespace AetherSDR {

class RadioModel;
class TxLinearityModel;

// Desktop AetherPD as the operator sees it. Holds the rules: what has to be
// true before it takes over the transmit audio, what ends it, and what makes it
// forget what it learned. It never keys the radio, and it is off after every
// start and every connection.
class AetherPDModel : public QObject {
    Q_OBJECT
public:
    AetherPDModel(RadioModel& radio, TxLinearityModel& linearity, QObject* parent = nullptr);
    ~AetherPDModel() override;

    // Whether this radio and this build can do it at all.
    [[nodiscard]] bool offered() const;
    // Why it cannot be turned on now, or empty.
    [[nodiscard]] QString problem() const;
    // Shown with the button: what it does, and whether this model was measured.
    [[nodiscard]] QString about() const;

    [[nodiscard]] bool on() const { return m_on; }
    void setOn(bool on);
    // The operator's comparison: the same signal path without the correction.
    [[nodiscard]] bool bypassed() const { return m_bypassed; }
    void setBypassed(bool bypassed);
    // Drops what was learned and calibrates again while the operator transmits.
    void relearn();

    [[nodiscard]] const PredistortionStatus& status() const { return m_status; }
    // One line for the operator.
    [[nodiscard]] QString text() const;
    [[nodiscard]] bool fault() const;
    // For a bug report: numbers and no station details.
    [[nodiscard]] QString details() const;

signals:
    void changed();

private:
    // A change of any of these makes what was learned wrong.
    using Station = std::tuple<qint64, QString, QString, int, bool, bool, bool, int, int, int>;
    [[nodiscard]] Station station() const;
    [[nodiscard]] PredistortionPath path() const;
    void review();
    void turnOff(const QString& why);
    void onStatus(const PredistortionStatus& status);

    RadioModel& m_radio;
    TxLinearityModel& m_linearity;
    bool m_on{false};
    bool m_bypassed{false};
    bool m_reviewing{false};
    bool m_outside{false};   // the carrier, of what the sampler receiver covers
    PredistortionPath m_path;
    Station m_station;
    PredistortionStatus m_status;
    QString m_why;           // it went off by itself
};

} // namespace AetherSDR
