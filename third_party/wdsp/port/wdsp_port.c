/*
 * AetherSDR host boundary for WDSP 2.2.0.
 *
 * WDSP 2.2.0 carries its own platform layer (upstream/wdsp_platform.h and, on
 * Linux and macOS, upstream/wdsp_platform_posix.c), so this file keeps only
 * what AetherSDR adds around the library: the counted aligned allocator that
 * WdspChannel uses to detect allocation on the audio thread, and the
 * default-inactive test rendezvous points in dexchange(). Upstream's own
 * _aligned_malloc() is replaced by force-including port/include/
 * wdsp_alloc_guard.h, which claims wdsp_align.h's include guard.
 */

// Check the standalone NNR facade against upstream's declarations in every build.
#include "comm.h"
#include "aether_wdsp.h"

// Default-inactive, one-worker test rendezvous at the existing handoff hook.
// Inactive hooks only read their state; no shipping scheduling change.
enum WdspHandoffHoldState { WDSP_HOLD_OFF, WDSP_HOLD_ARMED, WDSP_HOLD_ENTERED };

#ifndef _WIN32

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#undef _aligned_malloc
#undef _aligned_free

static _Thread_local uint64_t g_threadAllocationSequence = 0;
static _Atomic uint64_t g_allocationSequence = 0;
static _Atomic uint64_t g_outstandingAllocations = 0;
// See wdspPortHandoffPauseForTest() below.
static _Atomic unsigned g_handoffPauseMicroseconds = 0;
static _Atomic int g_handoffHoldState = WDSP_HOLD_OFF;
static _Atomic int g_outputCopyHoldState = WDSP_HOLD_OFF;

static void holdSleep(void)
{
    struct timespec requested = { .tv_sec = 0, .tv_nsec = 1000000L };
    while (nanosleep(&requested, &requested) != 0 && errno == EINTR)
    {
    }
}

void* wdspAlignedAllocate(size_t size, size_t alignment)
{
    void* pointer = NULL;
    if (alignment < sizeof(void*))
    {
        alignment = sizeof(void*);
    }
    if (posix_memalign(&pointer, alignment, size) != 0)
    {
        return NULL;
    }
    ++g_threadAllocationSequence;
    atomic_fetch_add_explicit(&g_allocationSequence, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_outstandingAllocations, 1, memory_order_relaxed);
    return pointer;
}

void wdspAlignedFree(void* pointer)
{
    if (pointer != NULL)
    {
        atomic_fetch_sub_explicit(&g_outstandingAllocations, 1, memory_order_relaxed);
        free(pointer);
    }
}

uint64_t wdspPortThreadAllocationSequence(void)
{
    return g_threadAllocationSequence;
}

uint64_t wdspPortAllocationSequence(void)
{
    return atomic_load_explicit(&g_allocationSequence, memory_order_relaxed);
}

uint64_t wdspPortOutstandingAllocations(void)
{
    return atomic_load_explicit(&g_outstandingAllocations, memory_order_relaxed);
}

// AetherSDR patch 20 (#5734). A test-only widening of the window between
// dexchange() releasing the host and dexchange() returning. On WDSP 2.11 the
// worker still had to copy its input slot out of r1 in that window, so a host
// allowed to run on overwrote it; the pause makes that deterministic instead of
// a matter of CPU load. On 2.2.0 the copy is already done, and the pause
// only delays the worker. Nothing but wdsp_channel_test ever sets it.
void wdspPortSetHandoffPauseForTest(unsigned microseconds)
{
    atomic_store_explicit(&g_handoffPauseMicroseconds, microseconds, memory_order_relaxed);
}

void wdspPortSetOutputCopyHoldForTest(int enabled)
{
    atomic_store_explicit(&g_outputCopyHoldState,
        enabled ? WDSP_HOLD_ARMED : WDSP_HOLD_OFF, memory_order_release);
}

int wdspPortOutputCopyHeldForTest(void)
{
    return atomic_load_explicit(&g_outputCopyHoldState, memory_order_acquire) == WDSP_HOLD_ENTERED;
}

void wdspPortOutputCopyHoldForTest(void)
{
    if (atomic_load_explicit(&g_outputCopyHoldState, memory_order_relaxed) == WDSP_HOLD_ARMED)
    {
        int expected = WDSP_HOLD_ARMED;
        if (atomic_compare_exchange_strong_explicit(&g_outputCopyHoldState, &expected,
                WDSP_HOLD_ENTERED, memory_order_acq_rel, memory_order_relaxed))
        {
            while (atomic_load_explicit(&g_outputCopyHoldState, memory_order_acquire) == WDSP_HOLD_ENTERED)
            {
                holdSleep();
            }
        }
    }
}

void wdspPortSetHandoffHoldForTest(int enabled)
{
    atomic_store_explicit(&g_handoffHoldState,
        enabled ? WDSP_HOLD_ARMED : WDSP_HOLD_OFF, memory_order_release);
}

int wdspPortHandoffHeldForTest(void)
{
    return atomic_load_explicit(&g_handoffHoldState, memory_order_acquire) == WDSP_HOLD_ENTERED;
}

void wdspPortHandoffPauseForTest(void)
{
    if (atomic_load_explicit(&g_handoffHoldState, memory_order_relaxed) == WDSP_HOLD_ARMED)
    {
        int expected = WDSP_HOLD_ARMED;
        if (atomic_compare_exchange_strong_explicit(&g_handoffHoldState, &expected,
                WDSP_HOLD_ENTERED, memory_order_acq_rel, memory_order_relaxed))
        {
            while (atomic_load_explicit(&g_handoffHoldState, memory_order_acquire) == WDSP_HOLD_ENTERED)
            {
                holdSleep();
            }
        }
    }
    const unsigned microseconds =
        atomic_load_explicit(&g_handoffPauseMicroseconds, memory_order_relaxed);
    if (microseconds != 0)
    {
        struct timespec requested = {
            .tv_sec = microseconds / 1000000U,
            .tv_nsec = (long)(microseconds % 1000000U) * 1000L
        };
        while (nanosleep(&requested, &requested) != 0 && errno == EINTR)
        {
        }
    }
}

#else

#include <malloc.h>
#include <stdint.h>
#include <Windows.h>

#undef _aligned_malloc
#undef _aligned_free

static __declspec(thread) uint64_t g_threadAllocationSequence = 0;
static volatile LONG64 g_allocationSequence = 0;
static volatile LONG64 g_outstandingAllocations = 0;

void* wdspAlignedAllocate(size_t size, size_t alignment)
{
    void* pointer = _aligned_malloc(size, alignment);
    if (pointer != NULL)
    {
        ++g_threadAllocationSequence;
        InterlockedIncrement64(&g_allocationSequence);
        InterlockedIncrement64(&g_outstandingAllocations);
    }
    return pointer;
}

void wdspAlignedFree(void* pointer)
{
    if (pointer != NULL)
    {
        InterlockedDecrement64(&g_outstandingAllocations);
        _aligned_free(pointer);
    }
}

uint64_t wdspPortThreadAllocationSequence(void)
{
    return g_threadAllocationSequence;
}

uint64_t wdspPortAllocationSequence(void)
{
    return (uint64_t)InterlockedCompareExchange64(&g_allocationSequence, 0, 0);
}

uint64_t wdspPortOutstandingAllocations(void)
{
    return (uint64_t)InterlockedCompareExchange64(&g_outstandingAllocations, 0, 0);
}

// AetherSDR patch 20: the Windows twin of the POSIX pair above. Sleep() has
// millisecond resolution, so a non-zero request rounds UP to whole milliseconds
// -- a longer window, never a shorter one.
static volatile LONG g_handoffPauseMicroseconds = 0;
static volatile LONG g_handoffHoldState = WDSP_HOLD_OFF;
static volatile LONG g_outputCopyHoldState = WDSP_HOLD_OFF;

void wdspPortSetHandoffPauseForTest(unsigned microseconds)
{
    InterlockedExchange(&g_handoffPauseMicroseconds, (LONG)microseconds);
}

void wdspPortSetOutputCopyHoldForTest(int enabled)
{
    InterlockedExchange(&g_outputCopyHoldState, enabled ? WDSP_HOLD_ARMED : WDSP_HOLD_OFF);
}

int wdspPortOutputCopyHeldForTest(void)
{
    return InterlockedCompareExchange(&g_outputCopyHoldState, 0, 0) == WDSP_HOLD_ENTERED;
}

void wdspPortOutputCopyHoldForTest(void)
{
    // Aligned LONG reads are atomic on Windows. Only an armed test performs a
    // modifying interlocked operation, so inactive workers do not contend.
    if (g_outputCopyHoldState == WDSP_HOLD_ARMED &&
        InterlockedCompareExchange(&g_outputCopyHoldState, WDSP_HOLD_ENTERED,
            WDSP_HOLD_ARMED) == WDSP_HOLD_ARMED)
    {
        while (InterlockedCompareExchange(&g_outputCopyHoldState, 0, 0) == WDSP_HOLD_ENTERED)
        {
            Sleep(1);
        }
    }
}

void wdspPortSetHandoffHoldForTest(int enabled)
{
    InterlockedExchange(&g_handoffHoldState, enabled ? WDSP_HOLD_ARMED : WDSP_HOLD_OFF);
}

int wdspPortHandoffHeldForTest(void)
{
    return InterlockedCompareExchange(&g_handoffHoldState, 0, 0) == WDSP_HOLD_ENTERED;
}

void wdspPortHandoffPauseForTest(void)
{
    // Aligned LONG reads are atomic on Windows. Only an armed test performs a
    // modifying interlocked operation, so inactive workers do not contend.
    if (g_handoffHoldState == WDSP_HOLD_ARMED &&
        InterlockedCompareExchange(&g_handoffHoldState, WDSP_HOLD_ENTERED,
            WDSP_HOLD_ARMED) == WDSP_HOLD_ARMED)
    {
        while (InterlockedCompareExchange(&g_handoffHoldState, 0, 0) == WDSP_HOLD_ENTERED)
        {
            Sleep(1);
        }
    }
    const LONG microseconds = InterlockedCompareExchange(&g_handoffPauseMicroseconds, 0, 0);
    if (microseconds != 0)
    {
        Sleep((DWORD)((microseconds + 999) / 1000));
    }
}

#endif
