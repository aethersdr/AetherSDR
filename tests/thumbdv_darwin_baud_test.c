/* Copyright (C) 2026 AetherSDR contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ftd2xx.h"
#include <IOKit/serial/ioss.h>

#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

enum { serial_fd = 42 };
static struct termios attributes;
static unsigned int effective_baud;
static unsigned int ioctl_calls;
static bool fail_ioctl;

int __wrap_open(const char* path, int flags, ...)
{
    (void)flags;
    assert(strcmp(path, "/in-memory-tty") == 0);
    memset(&attributes, 0, sizeof(attributes));
    effective_baud = 0U;
    return serial_fd;
}

int __wrap_close(int fd)
{
    assert(fd == serial_fd);
    return 0;
}

int __wrap_tcgetattr(int fd, struct termios* destination)
{
    assert(fd == serial_fd);
    *destination = attributes;
    return 0;
}

int __wrap_tcsetattr(int fd, int how, const struct termios* source)
{
    assert(fd == serial_fd && how == TCSANOW);
    attributes = *source;
    const speed_t speed = cfgetospeed(source);
    assert(speed == B230400 || speed == B9600);
    effective_baud = speed == B230400 ? 230400U : 9600U;
    return 0;
}

int __wrap_tcflush(int fd, int how)
{
    assert(fd == serial_fd && how == TCIOFLUSH);
    return 0;
}

int __wrap_ioctl(int fd, unsigned long request, ...)
{
    assert(fd == serial_fd && request == IOSSIOSPEED);
    ++ioctl_calls;
    if (fail_ioctl) {
        errno = EIO;
        return -1;
    }
    va_list args;
    va_start(args, request);
    effective_baud = (unsigned int)*va_arg(args, speed_t*);
    va_end(args);
    return 0;
}

int main(void)
{
    FT_HANDLE handle = NULL;
    assert(FT_OpenEx("/in-memory-tty", FT_OPEN_BY_SERIAL_NUMBER, &handle) == FT_OK);
    assert(FT_SetBaudRate(handle, 460800) == FT_OK);
    assert(effective_baud == 460800U);
    assert(FT_SetDataCharacteristics(handle, FT_BITS_8, FT_STOP_BITS_1, FT_PARITY_NONE) == FT_OK);
    assert(effective_baud == 460800U);
    assert((attributes.c_cflag & CSIZE) == CS8);
    assert((attributes.c_cflag & (PARENB | CSTOPB)) == 0);
    assert(FT_SetTimeouts(handle, 100, 0) == FT_OK);
    assert(effective_baud == 460800U);
    assert(attributes.c_cc[VMIN] == 0 && attributes.c_cc[VTIME] == 1);
    assert(FT_SetFlowControl(handle, FT_FLOW_RTS_CTS, 0, 0) == FT_OK);
    assert(effective_baud == 460800U);
    assert((attributes.c_cflag & CRTSCTS) == CRTSCTS);

    fail_ioctl = true;
    assert(FT_SetFlowControl(handle, FT_FLOW_NONE, 0, 0) == FT_IO_ERROR);
    assert(strstr(AetherSerial_GetLastError(), "IOSSIOSPEED") != NULL);
    fail_ioctl = false;
    assert(FT_SetFlowControl(handle, FT_FLOW_NONE, 0, 0) == FT_OK);
    assert(effective_baud == 460800U);
    assert((attributes.c_cflag & CRTSCTS) == 0);

    assert(FT_SetBaudRate(handle, 230400) == FT_OK);
    const unsigned int calls_at_standard_baud = ioctl_calls;
    assert(FT_SetDataCharacteristics(handle, FT_BITS_8, FT_STOP_BITS_1, FT_PARITY_NONE) == FT_OK);
    assert(FT_SetTimeouts(handle, 0, 0) == FT_OK);
    assert(FT_SetFlowControl(handle, FT_FLOW_NONE, 0, 0) == FT_OK);
    assert(effective_baud == 230400U);
    assert(attributes.c_cc[VMIN] == 0 && attributes.c_cc[VTIME] == 0);
    assert((attributes.c_cflag & CRTSCTS) == 0);
    assert(ioctl_calls == calls_at_standard_baud);
    assert(FT_Close(handle) == FT_OK);

    assert(FT_OpenEx("/in-memory-tty", FT_OPEN_BY_SERIAL_NUMBER, &handle) == FT_OK);
    assert(FT_SetBaudRate(handle, 230400) == FT_OK);
    assert(FT_SetFlowControl(handle, FT_FLOW_NONE, 0, 0) == FT_OK);
    assert(effective_baud == 230400U);
    assert(FT_Close(handle) == FT_OK);

    puts("ThumbDV Darwin baud checks passed.");
    return 0;
}
