#pragma once

#include "ITxCaptureSource.h"

#include <cstdint>

namespace AetherSDR::txlin {

// Turns a stream of interleaved receiver IQ into fixed frames for the two-tone
// test. It knows nothing about where the IQ comes from: the owner feeds it and
// says what full scale is, so an HPSDR feedback receiver fits the same place.
// Used on one thread.
class IqStreamCapture final : public ITxCaptureSource {
public:
    IqStreamCapture(double fullScale, std::string description);

    bool start(const CaptureConfig& config) override;
    void stop() override;
    [[nodiscard]] bool hasReferenceChannel() const override { return false; }
    [[nodiscard]] std::string describe() const override { return m_description; }
    void setFrameCallback(FrameCallback callback) override { m_frameCallback = std::move(callback); }
    void setErrorCallback(ErrorCallback callback) override { m_errorCallback = std::move(callback); }
    void setGateOpen(bool open) override;
    [[nodiscard]] std::uint64_t samplesReceived() const override { return m_received; }

    void feed(std::span<const float> interleaved, double sampleRateHz);
    // Samples were lost on the way: a frame must not span the hole, because the
    // phase step in it would read as distortion.
    void noteGap() { m_filled = 0; }
    // The stream is gone for good.
    void noteLost(const std::string& reason);

private:
    const float m_scale;
    const std::string m_description;
    CaptureConfig m_config;
    bool m_running = false;
    bool m_gateOpen = false;
    double m_rate = 0.0;
    std::uint64_t m_received = 0;
    std::vector<std::complex<float>> m_frame;
    std::size_t m_filled = 0;
    FrameCallback m_frameCallback;
    ErrorCallback m_errorCallback;
};

}  // namespace AetherSDR::txlin
