// The AK4951 companion board's own CW sidetone registers, 0x0f and 0x10
// (aethersdr/AetherSDR#7651). Socket-free: the encoders are pure, MetisClient's
// packet builder is driven through the MetisClientTestAccess friend seam, and the
// backend's wiring is read back from its MetisClient on the I/O thread.
//
// Register layout read from HL2 gateware 74.2: localaudio.v (sidetone volume
// cmd_data[23:16] at 0x0f, pitch {cmd_data[15:8], cmd_data[3:0]} at 0x10),
// dsopenhpsdr1.v / cw_openhpsdr.v / radio.v (the other fields of both registers).
// No radio is involved and nothing is keyed.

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
std::uint32_t dataOf(const Cc& cc)
{
    return (std::uint32_t(cc[1]) << 24) | (std::uint32_t(cc[2]) << 16)
         | (std::uint32_t(cc[3]) << 8) | std::uint32_t(cc[4]);
}
// The gateware's own decode, localaudio.v lines 60-66.
int rtlVolume(const Cc& cc) { return static_cast<int>((dataOf(cc) >> 16) & 0xFF); }
int rtlPitch(const Cc& cc)
{
    const std::uint32_t d = dataOf(cc);
    return static_cast<int>((((d >> 8) & 0xFF) << 4) | (d & 0x0F));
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
    static void queueOneShot(MetisClient& c, const Cc& bank) { c.m_oneShot.push_back(bank); }
    static void feedDatagram(MetisClient& c, std::span<const std::uint8_t> bytes)
    {
        c.handleDatagram(bytes);
    }
    static qint64 nowMs(const MetisClient& c) { return c.controlNowMs(); }
};

struct Hl2GatewareSidetoneTestAccess {
    static void setCodec(Hl2Backend& b, Hl2HardwareOptions::Codec codec)
    {
        Hl2HardwareOptions hw = b.m_hw;
        hw.codec = codec;
        b.applyHardwareOptions(hw, /*persist=*/false);
    }
    // Read on the I/O thread, so every queued setter posted before it has run.
    static MetisClient::Params clientParams(Hl2Backend& b)
    {
        MetisClient::Params out;
        QMetaObject::invokeMethod(b.m_metis, [metis = b.m_metis, &out] {
            out = MetisClientTestAccess::params(*metis);
        }, Qt::BlockingQueuedConnection);
        return out;
    }
};
}  // namespace AetherSDR::hl2

namespace {

// Which sidetone banks a run of frames carries, and the last of each seen.
struct Seen {
    int volumeBanks = 0;
    int pitchBanks = 0;
    Cc volume{};
    Cc pitch{};
};
Seen scan(MetisClient& c, int frames)
{
    Seen s;
    for (int i = 0; i < frames; ++i) {
        const Ep2 pkt = c.buildNextControlPacket();
        for (int which = 0; which < 2; ++which) {
            const std::uint8_t* b = bankOf(pkt, which);
            Cc cc{addrOf(b), b[1], b[2], b[3], b[4]};
            if (cc[0] == kC0CwConfig) { ++s.volumeBanks; s.volume = cc; }
            if (cc[0] == kC0CwHangPitch) { ++s.pitchBanks; s.pitch = cc; }
        }
    }
    return s;
}

// One EP6 datagram whose two frames both report ptt_resp (C0 bit 0) as given,
// free-running telemetry address 0. The radio's own keying, as control.v:456 and
// :472-475 compose it; on the AK4951 build it includes the gateware keyer's PTT.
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
// The sidetone banks of a run of frames built at `nowMs`.
Seen scanAt(MetisClient& c, int frames, qint64 nowMs)
{
    Seen s;
    for (int i = 0; i < frames; ++i) {
        const Ep2 pkt = c.buildNextControlPacket(nowMs);
        for (int which = 0; which < 2; ++which) {
            const std::uint8_t* b = bankOf(pkt, which);
            Cc cc{addrOf(b), b[1], b[2], b[3], b[4]};
            if (cc[0] == kC0CwConfig) { ++s.volumeBanks; s.volume = cc; }
            if (cc[0] == kC0CwHangPitch) { ++s.pitchBanks; s.pitch = cc; }
        }
    }
    return s;
}
// Every sidetone bank of a run of frames, to catch a single early one.
bool anyBank(MetisClient& c, int frames, const Cc& wanted)
{
    bool seen = false;
    for (int i = 0; i < frames; ++i) {
        const Ep2 pkt = c.buildNextControlPacket();
        for (int which = 0; which < 2; ++which) {
            const std::uint8_t* b = bankOf(pkt, which);
            seen = seen || Cc{addrOf(b), b[1], b[2], b[3], b[4]} == wanted;
        }
    }
    return seen;
}

void encoders()
{
    check(kC0CwConfig == (0x0f << 1) && kC0CwHangPitch == (0x10 << 1),
          "C0 bytes are addresses 0x0f and 0x10 shifted past MOX");

    check(ccCwSidetoneVolume(64) == Cc{0x1E, 0x00, 0x40, 0x00, 0x00},
          "volume 64: 1E 00 40 00 00");
    check(ccCwSidetoneVolume(200) == Cc{0x1E, 0x00, 0x7F, 0x00, 0x00},
          "volume clamps to 127: the multiplier is signed 8-bit");
    check(ccCwSidetoneVolume(-3) == Cc{0x1E, 0x00, 0x00, 0x00, 0x00}, "volume clamps to 0");
    check(ccCwSidetoneVolume(10, true, 20) == Cc{0x1E, 0x01, 0x0A, 0x14, 0x00},
          "CWX enable lands in C1 bit 0 and the PTT delay in C3");
    check(rtlVolume(ccCwSidetoneVolume(99)) == 99, "the gateware decodes the volume from C2");

    check(ccCwSidetonePitch(600) == Cc{0x20, 0x00, 0x00, 0x25, 0x08},
          "pitch 600 Hz: 20 00 00 25 08");
    check(ccCwSidetonePitch(100) == Cc{0x20, 0x00, 0x00, 0x0C, 0x08},
          "pitch clamps up to 200 Hz");
    check(ccCwSidetonePitch(6000) == Cc{0x20, 0x00, 0x00, 0x8C, 0x0A},
          "pitch clamps down to 2250 Hz");
    check(ccCwSidetonePitch(700, 1023) == Cc{0x20, 0xFF, 0x03, 0x2B, 0x0C},
          "hang time spans C1 and C2[1:0]");
    check(rtlPitch(ccCwSidetonePitch(1234, 1023)) == 1234,
          "the gateware decodes the pitch from C3 and C4's low nibble, hang time aside");

    check(sidetoneVolumeFor(false, 100) == 0, "sidetone off is volume 0, whatever the gain");
    check(sidetoneVolumeFor(true, 50) == 64, "gain 50 % is volume 64");
    check(sidetoneVolumeFor(true, 100) == 127, "gain 100 % is full scale 127");
    check(sidetoneVolumeFor(true, 0) == 0, "gain 0 % is volume 0");
    check(sidetoneVolumeFor(true, 400) == 127, "gain clamps to 100 %");
}

void codecSelection()
{
    Hl2HardwareOptions hw;
    hw.codec = Hl2HardwareOptions::Codec::None;
    check(!hw.hasGatewareSidetone(), "a bare HL2 has no gateware sidetone");
    hw.codec = Hl2HardwareOptions::Codec::Ak4951;
    check(hw.hasGatewareSidetone(), "the AK4951 board has the gateware sidetone");
    hw.codec = Hl2HardwareOptions::Codec::SquareSdr2;
    check(!hw.hasGatewareSidetone(), "SquareSDR 2 is excluded: its gateware is unverified");
}

void rotation()
{
    {
        MetisClient c;
        MetisClient::Params p;
        p.hasCodec = true;
        p.gatewareSidetone = true;
        p.sidetoneVolume = 64;
        p.sidetonePitchHz = 700;
        MetisClientTestAccess::startWithoutSocket(c, p);
        radioReports(c, 1, false);
        const Seen s = scan(c, 16);
        check(s.volumeBanks > 0 && s.pitchBanks > 0,
              "an AK4951 session carries both sidetone banks in the rotation");
        check(s.volume == ccCwSidetoneVolume(64) && s.pitch == ccCwSidetonePitch(700),
              "with the volume and pitch it was started with");

        c.setGatewareSidetone(true, 0, 700, 0);
        check(MetisClientTestAccess::oneShotQueued(c) == 1,
              "a volume change queues only the volume bank on a running session");
        radioReports(c, 2, false);
        const Seen after = scan(c, 16);
        check(after.volume == ccCwSidetoneVolume(0), "sidetone off reaches the wire as volume 0");
        c.setGatewareSidetone(true, 0, 900, 0);
        check(MetisClientTestAccess::oneShotQueued(c) == 1,
              "a pitch change queues only the pitch bank");
    }
    {
        MetisClient c;
        MetisClient::Params p;
        p.hasCodec = false;   // Codec::None
        MetisClientTestAccess::startWithoutSocket(c, p);
        c.setGatewareSidetone(false, 64, 700, 0);
        check(MetisClientTestAccess::oneShotQueued(c) == 0, "a bare HL2 queues neither bank");
        const Seen s = scan(c, 32);
        check(s.volumeBanks == 0 && s.pitchBanks == 0, "a bare HL2 never writes 0x0f or 0x10");
    }
    {
        MetisClient c;
        MetisClient::Params p;
        p.hasCodec = true;
        p.gatewareSidetone = true;
        p.sidetoneVolume = 33;
        p.sidetonePitchHz = 800;
        p.txRoute = TxRoute::Rf1;   // the 0x09 route bank joins the rotation
        MetisClientTestAccess::startWithoutSocket(c, p);
        radioReports(c, 1, false);
        const Seen s = scan(c, 16);
        check(s.volume == ccCwSidetoneVolume(33) && s.pitch == ccCwSidetonePitch(800),
              "with the route bank in the rotation, both sidetone banks still go out");
    }
    {
        MetisClient c;
        MetisClient::Params p;
        p.hasCodec = true;
        p.gatewareSidetone = true;
        p.sidetoneVolume = 64;
        p.sidetonePitchHz = 700;
        MetisClientTestAccess::startWithoutSocket(c, p);
        c.setGatewareSidetone(true, 10, 900, 0);
        check(MetisClientTestAccess::oneShotQueued(c) == 2,
              "a volume and pitch change queues both banks");
        c.stop();
        check(MetisClientTestAccess::oneShotQueued(c) == 0,
              "stop() drops the queued sidetone banks");
    }
    {
        // Review of #7706: change -> live deselection -> build. The queued
        // sidetone banks must not reach the wire after the codec left AK4951,
        // and a one-shot of another kind must survive the purge.
        MetisClient c;
        MetisClient::Params p;
        p.hasCodec = true;
        p.gatewareSidetone = true;
        p.sidetoneVolume = 64;
        p.sidetonePitchHz = 700;
        MetisClientTestAccess::startWithoutSocket(c, p);
        const Cc other = ccTxFreq(7'030'000);
        MetisClientTestAccess::queueOneShot(c, other);
        c.setGatewareSidetone(true, 10, 900, 0);
        check(MetisClientTestAccess::oneShotQueued(c) == 3,
              "a frequency one-shot, then a volume and a pitch change, are queued");
        c.setGatewareSidetone(false, 10, 900, 0);
        check(MetisClientTestAccess::oneShotQueued(c) == 1,
              "leaving AK4951 drops the queued sidetone banks and keeps the other one-shot");
        bool otherSent = false;
        const Seen s = [&] {
            Seen out;
            for (int i = 0; i < 32; ++i) {
                const Ep2 pkt = c.buildNextControlPacket();
                for (int which = 0; which < 2; ++which) {
                    const std::uint8_t* b = bankOf(pkt, which);
                    const Cc cc{addrOf(b), b[1], b[2], b[3], b[4]};
                    if (cc[0] == kC0CwConfig) ++out.volumeBanks;
                    if (cc[0] == kC0CwHangPitch) ++out.pitchBanks;
                    if (cc == other) otherSent = true;
                }
            }
            return out;
        }();
        check(s.volumeBanks == 0 && s.pitchBanks == 0,
              "after a live move off AK4951 no 0x0f or 0x10 bank is built");
        check(otherSent, "the other one-shot still goes out");
    }
}

// Review of #7706: 0x0f carries the gateware keyer's PTT delay and 0x10 its hang
// time; iambic.v (74.2) ends both countdowns on `delay ==` the target (:187, :248,
// :258, :230), so a target changed under a running countdown can wait for the
// 18-bit wrap. A CHANGED bank (the session's first write included) goes out only
// after an EP6 frame received since the change reports ptt_resp clear; until then
// the rotation repeats the bank last applied, and an unchanged bank repeats freely.
void timingGate()
{
    {
        MetisClient c;
        MetisClient::Params p;
        p.hasCodec = true;
        p.gatewareSidetone = true;
        p.sidetoneVolume = 64;
        p.sidetonePitchHz = 700;
        MetisClientTestAccess::startWithoutSocket(c, p);
        Seen s = scan(c, 32);
        check(s.volumeBanks == 0 && s.pitchBanks == 0,
              "rotation: no first 0x0f/0x10 write before the radio has reported anything");
        radioReports(c, 1, true);
        s = scan(c, 32);
        check(s.volumeBanks == 0 && s.pitchBanks == 0,
              "rotation: no first write while the radio reports its keyer keyed");
        radioReports(c, 2, false);
        s = scan(c, 32);
        check(s.volume == ccCwSidetoneVolume(64) && s.pitch == ccCwSidetonePitch(700),
              "rotation: the first write goes out once a fresh frame reports idle");

        radioReports(c, 3, true);
        s = scan(c, 32);
        check(s.volume == ccCwSidetoneVolume(64) && s.pitch == ccCwSidetonePitch(700),
              "an applied bank keeps repeating while the keyer is keyed");

        c.setGatewareSidetone(true, 10, 700, 0);
        check(!anyBank(c, 32, ccCwSidetoneVolume(10)),
              "immediate: a changed 0x0f waits while the last frame reports keyed");
        check(MetisClientTestAccess::oneShotQueued(c) == 1,
              "immediate: the held change stays queued");
        s = scan(c, 32);
        check(s.volume == ccCwSidetoneVolume(64),
              "rotation: the last applied 0x0f repeats until the safe point");
        radioReports(c, 1, false);   // behind the fence: a stale frame
        check(!anyBank(c, 32, ccCwSidetoneVolume(10)),
              "a stale (reordered) idle frame does not release the change");
        radioReports(c, 4, false);
        check(anyBank(c, 1, ccCwSidetoneVolume(10)),
              "immediate: the first frame built after a fresh idle report carries the change");
        check(MetisClientTestAccess::oneShotQueued(c) == 0, "and the one-shot is spent");
        s = scan(c, 32);
        check(s.volume == ccCwSidetoneVolume(10), "rotation: then repeats the new value");

        // An idle frame from BEFORE the change does not count.
        c.setGatewareSidetone(true, 10, 900, 0);
        check(!anyBank(c, 32, ccCwSidetonePitch(900)),
              "a changed 0x10 waits for a frame received after the change");
        radioReports(c, 5, false);
        check(anyBank(c, 32, ccCwSidetonePitch(900)), "and goes once one arrives idle");

        // A fresh idle report that is too old by the time the frame is built.
        c.setGatewareSidetone(true, 20, 900, 0);
        radioReports(c, 6, false);
        const qint64 late = MetisClientTestAccess::nowMs(c) + 1000;
        s = scanAt(c, 32, late);
        check(s.volume == ccCwSidetoneVolume(10),
              "an idle report older than the freshness bound does not release the change");
        s = scanAt(c, 32, MetisClientTestAccess::nowMs(c));
        check(s.volume == ccCwSidetoneVolume(20), "a current one does");

        // A new session starts unapplied again: the board may hold another
        // program's timing.
        c.stop();
        MetisClientTestAccess::startWithoutSocket(c, p);
        s = scan(c, 32);
        check(s.volumeBanks == 0 && s.pitchBanks == 0,
              "a restarted session's first write waits for the radio again");
    }
    {
        // Moving off AK4951 forgets what was applied; moving back waits again.
        MetisClient c;
        MetisClient::Params p;
        p.hasCodec = true;
        p.gatewareSidetone = true;
        p.sidetoneVolume = 64;
        p.sidetonePitchHz = 700;
        MetisClientTestAccess::startWithoutSocket(c, p);
        radioReports(c, 1, false);
        Seen s = scan(c, 32);
        check(s.volumeBanks > 0, "applied on an idle radio");
        c.setGatewareSidetone(false, 64, 700, 0);
        c.setGatewareSidetone(true, 64, 700, 0);
        radioReports(c, 2, true);
        s = scan(c, 32);
        check(s.volumeBanks == 0 && s.pitchBanks == 0,
              "after the codec came back the first write waits for an idle report");
    }
}

void backendWiring()
{
    using Access = Hl2GatewareSidetoneTestAccess;
    using Field = TransmitControlRequest::Field;
    Hl2Backend b;

    Access::setCodec(b, Hl2HardwareOptions::Codec::Ak4951);
    MetisClient::Params p = Access::clientParams(b);
    check(p.gatewareSidetone && p.sidetoneVolume == 64 && p.sidetonePitchHz == 600,
          "AK4951 declared: the client gets the sidetone at TransmitModel's defaults");

    TransmitControlRequest off;
    off.field = Field::CwSidetone;
    off.value = false;
    check(b.requestTransmitControl(off, TunePowerContext::Deferred) == ReceiveDispatch::LocalOnly,
          "the sidetone switch stays host-owned");
    p = Access::clientParams(b);
    check(p.gatewareSidetone && p.sidetoneVolume == 0, "sidetone off: volume 0");

    TransmitControlRequest on;
    on.field = Field::CwSidetone;
    on.value = true;
    b.requestTransmitControl(on, TunePowerContext::Deferred);
    TransmitControlRequest gain;
    gain.field = Field::CwMonitorGain;
    gain.value = 100;
    check(b.requestTransmitControl(gain, TunePowerContext::Deferred) == ReceiveDispatch::LocalOnly,
          "the monitor gain stays host-owned");
    b.setCwPitch(750);
    p = Access::clientParams(b);
    check(p.sidetoneVolume == 127 && p.sidetonePitchHz == 750,
          "monitor gain and CW pitch follow into the client");

    RestoredRadioState saved;
    saved.cwSidetone = 0;
    saved.monGainCw = 80;
    b.applyRestoredState(saved);
    p = Access::clientParams(b);
    check(p.sidetoneVolume == 0, "a restored sidetone-off reaches the gateware as volume 0");
    saved.cwSidetone = 1;
    b.applyRestoredState(saved);
    p = Access::clientParams(b);
    check(p.sidetoneVolume == sidetoneVolumeFor(true, 80),
          "a restored monitor gain reaches the gateware");

    Access::setCodec(b, Hl2HardwareOptions::Codec::None);
    p = Access::clientParams(b);
    check(!p.gatewareSidetone, "codec removed: the client stops writing the registers");
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("hl2-ak4951-sidetone-test"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "Cannot create isolated settings profile\n");
        return 1;
    }
    QCoreApplication app(argc, argv);
    encoders();
    codecSelection();
    rotation();
    timingGate();
    backendWiring();
    if (g_failures == 0) {
        std::fprintf(stderr, "hl2_ak4951_sidetone_test: all passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
