/* Copyright (c) 2012- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

/* What the C modules of the network need of ad hoc mode, which is still C++: proAdhoc.cpp and
 * sceNetAdhoc.cpp. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"

#define ETHER_ADDR_LEN 6

typedef struct SceNetEtherAddr
{
	u8 data[ETHER_ADDR_LEN];
} SceNetEtherAddr;

/* In emulated microseconds */
enum
{
	/* Old comments regarding the value of adhocDefaultTimeout:
	 * 3000000 usec
	 * 2000000 usec: For some unknown reason, sometimes it tooks more than 2 seconds for Adhocctl Init to connect to
	 * AdhocServer on localhost (normally only 10 ms), and sometimes it tooks more than 1 seconds for built-in
	 * AdhocServer to be ready (normally only 1 ms) */
	adhocDefaultTimeout = 5000000,

	adhocDefaultDelay   = 10000,
	adhocExtraDelay     = 20000,
	adhocEventPollDelay = 100000,  /* Seems to be the same with PSP_ADHOCCTL_RECV_TIMEOUT */
	adhocEventDelay     = 2000000  /* on real PSP ? */
};

#ifdef __cplusplus
extern "C" {
#endif

void adhoc_init(void);
/* The code its threads run and its callbacks */
void adhoc_init_callbacks(void);
void adhoc_shutdown(void);

/* Games don't always end these before the network. */
void adhoc_term(void);
void adhoc_close_sockets(void);
/* Before the first one */
void adhoc_clear_sockets(void);

/* The consoles are linked by the frontend. */
bool adhoc_over_link(void);
/* It made or joined a group, or tried to. */
bool adhoc_group_tried(void);
int adhoc_wlan_channel(void);

/* Grouping in infrastructure mode: the ad hoc server simulates a broadcast over the internet, just like Adhoc's
 * pro-online implementation. product is a guest's address. */
void adhoc_grouping_init(int stack_size, int priority, u32 product);
int adhoc_grouping_connect(void);
void adhoc_grouping_disconnect(void);
void adhoc_grouping_term(void);

#ifdef __cplusplus
}
#endif
