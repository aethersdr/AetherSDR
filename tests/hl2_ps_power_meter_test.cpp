// HL2 output measurement from the PureSignal feedback: the window meter on
// synthetic tones, every refusal, the dBFS -> dBm conversion, and the
// measure-only state against a real offline TXA channel and the C&C rotation.
// Socket-free, unkeyed on the wire: "keyed" here is the meter's input only.

#include "core/backends/hl2/Hl2DbReference.h"
#include "core/backends/hl2/Hl2PsPowerMeter.h"
#include "core/backends/hl2/Hl2PureSignal.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "core/backends/hl2/MetisClient.h"
#include "core/backends/hl2/MetisProtocol.h"

#include <QCoreApplication>

#include <cmath>
#include <complex>
#include <cstdio>
#include <map>
#include <numbers>
#include <vector>

namespace AetherSDR::hl2 {
struct MetisClientTestAccess {
    static void setBoardMaxRx(MetisClient& c, int n) { c.m_params.boardMaxRx = n; }
    static Cc txFreq(const MetisClient& c) { return c.m_ccTxFreq; }
    static Cc txDrive(const MetisClient& c) { return c.txDriveBank(); }
    static int driveLevel(const MetisClient& c) { return c.m_txDriveLevel; }
};
struct Hl2PureSignalTestAccess {
    static Hl2PsController::Mode mode(const Hl2PureSignal& ps) { return ps.m_ctl.mode(); }
    static void tick(Hl2PureSignal& ps) { ps.onTick(); }
};
}  // namespace AetherSDR::hl2

using namespace AetherSDR;
using namespace AetherSDR::hl2;

namespace {

int g_failures = 0;
void check(bool ok, const char* what)
{
    std::fprintf(stderr, "[%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok) { ++g_failures; }
}
bool near(double a, double b, double tol) { return std::fabs(a - b) <= tol; }

constexpr int kRate = 48000;

// Sum of equal tones of amplitude `a` at `hz`, all in phase at n = 0.
std::vector<std::complex<float>> tones(std::size_t n, double a, std::vector<double> hz,
                                       std::size_t start = 0)
{
    std::vector<std::complex<float>> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        std::complex<double> v{};
        for (double f : hz) {
            const double ph = 2.0 * std::numbers::pi * f * double(start + i) / kRate;
            v += std::polar(a, ph);
        }
        out[i] = std::complex<float>(v);
    }
    return out;
}

std::vector<Hl2PsPowerWindow> run(Hl2PsPowerMeter& m, const std::vector<std::complex<float>>& x,
                                  std::size_t block, bool keyed = true, int att = 20,
                                  Hl2PsFeedContext ctx = {})
{
    std::vector<Hl2PsPowerWindow> out;
    for (std::size_t i = 0; i < x.size(); i += block) {
        const std::size_t n = std::min(block, x.size() - i);
        if (const auto w = m.add(x.data() + i, n, keyed, att, ctx)) { out.push_back(*w); }
    }
    return out;
}

void windowLength()
{
    Hl2PsPowerMeter m;
    m.setSampleRateHz(48000);
    check(m.windowSamples() == 4800, "48 kHz: a window is 4800 samples, 100 ms");
    m.setSampleRateHz(192000);
    check(m.windowSamples() == 19200, "192 kHz: 19200 samples, still 100 ms");
}

void toneAndTwoTone()
{
    Hl2PsPowerMeter m;
    m.setSampleRateHz(kRate);
    const auto one = run(m, tones(4800 * 3, 0.1, {1000.0}), 512);
    check(one.size() == 3, "three windows from 300 ms of samples");
    check(!one.empty() && one[0].valid() && near(one[0].avgDbfs, -20.0, 0.01)
              && near(one[0].peakDbfs, -20.0, 0.01),
          "a 0.1 FS tone reads -20 dBFS average and peak");
    check(!one.empty() && one[0].samples == 4800 && one[0].attDb == 20,
          "the window carries its sample count and attenuation");

    m.reset();
    // 1000 and 1600 Hz: a 600 Hz beat, 80 samples, so 4800 holds whole beats.
    const auto two = run(m, tones(4800 * 2, 0.05, {1000.0, 1600.0}), 333);
    check(two.size() == 2 && two[0].valid(), "two-tone windows are valid");
    const double crest = two.empty() ? 0.0 : two[0].peakDbfs - two[0].avgDbfs;
    std::fprintf(stderr, "       two-tone PEP - average = %.4f dB\n", crest);
    check(near(crest, 10.0 * std::log10(2.0), 0.01), "two-tone PEP - average is 3.01 dB");
    check(!two.empty() && near(two[0].avgDbfs, 20.0 * std::log10(0.05) + 3.0103, 0.01),
          "two-tone average is the sum of the two tones' power");

    m.reset();
    auto burst = tones(4800, 0.01, {1000.0});
    burst[2400] = std::complex<float>(0.5f, 0.0f);
    const auto b = run(m, burst, 4800);
    check(b.size() == 1 && near(b[0].peakDbfs, 20.0 * std::log10(0.5), 0.01),
          "peak is the window's largest sample, not its last");
}

void refusals()
{
    const auto x = tones(4800, 0.1, {1000.0});
    {
        Hl2PsPowerMeter m;
        m.setSampleRateHz(kRate);
        std::vector<Hl2PsPowerWindow> w;
        for (std::size_t i = 0; i < x.size(); i += 480) {
            const Hl2PsFeedContext ctx{i < 2400 ? 7u : 8u, false};
            if (const auto r = m.add(x.data() + i, 480, true, 20, ctx)) { w.push_back(*r); }
        }
        check(w.size() == 1 && w[0].refusal == Hl2PsPowerRefusal::AdcOverload,
              "an overload report inside the window refuses it");
        const auto next = run(m, x, 480, true, 20, {8u, false});
        check(next.size() == 1 && next[0].valid(), "the next clean window reads again");
    }
    {
        Hl2PsPowerMeter m;
        m.setSampleRateHz(kRate);
        std::vector<Hl2PsPowerWindow> w;
        for (std::size_t i = 0; i < x.size(); i += 480) {
            if (const auto r = m.add(x.data() + i, 480, true, i < 2400 ? 20 : 21, {})) {
                w.push_back(*r);
            }
        }
        check(w.size() == 1 && w[0].refusal == Hl2PsPowerRefusal::AttenuationChanged,
              "an attenuation change inside the window refuses it");
        const auto after = run(m, x, 480, true, 21);
        check(after.size() == 1 && after[0].refusal == Hl2PsPowerRefusal::AttenuationChanged,
              "the first window after an attenuation change is refused too");
        const auto settled = run(m, x, 480, true, 21);
        check(settled.size() == 1 && settled[0].valid(), "the window after that reads again");
    }
    {
        // 720-sample blocks: the block at 4320 finishes window 1 and starts
        // window 2, both at the new attenuation.
        Hl2PsPowerMeter m;
        m.setSampleRateHz(kRate);
        const auto y = tones(4800 * 4, 0.1, {1000.0});
        std::vector<Hl2PsPowerWindow> w;
        for (std::size_t i = 0; i + 720 <= y.size(); i += 720) {
            if (const auto r = m.add(y.data() + i, 720, true, i >= 4320 ? 21 : 20, {})) {
                w.push_back(*r);
            }
        }
        check(w.size() >= 3 && !w[0].valid() && w[1].refusal == Hl2PsPowerRefusal::AttenuationChanged
                  && w[2].valid(),
              "a window started by the block that changed the attenuation is refused");
    }
    {
        Hl2PsPowerMeter m;
        m.setSampleRateHz(kRate);
        check(run(m, x, 480, true, 20).size() == 1, "premise: a window at 20");
        m.reset();
        const auto w = run(m, x, 480, true, 25);
        check(w.size() == 1 && w[0].refusal == Hl2PsPowerRefusal::AttenuationChanged,
              "after a reset, the first window at a new attenuation is refused");
    }
    {
        Hl2PsPowerMeter m;
        m.setSampleRateHz(kRate);
        const auto w = run(m, x, 480, true, 20, {0u, true});
        check(w.size() == 1 && w[0].refusal == Hl2PsPowerRefusal::GatewareKeying,
              "the radio's own keying (cw_on | ext_ptt) refuses the window");
    }
    {
        Hl2PsPowerMeter m;
        m.setSampleRateHz(kRate);
        const auto w = run(m, tones(4800, 1e-5, {1000.0}), 480);
        check(w.size() == 1 && w[0].refusal == Hl2PsPowerRefusal::BelowFloor,
              "-100 dBFS is under the floor: refused");
        const auto ok = run(m, tones(4800, 1e-3, {1000.0}), 480);
        check(ok.size() == 1 && ok[0].valid(), "-60 dBFS is above the floor: read");
    }
    {
        Hl2PsPowerMeter m;
        m.setSampleRateHz(kRate);
        std::vector<Hl2PsPowerWindow> w;
        for (std::size_t i = 0; i < x.size(); i += 480) {
            if (const auto r = m.add(x.data() + i, 480, i < 2400, 20, {})) { w.push_back(*r); }
        }
        check(w.size() == 1 && w[0].refusal == Hl2PsPowerRefusal::NotKeyed,
              "unkeying inside a window refuses it");
        const auto idle = run(m, x, 480, false);
        check(idle.empty(), "unkeyed with nothing collected: no window at all");
    }
}

void conversion()
{
    Hl2DbReference ref;
    const Hl2PsSamplerPath path{20.7, 55.0};
    // -20 dBFS + 3 dBm full scale - (19 - 31) dB LNA + 20.7 + 55.
    check(near(hl2PsOutputDbm(-20.0, 31, ref, path), 70.7, 1e-9),
          "att 31: LNA -12 dB, -20 dBFS -> 70.7 dBm at the amplifier");
    check(near(hl2PsOutputDbm(-20.0, 0, ref, path), 39.7, 1e-9),
          "att 0: LNA +19 dB, 31 dB lower for the same dBFS");
    check(near(hl2PsOutputDbm(-20.0, -28, ref, path) - hl2PsOutputDbm(-20.0, 31, ref, path),
               -59.0, 1e-9), "the attenuation span is 59 dB, one dB per step");
    ref.setFullScaleDbm(1.5);
    check(near(hl2PsOutputDbm(-20.0, 31, ref, path), 69.2, 1e-9),
          "a measured full scale replaces the derived +3 dBm");
    check(near(hl2PsOutputDbm(-20.0, 31, Hl2DbReference{}, Hl2PsSamplerPath{}), 50.0, 1e-9),
          "defaults: 0 dB port loss, 55 dB coupling");
    // 100 W PEP through 55 dB, unpadded, at the default attenuation.
    const double dbfs = 50.0 - 55.0 - 3.0 + Hl2PsGain::lnaGainDbForAtt(31);
    check(near(dbfs, -20.0, 1e-9) && dbfs > Hl2PsPowerMeter::kFloorDbfs && dbfs < -6.0,
          "default attenuation: 100 W unpadded reads -20 dBFS, clear of floor and overload");
}

void cwPremise()
{
    // Host CW does not set cw_on: the gateware's CWX input stays disabled, so
    // only the radio's own key jack can force -12 dB, and that window is refused.
    check((ccCwSidetoneVolume(64)[1] & 0x01) == 0, "AetherSDR leaves CWX (cw_on from host) off");
}

void measureOnlyAppliesNoCorrection(bool measureOnly)
{
    Hl2TxDsp tx;
    check(tx.configure(Hl2TxDsp::Config{}), "offline TXA channel opens");
    WdspChannel* ch = tx.pureSignalChannel();
    if (!ch) { return; }
    Hl2PureSignal ps(&tx);
    std::vector<int> gains;
    ps.setTxGainSink([&gains](int db) { gains.push_back(db); });
    int valid = 0;
    double lastCrest = 0.0;
    QObject::connect(&ps, &Hl2PureSignal::feedbackWindow, &ps, [&](const Hl2PsPowerWindow& w) {
        if (w.valid()) {
            ++valid;
            lastCrest = w.peakDbfs - w.avgDbfs;
        }
    });
    bool statusMeasureOnly = false;
    bool statusCalibrating = true;
    int statusAtt = 0;
    QObject::connect(&ps, &Hl2PureSignal::statusChanged, &ps, [&](const Hl2PureSignalStatus& s) {
        statusMeasureOnly = s.measureOnly;
        statusCalibrating = s.calibrating;
        statusAtt = s.attenuationDb;
    });
    ps.setAvailability(true, {});
    ps.setAutoCalibrate(true);  // the operator's saved preference: Auto
    if (measureOnly) { ps.setMeasureOnly(true, 20); }
    ps.setEnabled(true);
    ps.calibrateOnce();
    ps.setAutoCalibrate(true);
    ps.setKeyed(true);
    int maxState = 0;
    WdspChannel::PureSignalInfo info;
    // Two seconds of a two-tone, feedback = 0.6 x reference, ticked every 100 ms.
    for (std::size_t start = 0; start < std::size_t(kRate) * 2; start += 4800) {
        const auto ref = tones(4800, 0.1, {1000.0, 1600.0}, start);
        std::vector<std::complex<float>> fb(ref.size());
        for (std::size_t i = 0; i < ref.size(); ++i) { fb[i] = 0.6f * ref[i]; }
        for (std::size_t i = 0; i < ref.size(); i += 480) {
            const std::vector<std::complex<float>> r(ref.begin() + i, ref.begin() + i + 480);
            const std::vector<std::complex<float>> f(fb.begin() + i, fb.begin() + i + 480);
            ps.feed(r, f);
        }
        Hl2PureSignalTestAccess::tick(ps);
        ch->pureSignalInfo(&info);
        maxState = std::max(maxState, info.state);
    }
    if (measureOnly) {
        check(Hl2PureSignalTestAccess::mode(ps) == Hl2PsController::Mode::Off,
              "measure-only: Auto, Single and the saved Auto leave the controller Off");
        check(info.state == Hl2PsController::LReset && maxState == Hl2PsController::LReset,
              "measure-only: real calcc never leaves LRESET");
        check(!info.correcting && info.calibrationCount == 0,
              "measure-only: no fit, no correction installed");
        check(!gains.empty() && gains.back() == Hl2PsGain::lnaGainDbForAtt(20)
                  && statusAtt == 20, "measure-only: the fixed attenuation is applied");
        check(statusMeasureOnly && !statusCalibrating, "status reports measure-only, not calibrating");
        check(valid >= 15 && near(lastCrest, 3.0103, 0.05),
              "measure-only: the meter reads the feedback two-tone (PEP - average 3.01 dB)");
        ps.setMeasureOnly(false, 20);
        check(Hl2PureSignalTestAccess::mode(ps) == Hl2PsController::Mode::Auto,
              "leaving measure-only restores the operator's Auto");
    } else {
        check(maxState > Hl2PsController::LReset,
              "positive control: with PureSignal correcting, calcc leaves LRESET");
    }
    ps.setEnabled(false);
}

std::map<int, Cc> rotation(MetisClient& c)
{
    std::map<int, Cc> banks;
    for (int i = 0; i < 64; ++i) {
        const auto pkt = c.buildNextControlPacket(1000 + i);
        Cc a{pkt[11], pkt[12], pkt[13], pkt[14], pkt[15]};
        Cc b{pkt[523], pkt[524], pkt[525], pkt[526], pkt[527]};
        banks[a[0] & 0xFE] = a;
        banks[b[0] & 0xFE] = b;
    }
    return banks;
}

void wireChangesOnlyReceiveSide()
{
    MetisClient c;
    MetisClientTestAccess::setBoardMaxRx(c, 4);
    c.setTxFrequencyHz(7100000);
    c.enableTransmit(true);  // a flag in the object: the client is never started
    c.setTxDriveLevel(128);
    const Cc txFreq = MetisClientTestAccess::txFreq(c);
    const Cc drive = MetisClientTestAccess::txDrive(c);
    const int level = MetisClientTestAccess::driveLevel(c);
    check(level == 128, "premise: the drive level was set, so a change to it can be seen");
    const auto before = rotation(c);
    // What measure-only sends: the PS wire, then the fixed attenuation's gain.
    c.setPureSignal(true, 1);
    c.setPureSignalTxGainDb(Hl2PsGain::lnaGainDbForAtt(20));
    const auto after = rotation(c);
    check(MetisClientTestAccess::txFreq(c) == txFreq && MetisClientTestAccess::txDrive(c) == drive
              && MetisClientTestAccess::driveLevel(c) == level,
          "TX frequency, drive bank and drive level are unchanged");
    std::vector<int> rxFreqAddrs;
    for (int i = 0; i < 4; ++i) { rxFreqAddrs.push_back(ccRxFreq(i, 0)[0] & 0xFE); }
    bool onlyReceive = true;
    for (const auto& [addr, bank] : after) {
        const auto it = before.find(addr);
        if (it != before.end() && it->second == bank) { continue; }
        const bool rxFreq = std::find(rxFreqAddrs.begin(), rxFreqAddrs.end(), addr)
            != rxFreqAddrs.end();
        bool allowed = rxFreq || addr == kC0AdcGain;
        if (addr == kC0AdcAssignOrTxGain && it != before.end()) {
            // Register 0x0e: the gateware decodes only bits 8-15 (C3), the TX gain.
            Cc x = bank;
            Cc y = it->second;
            x[3] = 0;
            y[3] = 0;
            allowed = x == y;
        }
        if (addr == kC0Config && it != before.end()) {
            // C4[6:3] is the receiver count; nothing else in the bank may move.
            Cc x = bank;
            Cc y = it->second;
            x[4] &= 0x87;
            y[4] &= 0x87;
            allowed = x == y;
        }
        if (!allowed) {
            std::fprintf(stderr, "       changed bank 0x%02x\n", addr);
            onlyReceive = false;
        }
    }
    check(onlyReceive, "PS wire on: only receive-side banks change (count, DDC NCOs, RX gain)");
    check(after.count(kC0AdcGain) && (after.at(kC0AdcGain)[2] & kGainPureSignal) != 0,
          "the PS bit is on in 0x0a");
    check(before.count(kC0Config) && after.count(kC0Config)
              && ((before.at(kC0Config)[4] >> 3) & 0x0F) + 1 == 1
              && ((after.at(kC0Config)[4] >> 3) & 0x0F) + 1 == 4,
          "premise: the rotation was read, and the receiver count went 1 -> 4");
}

void statusField()
{
    Hl2PureSignalStatus s;
    s.measureOnly = true;
    check(pureSignalStatusFields(s).value(QStringLiteral("measureOnly")).toBool(),
          "measureOnly reaches the extension map");
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    windowLength();
    toneAndTwoTone();
    refusals();
    conversion();
    cwPremise();
    measureOnlyAppliesNoCorrection(true);
    measureOnlyAppliesNoCorrection(false);
    wireChangesOnlyReceiveSide();
    statusField();
    if (g_failures == 0) { std::puts("hl2_ps_power_meter_test: all checks passed"); }
    return g_failures == 0 ? 0 : 1;
}
