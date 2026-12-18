#pragma once

#include <sys/ioctl.h>
#include <termios.h>

/* Darwin exposes B230400 but needs IOSSIOSPEED for 460800. */
#undef B460800
#define IOSSIOSPEED _IOW('T', 2, speed_t)
