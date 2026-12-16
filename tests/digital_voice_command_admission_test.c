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

static BOOL fail_allocation;
static BOOL fail_semaphore;
static BOOL expect_reply;
static unsigned int sends;
static unsigned int allocations;
static unsigned int semaphore_attempts;
static unsigned int semaphore_destroys;

void* __real_safe_malloc(size_t size);
int __real_sem_init(sem_t* sem, int pshared, unsigned int value);
int __real_sem_destroy(sem_t* sem);

void* __wrap_safe_malloc(size_t size)
{
    ++allocations;
    return fail_allocation ? NULL : __real_safe_malloc(size);
}

int __wrap_sem_init(sem_t* sem, int pshared, unsigned int value)
{
    ++semaphore_attempts;
    if (fail_semaphore) {
        errno = ENOSPC;
        return -1;
    }
    return __real_sem_init(sem, pshared, value);
}

int __wrap_sem_destroy(sem_t* sem)
{
    ++semaphore_destroys;
    return __real_sem_destroy(sem);
}

ssize_t __wrap_send(int fd, const void* buffer, size_t length, int flags)
{
    (void)fd;
    (void)flags;
    ++sends;
    char command[64];
    assert(length < sizeof(command));
    memcpy(command, buffer, length);
    command[length] = '\0';
    unsigned int sequence = 0U;
    int body = 0;
    assert(sscanf(command, "C%u|%n", &sequence, &body) == 1);
    assert(body > 0 && strcmp(command + body, "ping\n") == 0);
    assert(sequence != 0U);
    if (expect_reply) {
        assert(!fail_allocation && !fail_semaphore);
        tc_commandList_respond(sequence, "0|ready");
    }
    return (ssize_t)length;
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

int main(void)
{
    lock_printf_init();
    lock_malloc_init();
    tc_Init(NULL, NULL);
    allocations = 0U;

    expect_reply = TRUE;
    fail_semaphore = TRUE;
    char* response = NULL;
    assert(tc_sendSmartSDRcommand("ping", TRUE, &response) == SL_ERROR_BASE);
    assert(response == NULL && sends == 0U);
    assert(allocations == 1U);
    assert(semaphore_attempts == 1U && semaphore_destroys == 0U);

    fail_semaphore = FALSE;
    fail_allocation = TRUE;
    assert(tc_sendSmartSDRcommand("ping", TRUE, &response) == SL_OUT_OF_MEMORY);
    assert(response == NULL && sends == 0U);
    assert(allocations == 2U);
    assert(semaphore_attempts == 1U && semaphore_destroys == 0U);

    expect_reply = FALSE;
    assert(tc_sendSmartSDRcommand("ping", FALSE, &response) == SUCCESS);
    assert(response == NULL && sends == 1U && allocations == 2U);

    fail_allocation = FALSE;
    expect_reply = TRUE;
    assert(tc_sendSmartSDRcommand("ping", TRUE, &response) == SUCCESS);
    assert(response != NULL && strcmp(response, "0|ready") == 0);
    assert(sends == 2U);
    assert(semaphore_attempts == 2U && semaphore_destroys == 1U);
    free(response);

    puts("D-STAR command admission tests passed.");
    return 0;
}
