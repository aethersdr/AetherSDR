#pragma once

#include <algorithm>

#include "core/backends/hl2/Hl2BandMemoryPolicy.h"

namespace AetherSDR::hl2 {

class Hl2DbReference {
public:
    static constexpr double kDefaultLnaGainDb = kLnaDefaultGainDb;

    static constexpr double kAgcCeilingDbPerUnit = 0.6;
    static constexpr int kAgcCeilingKneeUnits = 65;
    static constexpr double kAgcCeilingTopDb = 90.0;

    static constexpr double agcCeilingDbAtReference(int thresholdUnits) noexcept
    {
        constexpr double knee = kAgcCeilingKneeUnits * kAgcCeilingDbPerUnit;
        if (thresholdUnits <= kAgcCeilingKneeUnits) {
            return static_cast<double>(thresholdUnits) * kAgcCeilingDbPerUnit;
        }
        return knee + static_cast<double>(thresholdUnits - kAgcCeilingKneeUnits)
                          * (kAgcCeilingTopDb - knee) / (100 - kAgcCeilingKneeUnits);
    }

    static constexpr double kFullScaleDbmAtZeroGain = 3.0;

    static constexpr double kAgcCeilingDbMax = 120.0;

    void setLnaGainDb(double db) noexcept { m_lnaGainDb = db; }
    double lnaGainDb() const noexcept { return m_lnaGainDb; }

    void setFullScaleDbm(double dbm) noexcept
    {
        m_fullScaleDbm = dbm;
        m_fullScaleMeasured = true;
    }

    void clearFullScaleDbm() noexcept
    {
        m_fullScaleDbm = kFullScaleDbmAtZeroGain;
        m_fullScaleMeasured = false;
    }

    double fullScaleDbm() const noexcept { return m_fullScaleDbm; }

    bool isCalibrated() const noexcept { return m_fullScaleMeasured; }

    static constexpr double kReferenceLnaGainDb = kDefaultLnaGainDb;

    double toDbm(double dbfs) const noexcept
    {
        return dbfs + offsetDb();
    }

    double offsetDb() const noexcept
    {
        return m_fullScaleDbm - m_lnaGainDb;
    }

    double lnaOffsetDb() const noexcept
    {
        return kReferenceLnaGainDb - m_lnaGainDb;
    }

    static constexpr double kLevelSquelchAnchorLnaGainDb = -12.0;

    double levelSquelchOffsetDb() const noexcept
    {
        return m_lnaGainDb - kLevelSquelchAnchorLnaGainDb;
    }

    double agcCeilingDb(int thresholdUnits) const noexcept
    {
        return std::clamp(agcCeilingDbAtReference(thresholdUnits) + lnaOffsetDb(), 0.0,
                          kAgcCeilingDbMax);
    }

private:
    double m_lnaGainDb = kDefaultLnaGainDb;
    double m_fullScaleDbm = kFullScaleDbmAtZeroGain;

    bool m_fullScaleMeasured = false;
};

}
