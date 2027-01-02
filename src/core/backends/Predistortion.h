#pragma once

#include <QMetaType>
#include <QString>

namespace AetherSDR {

// Predistortion computed on this computer: the backend sends the transmit audio
// of one slice through a corrector that learns from a sample of the transmitted
// signal. Gated by capabilities().desktopPredistortion;
// IRadioBackend::requestPredistortion drives it. Nothing here keys a radio.
struct PredistortionPath {
    int sliceId{-1};
    bool lower{false};           // LSB
    int rxLowHz{0}, rxHighHz{0}; // the slice's receive filter; below zero for LSB
    int txLowHz{0}, txHighHz{0}; // the operator's transmit filter, audio frequencies
    double txMinusCenterHz{0};   // the carrier, seen from the center of the feedback
    int feedbackRateHz{0};       // 0: no feedback, the audio goes out uncorrected
    bool operator==(const PredistortionPath&) const = default;
    bool valid() const { return sliceId >= 0 && rxHighHz > rxLowHz && txLowHz >= 0 && txHighHz > txLowHz; }
};

struct PredistortionRequest {
    enum class Action {
        Engage,      // take over the slice's audio on `path`
        Move,        // the same slice, and another path: what was learned is dropped
        Correct,     // `correct`: off is the same path without correction
        Relearn,     // the station changed: drop what was learned
        Release,     // back to the radio's own audio path, after the transmission
    };
    Action action{Action::Release};
    PredistortionPath path;      // Engage and Move
    bool correct{true};          // Engage and Correct
    bool valid() const
    {
        return (action != Action::Engage && action != Action::Move) || path.valid();
    }
};

struct PredistortionStatus {
    enum class State {
        Off,
        Starting,
        Waiting,       // engaged, not transmitting
        Uncorrected,   // transmitting, and told not to correct
        Searching,     // looking for the signal in the feedback
        Learning,      // found, no curve yet
        Correcting,
        Lost,          // feedback lost: uncorrected, and it starts over
        Fault,
    };
    State state{State::Off};
    int sliceId{-1};
    QString reason;              // Off: why, if the operator did not ask for it
    bool held{false};            // corrects with the curve of an earlier transmission
    bool loudEnough{true};       // whether speech has reached the top of the curve
    double delayMs{0};
    double coherence{0};
    double peakFeedback{0};      // of the receiver's full scale, this transmission
    double peakDrive{0};         // of full scale
    int fits{0};
    int relearned{0};
    quint64 feedbackGaps{0};
    quint64 missingAudio{0};     // blocks sent without audio
    double worstAnswerMs{0};
    bool engaged() const { return state != State::Off; }
};

} // namespace AetherSDR

Q_DECLARE_METATYPE(AetherSDR::PredistortionStatus)
