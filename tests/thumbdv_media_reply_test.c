/* Copyright (C) 2026 AetherSDR contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "thumbDV.h"
#include "utils.h"

#undef NDEBUG
#include <assert.h>
#include <string.h>

enum {
    Channel = 1,
    Speech = 2,
    ChannelLength = 11,
    SpeechLength = 322,
    SpeechWithDcmode = 325
};

static char fake_handle;
static unsigned char reply[4 + SpeechWithDcmode];
static DWORD reply_length;
static DWORD read_offset;

void sched_waveform_setHandle(FT_HANDLE *handle)
{
    (void)handle;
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

static void set_reply(unsigned char type, unsigned char field,
                      unsigned char count, unsigned int payload_length)
{
    assert(payload_length <= sizeof(reply) - 4);
    memset(reply, 0, sizeof(reply));
    reply[0] = 0x61;
    reply[1] = (unsigned char)(payload_length >> 8);
    reply[2] = (unsigned char)payload_length;
    reply[3] = type;
    reply[4] = field;
    reply[5] = count;
    read_offset = 0;
    reply_length = 4 + payload_length;
}

static void check_rejected(unsigned char type, unsigned char field,
                           unsigned char count, unsigned int payload_length)
{
    thumbDV_testInitializeQueues();
    thumbDV_testEnqueueEncodedRequest();
    thumbDV_testEnqueueDecodedRequest();
    set_reply(type, field, count, payload_length);
    assert(thumbDV_processSerial(&fake_handle) == FT_OTHER_ERROR);
    assert(thumbDV_testEncodedFrameCount() == 0 && thumbDV_testDecodedFrameCount() == 0);
    assert(thumbDV_testConsumeEncodedResponse() == TRUE);
    assert(thumbDV_testConsumeDecodedResponse() == TRUE);
    thumbDV_testDestroyQueues();
}

static void check_speech(unsigned int payload_length)
{
    short pcm[160] = {0};
    short expected[160];
    thumbDV_testInitializeQueues();
    thumbDV_testEnqueueDecodedRequest();
    set_reply(Speech, 0x00, 160, payload_length);
    for (unsigned int i = 0; i < 160; ++i) {
        expected[i] = (short)((int)i * 257 - 20000);
        const uint16 sample = (uint16)expected[i];
        reply[6 + 2 * i] = (unsigned char)(sample >> 8);
        reply[7 + 2 * i] = (unsigned char)sample;
    }
    if (payload_length == SpeechWithDcmode) {
        reply[4 + SpeechLength] = 0x02;
        reply[5 + SpeechLength] = 0x01;
    }
    assert(thumbDV_processSerial(&fake_handle) == FT_OK);
    assert(thumbDV_unlinkAudio(pcm) == 160);
    assert(memcmp(pcm, expected, sizeof(pcm)) == 0);
    thumbDV_testDestroyQueues();
}

int main(void)
{
    lock_printf_init();
    lock_malloc_init();

    check_rejected(Channel, 0x17, 72, ChannelLength);
    check_rejected(Channel, 0x01, 64, ChannelLength);
    check_rejected(Channel, 0x01, 72, ChannelLength - 1);
    check_rejected(Channel, 0x01, 72, ChannelLength + 1);
    check_rejected(Speech, 0x40, 160, SpeechLength);
    check_rejected(Speech, 0x00, 159, SpeechLength);
    check_rejected(Speech, 0x00, 160, SpeechLength - 2);
    check_rejected(Speech, 0x00, 160, SpeechWithDcmode);
    check_rejected(Speech, 0x00, 160, 0);

    const unsigned char ambe[9] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    unsigned char encoded[9] = {0};
    uint64 correlation = 0;
    thumbDV_testInitializeQueues();
    thumbDV_testEnqueueEncodedRequestWithCorrelation(45);
    set_reply(Channel, 0x01, 72, ChannelLength);
    memcpy(reply + 6, ambe, sizeof(ambe));
    assert(thumbDV_processSerial(&fake_handle) == FT_OK);
    assert(thumbDV_takeEncoded(encoded, sizeof(encoded), &correlation) == sizeof(ambe));
    assert(correlation == 45 && memcmp(ambe, encoded, sizeof(ambe)) == 0);

    thumbDV_testEnqueueEncodedRequest();
    thumbDV_flushLists();
    read_offset = 0;
    assert(thumbDV_processSerial(&fake_handle) == FT_OK);
    assert(thumbDV_testEncodedFrameCount() == 0);
    thumbDV_testDestroyQueues();

    check_speech(SpeechLength);
    check_speech(SpeechWithDcmode);
    return 0;
}
