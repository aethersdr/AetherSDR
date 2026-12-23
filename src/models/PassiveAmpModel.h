#pragma once

#include <QByteArray>
#include <QDate>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace AetherSDR {

// Where a gain figure comes from. A preset's figure is a datasheet's until
// someone measures it on their station.
enum class PassiveAmpGainSource { Datasheet, User, Measured };

QString passiveAmpGainSourceKey(PassiveAmpGainSource source);
std::optional<PassiveAmpGainSource> passiveAmpGainSourceFromKey(const QString& key);

struct PassiveAmpGain {
    double db{14.0};
    PassiveAmpGainSource source{PassiveAmpGainSource::User};
    QDate date;  // when it was entered or measured; may be null

    QJsonObject toJson() const;
    static std::optional<PassiveAmpGain> fromJson(const QJsonValue& value);
    bool operator==(const PassiveAmpGain& o) const
    {
        return db == o.db && source == o.source && date == o.date;
    }
    bool operator!=(const PassiveAmpGain& o) const { return !(*this == o); }
};

// An external power amplifier with no data link: nothing reports its output,
// so the client estimates it from the radio's forward power, a gain in dB and
// the amplifier's limits. Display only: nothing here changes what is sent.
struct PassiveAmpConfig {
    QString name;
    QString presetId;              // empty: manual configuration
    double nominalWatts{100.0};    // default nominal output; see nominalForBand()
    double maxOutputWatts{125.0};  // saturation ceiling of the estimate
    double maxInputWatts{5.0};     // drive above it is flagged
    PassiveAmpGain defaultGain;
    QMap<QString, PassiveAmpGain> bandGain;  // per-band override, band key -> gain
    QMap<QString, double> bandNominalWatts;  // per-band override, band key -> W
    QStringList uncoveredBands;    // bands the amplifier does not cover
    bool inLine{true};             // false: bypassed

    // Empty when the limits make sense; otherwise why no estimate is made.
    QString invalidReason() const;
    bool coversBand(const QString& band) const;
    PassiveAmpGain gainForBand(const QString& band) const;
    // Nominal output on `band`: the band's own figure, else nominalWatts.
    // Meter scale and "over nominal" use it.
    double nominalForBand(const QString& band) const;

    QJsonObject toJson() const;
    static PassiveAmpConfig fromJson(const QJsonObject& obj);
    bool operator==(const PassiveAmpConfig& o) const;
    bool operator!=(const PassiveAmpConfig& o) const { return !(*this == o); }
};

struct PassiveAmpEstimate {
    bool available{false};
    QString unavailableReason;     // set when !available
    double watts{0.0};             // output, capped at maxOutputWatts when estimated
    bool measured{false};          // watts is a fresh measurement, not an estimate
    PassiveAmpGain gain;           // the gain the estimate used
    bool saturated{false};         // uncapped estimate exceeded maxOutputWatts
    bool overNominal{false};
    bool inputAboveMaximum{false}; // radio forward power above maxInputWatts
};

// The bands a passive amplifier entry can cover, low to high, using the app's
// band keys ("160m" .. "6m").
const QStringList& passiveAmpBandKeys();

// The band key for a transmit frequency, or empty outside every band in
// passiveAmpBandKeys(). The windows are wide enough to hold every IARU
// region's allocation, since they only pick a gain entry.
QString passiveAmpBandForMhz(double mhz);

// `measuredWatts`, when given, is a fresh measurement of the output and wins
// over the estimate.
PassiveAmpEstimate estimatePassiveAmpOutput(const PassiveAmpConfig& config,
                                            const QString& band,
                                            double radioForwardWatts,
                                            std::optional<double> measuredWatts = std::nullopt);

// A preset is data (resources/passiveamp/presets.json), not code: one entry
// per amplifier model with where its numbers come from.
struct PassiveAmpPreset {
    QString id;
    QString displayName;
    PassiveAmpConfig config;       // name/inLine unused
    QString provenanceKind;        // "datasheet" or "measured"
    QString provenanceSource;
    QString sourceUrl;             // where the figures can be checked
    QString notes;                 // what the figures leave out; may be empty
    // "stated": the document gives the gain. "derived": 10*log10(output/drive)
    // from the document's drive and output, rounded to 0.1 dB.
    QString gainKind;
    double derivedDriveWatts{0.0};
    double derivedOutputWatts{0.0};

    // Empty when the preset is internally consistent.
    QString consistencyError() const;
};

QVector<PassiveAmpPreset> parsePassiveAmpPresets(const QByteArray& json, QString* error);

// The preset's numbers on top of `base`; the name is kept unless empty, and
// the in-line state is kept.
PassiveAmpConfig applyPassiveAmpPreset(const PassiveAmpConfig& base,
                                       const PassiveAmpPreset& preset);

class PassiveAmpModel : public QObject {
    Q_OBJECT

public:
    explicit PassiveAmpModel(QObject* parent = nullptr);

    // Present: listed under Peripherals. Not persisted here; the Peripherals
    // list is the record.
    bool present() const { return m_present; }
    void setPresent(bool present);

    const PassiveAmpConfig& config() const { return m_config; }
    // Persists and emits configChanged when it differs.
    void setConfig(const PassiveAmpConfig& config);
    void setInLine(bool inLine);

    void setTxFrequencyMhz(double mhz);
    QString band() const { return m_band; }
    // Nominal output on the current band (the default nominal off-band).
    double nominalOnBand() const { return m_config.nominalForBand(m_band); }
    void setRadioForward(double watts, double swr, bool swrValid);
    double radioForwardWatts() const { return m_radioWatts; }
    double radioSwr() const { return m_radioSwr; }
    bool radioSwrValid() const { return m_radioSwrValid; }

    // A measurement of the amplifier's output from an instrument that can see
    // it. It wins over the estimate for kMeasuredFreshMs after each sample.
    // Nothing feeds it yet.
    void setMeasuredOutput(double watts);
    void clearMeasuredOutput();
    static constexpr qint64 kMeasuredFreshMs = 1500;

    PassiveAmpEstimate estimate() const;
    // True when the shared TX meters should show this amplifier's output.
    bool estimating() const;

    void loadFromSettings();
    void clearSettings();

    static constexpr const char* kPeripheralId = "passiveamp";
    static constexpr const char* kSettingsGroup = "PassiveAmp";

signals:
    void configChanged();
    // present, in-line, band or estimating() changed
    void stateChanged();
    void estimateChanged();

private:
    std::optional<double> freshMeasurement() const;
    void emitStateIfChanged(bool wasEstimating);

    PassiveAmpConfig m_config;
    bool m_present{false};
    QString m_band;
    double m_radioWatts{0.0};
    double m_radioSwr{1.0};
    bool m_radioSwrValid{false};
    std::optional<double> m_measuredWatts;
    QElapsedTimer m_measuredStamp;
};

} // namespace AetherSDR
