#pragma once

#include "core/dsp/AutoAgcThreshold.h"
#include "core/dsp/LiveSnapshot.h"
#include "core/dsp/NrTap.h"
#include "core/dsp/WcpAgc.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>

namespace AetherSDR {

// What AetherAGC did in the last moments, for its picture. Peaks, in dBFS.
struct AetherAgcLive {
    static constexpr int kColumnMs = 50;
    static constexpr int kKept = 32;
    static constexpr float kFloorDb = -140.0f;
    struct Column {
        float inDb{kFloorDb};
        float outDb{kFloorDb};
        float gainDb{0.0f};
        float thresholdDb{-60.0f};
    };
    std::uint32_t columns{0};         // ever written; the newest is (columns - 1) % kKept
    std::uint32_t autoSettled{0};     // Auto AGC runs and knows the noise
    std::array<Column, kKept> ring{};
};

// AetherAGC's block in the receive audio (#5704): WcpAgc, Auto AGC's threshold,
// and its place around the noise reduction. The audio path offers it the audio
// at both places; it works at one of them and leaves the other alone.
//
// Not thread-safe: the owner calls everything but readLive() under its DSP lock.
class AetherAgcStage {
public:
    enum class Place { BeforeNr, AfterNr };

    // As loud as a FLEX-8600's own AGC: band noise far over the threshold leaves
    // both at -31.5 dBFS rms at Med (measured on 40 m, slice volume 50).
    static constexpr double kOutputDb = -18.0;
    // The threshold, set by hand or by Auto AGC.
    static constexpr double kLowestDb = -120.0;
    static constexpr double kHighestDb = -10.0;

    // NR2 wants the level the band really has; it runs ahead of the AGC, as the
    // ruling on #5704 says. NNR wants a steady level and runs behind it. The
    // others stay behind an AGC too, where they have always been: the radio's.
    [[nodiscard]] static Place defaultPlace(NrMethod method);
    // The operator's choice for this method; nothing for the default.
    void setPlace(NrMethod method, std::optional<Place> place);
    [[nodiscard]] Place place(NrMethod method) const;

    // `sampleRate`: of the audio to come, so that the audio thread needn't make
    // the AGC; 0 if that isn't known yet.
    void setEnabled(bool on, int sampleRate = 0);
    [[nodiscard]] bool isEnabled() const { return m_enabled; }
    void setSpeed(const WcpAgc::Speed& speed);
    void setOutputDb(double dbfs);
    // What the radio has already turned the audio up or down by. Everything
    // here is without it, and the output follows it: an AGC would undo it.
    void setVolumeDb(double db);
    // By hand. Auto AGC lets go.
    void setThresholdDb(double dbfs);
    // `startDb`: remembered for this band and antenna.
    void setAuto(bool on, std::optional<double> startDb = std::nullopt);
    [[nodiscard]] bool isAuto() const { return m_auto; }
    [[nodiscard]] double thresholdDb() const { return m_thresholdDb; }
    // What Auto AGC would set for the noise it hears; nothing until it knows.
    [[nodiscard]] std::optional<double> autoThresholdDb() const
    { return m_auto && m_autoThreshold.noiseDb() && m_autoThreshold.thresholdDb()
          ? std::optional<double>(*m_autoThreshold.thresholdDb() - m_volumeDb) : std::nullopt; }
    [[nodiscard]] double gainDb() const { return m_agc && m_enabled ? m_agc->gainDb() : 0.0; }
    // Any thread.
    bool readLive(AetherAgcLive& live) const noexcept { return m_live.read(live); }

    // Interleaved stereo, in place. True if this is where the AGC works now.
    // Leaves the audio alone, and learns nothing from it, while transmitting.
    bool process(Place here, NrMethod method, float* stereo, int frames, int sampleRate,
                 bool transmitting);

private:
    void publish(float inPeak, float outPeak, int frames);
    void applyLevels();
    void makeAgc(int sampleRate);

    static constexpr std::size_t kMethods = static_cast<std::size_t>(NrMethod::Nnr) + 1;

    std::array<std::optional<Place>, kMethods> m_places{};
    std::unique_ptr<WcpAgc> m_agc;
    AutoAgcThreshold m_autoThreshold;
    WcpAgc::Speed m_speed{WcpAgc::kMedium};
    double m_outputDb{kOutputDb};
    double m_volumeDb{0.0};
    double m_thresholdDb{-60.0};
    int m_rate{0};
    bool m_enabled{false};
    bool m_auto{false};
    std::optional<NrMethod> m_lastMethod;
    Place m_lastPlace{Place::AfterNr};

    LiveSnapshot<AetherAgcLive> m_live;
    AetherAgcLive m_next;
    float m_inPeak{0.0f};
    float m_outPeak{0.0f};
    int m_columnFrames{0};
};

}  // namespace AetherSDR
