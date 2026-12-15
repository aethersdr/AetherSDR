///*!	\file hal_listener.c
// *	\brief Listener for VITA-49 packets
// *
// *	\copyright	Copyright 2012-2013 FlexRadio Systems.  All Rights Reserved.
// *				Unauthorized use, duplication or distribution of this software is
// *				strictly prohibited by law.
// *
// *	\date 28-MAR-2012
// *	\author Eric & Steve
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
#include <stdlib.h>
#include <string.h> // for memset
#include <sys/socket.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <netinet/in.h> // for htonl, htons
#include <arpa/inet.h>
#include <pthread.h>
#include <errno.h> // for errno
#include <unistd.h>			// for usleep
#include <netdb.h>
#include <sys/prctl.h>

#include "aether_vita_packet_validator.h"
#include <time.h>

// #define LOG_MODULE LOG_MODULE_HAL_LISTENER

#include "vita.h"
#include "hal_vita.h"
#include "common.h"
#include "aether_ipv4_source_filter.h"
#include "digital_voice_mode_registry.h"

#include "stream.h"
#include "vita_output.h"
#include "hal_buffer.h"
#include "sched_waveform.h"
#include "vita_packet_sequence.h"

#ifndef _WIN32
typedef int aether_socket_t;
#define AETHER_INVALID_SOCKET (-1)
extern int errno;
#endif

// static local variables
static aether_socket_t fpga_sock = AETHER_INVALID_SOCKET;
static BOOL hal_listen_abort;
static uint16 _listener_port = 0U;
static aether_ipv4_source_filter _radio_source_filter;
static uint64 _rejected_source_packets = 0U;

static void _hal_closeSocket(aether_socket_t socket_handle)
{
#ifdef _WIN32
	aether_closesocket(socket_handle);
#else
	close(socket_handle);
#endif
}

static pthread_t _hal_listen_thread;
static vita_packet_sequence_tracker _input_packet_sequences;
static BOOL _diag_vita_timing = FALSE;

enum {
	VITA_TIMING_STREAMS = 8U,
	VITA_TIMING_REPORT_INTERVALS = 188U
};

static const uint64 VITA_PICOSECONDS_PER_SECOND = 1000000000000ULL;
static const uint64 VITA_EXPECTED_WAVEFORM_INTERVAL_PS =
	(1000000000000ULL * HAL_RX_BUFFER_SIZE) / 24000ULL;
static const uint64 VITA_TIMING_TOLERANCE_PS = 1000000ULL;

typedef struct _vita_timing_entry {
	BOOL in_use;
	uint32 stream_id;
	uint32 last_timestamp_int;
	uint64 last_timestamp_frac;
	uint32 interval_count;
	uint32 discontinuity_count;
	uint32 invalid_count;
	uint64 total_delta_ps;
	uint64 min_delta_ps;
	uint64 max_delta_ps;
} vita_timing_entry;

static vita_timing_entry _vita_timing_entries[VITA_TIMING_STREAMS];

// prototypes
static void _hal_ListenerParsePacket(uint8* packet, int32 length, struct sockaddr_in* sender);
static void _hal_ListenerProcessWaveformPacket(VitaIFData p, uint32 stream_id, int32 length, struct sockaddr_in* sender);

static vita_timing_entry* _hal_TimingEntry(uint32 stream_id)
{
	vita_timing_entry* free_entry = NULL;
	for(uint32 i = 0U; i < VITA_TIMING_STREAMS; i++)
	{
		if(_vita_timing_entries[i].in_use &&
		   _vita_timing_entries[i].stream_id == stream_id)
		{
			return &_vita_timing_entries[i];
		}
		if(!_vita_timing_entries[i].in_use && free_entry == NULL)
			free_entry = &_vita_timing_entries[i];
	}
	return free_entry;
}

static void _hal_RecordWaveformTiming(VitaIFData packet,
	uint32 header,
	uint32 stream_id,
	uint32 packet_count)
{
	if(!_diag_vita_timing ||
	   (header & VITA_HEADER_TSI_MASK) != VITA_TSI_UTC ||
	   (header & VITA_HEADER_TSF_MASK) != VITA_TSF_REAL_TIME)
	{
		return;
	}

	vita_timing_entry* entry = _hal_TimingEntry(stream_id);
	if(entry == NULL)
		return;

	const uint32 timestamp_int = ntohl(packet->timestamp_int);
	const uint64 timestamp_frac =
		((uint64)ntohl(packet->timestamp_frac_h) << 32U) |
		(uint64)ntohl(packet->timestamp_frac_l);

	if(!entry->in_use)
	{
		entry->in_use = TRUE;
		entry->stream_id = stream_id;
		entry->last_timestamp_int = timestamp_int;
		entry->last_timestamp_frac = timestamp_frac;
		output("AETHER_DSTAR_DIAG vita_timing_first stream=0x%08X count=%u integer=%u fractional=%llu expected_us=%.3f\n",
			stream_id,
			packet_count,
			timestamp_int,
			(unsigned long long)timestamp_frac,
			(double)VITA_EXPECTED_WAVEFORM_INTERVAL_PS / 1000000.0);
		return;
	}

	const int64 seconds_delta =
		(int64)timestamp_int - (int64)entry->last_timestamp_int;
	const int64 fractional_delta =
		(int64)timestamp_frac - (int64)entry->last_timestamp_frac;
	const int64 signed_delta_ps =
		seconds_delta * (int64)VITA_PICOSECONDS_PER_SECOND + fractional_delta;

	if(signed_delta_ps <= 0)
	{
		entry->invalid_count++;
	}
	else
	{
		const uint64 delta_ps = (uint64)signed_delta_ps;
		entry->total_delta_ps += delta_ps;
		if(entry->min_delta_ps == 0U || delta_ps < entry->min_delta_ps)
			entry->min_delta_ps = delta_ps;
		if(delta_ps > entry->max_delta_ps)
			entry->max_delta_ps = delta_ps;

		const uint64 difference_ps =
			delta_ps > VITA_EXPECTED_WAVEFORM_INTERVAL_PS
				? delta_ps - VITA_EXPECTED_WAVEFORM_INTERVAL_PS
				: VITA_EXPECTED_WAVEFORM_INTERVAL_PS - delta_ps;
		if(difference_ps > VITA_TIMING_TOLERANCE_PS)
			entry->discontinuity_count++;
	}

	entry->interval_count++;
	entry->last_timestamp_int = timestamp_int;
	entry->last_timestamp_frac = timestamp_frac;

	if(entry->interval_count >= VITA_TIMING_REPORT_INTERVALS)
	{
		const uint32 valid_count = entry->interval_count - entry->invalid_count;
		const double mean_us = valid_count == 0U
			? 0.0
			: (double)entry->total_delta_ps / (double)valid_count / 1000000.0;
		output("AETHER_DSTAR_DIAG vita_timing stream=0x%08X count=%u intervals=%u mean_us=%.3f min_us=%.3f max_us=%.3f discontinuities=%u invalid=%u\n",
			stream_id,
			packet_count,
			entry->interval_count,
			mean_us,
			(double)entry->min_delta_ps / 1000000.0,
			(double)entry->max_delta_ps / 1000000.0,
			entry->discontinuity_count,
			entry->invalid_count);

		entry->interval_count = 0U;
		entry->discontinuity_count = 0U;
		entry->invalid_count = 0U;
		entry->total_delta_ps = 0U;
		entry->min_delta_ps = 0U;
		entry->max_delta_ps = 0U;
	}
}

static void _hal_ListenerProcessWaveformPacket(VitaIFData p, uint32 stream_id, int32 length, struct sockaddr_in* sender)
{
	/*TODO: Make the buffer size a define*/
	struct timespec arrival_time;
	clock_gettime(CLOCK_MONOTONIC, &arrival_time);

	BufferDescriptor buf_desc;
	buf_desc = hal_BufferRequest(HAL_RX_BUFFER_SIZE, sizeof(Complex));
	if(buf_desc == NULL)
	{
		output("\033[91mUnable to allocate an incoming waveform buffer\033[m\n");
		return;
	}
	if(length < 28)
	{
		output( "\033[91mIncoming packet is shorter than the VITA header (%d bytes)\033[m\n", length);
		hal_BufferRelease(&buf_desc);
		return;
	}
	buf_desc->arrival_monotonic_ns =
		(uint64)arrival_time.tv_sec * 1000000000ULL + (uint64)arrival_time.tv_nsec;

//	BufferDescriptor buf_desc = s->buf_desc_ptr;
//
//	if(buf_desc == NULL) {
//		output( "buf_desc was null. race?)");
//		return;
//	}
//	/*  set timestamp for start of buffer if necessary */
	if(!buf_desc->timestamp_int)
	{
		buf_desc->timestamp_int = htonl(p->timestamp_int);
		buf_desc->timestamp_frac_h = htonl(p->timestamp_frac_h);
		buf_desc->timestamp_frac_l = htonl(p->timestamp_frac_l);
	}


	// calculate number of samples in the buffer
	uint32 packet_frames = hal_VitaIFPacketPayloadSize(p)/buf_desc->sample_size;

	// verify the frames fit in the actual packet size
	if(packet_frames * 8 > length - 28)
	{
		output( "\033[91mIncoming packet size (%d) smaller than vita header claims\033[m\n", length);
		hal_BufferRelease(&buf_desc);
		return;
	}
	if(packet_frames != HAL_RX_BUFFER_SIZE)
	{
		output( "\033[91mIncoming waveform packet has %u samples; expected %u\033[m\n",
				packet_frames, HAL_RX_BUFFER_SIZE);
		hal_BufferRelease(&buf_desc);
		return;
	}

	const uint32 host_stream_id = ntohl(p->stream_id);
	const uint32 header = ntohl(p->header);
	const uint32 packet_count =
		(header & VITA_HEADER_PACKET_COUNT_MASK) >> 16U;
	buf_desc->vita_header = header;
	buf_desc->vita_packet_count = packet_count;
	const uint64 timestamp =
		((uint64)ntohl(p->timestamp_frac_h) << 32U) |
		(uint64)ntohl(p->timestamp_frac_l);
	_hal_RecordWaveformTiming(p, header, host_stream_id, packet_count);
	const vita_packet_sequence_result sequence = vita_packet_sequence_observe(
		&_input_packet_sequences, host_stream_id, packet_count);
	buf_desc->vita_missing_packets = sequence.missing;
	if(sequence.status == VITA_PACKET_SEQUENCE_FIRST)
	{
		output("AETHER_DSTAR_DIAG vita_input_first stream=0x%08X count=%u timestamp=%llu samples=%u\n",
			host_stream_id,
			packet_count,
			(unsigned long long)timestamp,
			packet_frames);
	}
	else if(sequence.status == VITA_PACKET_SEQUENCE_DUPLICATE)
	{
		output("AETHER_DSTAR_DIAG vita_input_duplicate stream=0x%08X expected=%u received=%u timestamp=%llu\n",
			host_stream_id,
			sequence.expected,
			sequence.received,
			(unsigned long long)timestamp);
	}
	else if(sequence.status == VITA_PACKET_SEQUENCE_GAP)
	{
		output("AETHER_DSTAR_DIAG vita_input_gap stream=0x%08X expected=%u received=%u missing=%u timestamp=%llu\n",
			host_stream_id,
			sequence.expected,
			sequence.received,
			sequence.missing,
			(unsigned long long)timestamp);
	}

	//output("Packet frames = %d\n", packet_frames);


	// figure out how many frames it would take to fill the buffer
	//uint32 buf_frames_left = buf_desc->num_samples - s->sample_count;
		// figure out how many frames to copy to the buffer
	uint32 frames_to_copy = packet_frames;

	//output("Buffer mag before memcpy %.6g\n", hal_BufferMag(buf_desc));
	// copy the frames from the packet into the buffer
	memcpy(buf_desc->buf_ptr, // dest
			p->payload, // src
			(size_t)frames_to_copy * buf_desc->sample_size); // number of bytes to copy

	//output("Buffer mag after memcpy %.6g\n", hal_BufferMag(buf_desc));
	/* We now require a full frame to arrive in each packet so we don't handle segmentation of data across packets */
	buf_desc->stream_id = host_stream_id;
	// send off the buffer to processor that handles giving it to the correct waveform
	sched_waveform_Schedule(buf_desc);

}


static struct timeval timeout;
//! Allocates a buffer and receives one packet.
//! /param buffer Buffer to be allocated and populated with packet data
//! /returns Number of bytes read if successful, otherwise an error (recvfrom)
static BOOL _hal_ListenerRecv(uint8* buffer, int32* len, struct sockaddr_in* sender_addr)
{
	socklen_t addr_len = sizeof(struct sockaddr_in);

	// we will wait up to 1 second for data in case someone is trying to abort us

	timeout.tv_sec = 1;
	timeout.tv_usec = 0;
	fd_set socks;
	FD_ZERO(&socks);
	FD_SET(fpga_sock, &socks);

	// see if there is data in the socket (but timeout if none)
	const int ready = select(fpga_sock + 1, &socks, NULL, NULL, &timeout);
	if (ready < 0)
	{
		if (errno != EINTR)
			output("_hal_ListenerRecv: select failed errno=%08X\n", errno);
		*len = 0;
		return FALSE;
	}
	if (FD_ISSET(fpga_sock, &socks))
	{
		// yes there is data -- get it
		*len = recvfrom(fpga_sock, buffer, ETH_FRAME_LEN, 0, (struct sockaddr*)sender_addr, &addr_len);
		//precisionTimerLap("HAL Listener Recv");
		if(*len < 0)
			output("_hal_ListenerRecv: recvfrom returned -1  errno=%08X\n", errno);
		else if (!aether_ipv4_source_filter_accepts(
		             &_radio_source_filter, sender_addr->sin_addr.s_addr))
		{
			_rejected_source_packets++;
			if (_rejected_source_packets == 1U
			    || _rejected_source_packets % 1000U == 0U)
			{
				output("AETHER_DV_DIAG rejected_udp_source ip=0x%08X count=%llu\n",
				       ntohl(sender_addr->sin_addr.s_addr),
				       (unsigned long long)_rejected_source_packets);
			}
			*len = 0;
			return FALSE;
		}
		return TRUE;
	}

	*len = 0;
	return FALSE;
}

BOOL hal_ListenerSend(const void* packet, uint32 num_bytes,
	uint32 ip_address, uint16 udp_port)
{
	if(fpga_sock == AETHER_INVALID_SOCKET || packet == NULL || num_bytes == 0U)
	{
		output("VITA output unavailable: listener socket is not ready\n");
		return FALSE;
	}

	struct sockaddr_in destination;
	memset(&destination, 0, sizeof(destination));
	destination.sin_family = AF_INET;
	destination.sin_addr.s_addr = htonl(ip_address);
	destination.sin_port = htons(udp_port);

	errno = 0;
	const int32 sent = sendto(fpga_sock, packet, num_bytes, 0,
		(const struct sockaddr*)&destination, sizeof(destination));
	if(sent < 0 || (uint32)sent != num_bytes)
	{
		output("Error sending VITA packet from listener socket: sent=%d expected=%u errno=%d\n",
			sent, num_bytes, errno);
		return FALSE;
	}

	return TRUE;
}

static void* _hal_ListenerLoop(void* param)
{
	// show that we are running
//	thread_setRunning(_hal_listen_thread);

	struct sockaddr_in sender;
	uint8 buf[ETH_FRAME_LEN];
	prctl(PR_SET_NAME, "DV-halListener");

	while(!hal_listen_abort)
	{
		// get some data
		int32 length = 0;
		BOOL success = FALSE;

		while (!success && !hal_listen_abort)
		{
			memset(&sender,0,sizeof(struct sockaddr_in));
			memset(&buf,0,ETH_FRAME_LEN);
			success = _hal_ListenerRecv(buf, &length, &sender);
		}

		if (!hal_listen_abort)
		{
			if(length == 0) // socket has been closed
			{
				output("_hal_ListenerLoop error: socket closed\n");
				break;
			}

			if(length < 0)
			{
				output("_hal_ListenerLoop error: loop stopped\n");
				break;
			}

			// length was reasonable -- lets try to parse the packet
			//precisionTimerLap("HAL Listener Parse Packet");
			_hal_ListenerParsePacket(buf, length, &sender);
		}
	}

	//thread_done(_hal_listen_thread);
	return NULL;
}

static void _hal_ListenerParsePacket(uint8* packet, int32 length, struct sockaddr_in* sender)
{
	//Stream s;

	// make sure packet is long enough to inspect for VITA header info
	if(length < 28)
		return;

	VitaIFData p = (VitaIFData) packet;

	// does this packet have our OUI?
	if(htonl(p->class_id_h) != 0x00001C2D)
	{
		return;
	}

	const uint32 host_stream_id = ntohl(p->stream_id);
	const digital_voice_stream_direction direction =
		digital_voice_mode_registry_stream_direction(host_stream_id);
	if (direction == DIGITAL_VOICE_STREAM_UNKNOWN)
	{
		return;
	}
	if (aether_vita_packet_validate(packet, (size_t)length, host_stream_id) != 0)
	{
		return;
	}

	// Direction and admission come from the four named stream IDs returned by
	// waveform create. Their numeric bit pattern is not an API contract.
	_hal_ListenerProcessWaveformPacket(p, p->stream_id, length, sender);
}

BOOL hal_Listener_Init(const char* expected_sender_ip)
{
	output("Vita Listener Init: Opening socket");
	_listener_port = 0U;
	_rejected_source_packets = 0U;
	hal_listen_abort = FALSE;
	if (aether_ipv4_source_filter_init(
	        &_radio_source_filter, expected_sender_ip) != 0)
	{
		output("...failed! invalid radio IPv4 address '%s'\n",
		       expected_sender_ip != NULL ? expected_sender_ip : "");
		return FALSE;
	}
	vita_packet_sequence_reset(&_input_packet_sequences);
	memset(_vita_timing_entries, 0, sizeof(_vita_timing_entries));
	const char* timing_diag = getenv("AETHER_DSTAR_DIAG_VITA_TIMING");
	_diag_vita_timing = timing_diag != NULL &&
		(timing_diag[0] == '1' || timing_diag[0] == 't' || timing_diag[0] == 'T' ||
		 timing_diag[0] == 'y' || timing_diag[0] == 'Y');

	errno = 0;
	if((fpga_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)) == AETHER_INVALID_SOCKET)
	{
		output("...failed! (socket call returned -1) - errno = %d\n", errno);
		return FALSE;
	}

	// set up destination address
	struct sockaddr_in addr;

	memset(&addr,0,sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = htons(0U);

	// bind the socket to the port and/or IP
	output("...binding");
	if(bind(fpga_sock, (struct sockaddr *)&addr, sizeof(addr)) == -1)
	{
		output("...failed! (bind call returned -1, errno=%d)\n", errno);
		_hal_closeSocket(fpga_sock);
		fpga_sock = AETHER_INVALID_SOCKET;
		return FALSE;
	}

	socklen_t address_length = sizeof(addr);
	if (getsockname(fpga_sock,
	                (struct sockaddr*)&addr,
	                &address_length) != 0
	    || addr.sin_port == 0U)
	{
		output("...failed! unable to read bound UDP port (errno=%d)\n", errno);
		_hal_closeSocket(fpga_sock);
		fpga_sock = AETHER_INVALID_SOCKET;
		return FALSE;
	}
	_listener_port = ntohs(addr.sin_port);
	output(" port=%u\n", _listener_port);

	_hal_listen_thread = (pthread_t) NULL;
	if (pthread_create(&_hal_listen_thread, NULL, &_hal_ListenerLoop, NULL) != 0)
	{
		output("Vita Listener Init: failed to start listener thread\n");
		_hal_closeSocket(fpga_sock);
		fpga_sock = AETHER_INVALID_SOCKET;
		_listener_port = 0U;
		return FALSE;
	}

	return TRUE;
}

uint16 hal_ListenerPort(void)
{
	return _listener_port;
}
