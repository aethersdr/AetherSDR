#pragma once

#include "DecoderAudioModel.h"
#include "core/TuningEstimator.h"

#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include <memory>
#include <vector>

namespace AetherSDR {

class RadioModel;
class SliceModel;
struct DecoderPcmBlock;

// Tuning indicator (#1494): where the selected slice's CW signal sits against
// the CW pitch. It reads its own pre-monitor audio route
// (DecoderAudioModel::Consumer::TuningIndicator), so it works whichever CW
// decoder is selected, or none. Visual only: it never tunes.
//
// One reading, for the slice it is given (MainWindow gives the active slice).
// Hidden outside CW. "No signal" until TuningSteadiness trusts a reading, while
// transmitting and for kTxTailMs after (our own sending reaches the receive
// audio). A trusted reading can follow the dial through nearby frequencies
// while new PCM settles. Source, pitch, filter and mode changes clear it.
class TuningIndicatorModel final : public QObject {
    Q_OBJECT
public:
    enum class State { Hidden, NoSignal, Centered, Off };
    struct Reading {
        State state = State::Hidden;
        int offsetHz = 0;        // slice minus signal in RF terms (+ = tuned above it); Centered / Off only
        int segment = 0;         // the block: 0 = center segment, -n..+n
        int segmentsPerSide = 0; // segments each side of the center one
        DecoderAudioModel::RouteStatus routeStatus = DecoderAudioModel::RouteStatus::Inactive;
        bool operator==(const Reading&) const = default;
    };

    static constexpr int kCenteredHz = 20; // the center segment: +/-20 Hz
    static constexpr int kSegmentHz = 40;  // every other segment
    static constexpr int kTxTailMs = 500;  // still blank this long after transmit
    static constexpr int kStaleMs = 1000;  // no audio this long: no signal
    static constexpr int kGapHoldMs = 1500; // a trusted reading stays this long through a gap
    static constexpr int kRetuneSkipMs = 300; // in-flight PCM has no dial-frequency metadata

    explicit TuningIndicatorModel(RadioModel& radio, QObject* parent = nullptr);
    ~TuningIndicatorModel() override;

    void setSlice(SliceModel* slice);
    int sliceId() const;
    const Reading& reading() const { return m_reading; }

    // A steadiness reading -> what the bar shows. `sign` is
    // cwReceiveSidebandSign(): +1 CWU, -1 CWL, so in both the block follows the
    // operator's tuning: right = tuned above the signal, left = below.
    static Reading mapReading(const TuningSteadiness::Reading& steady, int pitchHz,
                              TuningEstimator::Window window, int sign);

signals:
    void readingChanged();

private:
    void refresh();
    void clearHold();
    void clearAnalysis();
    void publish();
    void onRetuned(double mhz);
    void onPcm(const DecoderPcmBlock& block);
    void onTransmitting(bool transmitting);

    RadioModel& m_radio;
    std::unique_ptr<DecoderAudioModel> m_audio;
    QPointer<SliceModel> m_slice;
    QList<QMetaObject::Connection> m_sliceConnections;
    TuningEstimator m_estimator;
    TuningSteadiness m_steadiness;
    TuningSteadiness::Reading m_shown; // the trusted reading shown, held through gaps
    PcmEpochLease m_shownSource;
    int m_untrustedFrames = 0;
    std::vector<float> m_buffer;
    int m_sinceFrame = 0;
    int m_skipSamples = 0;
    bool m_active = false;
    bool m_transmitting = false;
    double m_frequencyMhz = 0.0;
    int m_filterLow = 0;
    int m_filterHigh = 0;
    int m_pitchHz = 0;
    int m_sign = 1;
    TuningEstimator::Window m_window{0, 0};
    TuningEstimator::Window m_noiseBand{0, 0};
    QTimer m_stale;
    QTimer m_retuneHold;
    Reading m_reading;
};

} // namespace AetherSDR
