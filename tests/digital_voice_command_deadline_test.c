/* Copyright (C) 2026 AetherSDR contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "SmartSDR_Interface/smartsdr_dsp_api.h"
#include "SmartSDR_Interface/status_processor.h"
#include "SmartSDR_Interface/traffic_cop.h"
#include "SmartSDR_Interface/utils.h"
#include "SmartSDR_Interface/vita_output.h"

#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

static const struct timespec command_start = { 100, 750000000L };
static struct timespec response_at;
static struct timespec observed_deadline;
static unsigned int clock_reads;
static unsigned int wait_count;
static uint32 sent_sequence;
static BOOL interrupt_first_wait;
static BOOL fail_clock;

time_t __wrap_time(time_t* seconds)
{
    if (seconds != NULL) {
        *seconds = command_start.tv_sec;
    }
    return command_start.tv_sec;
}

int __wrap_clock_gettime(clockid_t clock_id, struct timespec* now)
{
    assert(clock_id == CLOCK_REALTIME);
    ++clock_reads;
    if (fail_clock) {
        errno = EIO;
        return -1;
    }
    *now = command_start;
    return 0;
}

ssize_t __wrap_send(int socket_fd, const void* buffer, size_t length, int flags)
{
    (void)socket_fd;
    (void)flags;
    char command[64];
    assert(length < sizeof(command));
    memcpy(command, buffer, length);
    command[length] = '\0';

    unsigned int sequence = 0U;
    char command_name[16];
    assert(sscanf(command, "C%u|%15s", &sequence, command_name) == 2);
    assert(strcmp(command_name, "ping") == 0);
    sent_sequence = sequence;
    return (ssize_t)length;
}

int __wrap_sem_timedwait(sem_t* sem, const struct timespec* deadline)
{
    if (++wait_count == 1U) {
        observed_deadline = *deadline;
        if (interrupt_first_wait) {
            errno = EINTR;
            return -1;
        }
    } else {
        assert(wait_count == 2U && interrupt_first_wait);
        assert(deadline->tv_sec == observed_deadline.tv_sec);
        assert(deadline->tv_nsec == observed_deadline.tv_nsec);
    }

    if (response_at.tv_sec < deadline->tv_sec ||
        (response_at.tv_sec == deadline->tv_sec && response_at.tv_nsec < deadline->tv_nsec)) {
        tc_commandList_respond(sent_sequence, "0|ready");
        return sem_trywait(sem);
    }
    errno = ETIMEDOUT;
    return -1;
}

uint32 register_mode(void)
{
    abort();
}

void status_processor(char* message)
{
    (void)message;
    abort();
}

void vita_output_Init(const char* ip)
{
    (void)ip;
    abort();
}

static void check_command(struct timespec reply_time, BOOL interrupt_wait,
                          BOOL clock_error, BOOL expect_reply)
{
    response_at = reply_time;
    interrupt_first_wait = interrupt_wait;
    fail_clock = clock_error;
    wait_count = 0U;
    clock_reads = 0U;
    sent_sequence = 0U;

    char* response = NULL;
    const uint32 result = tc_sendSmartSDRcommand("ping", TRUE, &response);
    assert(sent_sequence != 0U);
    if (expect_reply) {
        assert(result == SUCCESS);
        assert(response != NULL && strcmp(response, "0|ready") == 0);
    } else {
        assert(result == SL_ERROR_BASE);
        assert(response == NULL);
    }
    free(response);

    assert(clock_reads == 1U);
    if (clock_error) {
        assert(wait_count == 0U);
        return;
    }
    assert(wait_count == (interrupt_wait ? 2U : 1U));
    assert(observed_deadline.tv_sec == command_start.tv_sec + 5);
    assert(observed_deadline.tv_nsec == command_start.tv_nsec);
}

int main(void)
{
    lock_printf_init();
    lock_malloc_init();
    // A missing host initializes the command list without starting I/O.
    tc_Init(NULL, NULL);

    check_command((struct timespec){ 105, 749000000L }, TRUE, FALSE, TRUE);
    check_command((struct timespec){ 105, 751000000L }, FALSE, FALSE, FALSE);
    check_command((struct timespec){ 104, 0 }, FALSE, TRUE, FALSE);
    check_command((struct timespec){ 104, 0 }, FALSE, FALSE, TRUE);
    return 0;
}
