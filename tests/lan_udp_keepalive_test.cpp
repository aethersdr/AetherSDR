// Socket-free: inject the terminal LAN bind and write, then drive the production
// start(), rebindToEphemeralPort(), receive path, keepalive timer and receive
// buffer revocation. No firmware peer or radio. 4993 is the radio's measured LAN
// VITA source port (fw 4.3.16).
#include "core/backends/flex/FlexReceiveData.h"
#include "core/backends/flex/PanadapterStream.h"
#include "core/backends/flex/RadioConnection.h"
#include "TestSettingsProfile.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QHostAddress>
#include <QMetaObject>
#include <QNetworkDatagram>
#include <QTimer>
#include <cstdio>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace AetherSDR {
class LanUdpKeepaliveTestAccess {
public:
    static void inject(PanadapterStream& stream,
                       std::function<qint64(const QByteArray&, const QHostAddress&, quint16)> write)
    {
        stream.m_lanBindForTest = [] { return true; };
        stream.m_lanWriteForTest = std::move(write);
        stream.m_wanBindForTest = [] { return true; };
        stream.m_wanWriteForTest = [](const QByteArray& payload, const QHostAddress&, quint16) {
            return qint64(payload.size());
        };
    }
    static void refuseNextBind(PanadapterStream& stream)
    {
        stream.m_localPort = 40000;
        stream.m_localAddress = QHostAddress::LocalHost;
        stream.m_grantedRcvBufBytes.store(1024 * 1024);
        stream.m_lanBindForTest = [] { return false; };
    }
    static bool measuringFirstPacket(const PanadapterStream& stream)
    {
        return stream.m_routedPrimeElapsed.isValid();
    }
    static void setRadioAddress(RadioConnection& conn, const QHostAddress& radio)
    {
        conn.m_radioAddr = radio;
    }
    static bool rebind(PanadapterStream& stream, RadioConnection* conn)
    {
        return stream.rebindToEphemeralPort(conn);
    }
    static void receive(PanadapterStream& stream, const QByteArray& payload,
                        const QHostAddress& from, quint16 port)
    {
        QNetworkDatagram dg(payload);
        dg.setSender(from, port);
        stream.handleReceivedDatagram(dg);
    }
    static QTimer& timer(PanadapterStream& stream) { return *stream.m_lanKeepaliveTimer; }
    // A half-assembled FFT row and waterfall tile from the current binding.
    static void partialRows(PanadapterStream& stream, quint32 pan, quint32 waterfall)
    {
        QMutexLocker lock(&stream.m_streamMutex);
        stream.m_frames[pan];
        stream.m_wfFrames[waterfall];
    }
    static bool hasPartialRows(PanadapterStream& stream)
    {
        QMutexLocker lock(&stream.m_streamMutex);
        return !stream.m_frames.isEmpty() || !stream.m_wfFrames.isEmpty();
    }
    static bool knowsPan(PanadapterStream& stream, quint32 pan)
    {
        QMutexLocker lock(&stream.m_streamMutex);
        return stream.m_knownPanStreams.contains(pan);
    }
    static void timeout(PanadapterStream& stream)
    {
        QMetaObject::invokeMethod(stream.m_lanKeepaliveTimer, "timeout", Qt::DirectConnection);
    }
};
}
using namespace AetherSDR;

namespace {
int failures = 0;
void check(bool ok, const char* claim)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", claim);
    failures += !ok;
}
struct Datagram {
    QByteArray payload;
    QHostAddress destination;
    quint16 port;
};
// Keepalives only; the 4992 registration prime shares the injected write.
std::vector<Datagram> keepalives(const std::vector<Datagram>& recorded)
{
    std::vector<Datagram> out;
    for (const Datagram& d : recorded) {
        if (d.port != 4992)
            out.push_back(d);
    }
    return out;
}
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("lan-udp-keepalive"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "FAIL: cannot create isolated settings profile\n");
        return 1;
    }
    QCoreApplication app(argc, argv);
    const QByteArray ping(1, '\x00');
    const QByteArray vita(PanadapterStream::VITA49_HEADER_BYTES, '\x00');
    std::vector<Datagram> recorded;
    qint64 writeResult = 0;  // 0 = echo the payload size
    PanadapterStream stream;
    LanUdpKeepaliveTestAccess::inject(stream,
        [&](const QByteArray& payload, const QHostAddress& destination, quint16 port) -> qint64 {
            recorded.push_back({payload, destination, port});
            return writeResult ? writeResult : payload.size();
        });
    stream.init();
    RadioConnection conn;

    check(stream.start(&conn) && keepalives(recorded).empty()
              && !LanUdpKeepaliveTestAccess::timer(stream).isActive(),
          "start() without a radio address: no keepalive and no timer");
    stream.stop();

    for (const QHostAddress& radio : {QHostAddress(QStringLiteral("192.168.50.254")),
                                      QHostAddress(QStringLiteral("fd58:eee:46e8::10"))}) {
        LanUdpKeepaliveTestAccess::setRadioAddress(conn, radio);
        recorded.clear();
        const qint64 bytesBefore = stream.totalTxBytes();
        check(stream.start(&conn), "start() binds through the injected LAN seam");
        auto sent = keepalives(recorded);
        check(sent.size() == 1 && sent[0].payload == ping
              && sent[0].destination == radio && sent[0].port == 4993,
              "start() sends one 1-byte keepalive to the radio's VITA source port 4993");
        check(LanUdpKeepaliveTestAccess::timer(stream).isActive()
              && LanUdpKeepaliveTestAccess::timer(stream).interval() == 5000,
              "start() runs the keepalive timer every 5 s");

        LanUdpKeepaliveTestAccess::receive(stream, vita, radio, 4993);
        check(stream.hasReceivedPackets(), "the first VITA packet is recorded");
        LanUdpKeepaliveTestAccess::timeout(stream);
        sent = keepalives(recorded);
        check(LanUdpKeepaliveTestAccess::timer(stream).isActive()
              && sent.size() == 2 && sent[1].port == 4993,
              "keepalive continues after the first VITA packet arrives");
        check(stream.totalTxBytes() - bytesBefore == qint64(recorded.size()),
              "keepalive and prime bytes are counted");

        recorded.clear();
        check(LanUdpKeepaliveTestAccess::rebind(stream, &conn),
              "rebindToEphemeralPort() binds through the injected LAN seam");
        sent = keepalives(recorded);
        check(sent.size() == 1 && sent[0].port == 4993 && sent[0].destination == radio
              && LanUdpKeepaliveTestAccess::timer(stream).isActive(),
              "rebindToEphemeralPort() re-arms the keepalive at 4993");

        recorded.clear();
        writeResult = -1;
        const qint64 bytesBeforeFail = stream.totalTxBytes();
        LanUdpKeepaliveTestAccess::timeout(stream);
        LanUdpKeepaliveTestAccess::timeout(stream);
        writeResult = 0;
        check(stream.totalTxBytes() == bytesBeforeFail
              && LanUdpKeepaliveTestAccess::timer(stream).isActive(),
              "a failed send counts no bytes and keeps the timer running");
        LanUdpKeepaliveTestAccess::timeout(stream);
        check(stream.totalTxBytes() - bytesBeforeFail == 1, "the next successful send counts again");

        recorded.clear();
        stream.stop();
        check(!LanUdpKeepaliveTestAccess::timer(stream).isActive(), "stop() stops the keepalive");
        check(!LanUdpKeepaliveTestAccess::measuringFirstPacket(stream), "stop retires first-packet timing");
        LanUdpKeepaliveTestAccess::timeout(stream);
        check(recorded.empty(), "a late timeout after stop() sends nothing");
    }

    check(stream.start(&conn), "start() before switching to WAN");
    check(stream.startWan(QHostAddress::LocalHost, 4993), "injected WAN bind succeeds");
    check(!LanUdpKeepaliveTestAccess::timer(stream).isActive(), "switching to WAN stops the LAN keepalive");
    check(LanUdpKeepaliveTestAccess::measuringFirstPacket(stream), "WAN bind starts its own first-packet timing");
    recorded.clear();
    LanUdpKeepaliveTestAccess::timeout(stream);
    check(recorded.empty(), "WAN mode never sends the LAN keepalive");
    stream.stop();

    // rebindToEphemeralPort() is the production LAN rebind (the port-collision
    // retry). It must revoke what the old binding queued, while the command
    // session keeps its registered displays.
    {
        std::vector<quint64> wakes;
        auto data = std::make_shared<FlexReceiveData>([&wakes](quint64 generation) {
            wakes.push_back(generation);
        });
        data->begin();
        PanadapterStream bound(nullptr, data);
        LanUdpKeepaliveTestAccess::inject(bound,
            [](const QByteArray& payload, const QHostAddress&, quint16) { return qint64(payload.size()); });
        bound.init();
        check(bound.start(&conn), "start() with a receive buffer binds through the injected seam");
        constexpr quint32 pan = 0x40000000;
        constexpr quint32 waterfall = 0x42000000;
        bound.registerPanStream(pan);
        bound.registerWfStream(waterfall);
        const ReceiveDataLease oldSession = data->sessionLease();
        const ReceiveDataLease oldPan = data->streamLease(pan, false);
        data->spectrum({pan, {-90, -91}, {-140, -20, 1}, 1, ReceiveReceipt::now(), oldPan});
        const quint64 oldWake = wakes.empty() ? 0 : wakes.back();
        LanUdpKeepaliveTestAccess::partialRows(bound, pan, waterfall);
        check(oldSession && oldSession->current() && oldPan && oldPan->current() && oldWake != 0
              && LanUdpKeepaliveTestAccess::hasPartialRows(bound),
              "the old binding holds a live lease, a queued frame and partial rows");

        check(LanUdpKeepaliveTestAccess::rebind(bound, &conn), "rebind with a receive buffer succeeds");
        check(!oldSession->current() && !oldPan->current(),
              "rebindToEphemeralPort() revokes the old binding's leases");
        check(data->take(oldWake).empty(), "a frame queued before the rebind is not delivered");
        check(!LanUdpKeepaliveTestAccess::hasPartialRows(bound),
              "rebindToEphemeralPort() drops rows assembled on the old binding");
        const ReceiveDataLease renewed = data->streamLease(pan, false);
        check(LanUdpKeepaliveTestAccess::knowsPan(bound, pan) && renewed && renewed->current()
              && renewed != oldPan && data->streamLease(waterfall, true)
              && data->streamLease(waterfall, true)->current(),
              "the pan and waterfall registrations survive the rebind under fresh leases");
        LanUdpKeepaliveTestAccess::refuseNextBind(bound);
        check(!LanUdpKeepaliveTestAccess::rebind(bound, &conn)
              && bound.localPort() == 0 && bound.localAddress().isNull()
              && bound.streamDiagnostics().kernelReceiveBufferBytes == 0,
              "failed rebind no longer advertises the closed socket or its grant");
        bound.stop();
    }

    std::printf("%s lan_udp_keepalive_test\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
