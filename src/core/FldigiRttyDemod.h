#pragma once
// FldigiRttyDemod — fldigi's RTTY receive path, ported without fldigi's GUI or modem framework.
//
// Ported from fldigi 4.2.13 (W1HKJ, https://sourceforge.net/projects/fldigi/):
// src/rtty/rtty.cxx (blob 5c77a739: restart, rx_init, rx_process, rx, is_mark_space, is_mark,
// decode_char, baudot_dec, Metric), src/filters/fftfilt.cxx (blob 0cb46bb3: create_filter,
// rtty_filter, run), src/waterfall/waterfall.cxx (blob 44607860: processFFT, powerDensity, which
// Metric reads) and src/include/misc.h (blob 8faaf292: decayavg, sinc, blackman).
// Copyright (C) 2006-2012 Dave Freese W1HKJ, Stefan Fendt DL1SMF and Stelios Bounanos M0GLD
// (2007-2010); it originated in gmfsk by Tomi Manninen OH2BNS. Licensed under the GNU General
// Public License, version 3 or later.

#include <complex>
#include <functional>
#include <vector>

namespace AetherSDR {

class FldigiRttyDemod {
public:
    static constexpr double kSampleRate = 8000.0;   // RTTY_SampleRate
    static constexpr double kHighestToneHz = 3900.0;

    // fldigi's receive settings, at the initial values in fldigi's source.
    struct Settings {
        bool   afc = true;             // progStatus.afconoff (status.cxx:154)
        int    afcSpeed = 1;           // rtty_afcspeed: 0 slow, 1 normal, 2 fast (configuration.h:476)
        bool   squelch = true;         // progStatus.sqlonoff (status.cxx:155)
        double squelchLevel = 5.0;     // progStatus.sldrSquelchValue (status.cxx:150)
        int    selective = 0;          // rtty_cwi: 0 both tones, 1 mark only, 2 space only (configuration.h:431)
        bool   unshiftOnSpace = true;  // UOSrx (configuration.h:541)
        bool   ita2Figures = false;    // ITA2; false = the US TTY figures table (configuration.h:486)
        bool   lowercase = false;      // rx_lowercase (configuration.h:357)
        bool operator==(const Settings&) const = default;
    };

    // character(): one printed character and its score, 0.5 (its weakest data bit heard as much of
    // the other tone) to 1.0 (as clean as these filters allow). statistics(): every 0.5 s of input:
    // the averaged score as a 0..1 level, that average's tone share in dB, and LOCKED.
    std::function<void(char, float)> character;
    std::function<void(float, float, bool)> statistics;

    FldigiRttyDemod();
    // Tones in audio as fldigi's waterfall sees them; the higher one is fldigi's mark filter,
    // so mark below space is fldigi's reverse. Restarts the decoder, as fldigi's restart() does.
    void configure(double markHz, double spaceHz, double baud, const Settings& settings);
    // The settings fldigi applies live, without a restart. Switching AFC off returns the
    // filters to the configured tones: no cursor here shows where AFC left them.
    void setSettings(const Settings& settings);
    void process(const float* samples, int count);   // 8 kHz mono
    double afcOffsetHz() const { return m_frequency - m_configuredFrequency; }
    double metric() const { return m_metric; }

private:
    using cmplx = std::complex<double>;

    // fftfilt: fast convolution, overlap-add, one filter per tone.
    struct FftFilter {
        int flen = 0;
        int flen2 = 0;
        int inptr = 0;
        int pass = 0;
        std::vector<cmplx> filter, timedata, freqdata, ovlbuf, output;
        void build(double f, int len);   // fftfilt(f, len) then rtty_filter(f)
        int run(const cmplx& in, const cmplx** out);
    };

    void restart();
    void processBlock(const float* block);
    bool rx(bool bit);
    bool isMarkSpace(int& correction) const;
    bool isMark() const { return bitAt(m_symbollen / 2); }
    // The last symbol's bits, oldest first; a ring, where fldigi shifts its bit_buf every sample.
    bool bitAt(int i) const { return m_bitBuf[(m_bitHead + i) % m_symbollen]; }
    int decodeChar();
    int baudotDec(int data);
    void metricUpdate();
    void waterfallUpdate(const float* block);
    double powerDensity(double f0, double bw) const;
    void setFreq(double freq);
    enum class ShareWindow { Centered, Ending };
    double readShare(ShareWindow window) const;
    void emitStatistics();

    Settings m_settings;
    double m_markHz = 2125.0;
    double m_spaceHz = 2295.0;
    double m_baud = 45.45;
    bool m_reverse = false;
    double m_shift = 170.0;
    double m_frequency = 2210.0;
    double m_configuredFrequency = 2210.0;
    int m_symbollen = 176;
    int m_nbits = 5;
    FftFilter m_markFilt, m_spaceFilt;

    double m_markPhase = 0, m_spacePhase = 0;
    double m_markMag = 0, m_spaceMag = 0, m_markEnv = 0, m_spaceEnv = 0;
    double m_markNoise = 0, m_spaceNoise = 0;
    std::vector<bool> m_bitBuf;
    int m_bitHead = 0;
    static constexpr int kMaxPipe = 1024;   // MAXPIPE
    std::vector<cmplx> m_markHistory, m_spaceHistory;
    int m_inpPtr = 0;

    enum class RxState { Idle, Start, Data, Stop };
    RxState m_rxstate = RxState::Idle;
    int m_counter = 0;
    int m_bitcntr = 0;
    int m_rxdata = 0;
    bool m_figures = false;   // rxmode == FIGURES
    int m_lastchar = 0;
    double m_freqerr = 0;
    double m_metric = 0;
    double m_sigpwr = 0, m_noisepwr = 0;

    // Waterfall spectrum for Metric(): WF_FFTLEN samples, Blackman window, one power value per Hz.
    static constexpr int kWfFftLen = 8192;     // WF_FFTLEN
    static constexpr int kBlockSize = 512;     // SCBLOCKSIZE = WF_BLOCKSIZE
    static constexpr int kImageWidth = 4000;   // IMAGE_WIDTH as fldigi sets it
    std::vector<double> m_circbuff, m_fftwindow, m_pwr;
    double m_dispcnt = 0;
    std::vector<float> m_block;

    // Character score and LOCKED, as RttyDecoder computes them (#7427), from these filters.
    std::vector<double> m_eUpper, m_eLower;   // per-sample tone energy, last m_symbollen samples
    long long m_sampleIndex = 0;
    double m_cleanShare = 0.9;
    double m_frameWeakest = 1.0;    // for LOCKED and the level
    double m_letterWeakest = 1.0;   // for the letter's score
    double m_avgShare = 0.0;
    int m_avgFrames = 0;
    long long m_samplesSinceFrame = 0;
    bool m_lockState = false;
    int m_statsTick = 0;
};

}
