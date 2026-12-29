#include "serial_line_fake.h"

#include <chrono>
#include <cstdarg>
#include <mutex>

#include <sys/ioctl.h>
#include <termios.h>

#ifndef __APPLE__
#include <dlfcn.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;

struct Lines {
    std::mutex mutex;
    int outputs{0};
    Clock::time_point supplyMovedAt{};
    int supplyBit{TIOCM_DTR};
    std::chrono::milliseconds inputLag{0};
    bool pressed{false};
};

Lines& lines()
{
    static Lines state;
    return state;
}

void setOutputs(Lines& state, int outputs)
{
    outputs &= TIOCM_DTR | TIOCM_RTS;
    if (((outputs ^ state.outputs) & state.supplyBit) != 0) {
        state.supplyMovedAt = Clock::now();
    }
    state.outputs = outputs;
}

bool handleModemLines(unsigned long request, void* argument)
{
    if (request != TIOCMGET && request != TIOCMBIS && request != TIOCMBIC
        && request != TIOCMSET) {
        return false;
    }
    Lines& state = lines();
    const std::lock_guard<std::mutex> lock(state.mutex);
    int& bits = *static_cast<int*>(argument);
    if (request == TIOCMBIS) {
        setOutputs(state, state.outputs | bits);
    } else if (request == TIOCMBIC) {
        setOutputs(state, state.outputs & ~bits);
    } else if (request == TIOCMSET) {
        setOutputs(state, bits);
    } else {
        const bool level = (state.outputs & state.supplyBit) != 0;
        const bool settled = Clock::now() - state.supplyMovedAt >= state.inputLag;
        bits = state.outputs;
        if (state.pressed && (settled ? level : !level)) {
            bits |= TIOCM_CTS;
        }
    }
    return true;
}

} // namespace

#ifdef __APPLE__
static int fakeIoctl(int fd, unsigned long request, ...)
{
    va_list arguments;
    va_start(arguments, request);
    void* const argument = va_arg(arguments, void*);
    va_end(arguments);
    return handleModemLines(request, argument) ? 0 : ::ioctl(fd, request, argument);
}

struct Interpose {
    int (*replacement)(int, unsigned long, ...);
    int (*original)(int, unsigned long, ...);
};

__attribute__((used, section("__DATA,__interpose")))
static const Interpose kInterposeIoctl{&fakeIoctl, &::ioctl};
#else
extern "C" SERIAL_LINE_FAKE_EXPORT int ioctl(int fd, unsigned long request, ...) noexcept
{
    va_list arguments;
    va_start(arguments, request);
    void* const argument = va_arg(arguments, void*);
    va_end(arguments);
    if (handleModemLines(request, argument)) {
        return 0;
    }
    using Ioctl = int (*)(int, unsigned long, ...);
    static const Ioctl next = reinterpret_cast<Ioctl>(::dlsym(RTLD_NEXT, "ioctl"));
    return next(fd, request, argument);
}
#endif

namespace SerialLineFake {

void powerDown()
{
    Lines& state = lines();
    const std::lock_guard<std::mutex> lock(state.mutex);
    state.outputs = 0;
    state.supplyMovedAt = {};
    state.pressed = false;
}

void wireFootSwitch(Supply supply, int inputLagMs)
{
    Lines& state = lines();
    const std::lock_guard<std::mutex> lock(state.mutex);
    state.supplyBit = supply == Supply::Dtr ? TIOCM_DTR : TIOCM_RTS;
    state.inputLag = std::chrono::milliseconds(inputLagMs);
}

void setFootSwitch(bool pressed)
{
    Lines& state = lines();
    const std::lock_guard<std::mutex> lock(state.mutex);
    state.pressed = pressed;
}

bool dtr()
{
    Lines& state = lines();
    const std::lock_guard<std::mutex> lock(state.mutex);
    return (state.outputs & TIOCM_DTR) != 0;
}

bool rts()
{
    Lines& state = lines();
    const std::lock_guard<std::mutex> lock(state.mutex);
    return (state.outputs & TIOCM_RTS) != 0;
}

} // namespace SerialLineFake
