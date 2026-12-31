#pragma once

#include "core/dsp/AutoAgcThreshold.h"
#include "core/dsp/NrTap.h"
#include "core/dsp/WcpAgc.h"

#include <array>
#include <memory>
#include <optional>

namespace AetherSDR {

// AetherAGC's block in the receive audio (#5704): WcpAgc, Auto AGC's threshold,
// and its place around the noise reduction. The audio path offers it the audio
// at both places; it works at one of them and leaves the other alone.
//
// Not thread-safe: the owner calls everything under its DSP lock.
class AetherAgcStage {
public:
    enum class Place { BeforeNr, AfterNr };

    // NR2 wants the level the band really has; it runs ahead of the AGC, as the
    // ruling on #5704 says. NNR wants a steady level and runs behind it. The
    // others stay behind an AGC too, where they have always been: the radio's.
    [[nodiscard]] static Place defaultPlace(NrMethod method);
    // The operator's choice for this method; nothing for the default.
    void setPlace(NrMethod method, std::optional<Place> place);
    [[nodiscard]] Place place(NrMethod method) const;

    void setEnabled(bool on);
    [[nodiscard]] bool isEnabled() const { return m_enabled; }
    void setSpeed(const WcpAgc::Speed& speed);
    void setOutputDb(double dbfs);
    // By hand. Auto AGC lets go.
    void setThresholdDb(double dbfs);
    // `startDb`: remembered for this band and antenna.
    void setAuto(bool on, std::optional<double> startDb = std::nullopt);
    [[nodiscard]] bool isAuto() const { return m_auto; }
    [[nodiscard]] double thresholdDb() const { return m_thresholdDb; }
    [[nodiscard]] double gainDb() const { return m_agc && m_enabled ? m_agc->gainDb() : 0.0; }

    // Interleaved stereo, in place. True if this is where the AGC works now.
    // Leaves the audio alone, and learns nothing from it, while transmitting.
    bool process(Place here, NrMethod method, float* stereo, int frames, int sampleRate,
                 bool transmitting);

private:
    static constexpr std::size_t kMethods = static_cast<std::size_t>(NrMethod::Nnr) + 1;

    std::array<std::optional<Place>, kMethods> m_places{};
    std::unique_ptr<WcpAgc> m_agc;
    AutoAgcThreshold m_autoThreshold;
    WcpAgc::Speed m_speed{WcpAgc::kMedium};
    double m_outputDb{-12.0};
    double m_thresholdDb{-60.0};
    int m_rate{0};
    bool m_enabled{false};
    bool m_auto{false};
    std::optional<NrMethod> m_lastMethod;
    Place m_lastPlace{Place::AfterNr};
};

}  // namespace AetherSDR
