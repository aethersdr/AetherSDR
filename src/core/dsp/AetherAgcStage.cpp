#include "core/dsp/AetherAgcStage.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR {

AetherAgcStage::Place AetherAgcStage::defaultPlace(NrMethod method)
{
    switch (method) {
    case NrMethod::None:
    case NrMethod::Nr2:
        return Place::AfterNr;
    case NrMethod::Nr4:
    case NrMethod::Mnr:
    case NrMethod::Dfnr:
    case NrMethod::Rn2:
    case NrMethod::Bnr:
    case NrMethod::Nnr:
        return Place::BeforeNr;
    }
    return Place::AfterNr;
}

void AetherAgcStage::setPlace(NrMethod method, std::optional<Place> place)
{
    m_places[static_cast<std::size_t>(method)] = place;
}

AetherAgcStage::Place AetherAgcStage::place(NrMethod method) const
{
    return m_places[static_cast<std::size_t>(method)].value_or(defaultPlace(method));
}

void AetherAgcStage::makeAgc(int sampleRate)
{
    m_rate = sampleRate;
    m_agc = std::make_unique<WcpAgc>(sampleRate, m_speed);
    applyLevels();
}

void AetherAgcStage::setEnabled(bool on, int sampleRate)
{
    if (on && !m_enabled) {
        if (sampleRate > 0 && (!m_agc || sampleRate != m_rate)) {
            makeAgc(sampleRate);
        }
        m_lastMethod.reset();  // whatever it heard last is old
        if (m_agc) {
            m_agc->reset();
        }
    }
    m_enabled = on;
}

void AetherAgcStage::setSpeed(const WcpAgc::Speed& speed)
{
    m_speed = speed;
    if (m_agc) {
        m_agc->setSpeed(speed);
    }
}

void AetherAgcStage::setOutputDb(double dbfs)
{
    if (!std::isfinite(dbfs)) {
        return;
    }
    m_outputDb = dbfs;
    applyLevels();
}

void AetherAgcStage::setVolumeDb(double db)
{
    if (!std::isfinite(db) || db == m_volumeDb) {
        return;
    }
    m_autoThreshold.shift(db - m_volumeDb);
    m_volumeDb = db;
    applyLevels();
}

void AetherAgcStage::applyLevels()
{
    if (m_agc) {
        m_agc->setOutputDb(m_outputDb + m_volumeDb);
        m_agc->setThresholdDb(m_thresholdDb + m_volumeDb);
    }
}

void AetherAgcStage::setThresholdDb(double dbfs)
{
    if (!std::isfinite(dbfs)) {
        return;
    }
    m_auto = false;
    m_thresholdDb = std::clamp(dbfs, kLowestDb, kHighestDb);
    applyLevels();
}

void AetherAgcStage::setAuto(bool on, std::optional<double> startDb)
{
    m_auto = on;
    if (on) {
        m_autoThreshold.restart(startDb ? std::optional<double>(*startDb + m_volumeDb) : std::nullopt);
    }
}

bool AetherAgcStage::process(Place here, NrMethod method, float* stereo, int frames,
                             int sampleRate, bool transmitting)
{
    if (!m_enabled || here != place(method)) {
        return false;
    }
    m_autoThreshold.setHolding(transmitting);
    if (transmitting || !stereo || frames <= 0) {
        return false;
    }
    if (!m_agc || sampleRate != m_rate) {
        makeAgc(sampleRate);
    }
    if (!m_agc->isValid()) {
        return false;
    }
    if (m_lastMethod && (*m_lastMethod != method || m_lastPlace != here)) {
        // Another noise reduction leaves another noise. Start from what stands.
        m_autoThreshold.restart(m_autoThreshold.thresholdDb());
        if (m_lastPlace != here) {
            m_agc->reset();
        }
    }
    m_lastMethod = method;
    m_lastPlace = here;
    if (m_auto) {
        m_autoThreshold.feed(stereo, frames, sampleRate);
        if (const auto threshold = m_autoThreshold.thresholdDb()) {
            m_thresholdDb = std::clamp(*threshold - m_volumeDb, kLowestDb, kHighestDb);
            applyLevels();
        }
    }
    // Column by column, so that the picture keeps time whatever the block.
    const int column = m_rate * AetherAgcLive::kColumnMs / 1000;
    for (int done = 0; done < frames;) {
        const int count = std::min(frames - done, std::max(column - m_columnFrames, 1));
        float* part = stereo + 2 * done;
        const auto peak = [part, count] {
            float most = 0.0f;
            for (int i = 0; i < count * 2; ++i) {
                most = std::max(most, std::abs(part[i]));
            }
            return most;
        };
        const float in = peak();
        m_agc->process(part, count);
        publish(in, peak(), count);
        done += count;
    }
    return true;
}

void AetherAgcStage::publish(float inPeak, float outPeak, int frames)
{
    m_inPeak = std::max(m_inPeak, inPeak);
    m_outPeak = std::max(m_outPeak, outPeak);
    m_columnFrames += frames;
    if (m_columnFrames < m_rate * AetherAgcLive::kColumnMs / 1000) {
        return;
    }
    const auto db = [this](float peak) {
        return peak > 1.0e-7f ? 20.0f * std::log10(peak) - static_cast<float>(m_volumeDb)
                              : AetherAgcLive::kFloorDb;
    };
    m_next.ring[m_next.columns % AetherAgcLive::kKept] =
        {db(m_inPeak), db(m_outPeak), static_cast<float>(m_agc->gainDb()),
         static_cast<float>(m_thresholdDb)};
    ++m_next.columns;
    m_next.autoSettled = autoThresholdDb() ? 1 : 0;
    m_live.publish(m_next);
    m_inPeak = m_outPeak = 0.0f;
    m_columnFrames = 0;
}

}  // namespace AetherSDR
