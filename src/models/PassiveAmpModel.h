#pragma once

#include <QByteArray>
#include <QDate>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <QVector>

#include "core/backends/TransmitDriveCeiling.h"

#include <algorithm>
#include <functional>
#include <optional>

namespace AetherSDR {

// Where a gain figure comes from. A preset's figure is a datasheet's until
// someone measures it on their station. NotEntered: nobody chose a preset or
// entered a gain, so there is no figure and no estimate.
enum class PassiveAmpGainSource { NotEntered, Datasheet, User, Measured };

QString passiveAmpGainSourceKey(PassiveAmpGainSource source);
std::optional<PassiveAmpGainSource> passiveAmpGainSourceFromKey(const QString& key);

struct PassiveAmpGain {
    double db{0.0};
    PassiveAmpGainSource source{PassiveAmpGainSource::NotEntered};
    QDate date;  // when it was entered or measured; may be null

    bool entered() const { return source != PassiveAmpGainSource::NotEntered; }

    QJsonObject toJson() const;
    static std::optional<PassiveAmpGain> fromJson(const QJsonValue& value);
    bool operator==(const PassiveAmpGain& o) const
    {
        return db == o.db && source == o.source && date == o.date;
    }
    bool operator!=(const PassiveAmpGain& o) const { return !(*this == o); }
};

// The radio a passive amplifier is set up for: the radio's settings scope
// (family and canonical id) and a name to show. Empty: not yet bound.
struct PassiveAmpRadio {
    QString family;
    QString radioId;
    QString name;

    bool isEmpty() const { return radioId.isEmpty(); }
    bool sameRadio(const PassiveAmpRadio& o) const
    {
        return !radioId.isEmpty() && family == o.family && radioId == o.radioId;
    }
    bool operator==(const PassiveAmpRadio& o) const
    {
        return family == o.family && radioId == o.radioId && name == o.name;
    }
    bool operator!=(const PassiveAmpRadio& o) const { return !(*this == o); }
};

// An external power amplifier with no data link: nothing reports its output,
// so the client estimates it from the radio's forward power, a gain in dB and
// the amplifier's limits. With limitDrive, the radio's drive is held so the
// amplifier input stays within driveLimitWatts() (docs/user/docs/amplifiers.md).
struct PassiveAmpConfig {
    QString name;
    QString presetId;              // empty: manual configuration
    double nominalWatts{100.0};    // default nominal output; see nominalForBand()
    double maxOutputWatts{125.0};  // saturation ceiling of the estimate
    double maxInputWatts{5.0};     // drive above it is flagged
    PassiveAmpGain defaultGain;    // NotEntered until a preset or the user sets it
    QMap<QString, PassiveAmpGain> bandGain;  // per-band override, band key -> gain
    // Learned from calibrated measurements, beside the stored figure (preset,
    // datasheet or user) and never in its place. Dropped when that figure or
    // the preset changes.
    QMap<QString, PassiveAmpGain> learnedGain;
    QMap<QString, double> bandNominalWatts;  // per-band override, band key -> W
    QStringList uncoveredBands;    // bands the amplifier does not cover
    bool inLine{true};             // false: bypassed
    bool limitDrive{false};        // hold the radio's drive to driveLimitWatts()
    PassiveAmpRadio radio;         // the radio it is set up for

    // Measuring the output through a sampler into the radio's feedback input
    // (HL2 PureSignal). Unset figures use the defaults and read uncalibrated.
    static constexpr double kDefaultSamplerCouplingDb = 55.0;
    bool measureFromFeedback{false};
    std::optional<int> feedbackAttenuationDb;  // unset: the radio's own default
    std::optional<double> feedbackPortLossDb;  // unset: 0 dB
    std::optional<double> samplerCouplingDb;   // unset: kDefaultSamplerCouplingDb
    bool feedbackCalibrated() const { return feedbackPortLossDb && samplerCouplingDb; }

    // Empty when the limits make sense; otherwise why no estimate is made.
    QString invalidReason() const;
    bool coversBand(const QString& band) const;
    // The preset's, datasheet or user figure for `band`.
    PassiveAmpGain storedGainForBand(const QString& band) const;
    // The gain the estimate uses: the learned one, unless the user entered it.
    PassiveAmpGain gainForBand(const QString& band) const;
    // What a drive ceiling must use: the larger of the stored figure and the
    // learned gain, so learning a low gain can never raise the ceiling.
    double ceilingGainDb(const QString& band) const;
    // A gain was chosen (a preset or an entry) for the default or any band.
    bool anyGainEntered() const;
    // Nominal output on `band`: the band's own figure, else nominalWatts.
    // Meter scale and "over nominal" use it.
    double nominalForBand(const QString& band) const;
    // The most drive the amplifier takes on `band`: the lower of the maximum
    // input and the drive that gives the band's nominal output at its gain,
    // min(P_in,max, P_nom(band) / 10^(G(band)/10)), G at ceilingGainDb() so a
    // learned gain never raises it. nullopt when the limits are
    // invalid, the band is not covered, or the band has no entered gain.
    std::optional<double> driveLimitWatts(const QString& band) const;

    QJsonObject toJson() const;
    static PassiveAmpConfig fromJson(const QJsonObject& obj);
    bool operator==(const PassiveAmpConfig& o) const;
    bool operator!=(const PassiveAmpConfig& o) const { return !(*this == o); }
};

struct PassiveAmpEstimate {
    bool available{false};
    QString unavailableReason;     // set when !available
    double watts{0.0};             // output, capped at maxOutputWatts when estimated
    bool measured{false};          // watts is a fresh calibrated measurement
    // A fresh measurement whose path figures are not both entered: detail
    // only, the estimate stays primary.
    std::optional<double> uncalibratedWatts;
    PassiveAmpGain gain;           // the gain the estimate used
    bool saturated{false};         // uncapped estimate exceeded maxOutputWatts
    bool overNominal{false};
    bool inputAboveMaximum{false}; // radio forward power above maxInputWatts
};

// The bands a passive amplifier entry can cover, low to high, using the app's
// band keys ("160m" .. "6m").
const QStringList& passiveAmpBandKeys();

struct PassiveAmpBandWindow {
    QString key;
    double lowMhz;
    double highMhz;
};
// The frequency window of each band key, low to high.
const QVector<PassiveAmpBandWindow>& passiveAmpBandWindows();

// The radio's drive ceiling for `config`, whatever its in-line and limitDrive
// state: each covered band's window holds driveLimitWatts(), an uncovered one
// (or one without an entered gain) the maximum input, and outside every window
// the lowest of them holds. Empty when the limits are invalid or no gain has
// been entered on any band.
TransmitDriveCeiling passiveAmpDriveCeiling(const PassiveAmpConfig& config);

// The band key for a transmit frequency, or empty outside every band in
// passiveAmpBandKeys(). The windows are wide enough to hold every IARU
// region's allocation, since they only pick a gain entry.
QString passiveAmpBandForMhz(double mhz);

// Why there is no estimate while no gain has been chosen.
QString passiveAmpNoGainReason();
// Why there is no estimate while the amplifier is tied to no radio.
QString passiveAmpNotTiedReason();
// Why there is no estimate on a TX output the radio does not meter.
QString passiveAmpUnmeteredReason(const QString& output);

// `measuredWatts`, when given, is a fresh calibrated measurement of the output
// and wins over the estimate. `peakDriveWatts`, when given, is the highest recent raw
// forward sample: the input-above-maximum and saturated flags use it, the
// output figure does not.
PassiveAmpEstimate estimatePassiveAmpOutput(const PassiveAmpConfig& config,
                                            const QString& band,
                                            double radioForwardWatts,
                                            std::optional<double> measuredWatts = std::nullopt,
                                            std::optional<double> peakDriveWatts = std::nullopt);

// Learns a band's gain from measured output against the radio's drive, both
// peak readings. A sample further than kPlausibleDb from the band's stored
// figure is dropped, and a changed stored figure starts the band over; a value
// is offered after kMinSamples.
class PassiveAmpGainLearner {
public:
    static constexpr int kMinSamples = 5;
    static constexpr double kAlpha = 0.2;
    static constexpr double kPlausibleDb = 6.0;

    std::optional<double> observe(const QString& band, double storedGainDb, double gainDb);
    int samples(const QString& band) const { return m_bands.value(band).n; }
    void reset() { m_bands.clear(); }
    void resetBand(const QString& band) { m_bands.remove(band); }

private:
    struct Band {
        double anchorDb{0.0};
        double emaDb{0.0};
        int n{0};
    };
    QMap<QString, Band> m_bands;
};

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
// the in-line state, the drive limit choice and the radio are kept.
PassiveAmpConfig applyPassiveAmpPreset(const PassiveAmpConfig& base,
                                       const PassiveAmpPreset& preset);

// What the connected radio does with the drive ceiling, for display.
struct PassiveAmpRadioDrive {
    bool supported{false};             // the radio can hold a ceiling at all
    std::optional<int> heldPercent;    // the drive percent it holds now
    double heldWatts{0.0};             // the watts that percent stands for
    double fullDriveWatts{0.0};        // its rating on the TX frequency; 0: unknown
    double fullDriveOutputWatts{0.0};  // its output at full drive; 0: unknown
    double lowestStepWatts{0.0};       // its lowest drive step; 0: unknown
    bool operator==(const PassiveAmpRadioDrive&) const = default;
};

class PassiveAmpModel : public QObject {
    Q_OBJECT

public:
    explicit PassiveAmpModel(QObject* parent = nullptr);

    // Present: listed under Peripherals. Not persisted here; the Peripherals
    // list is the record. Becoming present (Add) with a radio connected and no
    // radio bound binds it to that radio.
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
    // What the TX meter arc must hold on the current band: the nominal
    // output, or the maximum output where the estimate can go above it. The
    // arc itself is passiveAmpArcWatts() of it.
    double meterScaleOnBand() const { return std::max(nominalOnBand(), m_config.maxOutputWatts); }
    void setRadioForward(double watts, double swr, bool swrValid);
    // Every raw forward-power sample. The overdrive and saturation flags use
    // the highest one of the last kDrivePeakHoldMs, so SSB peaks count.
    void setRadioForwardInstant(double watts);
    static constexpr qint64 kDrivePeakHoldMs = 1000;
    double heldDrivePeakWatts() const;
    // Whether the radio meters the active TX output. On an output it cannot
    // meter (the HL2's RF1) its forward power means nothing, so there is no
    // estimate. `output` names it for the reason.
    void setTxOutputMetering(bool metered, const QString& output);
    bool txOutputMetered() const { return m_txOutputMetered; }
    double radioForwardWatts() const { return m_radioWatts; }
    double radioSwr() const { return m_radioSwr; }
    bool radioSwrValid() const { return m_radioSwrValid; }

    // A peak measurement of the amplifier's output from an instrument that can
    // see it, fresh for kMeasuredFreshMs after each sample. A calibrated one
    // wins over the estimate and teaches the band's gain unless the user
    // entered it; that gain is written once, when the feed stops.
    void setMeasuredOutput(double watts, bool calibrated);
    void clearMeasuredOutput();
    static constexpr qint64 kMeasuredFreshMs = 1500;
    // Run by a timer after each sample: once the measurement is stale it is
    // dropped, the learned gain is written and estimateChanged is emitted.
    void checkMeasurementFreshness();
    // Drive under this, or decaying below kSteadyDriveRatio of the held peak,
    // teaches nothing.
    static constexpr double kMinLearnDriveWatts = 0.1;
    static constexpr double kSteadyDriveRatio = 0.8;

    // What the connected radio offers for measuring through its feedback
    // input, as the wiring reads it from the radio. Not persisted.
    struct FeedbackMeasure {
        bool available{false};
        bool measuring{false};
        QString reason;  // why it is not measuring, when wanted
        int attMin{0};
        int attMax{0};
        bool operator==(const FeedbackMeasure&) const = default;
    };
    void setFeedbackMeasure(const FeedbackMeasure& state);
    const FeedbackMeasure& feedbackMeasure() const { return m_feedbackMeasure; }
    // The request for the radio: on while wanted, present, in line and the
    // bound radio connected.
    QVariantMap feedbackMeasureRequest() const;

    PassiveAmpEstimate estimate() const;
    // The output for one raw forward sample, for a consumer that does its own
    // ballistics; a fresh measurement still wins. 0 when there is no estimate.
    double outputWattsForDrive(double radioForwardWatts) const;
    // True when the shared TX meters should show this amplifier's output.
    bool estimating() const;

    // The connected radio; an empty id means none. Connecting a radio never
    // binds the amplifier to it: only adding it while a radio is connected
    // (setPresent) or bindToConnectedRadio() does. There is an estimate only
    // while the radio it is bound to is connected; unbound, there is none.
    void setConnectedRadio(const PassiveAmpRadio& radio);
    const PassiveAmpRadio& connectedRadio() const { return m_connectedRadio; }
    bool otherRadioConnected() const;
    // Bound, and that radio is connected.
    bool boundRadioConnected() const;
    // Sets the amplifier up for the connected radio. False when none is.
    bool bindToConnectedRadio();

    // The drive ceiling to hand the radio: passiveAmpDriveCeiling() while the
    // amplifier is listed, in line, limiting drive and tied to a radio that is
    // connected or not yet known (no radio connected); otherwise empty, so an
    // untied amplifier, or one tied to another radio, never limits drive.
    // It holds on an unmetered TX output too, where there is no estimate. With invalid limits the last valid ceiling
    // stays held (driveCeilingHeld()), also after a restart, since lifting it
    // would raise drive.
    const TransmitDriveCeiling& driveCeiling() const { return m_driveCeiling; }
    bool driveLimitApplies() const;
    bool driveCeilingHeld() const { return m_driveCeilingHeld; }
    // The ceiling at the current transmit frequency, in watts; nullopt: none.
    std::optional<double> driveLimitWattsNow() const;
    // What the connected radio does with the ceiling, for display.
    void setRadioDriveCeiling(const PassiveAmpRadioDrive& drive);
    const PassiveAmpRadioDrive& radioDrive() const { return m_radioDrive; }
    bool radioLimitsDrive() const { return m_radioDrive.supported; }
    double txFrequencyMhz() const { return m_txMhz; }

    // Milliseconds of a monotonic clock; tests replace it.
    void setClock(std::function<qint64()> nowMs);

    void loadFromSettings();
    void clearSettings();

    static constexpr const char* kPeripheralId = "passiveamp";
    static constexpr const char* kSettingsGroup = "PassiveAmp";
    // Beside invalid figures: the last valid ones, whose drive limit stays held.
    static constexpr const char* kLastValidLimitsKey = "LastValidLimits";

signals:
    void configChanged();
    // present, in-line, band or estimating() changed
    void stateChanged();
    void feedbackMeasureChanged();
    void estimateChanged();
    void driveCeilingChanged();

private:
    std::optional<double> freshMeasurement() const;
    void emitStateIfChanged(bool wasEstimating);
    void bindIfUnbound();
    void updateDriveCeiling();
    void writeSettings();
    qint64 nowMs() const;

    PassiveAmpConfig m_config;
    bool m_present{false};
    QString m_band;
    double m_txMhz{0.0};
    TransmitDriveCeiling m_driveCeiling;
    std::optional<PassiveAmpConfig> m_lastValidConfig;
    bool m_driveCeilingHeld{false};
    PassiveAmpRadioDrive m_radioDrive;
    double m_radioWatts{0.0};
    double m_radioSwr{1.0};
    bool m_radioSwrValid{false};
    std::optional<double> m_measuredWatts;
    bool m_measuredCalibrated{false};
    qint64 m_measuredAtMs{0};
    QTimer m_measuredExpiry;
    QMap<QString, PassiveAmpGain> m_pendingLearned;
    void commitLearnedGain();
    double m_lastDriveWatts{0.0};
    PassiveAmpGainLearner m_learner;
    FeedbackMeasure m_feedbackMeasure;
    void learnGain(double outputWatts);
    PassiveAmpRadio m_connectedRadio;
    bool m_txOutputMetered{true};
    QString m_unmeteredOutput;
    double m_peakWatts{0.0};
    qint64 m_peakAtMs{-1};
    QTimer m_peakExpiry;
    QElapsedTimer m_clock;
    std::function<qint64()> m_nowMs;
};

} // namespace AetherSDR
