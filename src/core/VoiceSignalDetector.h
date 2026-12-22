#pragma once

#include <QVector>
#include <QString>
#include <QPair>

#include <optional>

namespace AetherSDR {

// A signal region detected in a single FFT frame.
struct DetectedVoiceSignal {
    double  freqMhz;   // wideband: region center; a segment of 1.8 kHz or more:
                       // peak snapped to the whole kHz on its carrier side;
                       // a narrower segment: its peak bin
    float   peakDbm;   // loudest bin within the region
    QString mode;      // "USB" or "LSB"
    double  widthHz;   // detected bandwidth (useful for QRM notch width)
};

// Returns true if a band-plan segment label designates a voice allocation
// (PHONE, SSB, USB, AM, FM/RPT) or an all-mode allocation (ALL, ALLA).
bool isVoiceSegmentLabel(const QString& label);

// Detects signals in one panadapter's FFT frames. The scratch buffers make an
// instance single-pan and single-thread.
class VoiceSignalDetector {
public:
    // Reports a region at least 6 dB above the floor (after a ±400 Hz gap fill)
    // whose peak is at least 13 dB above it. With voice ranges, a region of
    // 1.8 kHz or more must touch one. 1.8-8 kHz regions split once at an 8 dB
    // valley; wider ones give one marker at their center. Without a measured
    // floor, the frame's 10th percentile is used. USB/LSB override the heuristic.
    QVector<DetectedVoiceSignal> detect(
        const QVector<float>& binsDbm,
        double centerMhz,
        double bandwidthMhz,
        const QVector<QPair<double, double>>& voiceRangesMhz = {},
        std::optional<float> rollingNoiseFloorDbm = std::nullopt,
        const QString& sliceMode = {});

private:
    struct Frame;
    static void tryAppend(const Frame& frame, QVector<DetectedVoiceSignal>& results,
                          int lo, int hi, const QString& mode);
    QVector<float> m_percentileScratch;
    QVector<QPair<double, double>> m_panRangesScratch;
    QVector<bool> m_inVoiceScratch;
    QVector<int> m_windowScratch;
    QVector<float> m_filledScratch;
};

// Format a peak-dBm value as an S-meter label, rounded UP to the next unit.
// Scale: S9 = -73 dBm, 6 dB/S-unit.  Examples: -85 → "S8", -63 → "S9+10".
QString sLabel(float dbm);

} // namespace AetherSDR
