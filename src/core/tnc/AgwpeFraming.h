#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>
#include <QtGlobal>

// AGWPE ("AGW Packet Engine") TCP host-interface framing. No Qt::Network
// dependency so it can be unit-tested standalone.
//
// Every AGWPE frame is a fixed 36-byte little-endian header followed by
// DataLen bytes of data:
//   0  Port      (1)   radio port, 0-based
//   1  reserved  (3)
//   4  DataKind  (1)   ASCII frame code ('R', 'X', 'C', 'D', ...)
//   5  reserved  (1)
//   6  PID       (1)
//   7  reserved  (1)
//   8  CallFrom  (10)  NUL-padded ASCII "CALL-SSID"
//   18 CallTo    (10)
//   28 DataLen   (4)   little-endian uint32
//   32 User      (4)   reserved
//
// Reference: the AGWPE TCP/IP API (SV2AGW), and the client in
// github.com/la5nta/wl2k-go transport/ax25/agwpe that Pat uses.

namespace AetherSDR::agwpe {

constexpr int kHeaderBytes = 36;
constexpr int kCallBytes = 10;

// Largest data field accepted from a client before the stream is treated as
// desynchronised. Pat writes B2F blocks of a few KB at most; the biggest
// legitimate frame is a login ('P', 510 bytes).
constexpr quint32 kMaxDataBytes = 64 * 1024;

struct Frame {
    quint8 port{0};
    char kind{0};
    quint8 pid{0};
    QString from;
    QString to;
    QByteArray data;
};

// Serialise a frame (header + data) as one contiguous buffer. Callers must
// write it to the socket in a single write: Pat's reader takes the data with
// one Read() and treats a short read as a fatal error.
QByteArray encode(const Frame& frame);

// Incremental deframer. Feed arbitrary socket chunks; returns complete frames.
// Once a header announces more than kMaxDataBytes the decoder latches
// failed() and returns nothing further: AGWPE has no resync marker, so the
// only safe recovery is to drop the client.
class Decoder {
public:
    QVector<Frame> feed(const QByteArray& bytes);
    bool failed() const { return m_failed; }
    void reset();

private:
    QByteArray m_buffer;
    bool m_failed{false};
};

// Little-endian uint32 as a 4-byte data field ('Y' / 'y' replies).
QByteArray u32le(quint32 value);

} // namespace AetherSDR::agwpe
