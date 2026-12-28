#include "core/OmPowerProtocol.h"

#include <array>
#include <cstdio>

using namespace AetherSDR::OmPower;

int main()
{
    struct Expected { unsigned byte; EventKind kind; };
    constexpr std::array<Expected, 8> codes{{
        {0x57, EventKind::WarmingUp}, {0x5a, EventKind::StandbyUnavailable},
        {0x53, EventKind::StandbyReady}, {0x4f, EventKind::Operate},
        {0x54, EventKind::FatalFault}, {0x47, EventKind::ResetAcknowledged},
        {0x3e, EventKind::PowerOnAcknowledged}, {0x3c, EventKind::PowerOffAcknowledged}
    }};
    int failures = 0;
    for (unsigned byte = 0; byte < 256; ++byte) {
        const auto actual = decodeByte(static_cast<std::uint8_t>(byte));
        std::optional<Event> expected;
        if (byte >= 0x80) {
            expected = Event{EventKind::PowerSample, static_cast<std::uint8_t>(byte - 0x80)};
        } else if (byte >= 0x30 && byte <= 0x38) {
            expected = Event{EventKind::FaultCode, static_cast<std::uint8_t>(byte - 0x30)};
        } else {
            for (const auto& code : codes) {
                if (code.byte == byte) expected = Event{code.kind};
            }
        }
        if (actual.has_value() != expected.has_value() ||
            (actual && expected && (actual->kind != expected->kind || actual->value != expected->value))) {
            std::printf("[FAIL] byte 0x%02X\n", byte);
            ++failures;
        }
    }
    for (const auto& test : std::array<Expected, 4>{{{0x80, EventKind::PowerSample}, {0xff, EventKind::PowerSample}, {0x30, EventKind::FaultCode}, {0x38, EventKind::FaultCode}}}) {
        const auto actual = decodeByte(static_cast<std::uint8_t>(test.byte));
        const unsigned expected = test.byte == 0xff ? 127 : test.byte == 0x38 ? 8 : 0;
        if (!actual || actual->kind != test.kind || actual->value != expected) ++failures;
    }
    std::printf("Checked 256 byte values and literal manual anchors; %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
