///*!   \file thumbdv.c
// *    \brief Functions required to communicate and decode packets from ThumbDV
// *
// *    \copyright  Copyright 2012-2014 FlexRadio Systems.  All Rights Reserved.
// *                Unauthorized use, duplication or distribution of this software is
// *                strictly prohibited by law.
// *
// *    \date 26-MAY-2015
// *    \author     Ed Gonzalez
// *
// *
// */

/* *****************************************************************************
 *
 *  Copyright (C) 2014 FlexRadio Systems.
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 *  GNU General Public License for more details.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <http://www.gnu.org/licenses/>.
 *
 *  Contact Information:
 *  email: gpl<at>flexradiosystems.com
 *  Mail:  FlexRadio Systems, Suite 1-150, 4616 W. Howard LN, Austin, TX 78728
 *
 * ************************************************************************** */

#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <unistd.h>
#include <ctype.h>
#include <errno.h>
#include <termios.h>
#include <string.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdarg.h>

#include <sys/stat.h>
#include <sys/types.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/prctl.h>

#include <netinet/in.h>

#include "common.h"
#include "aether_sem_compat.h"
#include "datatypes.h"
#include "hal_buffer.h"

#include "vita_output.h"
#include "thumbDV.h"
#include "sched_waveform.h"
#include "ftd2xx.h"

#define AMBE3000_HEADER_LEN     4U
#define AMBE3000_START_BYTE     0x61U

#define AMBE3000_SPEECHD_HEADER_LEN 3U

#define AMBE3000_CTRL_PKT_TYPE      0x00
#define AMBE3000_SPEECH_PKT_TYPE    0x02
#define AMBE3000_CHAN_PKT_TYPE      0x01

#define AMBE3000_READY_FIELD        0x39U

#define BUFFER_LENGTH           400U
#define THUMBDV_MAX_PACKET_LEN  2048U
#define THUMBDV_DSTAR_PCM_SAMPLES 160U
#define THUMBDV_DSTAR_AMBE_BYTES 9U

static pthread_t _read_thread;
static pthread_t _connect_thread;
BOOL _readThreadAbort = FALSE;
BOOL _connectThreadAbort = FALSE;

static uint32 _buffering_target = 0;
static uint32 _encode_buffering_target = 0;

static pthread_rwlock_t _encoded_list_lock;
static BufferDescriptor _encoded_root;
static BOOL _encoded_buffering = TRUE;
static uint32 _encoded_count = 0;

static pthread_rwlock_t _decoded_list_lock;
static BufferDescriptor _decoded_root;
static BOOL _decoded_buffering = TRUE;
static uint32 _decoded_count = 0;

#define THUMBDV_REQUEST_GENERATION_QUEUE_LENGTH 256U

typedef struct _thumbdv_request {
    uint32 generation;
    uint64 correlation_id;
} thumbdv_request;

typedef struct _thumbdv_request_generation_queue {
    thumbdv_request values[THUMBDV_REQUEST_GENERATION_QUEUE_LENGTH];
    uint32 head;
    uint32 count;
    uint32 current;
} thumbdv_request_generation_queue;

static pthread_mutex_t _request_generation_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t _request_submit_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64 _refused_decodes = 0U;
static pthread_mutex_t _read_state_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t _serial_fault_lock = PTHREAD_MUTEX_INITIALIZER;
static thumbdv_request_generation_queue _encoded_requests;
static thumbdv_request_generation_queue _decoded_requests;
static BOOL _serial_fault_pending = FALSE;
static char _serial_fault_detail[512];

static sem_t _read_sem;
static unsigned char _last_control_field = 0xffU;
#ifdef _MSC_VER
static __declspec(thread) char _thumbDV_last_error[512] = "Unknown ThumbDV error";
#else
static _Thread_local char _thumbDV_last_error[512] = "Unknown ThumbDV error";
#endif
static BOOL _latency_timer_notice_emitted = FALSE;

BOOL allowedToRead = TRUE;

static void _thumbDVSetReadAllowed( BOOL allowed )
{
    pthread_mutex_lock( &_read_state_lock );
    allowedToRead = allowed;
    pthread_mutex_unlock( &_read_state_lock );
}

static BOOL _thumbDVReadAllowed( void )
{
    pthread_mutex_lock( &_read_state_lock );
    const BOOL allowed = allowedToRead;
    pthread_mutex_unlock( &_read_state_lock );
    return allowed;
}

static void _thumbDVSetLastError( const char * format, ... )
{
    va_list args;
    va_start( args, format );
    vsnprintf( _thumbDV_last_error, sizeof( _thumbDV_last_error ), format, args );
    va_end( args );
}

const char * thumbDV_lastError( void )
{
    return _thumbDV_last_error;
}

static void _thumbDVReportSerialFault( const char * detail )
{
    pthread_mutex_lock( &_serial_fault_lock );
    _serial_fault_pending = TRUE;
    snprintf( _serial_fault_detail,
              sizeof( _serial_fault_detail ),
              "%s",
              detail != NULL && detail[0] != '\0'
                  ? detail
                  : "DV3000 serial parser failed" );
    pthread_mutex_unlock( &_serial_fault_lock );
}

static BOOL _thumbDVTakeSerialFault( char * detail, size_t detail_size )
{
    pthread_mutex_lock( &_serial_fault_lock );
    const BOOL pending = _serial_fault_pending;
    if ( pending && detail != NULL && detail_size > 0U ) {
        snprintf( detail, detail_size, "%s", _serial_fault_detail );
    }
    if ( pending ) {
        _serial_fault_pending = FALSE;
        _serial_fault_detail[0] = '\0';
    }
    pthread_mutex_unlock( &_serial_fault_lock );
    return pending;
}

static void _thumbDVAppendRequestLocked(
    thumbdv_request_generation_queue * queue,
    uint32 generation,
    uint64 correlation_id ) {
    const uint32 tail = ( queue->head + queue->count ) % THUMBDV_REQUEST_GENERATION_QUEUE_LENGTH;
    queue->values[tail].generation = generation;
    queue->values[tail].correlation_id = correlation_id;
    queue->count++;
}

static BOOL _thumbDVConsumeResponse(
    thumbdv_request_generation_queue * queue,
    uint64 * correlation_id ) {
    BOOL current = FALSE;
    pthread_mutex_lock( &_request_generation_lock );
    if ( queue->count > 0U ) {
        const thumbdv_request request = queue->values[queue->head];
        queue->head = ( queue->head + 1U ) % THUMBDV_REQUEST_GENERATION_QUEUE_LENGTH;
        queue->count--;
        current = request.generation == queue->current;
        if ( current && correlation_id != NULL ) {
            *correlation_id = request.correlation_id;
        }
    }
    pthread_mutex_unlock( &_request_generation_lock );
    return current;
}

static uint32 _thumbDVCurrentRequestCount(
    thumbdv_request_generation_queue * queue ) {
    uint32 current_count = 0U;
    pthread_mutex_lock( &_request_generation_lock );
    for ( uint32 i = 0U; i < queue->count; i++ ) {
        const uint32 index = ( queue->head + i )
            % THUMBDV_REQUEST_GENERATION_QUEUE_LENGTH;
        if ( queue->values[index].generation == queue->current ) {
            current_count++;
        }
    }
    pthread_mutex_unlock( &_request_generation_lock );
    return current_count;
}

static void _thumbDVResetRequestGenerations( void ) {
    pthread_mutex_lock( &_request_generation_lock );
    const uint32 encoded_generation = _encoded_requests.current + 1U;
    const uint32 decoded_generation = _decoded_requests.current + 1U;
    memset( &_encoded_requests, 0, sizeof( _encoded_requests ) );
    memset( &_decoded_requests, 0, sizeof( _decoded_requests ) );
    _encoded_requests.current = encoded_generation;
    _decoded_requests.current = decoded_generation;
    pthread_mutex_unlock( &_request_generation_lock );
}

static void _thumbDVPurgeList( BufferDescriptor root,
                               pthread_rwlock_t * lock,
                               uint32 * count,
                               BOOL * buffering ) {
    BufferDescriptor first = NULL;

    pthread_rwlock_wrlock( lock );
    if ( root != NULL && root->next != NULL && root->next != root ) {
        first = root->next;
        BufferDescriptor last = root->prev;
        first->prev = NULL;
        last->next = NULL;
        root->next = root;
        root->prev = root;
    }
    *count = 0U;
    *buffering = TRUE;
    pthread_rwlock_unlock( lock );

    while ( first != NULL ) {
        BufferDescriptor next = first->next;
        first->next = NULL;
        first->prev = NULL;
        hal_BufferRelease( &first );
        first = next;
    }
}

static void _thumbDVListLinkTailLocked( BufferDescriptor root,
                                        BufferDescriptor desc,
                                        uint32 * count,
                                        BOOL * buffering,
                                        uint32 buffering_target,
                                        BOOL log_buffering ) {
    desc->next = root;
    desc->prev = root->prev;
    root->prev->next = desc;
    root->prev = desc;
    ( *count )++;

    if ( *count > buffering_target ) {
        if ( log_buffering && *buffering ) {
            output( "Encoded Buffering is now FALSE\n" );
        }
        *buffering = FALSE;
    }
}

static BOOL _thumbDVQueueResponseIfCurrent(
    thumbdv_request_generation_queue * queue,
    BufferDescriptor root,
    pthread_rwlock_t * list_lock,
    uint32 * count,
    BOOL * buffering,
    uint32 buffering_target,
    BOOL log_buffering,
    const unsigned char * data,
    uint32 length ) {
    BufferDescriptor desc = hal_BufferRequest( length, sizeof( unsigned char ) );
    if ( desc == NULL ) {
        _thumbDVConsumeResponse( queue, NULL );
        return FALSE;
    }
    memcpy( desc->buf_ptr, data, length );

    BOOL current = FALSE;
    uint64 correlation_id = 0U;
    pthread_mutex_lock( &_request_generation_lock );
    if ( queue->count > 0U ) {
        const thumbdv_request request = queue->values[queue->head];
        queue->head = ( queue->head + 1U ) % THUMBDV_REQUEST_GENERATION_QUEUE_LENGTH;
        queue->count--;
        current = request.generation == queue->current;
        correlation_id = request.correlation_id;
    }

    if ( current ) {
        desc->correlation_id = correlation_id;
        pthread_rwlock_wrlock( list_lock );
        _thumbDVListLinkTailLocked( root,
                                    desc,
                                    count,
                                    buffering,
                                    buffering_target,
                                    log_buffering );
        pthread_rwlock_unlock( list_lock );
    }
    pthread_mutex_unlock( &_request_generation_lock );

    if ( !current ) {
        hal_BufferRelease( &desc );
    }
    return current;
}

static BufferDescriptor _thumbDVEncodedList_UnlinkHead(void ) {
    BufferDescriptor buf_desc = NULL;
    pthread_rwlock_wrlock( &_encoded_list_lock );


    if ( _encoded_root == NULL || _encoded_root->next == NULL ) {
        output( "Attempt to unlink from a NULL head" );
        pthread_rwlock_unlock( &_encoded_list_lock );
        return NULL;
    }

    if ( _encoded_buffering ) {
        pthread_rwlock_unlock( &_encoded_list_lock );
        return NULL;
    }

    if ( _encoded_root->next != _encoded_root )
        buf_desc = _encoded_root->next;

    if ( buf_desc != NULL ) {
        // make sure buffer exists and is actually linked
        if ( !buf_desc || !buf_desc->prev || !buf_desc->next ) {
            output( "Invalid buffer descriptor" );
            buf_desc = NULL;
        } else {
            buf_desc->next->prev = buf_desc->prev;
            buf_desc->prev->next = buf_desc->next;
            buf_desc->next = NULL;
            buf_desc->prev = NULL;

            if ( _encoded_count > 0 ) _encoded_count--;
        }
    } else {
        if ( !_encoded_buffering ) output( "Encoded list now buffering\n" );

        _encoded_buffering = TRUE;
    }

    pthread_rwlock_unlock( &_encoded_list_lock );
    return buf_desc;
}

static BufferDescriptor _thumbDVDecodedList_UnlinkHead( void ) {
    BufferDescriptor buf_desc = NULL;
    pthread_rwlock_wrlock( &_decoded_list_lock );

    if ( _decoded_root == NULL || _decoded_root->next == NULL ) {
        output( "Attempt to unlink from a NULL head" );
        pthread_rwlock_unlock( &_decoded_list_lock );
        return NULL;
    }

    if ( _decoded_buffering ) {
        pthread_rwlock_unlock( &_decoded_list_lock );
        return NULL;
    }

    if ( _decoded_root->next != _decoded_root ) {
        buf_desc = _decoded_root->next;
    }

    if ( buf_desc != NULL ) {
        //output("0");
        // make sure buffer exists and is actually linked
        if ( !buf_desc || !buf_desc->prev || !buf_desc->next ) {
            output( "Invalid buffer descriptor" );
            buf_desc = NULL;
        } else {
            buf_desc->next->prev = buf_desc->prev;
            buf_desc->prev->next = buf_desc->next;
            buf_desc->next = NULL;
            buf_desc->prev = NULL;

            if ( _decoded_count > 0 ) _decoded_count--;
        }
    } else {
        if ( !_decoded_buffering )
            //output( "DecodedList now Buffering \n" );

        _decoded_buffering = TRUE;
    }

    pthread_rwlock_unlock( &_decoded_list_lock );
    return buf_desc;
}

void thumbDV_flushLists(void)
{
    pthread_mutex_lock( &_request_generation_lock );
    _encoded_requests.current++;
    _decoded_requests.current++;
    _thumbDVPurgeList( _encoded_root,
                       &_encoded_list_lock,
                       &_encoded_count,
                       &_encoded_buffering );
    _thumbDVPurgeList( _decoded_root,
                       &_decoded_list_lock,
                       &_decoded_count,
                       &_decoded_buffering );
    pthread_mutex_unlock( &_request_generation_lock );
}

void thumbDV_dump( char * text, unsigned char * data, unsigned int length ) {
    unsigned int offset = 0U;
    unsigned int i;

    output( "%s", text );
    output( "\n" );

    while ( length > 0U ) {
        unsigned int bytes = ( length > 16U ) ? 16U : length;

        output( "%04X:  ", offset );

        for ( i = 0U; i < bytes; i++ )
            output( "%02X ", data[offset + i] );

        for ( i = bytes; i < 16U; i++ )
            output( "   " );

        output( "   *" );

        for ( i = 0U; i < bytes; i++ ) {
            unsigned char c = data[offset + i];

            if ( isprint( c ) )
                output( "%c", c );
            else
                output( "." );
        }

        output( "*\n" );

        offset += 16U;

        if ( length >= 16U )
            length -= 16U;
        else
            length = 0U;
    }
}

static int thumbDV_writeSerial( FT_HANDLE handle , unsigned char * buffer, uint32 bytes )
{
    FT_STATUS status = FT_OK;
    DWORD written = 0;

    if ( handle != NULL )
    {
		//FT_SetRts(handle);
        status = FT_Write(handle, buffer, bytes, &written);

        if ( status != FT_OK || written != bytes ) {
            const FT_STATUS effective_status = status != FT_OK ? status : FT_IO_ERROR;
            output( ANSI_RED "Could not write to serial port. status = %d\n",
                    effective_status );
            if ( status == FT_OK ) {
                _thumbDVSetLastError(
                    "ThumbDV serial write was incomplete (%lu of %lu bytes)",
                    (unsigned long)written, (unsigned long)bytes );
            } else {
                _thumbDVSetLastError( "ThumbDV serial write failed (status %lu, %lu of %lu bytes): %s",
                                      (unsigned long)effective_status,
                                      (unsigned long)written, (unsigned long)bytes,
                                      AetherSerial_GetLastError() );
            }
            return effective_status;
        }
        //FT_ClrRts(handle);
    }
    else
    {
        output( ANSI_RED "Could not write to serial port. Timeout\n" ANSI_WHITE );
        _thumbDVSetLastError( "ThumbDV serial handle is unavailable" );
        return FT_INVALID_HANDLE;
    }

    return status;
}

static BOOL _thumbDVHasAmbe3000ProductId(const unsigned char* data, size_t length)
{
    static const char family[] = "AMBE3000";
    const size_t family_length = sizeof(family) - 1U;
    const size_t max_product_id_bytes = 16U;
    if (length <= family_length || memcmp(data, family, family_length) != 0) {
        return FALSE;
    }

    // DVSI bounds the NUL-terminated product ID to 16 bytes. A variant
    // suffix may follow the family name before the terminator.
    const size_t limit = length < max_product_id_bytes ? length : max_product_id_bytes;
    for (size_t i = family_length; i < limit; ++i) {
        const unsigned char ch = data[i];
        if (ch == '\0') {
            return TRUE;
        }
        if (!(ch >= 'A' && ch <= 'Z') && !(ch >= '0' && ch <= '9')) {
            return FALSE;
        }
    }
    return FALSE;
}

static int _check_serial( FT_HANDLE handle )
{
	int ret  = 0;
    unsigned char reset[5] = { 0x61, 0x00, 0x01, 0x00, 0x33 };

    _last_control_field = 0xffU;
    if ( thumbDV_writeSerial( handle, reset, 5 ) != FT_OK ) {
        return -1;
    }
    ret = thumbDV_processSerial(handle);

    if ( ret != 0 || _last_control_field != AMBE3000_READY_FIELD )
    {
        output( "Could not reset serial port FD = %p \n", (void*)handle );
        _thumbDVSetLastError( "No valid DV3000 reset response was received" );
        return -1;
    }

    unsigned char get_prodID[5] = {0x61, 0x00, 0x01, 0x00, 0x30 };
    _last_control_field = 0xffU;
    if ( thumbDV_writeSerial( handle, get_prodID, 5 ) != FT_OK ) {
        return -1;
    }
    ret = thumbDV_processSerial(handle);

    if ( ret != 0 || _last_control_field != 0x30U )
    {
        output( "Could not read the DV3000 product ID from FD = %p \n", (void*)handle );
        _thumbDVSetLastError( "No valid DV3000 product-ID response was received" );
        return -1;
    }

    return 0 ;
}

static BOOL _configure_serial( FT_HANDLE handle, ULONG baud, USHORT flow_control )
{
    FT_STATUS status = FT_SetBaudRate( handle, baud );
    if ( status != FT_OK ) {
        _thumbDVSetLastError( "Unable to set ThumbDV baud rate %lu (status %lu): %s",
                              (unsigned long)baud, (unsigned long)status,
                              AetherSerial_GetLastError() );
        return FALSE;
    }
    status = FT_SetDataCharacteristics( handle, FT_BITS_8, FT_STOP_BITS_1,
                                        FT_PARITY_NONE );
    if ( status != FT_OK ) {
        _thumbDVSetLastError( "Unable to configure ThumbDV framing (status %lu): %s",
                              (unsigned long)status, AetherSerial_GetLastError() );
        return FALSE;
    }
    status = FT_SetTimeouts( handle, 0, 0 );
    if ( status != FT_OK ) {
        _thumbDVSetLastError( "Unable to configure ThumbDV timeouts (status %lu): %s",
                              (unsigned long)status, AetherSerial_GetLastError() );
        return FALSE;
    }
    status = FT_SetFlowControl( handle, flow_control, 0, 0 );
    if ( status != FT_OK ) {
        _thumbDVSetLastError( "Unable to configure ThumbDV flow control (status %lu): %s",
                              (unsigned long)status, AetherSerial_GetLastError() );
        return FALSE;
    }

    status = FT_SetLatencyTimer( handle, 5U );
    if ( status == FT_NOT_SUPPORTED ) {
        if ( !_latency_timer_notice_emitted ) {
            output( "ThumbDV: the OS serial API does not expose the FTDI latency timer; continuing.\n" );
            _latency_timer_notice_emitted = TRUE;
        }
        AetherSerial_ClearLastError();
    } else if ( status != FT_OK ) {
        _thumbDVSetLastError( "Unable to configure ThumbDV latency (status %lu): %s",
                              (unsigned long)status, AetherSerial_GetLastError() );
        return FALSE;
    }
    return TRUE;
}

static FT_HANDLE _thumbDVOpenFallback( FT_DEVICE_LIST_INFO_NODE device )
{
    FT_HANDLE handle = NULL;
    FT_STATUS status = FT_OpenEx(device.SerialNumber, FT_OPEN_BY_SERIAL_NUMBER, &handle);

    if ( status != FT_OK || handle == NULL )
    {
        if ( device.SerialNumber[0] != '\0' )
            output("Error opening device %s - error 0x%X\n", device.SerialNumber, status);
        else
            output("Error opening device - error 0x%X\n", status);

        _thumbDVSetLastError( "Unable to reopen ThumbDV device %s (status %lu): %s",
                              device.SerialNumber,
                              (unsigned long)status,
                              AetherSerial_GetLastError() );

        return NULL;
    }

    if ( !_configure_serial( handle, FT_BAUD_230400, FT_FLOW_NONE ) ) {
        output( "Could not configure ThumbDV at 230400 Baud\n" );
        FT_Close( handle );
        return NULL;
    }

    if ( _check_serial( handle ) != 0 ) {
        output( "Could not detect ThumbDV at 230400 Baud\n" );
        FT_Close(handle);
        handle = NULL;
        return NULL;
    }

    return handle;
}

FT_HANDLE thumbDV_openSerial( FT_DEVICE_LIST_INFO_NODE device )
{
    //struct termios tty;
    FT_HANDLE handle = NULL;
    FT_STATUS status = FT_OK;
    output("Trying to open serial port %s \n", device.SerialNumber);

    status = FT_OpenEx(device.SerialNumber, FT_OPEN_BY_SERIAL_NUMBER, &handle);

    if ( status != FT_OK || handle == NULL )
    {
        if ( device.SerialNumber[0] != '\0' )
            output("Error opening device %s - error 0x%X\n", device.SerialNumber, status);
        else
            output("Error opening device - error 0x%X\n", status);

        _thumbDVSetLastError( "Unable to open ThumbDV device %s (status %lu): %s",
                              device.SerialNumber,
                              (unsigned long)status,
                              AetherSerial_GetLastError() );

        return NULL;
    }

    if ( !_configure_serial( handle, FT_BAUD_460800, FT_FLOW_RTS_CTS ) ) {
        output( "Could not configure ThumbDV at 460800 Baud. Trying 230400\n" );
        FT_Close( handle );
        handle = NULL;
    }

/*
    tty.c_cflag = ( tty.c_cflag & ~CSIZE ) | CS8;
    tty.c_iflag &= ~IGNBRK;
    tty.c_lflag = 0;

    tty.c_oflag = 0;
    tty.c_cc[VMIN]  = 1;
    tty.c_cc[VTIME] = 5;

    tty.c_iflag &= ~( IXON | IXOFF | IXANY );

    tty.c_cflag |= ( CLOCAL | CREAD );

    tty.c_cflag &= ~( PARENB | PARODD );
    tty.c_cflag &= ~CSTOPB;
    tty.c_cflag &= ~CRTSCTS;

    if ( tcsetattr( fd, TCSANOW, &tty ) != 0 ) {
        output( "ThumbDV: error %d from tcsetattr\n", errno );
        close( fd );
        return -1;
    }
*/
    if ( handle != NULL ) {
        if ( _check_serial(handle) == 0 ) {
            return handle;
        }
        output( "Could not detect ThumbDV at 460800 Baud. Trying 230400\n" );
        FT_Close(handle);
        handle = (FT_HANDLE)NULL;
    }

    char first_error[sizeof(_thumbDV_last_error)];
    snprintf(first_error, sizeof(first_error), "%s", thumbDV_lastError());
    handle = _thumbDVOpenFallback(device);
    if (handle == NULL) {
        char fallback_error[sizeof(_thumbDV_last_error)];
        snprintf(fallback_error, sizeof(fallback_error), "%s", thumbDV_lastError());
        _thumbDVSetLastError("460800 baud: %.230s; 230400 baud: %.230s", first_error, fallback_error);
    }
    return handle;
}

static BOOL _openSerialOnce( FT_HANDLE * handle )
{
    DWORD numDevs = 0;
    FT_DEVICE_LIST_INFO_NODE * devInfo = NULL;
    FT_STATUS status = FT_CreateDeviceInfoList( &numDevs );
    *handle = NULL;

    if ( status != FT_OK ) {
        _thumbDVSetLastError( "Unable to enumerate ThumbDV serial devices (status %lu): %s",
                              (unsigned long)status, AetherSerial_GetLastError() );
        return FALSE;
    }
    if ( numDevs == 0U ) {
        _thumbDVSetLastError( "The configured ThumbDV serial device was not found" );
        return FALSE;
    }

    devInfo = (FT_DEVICE_LIST_INFO_NODE *)safe_malloc(
        sizeof(FT_DEVICE_LIST_INFO_NODE) * numDevs );
    status = FT_GetDeviceInfoList( devInfo, &numDevs );
    if ( status != FT_OK ) {
        _thumbDVSetLastError( "Unable to read ThumbDV serial device information (status %lu): %s",
                              (unsigned long)status, AetherSerial_GetLastError() );
        safe_free( devInfo );
        return FALSE;
    }

    for ( DWORD i = 0U; i < numDevs; i++ ) {
        *handle = thumbDV_openSerial( devInfo[i] );
        if ( *handle != NULL ) {
            break;
        }
    }
    safe_free( devInfo );
    return *handle != NULL;
}

int thumbDV_probeConfiguredSerial( void )
{
    FT_HANDLE handle = NULL;
    if ( !_openSerialOnce( &handle ) ) {
        return -1;
    }
    const FT_STATUS closeStatus = FT_Close( handle );
    if ( closeStatus != FT_OK ) {
        _thumbDVSetLastError( "ThumbDV probe succeeded but closing the serial device failed: %s",
                              AetherSerial_GetLastError() );
        return -1;
    }
    return 0;
}

static int _thumbDVCheckInitReply( unsigned char command,
                                   const unsigned char * packet,
                                   unsigned int length )
{
    const unsigned char * payload = packet + AMBE3000_HEADER_LEN;
    if ( packet[3] != AMBE3000_CTRL_PKT_TYPE || length == 0U ) {
        _thumbDVSetLastError( "Expected a DV3000 initialization response for command 0x%02X",
                              command );
        return FT_OTHER_ERROR;
    }
    if ( payload[0] != command ) {
        _thumbDVSetLastError( "DV3000 initialization response field 0x%02X did not match command 0x%02X",
                              payload[0], command );
        return FT_OTHER_ERROR;
    }

    // DVSI AMBE-3000F v4.0, tables 46–97. Setup replies after disabling
    // parity carry either a readback value or a zero command result.
    switch ( command ) {
    case 0x31U:
        if ( length >= 3U && length <= 49U && payload[1] != '\0'
             && memchr( payload + 1, '\0', length - 1U ) == payload + length - 1U ) {
            return FT_OK;
        }
        break;
    case 0x37U:
        if ( length == 4U ) {
            return FT_OK;
        }
        break;
    default:
        if ( length == 2U ) {
            if ( payload[1] == 0U ) {
                return FT_OK;
            }
            _thumbDVSetLastError( "DV3000 initialization response for command 0x%02X returned status 0x%02X",
                                  command, payload[1] );
            return FT_OTHER_ERROR;
        }
        break;
    }

    _thumbDVSetLastError( "Malformed DV3000 initialization response for command 0x%02X (%u payload bytes)",
                          command, length );
    return FT_OTHER_ERROR;
}

static FT_STATUS _thumbDVCheckResponseDeadline( const struct timespec* deadline,
                                                const char* timeout_message )
{
    struct timespec now;
    if ( clock_gettime( CLOCK_MONOTONIC, &now ) != 0 ) {
        _thumbDVSetLastError( "Unable to read the DV3000 response clock: %s",
                              strerror( errno ) );
        return FT_OTHER_ERROR;
    }
    if ( now.tv_sec > deadline->tv_sec
         || ( now.tv_sec == deadline->tv_sec && now.tv_nsec >= deadline->tv_nsec ) ) {
        output( "%s\n", timeout_message );
        _thumbDVSetLastError( "%s", timeout_message );
        return FT_OTHER_ERROR;
    }
    return FT_OK;
}

static FT_STATUS _thumbDVWaitForSerialBytes( FT_HANDLE handle, DWORD needed,
                                            const struct timespec* deadline,
                                            const char* timeout_message )
{
#ifdef _WIN32
    const uint32 poll_sleep_us = 1000U;
#else
    const uint32 poll_sleep_us = 100U;
#endif
    for ( ;; ) {
        DWORD available = 0;
        const FT_STATUS status = FT_GetStatus( handle, &available, NULL, NULL );
        if ( status != FT_OK ) {
            _thumbDVSetLastError( "Unable to query the ThumbDV receive queue (status %lu): %s",
                                  (unsigned long)status, AetherSerial_GetLastError() );
            return status;
        }
        const FT_STATUS deadline_status = _thumbDVCheckResponseDeadline( deadline, timeout_message );
        if ( deadline_status != FT_OK || available >= needed ) {
            return deadline_status;
        }
        usleep( poll_sleep_us );
    }
}

static int _thumbDVProcessSerial( FT_HANDLE handle, const unsigned char * init_command )
{
    unsigned char buffer[BUFFER_LENGTH] = {0};
    DWORD rx_bytes = 0;
    struct timespec deadline;
    if ( clock_gettime( CLOCK_MONOTONIC, &deadline ) != 0 ) {
        _thumbDVSetLastError( "Unable to read the DV3000 response clock: %s",
                              strerror( errno ) );
        return FT_OTHER_ERROR;
    }
    const long response_timeout_ns = 100000000L;
    deadline.tv_nsec += response_timeout_ns;
    if ( deadline.tv_nsec >= 1000000000L ) {
        ++deadline.tv_sec;
        deadline.tv_nsec -= 1000000000L;
    }
    const char* header_timeout = "Timed out waiting for a DV3000 packet header";
    const char* payload_timeout = "Timed out waiting for a complete DV3000 packet";
    FT_STATUS status = _thumbDVWaitForSerialBytes( handle, AMBE3000_HEADER_LEN,
                                                  &deadline, header_timeout );
    if ( status != FT_OK ) {
        return status;
    }
    status = FT_Read(handle, buffer, AMBE3000_HEADER_LEN, &rx_bytes);

    if ( status != FT_OK || rx_bytes != AMBE3000_HEADER_LEN)
    {
        output( ANSI_RED "ThumbDV: Process serial. error when reading from the serial port, len = %d, status=%d\n" ANSI_WHITE, rx_bytes, status );
        if ( status == FT_OK ) {
            _thumbDVSetLastError(
                "DV3000 packet header was incomplete (%lu of %u bytes)",
                (unsigned long)rx_bytes, AMBE3000_HEADER_LEN );
        } else {
            _thumbDVSetLastError( "Unable to read a DV3000 packet header (status %lu): %s",
                                  (unsigned long)status, AetherSerial_GetLastError() );
        }
        return 1;
    }
    status = _thumbDVCheckResponseDeadline( &deadline, header_timeout );
    if ( status != FT_OK ) {
        return status;
    }

    if ( buffer[0U] != AMBE3000_START_BYTE ) {
        output( ANSI_RED "ThumbDV: unknown byte from the DV3000, 0x%02X\n" ANSI_WHITE, buffer[0U] );
        _thumbDVSetLastError( "DV3000 returned an invalid packet start byte 0x%02X",
                              buffer[0U] );
        return FT_OTHER_ERROR;
    }

    unsigned int respLen = buffer[1U] * 256U + buffer[2U];
    if ( respLen > BUFFER_LENGTH - AMBE3000_HEADER_LEN ) {
        output( ANSI_RED "ThumbDV: serial packet too large, len=%u max=%u\n" ANSI_WHITE,
                respLen, BUFFER_LENGTH - AMBE3000_HEADER_LEN );
        _thumbDVSetLastError( "DV3000 returned an oversized packet (%u bytes)", respLen );
        return FT_OTHER_ERROR;
    }

    status = _thumbDVWaitForSerialBytes( handle, respLen, &deadline, payload_timeout );
    if ( status != FT_OK ) {
        return status;
    }
    status = FT_Read(handle, buffer + AMBE3000_HEADER_LEN , respLen, &rx_bytes);

    if ( status != FT_OK || rx_bytes != respLen )
    {
        output( ANSI_RED "ThumbDV: Process serial. error when reading from the serial port, len = %d, status=%d\n" ANSI_WHITE, rx_bytes, status );
        if ( status == FT_OK ) {
            _thumbDVSetLastError(
                "DV3000 packet payload was incomplete (%lu of %u bytes)",
                (unsigned long)rx_bytes, respLen );
        } else {
            _thumbDVSetLastError( "Unable to read a DV3000 packet payload (status %lu): %s",
                                  (unsigned long)status, AetherSerial_GetLastError() );
        }
        return FT_OTHER_ERROR;
    }
    status = _thumbDVCheckResponseDeadline( &deadline, payload_timeout );
    if ( status != FT_OK ) {
        return status;
    }

    if ( init_command != NULL ) {
        thumbDV_dump( ANSI_YELLOW "Serial data" ANSI_WHITE, buffer,
                      respLen + AMBE3000_HEADER_LEN );
        return _thumbDVCheckInitReply( *init_command, buffer, respLen );
    }

    respLen += AMBE3000_HEADER_LEN;

    const unsigned char packet_type = buffer[3];

    //thumbDV_dump("Serial data", buffer, respLen);
    if ( packet_type == AMBE3000_CTRL_PKT_TYPE ) {
        if ( respLen >= AMBE3000_HEADER_LEN + 1U ) {
            _last_control_field = buffer[AMBE3000_HEADER_LEN];
            if (_last_control_field == 0x30U
                    && !_thumbDVHasAmbe3000ProductId(buffer + AMBE3000_HEADER_LEN + 1U,
                                                     respLen - AMBE3000_HEADER_LEN - 1U)) {
                _last_control_field = 0xffU;
            }
        }
        thumbDV_dump( ANSI_YELLOW "Serial data" ANSI_WHITE, buffer, respLen );
    } else if ( packet_type == AMBE3000_CHAN_PKT_TYPE ) {
        if ( respLen != AMBE3000_HEADER_LEN + 2U + THUMBDV_DSTAR_AMBE_BYTES
             || buffer[AMBE3000_HEADER_LEN] != 0x01U
             || buffer[AMBE3000_HEADER_LEN + 1U] != 8U * THUMBDV_DSTAR_AMBE_BYTES ) {
            _thumbDVSetLastError( "Invalid DV3000 D-STAR channel reply (%u bytes)", respLen );
            return FT_OTHER_ERROR;
        }
        if ( !_thumbDVQueueResponseIfCurrent( &_encoded_requests,
                                              _encoded_root,
                                              &_encoded_list_lock,
                                              &_encoded_count,
                                              &_encoded_buffering,
                                              _encode_buffering_target,
                                              TRUE,
                                              buffer,
                                              respLen ) ) {
            output( "AETHER_DSTAR_DIAG stale_thumbdv_response type=encoded\n" );
        }
    } else if ( packet_type == AMBE3000_SPEECH_PKT_TYPE ) {
        const unsigned int speech_length = AMBE3000_HEADER_LEN + 2U
            + 2U * THUMBDV_DSTAR_PCM_SAMPLES;
        // SPEECHD has a one-byte count. A complete DCMODE field may follow.
        const BOOL has_dcmode = respLen == speech_length + 3U && buffer[speech_length] == 0x02U;
        if ( ( respLen != speech_length && !has_dcmode )
             || buffer[AMBE3000_HEADER_LEN] != 0x00U
             || buffer[AMBE3000_HEADER_LEN + 1U] != THUMBDV_DSTAR_PCM_SAMPLES ) {
            _thumbDVSetLastError( "Invalid DV3000 D-STAR speech reply (%u bytes)", respLen );
            return FT_OTHER_ERROR;
        }
        if ( !_thumbDVQueueResponseIfCurrent( &_decoded_requests,
                                              _decoded_root,
                                              &_decoded_list_lock,
                                              &_decoded_count,
                                              &_decoded_buffering,
                                              _buffering_target,
                                              FALSE,
                                              buffer,
                                              respLen ) ) {
            output( "AETHER_DSTAR_DIAG stale_thumbdv_response type=decoded\n" );
        }
    } else {
        output( ANSI_RED "Unrecognized packet type 0x%02X ", packet_type );
        _thumbDVSetLastError( "DV3000 returned unsupported packet type 0x%02X",
                              packet_type );
        return FT_OTHER_ERROR;

    }


    return FT_OK;
}

int thumbDV_processSerial( FT_HANDLE handle )
{
    return _thumbDVProcessSerial( handle, NULL );
}

int thumbDV_unlinkAudio(short * speech_out)
{
    int32 samples_returned = 0;
    if ( speech_out == NULL ) {
        return samples_returned;
    }

    BufferDescriptor desc = _thumbDVDecodedList_UnlinkHead();
    uint32 samples_in_speech_packet = 0;

    if ( desc != NULL ) {
        if ( desc->num_samples < 6U ) {
            output( ANSI_YELLOW "ThumbDV: dropping short speech packet, len=%u\n" ANSI_WHITE,
                    desc->num_samples );
            hal_BufferRelease(&desc);
            return samples_returned;
        }

        samples_in_speech_packet = ( ( unsigned char * )desc->buf_ptr )[5];
        uint32 max_samples_in_packet = ( desc->num_samples - 6U ) / 2U;
        if ( samples_in_speech_packet > max_samples_in_packet ) {
            output( ANSI_YELLOW "ThumbDV: clipping speech packet samples from %u to %u\n" ANSI_WHITE,
                    samples_in_speech_packet, max_samples_in_packet );
            samples_in_speech_packet = max_samples_in_packet;
        }
        if ( samples_in_speech_packet > THUMBDV_DSTAR_PCM_SAMPLES ) {
            output( ANSI_YELLOW "ThumbDV: clipping speech output samples from %u to %u\n" ANSI_WHITE,
                    samples_in_speech_packet, THUMBDV_DSTAR_PCM_SAMPLES );
            samples_in_speech_packet = THUMBDV_DSTAR_PCM_SAMPLES;
        }

        unsigned char * idx = &( ( ( unsigned char * )desc->buf_ptr )[6] );
        uint32 i = 0;

        for ( i = 0; i < samples_in_speech_packet; i++, idx += 2 ) {
            speech_out[i] = ( idx[0] << 8 ) + idx[1];
        }

        samples_returned = samples_in_speech_packet;

        if ( samples_returned != 160 ) output( "Rate Mismatch expected %d got %d\n", 160, samples_returned );

//        safe_free( desc );
        hal_BufferRelease(&desc);
    } else {
        /* Do nothing for now */
    }

    return samples_returned;
}

static BOOL _thumbDVSubmitRequest( thumbdv_request_generation_queue * queue,
                                  FT_HANDLE handle, unsigned char * packet,
                                  uint32 length, uint64 correlation_id )
{
    // Serialize submissions while allowing replies and queue flushes during I/O.
    pthread_mutex_lock( &_request_submit_lock );
    pthread_mutex_lock( &_request_generation_lock );
    const BOOL has_space = queue->count < THUMBDV_REQUEST_GENERATION_QUEUE_LENGTH;
    const uint32 generation = queue->current;
    pthread_mutex_unlock( &_request_generation_lock );

    if ( !has_space ) {
        const uint64 refused = queue == &_decoded_requests ? ++_refused_decodes : 0U;
        pthread_mutex_unlock( &_request_submit_lock );
        if ( refused == 1U || ( refused != 0U && refused % 100U == 0U ) ) {
            output( "AETHER_DSTAR_DIAG thumbdv_decode_queue_full count=%llu limit=%u\n",
                    (unsigned long long)refused, (unsigned int)THUMBDV_REQUEST_GENERATION_QUEUE_LENGTH );
        }
        _thumbDVSetLastError( "ThumbDV request queue is full" );
        return FALSE;
    }
    if ( thumbDV_writeSerial( handle, packet, length ) != FT_OK ) {
        pthread_mutex_unlock( &_request_submit_lock );
        return FALSE;
    }

    // A flush during the write invalidates this reply without removing its slot.
    pthread_mutex_lock( &_request_generation_lock );
    _thumbDVAppendRequestLocked( queue, generation, correlation_id );
    pthread_mutex_unlock( &_request_generation_lock );
    sem_post( &_read_sem );
    pthread_mutex_unlock( &_request_submit_lock );
    return TRUE;
}

void thumbDV_decode( FT_HANDLE handle, unsigned char * packet_in, uint8 bytes_in_packet ) {
    unsigned char full_packet[15] = {0};

    if ( packet_in != NULL && bytes_in_packet >= THUMBDV_DSTAR_AMBE_BYTES && handle != NULL ) {
        full_packet[0] = 0x61;
        full_packet[1] = 0x00;
        full_packet[2] = 0x0B;
        full_packet[3] = 0x01;
        full_packet[4] = 0x01;
        full_packet[5] = 0x48;
        memcpy( full_packet + 6U, packet_in, THUMBDV_DSTAR_AMBE_BYTES );

//        thumbDV_dump("Just AMBE", packet_in, 9);
//        thumbDV_dump("Encoded packet:", full_packet, 15);
        ( void )_thumbDVSubmitRequest( &_decoded_requests, handle, full_packet,
                                       sizeof( full_packet ), 0U );
    }
}

BOOL thumbDV_submitEncode( FT_HANDLE handle,
                           const short * speech_in,
                           uint8 num_of_samples,
                           uint64 correlation_id )
{
    if ( speech_in == NULL || num_of_samples == 0U || handle == NULL ) {
        return FALSE;
    }

    unsigned char packet[THUMBDV_MAX_PACKET_LEN];
    uint16 speech_d_bytes = num_of_samples * sizeof( uint16 ); /* Should be 2 times the number of samples */

    /* Calculate length of packet NOT including the full header just the type field*/
    uint16 length = 0;
    /* Includes Channel Field and SpeechD Field Header */
    length += AMBE3000_SPEECHD_HEADER_LEN;
    length += speech_d_bytes;

    /* Will be used to write fields into packet */
    unsigned char * idx = &packet[0];

    *( idx++ ) = AMBE3000_START_BYTE;
    /* Length split into two bytes */
    *( idx++ ) = length >> 8;
    *( idx++ ) = length & 0xFF;
    /* SPEECHD Type */
    *( idx++ ) = AMBE3000_SPEECH_PKT_TYPE;
    /* Channel0 Identifier */
    *( idx++ ) = 0x40;
    /* SPEEECHD Identifier */
    *( idx++ ) = 0x00;
    /* SPEECHD No of Samples */
    *( idx++ ) = num_of_samples;
    uint32 i = 0;
//    output("Num of Samples = 0x%X\n", num_of_samples);

#ifdef WOOT
    output( "Encode Packet Header = " );
    unsigned char * p = &packet[0];
    i = 0;

    for ( i = 0 ; i < 7 ; i++ ) {

        output( "%02X ", *p );
        p++;
    }

    output( "\n" );

#endif
    //memcpy(idx, speech_in, speech_d_bytes);
    i = 0;

    for ( i = 0 ; i < num_of_samples ; i++, idx += 2 ) {
        idx[0] = speech_in[i] >> 8;
        idx[1] = ( speech_in[i] & 0x00FF ) ;
    }

    return _thumbDVSubmitRequest( &_encoded_requests, handle, packet,
                                  length + AMBE3000_HEADER_LEN, correlation_id );
}

int thumbDV_takeEncoded( unsigned char * packet_out,
                         uint8 packet_capacity,
                         uint64 * correlation_id )
{
    if ( packet_out == NULL || packet_capacity == 0U ) {
        return 0;
    }
    int32 samples_returned = 0;
    BufferDescriptor desc = _thumbDVEncodedList_UnlinkHead();

    if ( desc != NULL ) {
        if ( desc->num_samples > 6U ) {
            uint32 encoded_bytes = desc->sample_size * ( desc->num_samples - 6U );
            if ( encoded_bytes > packet_capacity ) {
                output( ANSI_YELLOW "ThumbDV: clipping encoded AMBE bytes from %u to %u\n" ANSI_WHITE,
                        encoded_bytes, packet_capacity );
                encoded_bytes = packet_capacity;
            }
            if ( encoded_bytes > THUMBDV_DSTAR_AMBE_BYTES ) {
                output( ANSI_YELLOW "ThumbDV: clipping encoded D-Star AMBE bytes from %u to %u\n" ANSI_WHITE,
                        encoded_bytes, THUMBDV_DSTAR_AMBE_BYTES );
                encoded_bytes = THUMBDV_DSTAR_AMBE_BYTES;
            }
            memcpy( packet_out, ( ( const unsigned char * )desc->buf_ptr ) + 6,
                    encoded_bytes );
            samples_returned = encoded_bytes;
            if ( correlation_id != NULL ) {
                *correlation_id = desc->correlation_id;
            }
        } else {
            output( ANSI_YELLOW "ThumbDV: dropping short encoded packet, len=%u\n" ANSI_WHITE,
                    desc->num_samples );
        }
        //safe_free( desc );
        hal_BufferRelease(&desc);
        //thumbDV_dump(ANSI_BLUE "Coded Packet" ANSI_WHITE, packet_out, desc->num_samples - 6);

    } else {
        /* Do nothing for now */
    }

    return samples_returned;
}

uint32 thumbDV_pendingEncodeRequests( void )
{
    return _thumbDVCurrentRequestCount( &_encoded_requests );
}

uint32 thumbDV_encodeOutstanding( void )
{
    uint32 pending = 0U;
    pthread_mutex_lock( &_request_generation_lock );
    for ( uint32 i = 0U; i < _encoded_requests.count; i++ ) {
        const uint32 index = ( _encoded_requests.head + i )
            % THUMBDV_REQUEST_GENERATION_QUEUE_LENGTH;
        if ( _encoded_requests.values[index].generation
             == _encoded_requests.current ) {
            pending++;
        }
    }
    pthread_rwlock_rdlock( &_encoded_list_lock );
    const uint32 available = _encoded_count;
    pthread_rwlock_unlock( &_encoded_list_lock );
    pthread_mutex_unlock( &_request_generation_lock );
    return UINT32_MAX - pending < available
        ? UINT32_MAX
        : pending + available;
}

static BOOL _initializeSerial( FT_HANDLE handle )
{
    unsigned char disable_parity[6] = {0x61, 0x00, 0x02, 0x00, 0x3F, 0x00};
    unsigned char get_version[5] = {0x61, 0x00, 0x01, 0x00, 0x31};
    unsigned char read_cfg[5] = {0x61, 0x00, 0x01, 0x00, 0x37};
    unsigned char dstar_mode[17] = {0x61, 0x00, 0x0D, 0x00, 0x0A, 0x01, 0x30, 0x07, 0x63, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48};
    unsigned char pkt_init[6] = { 0x61, 0x00, 0x02, 0x00, 0x0B, 0x07 };
    unsigned char pkt_gain[7] = { 0x61, 0x00, 0x03, 0x00, 0x4B, 0x00, 0x00 };
    unsigned char pkt_compand[6] = { 0x61, 0x00, 0x02, 0x00, 0x32, 0x00 };
    unsigned char pkt_fmt[7] = {0x61, 0x00, 0x3, 0x00, 0x15, 0x00, 0x00};

    unsigned char * commands[] = {
        disable_parity, get_version, read_cfg, dstar_mode,
        pkt_init, pkt_gain, pkt_compand, pkt_fmt
    };
    const uint32 lengths[] = { 6U, 5U, 5U, 17U, 6U, 7U, 6U, 7U };
    for ( uint32 i = 0U; i < sizeof( lengths ) / sizeof( lengths[0] ); i++ ) {
        const unsigned char * command = &commands[i][AMBE3000_HEADER_LEN];
        if ( thumbDV_writeSerial( handle, commands[i], lengths[i] ) != FT_OK
             || _thumbDVProcessSerial( handle, command ) != FT_OK ) {
            char detail[sizeof( _thumbDV_last_error )];
            snprintf( detail, sizeof( detail ), "%s", thumbDV_lastError() );
            _thumbDVSetLastError( "ThumbDV initialization command 0x%02X failed: %s",
                                  *command, detail );
            return FALSE;
        }
    }
    return TRUE;
}

#ifdef AETHER_DSTAR_TESTING
BOOL thumbDV_testInitializeSerial( FT_HANDLE handle )
{
    return _initializeSerial( handle );
}
#endif

static BOOL _failFastPolicy( BOOL initial_connection, const char * value )
{
    return initial_connection && value != NULL && strcmp( value, "0" ) != 0;
}

static BOOL _drainReadSemaphore( void )
{
    for ( ;; ) {
        if ( sem_trywait( &_read_sem ) == 0 ) {
            continue;
        }
        if ( errno == EINTR ) {
            continue;
        }
        if ( errno == EAGAIN ) {
            return TRUE;
        }
        _thumbDVSetLastError( "Unable to drain the ThumbDV read queue: %s",
                              strerror( errno ) );
        return FALSE;
    }
}

static void * _thumbDV_readThread( void * param );

static BOOL _startReadThread( FT_HANDLE handle )
{
    _thumbDVSetReadAllowed( TRUE );
    const int status = pthread_create( &_read_thread, NULL, &_thumbDV_readThread, handle );
    if ( status != 0 ) {
        _thumbDVSetReadAllowed( FALSE );
        _thumbDVSetLastError( "Unable to start the ThumbDV reader: %s", strerror( status ) );
        return FALSE;
    }
    return TRUE;
}

static void _stopReadThread( void )
{
    _thumbDVSetReadAllowed( FALSE );
    sem_post( &_read_sem );
    const int status = pthread_join( _read_thread, NULL );
    if ( status != 0 ) {
        output( "AETHER_DV_ERROR Unable to stop the ThumbDV reader: %s\n", strerror( status ) );
        exit( 3 );
    }
}

static void _connectSerial( FT_HANDLE * ftHandle, BOOL initial_connection )
{
    output("ConnectSerial\n");

    do {
        if ( _openSerialOnce( ftHandle ) && _initializeSerial( *ftHandle ) &&
             _startReadThread( *ftHandle ) ) {
            return;
        }

        if ( *ftHandle != NULL ) {
            FT_Close( *ftHandle );
            *ftHandle = NULL;
        }

        const char * fail_fast = getenv("AETHER_DV_FAIL_FAST");
        if ( _failFastPolicy( initial_connection, fail_fast ) ) {
            output( "AETHER_DV_ERROR %s\n", thumbDV_lastError() );
            output( "Could not initialize ThumbDV serial device; exiting because fail-fast is enabled.\n" );
            exit(3);
        }
        output( "AETHER_DV_DEVICE state=waiting detail=%s\n", thumbDV_lastError() );
        usleep( 1000 * 1000 );
    } while ( *ftHandle == NULL );
}

static void * _thumbDV_readThread( void * param )
{
    FT_HANDLE handle = param;

    prctl(PR_SET_NAME, "DV-Read");

    while ( !_readThreadAbort )
    {
        sem_wait(&_read_sem);

        if (!_thumbDVReadAllowed())
        {
            break;
        }
        else
        {
            int result = thumbDV_processSerial(handle);
            // Only setup sends a reset. READY here means the device restarted
            // by itself, so its D-STAR rate and packet setup cannot be trusted.
            if ( result == FT_OK && _last_control_field == AMBE3000_READY_FIELD ) {
                _thumbDVSetLastError( "ThumbDV reset during operation; setting it up again" );
                result = FT_OTHER_ERROR;
            }
            if ( result != FT_OK ) {
                _thumbDVReportSerialFault( thumbDV_lastError() );
                output( ANSI_RED
                        "ThumbDV read parser failed; scheduling reconnect: %s"
                        ANSI_WHITE "\n",
                        thumbDV_lastError() );
                break;
            }
        }
    }
    // Restore the color before the newline: AetherSDR matches the next
    // AETHER_DV_DEVICE status at the start of its line.
    output( ANSI_YELLOW "thumbDV_readThread has exited" ANSI_WHITE "\n" );
    return 0;
}

static void _publishConnected( FT_HANDLE * handle )
{
    sched_waveform_setHandle( handle );
    output( "AETHER_DV_DEVICE state=connected\n" );
}

static void * _thumbDV_connectThread( void * param )
{
    int ret;
    DWORD rx_bytes;
    DWORD tx_bytes;
    DWORD event_dword;

    FT_HANDLE * sharedHandle = (FT_HANDLE *)param;
    FT_HANDLE handle = *sharedHandle;
    _publishConnected( &handle );

    while ( !_connectThreadAbort ) {

        //waits 1 second before checking status to prevent CPU hogging
        usleep(1000000);
        char parserFault[512] = {0};
        const BOOL parserFailed = _thumbDVTakeSerialFault(
            parserFault, sizeof( parserFault ) );
        ret = parserFailed
            ? FT_IO_ERROR
            : FT_GetStatus(handle, &rx_bytes, &tx_bytes, &event_dword);

        if (ret != FT_OK) {

            FT_HANDLE staleHandle = handle;
            char disconnectReason[512];
            snprintf( disconnectReason, sizeof( disconnectReason ), "%s",
                      parserFailed
                          ? parserFault
                          : AetherSerial_GetLastError() );

            // Stop new scheduler writes before closing the stale OS handle.
            handle = NULL;
            *sharedHandle = NULL;
            sched_waveform_setHandle(&handle);

            _stopReadThread();

            thumbDV_flushLists();
            if ( !_drainReadSemaphore() ) {
                output( "AETHER_DV_ERROR %s\n", thumbDV_lastError() );
                exit(3);
            }

            if ( staleHandle != NULL ) {
                FT_Close( staleHandle );
            }

            output("AETHER_DV_DEVICE state=disconnected detail=%s\n",
                   disconnectReason[0] != '\0'
                       ? disconnectReason
                       : "serial device no longer responds");

            // Runtime disconnects keep retrying even when startup fail-fast is enabled.
            _connectSerial(&handle, FALSE);
            _thumbDVResetRequestGenerations();
            *sharedHandle = handle;
            _publishConnected( &handle );
        }
    }
    return NULL;
}

void thumbDV_init( FT_HANDLE * handle ) {
    pthread_rwlock_init( &_encoded_list_lock, NULL );
    pthread_rwlock_init( &_decoded_list_lock, NULL );

    if ( sem_init( &_read_sem, 0, 0 ) != 0 ) {
        output( "AETHER_DV_ERROR Unable to initialize the ThumbDV read queue: %s\n",
                strerror( errno ) );
        exit( 3 );
    }

    pthread_mutex_lock( &_request_generation_lock );
    memset( &_encoded_requests, 0, sizeof( _encoded_requests ) );
    memset( &_decoded_requests, 0, sizeof( _decoded_requests ) );
    pthread_mutex_unlock( &_request_generation_lock );
    pthread_mutex_lock( &_serial_fault_lock );
    _serial_fault_pending = FALSE;
    _serial_fault_detail[0] = '\0';
    pthread_mutex_unlock( &_serial_fault_lock );

    pthread_rwlock_wrlock( &_encoded_list_lock );
    _encoded_root = ( BufferDescriptor )safe_malloc( sizeof( buffer_descriptor ) );
    memset( _encoded_root, 0, sizeof( buffer_descriptor ) );
    _encoded_root->next = _encoded_root;
    _encoded_root->prev = _encoded_root;
    pthread_rwlock_unlock( &_encoded_list_lock );

    pthread_rwlock_wrlock( &_decoded_list_lock );
    _decoded_root = ( BufferDescriptor )safe_malloc( sizeof( buffer_descriptor ) );
    memset( _decoded_root, 0, sizeof( buffer_descriptor ) );
    _decoded_root->next = _decoded_root;
    _decoded_root->prev = _decoded_root;
    pthread_rwlock_unlock( &_decoded_list_lock );

    _connectSerial(handle, TRUE);
    struct sched_param fifo_param;
    fifo_param.sched_priority = 30;
    pthread_setschedparam( _read_thread, SCHED_FIFO, &fifo_param );

    const int status = pthread_create( &_connect_thread, NULL, &_thumbDV_connectThread, handle );
    if ( status != 0 ) {
        _stopReadThread();
        FT_Close( *handle );
        *handle = NULL;
        output( "AETHER_DV_ERROR Unable to start the ThumbDV connection monitor: %s\n",
                strerror( status ) );
        exit( 3 );
    }
}

#ifdef AETHER_DSTAR_TESTING
static BOOL _thumbDVResponseIsCurrent( thumbdv_request_generation_queue * queue ) {
    return _thumbDVConsumeResponse( queue, NULL );
}

static void _thumbDVEncodedList_LinkTail( BufferDescriptor buf_desc ) {
    pthread_rwlock_wrlock( &_encoded_list_lock );
    _thumbDVListLinkTailLocked( _encoded_root,
                                buf_desc,
                                &_encoded_count,
                                &_encoded_buffering,
                                _encode_buffering_target,
                                TRUE );
    pthread_rwlock_unlock( &_encoded_list_lock );
}

static void _thumbDVDecodedList_LinkTail( BufferDescriptor buf_desc ) {
    pthread_rwlock_wrlock( &_decoded_list_lock );
    _thumbDVListLinkTailLocked( _decoded_root,
                                buf_desc,
                                &_decoded_count,
                                &_decoded_buffering,
                                _buffering_target,
                                FALSE );
    pthread_rwlock_unlock( &_decoded_list_lock );
}

BOOL thumbDV_testHasAmbe3000ProductId(const unsigned char *data, uint32 length)
{
    return _thumbDVHasAmbe3000ProductId(data, length);
}

void thumbDV_testReportSerialFault(const char * detail)
{
    _thumbDVReportSerialFault( detail );
}

BOOL thumbDV_testTakeSerialFault(char * detail, uint32 detail_size)
{
    return _thumbDVTakeSerialFault( detail, detail_size );
}

void thumbDV_testInitializeQueues(void)
{
    pthread_rwlock_init( &_encoded_list_lock, NULL );
    pthread_rwlock_init( &_decoded_list_lock, NULL );

    _encoded_root = ( BufferDescriptor )safe_malloc( sizeof( buffer_descriptor ) );
    memset( _encoded_root, 0, sizeof( buffer_descriptor ) );
    _encoded_root->next = _encoded_root;
    _encoded_root->prev = _encoded_root;

    _decoded_root = ( BufferDescriptor )safe_malloc( sizeof( buffer_descriptor ) );
    memset( _decoded_root, 0, sizeof( buffer_descriptor ) );
    _decoded_root->next = _decoded_root;
    _decoded_root->prev = _decoded_root;

    _encoded_count = 0U;
    _decoded_count = 0U;
    _encoded_buffering = TRUE;
    _decoded_buffering = TRUE;
    memset( &_encoded_requests, 0, sizeof( _encoded_requests ) );
    memset( &_decoded_requests, 0, sizeof( _decoded_requests ) );
}

void thumbDV_testQueueEncodedFrames(uint32 count)
{
    uint32 i;
    for ( i = 0U; i < count; i++ ) {
        BufferDescriptor desc = hal_BufferRequest( 1U, 1U );
        _thumbDVEncodedList_LinkTail( desc );
    }
}

void thumbDV_testQueueDecodedFrames(uint32 count)
{
    uint32 i;
    for ( i = 0U; i < count; i++ ) {
        BufferDescriptor desc = hal_BufferRequest( 1U, 1U );
        _thumbDVDecodedList_LinkTail( desc );
    }
}

static void _thumbDVEnqueueTestRequest( thumbdv_request_generation_queue * queue,
                                       uint64 correlation_id )
{
    pthread_mutex_lock( &_request_submit_lock );
    pthread_mutex_lock( &_request_generation_lock );
    if ( queue->count < THUMBDV_REQUEST_GENERATION_QUEUE_LENGTH ) {
        _thumbDVAppendRequestLocked( queue, queue->current, correlation_id );
    }
    pthread_mutex_unlock( &_request_generation_lock );
    pthread_mutex_unlock( &_request_submit_lock );
}

void thumbDV_testEnqueueEncodedRequest(void)
{
    _thumbDVEnqueueTestRequest( &_encoded_requests, 0U );
}

void thumbDV_testEnqueueEncodedRequestWithCorrelation(uint64 correlation_id)
{
    _thumbDVEnqueueTestRequest( &_encoded_requests, correlation_id );
}

void thumbDV_testEnqueueDecodedRequest(void)
{
    _thumbDVEnqueueTestRequest( &_decoded_requests, 0U );
}

BOOL thumbDV_testConsumeEncodedResponse(void)
{
    return _thumbDVResponseIsCurrent( &_encoded_requests );
}

BOOL thumbDV_testConsumeDecodedResponse(void)
{
    return _thumbDVResponseIsCurrent( &_decoded_requests );
}

BOOL thumbDV_testQueueEncodedResponse(void)
{
    const unsigned char data = 0U;
    return _thumbDVQueueResponseIfCurrent( &_encoded_requests,
                                           _encoded_root,
                                           &_encoded_list_lock,
                                           &_encoded_count,
                                           &_encoded_buffering,
                                           _encode_buffering_target,
                                           FALSE,
                                           &data,
                                           1U );
}

BOOL thumbDV_testQueueDecodedResponse(void)
{
    const unsigned char data = 0U;
    return _thumbDVQueueResponseIfCurrent( &_decoded_requests,
                                           _decoded_root,
                                           &_decoded_list_lock,
                                           &_decoded_count,
                                           &_decoded_buffering,
                                           _buffering_target,
                                           FALSE,
                                           &data,
                                           1U );
}

uint64 thumbDV_testEncodedHeadCorrelation(void)
{
    pthread_rwlock_rdlock( &_encoded_list_lock );
    const uint64 correlation_id = _encoded_root != NULL
        && _encoded_root->next != NULL
        && _encoded_root->next != _encoded_root
        ? _encoded_root->next->correlation_id
        : 0U;
    pthread_rwlock_unlock( &_encoded_list_lock );
    return correlation_id;
}

uint64 thumbDV_testRefusedDecodes(void)
{
    pthread_mutex_lock( &_request_submit_lock );
    const uint64 refused = _refused_decodes;
    pthread_mutex_unlock( &_request_submit_lock );
    return refused;
}

uint32 thumbDV_testPendingEncodedRequests(void)
{
    return thumbDV_pendingEncodeRequests();
}

uint32 thumbDV_testEncodeOutstanding(void)
{
    return thumbDV_encodeOutstanding();
}

uint32 thumbDV_testEncodedFrameCount(void)
{
    return _encoded_count;
}

uint32 thumbDV_testDecodedFrameCount(void)
{
    return _decoded_count;
}

BOOL thumbDV_testEncodedBuffering(void)
{
    return _encoded_buffering;
}

BOOL thumbDV_testDecodedBuffering(void)
{
    return _decoded_buffering;
}

BOOL thumbDV_testFailFastPolicy(BOOL initial_connection, const char * value)
{
    return _failFastPolicy(initial_connection, value);
}

BOOL thumbDV_testReadSemaphoreReset(void)
{
    if ( sem_init( &_read_sem, 0, 3 ) != 0 ) {
        return FALSE;
    }
    if ( !_drainReadSemaphore() ) {
        return FALSE;
    }
    const BOOL empty = sem_trywait( &_read_sem ) != 0 && errno == EAGAIN;
    sem_destroy( &_read_sem );
    return empty;
}

void thumbDV_testDestroyQueues(void)
{
    thumbDV_flushLists();
    safe_free( _encoded_root );
    safe_free( _decoded_root );
    _encoded_root = NULL;
    _decoded_root = NULL;
    pthread_rwlock_destroy( &_encoded_list_lock );
    pthread_rwlock_destroy( &_decoded_list_lock );
}
#endif
