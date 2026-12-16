/* Copyright (C) 2026 AetherSDR contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "thumbDV.h"
#include "utils.h"

#undef NDEBUG
#include <assert.h>
#include <semaphore.h>
#include <string.h>

enum { RequestCapacity = 256, PcmSamples = 160, AmbeBytes = 9 };
static char fake_serial;
static unsigned int writes;
static unsigned int wakes;
static BOOL flush_during_write;
static BOOL fail_write;
static unsigned char reply[6 + 2 * PcmSamples];
static DWORD reply_size;
static DWORD offset;

void sched_waveform_setHandle(FT_HANDLE *handle)
{
    (void)handle;
}

FT_STATUS __wrap_FT_Write(FT_HANDLE handle, void *buffer, DWORD bytes, DWORD *written)
{
    assert(handle == &fake_serial && buffer != NULL && bytes > 4);
    ++writes;
    if (flush_during_write) {
        flush_during_write = FALSE;
        thumbDV_flushLists();
    }
    *written = fail_write ? 0 : bytes;
    return fail_write ? FT_IO_ERROR : FT_OK;
}

int __wrap_sem_post(sem_t *semaphore)
{
    assert(semaphore != NULL);
    ++wakes;
    return 0;
}

FT_STATUS __wrap_FT_GetStatus(FT_HANDLE handle, DWORD *rx, DWORD *tx, DWORD *events)
{
    assert(handle == &fake_serial);
    *rx = reply_size - offset;
    if (tx != NULL) {
        *tx = 0;
    }
    if (events != NULL) {
        *events = 0;
    }
    return FT_OK;
}

FT_STATUS __wrap_FT_Read(FT_HANDLE handle, void *buffer, DWORD bytes, DWORD *received)
{
    assert(handle == &fake_serial && bytes <= reply_size - offset);
    memcpy(buffer, reply + offset, bytes);
    offset += bytes;
    *received = bytes;
    return FT_OK;
}

static void deliver_reply(BOOL speech)
{
    const unsigned int length = 2U + (speech ? 2U * PcmSamples : AmbeBytes);
    memset(reply, 0, sizeof(reply));
    reply[0] = 0x61;
    reply[1] = (unsigned char)(length >> 8);
    reply[2] = (unsigned char)length;
    reply[3] = speech ? 2U : 1U;
    reply[4] = speech ? 0U : 1U;
    reply[5] = speech ? PcmSamples : 8U * AmbeBytes;
    offset = 0;
    reply_size = 4U + length;
    assert(thumbDV_processSerial(&fake_serial) == FT_OK);
}

static void reset_fixture(void)
{
    writes = 0;
    wakes = 0;
    flush_during_write = FALSE;
    fail_write = FALSE;
    thumbDV_testInitializeQueues();
}

static void check_encoder_capacity(void)
{
    short pcm[PcmSamples] = {0};
    unsigned char ambe[AmbeBytes] = {0};
    uint64 correlation = 0;
    reset_fixture();
    for (unsigned int i = 1; i <= RequestCapacity; ++i) {
        assert(thumbDV_submitEncode(&fake_serial, pcm, PcmSamples, i));
    }
    assert(!thumbDV_submitEncode(&fake_serial, pcm, PcmSamples, RequestCapacity + 1));
    assert(writes == RequestCapacity && wakes == RequestCapacity);
    assert(thumbDV_testPendingEncodedRequests() == RequestCapacity);

    deliver_reply(FALSE);
    assert(thumbDV_takeEncoded(ambe, sizeof(ambe), &correlation) == AmbeBytes);
    assert(correlation == 1);
    assert(thumbDV_submitEncode(&fake_serial, pcm, PcmSamples, RequestCapacity + 1));
    for (unsigned int i = 2; i <= RequestCapacity + 1; ++i) {
        deliver_reply(FALSE);
        assert(thumbDV_takeEncoded(ambe, sizeof(ambe), &correlation) == AmbeBytes);
        assert(correlation == i);
    }
    assert(thumbDV_testPendingEncodedRequests() == 0);
    assert(writes == RequestCapacity + 1 && wakes == writes);
    thumbDV_testDestroyQueues();
}

static void check_decoder_capacity(void)
{
    unsigned char ambe[AmbeBytes] = {0};
    short pcm[PcmSamples] = {0};
    reset_fixture();
    assert(thumbDV_testRefusedDecodes() == 0);
    for (unsigned int i = 0; i < RequestCapacity; ++i) {
        thumbDV_decode(&fake_serial, ambe, sizeof(ambe));
    }
    assert(thumbDV_testRefusedDecodes() == 0);
    for (unsigned int i = 0; i < 101; ++i) {
        thumbDV_decode(&fake_serial, ambe, sizeof(ambe));
    }
    assert(thumbDV_testRefusedDecodes() == 101);
    assert(writes == RequestCapacity && wakes == RequestCapacity);
    deliver_reply(TRUE);
    assert(thumbDV_unlinkAudio(pcm) == PcmSamples);
    thumbDV_decode(&fake_serial, ambe, sizeof(ambe));
    assert(writes == RequestCapacity + 1 && wakes == writes);
    assert(thumbDV_testRefusedDecodes() == 101);
    thumbDV_testDestroyQueues();
}

static void check_flush_during_write(void)
{
    unsigned char ambe[AmbeBytes] = {0};
    short pcm[PcmSamples] = {0};
    uint64 correlation = 0;
    reset_fixture();
    flush_during_write = TRUE;
    assert(thumbDV_submitEncode(&fake_serial, pcm, PcmSamples, 45));
    assert(thumbDV_submitEncode(&fake_serial, pcm, PcmSamples, 46));
    deliver_reply(FALSE);
    assert(thumbDV_takeEncoded(ambe, sizeof(ambe), &correlation) == 0);
    deliver_reply(FALSE);
    assert(thumbDV_takeEncoded(ambe, sizeof(ambe), &correlation) == AmbeBytes);
    assert(correlation == 46);

    flush_during_write = TRUE;
    thumbDV_decode(&fake_serial, ambe, sizeof(ambe));
    thumbDV_decode(&fake_serial, ambe, sizeof(ambe));
    deliver_reply(TRUE);
    assert(thumbDV_unlinkAudio(pcm) == 0);
    deliver_reply(TRUE);
    assert(thumbDV_unlinkAudio(pcm) == PcmSamples);
    assert(writes == 4 && wakes == writes);
    thumbDV_testDestroyQueues();
}

static void check_failed_writes(void)
{
    unsigned char ambe[AmbeBytes] = {0};
    short pcm[PcmSamples] = {0};
    uint64 correlation = 0;
    reset_fixture();
    fail_write = TRUE;
    assert(!thumbDV_submitEncode(&fake_serial, pcm, PcmSamples, 45));
    thumbDV_decode(&fake_serial, ambe, sizeof(ambe));
    assert(writes == 2 && wakes == 0);
    assert(thumbDV_testPendingEncodedRequests() == 0);
    assert(thumbDV_testConsumeDecodedResponse() == FALSE);

    fail_write = FALSE;
    assert(thumbDV_submitEncode(&fake_serial, pcm, PcmSamples, 46));
    deliver_reply(FALSE);
    assert(thumbDV_takeEncoded(ambe, sizeof(ambe), &correlation) == AmbeBytes);
    assert(correlation == 46);
    thumbDV_decode(&fake_serial, ambe, sizeof(ambe));
    deliver_reply(TRUE);
    assert(thumbDV_unlinkAudio(pcm) == PcmSamples);
    assert(writes == 4 && wakes == 2);
    thumbDV_testDestroyQueues();
}

int main(void)
{
    lock_printf_init();
    lock_malloc_init();
    check_encoder_capacity();
    check_decoder_capacity();
    check_flush_during_write();
    check_failed_writes();
    return 0;
}
