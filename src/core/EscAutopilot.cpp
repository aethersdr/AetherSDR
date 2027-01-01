#include "EscAutopilot.h"

#include <algorithm>
#include <numbers>
#include <utility>

namespace AetherSDR {

namespace {
constexpr int kStages = 3;
constexpr double kStageSeconds = 1.1;
constexpr double kHeardAfter = 0.35;   // a setting, by the meter, its averaging included
constexpr double kLastLag = 0.2;       // for the last readings of a measurement
constexpr double kSteerSeconds = 0.2;
constexpr double kBetweenSeconds = 0.5;  // at least, from one change to the next: each is two commands
constexpr double kCheckSeconds = 2.5;  // of readings, within the engine's history
constexpr double kNeighborGapHz = 600.0;
constexpr double kNeighborWidthHz = 2400.0;
constexpr double kSideMarginDb = 1.0;
constexpr double kMeterSkirtHz = 3000.0;
constexpr double kLeastTestGain = 0.25;
constexpr double kApartSeconds = 10.0;  // no longer lined up: then only chosen from
} // namespace

void EscAutopilot::resetEngines()
{
    for (DiversitySteering& engine : m_engines) { engine.reset(); }
    if (m_meter) { m_meter->reset(); }
    m_readings.clear();
    m_checkedFrom = m_now;
}

void EscAutopilot::begin(const Spot& spot, const Setting& current)
{
    m_spot = spot;
    // Interrupted while measuring, ESC still has a test setting.
    if (m_state == State::Measuring) { set(m_before); } else { m_current = current; m_next.reset(); }
    m_compare.reset();
    m_state = State::Settling;
    m_since = m_now;
    m_untilStep = 0;
    m_fit.reset();
    m_engines.clear();
    m_side = 0;
    m_sourceAt.reset();
    m_leaning.reset();
    m_retry = kRetrySeconds;
    const DiversitySteering::Band wanted{spot.lowHz, spot.highHz};
    const double near = kNeighborGapHz;
    const double far = kNeighborGapHz + kNeighborWidthHz;
    m_engines.emplace_back(spot.sampleRate, wanted, DiversitySteering::Band{spot.lowHz - far, spot.lowHz - near});
    m_engines.emplace_back(spot.sampleRate, wanted, DiversitySteering::Band{spot.highHz + near, spot.highHz + far});
    const DiversitySteering::Band meter{spot.carrierHz - kMeterHz, spot.carrierHz + kMeterHz};
    for (DiversitySteering& engine : m_engines) { engine.setSecondAllowed(m_secondAllowed); }
    m_meter.emplace(spot.sampleRate, meter, meter, kMeterSkirtHz);
    m_meter->setHistory(kStages * kStageSeconds + kLastLag + 0.5);
    m_meter->setHeld(m_held);
    for (DiversitySteering& engine : m_engines) { engine.setHeld(m_held); }
    m_readings.clear();
    m_checkedFrom = m_now;
}

void EscAutopilot::setHeld(bool held)
{
    if (held == m_held) { return; }
    m_held = held;
    for (DiversitySteering& engine : m_engines) { engine.setHeld(held); }
    if (m_meter) { m_meter->setHeld(held); }
    if (held) { return; }
    setComparing(false);
    resetEngines();
    m_steeredAt = m_now;
    if (m_state == State::Measuring) {
        set(m_before);
        m_state = State::Settling;
        m_since = m_now;
    }
}

void EscAutopilot::setComparing(bool on)
{
    if (on == isComparing()) { return; }
    if (on) {
        if (m_held || (m_state != State::Steering && m_state != State::NoSignal)) { return; }
        const auto each = m_engines[m_side].replayed();
        if (!each) { return; }
        m_compare = m_secondAllowed && each->secondDb > 0.0 ? Setting{m_current.phaseRad, m_current.gain, true}
                                                            : Setting{m_current.phaseRad, 0.0, false};
        m_next = m_compare;
        return;
    }
    m_compare.reset();
    m_readings.clear();  // the meter heard something else
    m_checkedFrom = m_now;
    m_setAt = m_now;
    m_next = m_current;
}

void EscAutopilot::setComparable(bool comparable)
{
    // Lined up at last: no need to sit out the wait.
    if (comparable && !m_comparable && m_state == State::NoSignal) { m_since = m_now - m_retry; }
    if (comparable != m_comparable) {
        m_apartFrom = m_now;
        // Nothing is worked out from both kinds of samples.
        if (comparable && m_fit) { resetEngines(); }
    }
    m_comparable = comparable;
}

void EscAutopilot::interrupted()
{
    m_readings.clear();
    m_checkedFrom = m_now;
    if (m_state != State::Measuring) { return; }
    set(m_before);
    m_state = State::Settling;
    m_since = m_now;
}

void EscAutopilot::setSecondAllowed(bool allowed)
{
    m_secondAllowed = allowed;
    for (DiversitySteering& engine : m_engines) { engine.setSecondAllowed(allowed); }
}

EscAutopilot::Source EscAutopilot::sourceOf(const Setting& s)
{
    return s.second ? Source::Second : s.gain > 0.0 ? Source::Both : Source::First;
}

bool EscAutopilot::settled(const Setting& advice)
{
    const Source source = sourceOf(advice);
    if (source == sourceOf(m_current)) {
        m_leaning.reset();
        return true;
    }
    if (m_leaning != source) {
        m_leaning = source;
        m_leaningSince = m_now;
    }
    // The first choice on a frequency doesn't wait.
    if (m_sourceAt && (m_now - *m_sourceAt < kSourceSeconds || m_now - m_leaningSince < kSourceSureSeconds)) {
        return false;
    }
    m_sourceAt = m_now;
    m_leaning.reset();
    return true;
}

void EscAutopilot::set(const Setting& setting)
{
    if (setting.phaseRad != m_current.phaseRad || setting.gain != m_current.gain
        || setting.second != m_current.second) {
        m_setAt = m_now;
    }
    if (m_current.second && !setting.second) {
        // ESC was off: whether its phase still holds has to show again.
        m_readings.clear();
        m_checkedFrom = m_now;
    }
    m_current = setting;
    if (!m_compare) { m_next = setting; }
}

std::optional<EscAutopilot::Setting> EscAutopilot::takeSetting()
{
    return m_held ? std::nullopt : std::exchange(m_next, std::nullopt);
}

void EscAutopilot::level(double db)
{
    // Between two settings a reading holds some of both.
    if (m_held || m_engines.empty() || m_current.second || m_compare || m_now - m_setAt < kHeardAfter) { return; }
    m_readings.push_back({m_now, m_current, db});
    std::erase_if(m_readings, [this](const Reading& r) { return m_now - r.at > kStages * kStageSeconds + kLastLag; });
}

std::vector<DiversitySteering::EscReading> EscAutopilot::readings(double since) const
{
    std::vector<DiversitySteering::EscReading> result;
    for (const Reading& r : m_readings) {
        if (r.at >= since) { result.push_back({m_now - r.at, r.with.phaseRad, r.with.gain, r.db}); }
    }
    return result;
}

void EscAutopilot::process(const std::complex<float>* a, const std::complex<float>* b, std::size_t count)
{
    if (m_held || m_engines.empty()) { return; }
    const auto most = static_cast<std::size_t>(std::max(1.0, 0.02 * m_spot.sampleRate));
    while (count > 0) {
        const std::size_t part = std::min(count, most - m_untilStep);
        for (DiversitySteering& engine : m_engines) { engine.process(a, b, part); }
        m_meter->process(a, b, part);
        a += part;
        b += part;
        count -= part;
        m_untilStep += part;
        m_now += static_cast<double>(part) / m_spot.sampleRate;
        if (m_untilStep == most) {
            m_untilStep = 0;
            step();
        }
    }
}

void EscAutopilot::measure(int stage)
{
    m_state = State::Measuring;
    m_stage = stage;
    m_since = m_now;
    // Turning the phase shows most with both equally loud.
    if (stage == 0) {
        m_testGain = std::clamp(m_meter->balance().value_or(1.0), kLeastTestGain, DiversitySteering::kMaxGain);
    }
    set({2.0 * std::numbers::pi * stage / kStages, m_testGain, false});
}

void EscAutopilot::step()
{
    const double passed = m_now - m_since;
    switch (m_state) {
    case State::Settling:
    case State::NoSignal:
        if (!m_compare && passed >= (m_state == State::Settling ? kStillSeconds : m_retry)) {
            if (!m_comparable) {
                m_fit.reset();
                m_state = State::NoSignal;
                m_since = m_now;
                return;
            }
            m_before = m_current;
            m_readings.clear();
            measure(0);
        } else if (m_state == State::NoSignal && m_now - m_steeredAt >= kSteerSeconds) {
            steer();
        }
        return;
    case State::Measuring:
        if (m_stage + 1 < kStages) {
            if (passed >= kStageSeconds) { measure(m_stage + 1); }
            return;
        }
        if (passed < kStageSeconds + kLastLag) { return; }
        m_fit = m_meter->escOffset(readings(0.0));
        m_since = m_now;
        m_checkedFrom = m_now;
        if (!m_fit) {
            m_state = State::NoSignal;
            m_retry = std::min(2.0 * m_retry, kLongestRetrySeconds);
            set(m_before);
            return;
        }
        m_state = State::Steering;
        steer();
        return;
    case State::Steering:
        if (!m_comparable) {
            if (m_now - m_apartFrom >= kApartSeconds) {
                m_fit.reset();
                m_state = State::NoSignal;
                m_since = m_now;
            }
            return;
        }
        if (m_now - m_steeredAt >= kSteerSeconds) { steer(); }
        return;
    }
}

DiversitySteering* EscAutopilot::engine()
{
    // The side whose neighbor is worth steering against.
    const double here = m_engines[m_side].replayed().value_or(DiversitySteering::Replayed{}).combinedDb;
    const double other = m_engines[1 - m_side].replayed().value_or(DiversitySteering::Replayed{}).combinedDb;
    if (other > here + kSideMarginDb) { m_side = 1 - m_side; }
    return &m_engines[m_side];
}

void EscAutopilot::steer()
{
    m_steeredAt = m_now;
    if (m_fit && !m_current.second && !m_compare && m_now - m_checkedFrom >= kCheckSeconds) {
        if (m_meter->escMoved(readings(m_now - kCheckSeconds), *m_fit)) {
            m_before = m_current;
            m_readings.clear();
            measure(0);
            return;
        }
    }
    const auto advice = engine()->advise(
        m_fit ? std::optional<double>(m_fit->offsetRad) : std::nullopt, m_current.phaseRad,
        m_current.gain, m_current.second);
    if (!advice) {
        m_leaning.reset();
        return;
    }
    const Setting next{advice->phaseRad, advice->gain, advice->second};
    if (m_now - m_setAt >= kBetweenSeconds && settled(next)) { set(next); }
}

std::optional<double> EscAutopilot::gainDb() const
{
    if ((m_state != State::Steering && m_state != State::NoSignal) || m_held) { return std::nullopt; }
    const auto gained = m_engines[m_side].replayed();
    if (!gained) { return std::nullopt; }
    return m_current.second ? gained->secondDb : m_current.gain > 0.0 && m_fit ? gained->combinedDb : 0.0;
}

std::optional<EscAutopilot::Picture> EscAutopilot::picture() const
{
    const std::optional<double> gained = gainDb();
    if (!gained) { return std::nullopt; }
    const DiversitySteering& engine = m_engines[m_side];
    const DiversitySteering::Replayed each = *engine.replayed();
    const double chosen = each.firstDb + *gained;
    const double second = each.firstDb + each.secondDb;
    return Picture{each.firstDb, second, !m_compare ? chosen : m_compare->second ? second : each.firstDb, chosen,
                   m_fit ? engine.map(m_fit->offsetRad) : std::vector<float>{}};
}

} // namespace AetherSDR
