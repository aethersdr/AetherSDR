/* Copyright (C) 2026 AetherSDR contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "thumbDV.h"
#include "utils.h"

#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern BOOL _connectThreadAbort;

typedef enum {
    FailSemaphore,
    FailReader,
    FailMonitor,
    Reconnect,
    RuntimeReset
} WorkerCase;

static WorkerCase scenario;
static unsigned int creates;
static unsigned int joins;
static unsigned int opens;
static unsigned int closes;
static unsigned int publications;
static unsigned int connected_messages;
static unsigned int one_second_waits;
static unsigned int disconnected;
static FT_HANDLE connection_handle;
static FT_HANDLE published_handle;
static char handles[3];
static void *(*monitor_start)(void *);
static void *monitor_arg;
static void *(*reader_start)(void *);
static void *reader_arg;
static BOOL output_at_line_start = TRUE;
static BOOL reset_reported;
static unsigned char frame[32];
static DWORD frame_size;
static DWORD frame_offset;

static void check_open_handle(FT_HANDLE handle)
{
    assert(opens > 0 && handle == &handles[opens - 1]);
}

FT_STATUS FT_CreateDeviceInfoList(DWORD *devices)
{
    *devices = 1;
    return FT_OK;
}

FT_STATUS FT_GetDeviceInfoList(FT_DEVICE_LIST_INFO_NODE *device, DWORD *devices)
{
    assert(*devices == 1);
    memset(device, 0, sizeof(*device));
    return FT_OK;
}

FT_STATUS FT_OpenEx(void *descriptor, DWORD flags, FT_HANDLE *handle)
{
    (void)descriptor;
    assert(flags == FT_OPEN_BY_SERIAL_NUMBER && opens < sizeof(handles));
    *handle = &handles[opens++];
    return FT_OK;
}

FT_STATUS FT_Close(FT_HANDLE handle)
{
    check_open_handle(handle);
    assert(handle != published_handle);
    ++closes;
    return FT_OK;
}

FT_STATUS FT_SetBaudRate(FT_HANDLE handle, ULONG baud)
{
    check_open_handle(handle);
    assert(baud == FT_BAUD_460800);
    return FT_OK;
}

FT_STATUS FT_SetDataCharacteristics(FT_HANDLE handle, UCHAR bits, UCHAR stop, UCHAR parity)
{
    check_open_handle(handle);
    assert(bits == FT_BITS_8 && stop == FT_STOP_BITS_1 && parity == FT_PARITY_NONE);
    return FT_OK;
}

FT_STATUS FT_SetTimeouts(FT_HANDLE handle, ULONG read_timeout, ULONG write_timeout)
{
    check_open_handle(handle);
    assert(read_timeout == 0 && write_timeout == 0);
    return FT_OK;
}

FT_STATUS FT_SetFlowControl(FT_HANDLE handle, USHORT flow, UCHAR xon, UCHAR xoff)
{
    check_open_handle(handle);
    assert(flow == FT_FLOW_RTS_CTS && xon == 0 && xoff == 0);
    return FT_OK;
}

FT_STATUS FT_SetLatencyTimer(FT_HANDLE handle, UCHAR timer)
{
    check_open_handle(handle);
    assert(timer > 0);
    return FT_OK;
}

FT_STATUS FT_SetRts(FT_HANDLE handle)
{
    check_open_handle(handle);
    return FT_OK;
}

FT_STATUS FT_ClrRts(FT_HANDLE handle)
{
    check_open_handle(handle);
    return FT_OK;
}

const char *AetherSerial_GetLastError(void)
{
    return "fixture: serial device disconnected";
}

void AetherSerial_ClearLastError(void)
{
}

FT_STATUS FT_Write(FT_HANDLE handle, void *buffer, DWORD count, DWORD *written)
{
    check_open_handle(handle);
    assert(count >= 5 && frame_offset == frame_size);
    const unsigned char *request = buffer;
    assert(request[0] == 0x61);
    if (scenario == RuntimeReset && request[3] == 1) {
        // The device restarts instead of decoding the AMBE frame.
        const unsigned char ready[] = {0x61, 0, 1, 0, 0x39};
        memcpy(frame, ready, sizeof(ready));
        frame_size = sizeof(ready);
        frame_offset = 0;
        *written = count;
        return FT_OK;
    }
    assert(request[3] == 0);
    unsigned char ack[] = {request[4], 0};
    const unsigned char reset[] = {0x39};
    const unsigned char product[] = {0x30, 'A', 'M', 'B', 'E', '3', '0', '0', '0', 'R', 0};
    const unsigned char version[] = {0x31, 'V', '1', 0};
    const unsigned char config[] = {0x37, 1, 2, 3};
    const unsigned char *payload = ack;
    size_t length = sizeof(ack);
    switch (request[4]) {
    case 0x33:
        payload = reset;
        length = sizeof(reset);
        break;
    case 0x30:
        payload = product;
        length = sizeof(product);
        break;
    case 0x31:
        payload = version;
        length = sizeof(version);
        break;
    case 0x37:
        payload = config;
        length = sizeof(config);
        break;
    default:
        break;
    }
    frame[0] = 0x61;
    frame[1] = 0;
    frame[2] = (unsigned char)length;
    frame[3] = 0;
    memcpy(frame + 4, payload, length);
    frame_size = 4 + (DWORD)length;
    frame_offset = 0;
    *written = count;
    return FT_OK;
}

FT_STATUS FT_GetStatus(FT_HANDLE handle, DWORD *rx, DWORD *tx, DWORD *event)
{
    check_open_handle(handle);
    if (scenario == Reconnect && handle == &handles[0] && one_second_waits && !disconnected) {
        disconnected = 1;
        return FT_IO_ERROR;
    }

    *rx = frame_size - frame_offset;
    if (tx) {
        *tx = 0;
    }
    if (event) {
        *event = 0;
    }
    return FT_OK;
}

FT_STATUS FT_Read(FT_HANDLE handle, void *buffer, DWORD count, DWORD *received)
{
    check_open_handle(handle);
    assert(count <= frame_size - frame_offset);
    memcpy(buffer, frame + frame_offset, count);
    frame_offset += count;
    *received = count;
    return FT_OK;
}

void sched_waveform_setHandle(FT_HANDLE *handle)
{
    published_handle = *handle;
    if (published_handle != NULL && ++publications == 2) {
        // Leave the monitor after its first attempted recovery.
        _connectThreadAbort = TRUE;
    }
}

void __wrap_output(const char *format, ...)
{
    if (strcmp(format, "AETHER_DV_DEVICE state=connected\n") == 0) {
        ++connected_messages;
    }
    char text[1024];
    va_list args;
    va_start(args, format);
    const int length = vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    assert(length >= 0 && (size_t)length < sizeof(text));
    // AetherSDR matches this status at the start of a line.
    if (strncmp(text, "AETHER_DV_DEVICE state=disconnected", 35) == 0
            && output_at_line_start && strstr(text, "reset during operation") != NULL) {
        reset_reported = TRUE;
    }
    if (length > 0) {
        output_at_line_start = text[length - 1] == '\n';
    }
    fputs(text, stdout);
}

int __real_sem_init(sem_t *sem, int shared, unsigned int value);
int __wrap_sem_init(sem_t *sem, int shared, unsigned int value)
{
    if (scenario == FailSemaphore) {
        errno = ENOSPC;
        return -1;
    }
    return __real_sem_init(sem, shared, value);
}

int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                          void *(*start)(void *), void *arg)
{
    (void)attr;
    ++creates;
    if ((scenario == FailReader && creates == 1)
            || (scenario == FailMonitor && creates == 2)
            || (scenario == Reconnect && creates == 3)) {
        return EAGAIN;
    }
    if (creates == 1) {
        reader_start = start;
        reader_arg = arg;
    }
    if (arg == &connection_handle && monitor_start == NULL) {
        monitor_start = start;
        monitor_arg = arg;
    }
    *thread = (pthread_t)creates;
    return 0;
}

int __wrap_pthread_join(pthread_t thread, void **result)
{
    assert(thread != 0 && result == NULL);
    ++joins;
    return 0;
}

int __wrap_pthread_setschedparam(pthread_t thread, int policy, const struct sched_param *param)
{
    (void)thread;
    (void)policy;
    (void)param;
    return 0;
}

int __wrap_usleep(useconds_t duration)
{
    if (duration == 1000000) {
        ++one_second_waits;
        if (scenario == RuntimeReset && one_second_waits == 1) {
            unsigned char ambe[9] = {0};
            thumbDV_decode(connection_handle, ambe, sizeof(ambe));
            reader_start(reader_arg);
        }
    }
    return 0;
}

_Noreturn void __real_exit(int status);
_Noreturn void __wrap_exit(int status)
{
    if (scenario == Reconnect || scenario == RuntimeReset) {
        __real_exit(EXIT_FAILURE);
    }
    fprintf(stdout, "startup case %d: exit=%d, opens=%u, closes=%u, worker starts=%u, joins=%u, publications=%u\n",
            scenario, status, opens, closes, creates, joins, publications);
    const BOOL stopped = status == 3 && !publications && !connected_messages && !connection_handle;
    const BOOL correct_cleanup = (scenario == FailSemaphore && !opens && !creates)
        || (scenario == FailReader && opens == 1 && closes == 1 && creates == 1 && !joins)
        || (scenario == FailMonitor && opens == 1 && closes == 1 && creates == 2 && joins == 1);
    __real_exit(stopped && correct_cleanup ? EXIT_SUCCESS : EXIT_FAILURE);
}

static int run_case(WorkerCase test_case)
{
    scenario = test_case;
    setenv("AETHER_DV_FAIL_FAST", "1", 1);
    lock_printf_init();
    lock_malloc_init();
    thumbDV_init(&connection_handle);
    if ((scenario != Reconnect && scenario != RuntimeReset) || monitor_start == NULL) {
        fprintf(stderr, "startup case %d returned after failure: opens=%u, closes=%u, worker starts=%u, publications=%u\n",
                scenario, opens, closes, creates, publications);
        return EXIT_FAILURE;
    }
    monitor_start(monitor_arg);
    if (scenario == RuntimeReset) {
        fprintf(stdout, "runtime reset: opens=%u, closes=%u, worker starts=%u, joins=%u, publications=%u, reported=%d\n",
                opens, closes, creates, joins, publications, reset_reported);
        return opens == 2 && closes == 1 && creates == 3 && joins == 1
            && publications == 2 && connected_messages == 2 && reset_reported
            && connection_handle == &handles[1] && published_handle == &handles[1]
            ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    fprintf(stdout, "reconnect: opens=%u, closes=%u, worker starts=%u, joins=%u, publications=%u, waits=%u\n",
            opens, closes, creates, joins, publications, one_second_waits);
    return opens == 3 && closes == 2 && creates == 4 && joins == 1
        && publications == 2 && connected_messages == 2 && one_second_waits == 2
        && connection_handle == &handles[2] && published_handle == &handles[2]
        ? EXIT_SUCCESS : EXIT_FAILURE;
}

int main(void)
{
    int failed = 0;
    for (WorkerCase scenario_index = FailSemaphore; scenario_index <= RuntimeReset; ++scenario_index) {
        const pid_t child = fork();
        if (child == 0) {
            alarm(4);
            return run_case(scenario_index);
        }

        int status = 0;
        if (child < 0 || waitpid(child, &status, 0) != child
                || !WIFEXITED(status) || WEXITSTATUS(status) != EXIT_SUCCESS) {
            fprintf(stderr, "ThumbDV worker scenario %d failed\n", scenario_index);
            ++failed;
        }
    }
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
