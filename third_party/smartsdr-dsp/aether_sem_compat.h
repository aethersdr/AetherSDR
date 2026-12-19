/*
 * Unnamed semaphore operations for the waveform helper.
 *
 * Copyright (C) 2026 AetherSDR contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef AETHER_SEM_COMPAT_H
#define AETHER_SEM_COMPAT_H

#include <semaphore.h>
#include <time.h>

#if defined(__APPLE__)
int aether_sem_init(sem_t* sem, int pshared, unsigned int value);
int aether_sem_destroy(sem_t* sem);
int aether_sem_post(sem_t* sem);
int aether_sem_wait(sem_t* sem);
int aether_sem_trywait(sem_t* sem);
int aether_sem_timedwait(sem_t* sem, const struct timespec* absolute_timeout);

// Route the helper's unnamed semaphore calls to the Darwin implementation.
#define sem_init aether_sem_init
#define sem_destroy aether_sem_destroy
#define sem_post aether_sem_post
#define sem_wait aether_sem_wait
#define sem_trywait aether_sem_trywait
#define sem_timedwait aether_sem_timedwait
#endif

#endif
