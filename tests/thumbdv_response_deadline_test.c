/* Copyright (C) 2026 AetherSDR contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "thumbDV.h"
#include "utils.h"

#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static char fake_handle;
static unsigned int elapsed_us;
static unsigned int header_at;
static unsigned int payload_at;
static unsigned int payload_read_delay;
static unsigned int poll_delay;
static unsigned int reads;
static unsigned int clock_calls;
static unsigned int fail_clock_call;
static unsigned int status_calls;
static const unsigned int response_limit_us = 100000;

void sched_waveform_setHandle(FT_HANDLE* handle)
{
    (void)handle;
}

int __wrap_clock_gettime(clockid_t clock, struct timespec* now)
{
    assert(clock == CLOCK_MONOTONIC);
    if (++clock_calls == fail_clock_call) {
        errno = EIO;
        return -1;
    }
    // Start near a second boundary to exercise deadline normalization.
    const unsigned int epoch_us = 980000 + elapsed_us;
    now->tv_sec = 7 + epoch_us / 1000000;
    now->tv_nsec = (long)(epoch_us % 1000000) * 1000L;
    return 0;
}

int __wrap_usleep(useconds_t duration)
{
    (void)duration;
    elapsed_us += poll_delay;
    assert(elapsed_us < 500000);
    return 0;
}

FT_STATUS __wrap_FT_GetStatus(FT_HANDLE handle, DWORD* rx, DWORD* tx, DWORD* events)
{
    assert(handle == &fake_handle);
    ++status_calls;
    *rx = reads == 0
        ? (elapsed_us >= header_at ? 4U : 0U)
        : (elapsed_us >= payload_at ? 1U : 0U);
    if (tx != NULL) {
        *tx = 0;
    }
    if (events != NULL) {
        *events = 0;
    }
    return FT_OK;
}

FT_STATUS __wrap_FT_Read(FT_HANDLE handle, void* buffer, DWORD length, DWORD* received)
{
    static const unsigned char reply_header[] = {0x61, 0, 1, 0};
    assert(handle == &fake_handle);
    if (reads++ == 0) {
        assert(length == sizeof(reply_header) && elapsed_us >= header_at);
        memcpy(buffer, reply_header, sizeof(reply_header));
    } else {
        assert(reads == 2 && length == 1 && elapsed_us >= payload_at);
        elapsed_us += payload_read_delay;
        *(unsigned char*)buffer = 0x39;
    }
    *received = length;
    return FT_OK;
}

static void reset_fixture(unsigned int header, unsigned int payload)
{
    elapsed_us = 0;
    header_at = header;
    payload_at = payload;
    payload_read_delay = 0;
    poll_delay = 100;
    reads = 0;
    clock_calls = 0;
    fail_clock_call = 0;
    status_calls = 0;
}

int main(void)
{
    lock_printf_init();
    lock_malloc_init();

    reset_fixture(60000, response_limit_us - 100);
    assert(thumbDV_processSerial(&fake_handle) == FT_OK);
    assert(reads == 2 && elapsed_us == response_limit_us - 100);

    reset_fixture(60000, response_limit_us + 100);
    assert(thumbDV_processSerial(&fake_handle) == FT_OTHER_ERROR);
    assert(reads == 1 && elapsed_us == response_limit_us);
    assert(strstr(thumbDV_lastError(), "complete DV3000 packet") != NULL);

    reset_fixture(60000, response_limit_us);
    assert(thumbDV_processSerial(&fake_handle) == FT_OTHER_ERROR);
    assert(reads == 1);

    reset_fixture(response_limit_us + 1, response_limit_us + 2);
    poll_delay = 26000;
    assert(thumbDV_processSerial(&fake_handle) == FT_OTHER_ERROR);
    assert(reads == 0 && elapsed_us == 104000);
    assert(strstr(thumbDV_lastError(), "DV3000 packet header") != NULL);

    reset_fixture(60000, response_limit_us - 100);
    payload_read_delay = 200;
    assert(thumbDV_processSerial(&fake_handle) == FT_OTHER_ERROR);
    assert(reads == 2 && elapsed_us == response_limit_us + 100);

    reset_fixture(0, 0);
    fail_clock_call = 1;
    assert(thumbDV_processSerial(&fake_handle) == FT_OTHER_ERROR);
    assert(reads == 0 && status_calls == 0);
    assert(strstr(thumbDV_lastError(), "response clock") != NULL);

    reset_fixture(100, 200);
    fail_clock_call = 3;
    assert(thumbDV_processSerial(&fake_handle) == FT_OTHER_ERROR);
    assert(reads == 0);
    assert(strstr(thumbDV_lastError(), "response clock") != NULL);

    reset_fixture(0, 0);
    assert(thumbDV_processSerial(&fake_handle) == FT_OK);
    assert(reads == 2);

    puts("ThumbDV complete response deadline checks passed.");
    return 0;
}
