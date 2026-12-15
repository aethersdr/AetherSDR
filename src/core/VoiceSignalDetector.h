#pragma once

#include <QVector>
#include <QString>
#include <QPair>

#include <optional>

namespace AetherSDR {

// A voice-bandwidth SSB signal detected in a single FFT frame.
struct DetectedVoiceSignal {
    double  freqMhz;   // carrier edge frequency (left for USB, right for LSB)
    float   peakDbm;   // loudest bin within the region
    QString mode;      // "USB" or "LSB"
    double  widthHz;   // detected bandwidth (useful for QRM notch width)
};

// Returns true if a band-plan segment label designates a voice allocation
// (PHONE, SSB, USB, AM, FM/RPT).
bool isVoiceSegmentLabel(const QString& label);

// Reuses scratch storage for successive FFT frames from one panadapter.
class VoiceSignalDetector {
public:
    // Empty voice ranges allow detections across the pan. Without a measured
    // floor, use the frame's 10th percentile. USB and LSB override the
    // energy-asymmetry heuristic.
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
    QVector<float> m_sortedScratch;
    QVector<bool> m_inVoiceScratch;
    QVector<float> m_filledScratch;
};

// Format a peak-dBm value as an S-meter label, rounded UP to the next unit.
// Scale: S9 = -73 dBm, 6 dB/S-unit.  Examples: -85 → "S8", -63 → "S9+10".
QString sLabel(float dbm);

} // namespace AetherSDR
