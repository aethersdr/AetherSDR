#pragma once

#define SERIAL_LINE_FAKE_EXPORT __attribute__((visibility("default")))

namespace SerialLineFake {

enum class Supply { Dtr, Rts };

SERIAL_LINE_FAKE_EXPORT void powerDown();
SERIAL_LINE_FAKE_EXPORT void wireFootSwitch(Supply supply, int inputLagMs);
SERIAL_LINE_FAKE_EXPORT void setFootSwitch(bool pressed);
SERIAL_LINE_FAKE_EXPORT bool dtr();
SERIAL_LINE_FAKE_EXPORT bool rts();

} // namespace SerialLineFake
