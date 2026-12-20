#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace AetherSDR::icom {

inline constexpr std::uint16_t kControlPort = 50001;
inline constexpr std::uint16_t kSerialPort  = 50002;
inline constexpr std::uint16_t kAudioPort   = 50003;

inline constexpr int kIdleIntervalMs      = 100;
inline constexpr int kIdleRelaxedAfterMs  = 1000;
inline constexpr int kIdleRelaxedIntervalMs = 1000;

inline constexpr int kPingIntervalMs = 500;
inline constexpr int kStaleAfterMs   = 15'000;

inline constexpr int kReorderHoldMs = 100;

inline constexpr int kMaxRetransmitRun = 10;
inline constexpr int kWakeProbeTimeoutMs = 4000;
inline constexpr int kDelayedTimerMs = 6000;
inline constexpr int kMaxRetransmitSequences = 64;

enum class PacketType : std::uint16_t {
    Idle        = 0x0000,
    Retransmit  = 0x0001,
    AreYouThere = 0x0003,
    IAmHere     = 0x0004,
    Disconnect  = 0x0005,
    AreYouReady = 0x0006,
    Ping        = 0x0007,
};

inline constexpr std::size_t kLenControl       = 0x10;
inline constexpr std::size_t kLenRetransmitOne = 0x10;
inline constexpr std::size_t kLenPing          = 0x15;
inline constexpr std::size_t kLenOpenClose     = 0x16;
inline constexpr std::size_t kLenRetransmitSet = 0x18;
inline constexpr std::size_t kLenAudioHeader   = 0x18;
inline constexpr std::size_t kLenToken         = 0x40;
inline constexpr std::size_t kLenStatus        = 0x50;
inline constexpr std::size_t kLenLoginReply    = 0x60;
inline constexpr std::size_t kLenLogin         = 0x80;
inline constexpr std::size_t kLenConnInfo      = 0x90;
inline constexpr std::size_t kLenCapabilities  = 0xA8;

inline constexpr std::size_t kHeaderSize = 16;

inline constexpr std::size_t kSerialPayloadOffset = 21;
inline constexpr std::size_t kAudioPayloadOffset = 24;

struct Header {
    std::uint32_t len    = 0;
    std::uint16_t type   = 0;
    std::uint16_t seq    = 0;
    std::uint32_t sentId = 0;
    std::uint32_t rcvdId = 0;
};

[[nodiscard]] Header parseHeader(std::span<const std::uint8_t> pkt);
void writeHeader(std::span<std::uint8_t> out, const Header& h);

[[nodiscard]] std::uint32_t deriveLocalSessionId(std::uint32_t randomSeed,
                                                 std::uint16_t localPort) noexcept;

[[nodiscard]] std::vector<std::uint8_t> buildAreYouThere(std::uint32_t localSid);
[[nodiscard]] std::vector<std::uint8_t> buildAreYouReady(std::uint32_t localSid,
                                                         std::uint32_t remoteSid);
[[nodiscard]] std::vector<std::uint8_t> buildDisconnect(std::uint32_t localSid,
                                                        std::uint32_t remoteSid);
[[nodiscard]] std::vector<std::uint8_t> buildIdle(std::uint32_t localSid,
                                                  std::uint32_t remoteSid,
                                                  std::uint16_t seq);

[[nodiscard]] bool parseIAmHere(std::span<const std::uint8_t> pkt,
                                std::uint32_t& remoteSid);
[[nodiscard]] bool isIAmReady(std::span<const std::uint8_t> pkt);

struct Ping {
    std::uint16_t seq = 0;
    bool isReply = false;
    std::array<std::uint8_t, 4> stamp{};
};

[[nodiscard]] bool isPing(std::span<const std::uint8_t> pkt);
[[nodiscard]] std::optional<Ping> parsePing(std::span<const std::uint8_t> pkt);
[[nodiscard]] std::vector<std::uint8_t> buildPingRequest(std::uint32_t localSid,
                                                         std::uint32_t remoteSid,
                                                         std::uint16_t seq,
                                                         std::array<std::uint8_t, 4> stamp);
[[nodiscard]] std::vector<std::uint8_t> buildPingReply(std::uint32_t localSid,
                                                        std::uint32_t remoteSid,
                                                        const Ping& request);

struct SeqRange {
    std::uint16_t first = 0;
    std::uint16_t last  = 0;
    [[nodiscard]] int count() const noexcept;
};

[[nodiscard]] std::vector<std::uint8_t> buildRetransmitRequest(std::uint32_t localSid,
                                                                std::uint32_t remoteSid,
                                                                std::uint16_t seq);
[[nodiscard]] std::vector<std::uint8_t> buildRetransmitRanges(std::uint32_t localSid,
                                                               std::uint32_t remoteSid,
                                                               std::span<const SeqRange> ranges);
[[nodiscard]] std::vector<SeqRange> parseRetransmitRequest(std::span<const std::uint8_t> pkt);

[[nodiscard]] int compareSeq(std::uint16_t a, std::uint16_t b) noexcept;

[[nodiscard]] std::array<std::uint8_t, 16> encodePasscode(std::string_view s);

enum class AuthKind : std::uint8_t {
    Deauth   = 0x01,
    First    = 0x02,
    Release  = 0x04,
    Renew    = 0x05,
};

using AuthId = std::array<std::uint8_t, 6>;

using RadioId = std::array<std::uint8_t, 16>;

[[nodiscard]] std::vector<std::uint8_t> buildLogin(std::uint32_t localSid,
                                                    std::uint32_t remoteSid,
                                                    std::uint16_t innerSeq,
                                                    std::uint16_t tokenRequestId,
                                                    std::string_view username,
                                                    std::string_view password);

enum class LoginResult { Ok, BadCredentials, Busy, Error, NotALoginReply };
[[nodiscard]] LoginResult parseLoginReply(std::span<const std::uint8_t> pkt, AuthId& authId);

[[nodiscard]] std::vector<std::uint8_t> buildAuth(std::uint32_t localSid,
                                                   std::uint32_t remoteSid,
                                                   std::uint16_t innerSeq,
                                                   const AuthId& authId,
                                                   AuthKind kind);

[[nodiscard]] std::vector<std::uint8_t> buildAuthRelease(std::uint32_t localSid,
                                                          std::uint32_t remoteSid,
                                                          std::uint16_t innerSeq,
                                                          const AuthId& authId,
                                                          const RadioId& radioId);

struct ControlOpReply {
    bool valid = false;
    std::uint8_t op = 0;
    std::uint16_t innerSeq = 0;
    std::uint32_t status = 0;
    AuthId authId{};
};
[[nodiscard]] ControlOpReply parseControlOpReply(std::span<const std::uint8_t> pkt);

[[nodiscard]] std::vector<std::uint8_t> redactControlPacketForLog(std::span<const std::uint8_t> pkt);

enum class AuthReplyResult { NotRenewal, Accepted, Nonzero };
struct AuthReply {
    AuthReplyResult result = AuthReplyResult::NotRenewal;
    std::uint16_t innerSeq = 0;
    std::uint32_t response = 0;
    AuthId authId{};
};
[[nodiscard]] AuthReply parseAuthReply(std::span<const std::uint8_t> pkt);

[[nodiscard]] bool parseCapabilities(std::span<const std::uint8_t> pkt, RadioId& radioId);

[[nodiscard]] std::string radioIdHex(const RadioId& radioId);

[[nodiscard]] std::string parseCapabilitiesName(std::span<const std::uint8_t> pkt);
[[nodiscard]] std::uint8_t parseCapabilitiesCivAddress(std::span<const std::uint8_t> pkt);

enum class StatusKind { None, AuthFailed, Busy, Disconnected, Ok };
[[nodiscard]] StatusKind parseStatus(std::span<const std::uint8_t> pkt);

enum class AudioCodec : std::uint8_t {
    ULaw1ch8   = 1,
    Lpcm1ch8   = 2,
    Lpcm1ch16  = 4,
    Lpcm2ch16  = 16,
    Opus1ch    = 64,
    Adpcm1ch   = 128,
};

struct StreamRequest {
    std::uint32_t localSid  = 0;
    std::uint32_t remoteSid = 0;
    std::uint16_t innerSeq  = 0;
    AuthId  authId{};
    RadioId radioId{};
    std::string radioName;
    std::string username;
    AudioCodec rxCodec = AudioCodec::Lpcm1ch16;
    AudioCodec txCodec = AudioCodec::Lpcm1ch16;
    std::uint32_t sampleRateHz = 48000;
    std::uint16_t civLocalPort   = kSerialPort;
    std::uint16_t audioLocalPort = kAudioPort;
    std::uint16_t txBufferMs = 300;
    bool enableTx = true;
};

[[nodiscard]] std::vector<std::uint8_t> buildStreamRequest(const StreamRequest& req);

struct StreamGrant {
    bool granted = false;
    std::string deviceName;
    std::uint32_t remoteSid = 0;
    std::uint32_t localSid  = 0;
    AuthId authId{};
};
[[nodiscard]] StreamGrant parseStreamGrant(std::span<const std::uint8_t> pkt);

enum class ConnectionUsageKind { Invalid, Busy, Available };
struct ConnectionUsage {
    ConnectionUsageKind kind = ConnectionUsageKind::Invalid;
    std::uint32_t remoteSid = 0;
    std::uint32_t localSid = 0;
    AuthId authId{};
    RadioId radioId{};
};
[[nodiscard]] ConnectionUsage parseConnectionUsage(std::span<const std::uint8_t> pkt);

[[nodiscard]] std::vector<std::uint8_t> buildSerialOpen(std::uint32_t localSid,
                                                         std::uint32_t remoteSid,
                                                         std::uint16_t sendSeq,
                                                         bool open);

[[nodiscard]] std::vector<std::uint8_t> buildSerialRestart(std::uint32_t localSid,
                                                            std::uint32_t remoteSid,
                                                            std::uint16_t sendSeq);

[[nodiscard]] std::vector<std::uint8_t> buildSerialData(std::uint32_t localSid,
                                                         std::uint32_t remoteSid,
                                                         std::uint16_t headerSeq,
                                                         std::uint16_t sendSeq,
                                                         std::span<const std::uint8_t> civFrame);

[[nodiscard]] bool isSerialData(std::span<const std::uint8_t> pkt);
[[nodiscard]] std::span<const std::uint8_t> serialPayload(std::span<const std::uint8_t> pkt);

inline constexpr int         kAudioFrameMs      = 20;
inline constexpr int         kAudioSampleBytes  = 2;
inline constexpr std::uint32_t kAudioRateHz     = 48000;
inline constexpr std::size_t kAudioFrameBytes =
    static_cast<std::size_t>(kAudioRateHz) * kAudioSampleBytes * kAudioFrameMs / 1000;

inline constexpr std::size_t kAudioSplitLarge = 1364;
inline constexpr std::size_t kAudioSplitSmall = kAudioFrameBytes - kAudioSplitLarge;
static_assert(kAudioFrameBytes == 1920,
              "The 1364/556 split is sized for a 20 ms frame at 48 kHz mono s16. "
              "Changing the rate or the frame duration requires re-deriving the "
              "packet split — see IcomAudio's TxPacketizer.");

[[nodiscard]] std::vector<std::uint8_t> buildAudio(std::uint32_t localSid,
                                                    std::uint32_t remoteSid,
                                                    std::uint16_t headerSeq,
                                                    std::uint16_t audioSeq,
                                                    std::span<const std::uint8_t> pcm);

[[nodiscard]] bool isAudioData(std::span<const std::uint8_t> pkt);
[[nodiscard]] std::span<const std::uint8_t> audioPayload(std::span<const std::uint8_t> pkt);

}
