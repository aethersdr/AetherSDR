#pragma once
// FldigiRttyMod — fldigi's RTTY transmit path (sound-card AFSK), ported without fldigi's GUI or modem
// framework.
//
// Ported from fldigi 4.2.13 (W1HKJ, https://sourceforge.net/projects/fldigi/):
// src/rtty/rtty.cxx (blob 5c77a739: restart's transmit state, tx_init, nco, send_symbol, send_stop,
// flush_stream, send_char, send_idle, the sound-card branch of tx_process, baudot_enc, Oscillator,
// SymbolShaper), src/trx/modem.cxx (blob 18f5faf9: ModulateXmtr's soft start and stop) and
// src/include/misc.h (blob 8faaf292: rcos).
// Copyright (C) 2006-2012 Dave Freese W1HKJ and Stefan Fendt DL1SMF; it originated in gmfsk by
// Tomi Manninen OH2BNS. Licensed under the GNU General Public License, version 3 or later.

#include <cstdint>
#include <functional>
#include <vector>

namespace AetherSDR {

class FldigiRttyMod {
public:
    // What nextChar answers besides a character, as fldigi's get_tx_char does.
    static constexpr int kNoData = -1;   // GET_TX_CHAR_NODATA: send the idle character
    static constexpr int kEnd = -3;      // GET_TX_CHAR_ETX: send CR LF, then end the transmission

    // fldigi's transmit settings, at fldigi's defaults. Five-bit Baudot without parity, the code every
    // receive decoder of the RTTY pane reads.
    struct Settings {
        int  stopBits = 1;           // rtty_stop: 0 = 1, 1 = 1.5, 2 = 2 stop bits (configuration.h:457)
        bool ita2Figures = false;    // ITA2; false = the US TTY figures table (configuration.h:486)
        bool unshiftOnSpace = true;  // UOStx: LTRS before every space (configuration.h:544)
        bool crCrLf = false;         // rtty_crcrlf: CR CR LF in place of CR LF (configuration.h:467)
        bool autoCrLf = true;        // rtty_autocrlf (configuration.h:470)
        int  autoCrLfCount = 72;     // rtty_autocount, the page width (configuration.h:473)
        int  preambleLtrs = 2;       // TTY_LTRS: LTRS sent at key-up, 0 to 10 (configuration.h:1674)
        bool shaped = true;          // progStatus.shaped_rtty (status.cxx:236)
        bool softStart = false;      // softRTTY: raised-cosine start; the end fades only with shaped keying (configuration.h:234)
        int  softStartMs = 100;      // SoftStart (configuration.h:222)
        bool operator==(const Settings&) const = default;
    };

    // The next character to send, or kNoData / kEnd (get_tx_char).
    std::function<int()> nextChar;
    // put_echo_char: a character as sent, in capitals, with the frame its last bit ends on (counted
    // from configure()). Shaped keying sounds about 2.7 bits later than that.
    std::function<void(char, int64_t)> echo;

    // The baud rates configure() accepts; the RTTY pane offers 45.45 to 300.
    static constexpr double kMinBaud = 10.0;
    static constexpr double kMaxBaud = 300.0;

    explicit FldigiRttyMod(double sampleRate);

    // Tones as FldigiRttyDemod::configure() takes them, REV already applied: the higher one is fldigi's
    // mark, so mark below space is fldigi's reverse. Starts a new transmission, always in LETTERS and
    // with the shapers at rest. A tone outside (0, sampleRate / 2), equal tones or a baud outside
    // kMinBaud..kMaxBaud ends the transmission with nothing sent.
    void configure(double markHz, double spaceHz, double baud, const Settings& settings);
    // Mono samples, -1..1. Fewer than frames only once the transmission has ended.
    int generate(float* out, int frames);
    bool ended() const { return m_ended && m_readPos >= m_pending.size(); }
    int64_t framesGenerated() const { return m_framesQueued - int64_t(m_pending.size() - m_readPos); }
    // Frames of audio made so far, read or not. Inside nextChar() this is where the
    // character sent before it ends.
    int64_t framesQueued() const { return m_framesQueued; }
    double sampleRate() const { return m_sampleRate; }

private:
    // fldigi's Oscillator (rtty.cxx): one tone, continuous phase.
    struct Oscillator {
        double phase = 0;
        double update(double frequency, double sampleRate);
    };
    // fldigi's SymbolShaper (rtty.cxx): six raised-cosine integrators.
    struct SymbolShaper {
        std::vector<double> sinc;
        bool state = false;
        double accumulator = 0;
        long counter[6] = {};
        double factor[6] = {};
        void preset(double baud, double sampleRate);
        void reset();
        double update(bool state);
    };

    // One tx_process() call: appends the next character's audio, or the end.
    void txProcess();
    void sendSymbol(int symbol, int len);
    void sendStop();
    void flushStream();
    void sendChar(int c);
    void sendIdle();
    int baudotEnc(int data) const;
    double nco(double freq);
    void modulateXmtr(std::vector<double>& buffer);

    double m_sampleRate;
    Settings m_settings;
    double m_frequency = 2210.0;   // the transmit centre, get_txfreq_woffset()
    double m_shift = 170.0;
    bool m_reverse = false;
    int m_symbollen = 528;
    int m_stoplen = 792;

    double m_phaseacc = 0;
    Oscillator m_osc1, m_osc2;
    SymbolShaper m_shaper1, m_shaper2;
    double m_maxamp = 0;
    bool m_preamble = true;
    int m_shiftState = 0;
    int m_lineCharCount = 0;
    bool m_sigStart = false;
    bool m_sigStop = false;
    int m_sigSmpl = 0;

    std::vector<float> m_pending;   // audio made by txProcess() and not yet read
    size_t m_readPos = 0;
    int64_t m_framesQueued = 0;
    bool m_ended = false;
};

} // namespace AetherSDR
