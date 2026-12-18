// SPDX-License-Identifier: GPL-3.0-or-later
#include <errno.h>
#include <poll.h>
#include <unistd.h>

static unsigned char frame[] = { 0x61, 0x00, 0x01, 0x00, 0x33 };
static int writes;
static int waits;

static ssize_t acceptPrefix(int fd, const void* data, size_t count)
{
    ++writes;
    if (fd == 42 && writes == 1 && data == frame && count == sizeof(frame)) {
        return 2;
    }
    if (fd == 42 && writes == 2 && data == frame + 2 && count == sizeof(frame) - 2) {
        errno = EAGAIN;
        return -1;
    }
    errno = EIO;
    return -1;
}

static int hangUp(struct pollfd* fds, nfds_t count, int timeout)
{
    if (count == 1 && fds[0].fd == 42 && fds[0].events == POLLOUT && timeout == 1000) {
        ++waits;
    }
    fds[0].revents = POLLHUP;
    return 1;
}

// Substitute only this translation unit's POSIX calls. No device is opened.
#define write acceptPrefix
#define poll hangUp
#include "aether_serial_compat.c"
#undef poll
#undef write

int main(void)
{
    AetherSerialHandle serial = { .fd = 42 };
    DWORD written = 0;
    const FT_STATUS status = FT_Write(&serial, frame, sizeof(frame), &written);
    if (status != FT_IO_ERROR || written != 2 || writes != 2 || waits != 1) {
        fprintf(stderr, "status=%lu written=%lu writes=%d waits=%d\n",
                (unsigned long)status, (unsigned long)written, writes, waits);
        return 1;
    }
    return 0;
}
