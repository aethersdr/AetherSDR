#pragma once

#include "core/GeneratedAudioTransmitter.h"
#include "core/RttyTxSettings.h"
#include "core/RttyTxStream.h"

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>

namespace AetherSDR {

class AudioEngine;
class RadioModel;
class RttyTxRoute;
class SliceModel;

// The RTTY pane's transmitter (#7814): typed text, fldigi's modulator and the
// radio's DAX TX stream. TX keys and sends what is queued, then idles on LTRS
// while the operator types; Stop sends the rest and CR LF, then unkeys; Send is
// TX then Stop; Abort unkeys now and keeps the unsent text.
//
// Besides those the radio is unkeyed at once, the unsent text kept, when: the
// idle limit is reached, the host time-out expires, the radio disconnects, the
// pane is closed or moves to another slice, its slice leaves RTTY mode or is no
// longer the transmit slice, or another transmit control keys: MOX, TUNE, ATU,
// CW, CAT, or a PTT wired to the computer or the radio. Sources that ask first
// (TCI, the PC voice keyer, AetherModem, WSPR) are refused meanwhile. GUI thread.
class RttyTxModel : public QObject {
    Q_OBJECT
public:
    struct Tones {
        double markHz{0};
        double spaceHz{0};
    };

    RttyTxModel(RadioModel& radio, AudioEngine* audio, QObject* parent = nullptr);

    // Where the pane's receive decoders listen, so a station copying us with the
    // same settings decodes what we send: mark at the slice's Mark, space a Shift
    // above it, the two swapped by REV.
    static Tones tonesFor(const SliceModel& slice, bool reverse);

    // The slice the pane shows, null while it is closed. A change during an over
    // ends it: the pane holds the only Stop and Abort buttons.
    void setPaneSlice(const SliceModel* slice);

    // Why TX cannot start now; empty when it can.
    QString startRefusal() const;
    // The connected radio can transmit RTTY: a Flex. The pane shows its
    // transmit line only then. availabilityChanged() follows a radio swap.
    bool transmitSupported() const;

    // TX. True when the over started; during an over, the same as Stop. origin:
    // a keying device's request (a mapped key or MIDI control), so the over is
    // that device's and closing it unkeys; null = the pane's own.
    bool transmit(double baud, bool reverse, QString& error,
                  const TxCoordinator::Request* origin = nullptr);
    // Send: TX, then Stop. Refused with nothing to send.
    bool send(double baud, bool reverse, QString& error,
              const TxCoordinator::Request* origin = nullptr);
    // Stop: end after the queued text. Nothing when idle.
    void stopAfterQueue();
    // Abort: unkey now; the text not yet sent stays queued.
    void abort();

    bool isTransmitting() const { return m_tx->isActive(); }
    // Asked to transmit, and the radio is not keyed yet.
    bool isStarting() const { return isTransmitting() && !m_playClock.isValid(); }
    bool stopRequested() const { return isTransmitting() && m_stream.endRequested(); }

    void append(const QString& text);
    bool removeLast();
    // Replaces what is waiting to be sent.
    void setPending(const QString& text);
    QString pending() const { return m_stream.pending(); }

    const RttyTxConfig& config() const { return m_config; }
    // Stored for the connected radio; false when it could not be stored. Used
    // from the next over on.
    bool setConfig(const RttyTxConfig& config);

signals:
    void transmittingChanged(bool transmitting);
    // The radio is keyed and the audio has begun: isStarting() is over.
    void keyed();
    // Stop was asked for; the text and CR LF are still going out.
    void stopRequestedChanged();
    // startRefusal() may have changed.
    void availabilityChanged();
    // Text whose audio has now gone out, '\r' and '\n' included.
    void textSent(const QString& text);
    void pendingChanged(const QString& pending);
    // The connected radio's settings were loaded.
    void configChanged();
    // After every over: why it ended when not by Stop or Abort, empty otherwise.
    void overEnded(const QString& reason);

private:
    void wireTransmitter();
    void watchSlices();
    void reloadConfig();
    void onSliceStateChanged();
    void onStreamOwnershipChanged();
    void poll();
    void reportPending();
    void onFinished(GeneratedAudioTransmitter::Outcome outcome, const QString& reason);

    RadioModel& m_radio;
    RttyTxRoute* m_route{nullptr};
    GeneratedAudioTransmitter* m_tx{nullptr};
    RttyTxStream m_stream;
    RttyTxConfig m_config;
    QTimer m_pollTimer;
    // Runs from sample zero: how much of the audio handed over has gone out.
    QElapsedTimer m_playClock;
    qint64 m_playedFrames{0};
    QString m_reportedPending;
};

} // namespace AetherSDR
