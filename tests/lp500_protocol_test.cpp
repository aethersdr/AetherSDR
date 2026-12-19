#include "core/Lp500Protocol.h"

#include <QByteArray>

#include <cmath>
#include <cstdio>

using namespace AetherSDR::Lp500;

namespace {

int g_failed = 0;

void check(const char* name, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok) {
        ++g_failed;
    }
}

bool near(double a, double b)
{
    return std::fabs(a - b) < 1e-9;
}

// Input reports read off an LP-700 with hidapi on Linux (issue #5488): idle on
// Auto, a carrier at about 8 W peak, then channels 2, 3 and 4 with their own
// ranges.
const char kIdleAuto10[] =
    "0000000001010b000000010a01050700010b0100020000000000002c010e001400000000006400003d500303030000000000000000000000000000000000008f";
const char kIdleAuto5[] =
    "0000000001010b000000010a01050700010b0100020000000000002c010e000a00000000006400003d500303030000000000000000000000000000000000008f";
const char kCarrier[] =
    "0028000001010b000000010a01050700010b01000200000028001868ab10001400000000007600003d500303030000000000000000000000000000000000008f";
const char kKeyUp[] =
    "0028000001010b000000010a01050700010b010002000000050018681510001400000000007500003d500303030000000000000000000000000000000000008f";
const char kChannel2Range5W[] =
    "00000000020200010000010a01050700010b010002000000000000010110000a00000000006400003d500303030000000000000000000000000000000000008f";
const char kChannel3Auto[] =
    "0000000003030b010000010a01050700010b010002000000000000010110000a00000000006400003d500303030000000000000000000000000000000000008f";
const char kChannel4Range500W[] =
    "00000000040406010000010a01050700010b01000200000000000001011003e800000000006400003d500303030000000000000000000000000000000000008f";

// From an LP-700 on Windows (issue #5488, second session): channel 4 on the
// 100 W range, a tune carrier into the 144 MHz coupler, with the display mode
// stepped Average -> Tune -> Peak Hold on the front panel.
const char kAverageKeyDown[] =
    "001e0000040404010100010a0105070001000100020000001e0000010d0600c801000000006a00003d5803030300000000000000000000000000000000000000";
const char kTuneSettled[] =
    "001e0000040404010200010a0105070001000100020000001b001b0c0c0600c802000000006a00003d5803030300000000000000000000000000000000000000";
const char kPeakHoldCarrier[] =
    "001a0000040404010000010a0105070001000100020000001a001a0b0b0600c800000000006a00003d5803030300000000000000000000000000000000000000";

// Third session: a KPA500 on 10 m at 250 W, meter on Auto (500 W scale), Peak Hold.
const char kHighPowerCarrier[] =
    "058d000000010b000000010a01050700010001000200000558054c74741003e800000000007500003d5803030300000000000000000000000000000000000000";
// A frame that echoes the poll command back; seen once between real reports.
const char kCommandEcho[] =
    "30000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000";

QByteArray hex(const char* text)
{
    return QByteArray::fromHex(QByteArray(text));
}

void testCapturedReports()
{
    const auto idle = decode(hex(kIdleAuto10));
    check("idle report decodes", idle.has_value());
    check("idle: no power", idle && near(idle->avgW, 0.0) && near(idle->peakW, 0.0));
    check("idle: SWR 1.00", idle && near(idle->swr, 1.0));
    check("idle: Auto range at 10 W", idle && idle->range == kRangeAuto && idle->fullScaleW == 10);
    check("idle: channel 1", idle && idle->channel == 1);

    const auto idle5 = decode(hex(kIdleAuto5));
    check("Auto settles to 5 W", idle5 && idle5->range == kRangeAuto && idle5->fullScaleW == 5);

    const auto carrier = decode(hex(kCarrier));
    check("carrier decodes", carrier.has_value());
    check("carrier: 4.8 W average", carrier && near(carrier->avgW, 4.8));
    check("carrier: 8.0 W peak", carrier && near(carrier->peakW, 8.0));
    check("carrier: SWR 1.18 from bytes 2 and 37", carrier && near(carrier->swr, 1.18));

    const auto keyUp = decode(hex(kKeyUp));
    check("key-up: peak decays while average holds",
          keyUp && near(keyUp->peakW, 1.0) && near(keyUp->avgW, 4.8));

    check("key-up: Peak Hold keeps the 8.0 W key-down peak",
          keyUp && keyUp->mode == static_cast<int>(DisplayMode::PeakHold)
              && near(keyUp->heldW, 8.0));

    const auto ch2 = decode(hex(kChannel2Range5W));
    check("channel 2 on the 5 W range",
          ch2 && ch2->channel == 2 && ch2->range == 0 && ch2->fullScaleW == 5);
    const auto ch3 = decode(hex(kChannel3Auto));
    check("channel 3 on Auto", ch3 && ch3->channel == 3 && ch3->range == kRangeAuto);
    const auto ch4 = decode(hex(kChannel4Range500W));
    check("channel 4 on the 500 W range",
          ch4 && ch4->channel == 4 && ch4->range == 6 && ch4->fullScaleW == 500);
}

void testDisplayModes()
{
    // Key-down overshoots to 6.0 W; the meter's average has not risen yet.
    const auto avg = decode(hex(kAverageKeyDown));
    check("Average mode", avg && avg->mode == static_cast<int>(DisplayMode::Average));
    check("Average key-down: 6.0 W peak, held 6.0 W, average still 0",
          avg && near(avg->peakW, 6.0) && near(avg->heldW, 6.0) && near(avg->avgW, 0.0));
    check("100 W range on channel 4",
          avg && avg->range == 4 && avg->fullScaleW == 100 && avg->channel == 4);
    check("SWR 1.06", avg && near(avg->swr, 1.06));

    // Settled carrier: average and peak 5.4 W, the key-down 6.0 W still held.
    const auto tune = decode(hex(kTuneSettled));
    check("Tune mode", tune && tune->mode == static_cast<int>(DisplayMode::Tune));
    check("Tune settled: 5.4 W average and peak, 6.0 W held",
          tune && near(tune->avgW, 5.4) && near(tune->peakW, 5.4) && near(tune->heldW, 6.0));

    const auto hold = decode(hex(kPeakHoldCarrier));
    check("Peak Hold mode", hold && hold->mode == static_cast<int>(DisplayMode::PeakHold));

    // An unknown mode is kept, not rejected.
    QByteArray unknown = hex(kTuneSettled);
    unknown[Offset::kMode] = 3;
    const auto u = decode(unknown);
    check("unknown mode decodes", u && u->mode == 3);

    check("mode 0 is Peak Hold", modeName(0) == QStringLiteral("Peak Hold"));
    check("mode 1 is Average", modeName(1) == QStringLiteral("Average"));
    check("mode 2 is Tune", modeName(2) == QStringLiteral("Tune"));
    check("mode 3 is ?", modeName(3) == QStringLiteral("?"));
}

void testHighPower()
{
    const auto r = decode(hex(kHighPowerCarrier));
    check("250 W carrier decodes", r.has_value());
    check("high byte counts: 271.2 W average, 273.6 W peak",
          r && near(r->avgW, 271.2) && near(r->peakW, 273.6));
    check("held peak uses byte 0 as its high byte: 284.2 W", r && near(r->heldW, 284.2));
    check("Auto picked the 500 W scale", r && r->range == kRangeAuto && r->fullScaleW == 500);
    check("SWR 1.17", r && near(r->swr, 1.17));
    check("Peak Hold at high power", r && r->mode == static_cast<int>(DisplayMode::PeakHold));

    // Read as a report, the echo would claim a 2457.6 W held peak.
    check("echoed poll command rejected", !decode(hex(kCommandEcho)).has_value());
}

void testRejections()
{
    const QByteArray good = hex(kCarrier);
    check("63 bytes rejected", !decode(good.left(63)).has_value());
    check("65 bytes rejected", !decode(good + QByteArray(1, '\0')).has_value());
    check("empty rejected", !decode(QByteArray()).has_value());

    QByteArray badRange = good;
    badRange[Offset::kRange] = 12;
    check("range byte 12 rejected", !decode(badRange).has_value());

    QByteArray badChannel = good;
    badChannel[Offset::kChannel] = 5;
    check("channel byte 5 rejected", !decode(badChannel).has_value());

    QByteArray lowSwr = good;
    lowSwr[Offset::kSwrHi] = 0;
    lowSwr[Offset::kSwrLo] = 99;
    check("SWR below 1.00 rejected", !decode(lowSwr).has_value());

    QByteArray oddScale = good;
    oddScale[Offset::kFullScaleLo] = 0x15;
    check("odd full-scale word rejected", !decode(oddScale).has_value());

    QByteArray unknownScale = good;
    unknownScale[Offset::kFullScaleLo] = 0x16;  // 11 W is not a range
    check("unknown full scale rejected", !decode(unknownScale).has_value());

    // A fixed range must match the full scale it reports.
    QByteArray mismatch = hex(kChannel4Range500W);
    mismatch[Offset::kRange] = 5;  // 250 W range with a 500 W full scale
    check("range/full-scale mismatch rejected", !decode(mismatch).has_value());

    check("all-zero report rejected", !decode(QByteArray(kReportSize, '\0')).has_value());
}

void testCommandsAndNames()
{
    const QByteArray poll = commandReport(Command::Poll);
    check("command report is report ID + 64 bytes", poll.size() == kReportSize + 1);
    check("report ID 0", poll.at(0) == 0);
    check("poll byte 0x30", static_cast<unsigned char>(poll.at(1)) == 0x30);
    bool rest = true;
    for (int i = 2; i < poll.size(); ++i) {
        rest = rest && poll.at(i) == 0;
    }
    check("rest of the report is zero", rest);
    check("channel step 56",
          static_cast<unsigned char>(commandReport(Command::NextChannel).at(1)) == 56);
    check("range step 57",
          static_cast<unsigned char>(commandReport(Command::NextRange).at(1)) == 57);

    check("range 0 is 5 W", rangeName(0) == QStringLiteral("5 W"));
    check("range 8 is 2.5 kW", rangeName(8) == QStringLiteral("2.5 kW"));
    check("range 10 is 10 kW", rangeName(10) == QStringLiteral("10 kW"));
    check("range 11 is Auto", rangeName(kRangeAuto) == QStringLiteral("Auto"));
    check("channel 0 is Auto", channelName(0) == QStringLiteral("Auto"));
    check("channel 3", channelName(3) == QStringLiteral("3"));
}

}  // namespace

int main()
{
    testCapturedReports();
    testDisplayModes();
    testHighPower();
    testRejections();
    testCommandsAndNames();
    std::printf("%d failed\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
