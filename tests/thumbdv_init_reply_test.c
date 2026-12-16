/* Copyright (C) 2026 AetherSDR contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "thumbDV.h"
#include "utils.h"

#undef NDEBUG
#include <assert.h>
#include <string.h>

static const unsigned char commands[] = {
    0x3f, 0x31, 0x37, 0x0a, 0x0b, 0x4b, 0x32, 0x15
};
static char fake_handle;
static unsigned int writes;
static unsigned int fault_step;
static unsigned char fault_packet_type;
static const unsigned char *fault_payload;
static DWORD fault_payload_length;
static unsigned char reply[64];
static DWORD reply_length;
static DWORD read_offset;

void sched_waveform_setHandle(FT_HANDLE *handle)
{
    (void)handle;
}

FT_STATUS __wrap_FT_Write(FT_HANDLE handle, void *buffer, DWORD length, DWORD *written)
{
    assert(handle == &fake_handle && read_offset == reply_length);
    assert(writes < sizeof(commands) && length >= 5);
    const unsigned char *request = buffer;
    const unsigned char field = commands[writes++];
    assert(request[0] == 0x61 && request[3] == 0 && request[4] == field);

    const unsigned char version[] = {0x31, 'V', '1', 0};
    const unsigned char config[] = {0x37, 0x01, 0x02, 0x03};
    const unsigned char ack[] = {field, 0};
    const unsigned char *payload = ack;
    DWORD size = sizeof(ack);
    unsigned char type = 0;
    if (writes == fault_step) {
        payload = fault_payload;
        size = fault_payload_length;
        type = fault_packet_type;
    } else if (field == 0x31) {
        payload = version;
        size = sizeof(version);
    } else if (field == 0x37) {
        payload = config;
        size = sizeof(config);
    }

    assert(size <= sizeof(reply) - 4);
    reply[0] = 0x61;
    reply[1] = 0;
    reply[2] = (unsigned char)size;
    reply[3] = type;
    memcpy(reply + 4, payload, size);
    reply_length = 4 + size;
    read_offset = 0;
    *written = length;
    return FT_OK;
}

FT_STATUS __wrap_FT_GetStatus(FT_HANDLE handle, DWORD *rx, DWORD *tx, DWORD *events)
{
    assert(handle == &fake_handle && read_offset <= reply_length);
    *rx = reply_length - read_offset;
    if (tx != NULL) {
        *tx = 0;
    }
    if (events != NULL) {
        *events = 0;
    }
    return FT_OK;
}

FT_STATUS __wrap_FT_Read(FT_HANDLE handle, void *buffer, DWORD length, DWORD *received)
{
    assert(handle == &fake_handle && length <= reply_length - read_offset);
    memcpy(buffer, reply + read_offset, length);
    read_offset += length;
    *received = length;
    return FT_OK;
}

static void check_failure(unsigned int step, unsigned char type,
                          const unsigned char *payload, DWORD length,
                          const char *error_text)
{
    writes = 0;
    fault_step = step;
    fault_packet_type = type;
    fault_payload = payload;
    fault_payload_length = length;
    assert(thumbDV_testInitializeSerial(&fake_handle) == FALSE);
    assert(writes == step && read_offset == reply_length);
    assert(strstr(thumbDV_lastError(), error_text) != NULL);
}

int main(void)
{
    lock_printf_init();
    lock_malloc_init();

    assert(thumbDV_testInitializeSerial(&fake_handle) == TRUE);
    assert(writes == sizeof(commands));

    const unsigned char wrong_field[] = {0x39, 0};
    const unsigned char refused[] = {0x0b, 1};
    const unsigned char short_ack[] = {0x3f};
    const unsigned char unterminated[] = {0x31, 'V', '1'};
    const unsigned char embedded_nul[] = {0x31, 'V', 0, '1', 0};
    const unsigned char short_config[] = {0x37, 1, 2};
    const unsigned char wrong_type[] = {0x15, 0};
    unsigned char version[50];
    memset(version, '1', sizeof(version));
    version[0] = 0x31;
    version[sizeof(version) - 1] = 0;
    check_failure(4, 0, wrong_field, sizeof(wrong_field), "did not match command 0x0A");
    check_failure(5, 0, refused, sizeof(refused), "returned status 0x01");
    check_failure(1, 0, short_ack, sizeof(short_ack), "Malformed DV3000");
    check_failure(2, 0, unterminated, sizeof(unterminated), "Malformed DV3000");
    check_failure(2, 0, embedded_nul, sizeof(embedded_nul), "Malformed DV3000");
    check_failure(2, 0, version, sizeof(version), "Malformed DV3000");
    check_failure(3, 0, short_config, sizeof(short_config), "Malformed DV3000");
    check_failure(7, 0, wrong_type, 0, "Expected a DV3000 initialization response");
    check_failure(8, 1, wrong_type, sizeof(wrong_type), "Expected a DV3000 initialization response");

    version[sizeof(version) - 2] = 0;
    writes = 0;
    fault_step = 2;
    fault_packet_type = 0;
    fault_payload = version;
    fault_payload_length = sizeof(version) - 1;
    assert(thumbDV_testInitializeSerial(&fake_handle) == TRUE);
    assert(writes == sizeof(commands));
    return 0;
}
