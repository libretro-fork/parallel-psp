/* Copyright (c) 2025- PPSSPP Project.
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
/* The packets begin with their opcode. HELLO, JOIN, CANCEL and BULK have the length of the data in
 * 32 bits and the data behind it, ACCEPT has the number of siblings between those, and their MAC
 * addresses at the end. BIRTH and DEATH have a MAC address, PING and BYE nothing.
 *
 * FIXME: When using JPCSP + prx files the data being sent have a header of 12 bytes instead of 5 bytes:
 * [01(always 1? size of the next data? or combined with next byte as U16_BE opcode?) 01(matching
 * opcode, or combined with previous byte as U16_BE opcode?) 01 E0(size of next data + hello data in
 * big-endian/U16_BE) 00 0F 42 40(U32_BE? time?) 00 0F 42 40(U32_BE? time?)], followed by hello data
 * (0x1D8 bytes of opt data, based on Ys vs. Sora no Kiseki), and followed by 16 bytes of (optional?)
 * footer [01 00 00 .. 00 00](footer doesn't exist if the size after opcode is 00 00) */

#include <retro_posix_source.h>

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/msvc.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>

#include "Common/LogC.h"
#include "Common/LogOnce.h"
#include "Common/System/OSD.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/AdhocC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/NetAdhocCommon.h"
#include "Core/HLE/proAdhoc.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelThread.h"
#include "Core/HLE/sceNet.h"
#include "Core/HLE/sceNetAdhocMatching.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemMapC.h"
#include "Core/Util/BlockAllocator.h"

/* The loops run once in this time, on the emulation thread. */
#define TICK_US            10000
/* Give a little time to make sure matching Threads are ready before the game use the next sceNet
 * functions, should've checked for status instead of guessing the time? */
#define START_DELAY_US     30000
/* For internet play we need higher timeout than what the game wanted */
#define MORE_TIMEOUT_US    500000

#define LOOP_TAG           "matchingThreadHack"

/* An opcode and a length */
#define HEADER             5

enum
{
	MODE_PARENT = 1,
	MODE_CHILD  = 2,
	MODE_P2P    = 3
};

/* For the game's handler */
enum
{
	EVENT_HELLO        = 1,
	EVENT_REQUEST      = 2,
	EVENT_LEAVE        = 3,
	EVENT_DENY         = 4,
	EVENT_CANCEL       = 5,
	EVENT_ACCEPT       = 6,
	EVENT_ESTABLISHED  = 7,  /* Should only be triggered on Parent/P2P mode and for Parent/P2P peer ? */
	EVENT_TIMEOUT      = 8,  /* The same, and BYE too ? */
	EVENT_ERROR        = 9,
	EVENT_BYE          = 10,
	EVENT_DATA         = 11,
	EVENT_DATA_ACK     = 12,
	EVENT_DATA_TIMEOUT = 13
};

enum
{
	PACKET_PING       = 0,
	PACKET_HELLO      = 1,
	PACKET_JOIN       = 2,
	PACKET_ACCEPT     = 3,
	PACKET_CANCEL     = 4,
	PACKET_BULK       = 5,
	PACKET_BULK_ABORT = 6,
	PACKET_BIRTH      = 7,
	PACKET_DEATH      = 8,
	PACKET_BYE        = 9
};

enum
{
	PEER_SELF             = 0,
	PEER_OFFER            = 1,  /* only seen in P2P and PARENT mode after hello */
	PEER_PARENT           = 2,  /* only seen in CHILD mode after connection accept */
	PEER_CHILD            = 3,  /* only seen in PARENT and CHILD mode after connection accept */
	PEER_P2P              = 4,  /* only seen in P2P mode after connection accept */
	PEER_INCOMING_REQUEST = 5,  /* only seen in P2P and PARENT mode after connection request */
	PEER_OUTGOING_REQUEST = 6,
	PEER_CANCELLING       = 7
};

/* These three are in states as they are. */
typedef struct
{
	SceNetEtherAddr mac;
	u8 pad[2];
	s32 state;
	s32 sending;
	u64 last_ping;             /* 0 for one that is to time out */
} peer_t;

typedef struct
{
	SceNetEtherAddr mac;
	u16 port;
} port_t;

/* For the handler: the match, the event, the address of a MAC address, the length and address of the
 * data, and the handler itself */
typedef struct
{
	u32 data[6];
} call_t;

typedef struct
{
	u32 next;
	SceNetEtherAddr mac;
	u8 pad[2];
} member_info_t;

typedef struct
{
	s32 pool;
	s32 maximum;
	s32 free;
} pool_stat_t;

/* What is to be done or told, the latest first. The data is right behind the header, so both go out
 * as they are. */
typedef struct
{
	s32 length;                /* of the data */
	s32 before;                /* where the one before it is, or -1 */
	SceNetEtherAddr mac;
	u8 header[HEADER];         /* the opcode or event, and the length again */
	u8 pad;
} message_t;

#define MESSAGE_DATA (offsetof(message_t, header) + HEADER)

typedef struct
{
	u8 *data;
	int used;
	int size;
	int top;                   /* the latest, if used isn't 0 */
} messages_t;

typedef struct match
{
	struct match *next;
	s32 id;
	s32 mode;
	s32 running;
	s32 max_peers;             /* with itself */

	peer_t *peers;             /* the latest last */
	int peer_count;
	int peer_size;
	port_t *ports;             /* where the peers' packets came from, by MAC address */
	int port_count;
	int port_size;

	SceNetEtherAddr mac;
	u16 port;
	s32 socket;
	s32 rx_size;
	u8 *rx;
	u32 hello_us;              /* 0 for never, as are the next two */
	u32 keepalive_us;
	u32 resend_us;
	s32 resend_count;
	s32 keepalive_count;
	u32 handler;
	s32 hello_length;
	u32 hello_addr;
	u8 *hello;                 /* the whole packet */
	int hello_size;
	u64 timeout;
	s32 thread;                /* which of threads */
	bool event_running;
	bool input_running;
	u64 last_ping;
	u64 last_hello;
	messages_t events;
	messages_t sends;
} match_t;

static bool inited;
static bool inited_before;     /* the load */
static int started;
static int started_before;
static match_t *matches;       /* the latest first */
static int tick_event = -1;
static int after_call;

/* The thread of each match, which runs the handler: 0 if there is none */
static SceUID *threads;
static int thread_count;
static int thread_size;

static call_t *calls;
static int call_count;
static int call_size;

/* A packet that has to be put together */
static u8 *out;
static int out_size;

/* Room for one more. False if there is no memory. */
static bool grow(void **data, int count, int *size, size_t elem)
{
	const int bigger = *size ? *size * 2 : 16;
	void *moved;

	if (count < *size)
		return true;
	moved = realloc(*data, bigger * elem);
	if (!moved)
		return false;
	*data = moved;
	*size = bigger;
	return true;
}

static bool grow_bytes(u8 **data, int *size, int needed)
{
	u8 *moved;

	if (needed <= *size)
		return true;
	moved = (u8 *)realloc(*data, needed);
	if (!moved)
		return false;
	*data = moved;
	*size = needed;
	return true;
}

static match_t *find_match(int id)
{
	match_t *m = matches;

	while (m && m->id != id)
		m = m->next;
	return m;
}

/* --- peers --- */

static peer_t *find_peer(match_t *m, const SceNetEtherAddr *mac)
{
	int i;

	for (i = m->peer_count - 1; i >= 0; i--)
		if (isMacMatch(&m->peers[i].mac, mac))
			return &m->peers[i];
	return NULL;
}

static peer_t *find_peer_in(match_t *m, int state)
{
	int i;

	for (i = m->peer_count - 1; i >= 0; i--)
		if (m->peers[i].state == state)
			return &m->peers[i];
	return NULL;
}

/* Moves the others. NULL if there is no memory. */
static peer_t *add_peer(match_t *m, const SceNetEtherAddr *mac, int state)
{
	peer_t *peer;

	if (!grow((void **)&m->peers, m->peer_count, &m->peer_size, sizeof(*m->peers)))
		return NULL;
	peer = &m->peers[m->peer_count++];
	memset(peer, 0, sizeof(*peer));
	peer->mac       = *mac;
	peer->state     = state;
	peer->last_ping = coretiming_us();
	return peer;
}

/* The one it has, or a new one */
static void set_peer(match_t *m, const SceNetEtherAddr *mac, int state)
{
	peer_t *peer = find_peer(m, mac);

	if (!peer)
	{
		add_peer(m, mac, state);
		return;
	}
	peer->state     = state;
	peer->sending   = 0;
	peer->last_ping = coretiming_us();
}

static void delete_peer(match_t *m, peer_t *peer)
{
	const int after = m->peer_count - 1 - (int)(peer - m->peers);

	INFO_LOG(LOG_sceNet, "Removing Member Peer " MAC_FORMAT, MAC_ARGS(&peer->mac));
	memmove(peer, peer + 1, after * sizeof(*peer));
	m->peer_count--;
}

static int count_children(const match_t *m)
{
	int count = 0;
	int i;

	for (i = 0; i < m->peer_count; i++)
		if (m->peers[i].state == PEER_CHILD)
			count++;
	return count;
}

/* With itself */
static int count_connected(match_t *m)
{
	if (m->mode == MODE_PARENT)
		return count_children(m) + 1;
	if (m->mode == MODE_CHILD)
		return find_peer_in(m, PEER_PARENT) ? count_children(m) + 2 : 1;
	return find_peer_in(m, PEER_P2P) ? 2 : 1;
}

/* It has nobody to follow, or to be with. */
static bool looking(match_t *m)
{
	return (m->mode == MODE_CHILD && !find_peer_in(m, PEER_PARENT)) || (m->mode == MODE_P2P && !find_peer_in(m, PEER_P2P));
}

static bool has_room(match_t *m)
{
	return (m->mode == MODE_PARENT && count_children(m) < m->max_peers - 1) || (m->mode == MODE_P2P && !find_peer_in(m, PEER_P2P));
}

/* In a match, or on its way into one. FIXME: Should we allow TIMEOUT and BYE Event to intervene joining
 * process of Parent-Child too just like P2P Mode? (ie. Crazy Taxi uses P2P Mode) */
static bool can_leave(const match_t *m, const peer_t *peer)
{
	switch (m->mode)
	{
	case MODE_PARENT:
		return peer->state == PEER_CHILD;
	case MODE_CHILD:
		return peer->state == PEER_PARENT;
	default:
		return peer->state == PEER_P2P || peer->state == PEER_OFFER || peer->state == PEER_INCOMING_REQUEST
			|| peer->state == PEER_OUTGOING_REQUEST || peer->state == PEER_CANCELLING;
	}
}

/* --- ports --- */

/* Where it is, or where it would go */
static int port_place(const match_t *m, const SceNetEtherAddr *mac, bool *there)
{
	int low  = 0;
	int high = m->port_count;

	*there = false;
	while (low < high)
	{
		const int middle = (low + high) / 2;
		const int order  = memcmp(m->ports[middle].mac.data, mac->data, ETHER_ADDR_LEN);

		if (order == 0)
		{
			*there = true;
			return middle;
		}
		if (order < 0)
			low = middle + 1;
		else
			high = middle;
	}
	return low;
}

/* NULL if there is no memory. */
static port_t *port_of(match_t *m, const SceNetEtherAddr *mac)
{
	bool there;
	const int at = port_place(m, mac, &there);
	port_t *port;

	if (!there && !grow((void **)&m->ports, m->port_count, &m->port_size, sizeof(*m->ports)))
		return NULL;
	port = &m->ports[at];
	if (!there)
	{
		memmove(port + 1, port, (m->port_count - at) * sizeof(*port));
		m->port_count++;
		port->mac  = *mac;
		port->port = 0;
	}
	return port;
}

/* --- messages --- */

static message_t *top_message(const messages_t *stack)
{
	return stack->used ? (message_t *)(stack->data + stack->top) : NULL;
}

static bool push_message(messages_t *stack, const SceNetEtherAddr *mac, int opcode, int length, const void *data)
{
	const int bytes = ((int)MESSAGE_DATA + length + 3) & ~3;
	const s32 size  = length;
	message_t *msg;

	if (length < 0 || length > 0x7FFFFFF)
		return false;
	if (stack->used + bytes > stack->size && !grow_bytes(&stack->data, &stack->size, (stack->used + bytes) * 2))
		return false;
	msg            = (message_t *)(stack->data + stack->used);
	msg->length    = size;
	msg->before    = stack->used ? stack->top : -1;
	msg->mac       = *mac;
	msg->header[0] = (u8)opcode;
	memcpy(msg->header + 1, &size, sizeof(size));
	if (length > 0)
		memcpy((u8 *)msg + MESSAGE_DATA, data, length);
	stack->top   = stack->used;
	stack->used += bytes;
	return true;
}

static void pop_message(messages_t *stack)
{
	const int before = top_message(stack)->before;

	stack->used = before < 0 ? 0 : stack->top;
	stack->top  = before;
}

/* What it is for is lost with it: so is the peer. */
static void push_or_delete(match_t *m, messages_t *stack, const SceNetEtherAddr *mac, int opcode, int length, const void *data)
{
	if (!push_message(stack, mac, opcode, length, data))
	{
		peer_t *peer = find_peer(m, mac);

		if (peer)
			delete_peer(m, peer);
	}
}

static void queue_event(match_t *m, int event, const SceNetEtherAddr *mac, int length, const void *data)
{
	push_or_delete(m, &m->events, mac, event, length, data);
}

static void queue_send(match_t *m, int opcode, const SceNetEtherAddr *mac, int length, const void *data)
{
	push_or_delete(m, &m->sends, mac, opcode, length, data);
}

/* --- sending --- */

static int send_packet(match_t *m, const SceNetEtherAddr *mac, int port, const void *data, int size)
{
	const int depth = hle_begin_call("sceNetAdhoc", "sceNetAdhocPdpSend");
	const int sent  = sceNetAdhocPdpSend(m->socket, (const char *)mac, (u32)port, (void *)data, size, 0, ADHOC_F_NONBLOCK);

	hle_end_call(depth);
	return sent;
}

static int send_to(match_t *m, const SceNetEtherAddr *mac, const void *data, int size)
{
	const port_t *port = port_of(m, mac);

	return send_packet(m, mac, port ? port->port : 0, data, size);
}

/* To all there are, in the match or not
 * FIXME: Not sure whether this PING supposed to be sent only to AdhocMatching members or to everyone in
 * Adhocctl Group, since we already pinging the AdhocServer to avoid getting kicked out of Adhocctl Group */
static void broadcast(match_t *m, const void *data, int size)
{
	const SceNetAdhocctlPeerInfo *peer;

	for (peer = friends; peer; peer = peer->next)
	{
		bool there;
		int at;

		/* Skipping soon to be removed peer */
		if (peer->last_recv == 0)
			continue;
		at = port_place(m, &peer->mac_addr, &there);
		send_packet(m, &peer->mac_addr, there ? m->ports[at].port : m->port, data, size);
	}
}

static void send_accept(match_t *m, const message_t *msg)
{
	const peer_t *peer = find_peer(m, &msg->mac);
	int siblings       = 0;
	int at             = 9 + msg->length;
	int i;

	if (!peer || (peer->state != PEER_CHILD && peer->state != PEER_P2P))
		return;
	if (!grow_bytes(&out, &out_size, at + m->peer_count * ETHER_ADDR_LEN))
		return;
	memcpy(out + 9, (const u8 *)msg + MESSAGE_DATA, msg->length);
	for (i = m->peer_count - 1; i >= 0 && m->mode == MODE_PARENT; i--)
	{
		if (&m->peers[i] == peer || m->peers[i].state != PEER_CHILD)
			continue;
		memcpy(out + at, m->peers[i].mac.data, ETHER_ADDR_LEN);
		at += ETHER_ADDR_LEN;
		siblings++;
	}
	memcpy(out, msg->header, HEADER);
	memcpy(out + 5, &siblings, 4);
	send_to(m, &msg->mac, out, at);
	queue_event(m, EVENT_ESTABLISHED, &msg->mac, 0, NULL);
}

static void send_join(match_t *m, const message_t *msg)
{
	const peer_t *peer = find_peer(m, &msg->mac);

	if (peer && peer->state == PEER_OUTGOING_REQUEST)
		send_to(m, &msg->mac, msg->header, HEADER + msg->length);
}

static void send_cancel(match_t *m, const SceNetEtherAddr *mac, const u8 *packet, int size)
{
	peer_t *peer;

	send_to(m, mac, packet, size);
	peer = find_peer(m, mac);
	if (!peer)
		return;
	/* Instead of removing peer immediately, We should give a little time before removing the peer and let
	 * it timed out? so it can send the BYE packet when stopping AdhocMatching after Canceling it */
	if (m->mode == MODE_CHILD)
		m->peer_count = 0;
	else
		peer->last_ping = coretiming_us();
}

static void send_bulk(match_t *m, peer_t *peer, u32 addr, int length)
{
	const SceNetEtherAddr mac = peer->mac;
	const s32 size            = length;

	if (!grow_bytes(&out, &out_size, HEADER + length))
		return;
	out[0] = PACKET_BULK;
	memcpy(out + 1, &size, sizeof(size));
	MemcpyFromGuestUnchecked(out + HEADER, addr, length);
	send_to(m, &mac, out, HEADER + length);
	peer->sending = 0;
	queue_event(m, EVENT_DATA_ACK, &mac, 0, NULL);
}

/* The other children hear of a new one. */
static void send_birth(match_t *m, const SceNetEtherAddr *mac)
{
	const peer_t *newborn = find_peer(m, mac);
	u8 packet[1 + ETHER_ADDR_LEN];
	int i;

	if (!newborn)
		return;
	packet[0] = PACKET_BIRTH;
	memcpy(packet + 1, mac, ETHER_ADDR_LEN);
	for (i = m->peer_count - 1; i >= 0; i--)
	{
		const peer_t *peer = &m->peers[i];

		if (peer == newborn || peer->state != PEER_CHILD)
			continue;
		if (send_to(m, &peer->mac, packet, sizeof(packet)) >= 0)
			INFO_LOG(LOG_sceNet, "InputLoop: Sending BIRTH [" MAC_FORMAT "] to " MAC_FORMAT, MAC_ARGS(mac), MAC_ARGS(&peer->mac));
		else
			WARN_LOG(LOG_sceNet, "InputLoop: Failed to Send BIRTH [" MAC_FORMAT "] to " MAC_FORMAT, MAC_ARGS(mac), MAC_ARGS(&peer->mac));
	}
}

/* And of one that is gone, which hears that it is. */
static void send_death(match_t *m, const SceNetEtherAddr *mac)
{
	peer_t *dead = find_peer(m, mac);
	u8 packet[1 + ETHER_ADDR_LEN];
	int i;

	if (!dead)
		return;
	memcpy(packet + 1, mac, ETHER_ADDR_LEN);
	for (i = m->peer_count - 1; i >= 0; i--)
	{
		const peer_t *peer = &m->peers[i];

		packet[0] = peer == dead ? PACKET_BYE : PACKET_DEATH;
		if (peer == dead)
			send_to(m, &peer->mac, packet, 1);
		else if (peer->state == PEER_CHILD)
			send_to(m, &peer->mac, packet, sizeof(packet));
	}
	delete_peer(m, dead);
}

/* FIXME: Official prx seems to be sending DEATH instead of BYE packet during MatchingStop? But DEATH
 * packet doesn't works with DBZ Team Tag */
static void send_bye(match_t *m)
{
	static const u8 packet = PACKET_BYE;
	int i;

	for (i = m->peer_count - 1; i >= 0; i--)
	{
		const peer_t *peer = &m->peers[i];

		if (peer->state == PEER_PARENT || peer->state == PEER_CHILD || peer->state == PEER_P2P || peer->state == PEER_CANCELLING)
			send_to(m, &peer->mac, &packet, 1);
	}
}

static void send_queued(match_t *m)
{
	const message_t *msg;

	/* Nothing is queued by any of these. */
	while ((msg = top_message(&m->sends)) != NULL)
	{
		switch (msg->header[0])
		{
		case PACKET_ACCEPT:
			send_accept(m, msg);
			break;
		case PACKET_JOIN:
			send_join(m, msg);
			break;
		case PACKET_CANCEL:
			send_cancel(m, &msg->mac, msg->header, HEADER + msg->length);
			break;
		case PACKET_BIRTH:
			send_birth(m, &msg->mac);
			break;
		case PACKET_DEATH:
			send_death(m, &msg->mac);
			break;
		}
		pop_message(&m->sends);
	}
}

/* --- receiving --- */

/* The data of a packet with the length in front, or -1. More of the header can follow the length. */
static int packet_data(const match_t *m, int size, int header, const u8 **data)
{
	s32 length;

	if (size < header)
		return -1;
	memcpy(&length, m->rx + 1, sizeof(length));
	if (length < 0 || length > size - header)
		return -1;
	*data = m->rx + header;
	return length;
}

static void on_hello(match_t *m, const SceNetEtherAddr *from, int size)
{
	const u8 *data = NULL;
	const int length = packet_data(m, size, HEADER, &data);
	const peer_t *peer;

	if (!looking(m) || length < 0)
		return;
	peer = find_peer(m, from);
	if (!peer)
		peer = add_peer(m, from, PEER_OFFER);
	/* FIXME: HELLO event should not be triggered in the middle of joining? This will cause Bleach 7 to
	 * Cancel the join request */
	if (peer && peer->state != PEER_OUTGOING_REQUEST && peer->state != PEER_INCOMING_REQUEST)
		queue_event(m, EVENT_HELLO, from, length, data);
}

static void on_join(match_t *m, const SceNetEtherAddr *from, int size)
{
	static const u8 no[HEADER] = { PACKET_CANCEL };
	const u8 *data = NULL;
	const int length = packet_data(m, size, HEADER, &data);

	if (m->mode == MODE_CHILD)
		return;
	if (has_room(m) && length >= 0)
	{
		peer_t *peer = find_peer(m, from);

		/* The only way a parent can know of a child is by a join request, so this one was here before. */
		if (peer && peer->last_ping != 0 && m->mode == MODE_PARENT)
		{
			WARN_LOG(LOG_sceNet, "Join Event(2) Ignored");
			return;
		}
		if (!peer)
			peer = add_peer(m, from, PEER_INCOMING_REQUEST);
		if (peer)
		{
			peer->state     = PEER_INCOMING_REQUEST;
			peer->last_ping = coretiming_us();
			queue_event(m, EVENT_REQUEST, from, length, data);
			return;
		}
	}
	WARN_LOG(LOG_sceNet, "Join Event(2) Rejected");
	send_cancel(m, from, no, sizeof(no));
}

static void on_accept(match_t *m, const SceNetEtherAddr *from, int size)
{
	const u8 *data = NULL;
	const int length = packet_data(m, size, 9, &data);
	s32 siblings;
	peer_t *peer;
	int kept = 0;
	int i;

	if (!looking(m) || length < 0)
		return;
	memcpy(&siblings, m->rx + 5, sizeof(siblings));
	if (siblings < 0 || siblings > (size - 9 - length) / ETHER_ADDR_LEN)
		return;
	/* The answer to our request, and to no other */
	peer = find_peer_in(m, PEER_OUTGOING_REQUEST);
	if (!peer || peer != find_peer(m, from))
		return;
	peer->state = m->mode == MODE_CHILD ? PEER_PARENT : PEER_P2P;

	/* The rest of them are of no use now. */
	for (i = 0; i < m->peer_count; i++)
	{
		const int state = m->peers[i].state;

		if (state == PEER_CHILD || state == PEER_P2P || state == PEER_PARENT || state == PEER_SELF)
			m->peers[kept++] = m->peers[i];
	}
	INFO_LOG(LOG_sceNet, "Removing Unneeded Peers (%i/%i)", m->peer_count - kept, m->peer_count);
	m->peer_count = kept;

	if (m->mode == MODE_CHILD)
	{
		/* In the order that the parent has them in */
		for (i = siblings - 1; i >= 0; i--)
		{
			SceNetEtherAddr mac;

			memcpy(mac.data, data + length + i * ETHER_ADDR_LEN, ETHER_ADDR_LEN);
			set_peer(m, &mac, PEER_CHILD);
			INFO_LOG(LOG_sceNet, "Accepting Sibling Peer " MAC_FORMAT, MAC_ARGS(&mac));
		}
		set_peer(m, &m->mac, PEER_SELF);
	}
	/* The latest is told first. */
	queue_event(m, EVENT_ESTABLISHED, from, 0, NULL);
	queue_event(m, EVENT_ACCEPT, from, length, data);
}

static void on_cancel(match_t *m, const SceNetEtherAddr *from, int size)
{
	const u8 *data = NULL;
	const int length = packet_data(m, size, HEADER, &data);
	peer_t *peer     = find_peer(m, from);
	int event;

	if (!peer || length < 0)
		return;
	if (m->mode != MODE_PARENT && peer == find_peer_in(m, PEER_OUTGOING_REQUEST))
		event = EVENT_DENY;
	else if (m->mode == MODE_CHILD)
	{
		int i;

		if (peer != find_peer_in(m, PEER_PARENT))
			return;
		/* Out of the room: so are all, for it */
		for (i = m->peer_count - 1; i >= 0; i--)
			if (m->peers[i].state == PEER_CHILD || m->peers[i].state == PEER_PARENT)
			{
				const SceNetEtherAddr mac = m->peers[i].mac;

				queue_event(m, EVENT_LEAVE, &mac, length, data);
			}
		m->peer_count = 0;
		return;
	}
	else if (peer->state == PEER_INCOMING_REQUEST)
		event = EVENT_CANCEL;
	else if (m->mode == MODE_PARENT ? peer->state == PEER_CHILD : peer == find_peer_in(m, PEER_P2P))
		event = EVENT_LEAVE;
	else
		return;
	/* Instead of removing the peer immediately, we should let it timedout, otherwise inviter in Crazy Taxi
	 * will wait forever without getting timedout, since the check for that need the peer data to exist. */
	peer->last_ping = 0;
	queue_event(m, event, from, length, data);
}

static void on_bulk(match_t *m, const SceNetEtherAddr *from, int size)
{
	const u8 *data = NULL;
	const int length   = packet_data(m, size, HEADER, &data);
	const peer_t *peer = find_peer(m, from);

	if (!peer || length <= 0)
		return;
	if (m->mode == MODE_P2P ? peer->state == PEER_P2P : (peer->state == PEER_CHILD || (m->mode == MODE_CHILD && peer->state == PEER_PARENT)))
		queue_event(m, EVENT_DATA, from, length, data);
}

/* What the parent says of a sibling */
static void on_sibling(match_t *m, const SceNetEtherAddr *from, int size)
{
	const peer_t *parent = find_peer_in(m, PEER_PARENT);
	SceNetEtherAddr mac;
	peer_t *peer;

	if (m->mode != MODE_CHILD || !parent || parent != find_peer(m, from) || size < 1 + ETHER_ADDR_LEN)
		return;
	memcpy(mac.data, m->rx + 1, ETHER_ADDR_LEN);
	if (m->rx[0] == PACKET_BIRTH)
	{
		/* Two that join together are in each other's list of siblings already */
		set_peer(m, &mac, PEER_CHILD);
		return;
	}
	peer = find_peer(m, &mac);
	if (!peer || peer->state != PEER_CHILD)
		return;
	delete_peer(m, peer);
	queue_event(m, EVENT_LEAVE, &mac, 0, NULL);
}

static void on_bye(match_t *m, const SceNetEtherAddr *from)
{
	peer_t *peer = find_peer(m, from);

	if (!peer)
		return;
	if (m->mode == MODE_CHILD && peer->state == PEER_CHILD)
		delete_peer(m, peer);
	else if (can_leave(m, peer))
	{
		if (m->mode == MODE_CHILD)
			m->peer_count = 0;
		else
			delete_peer(m, peer);
		queue_event(m, EVENT_BYE, from, 0, NULL);
	}
}

/* Shows a warning if other player is having their port being re-mapped, thus that other player may have
 * issue with the communication.
 * Note: That other player may need to switch side between host and join, or reboot their router to solve
 * this issue. */
static void unknown_port(const match_t *m, const SceNetAdhocctlPeerInfo *peer, const SceNetEtherAddr *from, int port)
{
	char text[64];

	WARN_LOG(LOG_sceNet, "InputLoop[%d]: Unknown Source Port from [%.8s][" MAC_FORMAT ":%d -> %d]", m->id,
		peer ? (const char *)peer->nickname.data : "", MAC_ARGS(from), port, m->port);
	snprintf(text, sizeof(text), " [%.8s]:%d -> %d (%d)", peer ? (const char *)peer->nickname.data : "", port, m->port, portOffset);
	osd_message_translated("AM: Data from Unknown Port", text);
}

/* False if there is nothing more. */
static bool receive(match_t *m)
{
	SceNetEtherAddr from;
	SceNetAdhocctlPeerInfo *sender;
	port_t *port;
	u32 from_port = 0;
	int size      = m->rx_size;

	/* FIXME: When using JPCSP + prx files, the "SceNetAdhocMatchingInput" thread is using blocking PdpRecv
	 * with infinite(0) timeout, which can be stopped/aborted using SetSocketAlert, while
	 * "SceNetAdhocMatchingEvent" thread is using non-blocking for sending */
	if (sceNetAdhocPdpRecv(m->socket, &from, &from_port, m->rx, &size, 0, ADHOC_F_NONBLOCK) != 0 || size <= 0)
		return false;

	sender = findFriend(&from);
	if (sender)
	{
		const u64 recently = coretiming_us() - defaultLastRecvDelta;

		if (sender->last_recv != 0 && sender->last_recv < recently)
			sender->last_recv = recently;
	}
	else
		WARN_LOG(LOG_sceNet, "InputLoop[%d]: Unknown Peer[" MAC_FORMAT ":%u] (Length=%i)", m->id, MAC_ARGS(&from), from_port, size);

	/* Keep tracks of re-mapped peer's ports for further communication.
	 * Note: This will only works if this player were able to receives data on normal port from other
	 * players (ie. this player's port wasn't remapped) */
	port = port_of(m, &from);
	if (port)
	{
		if (m->port != from_port && port->port != from_port)
			unknown_port(m, sender, &from, (int)from_port);
		port->port = (u16)from_port;
	}

	switch (m->rx[0])
	{
	case PACKET_PING:
	{
		peer_t *peer = find_peer(m, &from);

		if (peer)
			peer->last_ping = coretiming_us();
		break;
	}
	case PACKET_HELLO:
		on_hello(m, &from, size);
		break;
	case PACKET_JOIN:
		on_join(m, &from, size);
		break;
	case PACKET_ACCEPT:
		on_accept(m, &from, size);
		break;
	case PACKET_CANCEL:
		on_cancel(m, &from, size);
		break;
	case PACKET_BULK:
		on_bulk(m, &from, size);
		break;
	case PACKET_BIRTH:
	case PACKET_DEATH:
		on_sibling(m, &from, size);
		break;
	case PACKET_BYE:
		on_bye(m, &from);
		break;
	}
	return true;
}

static void check_timeouts(match_t *m)
{
	const u64 now = coretiming_us();
	int i;

	for (i = m->peer_count - 1; i >= 0; i--)
	{
		const peer_t *peer = &m->peers[i];
		SceNetEtherAddr mac;

		if (peer->state == PEER_SELF || (s64)(now - peer->last_ping) <= (s64)m->timeout || !can_leave(m, peer))
			continue;
		mac = peer->mac;
		INFO_LOG(LOG_sceNet, "TimedOut Member Peer " MAC_FORMAT, MAC_ARGS(&mac));
		queue_event(m, EVENT_TIMEOUT, &mac, 0, NULL);
		queue_send(m, m->mode == MODE_PARENT ? PACKET_DEATH : PACKET_CANCEL, &mac, 0, NULL);
	}
}

/* --- the loops --- */

/* Matching callback is void function: typedef void(*SceNetAdhocMatchingHandler)(int id, int event,
 * SceNetEtherAddr * peer, int optlen, void * opt);
 * Important! The MIPS call need to be fully executed before the next MIPS call invoked, as the game (ie.
 * DBZ Tag Team) may need to prepare something for the next callback event to use */
static void queue_calls(match_t *m)
{
	const message_t *msg;

	while ((msg = top_message(&m->events)) != NULL)
	{
		/* Freed after the call. FIXME: Are these buffers supposed to be taken/pre-allocated from the memory
		 * pool during sceNetAdhocMatchingInit? */
		u32 size       = msg->length + 8;
		const u32 addr = block_alloc(&userMemory, &size, false, NULL);
		u8 *to         = GetPointerWriteRangeOrException(addr, size);
		call_t *call;

		if (!grow((void **)&calls, call_count, &call_size, sizeof(*calls)))
		{
			if (to)
				block_free(&userMemory, addr);
			break;
		}
		call = &calls[call_count++];
		memset(call, 0, sizeof(*call));
		call->data[0] = m->id;
		call->data[1] = EVENT_ERROR; /* not sure where to put the error code for EVENT_ERROR tho */
		call->data[5] = m->handler;
		if (to)
		{
			memcpy(to, msg->mac.data, ETHER_ADDR_LEN);
			memcpy(to + 8, (const u8 *)msg + MESSAGE_DATA, msg->length);
			call->data[1] = msg->header[0];
			call->data[2] = addr;
			call->data[3] = msg->length;
			call->data[4] = addr + 8;
		}
		INFO_LOG(LOG_sceNet, "EventLoop[%d]: Matching Event [%d][" MAC_FORMAT "] OptSize=%d", m->id, msg->header[0], MAC_ARGS(&msg->mac), msg->length);
		pop_message(&m->events);
	}
}

static void run_input(match_t *m)
{
	do
	{
		const u64 now = coretiming_us();

		/* So everyone know we have a room here */
		if (m->hello_us > 0 && has_room(m) && (s64)(now - m->last_hello) >= (s64)m->hello_us)
		{
			broadcast(m, m->hello, HEADER + m->hello_length);
			m->last_hello = now;
		}
		/* FIXME: Should we checks for Timeout too when the game doesn't set the keep alive interval? */
		if (m->keepalive_us == 0)
			check_timeouts(m);
		else if ((s64)(now - m->last_ping) >= (s64)m->keepalive_us)
		{
			static const u8 ping = PACKET_PING;

			check_timeouts(m);
			broadcast(m, &ping, 1);
			m->last_ping = now;
		}
		send_queued(m);
	} while (receive(m));
}

static void tick(u64 userdata, int cycles_late)
{
	match_t *m = find_match((int)userdata);

	if (!m || (!m->input_running && !m->event_running))
		return;
	if (m->input_running)
		run_input(m);
	if (m->event_running)
		queue_calls(m);
	coretiming_schedule(US_TO_CYCLES(TICK_US) - cycles_late, tick_event, userdata);
}

/* All of them, or those of one match */
static void delete_calls(int id)
{
	int kept = 0;
	int i;

	for (i = 0; i < call_count; i++)
	{
		if (id >= 0 && calls[i].data[0] != (u32)id)
			calls[kept++] = calls[i];
		else if (IsValidAddress(calls[i].data[2]))
			block_free(&userMemory, calls[i].data[2]);
	}
	call_count = kept;
}

/* --- matches --- */

static void free_match(match_t *m)
{
	free(m->peers);
	free(m->ports);
	free(m->rx);
	free(m->hello);
	free(m->events.data);
	free(m->sends.data);
	free(m);
}

/* False if there is no memory. */
static bool set_hello(match_t *m, int length, u32 addr)
{
	const s32 size = length;

	if (length > 0x7FFFFFF || !grow_bytes(&m->hello, &m->hello_size, HEADER + length))
		return false;
	m->hello[0] = PACKET_HELLO;
	memcpy(m->hello + 1, &size, sizeof(size));
	if (!IsValidRange(addr, length))
		memset(m->hello + HEADER, 0, length);
	else if (length > 0)
		MemcpyFromGuestUnchecked(m->hello + HEADER, addr, length);
	m->hello_length = length;
	m->hello_addr   = addr;
	return true;
}

static void stop(int id)
{
	match_t *m = find_match(id);
	SceUID *thread;

	if (!m)
		return;
	/* This will cause using PdpRecv on this socket to return ERROR_NET_ADHOC_SOCKET_ALERTED (Based on Ys vs.
	 * Sora no Kiseki when tested with JPCSP + prx files). Is this used to abort inprogress socket activity? */
	NetAdhoc_SetSocketAlert(m->socket, ADHOC_F_ALERTRECV);

	coretiming_unschedule(tick_event, (u64)id);
	if (m->input_running)
	{
		m->input_running = false;
		send_queued(m);
		send_bye(m);
		m->peer_count = 0;
	}
	if (m->event_running)
	{
		m->event_running = false;
		queue_calls(m);
	}

	/* kernelObjects may already been cleared early during a Shutdown, thus trying to access it may generates
	 * Warning/Error in the log */
	thread = m->thread < thread_count ? &threads[m->thread] : NULL;
	if (thread && *thread > 0 && !string_is_equal(__KernelGetThreadName(*thread), "ERROR"))
	{
		__KernelStopThread(*thread, SCE_KERNEL_ERROR_THREAD_TERMINATED, "AdhocMatching stopped");
		__KernelDeleteThread(*thread, SCE_KERNEL_ERROR_THREAD_TERMINATED, "AdhocMatching deleted");
	}
	if (thread)
		*thread = 0;

	NetAdhocPdp_Delete(m->socket, 0);
	m->peer_count = 0;
	m->running    = 0;
	started--;
}

static void delete_match(int id)
{
	match_t *m = find_match(id);
	match_t **link;

	if (!m)
		return;
	if (m->running)
		stop(id);
	for (link = &matches; *link != m; link = &(*link)->next)
		;
	*link = m->next;
	free_match(m);
	/* Making sure there are no leftover matching events from this session which could cause a crash on the
	 * next session */
	delete_calls(id);
}

static int start(int id, int priority, int stack, int length, u32 addr)
{
	match_t *m = find_match(id);
	SceUID *thread;
	int depth;

	if (!config_wlan_enabled())
		return hleLogError(LOG_sceNet, -1, "WLAN off");
	/* Faking success to prevent GTA:VCS from stuck unable to choose host/join menu, here and with the data */
	if (!m)
	{
		hleEatMicro(START_DELAY_US);
		return hleLogDebug(LOG_sceNet, 0);
	}
	if (length > 0 && IsValidAddress(addr))
		set_hello(m, length, addr);

	depth     = hle_begin_call("sceNetAdhoc", "sceNetAdhocPdpCreate");
	m->socket = sceNetAdhocPdpCreate((const char *)&m->mac, m->port, m->rx_size, 0);
	hle_end_call(depth);
	if (m->socket < 1)
	{
		hleEatMicro(START_DELAY_US);
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_PORT_IN_USE, "adhoc matching port in use");
	}

	/* The thread runs the handler. */
	if (!matchingThreadHackAddr || !string_is_equal(block_tag(&kernelMemory, matchingThreadHackAddr), LOOP_TAG))
	{
		u32 size = sizeof(matchingThreadCode);

		matchingThreadHackAddr = block_alloc(&kernelMemory, &size, false, LOOP_TAG);
		if (matchingThreadHackAddr)
			MemcpyToGuest(matchingThreadHackAddr, matchingThreadCode, sizeof(matchingThreadCode));
	}
	thread = m->thread < thread_count ? &threads[m->thread] : NULL;
	if (thread)
	{
		char name[32];

		snprintf(name, sizeof(name), "MatchingThr%d", id);
		*thread = __KernelCreateThread(name, __KernelGetCurThreadModuleId(), matchingThreadHackAddr, priority, stack, 0, 0, true, NULL, NULL);
		if (*thread > 0)
		{
			depth = hle_begin_call("ThreadManForUser", "sceKernelStartThread");
			sceKernelStartThread(*thread, 0, 0);
			hle_end_call(depth);
		}
	}

	if (!m->event_running && !m->input_running)
	{
		m->last_ping  = 0;
		m->last_hello = 0;
		coretiming_schedule(0, tick_event, (u64)id);
	}
	m->event_running = true;
	m->input_running = true;
	m->running       = 1;
	started++;
	hleEatMicro(START_DELAY_US);
	return hleLogDebug(LOG_sceNet, 0);
}

/* --- system calls --- */

static int sceNetAdhocMatchingInit(u32 memsize)
{
	WARN_LOG_ONCE(sceNetAdhocMatchingInit, LOG_sceNet, "sceNetAdhocMatchingInit(%d)", memsize);
	if (inited)
		return hleLogDebug(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_ALREADY_INITIALIZED, "already initialized");
	fakePoolSize = memsize;
	delete_calls(-1);
	inited = true;
	return hleLogDebug(LOG_sceNet, 0);
}

static int sceNetAdhocMatchingTerm(void)
{
	/* There are games that don't delete them before. */
	matching_term();
	inited = false;
	return hleLogDebug(LOG_sceNet, 0);
}

/* The number of the match */
static int sceNetAdhocMatchingCreate(int mode, int maxnum, int port, int rxbuflen, int hello_int, int keepalive_int, int init_count, int rexmt_int, u32 callback)
{
	match_t *m;
	int id = 1;

	WARN_LOG(LOG_sceNet, "sceNetAdhocMatchingCreate(mode=%i, maxnum=%i, port=%i, rxbuflen=%i, hello=%i, keepalive=%i, initcount=%i, rexmt=%i, callbackAddr=%08x)",
		mode, maxnum, port, rxbuflen, hello_int, keepalive_int, init_count, rexmt_int, callback);
	if (!config_wlan_enabled())
		return hleLogError(LOG_sceNet, -1, "WLAN off");
	if (!inited)
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_NOT_INITIALIZED, "adhoc matching not initialized");
	if (maxnum <= 1 || maxnum > 16)
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_INVALID_MAXNUM, "adhoc matching invalid maxnum");
	if (rxbuflen < 1)
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_RXBUF_TOO_SHORT, "adhoc matching rxbuf too short");
	if (mode < 1 || mode > 3)
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_INVALID_ARG, "adhoc matching invalid arg");
	for (m = matches; m; m = m->next)
		if (m->port == port)
			return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_PORT_IN_USE, "adhoc matching port in use");

	/* The first that is free */
	while (find_match(id))
		id++;
	m = (match_t *)calloc(1, sizeof(*m));
	if (m)
		m->rx = (u8 *)calloc(1, rxbuflen);
	if (!m || !m->rx || !set_hello(m, 0, 0) || !grow((void **)&threads, thread_count, &thread_size, sizeof(*threads)))
	{
		if (m)
			free_match(m);
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_NO_SPACE, "adhoc matching no space");
	}
	m->id              = id;
	m->mode            = mode;
	m->max_peers       = maxnum;
	m->port            = (u16)port;
	m->rx_size         = rxbuflen;
	m->resend_count    = init_count;
	m->resend_us       = rexmt_int; /* used as ack timeout on lost packet (ie. not receiving anything after sending)? */
	m->hello_us        = hello_int; /* client might set this to 0 */
	m->keepalive_us    = keepalive_int < 1 ? PSP_ADHOCCTL_PING_TIMEOUT : keepalive_int; /* and this */
	m->keepalive_count = init_count; /* used to multiply keepalive_int as timeout */
	m->timeout         = ((u64)keepalive_int + (u64)rexmt_int) * (u64)init_count + MORE_TIMEOUT_US;
	m->handler         = callback;
	getLocalMac(&m->mac);
	m->thread               = thread_count;
	threads[thread_count++] = 0;
	m->next                 = matches;
	matches                 = m;
	return hleLogDebug(LOG_sceNet, id, "success");
}

static int sceNetAdhocMatchingStart(int id, int event_priority, int event_stack, int input_priority, int input_stack, int length, u32 addr)
{
	(void)input_priority;
	(void)input_stack;
	return start(id, event_priority, event_stack, length, addr);
}

/* With the memory partitions of the stacks */
static int sceNetAdhocMatchingStart2(int id, int event_priority, int event_partition, int event_stack, int input_priority, int input_partition, int input_stack, int length, u32 addr)
{
	(void)event_partition;
	(void)input_priority;
	(void)input_partition;
	(void)input_stack;
	return start(id, event_priority, event_stack, length, addr);
}

static int sceNetAdhocMatchingStop(int id)
{
	stop(id);
	return hleLogDebug(LOG_sceNet, 0);
}

/* WLAN might be disabled in the middle of successfull multiplayer, but we still need to cleanup right? */
static int sceNetAdhocMatchingDelete(int id)
{
	delete_match(id);
	return hleLogDebug(LOG_sceNet, 0);
}

/* 0, or the error for a call that needs a match that runs, and a peer if mac isn't NULL */
static u32 find_running(int id, match_t **m)
{
	*m = NULL;
	if (!inited)
		return SCE_NET_ADHOC_MATCHING_ERROR_NOT_INITIALIZED;
	*m = find_match(id);
	if (!*m)
		return SCE_NET_ADHOC_MATCHING_ERROR_INVALID_ID;
	return (*m)->running ? 0 : SCE_NET_ADHOC_MATCHING_ERROR_NOT_RUNNING;
}

static int sceNetAdhocMatchingSelectTarget(int id, const char *mac, int length, u32 addr)
{
	const SceNetEtherAddr *target = (const SceNetEtherAddr *)mac;
	const void *data;
	match_t *m;
	peer_t *peer;
	u32 error;

	if (!config_wlan_enabled())
		return hleLogError(LOG_sceNet, -1, "WLAN off");
	error = find_running(id, &m);
	if (inited && !mac)
		error = SCE_NET_ADHOC_MATCHING_ERROR_INVALID_ARG;
	if (error)
		return hleLogError(LOG_sceNet, error, "no match or no target");
	peer = find_peer(m, target);
	if (!peer)
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_UNKNOWN_TARGET, "adhocmatching unknown target");
	if (length != 0 && (length < 0 || addr == 0 || !IsValidRange(addr, length)))
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_INVALID_OPTLEN, "adhocmatching invalid optlen");
	data = length > 0 ? GetPointerUnchecked(addr) : NULL;

	if (m->mode == MODE_PARENT)
	{
		if (peer->state == PEER_CHILD)
			return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_ALREADY_ESTABLISHED, "adhocmatching already established");
		if (count_children(m) == m->max_peers - 1)
			return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_EXCEED_MAXNUM, "adhocmatching exceed maxnum");
	}
	else
	{
		if (!looking(m))
			return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_ALREADY_ESTABLISHED, "adhocmatching already established");
		if (find_peer_in(m, PEER_OUTGOING_REQUEST))
			return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_REQUEST_IN_PROGRESS, "adhocmatching request in progress");
		if (peer->state == PEER_OFFER)
		{
			const SceNetEtherAddr to = peer->mac;

			peer->state = PEER_OUTGOING_REQUEST;
			queue_send(m, PACKET_JOIN, &to, length, data);
			return hleLogDebug(LOG_sceNet, 0);
		}
	}
	if (m->mode != MODE_CHILD && peer->state == PEER_INCOMING_REQUEST)
	{
		const SceNetEtherAddr to = peer->mac;

		peer->state = m->mode == MODE_PARENT ? PEER_CHILD : PEER_P2P;
		/* The latest goes first. */
		if (m->mode == MODE_PARENT)
			queue_send(m, PACKET_BIRTH, &to, 0, NULL);
		queue_send(m, PACKET_ACCEPT, &to, length, data);
		return hleLogDebug(LOG_sceNet, 0);
	}
	/* How did this happen?! It shouldn't! */
	return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_TARGET_NOT_READY, "adhocmatching target not ready");
}

static int sceNetAdhocMatchingCancelTargetWithOpt(int id, const char *mac, int length, u32 addr)
{
	match_t *m;
	peer_t *peer;
	u32 error;

	if (!config_wlan_enabled())
		return hleLogError(LOG_sceNet, -1, "WLAN off");
	error = find_running(id, &m);
	if (inited && (!mac || (length != 0 && (length < 0 || !IsValidAddress(addr) || !IsValidRange(addr, length)))))
		error = SCE_NET_ADHOC_MATCHING_ERROR_INVALID_ARG;
	if (error)
		return hleLogError(LOG_sceNet, error, "no match or no target");

	peer = find_peer(m, (const SceNetEtherAddr *)mac);
	if (peer && (peer->state == PEER_INCOMING_REQUEST ? m->mode != MODE_CHILD :
		m->mode == MODE_CHILD ? (peer->state == PEER_PARENT || peer->state == PEER_OUTGOING_REQUEST) :
		peer->state == (m->mode == MODE_PARENT ? PEER_CHILD : PEER_P2P)))
	{
		const SceNetEtherAddr to = peer->mac;
		const bool child         = m->mode == MODE_PARENT && peer->state == PEER_CHILD;

		/* It can't be deleted here, it is still needed: it is to time out. */
		peer->state     = PEER_CANCELLING;
		peer->last_ping = 0;
		if (child)
			queue_send(m, PACKET_DEATH, &to, 0, NULL);
		queue_send(m, PACKET_CANCEL, &to, length, length > 0 ? GetPointerUnchecked(addr) : NULL);
		hleEatCycles(adhocDefaultDelay);
	}
	/* Faking success to prevent the game (ie. Soul Calibur) to repeatedly calling this function when the
	 * other player is disconnected */
	return hleLogDebug(LOG_sceNet, 0);
}

static int sceNetAdhocMatchingCancelTarget(int id, const char *mac)
{
	return sceNetAdhocMatchingCancelTargetWithOpt(id, mac, 0, 0);
}

static int sceNetAdhocMatchingGetHelloOpt(int id, u32 length_addr, u32 addr)
{
	const match_t *m = find_match(id);

	if (!config_wlan_enabled())
		return hleLogError(LOG_sceNet, -1, "WLAN off");
	if (!IsValid4AlignedRange(length_addr, 4))
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_INVALID_ARG);
	if (m)
	{
		WriteUnchecked_U32(m->hello_length, length_addr);
		if (m->hello_length > 0 && IsValidAddress(addr))
			MemcpyToGuest(addr, m->hello + HEADER, m->hello_length);
	}
	return hleLogDebug(LOG_sceNet, 0);
}

static int sceNetAdhocMatchingSetHelloOpt(int id, int length, u32 addr)
{
	match_t *m;
	u32 error;

	if (!config_wlan_enabled())
		return hleLogError(LOG_sceNet, -1, "WLAN off");
	error = find_running(id, &m);
	if (m && m->mode == MODE_CHILD)
		error = SCE_NET_ADHOC_MATCHING_ERROR_INVALID_MODE;
	else if (!error && length != 0 && addr == 0)
		error = SCE_NET_ADHOC_MATCHING_ERROR_INVALID_OPTLEN;
	if (error)
		return hleLogError(LOG_sceNet, error, "no match or no data");
	if (!set_hello(m, length > 0 ? length : 0, length > 0 ? addr : 0))
	{
		set_hello(m, 0, 0);
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_NO_SPACE, "no memory");
	}
	return hleLogDebug(LOG_sceNet, 0);
}

/* It counts as heard of as long as the ad hoc server has it. */
static void keep_peer(peer_t *peer)
{
	const SceNetAdhocctlPeerInfo *known = findFriend(&peer->mac);
	const u64 recently = coretiming_us() - defaultLastRecvDelta;

	if (peer->last_ping == 0 || !known || known->last_recv == 0)
		peer->last_ping = 0;
	else if (peer->last_ping < recently)
		peer->last_ping = recently;
}

static int sceNetAdhocMatchingGetMembers(int id, u32 size_addr, u32 buf)
{
	SceNetEtherAddr macs[16];
	match_t *m;
	u32 error;
	int size, room, i;
	int filled = 0;

	if (!config_wlan_enabled())
		return hleLogError(LOG_sceNet, -1, "WLAN off");
	error = find_running(id, &m);
	if (inited && !IsValid4AlignedRange(size_addr, 4))
		error = SCE_NET_ADHOC_MATCHING_ERROR_INVALID_ARG;
	if (error)
		return hleLogError(LOG_sceNet, error, "no match or no size");

	/* All there are, or as many as the game has room for */
	room = count_connected(m);
	size = room * (int)sizeof(member_info_t);
	if (buf != 0)
	{
		const int given = (int)ReadUnchecked_U32(size_addr);

		if (given < size)
			size = given < 0 ? 0 : given;
		MemsetGuest(buf, 0, size);
		if (room > size / (int)sizeof(member_info_t))
			room = size / (int)sizeof(member_info_t);
		if (room > (int)ARRAY_SIZE(macs))
			room = ARRAY_SIZE(macs);

		/* Itself first, unless it follows another. That is then the first, or its only one. */
		if (room > 0 && (m->mode != MODE_CHILD || !find_peer_in(m, PEER_PARENT)))
			macs[filled++] = m->mac;
		if (room > 1)
		{
			peer_t *peer = find_peer_in(m, m->mode == MODE_P2P ? PEER_P2P : PEER_PARENT);

			if (peer && filled < room)
			{
				keep_peer(peer);
				macs[filled++] = peer->mac;
			}
			/* The last to join is last. */
			for (i = 0; i < m->peer_count && m->mode != MODE_P2P; i++)
			{
				peer = &m->peers[i];
				keep_peer(peer);
				if (filled < room && (peer->state == PEER_CHILD || (m->mode == MODE_CHILD && peer->state == PEER_SELF)))
					macs[filled++] = peer->mac;
			}
		}
		size = filled * (int)sizeof(member_info_t);
		if (!IsValidRange(buf, size))
			size = 0;
		for (i = 0; i < size / (int)sizeof(member_info_t); i++)
		{
			member_info_t info;

			memset(&info, 0, sizeof(info));
			info.next = i + 1 < filled ? buf + (i + 1) * (u32)sizeof(info) : 0;
			info.mac  = macs[i];
			MemcpyToGuestUnchecked(buf + i * (u32)sizeof(info), &info, sizeof(info));
		}
	}
	WriteUnchecked_U32(size, size_addr);
	/* seems to have different thread running within the delay duration */
	return hleDelayResult(hleLogDebug(LOG_sceNet, 0), "delay 100 ~ 1000us", 100);
}

/* Gran Turismo may replace the 1st bit of the 1st byte of MAC address's OUI with 0 (unicast bit), or replace
 * the whole 6-bytes of MAC address with all 00 (invalid mac) for unknown reason */
static int sceNetAdhocMatchingSendData(int id, const char *mac, int length, u32 addr)
{
	match_t *m;
	peer_t *peer;
	u32 error;

	if (!config_wlan_enabled())
		return hleLogError(LOG_sceNet, -1, "WLAN off");
	error = find_running(id, &m);
	if (inited && !mac)
		error = SCE_NET_ADHOC_MATCHING_ERROR_INVALID_ARG;
	if (error)
		return hleLogError(LOG_sceNet, error, "no match or no target");
	if (length <= 0 || addr == 0 || !IsValidRange(addr, length))
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_INVALID_DATALEN, "invalid datalen");
	peer = find_peer(m, (const SceNetEtherAddr *)mac);
	if (!peer)
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_UNKNOWN_TARGET, "unknown target");
	if (peer->state != PEER_PARENT && peer->state != PEER_CHILD && peer->state != PEER_P2P)
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_NOT_ESTABLISHED, "not established");
	if (peer->sending)
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_DATA_BUSY, "data busy");
	peer->sending = 1;
	send_bulk(m, peer, addr, length);
	return hleLogDebug(LOG_sceNet, 0);
}

/* It is sent at once, so there is nothing to abort. */
static int sceNetAdhocMatchingAbortSendData(int id, const char *mac)
{
	match_t *m;
	peer_t *peer;
	u32 error;

	if (!config_wlan_enabled())
		return hleLogError(LOG_sceNet, -1, "WLAN off");
	error = find_running(id, &m);
	if (inited && !mac)
		error = SCE_NET_ADHOC_MATCHING_ERROR_INVALID_ARG;
	if (error)
		return hleLogError(LOG_sceNet, error, "no match or no target");
	peer = find_peer(m, (const SceNetEtherAddr *)mac);
	if (!peer)
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_UNKNOWN_TARGET, "adhocmatching unknown target");
	peer->sending = 0;
	return hleLogDebug(LOG_sceNet, 0);
}

/* The most memory that the library used */
static int sceNetAdhocMatchingGetPoolMaxAlloc(void)
{
	if (!config_wlan_enabled())
		return hleLogError(LOG_sceNet, -1, "WLAN off");
	return hleLogDebug(LOG_sceNet, fakePoolSize / 2, "faked value");
}

static int sceNetAdhocMatchingGetPoolStat(u32 addr)
{
	pool_stat_t *stat = GUEST_PTR(pool_stat_t, addr);

	if (!config_wlan_enabled())
		return hleLogError(LOG_sceNet, -1, "WLAN off");
	if (!inited)
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_NOT_INITIALIZED, "adhocmatching not initialized");
	if (!stat)
		return hleLogError(LOG_sceNet, SCE_NET_ADHOC_MATCHING_ERROR_INVALID_ARG, "adhocmatching invalid arg");
	stat->pool    = fakePoolSize;
	stat->maximum = fakePoolSize / 2; /* Max usage faked to halt the pool */
	stat->free    = fakePoolSize - stat->maximum;
	return hleLogDebug(LOG_sceNet, 0);
}

/* What the threads run: one call each time. */
static void __NetMatchingCallbacks(void)
{
	hleSkipDeadbeef();
	if (call_count > 0)
	{
		const call_t call = calls[0];
		match_t *m        = find_match(call.data[0]);
		const u8 *mac     = GetPointerOrNull(call.data[2]);
		const peer_t *peer = m && mac ? find_peer(m, (const SceNetEtherAddr *)mac) : NULL;

		call_count--;
		memmove(calls, calls + 1, call_count * sizeof(*calls));
		/* Discard HELLO Events when in the middle of joining, as some games (ie. Super Pocket Tennis) might
		 * tried to join again (TODO: Need to confirm whether sceNetAdhocMatchingSelectTarget supposed to be
		 * blocking the current thread or not) */
		if (!peer || call.data[1] != EVENT_HELLO || (peer->state != PEER_OUTGOING_REQUEST
			&& peer->state != PEER_INCOMING_REQUEST && peer->state != PEER_CANCELLING))
		{
			u32 data[MIPS_ACTION_DATA] = { 0 };

			memcpy(data, call.data, 3 * sizeof(u32));
			hleEnqueueCall(call.data[5], 5, call.data, after_call, data);
		}
	}

	/* Must be delayed long enough whenever there is a pending callback. Should it be 10-100ms for Matching
	 * Events? or Not Less than the delays on sceNetAdhocMatching HLE?
	 * Note: Super Pocket Tennis / Thrillville Off the Rails seems to have a very short timeout (ie. ~5ms)
	 * while waiting for the event to arrived on the callback handler, but Lord of Arcana may not work well
	 * with 5ms (~3m or ~10ms seems to be good)
	 * Games with 4-players or more (ie. Gundam: Senjou No Kizuna Portable) will also need lower
	 * delay/latency (ie. ~3ms seems to be good, 2ms or lower doesn't work well) so MatchingEvents can be
	 * processed faster, thus won't be piling up in the queue.
	 * Using 3ms seems to fix Player list issue on StarWars The Force Unleashed. */
	hle_push_call("ThreadManForUser", "sceKernelDelayThread");
	sceKernelDelayThread(3000);
	hleNoLogVoid();
}

/* It seems After Actions being called in reverse order of Mipscall order (ie. MipsCall order of
 * ACCEPT(6)->ESTABLISH(7) getting AfterAction order of ESTABLISH(7)->ACCEPT(6) */
static void after_call_run(const u32 *data, mips_result_t *result)
{
	(void)result;
	if (__IsInInterrupt())
		ERROR_LOG(LOG_sceNet, "AfterMatchingMipsCall::run [ID=%i][Event=%d] is Returning Inside an Interrupt!", data[0], data[1]);
	if (IsValidAddress(data[2]))
		block_free(&userMemory, data[2]);
}

static void after_call_state(PointerWrap *p, u32 *data)
{
	const int ver = state_section(p, "AfterMatchingMipsCall", 1, 4);

	if (!ver)
		return;
	STATE_DO(p, data[1]);
	if (ver >= 4)
	{
		STATE_DO(p, data[0]);
		STATE_DO(p, data[2]);
	}
	else
	{
		data[0] = (u32)-1;
		data[2] = 0;
	}
	state_section_end(p, "AfterMatchingMipsCall");
}

static const mips_action_type_t after_call_type = { after_call_run, after_call_state };

/* --- states --- */

void matching_state_inited(PointerWrap *p)
{
	inited_before = inited;
	STATE_DO(p, inited);
}

void matching_state_action(PointerWrap *p, bool there)
{
	if (!there)
	{
		after_call = -1;
		return;
	}
	STATE_DO(p, after_call);
	if (after_call != -1)
		mips_action_restore(after_call, &after_call_type);
}

void matching_state_loop(PointerWrap *p, bool there)
{
	if (there)
		STATE_DO(p, matchingThreadHackAddr);
	else
		matchingThreadHackAddr = 0;
}

void matching_state_threads(PointerWrap *p, bool there)
{
	int count;

	if (!there)
	{
		for (count = 0; count < thread_count; count++)
			threads[count] = 0;
		return;
	}
	count = state_count(p, thread_count, sizeof(*threads));
	if (count > thread_size)
	{
		SceUID *bigger = (SceUID *)realloc(threads, count * sizeof(*threads));

		if (!bigger)
		{
			state_fail(p);
			return;
		}
		threads     = bigger;
		thread_size = count;
	}
	thread_count = count;
	state_do(p, threads, count * sizeof(*threads));
}

void matching_state_tick(PointerWrap *p, bool there)
{
	if (there)
		STATE_DO(p, tick_event);
	else
		tick_event = -1;
	tick_event = coretiming_restore(tick_event, "__AdhocMatchingTick", tick);
}

/* The memory of the calls was that of before the load. */
void matching_state_loaded(void)
{
	call_count     = 0;
	inited         = inited_before;
	started_before = started;
}

void matching_state_undo(void)
{
	inited  = inited_before;
	started = started_before;
}

void matching_forget(void)
{
	while (matches)
	{
		match_t *next = matches->next;

		free_match(matches);
		matches = next;
	}
	call_count = 0;
}

/* Bytes that are there or not. Has the room for them and more in front of them after a load. */
static void block_state(PointerWrap *p, u8 **block, int more, int size)
{
	bool there = *block != NULL && size > 0;

	STATE_DO(p, there);
	if (state_loading(p))
	{
		if (there && (size <= 0 || (size_t)size > state_remaining(p)))
		{
			state_fail(p);
			return;
		}
		free(*block);
		*block = (u8 *)calloc(1, more + (there ? size : 1));
		if (!*block)
			state_fail(p);
	}
	if (there && *block)
		state_do(p, *block + more, size);
}

static void messages_state(PointerWrap *p, messages_t *stack)
{
	const bool loading   = state_loading(p);
	const message_t *msg = top_message(stack);
	messages_t turned;
	int count = 0;
	int i;

	while (msg)
	{
		count++;
		msg = msg->before < 0 ? NULL : (const message_t *)(stack->data + msg->before);
	}
	count = state_count(p, count, 2 * sizeof(s32) + sizeof(SceNetEtherAddr));
	msg   = top_message(stack);
	memset(&turned, 0, sizeof(turned));
	for (i = 0; i < count && !state_failed(p); i++)
	{
		SceNetEtherAddr mac;
		s32 length = loading ? 0 : msg->length;
		u32 opcode = loading ? 0 : msg->header[0];

		memset(&mac, 0, sizeof(mac));
		if (!loading)
			mac = msg->mac;
		STATE_DO(p, length);
		STATE_DO(p, opcode);
		STATE_DO(p, mac);
		if (!loading)
		{
			state_do(p, (u8 *)msg + MESSAGE_DATA, length);
			msg = msg->before < 0 ? NULL : (const message_t *)(stack->data + msg->before);
			continue;
		}
		if (length < 0 || (size_t)length > state_remaining(p) || !push_message(&turned, &mac, (int)opcode, length, state_lend(p, length)))
			state_fail(p);
	}
	/* The latest came first. */
	while ((msg = top_message(&turned)) != NULL)
	{
		if (!push_message(stack, &msg->mac, msg->header[0], msg->length, (const u8 *)msg + MESSAGE_DATA))
		{
			state_fail(p);
			break;
		}
		pop_message(&turned);
	}
	free(turned.data);
}

static void peers_state(PointerWrap *p, match_t *m)
{
	const int count = state_count(p, m->peer_count, sizeof(peer_t));
	int i;

	if (state_loading(p))
	{
		m->peers = (peer_t *)malloc((count + 1) * sizeof(peer_t));
		if (!m->peers)
		{
			state_fail(p);
			return;
		}
		m->peer_size  = count + 1;
		m->peer_count = count;
	}
	for (i = count - 1; i >= 0; i--)
		STATE_DO(p, m->peers[i]);
}

static void ports_state(PointerWrap *p, match_t *m)
{
	bool there = true;
	int count, i;

	STATE_DO(p, there);
	if (!there)
		return;
	count = state_count(p, m->port_count, sizeof(port_t));
	for (i = 0; i < count && !state_failed(p); i++)
	{
		port_t port;

		memset(&port, 0, sizeof(port));
		if (!state_loading(p))
			port = m->ports[i];
		STATE_DO(p, port);
		if (state_loading(p))
		{
			port_t *to = port_of(m, &port.mac);

			if (to)
				to->port = port.port;
		}
	}
}

static void match_state(PointerWrap *p, match_t *m)
{
	u32 unused[6];
	bool in_call = false;
	s32 length;

	STATE_DO(p, m->id);
	STATE_DO(p, m->mode);
	STATE_DO(p, m->running);
	STATE_DO(p, m->max_peers);
	peers_state(p, m);
	ports_state(p, m);
	STATE_DO(p, m->mac);
	STATE_DO(p, m->port);
	STATE_DO(p, m->socket);
	STATE_DO(p, m->rx_size);
	block_state(p, &m->rx, 0, m->rx_size);
	STATE_DO(p, m->hello_us);
	STATE_DO(p, m->keepalive_us);
	STATE_DO(p, m->resend_us);
	STATE_DO(p, m->resend_count);
	STATE_DO(p, m->keepalive_count);
	STATE_DO(p, m->handler);
	memset(unused, 0, sizeof(unused));
	STATE_DO(p, unused);
	STATE_DO(p, m->hello_length);
	STATE_DO(p, m->hello_addr);
	block_state(p, &m->hello, HEADER, m->hello_length);
	if (state_loading(p) && m->hello)
	{
		length      = m->hello_length;
		m->hello[0] = PACKET_HELLO;
		memcpy(m->hello + 1, &length, sizeof(length));
		m->hello_size = HEADER + m->hello_length;
	}
	STATE_DO(p, m->timeout);
	STATE_DO(p, m->thread);
	STATE_DO(p, m->event_running);
	STATE_DO(p, in_call);
	STATE_DO(p, m->input_running);
	STATE_DO(p, m->last_ping);
	STATE_DO(p, m->last_hello);
	messages_state(p, &m->events);
	messages_state(p, &m->sends);
	if (state_loading(p) && (m->thread < 0 || m->rx_size < 1 || m->hello_length < 0))
		state_fail(p);
}

void matching_state_link(PointerWrap *p)
{
	match_t **link = &matches;
	match_t *m;
	int count = 0;
	int waiting, i;

	STATE_DO(p, inited);
	STATE_DO(p, started);
	waiting = state_count(p, call_count, sizeof(*calls));
	if (waiting > call_size)
	{
		call_t *bigger = (call_t *)realloc(calls, waiting * sizeof(*calls));

		if (!bigger)
		{
			state_fail(p);
			return;
		}
		calls     = bigger;
		call_size = waiting;
	}
	call_count = waiting;
	state_do(p, calls, waiting * sizeof(*calls));

	for (m = matches; m; m = m->next)
		count++;
	count = state_count(p, count, 64);
	for (i = 0; i < count && !state_failed(p); i++)
	{
		if (state_loading(p))
		{
			*link = (match_t *)calloc(1, sizeof(match_t));
			if (!*link)
			{
				state_fail(p);
				return;
			}
		}
		match_state(p, *link);
		link = &(*link)->next;
	}
}

/* --- the module --- */

HLE_WRAP1(HLE_RET, sceNetAdhocMatchingInit, N)
HLE_WRAP0(HLE_RET, sceNetAdhocMatchingTerm)
HLE_WRAP9(HLE_RET, sceNetAdhocMatchingCreate, N, N, N, N, N, N, N, N, N)
HLE_WRAP7(HLE_RET, sceNetAdhocMatchingStart, N, N, N, N, N, N, N)
HLE_WRAP9(HLE_RET, sceNetAdhocMatchingStart2, N, N, N, N, N, N, N, N, N)
HLE_WRAP1(HLE_RET, sceNetAdhocMatchingStop, N)
HLE_WRAP1(HLE_RET, sceNetAdhocMatchingDelete, N)
HLE_WRAP4(HLE_RET, sceNetAdhocMatchingSelectTarget, N, S, N, N)
HLE_WRAP2(HLE_RET, sceNetAdhocMatchingCancelTarget, N, S)
HLE_WRAP4(HLE_RET, sceNetAdhocMatchingCancelTargetWithOpt, N, S, N, N)
HLE_WRAP3(HLE_RET, sceNetAdhocMatchingGetHelloOpt, N, N, N)
HLE_WRAP3(HLE_RET, sceNetAdhocMatchingSetHelloOpt, N, N, N)
HLE_WRAP3(HLE_RET, sceNetAdhocMatchingGetMembers, N, N, N)
HLE_WRAP4(HLE_RET, sceNetAdhocMatchingSendData, N, S, N, N)
HLE_WRAP2(HLE_RET, sceNetAdhocMatchingAbortSendData, N, S)
HLE_WRAP0(HLE_RET, sceNetAdhocMatchingGetPoolMaxAlloc)
HLE_WRAP1(HLE_RET, sceNetAdhocMatchingGetPoolStat, N)
HLE_WRAP0(HLE_VOID, __NetMatchingCallbacks)

static const HLEFunction sceNetAdhocMatching[] = {
	{ 0X2A2A1E07, Wrap_sceNetAdhocMatchingInit,                "sceNetAdhocMatchingInit",                'i', "x"         },
	{ 0X7945ECDA, Wrap_sceNetAdhocMatchingTerm,                "sceNetAdhocMatchingTerm",                'i', ""          },
	{ 0XCA5EDA6F, Wrap_sceNetAdhocMatchingCreate,              "sceNetAdhocMatchingCreate",              'i', "iiiiiiiix" },
	{ 0X93EF3843, Wrap_sceNetAdhocMatchingStart,               "sceNetAdhocMatchingStart",               'i', "iiiiiix"   },
	{ 0xE8454C65, Wrap_sceNetAdhocMatchingStart2,              "sceNetAdhocMatchingStart2",              'i', "iiiiiiiix" },
	{ 0X32B156B3, Wrap_sceNetAdhocMatchingStop,                "sceNetAdhocMatchingStop",                'i', "i"         },
	{ 0XF16EAF4F, Wrap_sceNetAdhocMatchingDelete,              "sceNetAdhocMatchingDelete",              'i', "i"         },
	{ 0X5E3D4B79, Wrap_sceNetAdhocMatchingSelectTarget,        "sceNetAdhocMatchingSelectTarget",        'i', "isix"      },
	{ 0XEA3C6108, Wrap_sceNetAdhocMatchingCancelTarget,        "sceNetAdhocMatchingCancelTarget",        'i', "is"        },
	{ 0X8F58BEDF, Wrap_sceNetAdhocMatchingCancelTargetWithOpt, "sceNetAdhocMatchingCancelTargetWithOpt", 'i', "isix"      },
	{ 0XB5D96C2A, Wrap_sceNetAdhocMatchingGetHelloOpt,         "sceNetAdhocMatchingGetHelloOpt",         'i', "ixx"       },
	{ 0XB58E61B7, Wrap_sceNetAdhocMatchingSetHelloOpt,         "sceNetAdhocMatchingSetHelloOpt",         'i', "iix"       },
	{ 0XC58BCD9E, Wrap_sceNetAdhocMatchingGetMembers,          "sceNetAdhocMatchingGetMembers",          'i', "ixx"       },
	{ 0XF79472D7, Wrap_sceNetAdhocMatchingSendData,            "sceNetAdhocMatchingSendData",            'i', "isix"      },
	{ 0XEC19337D, Wrap_sceNetAdhocMatchingAbortSendData,       "sceNetAdhocMatchingAbortSendData",       'i', "is"        },
	{ 0X40F8F435, Wrap_sceNetAdhocMatchingGetPoolMaxAlloc,     "sceNetAdhocMatchingGetPoolMaxAlloc",     'i', ""          },
	{ 0X9C5CFB7D, Wrap_sceNetAdhocMatchingGetPoolStat,         "sceNetAdhocMatchingGetPoolStat",         'i', "x"         },
	/* Fake function for PPSSPP's use. */
	{ 0X756E6F00, Wrap___NetMatchingCallbacks,                 "__NetMatchingCallbacks",                 'v', ""          }
};

void Register_sceNetAdhocMatching(void)
{
	RegisterHLEModule("sceNetAdhocMatching", ARRAY_SIZE(sceNetAdhocMatching), sceNetAdhocMatching);
}

void __NetAdhocMatchingInit(void)
{
	inited     = false;
	tick_event = coretiming_register("__AdhocMatchingTick", tick);
}

void matching_init_callbacks(void)
{
	matchingThreadHackAddr = net_make_loop(matchingThreadCode, "sceNetAdhocMatching", "__NetMatchingCallbacks", LOOP_TAG);
	after_call             = mips_action_register(&after_call_type);
}

void matching_term(void)
{
	if (!inited)
		return;
	while (matches)
		delete_match(matches->id);
	thread_count = 0;
}

void __NetAdhocMatchingShutdown(void)
{
	matching_term();
	free(threads);
	free(calls);
	free(out);
	threads      = NULL;
	calls        = NULL;
	out          = NULL;
	thread_count = 0;
	thread_size  = 0;
	call_count   = 0;
	call_size    = 0;
	out_size     = 0;
}
