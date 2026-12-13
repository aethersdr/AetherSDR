// The AK4951 companion board's gateware keyer register, 0x0b
// (aethersdr/AetherSDR#7651). A paddle on the radio's key jack is timed by this
// keyer, so it must run at the operator's CW sidebar settings. Socket-free: the
// encoder is pure, MetisClient's packet builder is driven through the
// MetisClientTestAccess friend seam, and the backend's wiring is read back from
// its MetisClient on the I/O thread.
//
// Register layout read from HL2 gateware 74.2 cw_openhpsdr.v lines 29-34
// (cmd_data = {C1, C2, C3, C4}, dsopenhpsdr1.v lines 299-318). No radio is
// involved and nothing is keyed.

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
#include <utility>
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

// The gateware's own decode, cw_openhpsdr.v lines 30-34.
struct RtlKeyer {
    bool reverse;
    int speed;
    int mode;
    int weight;
    bool spacing;
};
RtlKeyer rtlDecode(const Cc& cc)
{
    const std::uint32_t d = dataOf(cc);
    return {((d >> 22) & 0x1) != 0, static_cast<int>((d >> 8) & 0x3F),
            static_cast<int>((d >> 14) & 0x3), static_cast<int>(d & 0x7F),
            ((d >> 7) & 0x1) != 0};
}

CwKeyerSettings keyer(int wpm, bool iambic, int mode, bool swap)
{
    CwKeyerSettings k;
    k.speedWpm = wpm;
    k.iambic = iambic;
    k.iambicMode = mode;
    k.swapPaddles = swap;
    return k;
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

// One EP6 datagram whose two frames both report ptt_resp (C0 bit 0) as given:
// the radio's own keying (control.v:456, :472-475), on the AK4951 build including
// the gateware keyer's PTT.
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
// A started session whose radio has reported its keyer idle, so the gated
// AK4951 banks (0x0f/0x10, #7706) have had their safe point.
void startIdle(MetisClient& c, const MetisClient::Params& p)
{
    MetisClientTestAccess::startWithoutSocket(c, p);
    radioReports(c, 1, false);
}

// How many keyer and sidetone banks a run of frames carries, and the last keyer bank.
struct Seen {
    int keyerBanks = 0;
    int volumeBanks = 0;
    int pitchBanks = 0;
    Cc keyer{};
};
Seen scan(MetisClient& c, int frames)
{
    Seen s;
    for (int i = 0; i < frames; ++i) {
        const Ep2 pkt = c.buildNextControlPacket();
        for (int which = 0; which < 2; ++which) {
            const std::uint8_t* b = bankOf(pkt, which);
            const Cc cc{addrOf(b), b[1], b[2], b[3], b[4]};
            if (cc[0] == kC0CwKeyer) { ++s.keyerBanks; s.keyer = cc; }
            if (cc[0] == kC0CwConfig) { ++s.volumeBanks; }
            if (cc[0] == kC0CwHangPitch) { ++s.pitchBanks; }
        }
    }
    return s;
}

// The 0x0b banks of a run of frames built at `nowMs`.
Seen scanAt(MetisClient& c, int frames, qint64 nowMs)
{
    Seen s;
    for (int i = 0; i < frames; ++i) {
        const Ep2 pkt = c.buildNextControlPacket(nowMs);
        for (int which = 0; which < 2; ++which) {
            const std::uint8_t* b = bankOf(pkt, which);
            const Cc cc{addrOf(b), b[1], b[2], b[3], b[4]};
            if (cc[0] == kC0CwKeyer) { ++s.keyerBanks; s.keyer = cc; }
        }
    }
    return s;
}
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

void encoder()
{
    check(kC0CwKeyer == (0x0b << 1), "C0 byte is address 0x0b shifted past MOX");

    check(ccCwKeyer(CwKeyerSettings{}) == Cc{0x16, 0x00, 0x00, 0x54, 0x32},
          "defaults (20 WPM, iambic A, no swap, weight 50): 16 00 00 54 32");
    check(ccCwKeyer(keyer(35, true, 1, true)) == Cc{0x16, 0x00, 0x40, 0xA3, 0x32},
          "35 WPM, iambic B, swapped: swap in C2 bit 6, mode 10 in C3[7:6]");
    check(ccCwKeyer(keyer(25, false, 1, false)) == Cc{0x16, 0x00, 0x00, 0x19, 0x32},
          "iambic off is mode 00 (straight key or bug), whatever A/B says");

    const RtlKeyer d = rtlDecode(ccCwKeyer(keyer(42, true, 1, true)));
    check(d.reverse && d.speed == 42 && d.mode == 2 && d.weight == 50 && !d.spacing,
          "the gateware decodes swap, speed, mode B and weight; letter spacing off");
    check(rtlDecode(ccCwKeyer(keyer(18, true, 0, false))).mode == 1, "mode A decodes as 01");

    check(rtlDecode(ccCwKeyer(keyer(100, true, 0, false))).speed == kKeyerMaxWpm,
          "speed clamps down to 60 WPM, the RTL's declared top");
    check(rtlDecode(ccCwKeyer(keyer(0, true, 0, false))).speed == kKeyerMinWpm,
          "speed clamps up to 1 WPM: 0 would divide the dot length by zero");
    check(rtlDecode(ccCwKeyer(keyer(20, true, 7, false))).mode == 2,
          "an out-of-range iambic mode clamps to B, never to the reserved 11");
    check(rtlDecode(ccCwKeyer(CwKeyerSettings{}, 90)).weight == kKeyerMaxWeight,
          "weight clamps down to 66, what the dash counter is sized for");
    check(rtlDecode(ccCwKeyer(CwKeyerSettings{}, 5)).weight == kKeyerMinWeight,
          "weight clamps up to 33");
    check(ccCwKeyer(keyer(60, true, 1, true))[1] == 0x00,
          "C1 is not the keyer's: it stays zero");
}

void codecSelection()
{
    Hl2HardwareOptions hw;
    hw.codec = Hl2HardwareOptions::Codec::None;
    check(!hw.hasGatewareKeyer(), "a bare HL2 does not get 0x0b");
    hw.codec = Hl2HardwareOptions::Codec::Ak4951;
    check(hw.hasGatewareKeyer(), "the AK4951 board gets 0x0b");
    hw.codec = Hl2HardwareOptions::Codec::SquareSdr2;
    check(!hw.hasGatewareKeyer(), "SquareSDR 2 is excluded: its gateware is unverified");
}

MetisClient::Params ak4951Params(const CwKeyerSettings& k)
{
    MetisClient::Params p;
    p.hasCodec = true;
    p.gatewareSidetone = true;
    p.sidetoneVolume = 64;
    p.sidetonePitchHz = 700;
    p.gatewareKeyer = true;
    p.keyer = k;
    return p;
}

void rotation()
{
    {
        MetisClient c;
        startIdle(c, ak4951Params(keyer(28, true, 1, false)));
        const Seen s = scan(c, 20);
        check(s.keyerBanks > 0, "an AK4951 session carries the keyer bank in the rotation");
        check(s.keyer == ccCwKeyer(keyer(28, true, 1, false)),
              "with the keyer settings it was started with");
        check(s.volumeBanks > 0 && s.pitchBanks > 0,
              "the two sidetone banks still go out beside it");

        c.setGatewareKeyer(true, keyer(28, true, 1, false));
        check(MetisClientTestAccess::oneShotQueued(c) == 0,
              "the same settings again queue nothing");
        c.setGatewareKeyer(true, keyer(30, true, 1, false));
        check(MetisClientTestAccess::oneShotQueued(c) == 1,
              "a speed change queues the keyer bank once on a running session");
        radioReports(c, 2, false);
        const Seen after = scan(c, 20);
        check(after.keyer == ccCwKeyer(keyer(30, true, 1, false)),
              "and the rotation carries the new speed");
        c.setGatewareKeyer(true, keyer(30, true, 1, true));
        c.stop();
        check(MetisClientTestAccess::oneShotQueued(c) == 0, "stop() drops a queued keyer bank");
    }
    {
        MetisClient c;
        MetisClient::Params p = ak4951Params(CwKeyerSettings{});
        p.txRoute = TxRoute::Rf1;   // the 0x09 route bank joins the rotation
        startIdle(c, p);
        const Seen s = scan(c, 20);
        check(s.keyerBanks > 0 && s.volumeBanks > 0 && s.pitchBanks > 0,
              "with the route bank in the rotation, the keyer and sidetone banks still go out");
    }
    {
        MetisClient c;
        MetisClient::Params p;
        p.hasCodec = false;   // Codec::None
        MetisClientTestAccess::startWithoutSocket(c, p);
        c.setGatewareKeyer(false, keyer(35, true, 1, true));
        check(MetisClientTestAccess::oneShotQueued(c) == 0, "a bare HL2 queues no keyer bank");
        const Seen s = scan(c, 40);
        check(s.keyerBanks == 0, "a bare HL2 never writes 0x0b");
    }
    {
        // Review of #7743: change -> live deselection -> build. A queued 0x0b
        // must not reach the wire after the codec left AK4951; another kind of
        // one-shot survives the purge.
        MetisClient c;
        MetisClientTestAccess::startWithoutSocket(c, ak4951Params(keyer(28, true, 1, false)));
        const Cc other = ccTxFreq(7'030'000);
        MetisClientTestAccess::queueOneShot(c, other);
        c.setGatewareKeyer(true, keyer(30, true, 1, false));
        check(MetisClientTestAccess::oneShotQueued(c) == 2,
              "a frequency one-shot and a keyer change are queued");
        c.setGatewareKeyer(false, keyer(30, true, 1, false));
        check(MetisClientTestAccess::oneShotQueued(c) == 1,
              "leaving AK4951 drops the queued keyer bank and keeps the other one-shot");
        int keyerBanks = 0;
        bool otherSent = false;
        for (int i = 0; i < 40; ++i) {
            const Ep2 pkt = c.buildNextControlPacket();
            for (int which = 0; which < 2; ++which) {
                const std::uint8_t* b = bankOf(pkt, which);
                const Cc cc{addrOf(b), b[1], b[2], b[3], b[4]};
                keyerBanks += cc[0] == kC0CwKeyer ? 1 : 0;
                otherSent = otherSent || cc == other;
            }
        }
        check(keyerBanks == 0, "after a live move off AK4951 no 0x0b bank is built");
        check(otherSent, "the other one-shot still goes out");
    }
}

// Review of #7743: every 0x0b write makes the 74.2 divider rewrite dot_delay
// and dash_delay (cw_openhpsdr.v:53-72), and SENDDOT/SENDDASH end on `delay ==`
// (iambic.v:284, :305): a faster speed landing mid-element holds key-down until
// the 18-bit counter wraps (20 -> 30 WPM at tick 6400: 5.448 s). A CHANGED 0x0b,
// the session's first included, waits for a fresh idle report, as 0x0f/0x10 do.
void keyerTimingGate()
{
    MetisClient c;
    MetisClientTestAccess::startWithoutSocket(c, ak4951Params(keyer(20, true, 1, false)));
    Seen s = scan(c, 40);
    check(s.keyerBanks == 0, "rotation: no first 0x0b before the radio has reported anything");
    radioReports(c, 1, true);
    s = scan(c, 40);
    check(s.keyerBanks == 0, "rotation: no first 0x0b while the radio reports keyed");
    radioReports(c, 2, false);
    s = scan(c, 40);
    check(s.keyer == ccCwKeyer(keyer(20, true, 1, false)),
          "rotation: the first 0x0b goes out after a fresh idle report");

    radioReports(c, 3, true);
    s = scan(c, 40);
    check(s.keyerBanks > 0 && s.keyer == ccCwKeyer(keyer(20, true, 1, false)),
          "the applied 0x0b keeps repeating while the radio is keyed");
    c.setGatewareKeyer(true, keyer(30, true, 1, false));
    check(!anyBank(c, 40, ccCwKeyer(keyer(30, true, 1, false))),
          "a changed speed is not sent while the last report is keyed (both paths)");
    check(MetisClientTestAccess::oneShotQueued(c) == 1, "immediate: the change stays queued");
    s = scan(c, 40);
    check(s.keyer == ccCwKeyer(keyer(20, true, 1, false)),
          "rotation: the last applied speed repeats until the safe point");
    radioReports(c, 2, false);   // behind the fence
    check(!anyBank(c, 40, ccCwKeyer(keyer(30, true, 1, false))),
          "a stale idle frame does not release the speed change");
    radioReports(c, 4, false);
    check(anyBank(c, 1, ccCwKeyer(keyer(30, true, 1, false))),
          "immediate: the next frame after a fresh idle report carries the new speed");
    check(MetisClientTestAccess::oneShotQueued(c) == 0, "and the one-shot is spent");

    c.setGatewareKeyer(true, keyer(35, true, 1, false));
    radioReports(c, 5, false);
    s = scanAt(c, 40, MetisClientTestAccess::nowMs(c) + 1000);
    check(s.keyer == ccCwKeyer(keyer(30, true, 1, false)),
          "an idle report older than the freshness bound does not release it");
    s = scanAt(c, 40, MetisClientTestAccess::nowMs(c));
    check(s.keyer == ccCwKeyer(keyer(35, true, 1, false)), "a current one does");

    // An idle report from BEFORE the change does not count.
    radioReports(c, 6, false);
    c.setGatewareKeyer(true, keyer(40, true, 1, false));
    check(!anyBank(c, 40, ccCwKeyer(keyer(40, true, 1, false))),
          "a changed 0x0b waits for a report received after the change");
    radioReports(c, 7, false);
    check(anyBank(c, 40, ccCwKeyer(keyer(40, true, 1, false))), "and goes once one arrives idle");
}

void backendWiring()
{
    using Access = Hl2GatewareSidetoneTestAccess;
    using Field = TransmitControlRequest::Field;
    Hl2Backend b;

    Access::setCodec(b, Hl2HardwareOptions::Codec::Ak4951);
    MetisClient::Params p = Access::clientParams(b);
    check(p.gatewareKeyer && p.keyer == CwKeyerSettings{},
          "AK4951 declared: the client gets the keyer at TransmitModel's defaults");

    const auto request = [&b](Field field, TransmitControlRequest::Value value) {
        TransmitControlRequest r;
        r.field = field;
        r.value = std::move(value);
        return b.requestTransmitControl(r, TunePowerContext::Deferred);
    };
    check(request(Field::CwSpeed, 33) == ReceiveDispatch::LocalOnly,
          "the CW speed stays host-owned");
    check(request(Field::CwIambicMode, 1) == ReceiveDispatch::LocalOnly,
          "the iambic mode stays host-owned");
    check(request(Field::CwSwap, true) == ReceiveDispatch::LocalOnly,
          "the paddle swap stays host-owned");
    p = Access::clientParams(b);
    check(p.keyer == keyer(33, true, 1, true),
          "speed, iambic mode and paddle swap follow into the client");
    check(request(Field::CwIambic, false) == ReceiveDispatch::LocalOnly,
          "the iambic switch stays host-owned");
    p = Access::clientParams(b);
    check(!p.keyer.iambic, "iambic off follows into the client");

    RestoredRadioState saved;
    saved.cwSpeed = 27;
    saved.cwIambic = 1;
    saved.cwIambicMode = 1;
    saved.cwSwapPaddles = 0;
    b.applyRestoredState(saved);
    p = Access::clientParams(b);
    check(p.keyer == keyer(27, true, 1, false), "the restored keyer settings reach the gateware");
    b.applyRestoredState(RestoredRadioState{});
    p = Access::clientParams(b);
    check(p.keyer == CwKeyerSettings{},
          "a radio with nothing stored gets TransmitModel's defaults, not the last radio's");

    Access::setCodec(b, Hl2HardwareOptions::Codec::None);
    p = Access::clientParams(b);
    check(!p.gatewareKeyer, "codec removed: the client stops writing 0x0b");
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("hl2-ak4951-keyer-test"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "Cannot create isolated settings profile\n");
        return 1;
    }
    QCoreApplication app(argc, argv);
    encoder();
    codecSelection();
    rotation();
    keyerTimingGate();
    backendWiring();
    if (g_failures == 0) {
        std::fprintf(stderr, "hl2_ak4951_keyer_test: all passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
