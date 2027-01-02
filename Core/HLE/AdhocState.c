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
/* Ad hoc mode in save states. Its sockets are gone after a load, but for the consoles that a frontend links: it saves the
 * others and what is in the air with this one, and everything goes on where it was. */

#include <retro_posix_source.h>

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Net/SocketCompat.h"

#include "Common/Serialize/Serializer.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/AdhocC.h"
#include "Core/HLE/AdhocInternal.h"
#include "Core/HLE/AdhocSockets.h"
#include "Core/HLE/GameMode.h"
#include "Core/HLE/NetAdhocCommon.h"
#include "Core/HLE/adhoc_link.h"
#include "Core/HLE/proAdhoc.h"
#include "Core/HLE/sceNetAdhoc.h"
#include "Core/HLE/sceNetAdhocMatching.h"
#include "Core/MemMapC.h"
#include "libretro/libretro_link.h"

/* --- what there always is --- */

static void handlers_state(PointerWrap *p)
{
	int count = 0;
	int i, id;

	for (i = 0; i < MAX_ADHOCCTL_HANDLERS; i++)
		count += adhocctl_handlers[i].entryPoint != 0;
	count = state_count(p, count, sizeof(id) + sizeof(AdhocctlHandler));
	if (state_loading(p))
	{
		memset(adhocctl_handlers, 0, sizeof(adhocctl_handlers));
		for (i = 0; i < count; i++)
		{
			AdhocctlHandler handler;

			STATE_DO(p, id);
			STATE_DO(p, handler);
			if (id >= 0 && id < MAX_ADHOCCTL_HANDLERS)
				adhocctl_handlers[id] = handler;
		}
		return;
	}
	for (id = 0; id < MAX_ADHOCCTL_HANDLERS; id++)
	{
		if (!adhocctl_handlers[id].entryPoint)
			continue;
		STATE_DO(p, id);
		STATE_DO(p, adhocctl_handlers[id]);
	}
}

static void request_state(PointerWrap *p, adhocctl_request_t *request)
{
	STATE_DO(p, request->uid);
	STATE_DO(p, request->opcode);
	STATE_DO(p, request->group);
}

static void requests_state(PointerWrap *p)
{
	int count = 0;
	int i;

	for (i = 0; i < ADHOCCTL_REQUESTS; i++)
		count += adhocctl_requests[i].uid != 0;
	count = state_count(p, count, sizeof(int) + 1 + ADHOCCTL_GROUPNAME_LEN);
	if (state_loading(p))
	{
		memset(adhocctl_requests, 0, sizeof(adhocctl_requests));
		for (i = 0; i < count; i++)
		{
			adhocctl_request_t request;

			request_state(p, &request);
			if (i < ADHOCCTL_REQUESTS)
				adhocctl_requests[i] = request;
		}
		return;
	}
	for (i = 0; i < ADHOCCTL_REQUESTS; i++)
	{
		if (adhocctl_requests[i].uid)
			request_state(p, &adhocctl_requests[i]);
	}
}

/* --- what a link has more --- */

static void do_parts(PointerWrap *p, int (*state)(int part, void **data, size_t *length))
{
	void *data;
	size_t length;
	int part;

	for (part = 0; state(part, &data, &length); part++)
	{
		if (length)
			state_do(p, data, length);
	}
}

static void link_state(PointerWrap *p)
{
	struct psplink_saved saved;

	psplink_save(&saved);
	STATE_DO(p, saved);
	if (state_loading(p))
		psplink_restore(&saved);
	do_parts(p, psplink_state);
	do_parts(p, adhoclink_state);
}

static void sockets_state(PointerWrap *p)
{
	int i;

	for (i = 0; i < MAX_SOCKET; i++)
	{
		bool used = adhocSockets[i] != NULL;
		int handle, connecting;
		AdhocSocket *sock;

		STATE_DO(p, used);
		if (!used)
			continue;
		if (state_loading(p))
			adhocSockets[i] = state_failed(p) ? NULL : (AdhocSocket *)calloc(1, sizeof(*sock));
		sock = adhocSockets[i];
		if (!sock)
		{
			state_fail(p);
			return;
		}
		state_do(p, sock, offsetof(AdhocSocket, postofficeHandle));
		handle     = adhocOverLink ? adhoclink_socket_number(sock->postofficeHandle) : 0;
		connecting = adhocOverLink ? adhoclink_socket_number(sock->connecting) : 0;
		STATE_DO(p, handle);
		STATE_DO(p, connecting);
		if (state_loading(p))
		{
			sock->postofficeHandle = adhoclink_socket(handle);
			sock->connecting      = adhoclink_socket(connecting);
		}
	}
}

/* A pointer into the guest's memory, with size bytes there */
static void *guest_state(PointerWrap *p, void *pointer, u32 size)
{
	u32 address = pointer ? GetAddressFromHostPointerUnchecked(pointer) : 0;

	STATE_DO(p, address);
	if (!state_loading(p))
		return pointer;
	return address && IsValidRange(address, size) ? GetPointerWriteUnchecked(address) : NULL;
}

static void call_state(PointerWrap *p, adhoc_call_t *call)
{
	STATE_DO(p, call->key);
	STATE_DO(p, call->type);
	STATE_DO(p, call->id);
	call->buffer = guest_state(p, call->buffer, 1);
	call->size   = (s32 *)guest_state(p, call->size, sizeof(*call->size));
	STATE_DO(p, call->timeout);
	STATE_DO(p, call->start);
	call->mac  = (SceNetEtherAddr *)guest_state(p, call->mac, sizeof(*call->mac));
	call->port = (u16 *)guest_state(p, call->port, sizeof(*call->port));
}

/* Whether what was loaded is one that can go on */
static bool call_usable(const adhoc_call_t *call)
{
	if (call->key == 0)
		return false;
	switch (call->type)
	{
		case CALL_PTP_CONNECT:
		case CALL_PTP_ACCEPT:
		case CALL_PTP_FLUSH:
			return true;
		case CALL_PDP_SEND:
			return call->buffer != NULL;
		case CALL_PTP_SEND:
		case CALL_PTP_RECV:
		case CALL_PDP_RECV:
			return call->buffer && call->size;
		case CALL_POLL:
			return call->buffer && call->id > 0 && call->id <= (int)FD_SETSIZE
				&& IsValidRange(GetAddressFromHostPointerUnchecked(call->buffer), call->id * sizeof(SceNetAdhocPollSd));
	}
	return false;
}

static bool has_targets(const adhoc_call_t *call)
{
	return call->key && (call->type == CALL_PDP_SEND || call->type == CALL_PTP_CONNECT);
}

static adhoc_call_t *call_with_targets(u64 key)
{
	int i;

	for (i = 0; i < ADHOC_CALLS; i++)
	{
		if (adhoc_calls[i].key == key && has_targets(&adhoc_calls[i]))
			return &adhoc_calls[i];
	}
	return NULL;
}

static void target_state(PointerWrap *p, adhoc_target_t *target)
{
	STATE_DO(p, target->ip);
	STATE_DO(p, target->port);
	STATE_DO(p, target->offset);
	STATE_DO(p, target->mac);
}

static void load_calls(PointerWrap *p)
{
	int count = state_count(p, 0, 48);
	int i, j;

	adhoc_calls_clear();
	for (i = 0; i < count; i++)
	{
		adhoc_call_t loaded;
		adhoc_call_t *call;

		memset(&loaded, 0, sizeof(loaded));
		call_state(p, &loaded);
		call = call_usable(&loaded) && !state_failed(p) ? adhoc_call_new(loaded.key) : NULL;
		if (!call)
			continue;
		loaded.targets     = call->targets;
		loaded.target_room = call->target_room;
		*call              = loaded;
	}

	count = state_count(p, 0, 17);
	for (i = 0; i < count; i++)
	{
		adhoc_call_t *call;
		u64 key = 0;
		int length = 0;
		bool broadcast;
		int targets;

		STATE_DO(p, key);
		STATE_DO(p, length);
		STATE_DO(p, broadcast);
		targets = state_count(p, 0, 14);
		call    = call_with_targets(key);
		if (call)
			call->length = length > 0 && call->buffer && IsValidRange(GetAddressFromHostPointerUnchecked(call->buffer), length) ? length : 0;
		for (j = 0; j < targets; j++)
		{
			adhoc_target_t target;

			memset(&target, 0, sizeof(target));
			target_state(p, &target);
			if (call)
				adhoc_call_add_target(call, &target);
		}
	}
}

static void calls_state(PointerWrap *p)
{
	int count   = 0;
	int targets = 0;
	int i, j;

	if (state_loading(p))
	{
		load_calls(p);
		return;
	}
	for (i = 0; i < ADHOC_CALLS; i++)
	{
		count   += adhoc_calls[i].key != 0;
		targets += has_targets(&adhoc_calls[i]);
	}
	state_count(p, count, 1);
	for (i = 0; i < ADHOC_CALLS; i++)
	{
		if (adhoc_calls[i].key)
			call_state(p, &adhoc_calls[i]);
	}
	state_count(p, targets, 1);
	for (i = 0; i < ADHOC_CALLS; i++)
	{
		adhoc_call_t *call = &adhoc_calls[i];
		bool broadcast     = call->target_count > 1;

		if (!has_targets(call))
			continue;
		STATE_DO(p, call->key);
		STATE_DO(p, call->length);
		STATE_DO(p, broadcast);
		state_count(p, call->target_count, 1);
		for (j = 0; j < call->target_count; j++)
			target_state(p, &call->targets[j]);
	}
}

/* A list of nodes that begin with their next pointer, without that and in order. node_size is with it. */
static void list_state(PointerWrap *p, void **list, size_t node_size)
{
	int count = 0;
	void *node, *next;
	int i;

	for (node = *list; node; node = next)
	{
		/* The nodes are packed. */
		memcpy(&next, node, sizeof(next));
		count++;
	}
	count = state_count(p, count, node_size - sizeof(next));
	if (!state_loading(p))
	{
		for (node = *list; node; node = next)
		{
			memcpy(&next, node, sizeof(next));
			state_do(p, (u8 *)node + sizeof(next), node_size - sizeof(next));
		}
		return;
	}
	*list = NULL;
	for (i = 0; i < count; i++)
	{
		node = calloc(1, node_size);
		if (!node)
		{
			state_fail(p);
			return;
		}
		state_do(p, (u8 *)node + sizeof(next), node_size - sizeof(next));
		if (i == 0)
			*list = node;
		else
			memcpy(next, &node, sizeof(node));
		next = node;
	}
}

static void friends_state(PointerWrap *p)
{
	void *list = friends;

	list_state(p, &list, sizeof(*friends));
	friends = (SceNetAdhocctlPeerInfo *)list;
}

static void groups_state(PointerWrap *p, SceNetAdhocctlScanInfo **groups)
{
	void *list = *groups;

	list_state(p, &list, sizeof(**groups));
	*groups = (SceNetAdhocctlScanInfo *)list;
}

static void events_state(PointerWrap *p)
{
	int count = state_count(p, adhocctl_event_count, sizeof(adhocctl_event_t));
	int i;

	if (!state_loading(p))
	{
		state_do(p, adhocctl_events, count * sizeof(adhocctl_events[0]));
		return;
	}
	adhocctl_event_count = 0;
	for (i = 0; i < count; i++)
	{
		adhocctl_event_t event;

		STATE_DO(p, event);
		__UpdateAdhocctlHandlers(event.flag, event.error);
	}
}

static void gamemode_state(PointerWrap *p)
{
	/* What is in it is read and used up within one call. */
	bool buffer = gameModeBuffer != NULL;

	STATE_DO(p, adhocctlCurrentMode);
	STATE_DO(p, gameModeSocket);
	STATE_DO(p, gameModeBuffSize);
	STATE_DO(p, buffer);
	if (state_loading(p))
	{
		gameModeBuffer = buffer && gameModeBuffSize > 0 && !state_failed(p) ? (u8 *)calloc(1, gameModeBuffSize) : NULL;
		if (!gameModeBuffer)
			gameModeBuffSize = 0;
	}
	gamemode_do_state(p);
}

static void forget_link(void)
{
	int i;

	for (i = 0; i < MAX_SOCKET; i++)
	{
		free(adhocSockets[i]);
		adhocSockets[i] = NULL;
	}
	adhoclink_reset();
	adhoc_calls_clear();
	friends_free();
	networks_free(true);
	deleteAllGMB();
	matching_forget();
	adhocctl_event_count = 0;
}

/* The two are whether the libraries were initialized. Loaded where there is no link, it is read and dropped, as other states
 * drop their sockets. */
static void linked_state(PointerWrap *p, bool net_inited, bool ctl_inited)
{
	bool scanning;
	int unused = 0;

	if (state_loading(p))
		forget_link();

	link_state(p);
	sockets_state(p);
	calls_state(p);
	friends_state(p);
	groups_state(p, &networks);
	scanning = newnetworks != NULL;
	STATE_DO(p, scanning);
	if (scanning)
		groups_state(p, &newnetworks);
	events_state(p);
	STATE_DO(p, parameter);
	STATE_DO(p, product_code);
	STATE_DO(p, adhocctlStartTime);
	STATE_DO(p, isAdhocctlNeedLogin);
	STATE_DO(p, g_adhocServerConnected);
	STATE_DO(p, g_adhocServerLoginFailed);
	STATE_DO(p, unused);
	gamemode_state(p);
	matching_state_link(p);

	if (!state_loading(p))
		return;
	if (!adhocOverLink || state_failed(p))
	{
		forget_link();
		adhocctlCurrentMode    = ADHOCCTL_MODE_NONE;
		isAdhocctlNeedLogin    = false;
		g_adhocServerConnected = false;
		matching_state_undo();
		return;
	}
	netAdhocInited    = net_inited;
	netAdhocctlInited = ctl_inited;
	FriendFinderSetRunning(ctl_inited);
	adhoc_sockets_on_link();
}

/* --- all of it --- */

static void event_state(PointerWrap *p, bool there, int *event, const char *name, coretiming_callback_t callback)
{
	if (there)
		STATE_DO(p, *event);
	else
		*event = -1;
	*event = coretiming_restore(*event, name, callback);
}

void __NetAdhocDoState(PointerWrap *p)
{
	const int s            = state_section(p, "sceNetAdhoc", 1, 11);
	const bool net_inited  = netAdhocInited;
	const bool ctl_inited  = netAdhocctlInited;
	bool saved_net_inited  = netAdhocInited;
	bool saved_ctl_inited  = netAdhocctlInited;
	bool on_link           = adhocOverLink;
	int action;

	if (!s)
		return;

	STATE_DO(p, netAdhocInited);
	STATE_DO(p, netAdhocctlInited);
	matching_state_inited(p);
	handlers_state(p);

	matching_state_action(p, s >= 2);
	if (s >= 2)
		STATE_DO(p, dummyThreadHackAddr);
	else
		dummyThreadHackAddr = 0;

	action = s >= 3 ? adhocctl_action() : -1;
	if (s >= 3)
		STATE_DO(p, action);
	adhocctl_action_restore(action);
	matching_state_loop(p, s >= 3);

	if (s >= 4)
		STATE_DO(p, adhoc_thread);
	else
		adhoc_thread = 0;
	matching_state_threads(p, s >= 4);

	if (s >= 5)
	{
		STATE_DO(p, adhocConnectionType);
		STATE_DO(p, adhocctlState);
	}
	else
	{
		adhocConnectionType = ADHOC_CONNECT;
		adhocctlState       = ADHOCCTL_STATE_DISCONNECTED;
	}
	event_state(p, s >= 5, &adhocctl_notify_event, "__AdhocctlNotify", adhocctl_notify);
	event_state(p, s >= 5, &adhoc_socket_event, "__AdhocSocketNotify", adhoc_socket_notify);
	event_state(p, s >= 6, &gamemode_event, "__GameModeNotify", gamemode_notify);
	event_state(p, s >= 7, &adhocctl_state_event, "__AdhocctlState", adhocctl_state_change);
	if (s >= 8)
	{
		STATE_DO(p, isAdhocctlBusy);
		STATE_DO(p, netAdhocGameModeEntered);
		STATE_DO(p, netAdhocEnterGameModeTimeout);
	}
	else
	{
		isAdhocctlBusy               = false;
		netAdhocGameModeEntered      = false;
		netAdhocEnterGameModeTimeout = 15000000;
	}
	/* A thread may be waiting on one (sceNetAdhocctlInit waits for the login.) Without it, the wait ends in an error, which
	 * for Init can't be retried: the library already counts as inited. */
	if (s >= 9)
	{
		requests_state(p);
		if (state_loading(p))
			adhocctlStartTime = AdhocNowUs();
	}
	else
		memset(adhocctl_requests, 0, sizeof(adhocctl_requests));
	matching_state_tick(p, s >= 10);

	if (state_loading(p))
	{
		adhocctl_event_count = 0;
		adhoc_calls_clear();
		deleteAllAdhocSockets();
		matching_state_loaded();
		/* Let's not change "Inited" value when Loading SaveState to prevent memory & port leaks */
		netAdhocctlInited   = ctl_inited;
		netAdhocInited      = net_inited;
		isAdhocctlNeedLogin = false;
	}

	if (s >= 11)
		STATE_DO(p, on_link);
	else
		on_link = false;
	if (on_link)
	{
		STATE_DO(p, saved_net_inited);
		STATE_DO(p, saved_ctl_inited);
		linked_state(p, saved_net_inited, saved_ctl_inited);
	}
	state_section_end(p, "sceNetAdhoc");
}
