#pragma once

// The mini-pan's trace pipeline: averages, de-combs, smooths and cuts the source
// pan's FFT frames with the mini-pan's own settings. No widgets and no radio.
// Whatever averaging the radio did is already in the frames and cannot be undone.

#include "core/MiniPanSettings.h"
#include "core/dsp/SpectralEnvelope.h"
#include "core/dsp/SpectrumTemporalAverage.h"
#include "gui/FftTraceDecomb.h"

#include <QString>
#include <QVector>

#include <optional>
#include <vector>

namespace AetherSDR {

class MiniPanTrace {
public:
    struct Frame {
        QString panId;              // a different pan starts the history afresh
        QVector<float> bins;        // dBm, across the whole source pan
        double centerMhz{0.0};
        double bandwidthMhz{0.0};
        float  minDbm{-130.0f};     // the scale the source pan is drawn with
        float  maxDbm{-40.0f};
    };
    struct View {
        QVector<float> bins;
        QVector<float> peaks;       // empty unless Peak Hold is on
        float minDbm{0.0f};
        float maxDbm{0.0f};
    };

    // Turning averaging or Peak Hold off discards what it had accumulated.
    void setSettings(const MiniPanSettings::Display& settings);
    void reset();

    // Every frame feeds the average. Returns the view to draw, or nothing when
    // the FFT FPS limit skips this one. `nowSec` is any steady clock.
    std::optional<View> process(const Frame& frame, double viewCenterMhz, double viewSpanMhz,
                                int viewWidthPx, double nowSec);

private:
    void average(QVector<float>& bins, double lowHz, double hzPerBin, double elapsedSec);
    void smooth(QVector<float>& bins, double hzPerBin, double viewLowHz, double viewSpanHz,
                int viewWidthPx);
    void holdPeaks(const QVector<float>& bins, double lowHz, double hzPerBin, double elapsedSec);
    void trackFloor(const QVector<float>& bins, double elapsedSec);

    MiniPanSettings::Display m_settings;
    QString m_panId;
    std::optional<SpectrumTemporalAverage> m_average;
    int m_averageBins{0};
    SpectralEnvelope m_envelope;
    DecombScratch m_decombScratch;
    std::vector<double> m_smoothScratch;
    QVector<float> m_peaks;         // per source bin, from m_peakLowHz up
    double m_peakLowHz{0.0};
    double m_peakHzPerBin{0.0};
    std::optional<float> m_floorDbm;
    double m_lastFrameSec{0.0};
    double m_nextViewSec{0.0};
};

} // namespace AetherSDR
