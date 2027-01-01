#pragma once

#include "core/txlinearity/LiveSnapshot.h"
#include "core/txlinearity/ReferenceLimits.h"
#include "core/txlinearity/TxLinearityTypes.h"

#include <QString>
#include <QStringList>

#include <array>
#include <optional>
#include <vector>

namespace AetherSDR {

// One recorded run of the linearity check, to be set against another: what the
// operator's voice and the two-tone test measured while it was recorded, the
// power that went out, and the settings it was made with. Only adds up what
// was measured elsewhere.
struct TxLinearityRun
{
    struct Setup {
        double carrierHz{0.0};
        QString mode;
        QString output;
        QString input;
        int rfPower{0};
        int tunePower{0};
        std::optional<bool> correction;   // the radio's predistortion; none: not offered
        QStringList chain;                // AetherTX stages that are on

        bool operator==(const Setup&) const = default;
    };
    // The mean of readings that may be upper bounds.
    struct Level {
        double sum{0.0};
        int count{0};
        int bounds{0};

        void add(double value, bool bound = false)
        {
            sum += value;
            ++count;
            bounds += bound ? 1 : 0;
        }
        [[nodiscard]] bool valid() const { return count > 0; }
        [[nodiscard]] double mean() const { return count > 0 ? sum / count : 0.0; }
        [[nodiscard]] bool bound() const { return 2 * bounds > count; }
    };
    struct Power {
        QString source;   // TxLinearityModel::PowerSource
        QString name;
        Level watts;
        double peakWatts{0.0};
    };
    using Powers = std::vector<Power>;
    [[nodiscard]] static const Power* powerOf(const Powers& powers, const QString& source);
    static void addPower(Powers& to, const QString& source, const QString& name, double watts, double peakWatts);

    std::int64_t startedAtMs{0};
    double voiceSeconds{0.0};     // transmitted, without the two-tone test
    std::optional<Setup> setup;   // at the first measurement
    bool setupChanged{false};     // it did not stay that way

    // The voice.
    Level occupiedHz;
    Level peakToAverageDb;
    Level noiseFloorDb;
    std::array<Level, 2> spillDb;      // strongest outside the filter: below, above
    std::array<Level, 2> adjacentDb;   // the whole next channel
    int bursts{0};
    double filterLowHz{0.0};
    double filterHighHz{0.0};
    double startHz{0.0};
    double stepHz{0.0};
    Powers voicePower;

    // The last two-tone test in it.
    txlin::LinearityResult tones;   // valid: there was one
    txlin::LimitCheck limits;
    std::int64_t tonesAtMs{0};
    QStringList bandEdge;           // how near one its products came
    Powers tonePower;

    void addVoice(const txlin::LiveSnapshot& s);
    [[nodiscard]] bool hasVoice() const { return occupiedHz.valid(); }
    [[nodiscard]] bool hasTones() const { return tones.valid; }
    [[nodiscard]] bool empty() const { return !hasVoice() && !hasTones(); }
    // dB from the strongest 100 Hz of the voice; empty without one.
    [[nodiscard]] std::vector<float> spectrumDb() const;

private:
    std::vector<double> m_power;
    int m_spectra{0};
    std::int64_t m_newestBurstMs{0};
    std::int64_t m_newestSpeechMs{0};
};

} // namespace AetherSDR
