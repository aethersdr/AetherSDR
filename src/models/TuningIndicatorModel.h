#pragma once

#include "DecoderAudioModel.h"
#include "core/TuningEstimator.h"

#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include <array>
#include <memory>
#include <vector>

namespace AetherSDR {

class RadioModel;
class SliceModel;
struct DecoderPcmBlock;

// Tuning indicator (#1494): where the selected slice's signal sits against its
// target: in CW the pitch; in RTTY each of the two tones against the slice's
// Mark and Shift. It reads its own pre-monitor audio route
// (DecoderAudioModel::Consumer::TuningIndicator), so it works whichever
// decoder is selected, or none. Visual only: it never tunes.
//
// One reading, for the slice it is given (MainWindow gives the active slice).
// Hidden outside CW and RTTY. "No signal" until TuningSteadiness trusts a
// reading, while transmitting and for kTxTailMs after (our own sending reaches
// the receive audio). A trusted reading can follow the dial through nearby
// frequencies while new PCM settles. Source, pitch, Mark, Shift, filter and
// mode changes clear it. RTTY tones are named by RF, lower and upper, never
// mark and space: the model cannot know whether a station is reversed.
class TuningIndicatorModel final : public QObject {
    Q_OBJECT
public:
    enum class State { Hidden, NoSignal, Centered, Off };
    // One RTTY tone: NoSignal, Centered or Off, as a CW reading.
    struct Tone {
        State state = State::NoSignal;
        int offsetHz = 0; // slice minus this tone in RF terms
        int segment = 0;  // this tone's block: 0 = its center segment
        bool operator==(const Tone&) const = default;
    };
    struct Reading {
        State state = State::Hidden; // RTTY: Centered only when both tones are; Off when either reads
        int offsetHz = 0;        // slice minus signal in RF terms (+ = tuned above it); Centered / Off only
                                 // (RTTY: the two tones' mean, when both read)
        int segment = 0;         // the block: 0 = center segment, -n..+n (CW)
        int segmentsPerSide = 0; // segments each side of the center one (RTTY: per tone)
        bool rtty = false;       // two tones, below
        Tone lower;              // RTTY: the lower RF tone (the S line)
        Tone upper;              // RTTY: the upper RF tone (the M line, the dial)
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

    // The two RTTY tones -> what the bar shows. RTTY audio is lower sideband
    // with the dial at the mark (a FLEX-8400; SimBackend models it, #7420): the
    // upper RF tone sounds at `markHz`, the lower one Shift above it, and a
    // tone above its target is a station below the slice, as in CWL.
    static constexpr int kRttySign = -1;
    static Reading mapRttyReading(const TuningSteadiness::Reading& lower, const TuningSteadiness::Reading& upper,
                                  int markHz, int shiftHz);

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

    // One tone's analysis: CW has one, RTTY two (lower RF tone, then upper).
    struct Track {
        TuningEstimator::Window window{0, 0};
        TuningEstimator::Window noiseBand{0, 0};
        int competingSkipBins = TuningEstimator::kCompetingSkipBins;
        TuningSteadiness steadiness;
        TuningSteadiness::Reading shown; // the trusted reading shown, held through gaps
        PcmEpochLease shownSource;
        int untrustedFrames = 0;
    };
    int trackCount() const { return m_rtty ? 2 : 1; }
    void clearShown();

    RadioModel& m_radio;
    std::unique_ptr<DecoderAudioModel> m_audio;
    QPointer<SliceModel> m_slice;
    QList<QMetaObject::Connection> m_sliceConnections;
    TuningEstimator m_estimator;
    std::array<Track, 2> m_tracks;
    std::vector<float> m_buffer;
    int m_sinceFrame = 0;
    int m_skipSamples = 0;
    bool m_active = false;
    bool m_rtty = false;
    bool m_transmitting = false;
    double m_frequencyMhz = 0.0;
    int m_filterLow = 0;
    int m_filterHigh = 0;
    int m_pitchHz = 0;
    int m_markHz = 0;
    int m_shiftHz = 0;
    int m_sign = 1;
    QTimer m_stale;
    QTimer m_retuneHold;
    Reading m_reading;
};

} // namespace AetherSDR
