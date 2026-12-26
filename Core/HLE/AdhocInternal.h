/* Copyright (c) 2013- PPSSPP Project.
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
#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/AdhocSockets.h"
#include "Core/HLE/KernelObject.h"
#include "Core/HLE/proAdhoc.h"

/* What the files of sceNetAdhoc have in common, and a state holds (AdhocState.c). */

/* How often one that waits is tried again */
#define ADHOC_RETRY_US 500

/* --- calls that wait for a socket: sceNetAdhoc.c --- */

/* As in states */
enum
{
	CALL_PTP_CONNECT = 0,
	CALL_PTP_ACCEPT  = 1,
	CALL_PTP_SEND    = 2,
	CALL_PTP_RECV    = 3,
	CALL_PTP_FLUSH   = 4,
	CALL_PDP_SEND    = 5,
	CALL_PDP_RECV    = 6,
	CALL_POLL        = 7
};

/* A thread waits in only one of them. */
#define ADHOC_CALLS 64

typedef struct
{
	u64 key;                   /* the thread, and what it waits for. 0 for none */
	int type;
	int id;                    /* the socket's, or for a poll how many there are */
	void *buffer;              /* These are the guest's. */
	s32 *size;
	SceNetEtherAddr *mac;
	u16 *port;
	u32 timeout;               /* 0 for none */
	u64 start;
	int length;                /* of what is sent */
	adhoc_target_t *targets;   /* those that it hasn't gone to yet, or the one to connect with */
	int target_count;
	int target_room;           /* The memory stays with the entry. */
} adhoc_call_t;

/* What becomes of a game's handlers for adhocctl's events, in order */
#define ADHOCCTL_EVENTS   128
/* What adhocctl waits with until the ad hoc server has it */
#define ADHOCCTL_REQUESTS 8

typedef struct
{
	u32 flag;                  /* ADHOCCTL_EVENT_* */
	u32 error;
} adhocctl_event_t;

typedef struct
{
	int uid;                   /* what the thread waits for. 0 for none */
	u8 opcode;                 /* 0 once it was sent */
	SceNetAdhocctlGroupName group;
} adhocctl_request_t;

#ifdef __cplusplus
extern "C" {
#endif

extern adhoc_call_t adhoc_calls[ADHOC_CALLS];
/* An entry that is free, or NULL. key must not be there yet. */
adhoc_call_t *adhoc_call_new(u64 key);
void adhoc_call_free(adhoc_call_t *call);
bool adhoc_call_add_target(adhoc_call_t *call, const adhoc_target_t *target);
void adhoc_calls_clear(void);
extern int adhoc_socket_event;
void adhoc_socket_notify(u64 userdata, int cycles_late);
/* NetAdhocctl_Term and the sockets */
void adhoc_library_term(void);

/* These are for matching and for game mode too, and need no hle_begin_call(). */
int adhoc_pdp_send_call(int id, const SceNetEtherAddr *mac, int port, void *data, int size, int timeout, int nonblocking);
int adhoc_pdp_recv_call(int id, SceNetEtherAddr *mac, u16 *port, void *data, s32 *size, u32 timeout, int nonblocking);
int adhoc_pdp_create_call(SceNetEtherAddr *mac, int port, int size, int nonblocking);
/* Ends the system call, with a line in the log. */
int adhoc_leave(int result);

/* --- adhocctl: sceNetAdhocctl.c --- */

extern AdhocctlHandler adhocctl_handlers[MAX_ADHOCCTL_HANDLERS]; /* by ID. entryPoint is 0 for none. */
extern adhocctl_request_t adhocctl_requests[ADHOCCTL_REQUESTS];
extern adhocctl_event_t adhocctl_events[ADHOCCTL_EVENTS];
extern int adhocctl_event_count;
extern SceUID adhoc_thread;
extern int adhocctl_notify_event;
extern int adhocctl_state_event;
void adhocctl_notify(u64 userdata, int cycles_late);
void adhocctl_state_change(u64 userdata, int cycles_late);
void adhocctl_term(void);
void __NetTriggerCallbacks(void);

/* --- game mode: sceNetAdhocGameMode.c --- */

extern int gamemode_event;
void gamemode_notify(u64 userdata, int cycles_late);
void gamemode_delete_master(void);
int gamemode_exit(void);

int sceNetAdhocGameModeCreateMaster(u32 addr, int size);
int sceNetAdhocGameModeCreateReplica(const char *mac, u32 addr, int size);
int sceNetAdhocGameModeUpdateMaster(void);
int sceNetAdhocGameModeDeleteMaster(void);
int sceNetAdhocGameModeUpdateReplica(int id, u32 info_addr);
int sceNetAdhocGameModeDeleteReplica(int id);

/* --- sceNetAdhocDiscover.c --- */

void adhoc_discover_init(void);

#ifdef __cplusplus
}
#endif
