///*! \file hal_listener.h
// *	\brief Listener for VITA-49 packets
// *
// *	\copyright	Copyright 2012-2013 FlexRadio Systems.  All Rights Reserved.
// *				Unauthorized use, duplication or distribution of this software is
// *				strictly prohibited by law.
// *
// *	\date Mar 28, 2012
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

#ifndef _LISTENER_H
#define _LISTENER_H

#include "../common.h"
// #include "hal_display.h"
// #include "display_list.h"
#include "datatypes.h"

#define HAL_RX_BUFFER_SIZE	128
#define HAL_TX_BUFFER_SIZE	HAL_RX_BUFFER_SIZE
#define HAL_SAMPLE_SIZE	sizeof(Complex);

BOOL hal_Listener_Init(const char* expected_sender_ip);
uint16 hal_ListenerPort(void);
BOOL hal_ListenerSend(const void* packet, uint32 num_bytes,
                      uint32 ip_address, uint16 udp_port);

#endif // _LISTENER_H
