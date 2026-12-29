#pragma once

#include "wdsp_platform.h"
#include <stdlib.h>

// The packet thread and ordinary fit workers share these recursive locks.
// Without priority inheritance an unrelated worker can stall the packet thread.
static inline void pd_lock_check(int result)
{
    if (result != 0) {
        abort();
    }
}

static inline int pd_lock_init(CRITICAL_SECTION* lock)
{
    pthread_mutexattr_t attr;
    pd_lock_check(pthread_mutexattr_init(&attr));
    pd_lock_check(pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE));
    pd_lock_check(pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT));
    pd_lock_check(pthread_mutex_init(lock, &attr));
    pd_lock_check(pthread_mutexattr_destroy(&attr));
    return 1;
}

static inline void pd_lock_enter(CRITICAL_SECTION* lock) { pd_lock_check(pthread_mutex_lock(lock)); }
static inline void pd_lock_leave(CRITICAL_SECTION* lock) { pd_lock_check(pthread_mutex_unlock(lock)); }
static inline void pd_lock_delete(CRITICAL_SECTION* lock) { pd_lock_check(pthread_mutex_destroy(lock)); }

#undef InitializeCriticalSection
#undef InitializeCriticalSectionAndSpinCount
#undef EnterCriticalSection
#undef LeaveCriticalSection
#undef DeleteCriticalSection
#define InitializeCriticalSection(cs) ((void)pd_lock_init(cs))
#define InitializeCriticalSectionAndSpinCount(cs, spin) ((void)(spin), pd_lock_init(cs))
#define EnterCriticalSection(cs) pd_lock_enter(cs)
#define LeaveCriticalSection(cs) pd_lock_leave(cs)
#define DeleteCriticalSection(cs) pd_lock_delete(cs)
