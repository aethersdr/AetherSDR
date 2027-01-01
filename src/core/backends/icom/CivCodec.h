#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace AetherSDR::icom {

inline constexpr std::uint8_t kCivPreamble = 0xFE;
inline constexpr std::uint8_t kCivEom      = 0xFD;
inline constexpr std::uint8_t kCivOk       = 0xFB;
inline constexpr std::uint8_t kCivNg       = 0xFA;

inline constexpr std::uint8_t kControllerAddress = 0xE0;

inline constexpr std::uint8_t kBroadcastAddress = 0x00;

inline constexpr std::size_t kMaxFrameBytes = 1200;

inline constexpr std::size_t kMaxCommandFrameBytes = 80;

struct CivFrame {
    std::uint8_t to   = 0;
    std::uint8_t from = 0;
    std::uint8_t cmd  = 0;
    bool hasSub = false;
    std::uint8_t sub = 0;
    std::vector<std::uint8_t> data;

    [[nodiscard]] bool isOk() const noexcept { return cmd == kCivOk; }
    [[nodiscard]] bool isNg() const noexcept { return cmd == kCivNg; }
};

[[nodiscard]] std::vector<std::uint8_t> buildFrame(std::uint8_t to, std::uint8_t cmd,
                                                   std::span<const std::uint8_t> payload = {});
[[nodiscard]] std::vector<std::uint8_t> cmdPowerOn(std::uint8_t to,
    std::size_t extraPreambleBytes = 0, std::uint8_t from = kControllerAddress);
[[nodiscard]] std::vector<std::uint8_t> cmdPowerOff(std::uint8_t to);

[[nodiscard]] std::vector<std::uint8_t> buildFrameSub(std::uint8_t to, std::uint8_t cmd,
                                                      std::uint8_t sub,
                                                      std::span<const std::uint8_t> payload = {});

[[nodiscard]] bool commandHasSubcommand(std::uint8_t command);

[[nodiscard]] std::optional<CivFrame> parseFrame(std::span<const std::uint8_t> frame);

class CivReassembler {
public:
    [[nodiscard]] std::vector<std::vector<std::uint8_t>> feed(std::span<const std::uint8_t> bytes);
    void timeout() noexcept;
    void reset() noexcept;
    [[nodiscard]] bool framePending() const noexcept { return m_started; }

private:
    std::vector<std::uint8_t> m_buf;
    bool m_started = false;
    bool m_sawOne  = false;
};

inline constexpr std::size_t kFreqBytes = 5;
[[nodiscard]] std::vector<std::uint8_t> encodeFreq(std::uint64_t hz,
                                                    std::size_t bytes = kFreqBytes);
[[nodiscard]] std::optional<std::uint64_t> decodeFreq(std::span<const std::uint8_t> bcd);
[[nodiscard]] std::optional<std::uint64_t> decodeFreqExact(
    std::span<const std::uint8_t> bcd, std::size_t expectedBytes);

[[nodiscard]] std::optional<std::int64_t> decodeFreqSigned(std::span<const std::uint8_t> bcd);

[[nodiscard]] std::array<std::uint8_t, 2> encodeLevel(int value);
[[nodiscard]] std::optional<int> decodeLevel(std::span<const std::uint8_t> bcd);

[[nodiscard]] int percentToLevelRaw(int percent);
[[nodiscard]] int levelRawToPercent(int raw);

inline constexpr int kNrStepMax = 15;
inline constexpr int kCompStepMax = 10;
[[nodiscard]] int steppedLevelToRaw(int step, int maxStep) noexcept;
[[nodiscard]] int rawToSteppedLevel(int raw, int maxStep) noexcept;
[[nodiscard]] int nrStepToRaw(int step) noexcept;
[[nodiscard]] int rawToNrStep(int raw) noexcept;
[[nodiscard]] int nrPercentToRaw(int percent) noexcept;
[[nodiscard]] int nrRawToPercent(int raw) noexcept;
[[nodiscard]] int compStepToRaw(int step) noexcept;
[[nodiscard]] int rawToCompStep(int raw) noexcept;

inline constexpr int kCwSpeedMinWpm = 6;
inline constexpr int kCwSpeedMaxWpm = 48;
// IC-7300MK2 measured 14 0C bucket starts (#7782). The guide specifies only the endpoints.
inline constexpr std::array<int, 43> kMk2CwSpeedRawStarts{{
    0, 7, 12, 19, 25, 31, 37, 43, 49, 55, 61, 67, 73, 79, 84,
    91, 97, 103, 108, 114, 121, 128, 134, 140, 144, 151, 156, 164,
    169, 175, 182, 188, 192, 199, 203, 211, 215, 224, 229, 234, 239, 244, 250,
}};
[[nodiscard]] int cwSpeedWpmToRaw(int wpm, bool useMk2Table = false) noexcept;
[[nodiscard]] int cwSpeedRawToWpm(int raw, bool useMk2Table = false) noexcept;

// A single BCD byte, 00..99.
[[nodiscard]] std::uint8_t encodeBcdByte(int value);
[[nodiscard]] int decodeBcdByte(std::uint8_t b);

namespace cmd {
inline constexpr std::uint8_t kSetFreqTrx   = 0x00;
inline constexpr std::uint8_t kSetModeTrx   = 0x01;
inline constexpr std::uint8_t kReadFreq     = 0x03;
inline constexpr std::uint8_t kReadMode     = 0x04;
inline constexpr std::uint8_t kSetFreq      = 0x05;
inline constexpr std::uint8_t kSetMode      = 0x06;
inline constexpr std::uint8_t kVfoControl   = 0x07;
inline constexpr std::uint8_t kReadRepeaterOffset = 0x0C;
inline constexpr std::uint8_t kSetRepeaterOffset  = 0x0D;
inline constexpr std::uint8_t kDuplex       = 0x0F;
inline constexpr std::uint8_t kLevel        = 0x14;
inline constexpr std::uint8_t kMeter        = 0x15;
inline constexpr std::uint8_t kFunction     = 0x16;
inline constexpr std::uint8_t kCwMessage    = 0x17;
inline constexpr std::uint8_t kPower        = 0x18;
inline constexpr std::uint8_t kReadId       = 0x19;
inline constexpr std::uint8_t kSetting      = 0x1A;
inline constexpr std::uint8_t kTone         = 0x1B;
inline constexpr std::uint8_t kControl      = 0x1C;
inline constexpr std::uint8_t kGps          = 0x23;
inline constexpr std::uint8_t kScope        = 0x27;
inline constexpr std::uint8_t kAttenuator  = 0x11;
inline constexpr std::uint8_t kRxAntenna   = 0x12;
inline constexpr std::uint8_t kTuneOffset   = 0x21;
inline constexpr std::uint8_t kVfoMode      = 0x26;
}

[[nodiscard]] std::vector<std::uint8_t> cmdSendCwMessage(
    std::uint8_t to, std::string_view ascii);
[[nodiscard]] std::vector<std::uint8_t> cmdAbortCwMessage(std::uint8_t to);

namespace vfoMode {
inline constexpr std::uint8_t kSelected   = 0x00;
inline constexpr std::uint8_t kUnselected = 0x01;
}

namespace level {
inline constexpr std::uint8_t kAf        = 0x01;
inline constexpr std::uint8_t kRf        = 0x02;
inline constexpr std::uint8_t kSquelch   = 0x03;
inline constexpr std::uint8_t kApfCenter = 0x05;
inline constexpr std::uint8_t kNrLevel   = 0x06;
inline constexpr std::uint8_t kCwPitch   = 0x09;
inline constexpr std::uint8_t kRfPower   = 0x0A;
inline constexpr std::uint8_t kMicGain   = 0x0B;
inline constexpr std::uint8_t kKeySpeed  = 0x0C;
inline constexpr std::uint8_t kCompLevel = 0x0E;
inline constexpr std::uint8_t kNbLevel   = 0x12;
inline constexpr std::uint8_t kNotchPos  = 0x0D;
inline constexpr std::uint8_t kPbtInner  = 0x07;
inline constexpr std::uint8_t kPbtOuter  = 0x08;
inline constexpr std::uint8_t kVoxGain   = 0x16;
inline constexpr std::uint8_t kAntiVox   = 0x17;
inline constexpr std::uint8_t kMonitor   = 0x15;
}

namespace meter {
inline constexpr std::uint8_t kSquelchStatus    = 0x01;
inline constexpr std::uint8_t kSMeter           = 0x02;
inline constexpr std::uint8_t kCompositeSquelch = 0x05;
inline constexpr std::uint8_t kOverflow         = 0x07;   // ADC OVF indicator
inline constexpr std::uint8_t kPower            = 0x11;
inline constexpr std::uint8_t kSwr              = 0x12;
inline constexpr std::uint8_t kAlc              = 0x13;
inline constexpr std::uint8_t kComp             = 0x14;
inline constexpr std::uint8_t kVd               = 0x15;   // PA supply rail
inline constexpr std::uint8_t kId               = 0x16;   // PA current
}  // namespace meter

namespace func {
inline constexpr std::uint8_t kPreamp           = 0x02;   // 00 off, 01 P.AMP1, 02 P.AMP2
inline constexpr std::uint8_t kAgc              = 0x12;   // 01 fast, 02 mid, 03 slow
inline constexpr std::uint8_t kNoiseBlanker     = 0x22;
inline constexpr std::uint8_t kApf              = 0x32;
inline constexpr std::uint8_t kNoiseReduce      = 0x40;
inline constexpr std::uint8_t kAutoNotch        = 0x41;
inline constexpr std::uint8_t kRepeaterTone     = 0x42;
inline constexpr std::uint8_t kToneSquelch      = 0x43;
inline constexpr std::uint8_t kRepeaterAccess   = 0x5D;
inline constexpr std::uint8_t kCompressor       = 0x44;
inline constexpr std::uint8_t kMonitorFn        = 0x45;
inline constexpr std::uint8_t kVox              = 0x46;
inline constexpr std::uint8_t kManualNotch      = 0x48;
// 00 wide, 01 mid, 02 narrow. Read at connect and left alone otherwise —
// no seam verb carries a notch width, and overwriting the operator's own
// choice would be worse than not offering it.
inline constexpr std::uint8_t kManualNotchWidth = 0x57;
// 00 SHARP, 01 SOFT — the DSP filter skirt for the operating band.
inline constexpr std::uint8_t kIfFilterShape    = 0x56;
// WHICH SSB TRANSMIT BANDWIDTH IS IN CIRCUIT: 00 WIDE, 01 MID, 02 NAR. It
// selects one of three SET-menu slots; the EDGES themselves live in those slots
// (see ModelTxBandwidth), and which slot the radio uses also depends on whether
// the speech compressor is on. So this alone never tells you the passband —
// it tells you which stored passband to read.
inline constexpr std::uint8_t kTxBandwidth      = 0x58;
inline constexpr std::uint8_t kBreakIn          = 0x47;   // 00 off, 01 semi, 02 full
inline constexpr std::uint8_t kDialLock         = 0x50;
inline constexpr std::uint8_t kIpPlus           = 0x65;
inline constexpr std::uint8_t kTxInhibit        = 0x66;
inline constexpr std::uint8_t kDpd              = 0x67;
}  // namespace func

namespace setting {
inline constexpr int kVoxDelay        = 359;
inline constexpr int kNtpEnabled      = 167;
inline constexpr int kNtpServer       = 168;
inline constexpr int kGpsTimeCorrect  = 169;
}

namespace settingSub {
inline constexpr std::uint8_t kKeyerMemory     = 0x02;   // 1A 02 <01..08> — CW memory keyer slots M1..M8
inline constexpr std::uint8_t kFilterWidth     = 0x03;   // the IF width, in circuit now
inline constexpr std::uint8_t kAgcTimeConstant = 0x04;   // AGC time constant (00..13 BCD)
inline constexpr std::uint8_t kMenu            = 0x05;   // 1A 05 <item> — the SET menu
inline constexpr std::uint8_t kNtpAccess       = 0x07;   // terminate/initiate NTP access
inline constexpr std::uint8_t kNtpResult       = 0x08;   // accessing / succeeded / failed
}  // namespace settingSub

inline constexpr int kKeyerMemoryMinSlot = 1;
inline constexpr int kKeyerMemoryMaxSlot = 8;
inline constexpr std::size_t kKeyerMemoryMaxChars = 70;
inline constexpr std::string_view kKeyerMemoryCharacters =
    "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz /?,.@^*";
inline constexpr std::size_t kCwMessageMaxChars = 30;

struct KeyerMemoryContent {
    int slot = 0;  // 1-based (1 = M1 .. 8 = M8)
    std::string text;
    bool operator==(const KeyerMemoryContent&) const = default;
};

[[nodiscard]] std::vector<std::uint8_t> cmdReadKeyerMemory(std::uint8_t to, int slot);
[[nodiscard]] std::optional<std::vector<std::uint8_t>> cmdWriteKeyerMemory(
    std::uint8_t to, int slot, std::string_view ascii);
[[nodiscard]] std::optional<KeyerMemoryContent> decodeKeyerMemory(
    std::span<const std::uint8_t> payload);

[[nodiscard]] std::vector<std::uint8_t> cmdReadSetting(std::uint8_t to, int item);
[[nodiscard]] std::vector<std::uint8_t> cmdWriteSetting(std::uint8_t to, int item,
                                                        std::uint8_t value);
[[nodiscard]] std::vector<std::uint8_t> cmdWriteSettingLevel(std::uint8_t to, int item,
                                                             int value);
[[nodiscard]] std::vector<std::uint8_t> cmdWriteSettingData(
    std::uint8_t to, int item, std::span<const std::uint8_t> value);

namespace gps {
inline constexpr std::uint8_t kPosition = 0x00;
inline constexpr std::uint8_t kSource   = 0x01;
inline constexpr std::uint8_t kManual   = 0x02;
}

struct GpsPosition {
    double latitude = 0.0;
    double longitude = 0.0;
    std::optional<double> altitudeMetres;
    std::optional<int> courseDegrees;
    std::optional<double> speedKmh;
    std::optional<std::string> utcIso8601;
};

[[nodiscard]] std::optional<GpsPosition>
decodeGpsPosition(std::span<const std::uint8_t> data);
[[nodiscard]] std::vector<std::uint8_t> cmdReadGpsPosition(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdReadGpsSource(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdNtpAccess(std::uint8_t to, bool initiate);
[[nodiscard]] std::vector<std::uint8_t> cmdReadNtpAccessResult(std::uint8_t to);

[[nodiscard]] std::optional<std::array<std::uint8_t, 4>>
decodeNetworkAddress(std::span<const std::uint8_t> data);
[[nodiscard]] std::optional<std::array<std::uint8_t, 4>>
subnetMaskFromBcdPrefix(std::uint8_t raw);
[[nodiscard]] std::optional<std::string>
decodeNetworkName(std::span<const std::uint8_t> data);

namespace tuneOffset {
inline constexpr std::uint8_t kFrequency = 0x00;
inline constexpr std::uint8_t kRitOnOff  = 0x01;
inline constexpr std::uint8_t kXitOnOff  = 0x02;
}

namespace control {
inline constexpr std::uint8_t kPtt   = 0x00;
inline constexpr std::uint8_t kTuner = 0x01;
inline constexpr std::uint8_t kXfc   = 0x02;
inline constexpr std::uint8_t kReadTxFreq = 0x03;
}

namespace repeaterAccess {
inline constexpr std::uint8_t kFunction = 0x5D;
}

namespace repeaterTone {
inline constexpr std::uint8_t kTxCtcss = 0x00;
inline constexpr std::uint8_t kRxCtcss = 0x01;
inline constexpr std::uint8_t kDtcs    = 0x02;
}

struct RepeaterToneRegister {
    int value = 0;
    bool txReverse = false;
    bool rxReverse = false;
};

namespace scope {
inline constexpr std::uint8_t kWaveData    = 0x00;
inline constexpr std::uint8_t kOnOff       = 0x10;
inline constexpr std::uint8_t kDataOutput  = 0x11;
inline constexpr std::uint8_t kMainSub     = 0x12;
inline constexpr std::uint8_t kSingleDual  = 0x13;
inline constexpr std::uint8_t kMode        = 0x14;
inline constexpr std::uint8_t kSpan        = 0x15;
inline constexpr std::uint8_t kEdgeNumber  = 0x16;
inline constexpr std::uint8_t kHold        = 0x17;
inline constexpr std::uint8_t kReference   = 0x19;
inline constexpr std::uint8_t kSweepSpeed  = 0x1A;
inline constexpr std::uint8_t kFixedEdge   = 0x1E;
}

enum class CivMode : std::uint8_t {
    Lsb  = 0x00,
    Usb  = 0x01,
    Am   = 0x02,
    Cw   = 0x03,
    Rtty = 0x04,
    Fm   = 0x05,
    Wfm  = 0x06,
    CwR  = 0x07,
    RttyR = 0x08,
    Dv   = 0x17,
};

[[nodiscard]] std::optional<CivMode> modeFromNeutral(const std::string& neutral,
                                                      bool& dataModeOut);
[[nodiscard]] std::string modeToNeutral(CivMode mode, bool dataMode);

struct VfoModeState {
    CivMode mode = CivMode::Usb;
    bool dataMode = false;
    int filter = 0;
};

[[nodiscard]] int filterForWidthHz(const std::string& mode, int widthHz) noexcept;

[[nodiscard]] std::vector<int> filterWidthsForMode(const std::string& mode);

struct FilterPresetState {
    int id = 0;
    int widthHz = 0;

    bool operator==(const FilterPresetState&) const = default;
};

[[nodiscard]] std::vector<FilterPresetState> filterPresetsForMode(
    const std::string& mode, int selectedPresetId = 0, int selectedWidthHz = 0);

inline constexpr int kDataPassbandLowCutHz = 150;

[[nodiscard]] std::pair<int, int> passbandForModeAndFilter(const std::string& mode,
                                                          int filter);

struct FilterPresetRecallPlan {
    std::vector<std::vector<std::uint8_t>> commands;
    int widthHz = 0;
    int lowHz = 0;
    int highHz = 0;
    int pbtCode = 128;
};
[[nodiscard]] std::optional<FilterPresetRecallPlan> filterPresetRecallPlan(
    std::uint8_t to, const std::string& ladderMode, CivMode wireMode,
    bool dataMode, int presetId, bool useVfoMode);

enum class WidthClass : std::uint8_t { Ssb, Rtty, Am, Fixed };
[[nodiscard]] WidthClass widthClassFor(const std::string& mode) noexcept;

[[nodiscard]] std::optional<int> filterWidthHzFromCode(const std::string& mode,
                                                        std::uint8_t code) noexcept;

[[nodiscard]] std::optional<std::uint8_t> filterWidthCodeFor(const std::string& mode,
                                                              int hz) noexcept;

struct FilterWidthLimits {
    int minHz = 0;
    int maxHz = 0;
    int coarseStepHz = 0;
};
[[nodiscard]] FilterWidthLimits filterWidthLimitsFor(const std::string& mode) noexcept;

[[nodiscard]] std::vector<std::uint8_t> cmdReadFilterWidth(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdSetFilterWidth(std::uint8_t to, std::uint8_t code);

inline constexpr int kPbtCentreCode = 128;
inline constexpr int kPbtSpanCodes  = 127;

[[nodiscard]] int pbtShiftHz(int code, int widthHz) noexcept;

[[nodiscard]] int pbtCodeForShiftHz(int shiftHz, int widthHz) noexcept;

struct PassbandEdges {
    int lowHz = 0;
    int highHz = 0;
};
[[nodiscard]] PassbandEdges passbandFromWidthAndPbt(int centreHz, int widthHz,
                                                     int innerCode, int outerCode) noexcept;

[[nodiscard]] int passbandCentreHz(const std::string& mode, int widthHz) noexcept;

[[nodiscard]] std::vector<std::uint8_t> cmdSetFrequency(std::uint8_t to, std::uint64_t hz);
[[nodiscard]] std::vector<std::uint8_t> cmdReadFrequency(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdSetMode(std::uint8_t to, CivMode mode, int filter);
[[nodiscard]] std::vector<std::uint8_t> cmdReadMode(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdReadVfoMode(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdSetVfoMode(std::uint8_t to, CivMode mode,
                                                      bool dataMode, int filter);
[[nodiscard]] std::optional<VfoModeState> decodeVfoMode(std::span<const std::uint8_t> payload);
[[nodiscard]] std::vector<std::uint8_t> cmdSetLevel(std::uint8_t to, std::uint8_t which, int value);
[[nodiscard]] std::vector<std::uint8_t> cmdReadMeter(std::uint8_t to, std::uint8_t which);
[[nodiscard]] std::vector<std::uint8_t> cmdReadLevel(std::uint8_t to, std::uint8_t which);
[[nodiscard]] std::vector<std::uint8_t> cmdReadFunction(std::uint8_t to, std::uint8_t which);
[[nodiscard]] std::vector<std::uint8_t> cmdSetFunction(std::uint8_t to, std::uint8_t which,
                                                        int value);
[[nodiscard]] std::vector<std::uint8_t> cmdSetPtt(std::uint8_t to, bool transmit);
[[nodiscard]] std::vector<std::uint8_t> cmdSetTransmitFrequencyCheck(std::uint8_t to,
                                                                     bool on);
[[nodiscard]] std::vector<std::uint8_t> cmdReadTransmitFrequencyCheck(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdSetAttenuator(std::uint8_t to, int db);
[[nodiscard]] std::vector<std::uint8_t> cmdReadAttenuator(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdReadRxAntenna(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdSetRxAntenna(std::uint8_t to, bool rxAntenna);

struct AntennaSelection {
    std::uint8_t port;
    bool rxAntenna;
    bool operator==(const AntennaSelection&) const = default;
};
[[nodiscard]] std::vector<std::uint8_t> cmdReadReceiverAntenna(std::uint8_t to, std::uint8_t receiver);
[[nodiscard]] std::vector<std::uint8_t> cmdSetReceiverAntenna(std::uint8_t to, std::uint8_t receiver,
                                                              AntennaSelection selection);
[[nodiscard]] bool isReceiverAntennaCommand(const CivFrame& frame);
[[nodiscard]] std::optional<AntennaSelection> decodeReceiverAntenna(const CivFrame& frame);

enum class RepeaterOffsetDirection : std::uint8_t {
    Simplex = 0x10,
    Down = 0x11,
    Up = 0x12,
};
[[nodiscard]] std::vector<std::uint8_t> cmdReadRepeaterOffsetDirection(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdSetRepeaterOffsetDirection(
    std::uint8_t to, RepeaterOffsetDirection direction);
[[nodiscard]] std::optional<RepeaterOffsetDirection> decodeRepeaterOffsetDirection(
    std::span<const std::uint8_t> payload);
[[nodiscard]] std::vector<std::uint8_t> cmdReadRepeaterOffset(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdSetRepeaterOffset(std::uint8_t to,
                                                             int offsetHz);
[[nodiscard]] std::optional<int> decodeRepeaterOffsetHz(
    std::span<const std::uint8_t> payload);
[[nodiscard]] std::vector<std::uint8_t> cmdReadRepeaterTone(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdSetRepeaterTone(std::uint8_t to,
                                                           double toneHz);
[[nodiscard]] std::optional<double> decodeRepeaterToneHz(
    std::span<const std::uint8_t> payload);
[[nodiscard]] std::vector<std::uint8_t> cmdReadRepeaterAccess(std::uint8_t to);
[[nodiscard]] std::optional<std::uint8_t> decodeRepeaterAccess(
    std::span<const std::uint8_t> payload);
[[nodiscard]] std::string_view repeaterAccessModeName(std::uint8_t value) noexcept;
[[nodiscard]] std::optional<std::uint8_t> repeaterAccessModeValue(
    std::string_view name) noexcept;
[[nodiscard]] std::vector<std::uint8_t> cmdReadRepeaterToneRegister(
    std::uint8_t to, std::uint8_t which);
[[nodiscard]] std::vector<std::uint8_t> cmdSetRepeaterToneRegister(
    std::uint8_t to, std::uint8_t which, int value,
    bool txReverse = false, bool rxReverse = false);
[[nodiscard]] std::optional<std::vector<std::uint8_t>>
repeaterToneConfirmationForWrite(std::uint8_t to, const CivFrame& write);
[[nodiscard]] std::optional<RepeaterToneRegister> decodeRepeaterToneRegister(
    std::span<const std::uint8_t> payload);
[[nodiscard]] std::vector<std::uint8_t> cmdReadTransmitFrequency(std::uint8_t to);
[[nodiscard]] std::optional<std::uint64_t> decodeTransmitFrequency(
    std::span<const std::uint8_t> payload);

[[nodiscard]] std::vector<std::uint8_t> cmdReadToneSquelch(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdSetToneSquelch(std::uint8_t to, bool on);
[[nodiscard]] std::optional<bool> decodeBoolFunction(std::span<const std::uint8_t> payload);
[[nodiscard]] std::vector<std::uint8_t> cmdReadDpd(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdSetDpd(std::uint8_t to, bool on);
[[nodiscard]] std::optional<bool> decodeDpd(std::span<const std::uint8_t> payload);

[[nodiscard]] std::vector<std::uint8_t> cmdReadCompositeSquelch(std::uint8_t to);
[[nodiscard]] std::optional<bool> decodeSquelchOpen(std::span<const std::uint8_t> payload);

enum class IfFilterShape : std::uint8_t {
    Sharp = 0x00,
    Soft  = 0x01,
};
[[nodiscard]] std::vector<std::uint8_t> cmdReadIfFilterShape(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdSetIfFilterShape(std::uint8_t to, IfFilterShape shape);
[[nodiscard]] std::optional<IfFilterShape> decodeIfFilterShape(
    std::span<const std::uint8_t> payload);

inline constexpr int kAgcTimeConstantMax = 13;
[[nodiscard]] std::vector<std::uint8_t> cmdReadAgcTimeConstant(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdSetAgcTimeConstant(std::uint8_t to, int code);
[[nodiscard]] std::optional<int> decodeAgcTimeConstant(std::span<const std::uint8_t> payload);
[[nodiscard]] std::optional<double> agcTimeConstantSeconds(int code, bool amMode = false) noexcept;

enum class ApfWidth : std::uint8_t {
    Off    = 0x00,
    Wide   = 0x01,
    Mid    = 0x02,
    Narrow = 0x03,
};
inline constexpr int kApfCenterDefaultRaw = 128;
inline constexpr int kApfCenterMaxOffsetHz = 550;
inline constexpr int kApfCenterStepHz = 10;
[[nodiscard]] std::vector<std::uint8_t> cmdReadApfWidth(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdSetApfWidth(std::uint8_t to, ApfWidth width);
[[nodiscard]] std::optional<ApfWidth> decodeApfWidth(std::span<const std::uint8_t> payload);
[[nodiscard]] std::vector<std::uint8_t> cmdReadApfCenter(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdSetApfCenter(std::uint8_t to, int raw);
[[nodiscard]] int apfCenterRawToOffsetHz(int raw) noexcept;
[[nodiscard]] int apfCenterOffsetHzToRaw(int offsetHz) noexcept;
[[nodiscard]] std::vector<std::uint8_t> cmdSetCtcssTone(std::uint8_t to,
                                                        std::uint8_t which,
                                                        double toneHz);
[[nodiscard]] std::vector<std::uint8_t> cmdSetDtcsTone(
    std::uint8_t to, int code, bool txReverse, bool rxReverse);
[[nodiscard]] std::vector<std::uint8_t> cmdSetRepeaterAccess(std::uint8_t to,
                                                             std::uint8_t mode);
[[nodiscard]] std::vector<std::uint8_t> cmdReadTuneOffset(std::uint8_t to, std::uint8_t sub);
[[nodiscard]] std::vector<std::uint8_t> cmdSetTuner(std::uint8_t to, std::uint8_t value);
[[nodiscard]] std::vector<std::uint8_t> cmdReadTuner(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdReadId(std::uint8_t to);
[[nodiscard]] std::vector<std::uint8_t> cmdScopeOnOff(std::uint8_t to, bool on);
[[nodiscard]] std::vector<std::uint8_t> cmdScopeDataOutput(std::uint8_t to, bool on);
[[nodiscard]] std::vector<std::uint8_t> cmdScopeMode(std::uint8_t to, std::uint8_t mode,
                                                      std::uint8_t selector = 0x00);
[[nodiscard]] std::vector<std::uint8_t> cmdScopeEdgeNumber(std::uint8_t to, int edge,
                                                            std::uint8_t selector = 0x00);
[[nodiscard]] std::vector<std::uint8_t> cmdReadScopeEdgeNumber(std::uint8_t to,
                                                                std::uint8_t selector = 0x00);
[[nodiscard]] std::vector<std::uint8_t> cmdReadScopeMode(std::uint8_t to,
                                                          std::uint8_t selector = 0x00);
[[nodiscard]] std::vector<std::uint8_t> cmdScopeFixedEdge(std::uint8_t to, int rangeNumber,
                                                           int edge, std::uint64_t lowerHz,
                                                           std::uint64_t upperHz);

struct ScopeEdgeRange {
    int number = 0;
    std::uint64_t lowerHz = 0;
    std::uint64_t upperHz = 0;
};
inline constexpr std::array<ScopeEdgeRange, 13> kScopeEdgeRangesHf{{
    {1,         30'000,  1'600'000},
    {2,      1'600'000,  2'000'000},
    {3,      2'000'000,  6'000'000},
    {4,      6'000'000,  8'000'000},
    {5,      8'000'000, 11'000'000},
    {6,     11'000'000, 15'000'000},
    {7,     15'000'000, 20'000'000},
    {8,     20'000'000, 22'000'000},
    {9,     22'000'000, 26'000'000},
    {10,    26'000'000, 30'000'000},
    {11,    30'000'000, 45'000'000},
    {12,    45'000'000, 60'000'000},
    {13,    60'000'000, 74'800'000},
}};
inline constexpr std::array<ScopeEdgeRange, 17> kScopeEdgeRangesIc705 = [] {
    std::array<ScopeEdgeRange, 17> ranges{};
    std::ranges::copy(kScopeEdgeRangesHf, ranges.begin());
    ranges[13] = {14,  74'800'000, 108'000'000};
    ranges[14] = {15, 108'000'000, 137'000'000};
    ranges[15] = {16, 137'000'000, 200'000'000};
    ranges[16] = {17, 400'000'000, 470'000'000};
    return ranges;
}();
inline constexpr std::array<ScopeEdgeRange, 3> kScopeEdgeRangesIc9700{{
    {1,   144'000'000,   148'000'000},
    {2,   430'000'000,   450'000'000},
    {3, 1'240'000'000, 1'300'000'000},
}};
inline constexpr int kScopeEdgeWriteIntervalMs = 200;
inline constexpr double kScopeDragVfoMarginFraction = 0.02;
inline constexpr double kScopeDragVfoMarginMinHz = 2000.0;
inline constexpr std::uint64_t kScopeFixedEdgeMaxWidthHz = 1'000'000;
inline constexpr std::uint64_t kScopeFixedEdgeMinWidthHz = 5'000;

[[nodiscard]] std::optional<ScopeEdgeRange> scopeEdgeRangeFor(std::span<const ScopeEdgeRange> ranges,
                                                              std::uint64_t hz) noexcept;

struct ScopeEdgeWindow {
    std::uint64_t lowerHz = 0;
    std::uint64_t upperHz = 0;
};
[[nodiscard]] ScopeEdgeWindow clampScopeEdgeWindow(const ScopeEdgeRange& range,
                                                   double centreHz,
                                                   double widthHz) noexcept;
[[nodiscard]] std::vector<std::uint8_t> cmdScopeSpan(std::uint8_t to, int spanHz);
[[nodiscard]] std::vector<std::uint8_t> cmdScopeReference(std::uint8_t to, double db, std::uint8_t selector = 0);

[[nodiscard]] std::vector<std::uint8_t> cmdTuneOffsetHz(std::uint8_t to, int hz);
[[nodiscard]] std::vector<std::uint8_t> cmdRitEnable(std::uint8_t to, bool on);
[[nodiscard]] std::vector<std::uint8_t> cmdXitEnable(std::uint8_t to, bool on);

inline constexpr std::array<int, 8> kScopeSpansHz{
    2'500, 5'000, 10'000, 25'000, 50'000, 100'000, 250'000, 500'000,
};
[[nodiscard]] int nearestScopeSpanHz(int requestedHz) noexcept;

[[nodiscard]] int adjacentScopeSpanHz(int spanHz, int direction) noexcept;

}
