#pragma once

#include "core/FldigiRttyMod.h"
#include "core/GeneratedAudioTransmitter.h"

#include <QString>

#include <cstdint>
#include <deque>
#include <vector>

namespace AetherSDR {

// One RTTY over as the transmitter asks for it (#7814): the text still to send,
// fldigi's modulator, and the bookkeeping that ties each character to the frame
// where its audio ends. Characters are taken only when the modulator needs the
// next one, so text typed while sending joins the over; LTRS idles fill the gaps.
// GUI thread, like the transmitter that reads it.
class RttyTxStream : public GeneratedAudioSource {
public:
    static constexpr int kSampleRate = GeneratedAudioTransmitter::kSampleRate;

    RttyTxStream();

    // A new over: tones as the pane's receive decoders take them (REV already
    // applied), the modulator's settings, the peak level, and how long nothing
    // may be waiting to be sent before idleExpired(). Text typed earlier stays
    // queued. False when the tones cannot be sent.
    bool begin(double markHz, double spaceHz, double baud, const FldigiRttyMod::Settings& settings,
               double driveDbFs, int idleLimitMs);

    // Type-ahead and typing during the over. Enter is '\n', sent as CR LF.
    void append(const QString& text);
    // The operator's backspace: removes the last character not yet taken.
    bool removeLast();
    void setPending(const QString& text) { m_pending = text; }
    const QString& pending() const { return m_pending; }

    // Stop: send what is queued, then CR LF, then end.
    void requestEnd() { m_endRequested = true; }
    bool endRequested() const { return m_endRequested; }
    // Nothing has been waiting for the idle limit; the owner unkeys.
    bool idleExpired() const { return m_idleExpired; }

    // The transmitter's played position: returns, in order, the characters whose
    // audio has now all gone out, as the receive pane shows them ('\r' and '\n'
    // included). A position past the end flushes everything.
    QString markPlayed(int64_t playedFrames);
    // After an abort: characters taken but not yet played go back in front of
    // the queue, so the text not sent stays there. Call after markPlayed().
    void reclaimUnplayed();

    int readFrames(float* out, int frames) override;
    bool atEnd() const override;

private:
    // A character the modulator has taken, and the frame its audio ends on;
    // -1 while the modulator is still making it.
    struct Taken {
        QChar ch;
        int64_t endFrame;
    };
    struct Echo {
        char ch;
        int64_t endFrame;
    };

    int nextChar();

    FldigiRttyMod m_mod;
    QString m_pending;
    std::deque<Taken> m_taken;
    std::deque<Echo> m_echoes;
    std::vector<float> m_mono;
    float m_gain{0.1f};
    int64_t m_idleLimitFrames{0};
    int64_t m_idleSince{-1};
    bool m_started{false};
    bool m_lfOwed{false};
    bool m_endRequested{false};
    bool m_idleExpired{false};
};

} // namespace AetherSDR
