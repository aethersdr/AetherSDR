#include "TxLinearityRun.h"

#include <algorithm>
#include <cmath>

namespace AetherSDR {

const TxLinearityRun::Power* TxLinearityRun::powerOf(const Powers& powers, const QString& source)
{
    const auto it = std::ranges::find(powers, source, &Power::source);
    return it == powers.end() ? nullptr : &*it;
}

void TxLinearityRun::addPower(Powers& to, const QString& source, const QString& name, double watts, double peakWatts)
{
    auto it = std::ranges::find(to, source, &Power::source);
    if (it == to.end()) {
        it = to.insert(to.end(), Power{source, name, {}, 0.0});
    }
    it->watts.add(watts);
    it->peakWatts = std::max(it->peakWatts, peakWatts);
}

void TxLinearityRun::addVoice(const txlin::LiveSnapshot& s)
{
    // A pause repeats the last figures; it is not more of the voice.
    if (!s.figuresValid || s.measuredAtMs == m_newestSpeechMs) {
        return;
    }
    m_newestSpeechMs = s.measuredAtMs;
    occupiedHz.add(s.occupiedHz());
    noiseFloorDb.add(s.noiseFloorDb);
    if (s.powerValid) {
        peakToAverageDb.add(s.peakToAverageDb);
    }
    const txlin::SpillSide* const sides[] = {&s.lower, &s.upper};
    for (std::size_t i = 0; i < 2; ++i) {
        if (sides[i]->valid) {
            spillDb[i].add(sides[i]->shoulderDb, sides[i]->limitedByFloor);
        }
        if (sides[i]->valid && sides[i]->adjacentValid) {
            adjacentDb[i].add(sides[i]->adjacentDb, sides[i]->limitedByFloor);
        }
    }
    for (const txlin::SplatterEvent& e : s.events) {
        if (e.atMs >= startedAtMs && e.atMs > m_newestBurstMs) {
            m_newestBurstMs = e.atMs;
            ++bursts;
        }
    }
    if (s.averageDb.empty()) {
        return;
    }
    // Another filter or carrier: the picture starts over, on the new one.
    if (s.averageDb.size() != m_power.size() || s.startHz != startHz || s.stepHz != stepHz
        || s.filterLowHz != filterLowHz || s.filterHighHz != filterHighHz) {
        m_power.assign(s.averageDb.size(), 0.0);
        m_spectra = 0;
        startHz = s.startHz;
        stepHz = s.stepHz;
        filterLowHz = s.filterLowHz;
        filterHighHz = s.filterHighHz;
    }
    for (std::size_t i = 0; i < m_power.size(); ++i) {
        m_power[i] += std::pow(10.0, 0.1 * static_cast<double>(s.averageDb[i]));
    }
    ++m_spectra;
}

std::vector<float> TxLinearityRun::spectrumDb() const
{
    std::vector<float> out(m_power.size());
    std::transform(m_power.begin(), m_power.end(), out.begin(), [this](double sum) {
        return static_cast<float>(10.0 * std::log10(std::max(1e-20, sum / std::max(1, m_spectra))));
    });
    return out;
}

} // namespace AetherSDR
