#include "SmartSDR_Interface/digital_voice_mode_registry.h"
#include "SmartSDR_Interface/traffic_cop.h"
#include "common.h"

/* Keep assertions active in Release builds because they execute the fixture. */
#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char valid_create_reply[] =
    "0|tx_stream_in_id=0x81000001 rx_stream_in_id=0x81000000 "
    "tx_stream_out_id=0x01000001 rx_stream_out_id=0x01000000";

static unsigned int command_count;
static unsigned int fail_command;
static uint16 listener_port;
static const char* create_reply;
static char last_command[128];
static BOOL published_during_registration;

uint16 hal_ListenerPort(void)
{
    return listener_port;
}

static char* copy_string(const char* value)
{
    const size_t length = strlen(value);
    char* copy = (char*)malloc(length + 1U);
    if (copy != NULL) {
        memcpy(copy, value, length + 1U);
    }
    return copy;
}

uint32 tc_sendSmartSDRcommand(char* command, BOOL block, char** response)
{
    assert(block == TRUE);
    assert(response != NULL);
    ++command_count;
    assert(strlen(command) < sizeof(last_command));
    strcpy(last_command, command);

    if (digital_voice_mode_registry_streams().valid
            || digital_voice_mode_registry_stream_direction(0x81000000U)
                != DIGITAL_VOICE_STREAM_UNKNOWN
            || digital_voice_mode_registry_stream_direction(0x81000001U)
                != DIGITAL_VOICE_STREAM_UNKNOWN) {
        published_during_registration = TRUE;
    }

    if (command_count == fail_command) {
        *response = copy_string("50000016|rejected");
    } else if (strstr(command, "waveform create ") == command) {
        *response = copy_string(create_reply);
    } else if (strstr(command, "waveform remove ") == command) {
        *response = copy_string("50001000|not present");
    } else {
        *response = copy_string("0|");
    }
    return *response != NULL ? SUCCESS : SL_OUT_OF_MEMORY;
}

static void reset_fixture(void)
{
    command_count = 0U;
    fail_command = 0U;
    listener_port = 49152U;
    create_reply = valid_create_reply;
    last_command[0] = '\0';
    published_during_registration = FALSE;
}

static void assert_no_streams(void)
{
    const digital_voice_stream_map streams = digital_voice_mode_registry_streams();
    assert(!streams.valid);
    assert(streams.rx_stream_in_id == 0U);
    assert(streams.tx_stream_in_id == 0U);
    assert(streams.rx_stream_out_id == 0U);
    assert(streams.tx_stream_out_id == 0U);
    assert(digital_voice_mode_registry_stream_direction(0x81000000U)
           == DIGITAL_VOICE_STREAM_UNKNOWN);
    assert(digital_voice_mode_registry_stream_direction(0x81000001U)
           == DIGITAL_VOICE_STREAM_UNKNOWN);
}

static void assert_successful_registration(void)
{
    assert(digital_voice_mode_registry_register() == SUCCESS);
    assert(command_count == 10U);
    assert(strcmp(last_command, "waveform set AetherDStar udpport=49152") == 0);
    assert(!published_during_registration);

    const digital_voice_stream_map streams = digital_voice_mode_registry_streams();
    assert(streams.valid);
    assert(streams.rx_stream_in_id == 0x81000000U);
    assert(streams.tx_stream_in_id == 0x81000001U);
    assert(streams.rx_stream_out_id == 0x01000000U);
    assert(streams.tx_stream_out_id == 0x01000001U);
    assert(digital_voice_mode_registry_stream_direction(streams.rx_stream_in_id)
           == DIGITAL_VOICE_STREAM_RX);
    assert(digital_voice_mode_registry_stream_direction(streams.tx_stream_in_id)
           == DIGITAL_VOICE_STREAM_TX);
    assert(digital_voice_mode_registry_stream_direction(streams.rx_stream_out_id)
           == DIGITAL_VOICE_STREAM_UNKNOWN);
    assert(digital_voice_mode_registry_stream_direction(streams.tx_stream_out_id)
           == DIGITAL_VOICE_STREAM_UNKNOWN);
}

static void* read_snapshots(void* unused)
{
    (void)unused;
    for (unsigned int i = 0; i < 4096U; ++i) {
        const digital_voice_stream_map map = digital_voice_mode_registry_streams();
        assert(map.rx_stream_in_id == (map.valid ? 0x81000000U : 0U));
        assert(map.tx_stream_in_id == (map.valid ? 0x81000001U : 0U));
        assert(map.rx_stream_out_id == (map.valid ? 0x01000000U : 0U));
        assert(map.tx_stream_out_id == (map.valid ? 0x01000001U : 0U));
    }
    return NULL;
}

int main(void)
{
    assert(digital_voice_mode_registry_init("BAD", "DFM", "AetherDStar")
           != SUCCESS);
    assert(digital_voice_mode_registry_init("DSTR", "DFM", "AetherDStar")
           == SUCCESS);
    assert_no_streams();

    reset_fixture();
    assert_successful_registration();

    // A new attempt retires the previous map even if a later command fails.
    const unsigned int rejected_commands[] = {2U, 4U, 10U};
    for (size_t i = 0; i < sizeof(rejected_commands) / sizeof(rejected_commands[0]); ++i) {
        reset_fixture();
        fail_command = rejected_commands[i];
        assert(digital_voice_mode_registry_register() == 0x50000016U);
        assert(command_count == fail_command);
        assert(!published_during_registration);
        assert_no_streams();

        reset_fixture();
        assert_successful_registration();
    }

    reset_fixture();
    listener_port = 0U;
    assert(digital_voice_mode_registry_register() == SL_ERROR_BASE);
    assert(command_count == 9U);
    assert(!published_during_registration);
    assert_no_streams();

    const char* invalid_create_replies[] = {
        "0|tx_stream_in_id=1 rx_stream_in_id=2 tx_stream_out_id=3",
        "0|tx_stream_in_id=0 rx_stream_in_id=2 tx_stream_out_id=3 rx_stream_out_id=4",
        "0|tx_stream_in_id=1 rx_stream_in_id=2 tx_stream_out_id=1 rx_stream_out_id=4",
        "0|tx_stream_in_id=1 tx_stream_in_id=5 rx_stream_in_id=2 "
          "tx_stream_out_id=3 rx_stream_out_id=4"
    };
    for (size_t i = 0; i < sizeof(invalid_create_replies) / sizeof(invalid_create_replies[0]); ++i) {
        reset_fixture();
        create_reply = invalid_create_replies[i];
        assert(digital_voice_mode_registry_register() == SL_ERROR_BASE);
        assert(command_count == 2U);
        assert(!published_during_registration);
        assert_no_streams();
    }

    // Keep the command fixture on one thread. Only the published map is shared.
    pthread_t reader;
    assert(pthread_create(&reader, NULL, read_snapshots, NULL) == 0);
    for (unsigned int i = 0; i < 32U; ++i) {
        reset_fixture();
        assert_successful_registration();
    }
    assert(pthread_join(reader, NULL) == 0);
    puts("All digital voice mode registry tests passed.");
    return 0;
}
