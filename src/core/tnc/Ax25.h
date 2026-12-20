#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>
#include <QtGlobal>

#include <optional>

// Low-level AX.25 v2.0 frame primitives: callsign/SSID addresses plus parse and
// build of a raw frame (address fields through the info field, WITHOUT the HDLC
// flags or the trailing 2-byte FCS — the same "no FCS" convention used by the
// KISS path and AetherAx25LibmodemShim::buildTransmitAudioFromFrame()).
//
// These are deliberately self-contained (no Qt::Network, no DSP) so they can be
// unit-tested standalone and reused by the PMS connected-mode data link, the
// beacon, and the future APRS/AX.25 digipeater. Reference: AX.25 v2.2 spec.

namespace AetherSDR::ax25 {

// A single AX.25 address: a 1-6 character callsign plus a 0-15 SSID.
struct Address {
    QString call;
    int ssid{0};
    // Address-field flag bits as they sit in the SSID octet. For the digipeater
    // path we must preserve the "has-been-repeated" (H) bit on via callsigns and
    // the command/response (C) bits on the dest/src addresses.
    bool hasBeenRepeated{false}; // H bit (only meaningful on via addresses)
    bool commandResponse{false}; // C bit (dest = command, src = response sense)

    bool isValid() const { return !call.isEmpty() && ssid >= 0 && ssid <= 15; }

    // "N0CALL" or "N0CALL-7"; SSID 0 is omitted.
    QString toString() const;
    bool operator==(const Address& other) const
    {
        return call.compare(other.call, Qt::CaseInsensitive) == 0 && ssid == other.ssid;
    }
    bool operator!=(const Address& other) const { return !(*this == other); }

    // Parse "N0CALL" / "N0CALL-7" (case-insensitive). Returns nullopt if the
    // base callsign is empty/too long or the SSID is out of range.
    static std::optional<Address> parse(const QString& text);
};

// The AX.25 frame category, derived from the control octet.
enum class FrameType {
    I,    // Information (connected-mode data)
    RR,   // Receive Ready (supervisory)
    RNR,  // Receive Not Ready (supervisory)
    REJ,  // Reject (supervisory)
    SREJ, // Selective Reject (AX.25 v2.2 supervisory)
    SABM, // Set Async Balanced Mode (connect request, mod-8)
    // Set Async Balanced Mode Extended (connect request, mod-128 / AX.25 v2.2).
    // We are a mod-8 implementation and never send this, but we must DECODE it:
    // peers that prefer v2.2 (Direwolf among them) open with SABME and only fall
    // back to SABM after their retry budget runs out. Leaving it as Unknown made
    // us answer with silence, so a v2.2 caller waited out N2 before it could even
    // start. Decoding it lets the data link answer DM and trigger that fallback
    // immediately. See docs/HFMODEM.md §2.
    SABME,
    DISC, // Disconnect
    DM,   // Disconnected Mode (response: "I won't connect")
    UA,   // Unnumbered Acknowledge
    FRMR, // Frame Reject
    UI,   // Unnumbered Information (connectionless, e.g. APRS / beacons)
    XID,  // Exchange Identification (AX.25 v2.2 parameter negotiation)
    TEST, // Test (AX.25 v2.2 link-layer echo test)
    Unknown,
};

// AX.25 v2.2 XID negotiated link parameters (Format ID 0x82, Group ID 0x80).
struct XidParams {
    bool halfDuplex{true};
    bool srejSupported{false};
    bool rejSupported{true};
    bool mod8{true};
    bool mod128{false};
    bool hdlcOptionsPresent{false}; // On decode, absence preserves prior negotiation.
    int rxPaclenBytes{0}; // 0 = omitted
    int rxWindow{0};      // 0 = omitted
    int t1Ms{0};          // 0 = omitted
    int n2Retries{0};     // 0 = omitted
};

QByteArray encodeXidInfo(const XidParams& params);
std::optional<XidParams> decodeXidInfo(const QByteArray& info);

// A decoded / to-be-encoded AX.25 frame (mod-8 sequence space).
struct Frame {
    Address dest;
    Address src;
    QVector<Address> via; // digipeater path (0-8 addresses)
    FrameType type{FrameType::Unknown};

    // Sequence numbers (valid for I and S frames). 0-7.
    int ns{0}; // send sequence  N(S)  (I frames only)
    int nr{0}; // receive sequence N(R) (I and S frames)

    bool pollFinal{false}; // P/F bit
    // True when this frame is a *command* (vs response). For mod-8 AX.25 v2.x the
    // command/response sense lives in the two address C bits; we surface it here.
    bool command{true};
    // True when both address C-bits were identical (AX.25 v1.x frame where
    // command/response sense is not signalled on the wire).
    bool isV1{false};

    quint8 pid{0xF0}; // protocol id (I and UI frames). 0xF0 = no layer 3.
    QByteArray info;  // payload (I, UI, FRMR, XID, TEST frames)

    // Build the raw on-air frame (address..info, no FCS).
    QByteArray encode() const;

    // Parse a raw frame (address..info, no FCS). Returns nullopt if the address
    // fields or control octet are malformed.
    static std::optional<Frame> decode(const QByteArray& rawNoFcs);

    // Convenience constructors for the data-link state machine.
    static Frame makeU(const Address& dest, const Address& src, FrameType u,
                       bool pollFinal, bool command);
    static Frame makeS(const Address& dest, const Address& src, FrameType s,
                       int nr, bool pollFinal, bool command);
    static Frame makeI(const Address& dest, const Address& src, int ns, int nr,
                       bool pollFinal, const QByteArray& info, quint8 pid = 0xF0);
    static Frame makeUI(const Address& dest, const Address& src,
                        const QVector<Address>& via, const QByteArray& info,
                        quint8 pid = 0xF0);
};

QString frameTypeName(FrameType type);

} // namespace AetherSDR::ax25
