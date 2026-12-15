// The AK4951 companion board's radio keyer hang time, register 0x10 (#7870).
// A paddle on the radio's own key jack is keyed by the gateware keyer, whose
// break-in hang is cw_hang_time = {C1, C2[1:0]} of 0x10 (radio.v:953,
// iambic.v:230). AetherSDR sends its CW break-in Delay there, clamped to the
// field's 10 bits, behind the keyer-idle gate the other keyer registers use.
// Socket-free; no radio is involved and nothing is keyed.

#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/hl2/Hl2HardwareOptions.h"
#include "core/backends/hl2/MetisClient.h"
#include "core/backends/hl2/MetisProtocol.h"
#include "core/backends/ModelControlRequest.h"
#include "core/backends/RestoredRadioState.h"
#include "TestSettingsProfile.h"

#include <QCoreApplication>
#include <QMetaObject>

#include <array>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <vector>

using namespace AetherSDR;
using namespace AetherSDR::hl2;

namespace {
int g_failures = 0;
void check(bool ok, const char* what)
{
    std::fprintf(stderr, "%s %s\n", ok ? "[ OK ]" : "FAIL:", what);
    g_failures += ok ? 0 : 1;
}

using Ep2 = std::array<std::uint8_t, kUsbPacketSize>;

const std::uint8_t* bankOf(const Ep2& pkt, int which)
{
    return pkt.data() + (which == 0 ? 8 : 8 + kFrameSize) + 3;
}
std::uint8_t addrOf(const std::uint8_t* cc)
{
    return static_cast<std::uint8_t>(cc[0] & ~kC0MoxBit);
}
// The gateware's decode of the hang field, radio.v:953 and cw_openhpsdr.v:38.
int rtlHang(const Cc& cc)
{
    return (static_cast<int>(cc[1]) << 2) | (cc[2] & 0x03);
}
}  // namespace

namespace AetherSDR::hl2 {
struct MetisClientTestAccess {
    static void startWithoutSocket(MetisClient& c, const MetisClient::Params& p)
    {
        c.m_startTransportForTest = [](const MetisClient::Params&) { return true; };
        c.start(p);
        c.m_running = true;
    }
    static MetisClient::Params params(const MetisClient& c) { return c.m_params; }
    static std::size_t oneShotQueued(const MetisClient& c) { return c.m_oneShot.size(); }
    static std::size_t oneShotQueuedFor(const MetisClient& c, const Cc& bank)
    {
        std::size_t n = 0;
        for (const Cc& b : c.m_oneShot) {
            n += b == bank ? 1 : 0;
        }
        return n;
    }
    static void feedDatagram(MetisClient& c, std::span<const std::uint8_t> bytes)
    {
        c.handleDatagram(bytes);
    }
};

struct Hl2GatewareSidetoneTestAccess {
    static void setCodec(Hl2Backend& b, Hl2HardwareOptions::Codec codec)
    {
        Hl2HardwareOptions hw = b.m_hw;
        hw.codec = codec;
        b.applyHardwareOptions(hw, /*persist=*/false);
    }
    static MetisClient::Params clientParams(Hl2Backend& b)
    {
        MetisClient::Params out;
        QMetaObject::invokeMethod(b.m_metis, [metis = b.m_metis, &out] {
            out = MetisClientTestAccess::params(*metis);
        }, Qt::BlockingQueuedConnection);
        return out;
    }
    static std::optional<int> pendingHang(const Hl2Backend& b)
    {
        return b.pendingCwHangTimeMsForTest();
    }
};
}  // namespace AetherSDR::hl2

namespace {

std::vector<std::uint8_t> ep6(std::uint32_t seq, bool ptt)
{
    std::vector<std::uint8_t> pkt(kUsbPacketSize, 0);
    pkt[0] = 0xEF; pkt[1] = 0xFE; pkt[2] = 0x01; pkt[3] = 0x06;
    pkt[4] = static_cast<std::uint8_t>(seq >> 24);
    pkt[5] = static_cast<std::uint8_t>(seq >> 16);
    pkt[6] = static_cast<std::uint8_t>(seq >> 8);
    pkt[7] = static_cast<std::uint8_t>(seq);
    for (const std::size_t fs : {std::size_t{8}, std::size_t{8 + kFrameSize}}) {
        pkt[fs] = pkt[fs + 1] = pkt[fs + 2] = 0x7F;
        pkt[fs + 3] = ptt ? 0x01 : 0x00;
    }
    return pkt;
}
void radioReports(MetisClient& c, std::uint32_t seq, bool ptt)
{
    const auto pkt = ep6(seq, ptt);
    MetisClientTestAccess::feedDatagram(c, pkt);
}

struct Seen {
    int hangPitchBanks = 0;
    Cc last{};
    bool sawWanted = false;
};
Seen scan(MetisClient& c, int frames, const Cc& wanted = {})
{
    Seen s;
    for (int i = 0; i < frames; ++i) {
        const Ep2 pkt = c.buildNextControlPacket();
        for (int which = 0; which < 2; ++which) {
            const std::uint8_t* b = bankOf(pkt, which);
            const Cc cc{addrOf(b), b[1], b[2], b[3], b[4]};
            if (cc[0] == kC0CwHangPitch) {
                ++s.hangPitchBanks;
                s.last = cc;
                s.sawWanted = s.sawWanted || cc == wanted;
            }
        }
    }
    return s;
}

MetisClient::Params ak4951(int hangMs)
{
    MetisClient::Params p;
    p.hasCodec = true;
    p.gatewareSidetone = true;
    p.sidetoneVolume = 64;
    p.sidetonePitchHz = 700;
    p.cwHangTimeMs = hangMs;
    return p;
}

void encoder()
{
    check(ccCwSidetonePitch(600, 0) == Cc{0x20, 0x00, 0x00, 0x25, 0x08},
          "hang 0 ms: C1 and C2 zero, pitch 600 Hz in C3/C4");
    check(ccCwSidetonePitch(600, 500) == Cc{0x20, 0x7D, 0x00, 0x25, 0x08},
          "hang 500 ms: 500 >> 2 = 0x7D in C1, 500 & 3 = 0 in C2");
    check(ccCwSidetonePitch(600, 3) == Cc{0x20, 0x00, 0x03, 0x25, 0x08},
          "hang 3 ms: the two low bits land in C2[1:0]");
    check(ccCwSidetonePitch(600, 1023) == Cc{0x20, 0xFF, 0x03, 0x25, 0x08},
          "hang 1023 ms fills the 10-bit field");
    check(ccCwSidetonePitch(600, 2000) == ccCwSidetonePitch(600, 1023),
          "a 2000 ms break-in delay clamps to the field's 1023 ms");
    check(ccCwSidetonePitch(600, -7) == ccCwSidetonePitch(600, 0), "a negative delay clamps to 0");
    for (const int ms : {0, 1, 2, 3, 4, 250, 501, 1022, 1023}) {
        if (rtlHang(ccCwSidetonePitch(1234, ms)) != ms) {
            check(false, "the gateware decodes every hang value it was sent");
            return;
        }
    }
    check(true, "the gateware decodes every hang value it was sent");
}

void rotationCarriesHang()
{
    MetisClient c;
    MetisClientTestAccess::startWithoutSocket(c, ak4951(250));
    radioReports(c, 1, false);
    const Seen s = scan(c, 16);
    check(s.hangPitchBanks > 0 && s.last == ccCwSidetonePitch(700, 250),
          "the rotation sends 0x10 with the hang time the session started with");

    c.setGatewareSidetone(true, 64, 700, 600);
    check(MetisClientTestAccess::oneShotQueuedFor(c, ccCwSidetonePitch(700, 600)) == 1,
          "a delay change queues 0x10 with the new hang time and the unchanged pitch");
    check(MetisClientTestAccess::oneShotQueued(c) == 1, "and nothing else");
    radioReports(c, 2, false);
    check(scan(c, 16).last == ccCwSidetonePitch(700, 600), "the new hang time reaches the wire");

    c.setGatewareSidetone(true, 64, 700, 600);
    check(MetisClientTestAccess::oneShotQueued(c) == 0, "an unchanged delay queues nothing");

    for (const int ms : {610, 620, 630, 640}) {
        c.setGatewareSidetone(true, 64, 700, ms);
    }
    check(MetisClientTestAccess::oneShotQueued(c) == 1
              && MetisClientTestAccess::oneShotQueuedFor(c, ccCwSidetonePitch(700, 640)) == 1,
          "a run of delay changes leaves one queued 0x10, the last");

    c.setGatewareSidetone(true, 64, 800, 640);
    check(MetisClientTestAccess::oneShotQueuedFor(c, ccCwSidetonePitch(800, 640)) == 1,
          "a pitch change keeps the hang time");

    c.setGatewareSidetone(true, 64, 800, 1500);
    radioReports(c, 3, false);
    check(scan(c, 16).last == ccCwSidetonePitch(800, 1023)
              && MetisClientTestAccess::oneShotQueued(c) == 0,
          "a 1500 ms delay goes out as 1023 ms");
    c.setGatewareSidetone(true, 64, 800, 2000);
    check(MetisClientTestAccess::oneShotQueued(c) == 0,
          "a delay change that encodes to the bank on the radio queues nothing");
    check(MetisClientTestAccess::params(c).cwHangTimeMs == 2000,
          "and the client still holds the delay it was given");
}

void bareHl2()
{
    MetisClient c;
    MetisClient::Params p;
    p.hasCodec = false;
    MetisClientTestAccess::startWithoutSocket(c, p);
    radioReports(c, 1, false);
    c.setGatewareSidetone(false, 64, 700, 500);
    check(MetisClientTestAccess::oneShotQueued(c) == 0, "a bare HL2 queues no 0x10 for a delay");
    check(scan(c, 32).hangPitchBanks == 0, "a bare HL2 never writes 0x10");
}

// iambic.v:230 ends the hang on `delay == cw_hang_time_ms`; a value changed
// under a running count waits for the counter to wrap. The keyer holds its PTT
// (ptt_resp) through the hang, so a changed 0x10 goes only after a fresh idle report.
void idleGate()
{
    MetisClient c;
    MetisClientTestAccess::startWithoutSocket(c, ak4951(500));
    radioReports(c, 1, false);
    check(scan(c, 16).last == ccCwSidetonePitch(700, 500), "applied on an idle radio");

    radioReports(c, 2, true);
    const Cc shorter = ccCwSidetonePitch(700, 100);
    c.setGatewareSidetone(true, 64, 700, 100);
    Seen s = scan(c, 32, shorter);
    check(!s.sawWanted, "a shortened hang is not sent while the keyer reports keyed");
    check(s.last == ccCwSidetonePitch(700, 500), "the applied hang time repeats meanwhile");
    check(MetisClientTestAccess::oneShotQueued(c) == 1, "the change stays queued");

    radioReports(c, 3, false);
    s = scan(c, 32, shorter);
    check(s.sawWanted && s.last == shorter, "the change goes once a fresh frame reports idle");
    check(MetisClientTestAccess::oneShotQueued(c) == 0, "and the one-shot is spent");

    c.stop();
    MetisClientTestAccess::startWithoutSocket(c, ak4951(100));
    radioReports(c, 4, true);
    check(scan(c, 32).hangPitchBanks == 0,
          "a new session's first 0x10 waits while the keyer reports keyed");
}

void backendWiring()
{
    using Access = Hl2GatewareSidetoneTestAccess;
    using Field = TransmitControlRequest::Field;
    Hl2Backend b;
    Access::setCodec(b, Hl2HardwareOptions::Codec::Ak4951);
    MetisClient::Params p = Access::clientParams(b);
    check(p.gatewareSidetone && p.cwHangTimeMs == 500,
          "AK4951 declared: the backend holds TransmitModel's default 500 ms delay");

    TransmitControlRequest delay;
    delay.field = Field::CwDelay;
    delay.value = 120;
    check(b.requestTransmitControl(delay, TunePowerContext::Deferred) == ReceiveDispatch::LocalOnly,
          "the break-in delay stays host-owned");
    p = Access::clientParams(b);
    check(p.cwHangTimeMs == 120 && p.sidetonePitchHz == 600,
          "a delay change reaches the client beside the pitch");

    for (const bool on : {false, true, false}) {
        TransmitControlRequest breakIn;
        breakIn.field = Field::CwBreakIn;
        breakIn.value = on;
        check(b.requestTransmitControl(breakIn, TunePowerContext::Deferred)
                  == ReceiveDispatch::LocalOnly,
              "Break In stays host-owned");
        p = Access::clientParams(b);
        check(p.cwHangTimeMs == 120,
              "Break In on or off leaves the radio keyer's hang at the delay");
    }

    delay.value = 2000;
    b.requestTransmitControl(delay, TunePowerContext::Deferred);
    p = Access::clientParams(b);
    check(p.cwHangTimeMs == 2000
              && ccCwSidetonePitch(p.sidetonePitchHz, p.cwHangTimeMs)
                     == ccCwSidetonePitch(600, 1023),
          "a 2000 ms delay goes on the wire as 1023 ms");

    RestoredRadioState saved;
    saved.cwDelay = 300;
    b.applyRestoredState(saved);
    p = Access::clientParams(b);
    check(p.cwHangTimeMs == 300, "the backend holds a restored delay");
    saved.cwDelay = -1;
    b.applyRestoredState(saved);
    p = Access::clientParams(b);
    check(p.cwHangTimeMs == 500, "no restored delay is TransmitModel's 500 ms");

    Access::setCodec(b, Hl2HardwareOptions::Codec::None);
    delay.value = 50;
    b.requestTransmitControl(delay, TunePowerContext::Deferred);
    p = Access::clientParams(b);
    check(!p.gatewareSidetone, "a bare HL2 still writes no 0x10 after a delay change");
}

void connectSeed()
{
    using Access = Hl2GatewareSidetoneTestAccess;
    using Field = TransmitControlRequest::Field;
    Hl2Backend b;
    Access::setCodec(b, Hl2HardwareOptions::Codec::Ak4951);
    RestoredRadioState saved;
    saved.cwDelay = 300;
    b.applyRestoredState(saved);
    RadioConnectRequest request;
    request.host = QStringLiteral("192.0.2.1");
    request.serial = QStringLiteral("AA:BB:CC:DD:EE:71");
    request.params.insert(QStringLiteral("boardMaxRx"), 4);
    b.connectRadio(request);
    check(Access::pendingHang(b) == 300, "the session a connect starts carries the restored delay");
    TransmitControlRequest delay;
    delay.field = Field::CwDelay;
    delay.value = 120;
    b.requestTransmitControl(delay, TunePowerContext::Deferred);
    check(Access::pendingHang(b) == 120, "a delay changed while the DSP opens reaches that session");
    b.disconnectRadio();
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("hl2-ak4951-hang-time-test"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "Cannot create isolated settings profile\n");
        return 1;
    }
    QCoreApplication app(argc, argv);
    encoder();
    rotationCarriesHang();
    bareHl2();
    idleGate();
    backendWiring();
    connectSeed();
    if (g_failures == 0) {
        std::fprintf(stderr, "hl2_ak4951_hang_time_test: all passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
