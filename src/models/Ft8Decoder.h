#pragma once

#include "Ft8Mode.h"
#include "Ft8MultithreadSettings.h"

#include <QObject>
#include <QString>
#include <QVector>

namespace AetherSDR {

// What a decode depends on. A change applies from the decoder's next pass; `program` and the
// pass times, from the next start and the next slot.
struct Ft8DecoderSettings {
    QString program;            // the decoder's executable
    int     depth = 3;          // 1 Fast, 2 Normal, 3 Deep
    bool    enableAp = true;    // FT8 a-priori decoding
    int     rxOffsetHz = 1500;  // decodes near it are favored
    int     lowHz = 200;
    int     highHz = 4000;
    QString myCall;
    QString myGrid;
    Ft8MultithreadSettings multithread;
};

// One slot of audio, as every signal about it names it.
struct Ft8DecoderSlot {
    qint64  startMs = -1;       // UTC, ms since the epoch
    Ft8Mode mode = Ft8Mode::Ft8;
    double  dialMhz = 0;
    QString band;
    bool    recorded = false;   // from a file: one decode of the whole slot, not in step with the clock
};

struct Ft8DecodedMessage {
    int     snr = 0;            // dB in 2500 Hz
    double  dt = 0;             // s
    int     hz = 0;
    QString message;
    QString ap;                 // a-priori tag (a1..a7), empty if none
    QString line;               // as WSJT-X prints it, for ALL.TXT
};

// An FT8/FT4 decoder: 12 kHz audio of one slot at a time in, decodes out. The receive model knows
// only this. Everything about a particular decoder (its process, its interface, when it looks
// at an unfinished slot) stays behind it.
//
// A decoder may look at a slot several times while it fills; each look is a pass, numbered by
// the 0.288 s step it ran at. All signals come in the caller's thread, and nothing here blocks.
class Ft8Decoder : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;

    // False when it can't start; `problem` says why. True may mean it starts a moment later.
    virtual bool start() = 0;
    virtual void stop() = 0;
    virtual bool isRunning() const = 0;
    virtual bool isBusy() const = 0;            // a pass is running
    virtual QString workingFolder() const = 0;  // of the current or last run; may be empty

    virtual void setSettings(const Ft8DecoderSettings& settings) = 0;
    // What the decoder makes of the stored multithread settings: off where it can't do it.
    virtual Ft8MultithreadSettings effectiveMultithread() const = 0;
    // When it looks at a slot, in seconds of audio.
    virtual QVector<double> passSeconds(Ft8Mode mode) const = 0;

    virtual void beginSlot(const Ft8DecoderSlot& slot) = 0;
    virtual void feed(const qint16* samples, int count) = 0;
    // No further pass of the slot begins (it has a gap, or we transmit in it).
    virtual void dropSlot() = 0;
    // Forgets the slot and the passes still waiting; one that is running finishes.
    virtual void discard() = 0;

signals:
    void runningChanged(bool running);
    void problem(const QString& text);          // for the operator
    void passStarted(const AetherSDR::Ft8DecoderSlot& slot, int pass);
    void decoded(const AetherSDR::Ft8DecoderSlot& slot, int pass, const AetherSDR::Ft8DecodedMessage& message);
    void passFinished(const AetherSDR::Ft8DecoderSlot& slot, int pass, int decodes, bool last);
    void idle();                                // a pass ended and none is waiting
};

} // namespace AetherSDR
