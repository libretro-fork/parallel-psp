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

/* What the C modules of the network need of ad hoc mode, from sceNetAdhoc.c and sceNetAdhocctl.c. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"

#define ETHER_ADDR_LEN 6

typedef struct SceNetEtherAddr
{
	u8 data[ETHER_ADDR_LEN];
} SceNetEtherAddr;

/* For a log */
#define MAC_FORMAT "%02x:%02x:%02x:%02x:%02x:%02x"
#define MAC_ARGS(mac) (mac)->data[0], (mac)->data[1], (mac)->data[2], (mac)->data[3], (mac)->data[4], (mac)->data[5]

/* Nonblocking Flag for Adhoc socket API */
#define ADHOC_F_NONBLOCK     0x0001
/* Alert Flags */
#define ADHOC_F_ALERTSEND    0x0010
#define ADHOC_F_ALERTRECV    0x0020
#define ADHOC_F_ALERTPOLL    0x0040
#define ADHOC_F_ALERTCONNECT 0x0080
#define ADHOC_F_ALERTACCEPT  0x0100
#define ADHOC_F_ALERTFLUSH   0x0200
#define ADHOC_F_ALERTALL     (ADHOC_F_ALERTSEND | ADHOC_F_ALERTRECV | ADHOC_F_ALERTPOLL | ADHOC_F_ALERTCONNECT | ADHOC_F_ALERTACCEPT | ADHOC_F_ALERTFLUSH)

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

/* System calls: these need hle_begin_call() (HLEC.h). */
int sceNetAdhocPdpCreate(const char *mac, int port, int size, u32 flag);
int sceNetAdhocPdpSend(int id, const char *mac, u32 port, void *data, int len, int timeout, int flag);
int sceNetAdhocPdpRecv(int id, void *mac, void *port, void *buf, void *size, u32 timeout, int flag);
/* And what others stand on */
int NetAdhoc_SetSocketAlert(int id, s32 flag);
int NetAdhocPdp_Delete(int id, int unknown);

#ifdef __cplusplus
}
#endif
