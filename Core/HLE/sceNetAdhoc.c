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
/* This is a direct port of Coldbird's code from http://code.google.com/p/aemu/
 * All credit goes to him! */

#include <retro_posix_source.h>

#include "Common/Net/SocketCompat.h"

#include <stdlib.h>
#include <string.h>

#include <compat/msvc.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>

#include "Common/LogC.h"
#include "Common/System/OSD.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/AdhocC.h"
#include "Core/HLE/AdhocInternal.h"
#include "Core/HLE/AdhocServer.h"
#include "Core/HLE/AdhocSockets.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/NetAdhocCommon.h"
#include "Core/HLE/adhoc_link.h"
#include "Core/HLE/proAdhoc.h"
#include "ext/aemu_postoffice_client/postoffice_client.h"
#include "Core/HLE/sceNet.h"
#include "Core/HLE/sceNetAdhoc.h"
#include "Core/HLE/sceNetAdhocMatching.h"
#include "Core/Instance.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemMapC.h"
#include "Core/Util/BlockAllocator.h"

/* What a call takes that did something */
#define CALL_US 50

#define ERROR_LWMUTEX_NOT_FOUND 0x800201CAu

/* shared in proAdhoc.h since it need to be used from sceNet.c also */
bool netAdhocInited;

adhoc_call_t adhoc_calls[ADHOC_CALLS];
int adhoc_socket_event = -1;

int adhoc_leave(int result)
{
	switch ((u32)result)
	{
		case SCE_NET_ADHOC_ERROR_WOULD_BLOCK:
		case SCE_NET_ADHOC_ERROR_TIMEOUT:
		case SCE_NET_ADHOC_ERROR_NOT_ENOUGH_SPACE:
			return (int)hleLogVerbose(LOG_sceNet, result);
	}
	return (int)hleLogDebugOrError(LOG_sceNet, result);
}

/* --- calls that wait --- */

static adhoc_call_t *call_find(u64 key)
{
	int i;

	for (i = 0; i < ADHOC_CALLS; i++)
	{
		if (adhoc_calls[i].key == key)
			return &adhoc_calls[i];
	}
	return NULL;
}

adhoc_call_t *adhoc_call_new(u64 key)
{
	adhoc_call_t *call = call_find(0);
	adhoc_target_t *targets;
	int room;

	if (!call)
		return NULL;
	targets = call->targets;
	room    = call->target_room;
	memset(call, 0, sizeof(*call));
	call->key         = key;
	call->targets     = targets;
	call->target_room = room;
	return call;
}

void adhoc_call_free(adhoc_call_t *call)
{
	call->key = 0;
}

void adhoc_calls_clear(void)
{
	int i;

	for (i = 0; i < ADHOC_CALLS; i++)
		adhoc_call_free(&adhoc_calls[i]);
}

bool adhoc_call_add_target(adhoc_call_t *call, const adhoc_target_t *target)
{
	if (call->target_count == call->target_room)
	{
		/* As many as a group has */
		const int room       = call->target_room + ADHOCCTL_GAMEMODE_MAX_MEMBERS;
		adhoc_target_t *more = (adhoc_target_t *)realloc(call->targets, room * sizeof(*more));

		if (!more)
			return false;
		call->targets     = more;
		call->target_room = room;
	}
	call->targets[call->target_count++] = *target;
	return true;
}

static AdhocSocket *socket_of_type(int id, int type)
{
	AdhocSocket *sock = adhoc_socket(id);

	return sock && sock->type == type ? sock : NULL;
}

/* What the host has in place of it, or the relay */
static int host_socket(int id)
{
	const AdhocSocket *sock = adhocSockets[id - 1];

	return sock->type == SOCK_PTP ? sock->data.ptp.id : sock->data.pdp.id;
}

/* For a thread that waits for this. NULL if it is there already. */
static adhoc_call_t *call_begin(int type, int id, int wait_id)
{
	const u64 key      = ((u64)__KernelGetCurThread()) << 32 | (u32)wait_id;
	adhoc_call_t *call = call_find(key) ? NULL : adhoc_call_new(key);

	if (!call)
	{
		/* FIXME: Not sure if Adhoc Socket can return ADHOC_BUSY or not (assuming it's similar to EINPROGRESS for Adhoc
		 * Socket), or may be we should return TIMEOUT instead? */
		WARN_LOG(LOG_sceNet, "Ad hoc socket %d is busy, call %d", id, type);
		return NULL;
	}
	call->type = type;
	call->id   = id;
	return call;
}

static int call_wait(adhoc_call_t *call, u32 timeout, const char *reason)
{
	call->timeout = timeout > 0 ? MAX(timeout, minSocketTimeoutUS) : 0;
	call->start   = AdhocNowUs();
	/* Some games (ie. Hitman Reborn Battle Arena 2) are using as small as 50 usec timeout */
	coretiming_schedule(US_TO_CYCLES(1), adhoc_socket_event, call->key);
	__KernelWaitCurThread(WAITTYPE_NET, (SceUID)(u32)call->key, 0, 0, false, reason);
	/* The thread gets another one when it goes on. */
	return (int)SCE_NET_ADHOC_ERROR_TIMEOUT;
}

/* The ones that got it are out. */
static int send_to_targets(adhoc_call_t *call)
{
	int left   = 0;
	int result = ADHOC_DONE;
	int i;

	for (i = 0; i < call->target_count; i++)
	{
		const int tried = adhoc_pdp_send(call->id, &call->targets[i], call->buffer, call->length);

		if (tried == ADHOC_DONE)
			continue;
		if (tried == ADHOC_AGAIN)
			result = ADHOC_AGAIN;
		call->targets[left++] = call->targets[i];
	}
	call->target_count = left;
	return result;
}

/* False if it has to be tried again. */
static bool call_try(adhoc_call_t *call, u32 *result)
{
	/* By type */
	static const int alerts[] = { ADHOC_F_ALERTCONNECT, ADHOC_F_ALERTACCEPT, ADHOC_F_ALERTSEND, ADHOC_F_ALERTRECV, ADHOC_F_ALERTFLUSH, ADHOC_F_ALERTSEND, ADHOC_F_ALERTRECV };
	AdhocSocket *sock = NULL;
	bool in_time;
	int tried  = ADHOC_DONE;
	int new_id = 0;
	int polled = 0;

	*result = 0;
	if (call->type != CALL_POLL)
	{
		sock = socket_of_type(call->id, call->type >= CALL_PDP_SEND ? SOCK_PDP : SOCK_PTP);
		if (!sock || (sock->type == SOCK_PTP && (sock->data.ptp.state == ADHOC_PTP_STATE_LISTEN) != (call->type == CALL_PTP_ACCEPT)))
		{
			*result = SCE_NET_ADHOC_ERROR_SOCKET_DELETED;
			return true;
		}
		if (sock->flags & alerts[call->type])
		{
			sock->alerted_flags |= alerts[call->type];
			*result = SCE_NET_ADHOC_ERROR_SOCKET_ALERTED;
			return true;
		}
	}

	switch (call->type)
	{
		case CALL_PTP_CONNECT:
			tried = call->target_count ? adhoc_ptp_connect_again(call->id, &call->targets[0]) : ADHOC_FAILED;
			break;
		case CALL_PTP_ACCEPT:
			tried   = adhoc_ptp_accept(call->id, call->mac, call->port, &new_id);
			*result = new_id;
			break;
		case CALL_PTP_SEND:
			tried = adhoc_ptp_send(call->id, call->buffer, call->size);
			break;
		case CALL_PTP_RECV:
			tried = adhoc_ptp_recv(call->id, call->buffer, call->size);
			break;
		case CALL_PTP_FLUSH:
			tried = adhoc_ptp_flush(call->id);
			break;
		case CALL_PDP_SEND:
			tried = send_to_targets(call);
			break;
		case CALL_PDP_RECV:
			tried = adhoc_pdp_recv(call->id, call->mac, call->port, call->buffer, call->size);
			break;
		case CALL_POLL:
			polled  = adhoc_poll((SceNetAdhocPollSd *)call->buffer, call->id);
			tried   = polled > 0 ? ADHOC_DONE : ADHOC_AGAIN;
			*result = polled;
			break;
	}
	if (tried == ADHOC_DONE)
		return true;

	in_time = call->timeout == 0 || AdhocNowUs() - call->start <= call->timeout;
	if (tried == ADHOC_AGAIN && call->type == CALL_POLL)
	{
		/* POSIX poll using negative timeout for indefinitely blocking, not sure about PSP's AdhocPollSocket tho since most of
		 * PSP's sceNet API using 0 for indefinitely blocking.
		 * FIXME: Does AdhocPollSocket can return any error code other than SCE_NET_ADHOC_ERROR_EXCEPTION_EVENT? */
		if (in_time || (int)call->timeout <= 0)
			return false;
		*result = polled < 0 ? SCE_NET_ADHOC_ERROR_EXCEPTION_EVENT : 0;
	}
	else if (tried == ADHOC_AGAIN)
	{
		if (in_time)
			return false;
		/* The first attempt can wait for a call that shouldn't (ptp_connect).
		 * FIXME: PSP never returned SCE_NET_ADHOC_ERROR_TIMEOUT on PtpConnect? or only returned it when the host is too busy?
		 * Seems to be returning SCE_NET_ADHOC_ERROR_CONNECTION_REFUSED on timedout instead (if the other side in not listening
		 * yet, which is similar to BSD). */
		*result = call->type == CALL_PTP_CONNECT && sock->nonblocking ? SCE_NET_ADHOC_ERROR_WOULD_BLOCK : SCE_NET_ADHOC_ERROR_TIMEOUT;
	}
	else if (tried == ADHOC_TOO_SMALL)
		*result = SCE_NET_ADHOC_ERROR_NOT_ENOUGH_SPACE;
	else if (call->type == CALL_PTP_SEND || call->type == CALL_PTP_RECV)
		*result = SCE_NET_ADHOC_ERROR_DISCONNECTED;
	else if (call->type == CALL_PTP_ACCEPT)
		*result = SCE_NET_ADHOC_ERROR_INVALID_ARG;
	/* FIXME: Blocking operation with infinite timeout(0) should never get a TIMEOUT error, right? */
	else if (call->type == CALL_PDP_RECV || call->type == CALL_PTP_CONNECT)
		*result = SCE_NET_ADHOC_ERROR_TIMEOUT;
	return true;
}

void adhoc_socket_notify(u64 userdata, int cycles_late)
{
	const SceUID thread = (SceUID)(userdata >> 32);
	adhoc_call_t *call  = call_find(userdata);
	u32 error           = 0;
	const SceUID waits  = __KernelGetWaitID(thread, WAITTYPE_NET, &error);
	u32 result;

	if (waits == 0 || error != 0)
	{
		WARN_LOG(LOG_sceNet, "Thread %i doesn't wait for ad hoc anymore (%08x)", thread, error);
		if (call)
			adhoc_call_free(call);
		return;
	}
	/* It came with a state that had none. The game tries again. */
	if (!call)
	{
		WARN_LOG(LOG_sceNet, "Thread %i waits for an ad hoc socket that is gone", thread);
		__KernelResumeThreadFromWait(thread, SCE_NET_ADHOC_ERROR_TIMEOUT);
		return;
	}
	if (!call_try(call, &result))
	{
		coretiming_schedule(US_TO_CYCLES(ADHOC_RETRY_US) - cycles_late, adhoc_socket_event, userdata);
		return;
	}
	DEBUG_LOG(LOG_sceNet, "Ad hoc call %d of thread %i on socket %d returns %08x", call->type, thread, call->id, result);
	adhoc_call_free(call);
	__KernelResumeThreadFromWait64(thread, result);
}

/* --- PDP --- */

/* When choosing AdHoc menu in Wipeout Pulse sometimes it's saying that "WLAN is turned off" on game screen and getting
 * "kUnityCommandCode_MediaDisconnected" error in the Log Console when calling sceNetAdhocPdpCreate, probably it needed to
 * wait something from the thread before calling this (ie. need to receives 7 bytes from adhoc server 1st?) */
int adhoc_pdp_create_call(SceNetEtherAddr *mac, int port, int size, int nonblocking)
{
	if (!config_wlan_enabled())
		return -1;
	if (!g_netInited)
		return (int)ERROR_LWMUTEX_NOT_FOUND;
	if (!netAdhocInited)
		return (int)SCE_NET_ADHOC_ERROR_NOT_INITIALIZED;
	if (!mac || size <= 0)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ARG;
	/* FIXME: When PORT_IN_USE error occured it seems the index to the socket id also increased, which means it tries to
	 * create & bind the socket first and then closes it due to failed to bind */
	if (isPDPPortInUse((u16)port))
		return (int)SCE_NET_ADHOC_ERROR_PORT_IN_USE;
	/* Some games (ie. DBZ Shin Budokai 2) might be getting the saddr/srcmac content from SaveState and causing problems :(
	 * So we try to fix it here */
	getLocalMac(mac);
	/* FIXME: MAC only valid after successful attempt to Create/Connect/Join a Group? */
	if (adhocctlCurrentMode == ADHOCCTL_MODE_NONE)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ADDR;
	return adhoc_pdp_create(mac, port, size, nonblocking);
}

int sceNetAdhocPdpCreate(const char *mac, int port, int size, u32 flag)
{
	return (int)hleLogInfo(LOG_sceNet, adhoc_pdp_create_call((SceNetEtherAddr *)mac, port, size, (int)flag));
}

/* It never fails. */
static int pdp_broadcast(int id, u16 port, void *data, int size, int timeout, int nonblocking)
{
	adhoc_call_t *call = nonblocking ? NULL : call_begin(CALL_PDP_SEND, id, host_socket(id));
	const SceNetAdhocctlPeerInfo *peer;

	if (!nonblocking && !call)
		return (int)SCE_NET_ADHOC_ERROR_BUSY;
	for (peer = friends; peer; peer = peer->next)
	{
		adhoc_target_t to;

		/* Does Skipping sending to timed out friends could cause desync when players moving group at the time MP game started? */
		if (peer->last_recv == 0)
			continue;
		to.ip     = peer->ip_addr;
		to.port   = port;
		to.offset = peer->port_offset;
		to.mac    = peer->mac_addr;
		if (nonblocking)
			adhoc_pdp_send(id, &to, data, size);
		else
			adhoc_call_add_target(call, &to);
	}
	if (nonblocking)
	{
		hleEatMicro(CALL_US);
		return 0;
	}
	call->buffer = data;
	call->length = size;
	return call_wait(call, timeout, "pdp send broadcast");
}

int adhoc_pdp_send_call(int id, const SceNetEtherAddr *mac, int port, void *data, int size, int timeout, int nonblocking)
{
	AdhocSocket *sock = socket_of_type(id, SOCK_PDP);
	adhoc_target_t to;
	int tried;

	if (!config_wlan_enabled())
		return -1;
	if (!netAdhocInited)
		return (int)SCE_NET_ADHOC_ERROR_NOT_INITIALIZED;
	if ((u16)port == 0)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_PORT;
	/* 0 for a ping? */
	if (size < 0)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_DATALEN;
	if (!sock)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_SOCKET_ID;
	sock->nonblocking = nonblocking;
	if (!data)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ARG;
	if (!mac || isZeroMAC(mac))
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ADDR;
	if (sock->flags & ADHOC_F_ALERTSEND)
	{
		sock->alerted_flags |= ADHOC_F_ALERTSEND;
		return (int)SCE_NET_ADHOC_ERROR_SOCKET_ALERTED;
	}
	if (isBroadcastMAC(mac))
		return pdp_broadcast(id, (u16)port, data, size, timeout, nonblocking);

	/* Some games (ie. Vulcanus Seek and Destroy) seems to try to send to zero-MAC (ie. 00:00:00:00:00:00) first before
	 * sending to the actual destination MAC.. So may be sending to zero-MAC has a special meaning? (ie. to peek send buffer
	 * availability may be?) */
	to.mac  = *mac;
	to.port = (u16)port;
	if (!resolveMAC(mac, &to.ip, &to.offset))
		return 0; /* faking success */
	tried = adhoc_pdp_send(id, &to, data, size);
	if (tried == ADHOC_AGAIN && !nonblocking)
	{
		adhoc_call_t *call = call_begin(CALL_PDP_SEND, id, host_socket(id));

		if (!call)
			return (int)SCE_NET_ADHOC_ERROR_BUSY;
		adhoc_call_add_target(call, &to);
		call->buffer = data;
		call->length = size;
		return call_wait(call, timeout, "pdp send");
	}
	hleEatMicro(CALL_US); /* Can be longer than 1ms tho */
	/* MotorStorm will try to resend if return value is not 0 */
	if (tried == ADHOC_DONE)
		return 0;
	/* Does PDP can Timeout? There is no concept of Timeout when sending UDP due to no ACK, but might happen if the socket
	 * buffer is full, not sure about PDP since some games did use the timeout arg */
	return nonblocking ? (int)SCE_NET_ADHOC_ERROR_WOULD_BLOCK : (int)SCE_NET_ADHOC_ERROR_TIMEOUT;
}

int sceNetAdhocPdpSend(int id, const char *mac, u32 port, void *data, int len, int timeout, int flag)
{
	return adhoc_leave(adhoc_pdp_send_call(id, (const SceNetEtherAddr *)mac, (int)port, data, len, timeout, flag));
}

/* Looking at Quake3 sourcecode (net_adhoc.c) the port is an "int" (32bit) but changing here to 32bit will cause FF-Type0 to
 * see duplicated Host (thinking it was from a different host) */
int adhoc_pdp_recv_call(int id, SceNetEtherAddr *mac, u16 *port, void *data, s32 *size, u32 timeout, int nonblocking)
{
	AdhocSocket *sock = socket_of_type(id, SOCK_PDP);

	if (!config_wlan_enabled())
		return -1;
	if (!netAdhocInited)
		return (int)SCE_NET_ADHOC_ERROR_NOT_INITIALIZED;
	if (!sock)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_SOCKET_ID;
	sock->nonblocking = nonblocking;
	if (!mac || !port || !data || !size)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ARG;
	if (sock->flags & ADHOC_F_ALERTRECV)
	{
		sock->alerted_flags |= ADHOC_F_ALERTRECV;
		return (int)SCE_NET_ADHOC_ERROR_SOCKET_ALERTED;
	}
	switch (adhoc_pdp_recv(id, mac, port, data, size))
	{
		case ADHOC_DONE:
			/* According to pspsdk-1.0+beta2 returned value is Number of bytes received, but returning that will cause KH BBS unable
			 * to see the game event/room. Kurok homebrew seems to use the new value of len as data length. */
			hleEatMicro(CALL_US);
			return 0;
		case ADHOC_TOO_SMALL:
			return (int)SCE_NET_ADHOC_ERROR_NOT_ENOUGH_SPACE;
		case ADHOC_AGAIN:
			if (!nonblocking)
			{
				adhoc_call_t *call = call_begin(CALL_PDP_RECV, id, host_socket(id));

				if (!call)
					return (int)SCE_NET_ADHOC_ERROR_BUSY;
				call->buffer = data;
				call->size   = size;
				call->mac    = mac;
				call->port   = port;
				return call_wait(call, timeout, "pdp recv");
			}
			return (int)SCE_NET_ADHOC_ERROR_WOULD_BLOCK;
	}
	hleEatMicro(CALL_US);
	return (int)SCE_NET_ADHOC_ERROR_TIMEOUT;
}

int sceNetAdhocPdpRecv(int id, void *mac, void *port, void *buf, void *size, u32 timeout, int flag)
{
	return adhoc_leave(adhoc_pdp_recv_call(id, (SceNetEtherAddr *)mac, (u16 *)port, buf, (s32 *)size, timeout, flag));
}

static int socket_delete(int id, int type)
{
	if (!netAdhocInited)
		return (int)SCE_NET_ADHOC_ERROR_NOT_INITIALIZED;
	if (id < 1 || id > MAX_SOCKET)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ARG;
	if (!socket_of_type(id, type))
		return (int)SCE_NET_ADHOC_ERROR_INVALID_SOCKET_ID;
	adhoc_socket_close(id);
	return 0;
}

int NetAdhocPdp_Delete(int id, int unknown)
{
	return socket_delete(id, SOCK_PDP);
}

/* WLAN might be disabled in the middle of successfull multiplayer, but we still need to cleanup right? */
static int sceNetAdhocPdpDelete(int id, int unknown)
{
	return (int)hleLogInfo(LOG_sceNet, socket_delete(id, SOCK_PDP));
}

/* --- PTP --- */

/* What Open and Listen begin with */
static int check_new_stream(SceNetEtherAddr *mac, const SceNetEtherAddr *peer, bool listening)
{
	if (!config_wlan_enabled())
		return -1;
	if (!netAdhocInited)
		return (int)SCE_NET_ADHOC_ERROR_NOT_INITIALIZED;
	/* Some games (ie. DBZ Shin Budokai 2) might be getting the saddr/srcmac content from SaveState and causing problems if
	 * current MAC is different :( So we try to fix it here */
	if (mac)
		getLocalMac(mac);
	/* FIXME: MAC only valid after successful attempt to Create/Connect/Join a Group? */
	if (adhocctlCurrentMode == ADHOCCTL_MODE_NONE || !mac || (!listening && (!peer || isBroadcastMAC(peer) || isZeroMAC(peer))))
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ADDR;
	return 0;
}

static int ptp_open(SceNetEtherAddr *mac, int port, const SceNetEtherAddr *peer, int peer_port, int size, int interval, int count, int nonblocking)
{
	const int error = check_new_stream(mac, peer, false);

	if (error)
		return error;
	/* Dissidia 012 will try to reOpen the port without Closing the old one first when PtpConnect failed to try again. */
	if (isPTPPortInUse((u16)port, false, peer, (u16)peer_port))
		return (int)SCE_NET_ADHOC_ERROR_PORT_IN_USE;
	if (size <= 0 || interval <= 0 || count <= 0)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ARG;
	return adhoc_ptp_open(mac, port, peer, peer_port, size, interval, count, nonblocking);
}

static int sceNetAdhocPtpOpen(const char *mac, int port, const char *peer, int peer_port, int size, int interval, int count, int flag)
{
	return (int)hleLogInfo(LOG_sceNet, ptp_open((SceNetEtherAddr *)mac, port, (const SceNetEtherAddr *)peer, peer_port, size, interval, count, flag));
}

static int ptp_listen_call(SceNetEtherAddr *mac, int port, int size, int interval, int count, int backlog, int nonblocking)
{
	const int error = check_new_stream(mac, NULL, true);

	if (error)
		return error;
	/* It's allowed to Listen and Open the same PTP port, But it's not allowed to Listen or Open the same PTP port twice. */
	if (isPTPPortInUse((u16)port, true, NULL, 0))
		return (int)SCE_NET_ADHOC_ERROR_PORT_IN_USE;
	if (size <= 0 || interval <= 0 || count <= 0 || backlog <= 0)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ARG;
	return adhoc_ptp_listen(mac, port, size, interval, count, backlog, nonblocking);
}

static int sceNetAdhocPtpListen(const char *mac, int port, int size, int interval, int count, int backlog, int flag)
{
	return (int)hleLogInfo(LOG_sceNet, ptp_listen_call((SceNetEtherAddr *)mac, port, size, interval, count, backlog, flag));
}

/* GTA:VCS seems to use 0/null for the port, and Bomberman Panic Bomber is using null/0 on both, so i guess it's optional. */
static int ptp_accept_call(int id, u32 mac_addr, u32 port_addr, int timeout, int nonblocking)
{
	AdhocSocket *sock    = socket_of_type(id, SOCK_PTP);
	SceNetEtherAddr *mac = GUEST_PTR(SceNetEtherAddr, mac_addr);
	u16 *port            = GUEST_PTR(u16, port_addr);
	int new_id           = 0;
	int tried;

	if (!config_wlan_enabled())
		return -1;
	if (!netAdhocInited)
		return (int)SCE_NET_ADHOC_ERROR_NOT_INITIALIZED;
	if (!sock)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_SOCKET_ID;
	sock->nonblocking = nonblocking;
	if (sock->flags & ADHOC_F_ALERTACCEPT)
	{
		sock->alerted_flags |= ADHOC_F_ALERTACCEPT;
		return (int)SCE_NET_ADHOC_ERROR_SOCKET_ALERTED;
	}
	if (sock->data.ptp.state != ADHOC_PTP_STATE_LISTEN)
		return (int)SCE_NET_ADHOC_ERROR_NOT_LISTENED;
	hleEatMicro(CALL_US);
	tried = adhoc_ptp_accept(id, mac, port, &new_id);
	if (tried == ADHOC_DONE)
		return new_id;
	if (nonblocking)
		return (int)SCE_NET_ADHOC_ERROR_WOULD_BLOCK;
	if (tried == ADHOC_AGAIN)
	{
		adhoc_call_t *call = call_begin(CALL_PTP_ACCEPT, id, host_socket(id));

		if (!call)
			return (int)SCE_NET_ADHOC_ERROR_BUSY;
		call->mac  = mac;
		call->port = port;
		return call_wait(call, timeout, "ptp accept");
	}
	return (int)SCE_NET_ADHOC_ERROR_TIMEOUT;
}

static int sceNetAdhocPtpAccept(int id, u32 mac_addr, u32 port_addr, int timeout, int flag)
{
	return adhoc_leave(ptp_accept_call(id, mac_addr, port_addr, timeout, flag));
}

static int ptp_connect_call(int id, int timeout, int nonblocking)
{
	AdhocSocket *sock = socket_of_type(id, SOCK_PTP);
	adhoc_target_t to;
	int result;

	if (!config_wlan_enabled())
		return -1;
	if (!netAdhocInited)
		return (int)SCE_NET_ADHOC_ERROR_NOT_INITIALIZED;
	if (!sock)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_SOCKET_ID;
	sock->nonblocking = nonblocking;
	if (sock->flags & ADHOC_F_ALERTCONNECT)
	{
		sock->alerted_flags |= ADHOC_F_ALERTCONNECT;
		return (int)SCE_NET_ADHOC_ERROR_SOCKET_ALERTED;
	}
	/* Phantasy Star Portable 2 will try to reconnect even when previous connect already success, so we should return success
	 * too if it's already connected */
	if (sock->data.ptp.state == ADHOC_PTP_STATE_ESTABLISHED)
		return 0;
	if (sock->data.ptp.state != ADHOC_PTP_STATE_CLOSED && sock->data.ptp.state != ADHOC_PTP_STATE_SYN_SENT)
		return (int)SCE_NET_ADHOC_ERROR_NOT_OPENED;
	hleEatMicro(CALL_US);
	result = adhoc_ptp_connect(id, &to);
	/* Workaround: Forcing first attempt to be blocking to prevent issue related to lobby or high latency networks. (can be
	 * useful for GvG Next Plus, Dissidia 012, and Fate Unlimited Codes) */
	if ((u32)result == SCE_NET_ADHOC_ERROR_WOULD_BLOCK && (!nonblocking || (config_adhoc_forced_connect() && sock->attemptCount <= 1)))
	{
		adhoc_call_t *call = call_begin(CALL_PTP_CONNECT, id, host_socket(id));

		if (!call)
			return (int)SCE_NET_ADHOC_ERROR_BUSY;
		adhoc_call_add_target(call, &to);
		return call_wait(call, nonblocking ? MAX(sock->retry_interval, timeout) : timeout, "ptp connect");
	}
	return result;
}

static int sceNetAdhocPtpConnect(int id, int timeout, int flag)
{
	return adhoc_leave(ptp_connect_call(id, timeout, flag));
}

static int sceNetAdhocPtpClose(int id, int unknown)
{
	return (int)hleLogInfo(LOG_sceNet, socket_delete(id, SOCK_PTP));
}

static bool may_have_data(const AdhocSocket *sock)
{
	return sock->data.ptp.state == ADHOC_PTP_STATE_ESTABLISHED || sock->data.ptp.state == ADHOC_PTP_STATE_SYN_SENT;
}

/* data and size are NULL if they are no good. */
static void stream_arguments(u32 data_addr, u32 size_addr, void **data, s32 **size)
{
	*data = NULL;
	*size = GUEST_PTR(s32, size_addr);
	if (*size && **size > 0 && IsValidRange(data_addr, (u32)**size))
		*data = GetPointerWriteUnchecked(data_addr);
}

static int stream_wait(int type, int id, void *data, s32 *size, int timeout, const char *reason)
{
	adhoc_call_t *call = call_begin(type, id, host_socket(id));

	if (!call)
		return (int)SCE_NET_ADHOC_ERROR_BUSY;
	call->buffer = data;
	call->size   = size;
	return call_wait(call, timeout, reason);
}

static int ptp_send_call(int id, u32 data_addr, u32 size_addr, int timeout, int nonblocking)
{
	AdhocSocket *sock = socket_of_type(id, SOCK_PTP);
	void *data;
	s32 *size;

	if (!netAdhocInited)
		return (int)SCE_NET_ADHOC_ERROR_NOT_INITIALIZED;
	if (!sock)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_SOCKET_ID;
	sock->nonblocking = nonblocking;
	if (!may_have_data(sock))
		return (int)SCE_NET_ADHOC_ERROR_NOT_CONNECTED;
	stream_arguments(data_addr, size_addr, &data, &size);
	if (!data)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ARG;
	if (sock->flags & ADHOC_F_ALERTSEND)
	{
		sock->alerted_flags |= ADHOC_F_ALERTSEND;
		return (int)SCE_NET_ADHOC_ERROR_SOCKET_ALERTED;
	}
	switch (adhoc_ptp_send(id, data, size))
	{
		case ADHOC_DONE:
			/* mostly 1ms, sometimes 1~10ms ? doesn't seems to be switching to a different thread during this duration */
			hleEatMicro(CALL_US);
			return 0;
		case ADHOC_AGAIN:
			if (nonblocking)
				return (int)SCE_NET_ADHOC_ERROR_WOULD_BLOCK;
			return stream_wait(CALL_PTP_SEND, id, data, size, timeout, "ptp send");
	}
	return (int)SCE_NET_ADHOC_ERROR_DISCONNECTED;
}

static int sceNetAdhocPtpSend(int id, u32 data_addr, u32 size_addr, int timeout, int flag)
{
	return adhoc_leave(ptp_send_call(id, data_addr, size_addr, timeout, flag));
}

static int ptp_recv_call(int id, u32 data_addr, u32 size_addr, int timeout, int nonblocking)
{
	AdhocSocket *sock = socket_of_type(id, SOCK_PTP);
	void *data;
	s32 *size;
	int tried;

	if (!netAdhocInited)
		return (int)SCE_NET_ADHOC_ERROR_NOT_INITIALIZED;
	stream_arguments(data_addr, size_addr, &data, &size);
	if (!data)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ARG;
	if (!sock)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_SOCKET_ID;
	sock->nonblocking = nonblocking;
	if (!may_have_data(sock))
		return (int)SCE_NET_ADHOC_ERROR_NOT_CONNECTED;
	if (sock->flags & ADHOC_F_ALERTRECV)
	{
		sock->alerted_flags |= ADHOC_F_ALERTRECV;
		return (int)SCE_NET_ADHOC_ERROR_SOCKET_ALERTED;
	}
	tried = adhoc_ptp_recv(id, data, size);
	if (tried == ADHOC_AGAIN)
	{
		if (nonblocking)
			return (int)SCE_NET_ADHOC_ERROR_WOULD_BLOCK;
		return stream_wait(CALL_PTP_RECV, id, data, size, timeout, "ptp recv");
	}
	if (tried == ADHOC_DONE || !serverHasRelay)
		hleEatMicro(CALL_US);
	return tried == ADHOC_DONE ? 0 : (int)SCE_NET_ADHOC_ERROR_DISCONNECTED;
}

static int sceNetAdhocPtpRecv(int id, u32 data_addr, u32 size_addr, int timeout, int flag)
{
	return adhoc_leave(ptp_recv_call(id, data_addr, size_addr, timeout, flag));
}

static int ptp_flush_call(int id, int timeout, int nonblocking)
{
	AdhocSocket *sock = socket_of_type(id, SOCK_PTP);

	if (!netAdhocInited)
		return (int)SCE_NET_ADHOC_ERROR_NOT_INITIALIZED;
	if (!sock)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_SOCKET_ID;
	sock->nonblocking = nonblocking;
	if (sock->flags & ADHOC_F_ALERTFLUSH)
	{
		sock->alerted_flags |= ADHOC_F_ALERTFLUSH;
		return (int)SCE_NET_ADHOC_ERROR_SOCKET_ALERTED;
	}
	if (sock->data.ptp.state == ADHOC_PTP_STATE_ESTABLISHED)
	{
		hleEatMicro(CALL_US);
		if (adhoc_ptp_flush(id) == ADHOC_AGAIN)
		{
			if (nonblocking)
				return (int)SCE_NET_ADHOC_ERROR_WOULD_BLOCK;
			return stream_wait(CALL_PTP_FLUSH, id, NULL, NULL, timeout, "ptp flush");
		}
	}
	/* Dummy Result, Always success? */
	return 0;
}

static int sceNetAdhocPtpFlush(int id, int timeout, int flag)
{
	return adhoc_leave(ptp_flush_call(id, timeout, flag));
}

/* --- of both --- */

int NetAdhoc_SetSocketAlert(int id, s32 flag)
{
	AdhocSocket *sock = adhoc_socket(id);

	if (!sock)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_SOCKET_ID;
	/* FIXME: Should we return an error if we found an invalid flag? */
	sock->flags         = flag & ADHOC_F_ALERTALL;
	sock->alerted_flags = 0;
	return 0;
}

/* Flags seems to be bitmasks of ADHOC_F_ALERT... (need more games to test this) */
static int sceNetAdhocSetSocketAlert(int id, int flag)
{
	return (int)hleDelayResult(hleLogDebug(LOG_sceNet, NetAdhoc_SetSocketAlert(id, flag)), "set socket alert delay", 1000);
}

static int sceNetAdhocGetSocketAlert(int id, u32 flag_addr)
{
	const AdhocSocket *sock = adhoc_socket(id);

	if (!IsValidRange(flag_addr, 4))
		return (int)hleLogDebug(LOG_sceNet, SCE_NET_ADHOC_ERROR_INVALID_ARG);
	if (!sock)
		return (int)hleLogDebug(LOG_sceNet, SCE_NET_ADHOC_ERROR_INVALID_SOCKET_ID);
	WriteUnchecked_U32(sock->flags, flag_addr);
	return (int)hleLogDebug(LOG_sceNet, 0, "flags = %08x", sock->flags);
}

static int poll_sockets(u32 addr, int count, int timeout, int nonblocking)
{
	SceNetAdhocPollSd *sockets;
	adhoc_call_t *call;
	int i, affected;

	if (!netAdhocInited)
		return (int)SCE_NET_ADHOC_ERROR_NOT_INITIALIZED;
	if (count <= 0 || !IsValidAddress(addr) || (u32)count > MaxSizeAtAddress(addr) / sizeof(*sockets))
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ARG;
	sockets = (SceNetAdhocPollSd *)GetPointerWriteUnchecked(addr);
	for (i = 0; i < count; i++)
	{
		if (!adhoc_socket(sockets[i].id))
			return (int)SCE_NET_ADHOC_ERROR_INVALID_SOCKET_ID;
	}
	if (count > (int)FD_SETSIZE)
		count = FD_SETSIZE;
	if (!nonblocking)
	{
		/* The dummy WaitID(count+1) might not be unique thus have duplicate possibilities if there are multiple thread trying to
		 * poll the same numbers of socket at the same time */
		call = call_begin(CALL_POLL, count, count + 1);
		if (!call)
			return (int)SCE_NET_ADHOC_ERROR_BUSY;
		call->buffer = sockets;
		return call_wait(call, timeout, "adhoc pollsocket");
	}
	/* Bleach 7 seems to use nonblocking and check the return value > 0, or 0x80410709 (SCE_NET_ADHOC_ERROR_WOULD_BLOCK), also
	 * 0x80410717 (SCE_NET_ADHOC_ERROR_EXCEPTION_EVENT), when using prx files on JPCSP it can return 0 */
	affected = adhoc_poll(sockets, count);
	if (affected < 0)
		return (int)SCE_NET_ADHOC_ERROR_EXCEPTION_EVENT;
	/* Workaround to get 30 FPS instead of the too fast 60 FPS on Fate Unlimited Codes, and hleDelayResult doesn't works as
	 * good as hleEatMicro for this workaround. normally 1ms, but using 7.5ms here seems to show better result for Bleach Heat
	 * the Soul 7 and other games with too high FPS, but may have a risk of slowing down games that already runs at normal FPS?
	 * (need more games to test this) */
	hleEatMicro(CALL_US);
	return affected;
}

static int sceNetAdhocPollSocket(u32 addr, int count, int timeout, int nonblocking)
{
	return (int)hleLogDebug(LOG_sceNet, poll_sockets(addr, count, timeout, nonblocking));
}

/* A list of the sockets of a type, linked, or only the size it would have */
static int socket_stats(u32 size_addr, u32 addr, int type)
{
	const u32 entry = type == SOCK_PDP ? sizeof(SceNetAdhocPdpStat) : sizeof(SceNetAdhocPtpStat);
	const int there = count_sockets(type);
	int count, i;
	int found = 0;

	if (!netAdhocInited)
		return (int)SCE_NET_ADHOC_ERROR_NOT_INITIALIZED;
	if (!IsValidRange(size_addr, 4))
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ARG;
	if (!IsValidAddress(addr))
	{
		WriteUnchecked_U32(entry * there, size_addr);
		return 0;
	}
	count = MIN(ReadUnchecked_U32(size_addr) / entry, (u32)there);
	if (!IsValidRange(addr, count * entry))
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ARG;
	for (i = 1; i <= MAX_SOCKET && found < count; i++)
	{
		const AdhocSocket *sock = socket_of_type(i, type);
		const u32 at            = addr + found * entry;

		if (!sock)
			continue;
		if (type == SOCK_PDP)
			adhoc_pdp_update(i);
		else
			adhoc_ptp_update(i);
		MemcpyToGuestUnchecked(at, &sock->data, entry);
		/* Both begin with the next one and the ID. */
		WriteUnchecked_U32(0, at);
		WriteUnchecked_U32(i, at + 4);
		if (found > 0)
			WriteUnchecked_U32(at, at - entry);
		found++;
	}
	WriteUnchecked_U32(found * entry, size_addr);
	hleEatMicro(CALL_US); /* Not sure how long it supposed to take */
	return 0;
}

static int sceNetAdhocGetPdpStat(u32 size_addr, u32 addr)
{
	return (int)hleLogVerbose(LOG_sceNet, socket_stats(size_addr, addr, SOCK_PDP));
}

static int sceNetAdhocGetPtpStat(u32 size_addr, u32 addr)
{
	return (int)hleLogVerbose(LOG_sceNet, socket_stats(size_addr, addr, SOCK_PTP));
}

/* --- the library --- */

static u32 sceNetAdhocInit(void)
{
	if (netAdhocInited)
		return hleLogWarning(LOG_sceNet, SCE_NET_ADHOC_ERROR_ALREADY_INITIALIZED);
	netAdhocInited  = true;
	isAdhocctlBusy  = false;
	/* FIXME: It seems official prx is using sceNetAdhocGameModeDeleteMaster in here? */
	gamemode_delete_master();
	deleteAllGMB();
	adhoc_sockets_start();
	if (config_wlan_enabled())
		osd_message_translated("Ad Hoc multiplayer", adhocOverLink ? "link" : serverHasRelay ? "Relay server mode" : "P2P mode");
	return hleLogInfo(LOG_sceNet, 0);
}

void adhoc_library_term(void)
{
	/* Since Adhocctl & AdhocMatching uses Sockets & Threads we should terminate them also to release their resources */
	adhocctl_term();
	if (!netAdhocInited)
		return;
	deleteAllGMB();
	deleteAllAdhocSockets();
	aemu_post_office_reset();
	netAdhocInited = false;
}

/* WLAN might be disabled in the middle of successfull multiplayer, but we still need to cleanup all the sockets right?
 * TODO: Reportedly returns SCE_KERNEL_ERROR_LWMUTEX_NOT_FOUND in some cases? Only seen returning 0 in tests. */
static int sceNetAdhocTerm(void)
{
	adhoc_library_term();
	hleEatMicro(adhocDefaultDelay);
	return (int)hleLogInfo(LOG_sceNet, 0);
}

void __NetAdhocInit(void)
{
	FriendFinderSetRunning(false);
	netAdhocInited    = false;
	netAdhocctlInited = false;
	adhocOverLink     = adhoclink_active() != 0;
	adhoclink_reset();

	memset(adhocctl_handlers, 0, sizeof(adhocctl_handlers));
	memset(adhocctl_requests, 0, sizeof(adhocctl_requests));
	adhoc_calls_clear();
	adhoc_discover_init();
	adhocctl_notify_event = coretiming_register("__AdhocctlNotify", adhocctl_notify);
	adhoc_socket_event    = coretiming_register("__AdhocSocketNotify", adhoc_socket_notify);
	gamemode_event        = coretiming_register("__GameModeNotify", gamemode_notify);
	adhocctl_state_event  = coretiming_register("__AdhocctlState", adhocctl_state_change);

	adhoc_server_stop();
	if (config_wlan_enabled() && config_adhoc_server_enabled() && !adhocOverLink)
		adhoc_server_start(config_adhoc_server(), SERVER_PORT);
}

void __NetAdhocShutdown(void)
{
	adhoc_server_stop();
	adhoc_library_term();
	FriendFinderFree();
	if (dummyThreadHackAddr)
		block_free(&kernelMemory, dummyThreadHackAddr);
	if (matchingThreadHackAddr)
		block_free(&kernelMemory, matchingThreadHackAddr);
	dummyThreadHackAddr    = 0;
	matchingThreadHackAddr = 0;
}

/* --- AdhocC.h --- */

void adhoc_init(void)
{
	const char *server = config_adhoc_server();
	size_t length;

	portOffset         = (u16)config_adhoc_port_offset();
	minSocketTimeoutUS = config_adhoc_min_timeout_ms() * 1000u;

	g_adhocServerIP.sin_family      = AF_INET;
	g_adhocServerIP.sin_port        = htons(SERVER_PORT);
	g_adhocServerIP.sin_addr.s_addr = INADDR_NONE;

	/* The entire 127.*.*.* is reserved for loopback. */
	g_localhostIP.sin_family      = AF_INET;
	g_localhostIP.sin_addr.s_addr = htonl(0x7F000001 + PPSSPP_ID - 1);
	g_localhostIP.sin_port        = 0;

	server       += strspn(server, " \t\r\n");
	length        = strcspn(server, " \t\r\n");
	isLocalServer = strncmp(server, "127.", 4) == 0 || (length == 9 && strncasecmp(server, "localhost", 9) == 0);

	adhoc_sockets_init();
	memset(&parameter, 0, sizeof(parameter));
}

void adhoc_init_callbacks(void)
{
	dummyThreadHackAddr = net_make_loop(dummyThreadCode, "sceNetAdhoc", "__NetTriggerCallbacks", "dummythreadhack");
	matching_init_callbacks();
	adhocctl_action_init();
}

void adhoc_shutdown(void)
{
	int i;

	memset(&parameter, 0, sizeof(parameter));
	adhoc_sockets_free();
	for (i = 0; i < ADHOC_CALLS; i++)
		free(adhoc_calls[i].targets);
	memset(adhoc_calls, 0, sizeof(adhoc_calls));
}

void adhoc_term(void)
{
	adhocctl_term();
	matching_term();
	adhoc_library_term();
}

void adhoc_close_sockets(void)
{
	deleteAllAdhocSockets();
}

void adhoc_clear_sockets(void)
{
	memset(adhocSockets, 0, sizeof(adhocSockets));
}

bool adhoc_over_link(void)
{
	return adhocOverLink;
}

HLE_WRAP0(HLE_RET, sceNetAdhocInit)
HLE_WRAP0(HLE_RET, sceNetAdhocTerm)
HLE_WRAP1(HLE_RET, sceNetAdhocctlConnect, S)
HLE_WRAP4(HLE_RET, sceNetAdhocPdpCreate, S, N, N, N)
HLE_WRAP7(HLE_RET, sceNetAdhocPdpSend, N, S, N, P, N, N, N)
HLE_WRAP7(HLE_RET, sceNetAdhocPdpRecv, N, P, P, P, P, N, N)
HLE_WRAP2(HLE_RET, sceNetAdhocPdpDelete, N, N)
HLE_WRAP2(HLE_RET, sceNetAdhocGetPdpStat, N, N)
HLE_WRAP2(HLE_RET, sceNetAdhocPtpClose, N, N)
HLE_WRAP5(HLE_RET, sceNetAdhocPtpSend, N, N, N, N, N)
HLE_WRAP8(HLE_RET, sceNetAdhocPtpOpen, S, N, S, N, N, N, N, N)
HLE_WRAP5(HLE_RET, sceNetAdhocPtpRecv, N, N, N, N, N)
HLE_WRAP5(HLE_RET, sceNetAdhocPtpAccept, N, N, N, N, N)
HLE_WRAP7(HLE_RET, sceNetAdhocPtpListen, S, N, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceNetAdhocPtpConnect, N, N, N)
HLE_WRAP3(HLE_RET, sceNetAdhocPtpFlush, N, N, N)
HLE_WRAP2(HLE_RET, sceNetAdhocGetPtpStat, N, N)
HLE_WRAP3(HLE_RET, sceNetAdhocGameModeCreateReplica, S, N, N)
HLE_WRAP0(HLE_RET, sceNetAdhocGameModeUpdateMaster)
HLE_WRAP2(HLE_RET, sceNetAdhocGameModeUpdateReplica, N, N)
HLE_WRAP0(HLE_RET, sceNetAdhocGameModeDeleteMaster)
HLE_WRAP1(HLE_RET, sceNetAdhocGameModeDeleteReplica, N)
HLE_WRAP2(HLE_RET, sceNetAdhocGameModeCreateMaster, N, N)
HLE_WRAP2(HLE_RET, sceNetAdhocSetSocketAlert, N, N)
HLE_WRAP2(HLE_RET, sceNetAdhocGetSocketAlert, N, N)
HLE_WRAP4(HLE_RET, sceNetAdhocPollSocket, N, N, N, N)

static const HLEFunction sceNetAdhoc[] =
{
	{0XE1D621D7, Wrap_sceNetAdhocInit,                          "sceNetAdhocInit",                        'x', ""         },
	{0XA62C6F57, Wrap_sceNetAdhocTerm,                          "sceNetAdhocTerm",                        'i', ""         },
	{0X0AD043ED, Wrap_sceNetAdhocctlConnect,                    "sceNetAdhocctlConnect",                  'i', "s"        },
	{0X6F92741B, Wrap_sceNetAdhocPdpCreate,                     "sceNetAdhocPdpCreate",                   'i', "siix"     },
	{0XABED3790, Wrap_sceNetAdhocPdpSend,                       "sceNetAdhocPdpSend",                     'i', "isxpiii"  },
	{0XDFE53E03, Wrap_sceNetAdhocPdpRecv,                       "sceNetAdhocPdpRecv",                     'i', "ippppxi"  },
	{0X7F27BB5E, Wrap_sceNetAdhocPdpDelete,                     "sceNetAdhocPdpDelete",                   'i', "ii"       },
	{0XC7C1FC57, Wrap_sceNetAdhocGetPdpStat,                    "sceNetAdhocGetPdpStat",                  'i', "xx"       },
	{0X157E6225, Wrap_sceNetAdhocPtpClose,                      "sceNetAdhocPtpClose",                    'i', "ii"       },
	{0X4DA4C788, Wrap_sceNetAdhocPtpSend,                       "sceNetAdhocPtpSend",                     'i', "ixxii"    },
	{0X877F6D66, Wrap_sceNetAdhocPtpOpen,                       "sceNetAdhocPtpOpen",                     'i', "sisiiiii" },
	{0X8BEA2B3E, Wrap_sceNetAdhocPtpRecv,                       "sceNetAdhocPtpRecv",                     'i', "ixxii"    },
	{0X9DF81198, Wrap_sceNetAdhocPtpAccept,                     "sceNetAdhocPtpAccept",                   'i', "ixxii"    },
	{0XE08BDAC1, Wrap_sceNetAdhocPtpListen,                     "sceNetAdhocPtpListen",                   'i', "siiiiii"  },
	{0XFC6FC07B, Wrap_sceNetAdhocPtpConnect,                    "sceNetAdhocPtpConnect",                  'i', "iii"      },
	{0X9AC2EEAC, Wrap_sceNetAdhocPtpFlush,                      "sceNetAdhocPtpFlush",                    'i', "iii"      },
	{0XB9685118, Wrap_sceNetAdhocGetPtpStat,                    "sceNetAdhocGetPtpStat",                  'i', "xx"       },
	{0X3278AB0C, Wrap_sceNetAdhocGameModeCreateReplica,         "sceNetAdhocGameModeCreateReplica",       'i', "sxi"      },
	{0X98C204C8, Wrap_sceNetAdhocGameModeUpdateMaster,          "sceNetAdhocGameModeUpdateMaster",        'i', ""         },
	{0XFA324B4E, Wrap_sceNetAdhocGameModeUpdateReplica,         "sceNetAdhocGameModeUpdateReplica",       'i', "ix"       },
	{0XA0229362, Wrap_sceNetAdhocGameModeDeleteMaster,          "sceNetAdhocGameModeDeleteMaster",        'i', ""         },
	{0X0B2228E9, Wrap_sceNetAdhocGameModeDeleteReplica,         "sceNetAdhocGameModeDeleteReplica",       'i', "i"        },
	{0X7F75C338, Wrap_sceNetAdhocGameModeCreateMaster,          "sceNetAdhocGameModeCreateMaster",        'i', "xi"       },
	{0X73BFD52D, Wrap_sceNetAdhocSetSocketAlert,                "sceNetAdhocSetSocketAlert",              'i', "ii"       },
	{0X4D2CE199, Wrap_sceNetAdhocGetSocketAlert,                "sceNetAdhocGetSocketAlert",              'i', "ix"       },
	{0X7A662D6B, Wrap_sceNetAdhocPollSocket,                    "sceNetAdhocPollSocket",                  'i', "xiii"     },
	/* Fake function for PPSSPP's use. */
	{0X756E6E6F, __NetTriggerCallbacks,                         "__NetTriggerCallbacks",                  'v', ""         },
};

void Register_sceNetAdhoc(void)
{
	RegisterHLEModule("sceNetAdhoc", ARRAY_SIZE(sceNetAdhoc), sceNetAdhoc);
}
