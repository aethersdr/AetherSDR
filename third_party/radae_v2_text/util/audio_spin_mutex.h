//==========================================================================
// Name:            audio_spin_mutex.h
//
// Purpose:         A spin lock for data shared with real-time audio threads,
//                  which mustn't block in the kernel: spins, then backs off,
//                  and only yields the CPU once it has waited about 1 ms.
// Created:         December 14, 2026
// Authors:         Mooneer Salem
//
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions
// are met:
//
// - Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//
// - Redistributions in binary form must reproduce the above copyright
// notice, this list of conditions and the following disclaimer in the
// documentation and/or other materials provided with the distribution.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER
// OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
// EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
// PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
// PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
// LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
// NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
// SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
//
//==========================================================================

#ifndef AUDIO_SPIN_MUTEX
#define AUDIO_SPIN_MUTEX

#include <atomic>
#include <thread>

#include "freedv_sanitizers.h"

// Tells the CPU this is a spin-wait loop.
#if defined(__aarch64__)
// Not wfe: unlock() is a plain store that signals no event, so a waiter parked
// in wfe wakes at the kernel's event latency rather than at the release. On a
// Cortex-A72 (CM4) that measured a median hand-off of 52 us idle and 262 us
// with four busy loops on the same core, against 0.12 us / 1.7 us for the x86
// pause below. The yield hint polls cheaply: 0.35 us idle, 6.8 us loaded.
#define PAUSE_CPU __asm__("yield")
#elif defined(__x86_64__)
#include <emmintrin.h>
#define PAUSE_CPU _mm_pause()
#else
// No hint for this CPU: give up the time slice instead.
#define PAUSE_CPU std::this_thread::yield()
#endif // defined(__aarch64__) || defined(__x86_64__)

// Satisfies Lockable, so std::lock_guard/std::unique_lock work with it.
struct audio_spin_mutex
{
    void lock() noexcept
    {
        // Three stages, each waiting longer between attempts than the last.
        // On a 2.9 GHz x86 CPU they last roughly 25 ns, 400 ns and 1 ms; after
        // that the thread yields, so that whichever one holds the lock can run,
        // and starts the last stage again.
        constexpr int TRIES_WITHOUT_PAUSE = 5;
        constexpr int TRIES_WITH_ONE_PAUSE = 10;
        constexpr int TRIES_WITH_TEN_PAUSES = 3000;

        for (int attempt = 0; attempt < TRIES_WITHOUT_PAUSE; ++attempt)
        {
            if (try_lock())
            {
                return;
            }
        }

        for (int attempt = 0; attempt < TRIES_WITH_ONE_PAUSE; ++attempt)
        {
            if (try_lock())
            {
                return;
            }
            PAUSE_CPU;
        }

        for (;;)
        {
            for (int attempt = 0; attempt < TRIES_WITH_TEN_PAUSES; ++attempt)
            {
                if (try_lock())
                {
                    return;
                }
                for (int pause = 0; pause < 10; ++pause)
                {
                    PAUSE_CPU;
                }
            }
            std::this_thread::yield();
        }
    }

    bool try_lock() FREEDV_NONBLOCKING
    {
        // Reads before trying to take it, so that waiting threads only share
        // the cache line rather than each claiming it exclusively on every
        // attempt ("test and test-and-set").
        return !locked_.load(std::memory_order_relaxed) &&
            !locked_.exchange(true, std::memory_order_acquire);
    }

    void unlock() FREEDV_NONBLOCKING
    {
        locked_.store(false, std::memory_order_release);
    }

private:
    std::atomic<bool> locked_{false};
};

#endif // AUDIO_SPIN_MUTEX
