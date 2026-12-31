#pragma once

#include <stdint.h>
#include "aether_wbfm_observation.h"

#ifdef __cplusplus
extern "C" {
#endif

enum AetherWdspRxMode
{
    AETHER_WDSP_RX_LSB = 0,
    AETHER_WDSP_RX_USB = 1,
    AETHER_WDSP_RX_DSB = 2,
    AETHER_WDSP_RX_CWL = 3,
    AETHER_WDSP_RX_CWU = 4,
    AETHER_WDSP_RX_FM = 5,
    AETHER_WDSP_RX_AM = 6,
    AETHER_WDSP_RX_DIGU = 7,
    AETHER_WDSP_RX_SPEC = 8,
    AETHER_WDSP_RX_DIGL = 9,
    AETHER_WDSP_RX_SAM = 10,
    AETHER_WDSP_RX_DRM = 11,
    AETHER_WDSP_RX_WBFM = 12
};

// WDSP's result codes (channel.h, enum wdspChannelError): 0 is success, and a
// negative value is a refusal that changed nothing.
enum {
    AETHER_WDSP_OK = 0,
    AETHER_WDSP_ERR_PARAM = -7
};

// Refuses an already-open channel, an unsupported size/rate combination or a
// bad state/time, before touching anything.
int OpenChannel(int channel, int inputSize, int dspSize, int inputSampleRate,
                int dspSampleRate, int outputSampleRate, int type, int state,
                double delayUp, double slewUp, double delayDown,
                double slewDown, int blockForOutput);
// Prepared ring depth, fixed for this channel lifetime and its rebuilds. A
// depth outside 2..8 is refused with AETHER_WDSP_ERR_PARAM before anything
// changes; otherwise OpenChannel's contract and result codes apply.
int OpenChannelWithExchangeDepth(int channel, int inputSize, int dspSize,
    int inputSampleRate, int dspSampleRate, int outputSampleRate, int type,
    int state, double delayUp, double slewUp, double delayDown, double slewDown,
    int blockForOutput, int exchangeDepth);
int CloseChannel(int channel);
// Channel run state. state 1 = running, 0 = stopped. dmode 1 makes a stop
// BLOCK until the channel has flushed (bounded by WDSP's own 100 ms timeout),
// which is what makes it safe to tear down or reconfigure behind it; dmode 0
// returns immediately. Returns the prior state, so callers can restore it.
int SetChannelState(int channel, int state, int dmode);
// Turn-on ramp length in seconds (channel.c). Takes csEXCH and rebuilds the
// ramp tables (allocates); a ramp in progress is rescaled to the new length,
// so set it while the channel is stopped. Refuses a time outside 0..10 s.
int SetChannelTSlewUp(int channel, double time);
// Local patch: synchronously discard TX rings/filter history and leave stopped.
// Caller excludes exchange/control calls. Returns 0 for RX or a pending fade/flush.
// Retains FFTW plans; flush_iobuffs refreshes its output semaphore.
int DiscardTXAChannelData(int channel);
void fexchange2(int channel, float* inputI, float* inputQ,
                float* outputLeft, float* outputRight, int* error);
// Local patch 15: 1 when the next fexchange* would find a whole output block
// (it would not underrun), else 0. Read-only; for a non-blocking host that
// must pace a burst of input blocks against the worker.
int GetChannelOutputReady(int channel);
void SetRXAMode(int channel, int mode);
// Existing amd.c controls; mode 0 combines both SAM sidebands.
void SetRXAAMDSBMode(int channel, int sbmode);
void SetRXAAMDFadeLevel(int channel, int levelfade);
void SetRXAANRRun(int channel, int run);
void SetRXAANRVals(int channel, int taps, int delay, double gain, double leakage);
void SetRXAANFRun(int channel, int run);
void SetRXAANFVals(int channel, int taps, int delay, double gain, double leakage);
// Broadcast decoder controls, WDSP Guide section 5.3.10. The local patch
// applies deemphasis to both live filters; indicator readback is an atomic
// latest-completed-block observation. The caller must own channel lifetime.
// Opt-in 192 kHz phase-difference response correction and paired post-matrix
// DC removal. Existing owners default off and keep legacy MPX DC placement.
void SetRXAWBFMDiscriminatorCompensation(int channel, int enabled);
void SetRXAWBFMdmph(int channel, int run, int continent);
int GetRXAWBFMStereoIndicator(int channel);
// Construction/control only; actual matrix output becomes paired L+R in mono.
void SetRXAWBFMForceMono(int channel, int forceMono);
// Fixed four-attempt atomic snapshot; 0 means retry later, never wait on DSP.
int GetRXAWBFMReception(int channel, AetherWdspWbfmObservation* observation);

// Host-owned WFM RF prefilter. WBFM intentionally disables RXA's internal
// RF filters, so this existing overlap-save stage runs at the input rate
// BEFORE the channel's decimator. Prepare/destroy/setFreqs only under the
// planner/control fence. xbps allocates and locks nothing. Input is `size`
// interleaved-double complex frames; output must hold 2*size complex frames,
// of which the first size are valid. The host keeps a fixed unity gain.
typedef struct _bps* AetherWdspBandpass;
AetherWdspBandpass create_bps(int run, int position, int size, double* in,
    double* out, double lowHz, double highHz, int sampleRate, int window, double gain);
void destroy_bps(AetherWdspBandpass filter);
void flush_bps(AetherWdspBandpass filter);
void xbps(AetherWdspBandpass filter, int position);
void setFreqs_bps(AetherWdspBandpass filter, double lowHz, double highHz);
// Receive FM construction/control only: these take WDSP's DSP lock and the
// limiter gain setter rebuilds its state. Never call from acquisition/audio.
void SetRXAFMDeviation(int channel, double deviationHz);
void SetRXAFMLimGain(int channel, double maximumGainDb);
void SetRXAFMLimRun(int channel, int run);
void SetRXAPanelGain1(int channel, double gain);
// bin 0 copies I into Q at the output panel (L == R); 1 is create_rxa()'s copy 0.
void SetRXAPanelBinaural(int channel, int bin);
void SetRXABandpassFreqs(int channel, double lowHz, double highHz);
// Canonical passband setter. RXASetPassband() is what both reference clients
// (Thetis, pihpsdr) call: it sets the bandpass AND the SNBA output bandwidth
// AND the NBP stage. SetRXABandpassFreqs() alone touches only the first, which
// leaves the filter actually in circuit untouched — no sideband selection, so
// USB and LSB demodulate identically and filter edges have no audible effect.
void RXASetPassband(int channel, double lowHz, double highHz);
// The two stages RXASetPassband sets in addition to the bandpass, exposed
// separately so their effects can be attributed independently.
void RXANBPSetFreqs(int channel, double lowHz, double highHz);
void SetRXASNBAOutputBandwidth(int channel, double lowHz, double highHz);
// RX frequency shift. Lets a single-DDC backend hold its NCO (and therefore the
// panadapter centre) still while the slice tunes within the passband.
void SetRXAShiftFreq(int channel, double shiftHz);
void SetRXAShiftRun(int channel, int run);

// ── Impulse noise blanker (ANB, nob.c) ────────────────────────────────────
//
// NOT part of the RXA chain, and that is a property of WDSP rather than a
// choice made here: RXA.c never instantiates an ANB, so unlike the AGC or the
// notches there is no SetRXAANB* to call. The blanker is a stage the HOST runs
// on raw IQ before handing it to the channel — which is also the only place it
// CAN run, because blanking an impulse has to happen before any filter smears
// it across time. Both reference clients do exactly this (pihpsdr
// receiver.c full_rx_buffer, Thetis cmaster.c).
//
// IDENTIFIED BY AN `id`, from a table of 32 in nob.c that is INDEPENDENT of
// WDSP's channel table. This host deliberately passes the WdspChannel's own
// channel id as the blanker id: both tables are 32 entries, WdspChannel already
// owns the allocation and release of that number, and reusing it means one
// lifetime instead of two that can drift apart. Anything else linking against
// this facade must do the same, or claim ids from a separate allocator.
//
// BUFFER FORMAT is INTERLEAVED DOUBLE — I,Q,I,Q — `buffsize` complex samples
// long, and the same pointer may be passed as both in and out for in-place
// operation. This is fexchange0's format, not fexchange2's separate float
// planes, so a host on fexchange2 has to interleave into a staging buffer.
//
// HANDEDNESS DOES NOT MATTER. xanb() looks only at sqrt(I*I + Q*Q), so a
// conjugated wire (the HPSDR convention — see Hl2RxDsp::processIqBlock) blanks
// identically to an unconjugated one. This is the one IQ stage on this path
// with no sign trap in it.
//
// PARAMETERS. `threshold` is the trigger: a sample blanks when its magnitude
// exceeds threshold times the running average magnitude, so SMALLER is MORE
// aggressive. tau/hangtime/advtime are the transition, hold-off and look-ahead
// times in seconds; backtau is the time constant of that running average.
// pihpsdr's fixed set is (0.0001, 0.0001, 0.0001, 0.05, 20).
//
// ARMING: flush (and creation) marks the running average unseeded, and the
// next block seeds it from that block's own magnitudes, ignoring samples above
// three times their mean (WDSP 2.2.0, nob.c seedAvg). The blanker is armed from
// that first block. A first block holding a broad transient seeds it high, and
// the blanker then passes impulses until the average decays, a few hundred
// milliseconds at backtau = 0.05 s. So AetherSDR does not flush on a
// transmit-to-receive edge: WdspChannel::setNoiseBlankerHold skips the stage
// during TX, keeping the pre-TX receive average.
//
// Every Set* below is control-path work: they take the stage's lock. NONE of
// them allocate — create_anb sizes the delay line once at
// (MAX_TAU + MAX_ADVTIME) * MAX_SAMPLERATE, independent of both buffsize and
// samplerate, so SetEXTANBBuffsize only stores the count and
// SetEXTANBSamplerate only re-derives the sample counts through initBlanker().
//
// xanbEXT allocates nothing and is safe on the real-time path. flush_anbEXT
// allocates nothing either, but it is CHEAP rather than FREE: it takes the same
// lock as the setters and initBlanker() memsets the whole delay line (~98 KB)
// and rebuilds the transition table. Calling it from the audio callback is
// permissible, and WdspChannel does it once per transmit-to-receive edge (see
// the ARMING note above); calling it on every block is not what it is for.
void create_anbEXT(int id, int run, int buffsize, double samplerate, double tau,
                   double hangtime, double advtime, double backtau,
                   double threshold);
void destroy_anbEXT(int id);
// Resets the state machine and the delay line, and re-arms as described above.
void flush_anbEXT(int id);
// In-place safe: pass the same pointer for both.
void xanbEXT(int id, double* in, double* out);
void SetEXTANBRun(int id, int run);
void SetEXTANBBuffsize(int id, int size);
void SetEXTANBSamplerate(int id, int rate);
void SetEXTANBTau(int id, double tau);
void SetEXTANBHangtime(int id, double time);
void SetEXTANBAdvtime(int id, double time);
void SetEXTANBBacktau(int id, double tau);
void SetEXTANBThreshold(int id, double thresh);

// ── The second impulse blanker (NOB, nobII.c) ──────────────────────────────
//
// Everything said above about the ANB holds here — not in the RXA chain, its
// own table of 32 ids, interleaved-double buffers, in-place safe, handedness
// irrelevant, the same threshold/times meaning, the same arming delay after a
// flush. This is what deskHPSDR, pihpsdr and Thetis all label NB2.
//
// THE DIFFERENCE IS WHAT FILLS THE BLANKED WINDOW. The ANB gates it to zero;
// the NOB runs two filters over the samples either side of the impulse and can
// fill the hole with a reconstruction. `mode` chooses which (nobII.c, the switch
// on a->mode):
//
//   0 zero            same as the ANB
//   1 sample-and-hold hold the filtered sample from BEFORE the impulse
//   2 mean-hold       the mean of the filtered samples either side of it
//   3 hold-sample     hold the filtered sample from AFTER the impulse
//   4 interpolate     a straight line from the one before to the one after
//
// That makes it the better instrument when the impulse lands ON a wanted signal,
// because the window keeps carrying something signal-shaped, and the worse one
// when noise is dense enough that the "clean" samples either side are not clean.
// Which is why every reference client offers both and replaces neither.
//
// ONE MORE TIME CONSTANT, hidden: create_nob() takes a max_imp_seq_time, fixed
// at 0.025 s by create_nobEXT, that caps how long a single impulse sequence may
// be before the stage declares an overflow and stops reconstructing it. Not
// exposed by the EXT API, so not ours to move.
//
// RUNNING BOTH BLANKERS AT ONCE IS MEANINGLESS. They share a detector and a
// window: the second would reconstruct, or zero, what the first already
// blanked. A host with both created must keep at most one running.
void create_nobEXT(int id, int run, int mode, int buffsize, double samplerate,
                   double slewtime, double hangtime, double advtime,
                   double backtau, double threshold);
void destroy_nobEXT(int id);
// Resets the state machine and the delay line, and re-arms as described above.
void flush_nobEXT(int id);
// In-place safe: pass the same pointer for both.
void xnobEXT(int id, double* in, double* out);
void SetEXTNOBRun(int id, int run);
// 0..4, per the table above. Stored under the stage's lock; nothing is resized.
void SetEXTNOBMode(int id, int mode);
void SetEXTNOBBuffsize(int id, int size);
void SetEXTNOBSamplerate(int id, int rate);
void SetEXTNOBTau(int id, double tau);
void SetEXTNOBHangtime(int id, double time);
void SetEXTNOBAdvtime(int id, double time);
void SetEXTNOBBacktau(int id, double tau);
void SetEXTNOBThreshold(int id, double thresh);

// ── Manual notch filters (the notched-bandpass stage, nbp0) ────────────────
//
// This is the host-side equivalent of a Flex TNF, and on a direct-sampling
// radio it is the ONLY notch there is: the HL2 protocol carries no DSP at all,
// so a notch either happens here or not at all.
//
// COORDINATE SPACE — the one thing to get right. Notch centres are ABSOLUTE
// frequencies in the same units the host feeds RXANBPSetTuneFrequency(); WDSP
// subtracts (tunefreq + shift) internally when it rebuilds the filter mask
// (nbp.c calc_nbp_lightweight). Feed it RF Hz and a notch stays glued to the
// interferer as the operator tunes — which is what makes it a *tracking*
// notch rather than an audio-frequency one. Feed it baseband offsets and it
// will appear to work until the moment someone tunes.
//
// A host that calls SetRXAShiftFreq() MUST also call RXANBPSetShiftFrequency()
// with the matching value; nothing inside WDSP connects the two, so the notch
// silently drifts off the signal by the shift amount otherwise.
//
// The notch handle is a POSITIONAL INDEX into a dense array, not a stable id.
// Add inserts at `notch` and shifts everything above it up; Delete closes the
// gap and shifts everything above it down. A caller holding its own stable ids
// must remap after every delete or it will edit the wrong notch.
//
// Width has a floor that depends on the filter length, and it is enforced
// SILENTLY: the nbp stage is created with autoincr=1 (RXA.c), so a notch
// narrower than min_notch_width() is widened rather than refused. That floor is
// 1600 / (nc / 256) * (rate / 48000) Hz for the default window type — 200 Hz at
// nc=2048, 50 Hz at nc=8192. Ask for 50 Hz at 2048 taps and WDSP gives you 200
// without saying so, which is the difference between notching one carrier and
// notching the carrier plus everything around it.
//
// Returns 0 on success and -1 when `notch` is out of range (Add also fails once
// the database is full; RXA.c creates it with room for 1024).
int RXANBPAddNotch(int channel, int notch, double fcenterHz, double fwidthHz,
                   int active);
int RXANBPEditNotch(int channel, int notch, double fcenterHz, double fwidthHz,
                    int active);
int RXANBPDeleteNotch(int channel, int notch);
int RXANBPGetNotch(int channel, int notch, double* fcenterHz, double* fwidthHz,
                   int* active);
void RXANBPGetNumNotches(int channel, int* nnotches);
// The tuned frequency notch centres are measured against. Push this on every
// NCO change.
void RXANBPSetTuneFrequency(int channel, double tunefreqHz);
// The companion to SetRXAShiftFreq — see the coordinate-space note above.
void RXANBPSetShiftFrequency(int channel, double shiftHz);
// Global enable for every notch on the channel, equivalent to a Flex
// tnf_enabled. Individual notches keep their own `active` flag underneath it.
void RXANBPSetNotchesRun(int channel, int run);
// Bandpass filter length and minimum-phase mode. Composite calls, like
// RXASetPassband: RXASetNC also stops and restarts the channel. Returns 0, or
// a negative WDSP result for a closed channel or an nc that is not a power of
// two up to 16384.
int RXASetNC(int channel, int nc);
void RXASetMP(int channel, int mp);
void SetRXAAGCMode(int channel, int mode);
void SetRXAAGCTop(int channel, double maximumGainDb);
// The rest of the AGC surface. SetRXAAGCMode alone leaves slope and the time
// constants at WDSP's defaults; pihpsdr sets all of them (receiver.c set_agc).
// Slope is the output difference between very weak and very strong signals —
// at 0 it is maximum compression, which lifts the noise floor to the ceiling.
void SetRXAAGCSlope(int channel, int slope);
void SetRXAAGCFixed(int channel, double fixedGainDb);
void SetRXAAGCAttack(int channel, int attackMs);
void SetRXAAGCDecay(int channel, int decayMs);
void SetRXAAGCHang(int channel, int hangMs);
void SetRXAAGCHangThreshold(int channel, int hangThreshold);

// CW audio peaking filter (apfshadow.c): routes to one of RXA.c's four
// built-in peaking stages by `selection` (0 = double-pole). They run after the
// AGC, so the centre is an audio frequency; `gain` is linear. Control-path
// calls (csDSP); the double-pole redesigns only when a parameter changes.
void SetRXASPCWSelection(int channel, int selection);
void SetRXASPCWRun(int channel, int run);
void SetRXASPCWFreq(int channel, double centerHz);
void SetRXASPCWBandwidth(int channel, double bandwidthHz);
void SetRXASPCWGain(int channel, double gain);

// ── FM demodulator deviation ──────────────────────────────────────────────
//
// NO VENDORED PATCH IS INVOLVED, and that is worth saying plainly because the
// opposite was believed about this corner of WDSP for three days.
// `upstream/wdsp.h` is upstream's own GENERATED public interface — its banner
// says it is produced by `gen_wdsp_h.py`, which scans the sources for
// PORT-decorated functions "so that this header cannot drift from what the DLL
// actually exports" — and it is what says whether a WDSP entry point is
// public. It declares `SetRXAFMDeviation`.
//
// THIS SYMBOL WAS NEVER ONE OF THE HIDDEN-LOOKING ONES: `fmd.h` declares it
// too. What misled was a NEIGHBOUR — `fmsq.c` defines `SetRXAFMSQRun` and
// `fmsq.h` never declares it, which reads exactly like a symbol that exists
// and cannot be reached without patching the snapshot. It is not; `wdsp.h`
// declares that one as well. So the rule is about the per-module headers being
// an unreliable NEGATIVE, not about them hiding this call: a per-module header
// saying nothing says nothing. Check `upstream/wdsp.h` before concluding that
// reaching a WDSP symbol needs AETHERSDR-PATCHES.md treatment — that
// discipline is for CHANGING vendored behaviour, which this is not.
//
// DEVIATION IS AN INVERSE AUDIO GAIN, not a bandwidth, and the name misleads
// in a way worth pinning here. `SetRXAFMDeviation` stores the value and
// recomputes `again = rate / (deviation * TWOPI)` (`upstream/fmd.c`); `xfmd`
// then emits `again * (fil_out - fmdc)`. The PLL's capture range is fixed at
// construction (`fmin`/`fmax`, ±8 kHz in `RXA.c`) and this call does not touch
// it, nor the audio filter, nor the de-emphasis. So halving the deviation
// narrows nothing — it DOUBLES the detector's audio output, exactly. The value
// is the receiver's ASSUMPTION about how wide the incoming signal is deviated:
// match the transmission and recovered audio arrives at unity level; assume
// 5 kHz for a 2.5 kHz narrow-FM signal and it arrives 6 dB quiet.
//
// `RXA.c` builds the stage with 5000.0 and, until this declaration existed,
// nothing in this tree could change it — so every FM signal was demodulated
// against a 5 kHz assumption whatever it actually was. 2500 is the European
// narrow-FM figure.
//
// NOTHING NON-LINEAR IS IN THE WAY, which is what makes the effect measurable
// end to end rather than squashed on its way out. `create_fmd` sets
// `lim_run = 0` and nothing in this tree calls `SetRXAFMLimRun`, so the
// detector's own AGC is off and the whole path from `again` to the channel
// output is linear. `wdsp_channel_test`'s ratio assertion depends on that and
// is what will say so if the limiter is ever switched on.
void SetRXAFMDeviation(int channel, double deviationHz);

// ── Receive squelch: fmsq and amsq ────────────────────────────────────────
//
// Declared by upstream/wdsp.h (no patch); RXA.c creates both with run = 0, and
// each Set* takes csDSP, so control path only.
//   fmsq — FM detector noise above 5 kHz; mutes when it exceeds the threshold,
//          so a LARGER threshold is a MORE OPEN squelch. FM only.
//   amsq — 10 ms average of |IQ| after the notched bandpass, before the AGC,
//          against 10^(thresholdDb/20) of wire full scale. Any mode.
void SetRXAFMSQRun(int channel, int run);
void SetRXAFMSQThreshold(int channel, double threshold);
// Patch 24: 1 while fmsq passes audio (any state but MUTED, so ramps and the
// tail count as open), 0 while muted or flushed, as of the last processed
// block. Lock-free; meaningful only while the stage runs.
int GetRXAFMSQGateOpen(int channel);
void SetRXAAMSQRun(int channel, int run);
void SetRXAAMSQThreshold(int channel, double thresholdDb);
void SetTXAMode(int channel, int mode);
void SetTXABandpassFreqs(int channel, double lowHz, double highHz);
// TXA's AM and FM modulator stages (ammod.c, fmmod.c). create_txa() defaults:
// carrier 0.5, deviation 5000 Hz, and ctcss_run = 1 (100 Hz, level 0.10), so
// FM carries a CTCSS tone unless SetTXACTCSSRun turns it off.
// WdspChannel::open() pushes all three on every transmit open.
void SetTXAAMCarrierLevel(int channel, double carrierLevel);
void SetTXAFMDeviation(int channel, double deviationHz);
void SetTXACTCSSRun(int channel, int run);
// TXA counterparts of RXASetNC / RXASetMP (TXA.c): bp0/bp1/bp2, the FM filters
// and (NC only) the CFIR. TXASetNC stops and restores the channel; `nc` is a
// power of two >= the DSP size. TXASetMP does not stop it.
int TXASetNC(int channel, int nc);
void TXASetMP(int channel, int mp);
// TXA voice stages (phrot.c, eq.c, wcpAGC.c, cfcomp.c, compress.c, osctrl.c);
// wdsp.h is the authority. All are off in create_txa() with non-flat defaults
// (EQ, CFC, compressor 3.0 linear), so parameters go before run. EQ profile:
// n+1 entries, F[0] ignored, G[0] the preamp, n >= 4. CFC profile: n entries.
// CompressorRun and osctrlRun redesign bp1/bp2 under csDSP (FFTW plans).
void SetTXAPHROTRun(int channel, int run);
void SetTXAPHROTCorner(int channel, double frequency);
void SetTXAPHROTNstages(int channel, int nstages);
void GetTXAPHROTAsymmetry(int channel, double* in_pos, double* in_neg, double* in_ratio,
                          double* out_pos, double* out_neg, double* out_ratio,
                          double* current_fc, double* auto_step);
void SetTXAEQRun(int channel, int run);
void SetTXAEQProfile(int channel, int nfreqs, double* F, double* G);
void SetTXALevelerSt(int channel, int state);
void SetTXALevelerTop(int channel, double maxgain);
void SetTXALevelerAttack(int channel, int attack);
void SetTXALevelerDecay(int channel, int decay);
void SetTXACFCOMPRun(int channel, int run);
void SetTXACFCOMPprofile(int channel, int nfreqs, double* F, double* G, double* E);
void SetTXACFCOMPPrecomp(int channel, double precomp);
void SetTXACFCOMPPeqRun(int channel, int run);
void SetTXACFCOMPPrePeq(int channel, double prepeq);
// The CFC gain reduction at 1025 points from 0 Hz to Nyquist; *ready is 0
// until a new analysis frame has been computed. Test seam only.
void GetTXACFCOMPDisplayCompression(int channel, double* comp_values, int* ready);
void SetTXACompressorRun(int channel, int run);
void SetTXACompressorGain(int channel, double gain);
// Patch 25: 1 = the compressor acts as at unity gain below its clip (no gain,
// no clip) while its run flag, and so bp1, stay on. csDSP only; no redesign.
void SetTXACompressorBypass(int channel, int bypass);
void SetTXAosctrlRun(int channel, int run);
// RXA meter readouts. RXA_S_PK / RXA_S_AV are the real signal-strength
// meters. RXA_ADC_PK / RXA_ADC_AV measure the POST-DDC slice, which is a
// different question from the HL2's own pre-DDC full-spectrum clip
// indicator — they can disagree completely and both are worth showing.
enum AetherWdspRxMeter
{
    AETHER_WDSP_RXA_S_PK = 0,
    AETHER_WDSP_RXA_S_AV = 1,
    AETHER_WDSP_RXA_ADC_PK = 2,
    AETHER_WDSP_RXA_ADC_AV = 3,
    AETHER_WDSP_RXA_AGC_GAIN = 4
};
double GetRXAMeter(int channel, int meterType);
// TXA meter readouts (TXA.h txaMeterType), written once per DSP block by the
// channel worker and -400 before the first block and after a flush. ALC_GAIN is
// the ALC's gain at the block's END: positive dB = reduction. PK/AV are dB re
// unity. TXA_OUT_AV is left out: create_meter(enum_gain = -1) stores a pointer
// over it (pmtupdate[-1]) at open.
enum AetherWdspTxMeter
{
    AETHER_WDSP_TXA_MIC_PK = 0,
    AETHER_WDSP_TXA_MIC_AV = 1,
    AETHER_WDSP_TXA_EQ_PK = 2,
    AETHER_WDSP_TXA_EQ_AV = 3,
    AETHER_WDSP_TXA_LVLR_PK = 4,
    AETHER_WDSP_TXA_LVLR_AV = 5,
    AETHER_WDSP_TXA_LVLR_GAIN = 6,
    AETHER_WDSP_TXA_CFC_PK = 7,
    AETHER_WDSP_TXA_CFC_AV = 8,
    AETHER_WDSP_TXA_CFC_GAIN = 9,
    AETHER_WDSP_TXA_COMP_PK = 10,
    AETHER_WDSP_TXA_COMP_AV = 11,
    AETHER_WDSP_TXA_ALC_PK = 12,
    AETHER_WDSP_TXA_ALC_AV = 13,
    AETHER_WDSP_TXA_ALC_GAIN = 14,
    AETHER_WDSP_TXA_OUT_PK = 15
};
double GetTXAMeter(int channel, int meterType);

// ── AGC block on its own (wcpAGC.c, wcpAGC.h) ─────────────────────────────
//
// Used by WcpAgc only. Takes a handle and touches neither ch[] nor rxa[]/txa[],
// so it runs outside any channel, and it plans no FFT. No lock anywhere: the
// caller keeps the setters and xwcpagc() apart. in and out hold io_buffsize
// interleaved I/Q doubles; pmode 0 takes the larger of |I| and |Q| as the
// level, 1 their envelope. mode 0 is a fixed gain. The gain pointer is to
// volts / out_target, not to the gain applied.
typedef struct _wcpagc* WCPAGC;
WCPAGC create_wcpagc(int run, int mode, int pmode, double* in, double* out,
                     int io_buffsize, int sample_rate, double tau_attack,
                     double tau_decay, int n_tau, double max_gain, double var_gain,
                     double fixed_gain, double max_input, double out_targ,
                     double tau_fast_backaverage, double tau_fast_decay,
                     double pop_ratio, int hang_enable, double tau_hang_backmult,
                     double hangtime, double hang_thresh, double tau_hang_decay);
void destroy_wcpagc(WCPAGC a);
void flush_wcpagc(WCPAGC a);
void xwcpagc(WCPAGC a);
void setMaxGain_wcpagc(WCPAGC a, double max_gain);
double* getGainPtr_wcpagc(WCPAGC a);

// ── Neural Noise Reduction (NNR, nnr.c — new in WDSP 2.10) ────────────────
//
// A HOST-SIDE STAGE, like the impulse blanker above and unlike everything
// else here. create_nnr()/xnnr()/destroy_nnr() touch neither ch[] nor rxa[],
// so the block runs without a channel — which is what lets AetherSDR run it
// in AudioEngine beside DFNR and RN2 rather than inside the RXA chain, and
// therefore on every backend rather than only the ones that demodulate here
// (RFC #5684 §3.4). RXA builds its own NNR per channel regardless; that one
// is left at run=0 and is not this.
//
// The speech slots are trained on HF noise with SSB-processed speech. Measured on
// a 700 Hz carrier it attenuates 28 dB — it classifies an unmodulated tone as
// noise and deletes it. Voice modes only; CW, the digital modes and anything
// on the data path must never reach it.
//
// SAMPLE RATE MUST BE AN INTEGER MULTIPLE OF THE MODEL'S NETWORK RATE
// (16000 for the built-in models). calc_nnr() sets run = 0
// and logs otherwise, so a 44.1 kHz path would silently produce no noise
// reduction rather than an error. 48000 gives decim 3.
//
// BUFFER FORMAT is INTERLEAVED DOUBLE — I,Q,I,Q — `size` complex samples,
// same as the blanker. Only I is read. On output, Q is zeroed when cmode is
// 1 and mirrors I when it is 0. The same pointer may not be passed as both
// in and out: the block delays its output through an internal FIFO.
//
// LATENCY is 51.17 ms at 48 kHz, and getDelay_nnr() reports it in samples.
// That is less than WDSP's own spectral NR (64 ms). Both models have the same
// latency — the larger one costs processor time, not delay.
//
// SIZE AND RATE ARE FIXED AT CONSTRUCTION in practice. setSize_nnr() and
// setSamplerate_nnr() tear the block down and rebuild it, which reallocates
// per-slot buffers, re-plans FFTW_PATIENT transforms and re-deserialises all
// four trained models. Control-path work only — never from an audio callback.
//
// Every instance loads all four models and their transform state. Runtime cost
// depends on the active model; third_party/wdsp/README.md records the model data.
//
// LOCKING IS THE CALLER'S. The setters below are the RXA properties without
// their ch[channel].csDSP section (AETHERSDR-PATCHES.md patch 5), so a host
// that drives them from a GUI thread while xnnr() runs on an audio thread
// must serialise them itself.
//
// MODEL FILES: every construction looks for wdsp_nnr_0.bin through
// wdsp_nnr_3.bin in the PROCESS'S WORKING DIRECTORY and prefers each over its
// built-in copy. Each slot supplies its own transform geometry and is validated
// independently. Kept deliberately (RFC #5684 §8);
// third_party/wdsp/README.md has the measured behaviour.
typedef struct _nnr* NNR;

// run: 0 bypasses (a straight copy when in != out). position: which xnnr()
// call site acts, for hosts that call it from more than one. size: complex
// samples per xnnr() call. rate: must be a multiple of the model's network rate.
// Network rate, FFT size, hop and lookahead come from each model's metadata.
// mask_floor: how far one bin may be attenuated, −10 (most noise
// passed) to −50 (maximum suppression), default −25. cmode: 1 zeroes Q.
NNR create_nnr(int run, int position, int size, double* in_buff, double* out_buff,
               int rate, double mask_floor, int cmode);
void destroy_nnr(NNR a);
// Runs only when the block's own position matches `pos`; otherwise copies.
void xnnr(NNR a, int pos);
// Clears the FIFO, the overlap-add state and the network's recurrent state.
void flush_nnr(NNR a);
void setBuffers_nnr(NNR a, double* in, double* out);
// Both rebuild the block — control path only. See the note above.
void setSamplerate_nnr(NNR a, int rate);
void setSize_nnr(NNR a, int size);
// Algorithmic delay in samples at the dsp rate.
int getDelay_nnr(NNR a);
int getRun_nnr(NNR a);
// 0/1 = Standard/Premium speech, 2/3 = Standard/Premium CW. All are loaded;
// AetherSDR selects only the speech slots, since standalone NNR has no RXA
// training-band bypass. RETURNS THE SLOT ACTUALLY IN USE, which
// differs from the request when that slot holds no model — the documented way
// to discover what a build contains instead of assuming.
int setModel_nnr(NNR a, int slot);
int getModel_nnr(NNR a);

// The control surface. setMaskFloor_nnr is the one control the WDSP Guide
// intends operators to touch; the rest are undocumented tuning that AetherSDR
// exposes by decision (RFC #5684 §8). src/core/NnrControls.h carries each
// one's range and the value WDSP starts it at.
void setRun_nnr(NNR a, int run);
void setPosition_nnr(NNR a, int position);
void setCmode_nnr(NNR a, int cmode);
void setMaskFloor_nnr(NNR a, double floor_db);
// 0 = network, 1 = identity, 2 = lowpass. Debug; not an operator control.
void setTestMode_nnr(NNR a, int mode);
void setAlpha_nnr(NNR a, double alpha);
void setAlphaKnee_nnr(NNR a, double knee_db);
void setTau_nnr(NNR a, double tau);
void setMaxGain_nnr(NNR a, double gmax_db);
void setSmooth_nnr(NNR a, double att_ms, double rel_ms);

// ── Display analyzer (analyzer.c) ─────────────────────────────────────────
//
// WDSP's panadapter engine: windowed FFT, per-pixel detector, time averaging
// and conversion to dB, computed on WDSP-owned worker threads. `disp` is a
// slot in [0, 72) — its own namespace, not a channel id, though a host may
// reuse one as the other.
//
// XCreateAnalyzer sizes the buffers for FFTs up to `maxSize`; the input ring is
// 2 * maxSize samples, so `maxWriteahead` passed to SetAnalyzer must stay below
// that, and `bufferSize` must divide it. SetAnalyzer plans with FFTW_PATIENT:
// call it off any real-time thread and under the host's FFTW planner lock.
//
// Spectrum0 takes exactly `bufferSize` complex samples, INTERLEAVED DOUBLE,
// and reads element 2i+1 as I and 2i as Q — the swap mirrors the spectrum.
//
// GetPixels copies `numPixels` floats (dB) into `pixels` and sets *flag = 1
// when a frame newer than the last call exists, else sets *flag = 0.
//
// Detector modes: 0 peak, 1 Rosenfell, 2 average, 3 sample, 4 RMS.
// Average modes: -1 peak hold, 0 none, 1 linear recursive, 2 linear window,
// 3 log recursive.
void XCreateAnalyzer(int disp, int* success, int maxSize, int maxNumFft,
                     int maxStitch, char* appDataPath);
void DestroyAnalyzer(int disp);
int SetAnalyzer(int disp, int numPixout, int numFft, int complexInput,
                int* highSideLo, int fftSize, int bufferSize, int windowType,
                double kaiserPiAlpha, int overlap, int clipBins,
                double clipLowBins, double clipHighBins, int numPixels,
                int numStitch, int calibrationSet, double fMin, double fMax,
                int maxWriteahead);
void Spectrum0(int run, int disp, int ss, int LO, double* pbuff);
void GetPixels(int disp, int pixout, float* pixels, int* flag);
void ResetPixelBuffers(int disp);
void SetDisplayDetectorMode(int disp, int pixout, int mode);
void SetDisplayAverageMode(int disp, int pixout, int mode);
void SetDisplayNumAverage(int disp, int pixout, int num);
void SetDisplayAvBackmult(int disp, int pixout, double mult);
void SetDisplaySampleRate(int disp, int rate);
void SetDisplayNormOneHz(int disp, int pixout, int norm);

int GetWDSPVersion(void);

uint64_t wdspPortThreadAllocationSequence(void);
uint64_t wdspPortAllocationSequence(void);
uint64_t wdspPortOutstandingAllocations(void);

// TEST ONLY (AetherSDR patch 20). Makes the DSP worker sleep for this long
// immediately after dexchange() has released the host's blocked fexchange*,
// which is the window in which #5734's input overwrite happened. 0 (the
// default) is a single relaxed load and no sleep. Process-global.
void wdspPortSetHandoffPauseForTest(unsigned microseconds);
// TEST ONLY: arm the next worker at that same handoff; only the claiming worker
// waits. Poll the acknowledgement outside acquisition. Serialize fixtures and
// release (enabled=0) before retiring/closing that worker or arming another.
void wdspPortSetHandoffHoldForTest(int enabled);
int wdspPortHandoffHeldForTest(void);
// Same lifetime/serialization contract, but immediately BEFORE output memcpy.
void wdspPortSetOutputCopyHoldForTest(int enabled);
int wdspPortOutputCopyHeldForTest(void);
// Locks existing exchange then ring-count sections. Test/control only; caller owns
// an open channel and excludes destruction. Never an acquisition readiness API.
int GetChannelOutputSamplesForTest(int channel);
// After count readiness, wait for the previous handoff hook/DSP to finish.
// Test/control only; never call with either worker hold armed or entered.
void SynchronizeChannelWorkerForTest(int channel);
// Queues a correction-file restore on a TX channel's PureSignal correction
// thread. AetherSDR calls it only from wdsp_calcc_teardown_test (patch 22).
void PSRestoreCorr(int channel, char* filename);

// PureSignal (calcc.c), driven by core/dsp/WdspChannel's pureSignal*() wrappers
// for the Hermes-Lite 2 (Hl2PureSignal). TX channels only.
void pscc(int channel, int size, double* tx, double* rx);
void PSSaveCorr(int channel, char* filename);
void SetPSRunCal(int channel, int run);
void SetPSMox(int channel, int mox);
void GetPSInfo(int channel, int* info);
void SetPSControl(int channel, int reset, int mancal, int automode, int turnon);
void SetPSLoopDelay(int channel, double delay);
void SetPSMoxDelay(int channel, double delay);
double SetPSTXDelay(int channel, double delay);
void SetPSHWPeak(int channel, double peak);
void GetPSMaxTX(int channel, double* maxtx);
void SetPSFeedbackRate(int channel, int rate);

#ifdef __cplusplus
}
#endif
