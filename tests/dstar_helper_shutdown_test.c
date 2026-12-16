/* Copyright (C) 2026 AetherSDR contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "aether_vocoder_backend.h"
#include "SmartSDR_Interface/cmd.h"
#include "SmartSDR_Interface/digital_voice_mode_registry.h"
#include "SmartSDR_Interface/discovery_client.h"
#include "SmartSDR_Interface/hal_listener.h"
#include "SmartSDR_Interface/sched_waveform.h"
#include "SmartSDR_Interface/status_processor.h"
#include "SmartSDR_Interface/traffic_cop.h"
#include "SmartSDR_Interface/vita_output.h"

#undef NDEBUG
#include <assert.h>
#include <signal.h>
#include <stdlib.h>

int __real_pause(void);
int __real_sigwait(const sigset_t* signals, int* received);

static int signal_during_startup(void)
{
    return getenv("DSTAR_TEST_SIGNAL_DURING_STARTUP") != NULL;
}

void __wrap_tc_Init(const char* hostname, const char* port)
{
    assert(hostname != NULL && port != NULL);
    if (signal_during_startup()) {
        assert(raise(SIGINT) == 0);
    }
}

int __wrap_pause(void)
{
    assert(raise(SIGTERM) == 0);
    return __real_pause();
}

int __wrap_sigwait(const sigset_t* signals, int* received)
{
    if (!signal_during_startup()) {
        assert(raise(SIGTERM) == 0);
    }
    const int result = __real_sigwait(signals, received);
    assert(result == 0);
    assert(*received == (signal_during_startup() ? SIGINT : SIGTERM));
    return result;
}

BOOL hal_Listener_Init(const char* ip)
{
    assert(ip != NULL);
    return 1;
}

void sched_waveform_Init(void)
{
}

uint32 cmd_banner(void)
{
    abort();
}

uint32 command(void)
{
    abort();
}

void dc_Init(const char* ip)
{
    (void)ip;
    abort();
}

uint32 digital_voice_mode_registry_init(const char* mode, const char* underlying_mode,
                                        const char* waveform_name)
{
    assert(mode != NULL && underlying_mode != NULL && waveform_name != NULL);
    return 0;
}

uint32 digital_voice_mode_registry_register(void)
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

int aether_vocoder_set_kind_from_name(const char* name)
{
    (void)name;
    return 0;
}

const char* aether_vocoder_name(void)
{
    return "fixture";
}

int aether_vocoder_requires_serial(void)
{
    return 0;
}

int aether_vocoder_probe_serial(void)
{
    abort();
}

const char* aether_vocoder_last_error(void)
{
    abort();
}
