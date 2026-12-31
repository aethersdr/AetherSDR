#pragma once

#include "ClientEqFftAnalyzer.h"
#include "StageView.h"

#include "core/dsp/NrTap.h"

#include <deque>
#include <vector>

namespace AetherSDR {

// The picture on AetherRX's AetherNR page: the spectrum of the received audio
// before and after the noise reduction, one over the other. What stands
// between them is what the method took out.
//
// Both spectra are measured, from the same moment. While no method runs, the
// received audio alone still shows, in the resting colors.
class NrView final : public StageView {
    Q_OBJECT

public:
    explicit NrView(QWidget* parent = nullptr);
    ~NrView() override;

    void setTap(NrTap* tap);
    // What the receive filter lets through, in audio Hz; 0, 0 for not known.
    void setFilterEdges(int lowHz, int highHz);

    // The spectra as drawn at `hz`, in dB.
    [[nodiscard]] float beforeDb(float hz) const { return at(m_before, hz); }
    [[nodiscard]] float afterDb(float hz) const { return at(m_after, hz); }
    // How much quieter the audio is between the words, in dB; negative while
    // there is no telling.
    [[nodiscard]] float lessNoiseDb() const { return m_shownDb; }

    [[nodiscard]] QString spokenState() const override;
    QSize minimumSizeHint() const override { return {160, 100}; }
    QSize sizeHint() const override { return {420, 190}; }

protected:
    bool advance(qint64 nowMs) override;
    void settle() override;
    [[nodiscard]] bool listensWhenOff() const override { return true; }
    bool takeSettingsChange() override;
    void paintStill(QPainter& p, const Palette& c) override;
    void paintLive(QPainter& p, const Palette& c) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    struct Level {
        qint64 ms;
        float before;
        float after;
    };

    [[nodiscard]] QRectF plot() const;
    [[nodiscard]] double topHz() const;
    [[nodiscard]] double xOf(double hz) const;
    [[nodiscard]] float at(const std::vector<float>& bins, float hz) const;
    [[nodiscard]] QPolygonF spectrum(const std::vector<float>& bins) const;
    void watch(bool on);
    void measureNoise(qint64 nowMs, const NrLive& live);

    NrTap* m_tap{nullptr};
    bool m_watching{false};
    int m_lowHz{0};
    int m_highHz{0};
    bool m_edgesChanged{false};

    ClientEqFftAnalyzer m_beforeFft;
    ClientEqFftAnalyzer m_afterFft;
    std::vector<float> m_before;
    std::vector<float> m_after;
    double m_rate{24000.0};
    NrMethod m_method{NrMethod::None};
    std::uint32_t m_blocks{0};
    qint64 m_flowMs{0};
    float m_topDb{-20.0f};     // the level at the field's top

    std::deque<Level> m_levels;
    float m_lessDb{-1.0f};
    float m_shownDb{-1.0f};    // the reading, changed a few times a second
    qint64 m_shownMs{0};
};

}  // namespace AetherSDR
