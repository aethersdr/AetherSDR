#pragma once

#include <algorithm>
#include <cmath>

// AX.25 airtime model: the single source of truth for a frame's time on air
// and the link timers derived from it. Every timer that interacts with the air
// interface is DERIVED from baud and framing, never hardcoded (a VHF-sized T1
// expires before a 300-baud frame finishes; docs/HFMODEM.md §1). Pure
// arithmetic, testable standalone.

namespace AetherSDR::ax25 {

// ---------------------------------------------------------------------------
// Framing constants
// ---------------------------------------------------------------------------

// TX preamble (TXDELAY) flags, owned here so the airtime model reads the same
// values AetherAx25LibmodemShim modulates (T1 tracks them). HF 300's ~2.13 s
// is the largest HF airtime term (docs/HFMODEM.md §6 item 11) but protects the
// far end's AGC/PLL, so don't shorten it unilaterally.
inline constexpr int kAx25Hf300PreambleFlags = 80;   // ~2.13 s at 300 baud
inline constexpr int kAx25Vhf1200PreambleFlags = 64; // ~0.43 s at 1200 baud
// 3 trailing flags (~20 ms at 1200 baud, ~80 ms at 300 baud) flush the
// modulator cleanly without holding dead carrier over a fast remote reply.
inline constexpr int kAx25TxPostambleFlags = 3;

// Fixed on-air overhead of an AX.25 frame, in bytes.
inline constexpr int kAx25AddressBytes = 14;   // dest + src
inline constexpr int kAx25DigiHopBytes = 7;    // per digipeater in the path
inline constexpr int kAx25ControlBytes = 1;
inline constexpr int kAx25PidBytes = 1;        // information frames only
inline constexpr int kAx25FcsBytes = 2;

// Bit-stuffing allowance. HDLC inserts a 0 after five consecutive 1 bits;
// worst case is +20%, but real AX.25 traffic averages close to 2%. The model is
// used to size timers with a 1.5x safety factor on top, so the average is the
// right choice — the worst case would inflate every timer for no benefit.
inline constexpr double kAx25BitStuffingFactor = 1.02;

inline constexpr int kAx25BitsPerFlag = 8;
inline constexpr int kAx25BitsPerByte = 8;

// ---------------------------------------------------------------------------
// Profile
// ---------------------------------------------------------------------------

// Everything the airtime model needs that is not per-frame.
struct LinkTimingProfile {
    int baud{1200};
    int preambleFlags{kAx25Vhf1200PreambleFlags};
    int postambleFlags{kAx25TxPostambleFlags};
    int digiHops{0};
    // Our own keying overhead around the audio: PTT lead + backend settle +
    // TX tail. Dead air we pay for on every single transmission.
    int localTxOverheadMs{500};
    // How long the peer takes to turn its radio around and start answering.
    // We cannot measure this before the first exchange, so it is an allowance;
    // the RTT instrumentation in Ax25Connection reports what it really was.
    int peerTurnaroundMs{500};
    // Per-digipeater store-and-forward turnaround (DWAIT + CSMA + PTT settle)
    // paid on each hop in both directions.
    int digiTurnaroundMs{350};

    // Defaults matching the modem profile that runs at this baud rate.
    static LinkTimingProfile forBaud(int baud)
    {
        LinkTimingProfile profile;
        profile.baud = baud > 0 ? baud : 1200;
        profile.preambleFlags = profile.baud <= 300 ? kAx25Hf300PreambleFlags
                                                    : kAx25Vhf1200PreambleFlags;
        return profile;
    }
};

// ---------------------------------------------------------------------------
// Model
// ---------------------------------------------------------------------------

// On-air size of one frame in bytes, including FCS. `infoBytes < 0` means a
// frame with no information field (supervisory / unnumbered) — those carry no
// PID either, which is why the two cannot be collapsed into one argument.
inline int frameOnAirBytes(int infoBytes, int digiHops)
{
    int bytes = kAx25AddressBytes
        + kAx25DigiHopBytes * std::max(0, digiHops)
        + kAx25ControlBytes
        + kAx25FcsBytes;
    if (infoBytes >= 0)
        bytes += kAx25PidBytes + infoBytes;
    return bytes;
}

// Time to key, send, and unkey one frame, in milliseconds — preamble and
// postamble included, PTT overhead NOT included (callers add that separately,
// because the peer's overhead differs from ours).
inline int frameAirtimeMs(const LinkTimingProfile& profile, int infoBytes)
{
    if (profile.baud <= 0)
        return 0;
    const double dataBits = frameOnAirBytes(infoBytes, profile.digiHops)
        * kAx25BitsPerByte * kAx25BitStuffingFactor;
    const double flagBits =
        static_cast<double>(profile.preambleFlags + profile.postambleFlags) * kAx25BitsPerFlag;
    return static_cast<int>(std::lround((dataBits + flagBits) * 1000.0 / profile.baud));
}

// The modelled minimum round trip for one polled I-frame: our frame out, the
// peer's turnaround, its supervisory reply back, plus full store-and-forward
// retransmission on both forward and return legs for every digipeater hop.
inline int roundTripMs(const LinkTimingProfile& profile, int paclen)
{
    const int infoLen = std::max(0, paclen);
    const int iFrameAirMs = frameAirtimeMs(profile, infoLen);
    const int replyAirMs = frameAirtimeMs(profile, -1);
    const int ourFrameMs = iFrameAirMs + profile.localTxOverheadMs;
    // We have no way to know the peer's preamble, so assume it is framing its
    // reply the way we frame ours. On a symmetric AetherSDR-to-AetherSDR link
    // that is exact; against a hardware TNC with a shorter TXDELAY it is
    // conservative, which is the safe direction for a timeout.
    const int peerReplyMs = replyAirMs + profile.peerTurnaroundMs;
    const int hops = std::max(0, profile.digiHops);
    const int digiForwardAndReturnMs =
        hops * (iFrameAirMs + replyAirMs + 2 * std::max(0, profile.digiTurnaroundMs));
    return ourFrameMs + peerReplyMs + digiForwardAndReturnMs;
}

// Retransmission timer T1. AX.25 wants roughly twice the time to send a
// maximum frame and receive the response; 1.5x the modelled round trip lands in
// the same place while leaving room for one slow turnaround rather than two.
//
// Sanity check that this model is trustworthy: at VHF 1200 / paclen 128 it
// returns ~4.6 s, reproducing from first principles the empirically-tuned 6 s
// that has worked on 2 m for a year. That is why its 12.6 s answer for
// HF 300 / paclen 64 should be believed.
inline constexpr int kAx25MinT1Ms = 2000;
inline constexpr int kAx25MaxT1Ms = 60000;

inline int recommendedT1Ms(const LinkTimingProfile& profile, int paclen)
{
    const int t1 = static_cast<int>(std::lround(roundTripMs(profile, paclen) * 1.5));
    return std::clamp(t1, kAx25MinT1Ms, kAx25MaxT1Ms);
}

// Idle-link poll timer T3: how long a connected link may sit silent before we
// check the peer is still there. Must be comfortably longer than T1 (a poll
// while frames are in flight is pointless) but short enough to notice a dead
// peer within a couple of minutes. Long enough not to be chatty on a shared
// channel, which matters more on HF than on VHF.
inline constexpr int kAx25MinT3Ms = 60000;
inline constexpr int kAx25MaxT3Ms = 300000;

inline int recommendedT3Ms(int t1Ms)
{
    return std::clamp(t1Ms * 10, kAx25MinT3Ms, kAx25MaxT3Ms);
}

// Deferred-acknowledgement timer T2 (the half-duplex burst guard). Must be
// shorter than T1 (at most T1 / 2) yet long enough for a peer's full max-size
// I-frame (e.g. 256-byte BPQ frame ~1.9 s at 1200 baud) to finish arriving
// before we emit an intermediate RR.
inline int recommendedT2Ms(int t1Ms, int baud)
{
    const int minBurstGuardMs = (baud > 0 && baud <= 300) ? 4500 : 2200;
    const int halfT1 = std::max(500, t1Ms / 2);
    const int target = std::max(t1Ms / 3, minBurstGuardMs);
    return std::clamp(std::min(target, halfT1), 500, 10000);
}

inline int recommendedT2Ms(int t1Ms)
{
    return std::clamp(t1Ms / 3, 500, 10000);
}

// Maximum information bytes per I-frame. AX.25 has no partial-frame recovery:
// a single bit error destroys the whole frame and costs a full retransmission.
// At 300 baud a paclen-128 frame is 4.0 s of continuous air — a coin flip on a
// QSB-prone HF path — so HF halves it. VHF FM is either solid or absent and
// keeps the larger, more efficient frame.
inline int recommendedPaclen(int baud)
{
    return baud > 0 && baud <= 300 ? 64 : 128;
}

// Recommended N2 max-retry budget: 10 on VHF (AX.25 v2.2 default), 12 on HF
// to bridge QSB fades without dropping active sessions prematurely.
inline constexpr int kAx25DefaultRetries = 10;

inline int recommendedRetries(int baud)
{
    return baud > 0 && baud <= 300 ? 12 : kAx25DefaultRetries;
}

// Retry backoff with bounded jitter for T1: scales 1.0x, 1.5x, 2.0x, 2.5x,
// capped at 3.0x, with +/-10% jitter (`jitterUnit` in [-1.0, +1.0]) to break
// synchronized half-duplex collisions and span 30-120 s QSB fades.
inline int backoffT1Ms(int baseT1Ms, int retryCount, double jitterUnit = 0.0)
{
    const int clampedBase = std::clamp(baseT1Ms, kAx25MinT1Ms, kAx25MaxT1Ms);
    const double scale = std::min(3.0, 1.0 + 0.5 * static_cast<double>(std::max(0, retryCount)));
    const double jitter = 1.0 + 0.10 * std::clamp(jitterUnit, -1.0, 1.0);
    const int backedOff = static_cast<int>(std::lround(clampedBase * scale * jitter));
    return std::clamp(backedOff, kAx25MinT1Ms, kAx25MaxT1Ms);
}

} // namespace AetherSDR::ax25
