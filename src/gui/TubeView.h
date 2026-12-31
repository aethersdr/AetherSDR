#pragma once

#include "StageView.h"

#include "core/ClientTube.h"

#include <QImage>
#include <QPixmap>

#include <array>
#include <cstdint>
#include <memory>

namespace AetherSDR {

// The tube's picture: its curve as a line of light, input level to the right
// and output level upward, bent by the drive in force. The voice's own samples
// glow on it, each where it went in and came out. To the right the same output
// runs on as a waveform, at the same height, with the input behind it. Below
// the curve stand the harmonics it gives a tone at the voice's level.
class TubeView : public StageView {
    Q_OBJECT

public:
    static constexpr int kFirstHarmonic = 2;
    static constexpr int kHarmonics = 7;  // the 2nd to the 8th
    using Harmonics = std::array<float, kHarmonics>;

    explicit TubeView(QWidget* parent = nullptr);

    void setTube(ClientTube* tube);

    // What comes out for a steady `input` at `driveDb`, as
    // ClientTube::process() applies the model, Bias and Dry/Wet, before Output
    // and without Tone, which is a filter and has no curve.
    [[nodiscard]] double outputFor(double input, double driveDb) const;
    // The Drive knob's setting, as far as the DSP goes along with it.
    [[nodiscard]] double setDriveDb() const;
    // The harmonics of a sine of `peak` through that curve, in dB below the
    // sine that comes out.
    [[nodiscard]] Harmonics harmonicsFor(double peak, double driveDb) const;

    [[nodiscard]] QString spokenState() const override;
    QSize sizeHint() const override { return {420, 280}; }

protected:
    bool advance(qint64 nowMs) override;
    void settle() override;
    bool takeSettingsChange() override;
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;

private:
    struct Settings {
        ClientTube::Model model{ClientTube::Model::A};
        float driveDb{0.0f};
        float bias{0.0f};
        float dryWet{1.0f};
        bool operator==(const Settings&) const = default;
    };

    [[nodiscard]] QRectF field() const;
    [[nodiscard]] QRectF curveRect() const;
    [[nodiscard]] QRectF waveRect() const;
    [[nodiscard]] QRectF harmonicRect() const;
    [[nodiscard]] double yFor(double output) const;
    [[nodiscard]] QPointF at(double input, double output) const;
    [[nodiscard]] QPolygonF curve(double from, double to, double driveDb) const;

    ClientTube* m_tube{nullptr};
    Settings m_set;
    double m_reach{1.1};  // the output axis runs from -m_reach to m_reach

    std::unique_ptr<TubeLive> m_live;
    std::uint32_t m_updates{0};
    qint64 m_lastVoiceMs{-1};
    qint64 m_shownMs{0};
    float m_level{0.0f};    // the input's peak, falling slowly
    float m_driveDb{0.0f};  // applied, Envelope included
    float m_shownDb{0.0f};  // the same, at reading pace
    float m_light{0.0f};    // 0 at rest, 1 with a voice
    Harmonics m_harmonics{};

    QPixmap m_dot;   // one sample
    QImage m_halo;   // the waveform's light
};

}  // namespace AetherSDR
