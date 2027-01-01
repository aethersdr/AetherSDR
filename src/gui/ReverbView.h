#pragma once

#include "StageView.h"

#include "core/ClientReverb.h"

#include <array>
#include <vector>

namespace AetherSDR {

// The picture on AetherTX's Reverb page: a look into the room. The voice is at
// the opening, and every sound travels from there into the depth, wall by wall,
// fading as it goes.
//
// The depth is time. The first wall is lit when the first echo comes back, the
// next ones stand as far apart as the echoes do, and the room ends where the
// reverb is 60 dB down. A wall's light is the voice's measured level of that
// moment ago, less what the reverb has lost since.
class ReverbView final : public StageView {
    Q_OBJECT

public:
    explicit ReverbView(QWidget* parent = nullptr);

    void setReverb(ClientReverb* reverb);

    // The reverb's level against the voice's, in percent, measured.
    [[nodiscard]] float reverbPercent() const { return m_percent; }
    // How loud the sound of `seconds` ago still is, in dB, by the picture.
    [[nodiscard]] double ringingDb(double seconds) const;
    // When the walls are lit, in seconds after the sound.
    [[nodiscard]] const std::vector<double>& walls() const { return m_walls; }

    [[nodiscard]] QString spokenState() const override;
    QSize sizeHint() const override { return {420, 220}; }
    QSize minimumSizeHint() const override { return {160, 90}; }

protected:
    bool advance(qint64 nowMs) override;
    void settle() override;
    bool takeSettingsChange() override;
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    // As long as the longest Decay, with its Pre-delay.
    static constexpr int kHistory = 5200 / ReverbLive::kHopMs;

    struct Settings {
        float firstMs{0.0f};
        float spacingMs{0.0f};
        float decayS{0.0f};
        float damping{0.0f};
        float mix{0.0f};
        bool operator==(const Settings&) const = default;
    };

    [[nodiscard]] QRectF field() const;
    [[nodiscard]] QRectF room() const;
    [[nodiscard]] QRectF wallAt(double seconds) const;
    [[nodiscard]] double endS() const;
    // The loudest the voice was between two moments ago.
    [[nodiscard]] float voiceDb(double fromS, double toS) const;
    [[nodiscard]] double lostDb(double seconds) const;
    void placeWalls();

    ClientReverb* m_reverb{nullptr};
    Settings m_set;
    std::vector<double> m_walls;

    std::array<float, kHistory> m_voice;
    int m_newest{0};
    quint32 m_hops{0};
    qint64 m_flowMs{0};
    float m_level{0.0f};       // the voice now, 0 to 1
    float m_steadyDb{-120.0f}; // for reduced motion
    double m_voiceSq{0.0};
    double m_reverbSq{0.0};
    float m_percent{0.0f};
};

}  // namespace AetherSDR
