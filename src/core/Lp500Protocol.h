#pragma once

#include <QByteArray>
#include <QString>

#include <array>
#include <cstdint>
#include <optional>

// TelePost LP-500 / LP-700 digital station monitor: USB HID protocol codec.
// Pure, Qt6::Core only. The byte map, its provenance and what is still unknown
// are in docs/architecture/lp-500-wattmeter-design.md.
namespace AetherSDR::Lp500 {

// Microchip's VID with TelePost's PID; the LP-700 enumerates identically.
constexpr unsigned short kVendorId = 0x04D8;
constexpr unsigned short kProductId = 0x0001;

// Input and output reports are 64 bytes, unnumbered (report ID 0).
constexpr int kReportSize = 64;

// One command byte in the first payload byte; every command is a step with no
// absolute-set form and no acknowledgement beyond the next status report.
enum class Command : std::uint8_t {
    Poll = 0x30,         // 48: request one status report
    NextChannel = 0x38,  // 56: step the coupler channel
    NextRange = 0x39,    // 57: step the power range
};

// hid_write() form: report ID 0, then the 64-byte payload.
QByteArray commandReport(Command command);

// Range byte values. 0..10 are fixed ranges, 11 is Auto.
constexpr int kRangeCount = 11;
constexpr int kRangeAuto = 11;
// Full scale in watts for each fixed range, index = range byte.
constexpr std::array<int, kRangeCount> kRangeFullScaleW{
    5, 10, 25, 50, 100, 250, 500, 1000, 2500, 5000, 10000};

// Highest channel number on the wire; 0 means automatic channel selection.
constexpr int kMaxChannel = 4;

// The meter's display mode, as its front-panel mode button steps it:
// Average -> Tune -> Peak Hold -> Average. Values outside these are kept raw
// and named "?" rather than rejected, in case a firmware adds a mode.
enum class DisplayMode : int {
    PeakHold = 0,
    Average = 1,
    Tune = 2,
};

struct Reading {
    double avgW{0.0};
    double peakW{0.0};
    double swr{1.0};
    // Full scale the meter is using now. With range Auto this is the range
    // Auto has picked, so it always matches the meter's own bargraph.
    int fullScaleW{0};
    int range{0};    // 0..10, or kRangeAuto
    int channel{0};  // 1..4, or 0 for auto
    int mode{0};     // raw DisplayMode value
    // The meter's latched peak: what its own display holds in Peak Hold. It
    // keeps the key-down value after the carrier drops, for a time that
    // depends on the display mode.
    double heldW{0.0};
};

// Offsets into the 64-byte input report (report ID already stripped).
namespace Offset {
constexpr int kHeldHi = 0;
constexpr int kHeldLo = 1;
constexpr int kSwrHi = 2;
constexpr int kChannel = 4;
constexpr int kRange = 6;
constexpr int kMode = 8;
constexpr int kPeakHi = 23;
constexpr int kPeakLo = 24;
constexpr int kAvgHi = 25;
constexpr int kAvgLo = 26;
constexpr int kFullScaleHi = 30;
constexpr int kFullScaleLo = 31;
constexpr int kSwrLo = 37;
}  // namespace Offset

// Decodes one input report. Returns nullopt for anything that is not a
// well-formed status report: wrong length, out-of-range enum bytes, an SWR
// below 1.00 or a full scale that is not one of the meter's ranges. There is
// no checksum, so these structural checks are the integrity mechanism.
std::optional<Reading> decode(const QByteArray& report);

// "5 W" .. "10 kW", or "Auto".
QString rangeName(int range);
// "Auto" or "1".."4".
QString channelName(int channel);
// "Average", "Tune", "Peak Hold", or "?".
QString modeName(int mode);

// 04D8:0001 is Microchip's shared demo VID/PID, so the USB strings decide
// whether a device is a TelePost meter: the manufacturer names TelePost, or
// (when the manufacturer string can't be read) the product starts "LP-".
bool isTelePostMeter(const QString& manufacturer, const QString& product);
// "5 W" .. "10 kW" for a full scale in watts.
QString wattsLabel(int watts);

}  // namespace AetherSDR::Lp500
