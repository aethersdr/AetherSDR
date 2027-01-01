#pragma once

#include "core/backends/WaveformEnvRequest.h"

#include <QMetaType>
#include <QString>

#include <complex>
#include <vector>

namespace AetherSDR {

// A waveform hosted by the client: the radio offers `radioMode` in each slice's
// mode list, rides it on `underlyingMode`, and hands the client the slice's
// passband to demodulate and modulate itself. Gated by
// capabilities().waveformHost; IRadioBackend::requestWaveformSession opens and
// drives one.
struct WaveformSpec {
    QString name;            // the radio's handle; no other client may be using it
    QString radioMode;       // the mode the radio offers, e.g. "RAD2"
    QString underlyingMode;  // the radio mode it rides on, e.g. "DIGU"
    QString version;
    int rxFilterLowHz{0};
    int rxFilterHighHz{0};
    int rxFilterDepth{0};
    bool transmits{true};

    // The passband the waveform streams carry, in both directions.
    static constexpr int kSampleRateHz = 24000;
    static constexpr int kMaxModeChars = 16;
    static constexpr int kMaxVersionChars = 16;

    // A mode as the radio's mode list carries it: uppercase letters and digits.
    static bool modeTokenValid(const QString& mode)
    {
        if (mode.isEmpty() || mode.size() > kMaxModeChars) { return false; }
        for (const QChar ch : mode) {
            const ushort c = ch.unicode();
            if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) { return false; }
        }
        return true;
    }
    static bool versionValid(const QString& version)
    {
        if (version.isEmpty() || version.size() > kMaxVersionChars) { return false; }
        for (const QChar ch : version) {
            const ushort c = ch.unicode();
            if (!((c >= '0' && c <= '9') || c == '.')) { return false; }
        }
        return true;
    }

    bool valid() const
    {
        return waveformNameTokenValid(name) && modeTokenValid(radioMode)
            && modeTokenValid(underlyingMode) && radioMode != underlyingMode
            && versionValid(version) && rxFilterLowHz >= 0 && rxFilterHighHz > rxFilterLowHz
            && rxFilterHighHz <= kSampleRateHz / 2 && rxFilterDepth > 0;
    }
};

// One step in a hosted waveform's life. Open carries the spec; every other
// action names an open waveform.
struct WaveformSessionRequest {
    enum class Action {
        Open,          // register the waveform and bind its streams
        Close,         // unregister it and release its streams
        BeginTx,       // the operator keyed; transmit clock comes from the radio
        EndTx,         // the codec has queued its tail; keep clocking until it is out
        TailComplete,  // the codec has written its last sample
        CancelTx,      // stop transmitting now, without flushing a tail
    };
    Action action{Action::Open};
    QString name;
    WaveformSpec spec;  // Open only
    QString reason;     // CancelTx only

    bool valid() const
    {
        if (!waveformNameTokenValid(name)) { return false; }
        if (action == Action::Open) { return spec.valid() && spec.name == name; }
        return true;
    }
};

enum class WaveformTxState {
    Idle,       // not transmitting
    Voice,      // keyed; the radio's packets drive the transmit clock
    Draining,   // unkeyed by the operator; the host clocks out the tail
    Cancelled,  // stopped without a tail
};

// What the radio, or the host, did to an open waveform.
struct WaveformSessionEvent {
    enum class Kind {
        Opened,          // registered; the radio offers radioMode
        Failed,          // registration or the streams failed; message says why
        Yielded,         // another client provides radioMode; Opened follows if it leaves
        Closed,          // unregistered, or the session ended
        TxStateChanged,  // txState holds the new state
        ReadyToUnkey,    // the tail is out (or there was none): PTT may drop
        TxCancelled,     // message says why
    };
    QString name;
    Kind kind{Kind::Closed};
    WaveformTxState txState{WaveformTxState::Idle};
    QString message;
};

// One block of received passband, already conjugated into the modem's sense,
// at WaveformSpec::kSampleRateHz.
struct WaveformRxBlock {
    QString name;
    std::vector<std::complex<float>> iq;
};

// Which stream a block of host audio goes back to the radio on.
enum class WaveformAudioPath {
    Receive,   // decoded audio for the slice's speaker
    Transmit,  // modulated audio for the transmitter
};

} // namespace AetherSDR

Q_DECLARE_METATYPE(AetherSDR::WaveformSessionEvent)
Q_DECLARE_METATYPE(AetherSDR::WaveformRxBlock)
Q_DECLARE_METATYPE(AetherSDR::WaveformTxState)
Q_DECLARE_METATYPE(AetherSDR::WaveformAudioPath)
