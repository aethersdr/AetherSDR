#include "IqStreamCapture.h"

#include <algorithm>

namespace AetherSDR::txlin {

IqStreamCapture::IqStreamCapture(double fullScale, std::string description)
    : m_scale(float(1.0 / (fullScale > 0.0 ? fullScale : 1.0)))
    , m_description(std::move(description))
{
}

bool IqStreamCapture::start(const CaptureConfig& config)
{
    if (config.frameSamples < 64) {
        return false;
    }
    m_config = config;
    m_frame.assign(std::size_t(config.frameSamples), {});
    m_filled = 0;
    m_gateOpen = false;
    m_running = true;
    return true;
}

void IqStreamCapture::stop()
{
    m_running = false;
    m_gateOpen = false;
    m_filled = 0;
}

void IqStreamCapture::setGateOpen(bool open)
{
    // A frame that straddles the gate would mix settling with steady state.
    if (m_gateOpen != open) {
        m_filled = 0;
    }
    m_gateOpen = open;
}

void IqStreamCapture::noteLost(const std::string& reason)
{
    if (m_running && m_errorCallback) {
        m_errorCallback(reason);
    }
}

void IqStreamCapture::feed(std::span<const float> interleaved, double sampleRateHz)
{
    const std::size_t pairs = interleaved.size() / 2;
    m_received += pairs;
    if (!m_running || !m_gateOpen || !m_frameCallback || sampleRateHz <= 0.0) {
        return;
    }
    if (sampleRateHz != m_rate) {
        m_filled = 0;
        m_rate = sampleRateHz;
    }
    const double limit = std::pow(10.0, kFeedbackOverloadDbfs / 20.0);
    for (std::size_t i = 0; i < pairs; ++i) {
        m_frame[m_filled++] = {interleaved[2 * i] * m_scale, interleaved[2 * i + 1] * m_scale};
        if (m_filled < m_frame.size()) {
            continue;
        }
        m_filled = 0;
        CaptureFrame frame;
        frame.feedback = m_frame;
        frame.sampleRateHz = m_rate;
        frame.centerFreqHz = m_config.centerFreqHz;
        frame.clipped = saturatedFraction(m_frame, limit) > kClippedFractionThreshold;
        frame.silent = std::all_of(m_frame.begin(), m_frame.end(), [](const std::complex<float>& s) {
            return s.real() == 0.0f && s.imag() == 0.0f;
        });
        m_frameCallback(frame);
        if (!m_running || !m_gateOpen) {
            return;   // the callback ended the run
        }
    }
}

}  // namespace AetherSDR::txlin
