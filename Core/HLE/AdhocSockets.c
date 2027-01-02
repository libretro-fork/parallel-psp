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
#include <retro_posix_source.h>

#include "Common/Net/SocketCompat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/msvc.h>
#include <net/net_socket.h>
#include <retro_miscellaneous.h>

#include "Common/HostClock.h"
#include "Common/LogC.h"
#include "Common/System/OSD.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/AdhocServer.h"
#include "Core/HLE/AdhocSockets.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/NetInetConstants.h"
#include "Core/HLE/adhoc_link.h"
#include "Core/HLE/proAdhoc.h"
#include "Core/MemMapC.h"
#include "ext/aemu_postoffice_client/postoffice_client.h"

#define RELAY_PORT          27313
/* What a socket over a relay has in place of the host's */
#define RELAY_ID            2048
/* In seconds */
#define RELAY_GIVE_UP       15

/* A datagram is looked at before it is taken. */
#define PEEK_BYTES          65536

/* Set for the link too: it goes the relay's way. */
bool serverHasRelay;
bool adhocOverLink;

static bool relay_disabled;
static bool relay_failing;
static bool relay_first;       /* It has not been connected yet. */
static int64_t relay_failing_since;

static char *peek_buffer;

/* The link answers as the relay's client does. */
typedef char same_answers[ADHOCLINK_OK == AEMU_POSTOFFICE_CLIENT_OK && ADHOCLINK_NO_ROOM == AEMU_POSTOFFICE_CLIENT_OUT_OF_MEMORY
	&& ADHOCLINK_DEAD == AEMU_POSTOFFICE_CLIENT_SESSION_DEAD && ADHOCLINK_WOULD_BLOCK == AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK
	&& ADHOCLINK_TRUNCATED == AEMU_POSTOFFICE_CLIENT_SESSION_DATA_TRUNC ? 1 : -1];

void adhoc_sockets_init(void)
{
	if (!peek_buffer)
		peek_buffer = (char *)malloc(PEEK_BYTES);
}

void adhoc_sockets_free(void)
{
	free(peek_buffer);
	peek_buffer = NULL;
}

void adhoc_sockets_start(void)
{
	relay_failing  = false;
	relay_disabled = false;
	relay_first    = true;
	portOffset     = (u16)config_adhoc_port_offset();
	adhocOverLink  = adhoclink_active() != 0;
	serverHasRelay = adhoc_server_has_relay(config_adhoc_server());
	/* Consoles that a frontend runs together are in one room: no server, no relay. */
	if (adhocOverLink)
	{
		adhoclink_reset();
		adhoc_sockets_on_link();
	}
	else if (serverHasRelay)
		aemu_post_office_reset();
	INFO_LOG(LOG_sceNet, "Ad hoc over %s", adhocOverLink ? "the link" : serverHasRelay ? "a relay" : "the host's sockets");
}

void adhoc_sockets_on_link(void)
{
	serverHasRelay = true;
	relay_disabled = false;
	relay_first    = false;
	portOffset     = 0;
}

/* The guest's data for the host's functions, which don't take what is still on the GPU from it. */
static void take_from_gpu(const void *data, int size)
{
	const uintptr_t at = (uintptr_t)data - (uintptr_t)g_memBase;

	if (data && size > 0 && at < 0x50000000 && IsValidRange((u32)at, (u32)size))
		PrepareVideoMemoryAccess((u32)at, (u32)size);
}

/* --- the relay, or the link --- */

static void relay_failed(void)
{
	const int64_t now = HOST_CLOCK_SECONDS();

	if (!relay_failing)
	{
		relay_failing       = true;
		relay_failing_since = now;
	}
	if (now - relay_failing_since < RELAY_GIVE_UP)
		osd_message_translated("Failed connecting to relay server", "");
	else
	{
		osd_message_translated("Failed connecting to relay server for %1 seconds, relay disabled", "");
		relay_disabled = true;
	}
}

static void relay_works(void)
{
	if (relay_failing)
		osd_message_translated("Connection to relay has recovered", "");
	if (relay_first)
		osd_message_translated("Connected to relay", "");
	relay_first   = false;
	relay_failing = false;
}

static void relay_address(struct aemu_post_office_sock_addr *address)
{
	address->addr = g_adhocServerIP.sin_addr.s_addr;
	address->port = htons(RELAY_PORT);
}

/* As the relay has it: 0 stays that, and nothing else becomes it. */
static u16 relay_port(int port)
{
	const u16 there = (u16)(port + portOffset);

	return (u16)port == 0 ? 0 : there == 0 ? 65535 : there;
}

void PdpDelete(void *pdp)
{
	if (adhocOverLink)
		adhoclink_pdp_delete(pdp);
	else
		pdp_delete(pdp);
}

void PtpClose(void *ptp)
{
	if (adhocOverLink)
		adhoclink_ptp_close(ptp);
	else
		ptp_close(ptp);
}

void PtpListenClose(void *listener)
{
	if (adhocOverLink)
		adhoclink_ptp_listen_close(listener);
	else
		ptp_listen_close(listener);
}

static bool is_listener(const AdhocSocket *sock)
{
	return sock->type == SOCK_PTP && sock->data.ptp.state == ADHOC_PTP_STATE_LISTEN;
}

static void drop_handle(AdhocSocket *sock)
{
	void *handle = sock->postofficeHandle;

	sock->postofficeHandle = NULL;
	if (!handle)
		return;
	if (sock->type == SOCK_PDP)
		PdpDelete(handle);
	else if (is_listener(sock))
		PtpListenClose(handle);
	else
		PtpClose(handle);
}

/* That of a PDP socket or a listener, connected with the relay again if that was lost. It may not be connected yet, and is
 * NULL if it can't be. */
static void *relay_handle(AdhocSocket *sock)
{
	struct aemu_post_office_sock_addr relay;
	int error = AEMU_POSTOFFICE_CLIENT_OUT_OF_MEMORY;

	if (relay_disabled)
		return NULL;
	if (sock->postofficeHandle)
	{
		switch (adhocOverLink ? AEMU_POSTOFFICE_CLIENT_OK : aemu_post_office_state(sock->postofficeHandle))
		{
			case AEMU_POSTOFFICE_CLIENT_OK:
				relay_works();
				break;
			case AEMU_POSTOFFICE_CLIENT_SESSION_NETWORK:
				relay_failed();
				drop_handle(sock);
				break;
			default:
				break;
		}
		return sock->postofficeHandle;
	}
	relay_address(&relay);
	if (adhocOverLink)
	{
		sock->postofficeHandle = sock->type == SOCK_PDP ? adhoclink_pdp_create(sock->data.pdp.lport) : adhoclink_ptp_listen(sock->data.ptp.lport);
		if (sock->postofficeHandle)
			error = AEMU_POSTOFFICE_CLIENT_OK;
	}
	else if (sock->type == SOCK_PDP)
	{
		SceNetEtherAddr local;

		getLocalMac(&local);
		sock->postofficeHandle = pdp_create_v4(&relay, (const char *)local.data, relay_port(sock->data.pdp.lport), &error);
	}
	else
		sock->postofficeHandle = ptp_listen_v4(&relay, (const char *)sock->data.ptp.laddr.data, sock->data.ptp.lport + portOffset, &error);
	/* Whether the relay is there shows later. */
	if (error != AEMU_POSTOFFICE_CLIENT_OK)
	{
		ERROR_LOG(LOG_sceNet, "Failed making a socket on the relay, %d", error);
		relay_failed();
	}
	return sock->postofficeHandle;
}

/* --- all of them --- */

AdhocSocket *adhoc_socket(int id)
{
	return id > 0 && id <= MAX_SOCKET ? adhocSockets[id - 1] : NULL;
}

/* The ID of a copy of it, or 0
 * FIXME: We should probably use an increasing index instead of looking for an empty slot from beginning if we want to
 * simulate a real socket id */
static int add_socket(const AdhocSocket *sock)
{
	AdhocSocket *copy;
	int i = 0;

	while (i < MAX_SOCKET && adhocSockets[i])
		i++;
	copy = i < MAX_SOCKET ? (AdhocSocket *)malloc(sizeof(*copy)) : NULL;
	if (!copy)
	{
		ERROR_LOG(LOG_sceNet, "No room for another ad hoc socket");
		return 0;
	}
	*copy           = *sock;
	adhocSockets[i] = copy;
	return i + 1;
}

void adhoc_socket_close(int id)
{
	AdhocSocket *sock = adhocSockets[id - 1];

	if (serverHasRelay)
	{
		if (sock->type == SOCK_PTP)
			adhoc_stream_give_up(sock);
		drop_handle(sock);
	}
	else
	{
		const int fd = sock->type == SOCK_PTP ? sock->data.ptp.id : sock->data.pdp.id;

		shutdown(fd, SD_RECEIVE);
		closesocket(fd);
	}
	free(sock);
	adhocSockets[id - 1] = NULL;
}

/* False if the port can't be had. port is as the game has it, and then what it became. */
static bool bind_port(int fd, int *port)
{
	struct sockaddr_in address;
	socklen_t size = sizeof(address);
	/* Avoid getting random port due to port offset when original port wasn't 0 (ie. original_port + port_offset = 65536 = 0)
	 * Hopefully it will be safe to default it to 65535 since there can't be more than one port that can bumped into 65536 */
	u16 wanted = (u16)(*port + portOffset);

	if (wanted == 0 && *port > 0)
		wanted = 65535;
	if (wanted != 0 && wanted < 1024)
		WARN_LOG(LOG_sceNet, "Ports below 1024(ie. %u) may require Admin Privileges", wanted);
	memset(&address, 0, sizeof(address));
	address.sin_family      = AF_INET;
	address.sin_addr.s_addr = INADDR_ANY;
	if (isLocalServer)
		getLocalIp(&address);
	address.sin_port = htons(wanted);
	if (bind(fd, (struct sockaddr *)&address, sizeof(address)) == SOCKET_ERROR)
	{
		char text[16];

		ERROR_LOG(LOG_sceNet, "Socket error (%i) when binding port %u", socket_errno, wanted);
		snprintf(text, sizeof(text), "%d", *port + portOffset);
		osd_message_translated("Failed to Bind Port", text);
		return false;
	}
	if (getsockname(fd, (struct sockaddr *)&address, &size) == 0)
	{
		*port = ntohs(address.sin_port) - portOffset;
		if (*port <= 0)
			WARN_LOG(LOG_sceNet, "Wrapped Port Detected: Bound(%d) -> BoundOriginal(%d)", ntohs(address.sin_port), *port);
	}
	return true;
}

/* Send Buffer should be smaller than Recv Buffer to prevent faster device from flooding slower device too much. Using
 * larger Recv Buffer might helped reduces dropped packets during a slowdown, but too large may cause slow performance on
 * Warriors Orochi 2. */
static void set_buffers(int fd, int size)
{
	setSockBufferSize(fd, SO_SNDBUF, size * 5);
	setSockBufferSize(fd, SO_RCVBUF, size * 10);
}

/* Nagle's algorithm is off, to send immediately. Or may be we shouldn't disable Nagle since there is PtpFlush function? */
static void set_stream_options(int fd, int size, int interval, int count)
{
	setSockMSS(fd, PSP_ADHOC_PTP_MSS);
	set_buffers(fd, size);
	setSockKeepAlive(fd, true, interval / 1000000, count);
	setSockNoSIGPIPE(fd, 1);
	setSockReuseAddrPort(fd);
	setSockNoDelay(fd, 1);
}

static bool would_block(int error)
{
	return error == EAGAIN || error == EWOULDBLOCK;
}

/* The same for a stream, which may not be connected yet */
static bool stream_would_block(const AdhocSocket *sock, int error)
{
	return would_block(error) || (sock->data.ptp.state == ADHOC_PTP_STATE_SYN_SENT && (error == ENOTCONN || connectInProgress(error)));
}

static void sent_to_sockaddr(struct sockaddr_in *address, const adhoc_target_t *to)
{
	memset(address, 0, sizeof(*address));
	address->sin_family      = AF_INET;
	address->sin_addr.s_addr = to->ip;
	address->sin_port        = htons((u16)(to->port + to->offset));
}

static void heard_of(const SceNetEtherAddr *mac)
{
	SceNetAdhocctlPeerInfo *peer = findFriend(mac);

	if (peer)
		peer->last_recv = coretiming_us();
}

/* --- PDP --- */

int adhoc_pdp_create(const SceNetEtherAddr *mac, int port, int size, int nonblocking)
{
	AdhocSocket sock;
	int fd, id;

	memset(&sock, 0, sizeof(sock));
	sock.type           = SOCK_PDP;
	sock.data.pdp.laddr = *mac;
	if (serverHasRelay)
	{
		if (relay_disabled)
			return (int)ERROR_NET_NO_SPACE;
		/* It is asked for as a port that wraps around to 0 with the offset. */
		sock.data.pdp.lport     = (u16)(port == 0 ? -(int)portOffset : port);
		sock.data.pdp.rcv_sb_cc = size;
		id = add_socket(&sock);
		if (!id)
			return (int)ERROR_NET_NO_SPACE;
		adhocSockets[id - 1]->data.pdp.id = RELAY_ID + id - 1;
		relay_handle(adhocSockets[id - 1]);
		return id;
	}

	sock.nonblocking = nonblocking;
	sock.buffer_size = size;
	sock.isClient    = port == 0;
	/* sport 0 should be shifted back to 0 when using offset Phantasy Star Portable 2 use this */
	if (port == 0)
		port = -(int)portOffset;
	fd = (int)socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (fd == (int)INVALID_SOCKET)
		return (int)ERROR_NET_NO_SPACE;
	set_buffers(fd, size);
	setSockNoSIGPIPE(fd, 1);
	/* This will allow binding to an already used port, but only one of them can read the data (shared receive buffer?) */
	setSockReuseAddrPort(fd);
	setUDPConnReset(fd, false);
	if (!bind_port(fd, &port))
	{
		closesocket(fd);
		return (int)SCE_NET_ADHOC_ERROR_PORT_NOT_AVAIL;
	}
	{
		/* Workaround: Send a dummy 0 size message to AdhocServer IP to make sure the socket actually bound to an address when
		 * binded with INADDR_ANY, seems to fix sending from incorrect port issue on MGS:PW on Android */
		struct sockaddr_in server = g_adhocServerIP;

		server.sin_family = AF_INET;
		server.sin_port   = 0;
		sendto(fd, "", 0, MSG_NOSIGNAL, (struct sockaddr *)&server, sizeof(server));
	}
	socket_nonblock(fd);
	sock.data.pdp.id    = fd;
	sock.data.pdp.lport = (u16)port;
	id = add_socket(&sock);
	if (!id)
	{
		closesocket(fd);
		return (int)ERROR_NET_NO_SPACE;
	}
	INFO_LOG(LOG_sceNet, "PDP socket %i is the host's %i, port %d", id, fd, port);
	return id;
}

int adhoc_pdp_send(int id, const adhoc_target_t *to, const void *data, int size)
{
	AdhocSocket *sock = adhocSockets[id - 1];

	take_from_gpu(data, size);
	if (serverHasRelay)
	{
		void *pdp           = relay_handle(sock);
		SceNetEtherAddr mac = to->mac;
		int result;

		if (!pdp)
			return ADHOC_AGAIN;
		fixGameMac(&mac);
		result = adhocOverLink ? adhoclink_pdp_send(pdp, mac.data, to->port, data, size)
			: pdp_send(pdp, (const char *)mac.data, relay_port(to->port), (const char *)data, size);
		if (result == AEMU_POSTOFFICE_CLIENT_SESSION_DEAD)
		{
			relay_failed();
			drop_handle(sock);
		}
		if (result == AEMU_POSTOFFICE_CLIENT_OUT_OF_MEMORY)
			ERROR_LOG(LOG_sceNet, "A datagram of %d bytes is too long for the relay", size);
		return result == AEMU_POSTOFFICE_CLIENT_SESSION_DEAD || result == AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK ? ADHOC_AGAIN : ADHOC_DONE;
	}
	else
	{
		struct sockaddr_in address;
		int error;

		/* UDP are guaranteed to be sent as a whole or nothing(failed if len > SO_MAX_MSG_SIZE), and never be partially
		 * sent/recv */
		sent_to_sockaddr(&address, to);
		if (sendto(sock->data.pdp.id, (const char *)data, size, MSG_NOSIGNAL, (struct sockaddr *)&address, sizeof(address)) >= 0)
			return ADHOC_DONE;
		error = socket_errno;
		DEBUG_LOG(LOG_sceNet, "Socket Error (%i) sending %i bytes from PDP socket %i", error, size, id);
		return would_block(error) ? ADHOC_AGAIN : ADHOC_FAILED;
	}
}

static int relay_recv(AdhocSocket *sock, SceNetEtherAddr *mac, u16 *port, void *data, int *size)
{
	void *pdp = relay_handle(sock);
	SceNetEtherAddr from;
	int from_port = 0;
	int got       = *size;
	int next, result;

	if (!pdp)
		return ADHOC_AGAIN;
	next = adhocOverLink ? adhoclink_pdp_next_size(pdp) : pdp_peek_next_size(pdp);
	if (next == AEMU_POSTOFFICE_CLIENT_SESSION_DEAD)
		drop_handle(sock);
	if (next == 0 || next == AEMU_POSTOFFICE_CLIENT_SESSION_DEAD)
		return ADHOC_AGAIN;
	if (next > *size)
	{
		*size = next;
		return ADHOC_TOO_SMALL;
	}
	memset(&from, 0, sizeof(from));
	result = adhocOverLink ? adhoclink_pdp_recv(pdp, from.data, &from_port, data, &got) : pdp_recv(pdp, (char *)from.data, &from_port, (char *)data, &got);
	if (result == AEMU_POSTOFFICE_CLIENT_SESSION_DEAD)
	{
		relay_failed();
		drop_handle(sock);
	}
	if (result == AEMU_POSTOFFICE_CLIENT_SESSION_DEAD || result == AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK)
		return ADHOC_AGAIN;
	*size = got;
	if (mac)
		*mac = from;
	if (port)
		*port = (u16)(from_port - portOffset);
	return ADHOC_DONE;
}

/* The size of the next datagram, or -1. It stays there. */
static int next_datagram(int fd, struct sockaddr_in *from)
{
	socklen_t size = sizeof(*from);

	memset(from, 0, sizeof(*from));
#if PPSSPP_PLATFORM(LINUX)
	return (int)recvfrom(fd, NULL, 0, MSG_PEEK | MSG_TRUNC | MSG_NOSIGNAL, (struct sockaddr *)from, &size);
#else
	/* MSG_TRUNC says no size there. */
	return peek_buffer ? (int)recvfrom(fd, peek_buffer, PEEK_BYTES, MSG_PEEK | MSG_NOSIGNAL, (struct sockaddr *)from, &size) : -1;
#endif
}

int adhoc_pdp_recv(int id, SceNetEtherAddr *mac, u16 *port, void *data, int *size)
{
	AdhocSocket *sock = adhocSockets[id - 1];
	const int fd      = sock->data.pdp.id;
	const int room    = MAX(*size, 0);
	struct sockaddr_in from;
	SceNetEtherAddr who;
	int next, error;

	take_from_gpu(data, room);
	if (serverHasRelay)
		return relay_recv(sock, mac, port, data, size);

	next = next_datagram(fd, &from);
	/* An error can be about one that was sent before. */
	if (next < 0)
		next = next_datagram(fd, &from);
	error = next < 0 ? socket_errno : 0;
	if (next < 0)
	{
		/* On Windows: recvfrom on UDP can get error WSAECONNRESET when previous sendto's destination is unreachable (or
		 * destination port is not bound yet), may need to disable SIO_UDP_CONNRESET error */
		if (would_block(error) || error == ECONNRESET)
			return ADHOC_AGAIN;
		DEBUG_LOG(LOG_sceNet, "Socket Error (%i) receiving from PDP socket %i", error, id);
		return ADHOC_FAILED;
	}

	/* Discard packets from IP that can't be translated into MAC address to prevent confusing the game, since the sender MAC
	 * won't be updated and may contains invalid/undefined value.
	 * TODO: In order to discard packets from unresolvable IP (can't be translated into player's MAC) properly, we'll need to
	 *       manage the socket buffer ourself, by reading the whole available data, separates each datagram and discard
	 *       unresolvable one, so we can calculate the correct number of available data to recv on GetPdpStat too.
	 *       We may also need to implement encryption (or a simple checksum will do) in order to validate the packet to findout
	 *       whether it came from PPSSPP or a different App that may be sending/broadcasting data to the same port being used by
	 *       a game (in case the IP was resolvable but came from a different App, which will need to be discarded too)
	 * Note: Looping to check too many packets (ie. contiguous) to discard per one non-blocking PdpRecv syscall may cause a slow
	 *       down */
	if (!resolveIP(from.sin_addr.s_addr, &who))
	{
		char one;

		recvfrom(fd, &one, 1, MSG_NOSIGNAL, NULL, NULL);
		return ADHOC_AGAIN;
	}

	/* What fits of one that is too long is there, and so is all of it the next time. */
	recvfrom(fd, (char *)data, room, (next > room ? MSG_PEEK : 0) | MSG_NOSIGNAL, NULL, NULL);
	*size = next;
	if (mac)
		*mac = who;
	if (port)
		*port = (u16)(ntohs(from.sin_port) - portOffset);
	/* may cause disconnection not detected properly tho */
	heard_of(&who);
	return next > room ? ADHOC_TOO_SMALL : ADHOC_DONE;
}

/* With FIONREAD There might be ghosting 1 byte in recv buffer when remote peer's socket got closed (ie. Warriors Orochi 2)
 * Attempting to recv this ghost 1 byte will result to socket error 10054 (may need to disable SIO_UDP_CONNRESET error)
 * It seems real PSP respecting the socket buffer size arg, so we may need to cap the value up to the buffer size arg since we
 * use larger buffer, for PDP/UDP the total size must not contains partial/truncated message to avoid data loss.
 * TODO: We may need to manage PDP messages ourself by reading each msg 1-by-1 and moving it to our internal buffer(msg array)
 * in order to calculate the correct messages size that can fit into buffer size when there are more than 1 messages in the
 * recv buffer (simulate FIONREAD) */
void adhoc_pdp_update(int id)
{
	AdhocSocket *sock = adhocSockets[id - 1];

	if (serverHasRelay)
	{
		void *pdp = relay_handle(sock);

		if (pdp)
		{
			const int there = adhocOverLink ? adhoclink_pdp_buffered(pdp) : pdp_buffered_data_size(pdp);

			sock->data.pdp.rcv_sb_cc = MAX(there, 0);
		}
		return;
	}
	sock->data.pdp.rcv_sb_cc = getAvailToRecv(sock->data.pdp.id);
	/* There might be a possibility for the data to be taken by the OS, thus FIONREAD returns 0, but can be Received */
	if (sock->data.pdp.rcv_sb_cc == 0)
	{
		struct sockaddr_in from;
		const int next = next_datagram(sock->data.pdp.id, &from);

		if (next > 0)
			sock->data.pdp.rcv_sb_cc = MIN((u32)next, sock->buffer_size);
	}
}

/* --- PTP --- */

static int random_port(void)
{
	int port;

	do
		port = rand() % 65534 + 1;
	while (isPTPPortInUse((u16)port, true, NULL, 0) || isPTPPortInUse((u16)port, false, NULL, 0));
	return port;
}

int adhoc_ptp_open(const SceNetEtherAddr *mac, int port, const SceNetEtherAddr *peer, int peer_port, int size, int interval, int count, int nonblocking)
{
	AdhocSocket sock;
	int fd, id;

	memset(&sock, 0, sizeof(sock));
	sock.type           = SOCK_PTP;
	sock.data.ptp.state = ADHOC_PTP_STATE_CLOSED;
	sock.data.ptp.laddr = *mac;
	sock.data.ptp.paddr = *peer;
	sock.data.ptp.pport = (u16)peer_port;
	if (serverHasRelay)
	{
		sock.data.ptp.lport     = (u16)(port == 0 ? random_port() : port);
		sock.data.ptp.rcv_sb_cc = size;
		id = add_socket(&sock);
		if (!id)
			return (int)ERROR_NET_NO_SPACE;
		adhocSockets[id - 1]->data.ptp.id = RELAY_ID + id - 1;
		return id;
	}

	sock.retry_interval = interval;
	sock.retry_count    = count;
	sock.nonblocking    = nonblocking;
	sock.buffer_size    = size;
	sock.isClient       = port == 0;
	if (port == 0)
		port = -(int)portOffset;
	fd = (int)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (fd == (int)INVALID_SOCKET)
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ARG;
	set_stream_options(fd, size, interval, count);
	setSockTimeout(fd, SO_SNDTIMEO, interval);
	id = 0;
	if (bind_port(fd, &port))
	{
		socket_nonblock(fd);
		sock.data.ptp.id    = fd;
		sock.data.ptp.lport = (u16)port;
		id = add_socket(&sock);
	}
	if (!id)
	{
		closesocket(fd);
		return (int)SCE_NET_ADHOC_ERROR_PORT_NOT_AVAIL;
	}
	INFO_LOG(LOG_sceNet, "PTP socket %i is the host's %i, port %d", id, fd, port);
	return id;
}

int adhoc_ptp_listen(const SceNetEtherAddr *mac, int port, int size, int interval, int count, int backlog, int nonblocking)
{
	AdhocSocket sock;
	int fd, id;

	memset(&sock, 0, sizeof(sock));
	sock.type           = SOCK_PTP;
	sock.data.ptp.state = ADHOC_PTP_STATE_LISTEN;
	sock.data.ptp.laddr = *mac;
	if (serverHasRelay)
	{
		if (relay_disabled)
			return (int)ERROR_NET_NO_SPACE;
		sock.data.ptp.lport     = (u16)(port == 0 ? -(int)portOffset : port);
		sock.data.ptp.rcv_sb_cc = size;
		id = add_socket(&sock);
		if (!id)
			return (int)ERROR_NET_NO_SPACE;
		adhocSockets[id - 1]->data.ptp.id = RELAY_ID + id - 1;
		relay_handle(adhocSockets[id - 1]);
		return id;
	}

	sock.retry_interval = interval;
	sock.retry_count    = count;
	sock.nonblocking    = nonblocking;
	sock.buffer_size    = size;
	sock.isClient       = port == 0;
	if (port == 0)
		port = -(int)portOffset;
	fd = (int)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (fd == (int)INVALID_SOCKET)
		return (int)SCE_NET_ADHOC_ERROR_SOCKET_ID_NOT_AVAIL;
	set_stream_options(fd, size, interval, count);
	setSockTimeout(fd, SO_RCVTIMEO, interval);
	id = 0;
	if (bind_port(fd, &port) && listen(fd, backlog) == 0)
	{
		socket_nonblock(fd);
		sock.data.ptp.id    = fd;
		sock.data.ptp.lport = (u16)port;
		id = add_socket(&sock);
	}
	if (!id)
	{
		closesocket(fd);
		return (int)SCE_NET_ADHOC_ERROR_PORT_NOT_AVAIL;
	}
	INFO_LOG(LOG_sceNet, "PTP listener %i is the host's %i, port %d", id, fd, port);
	return id;
}

/* On a POSIX accept, returned socket may inherits properties from the listening socket, does PtpAccept also have similar
 * behavior? The ID, or 0 */
static int accepted(const AdhocSocket *listener, int fd, const struct sockaddr_in *from)
{
	struct sockaddr_in local;
	socklen_t size = sizeof(local);
	AdhocSocket sock;
	int id = 0;

	memset(&local, 0, sizeof(local));
	memset(&sock, 0, sizeof(sock));
	if (getsockname(fd, (struct sockaddr *)&local, &size) == 0 && resolveIP(from->sin_addr.s_addr, &sock.data.ptp.paddr))
	{
		sock.type           = SOCK_PTP;
		sock.nonblocking    = listener->nonblocking;
		sock.attemptCount   = 1; /* Used to differentiate between closed state of disconnected socket and not connected yet. */
		sock.retry_interval = listener->retry_interval;
		sock.retry_count    = listener->retry_count;
		sock.buffer_size    = listener->buffer_size;
		sock.isClient       = true;
		getLocalMac(&sock.data.ptp.laddr);
		sock.data.ptp.id    = fd;
		sock.data.ptp.lport = (u16)(ntohs(local.sin_port) - portOffset);
		sock.data.ptp.pport = (u16)(ntohs(from->sin_port) - portOffset);
		sock.data.ptp.state = ADHOC_PTP_STATE_ESTABLISHED;
		id = add_socket(&sock);
	}
	if (!id)
	{
		ERROR_LOG(LOG_sceNet, "PTP socket %i can't be accepted", fd);
		closesocket(fd);
		return 0;
	}
	set_stream_options(fd, sock.buffer_size, sock.retry_interval, sock.retry_count);
	socket_nonblock(fd);
	return id;
}

static int relay_accept(AdhocSocket *listener)
{
	void *handle = relay_handle(listener);
	void *stream;
	AdhocSocket sock;
	int port  = 0;
	int state = 0;
	int id;

	if (!handle)
		return 0;
	memset(&sock, 0, sizeof(sock));
	stream = adhocOverLink ? adhoclink_ptp_accept(handle, sock.data.ptp.paddr.data, &port) : ptp_accept(handle, (char *)sock.data.ptp.paddr.data, &port, &state);
	if (!stream)
	{
		if (state == AEMU_POSTOFFICE_CLIENT_SESSION_DEAD)
		{
			relay_failed();
			drop_handle(listener);
		}
		return 0;
	}
	relay_works();
	sock.type               = SOCK_PTP;
	sock.postofficeHandle   = stream;
	sock.data.ptp.laddr     = listener->data.ptp.laddr;
	sock.data.ptp.lport     = listener->data.ptp.lport;
	sock.data.ptp.pport     = (u16)port;
	sock.data.ptp.state     = ADHOC_PTP_STATE_ESTABLISHED;
	sock.data.ptp.rcv_sb_cc = listener->data.ptp.rcv_sb_cc;
	sock.data.ptp.snd_sb_cc = listener->data.ptp.snd_sb_cc;
	sock.data.ptp.id        = listener->data.ptp.id;
	id = add_socket(&sock);
	if (!id)
		PtpClose(stream);
	return id;
}

int adhoc_ptp_accept(int id, SceNetEtherAddr *mac, u16 *port, int *new_id)
{
	AdhocSocket *listener = adhocSockets[id - 1];

	if (serverHasRelay)
	{
		*new_id = relay_accept(listener);
		if (!*new_id)
			return ADHOC_AGAIN;
	}
	else
	{
		struct sockaddr_in from;
		socklen_t size = sizeof(from);
		int error      = 0;
		int ready      = IsSocketReady(listener->data.ptp.id, true, false, &error, 0);
		int fd;

		if (ready == 0)
			return ADHOC_AGAIN;
		memset(&from, 0, sizeof(from));
		fd = ready > 0 ? (int)accept(listener->data.ptp.id, (struct sockaddr *)&from, &size) : -1;
		if (fd < 0)
		{
			if (ready > 0)
				error = socket_errno;
			return would_block(error) ? ADHOC_AGAIN : ADHOC_FAILED;
		}
		*new_id = accepted(listener, fd, &from);
		if (!*new_id)
			return ADHOC_FAILED;
	}
	if (mac)
		*mac = adhocSockets[*new_id - 1]->data.ptp.paddr;
	if (port)
		*port = (u16)(adhocSockets[*new_id - 1]->data.ptp.pport - (serverHasRelay ? portOffset : 0));
	return ADHOC_DONE;
}

/* On Windows you can call connect again using the same socket after ECONNREFUSED/ETIMEDOUT/ENETUNREACH error, but on
 * non-Windows you'll need to recreate the socket first */
static void renew_stream(AdhocSocket *sock)
{
	struct linger now;
	int port = sock->data.ptp.lport;
	int fd;

	/* It doesn't wait for the other end. */
	memset(&now, 0, sizeof(now));
	now.l_onoff  = 1;
	now.l_linger = 0;
	setsockopt(sock->data.ptp.id, SOL_SOCKET, SO_LINGER, (const char *)&now, sizeof(now));
	closesocket(sock->data.ptp.id);
	sock->data.ptp.state = ADHOC_PTP_STATE_CLOSED;

	fd = (int)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	sock->data.ptp.id = fd;
	if (fd == (int)INVALID_SOCKET)
	{
		WARN_LOG(LOG_sceNet, "Failed to Recreate Socket (%i)", socket_errno);
		return;
	}
	set_stream_options(fd, sock->buffer_size, sock->retry_interval, sock->retry_count);
	setSockTimeout(fd, SO_SNDTIMEO, sock->retry_interval);
	if (bind_port(fd, &port))
		sock->data.ptp.lport = (u16)port;
	socket_nonblock(fd);
}

/* True once it is there. Over the link the stream asks again by itself until somebody listens. */
static bool relay_connect(AdhocSocket *sock)
{
	SceNetEtherAddr mac = sock->data.ptp.paddr;

	if (adhoc_stream_connected(sock) || relay_disabled)
		return !relay_disabled;
	if (sock->connecting)
		return false;
	fixGameMac(&mac);
	if (adhocOverLink)
		sock->connecting = adhoclink_ptp_connect(sock->data.ptp.lport, mac.data, sock->data.ptp.pport);
	else
	{
		struct aemu_post_office_sock_addr relay;
		int error;

		relay_address(&relay);
		sock->connecting = ptp_connect_v4(&relay, (const char *)sock->data.ptp.laddr.data, relay_port(sock->data.ptp.lport),
			(const char *)mac.data, relay_port(sock->data.ptp.pport), &error);
	}
	return false;
}

int adhoc_ptp_connect(int id, adhoc_target_t *to)
{
	AdhocSocket *sock = adhocSockets[id - 1];
	bool connected;
	int error = 0;

	memset(to, 0, sizeof(*to));
	to->mac  = sock->data.ptp.paddr;
	to->port = sock->data.ptp.pport;
	/* Some games (ie. PSP2) might try to talk to it's self, not sure if they talked through WAN or LAN when using public Adhoc
	 * Server tho */
	if (!resolveMAC(&sock->data.ptp.paddr, &to->ip, &to->offset))
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ADDR;

	/* NOTE: Based on what i read at stackoverflow, The First Non-blocking POSIX connect will always returns
	 * EAGAIN/EWOULDBLOCK because it returns without waiting for ACK/handshake, But GvG Next Plus is treating non-blocking
	 * PtpConnect just like blocking connect, May be on a real PSP the first non-blocking sceNetAdhocPtpConnect can be
	 * successfull? */
	if (serverHasRelay)
		connected = relay_connect(sock);
	else
	{
		struct sockaddr_in address;

		sent_to_sockaddr(&address, to);
		connected = connect(sock->data.ptp.id, (struct sockaddr *)&address, sizeof(address)) == 0;
		error     = connected ? 0 : socket_errno;
		connected = connected || error == EISCONN;
	}

	/* No connection could be made because the target device actively refused it (on Windows/Linux/Android), or no one
	 * listening on the remote address (on Linux/Android) thus should try to connect again later (treated similarly to
	 * ETIMEDOUT/ENETUNREACH). */
	if (!connected && !serverHasRelay && !connectInProgress(error))
	{
		ERROR_LOG(LOG_sceNet, "Socket Error (%i) connecting PTP socket %i", error, id);
		if (error != ECONNREFUSED)
			return (int)SCE_NET_ADHOC_ERROR_INVALID_ADDR;
		renew_stream(sock);
	}
	else
		sock->data.ptp.state = connected ? ADHOC_PTP_STATE_ESTABLISHED : ADHOC_PTP_STATE_SYN_SENT;
	sock->attemptCount++;
	sock->lastAttempt         = coretiming_us();
	sock->internalLastAttempt = sock->lastAttempt;
	/* It also stands for SCE_NET_ADHOC_ERROR_CONNECTION_REFUSED, to be more cross-platform, since there is no way to simulate
	 * that properly on Windows */
	return connected ? 0 : (int)SCE_NET_ADHOC_ERROR_WOULD_BLOCK;
}

int adhoc_ptp_connect_again(int id, const adhoc_target_t *to)
{
	AdhocSocket *sock = adhocSockets[id - 1];
	struct sockaddr_in address;
	socklen_t size = sizeof(address);
	bool connected;
	int error = 0;

	if (serverHasRelay)
	{
		if (sock->data.ptp.state == ADHOC_PTP_STATE_CLOSED)
			connected = relay_connect(sock);
		else
		{
			connected = adhoc_stream_connected(sock);
		}
		sock->data.ptp.state = connected ? ADHOC_PTP_STATE_ESTABLISHED : ADHOC_PTP_STATE_SYN_SENT;
		return connected ? ADHOC_DONE : ADHOC_AGAIN;
	}

	/* Try to connect again if the first attempt failed due to remote side was not listening yet (ie. ECONNREFUSED or
	 * ETIMEDOUT) */
	if (sock->data.ptp.state == ADHOC_PTP_STATE_CLOSED)
	{
		sent_to_sockaddr(&address, to);
		connected = connect(sock->data.ptp.id, (struct sockaddr *)&address, sizeof(address)) == 0;
		error     = connected ? 0 : socket_errno;
	}
	else
	{
		connected = IsSocketReady(sock->data.ptp.id, false, true, &error, 0) > 0;
		if (!connected && error == 0)
			error = EAGAIN;
	}
	/* Note: On Linux "select" can return > 0 (with SO_ERROR = 0) even when the connection is not accepted yet, thus need
	 * "getpeername" to ensure. It shouldn't failed if the connection has been established, but on Windows it may succeed even
	 * when "connect" is still in-progress and not accepted yet (ie. "Tales of VS" on Windows) */
	if (connected && getpeername(sock->data.ptp.id, (struct sockaddr *)&address, &size) == SOCKET_ERROR)
	{
		error     = socket_errno;
		connected = false;
	}

	if (connected || error == EISCONN)
	{
		sock->data.ptp.state = ADHOC_PTP_STATE_ESTABLISHED;
		INFO_LOG(LOG_sceNet, "PTP socket %i is connected", id);
		return ADHOC_DONE;
	}
	if (connectInProgress(error))
		sock->data.ptp.state = ADHOC_PTP_STATE_SYN_SENT;
	/* Only recreate the socket once per frame (just like most adhoc games that tried to PtpConnect once per frame when using
	 * non-blocking mode) */
	else if ((s64)(coretiming_us() - sock->internalLastAttempt) > 16666)
	{
		DEBUG_LOG(LOG_sceNet, "PTP socket %i has to be made again, error %i", id, error);
		renew_stream(sock);
		sock->internalLastAttempt = coretiming_us();
	}
	return ADHOC_AGAIN;
}

/* One that is connected on a thread still is ADHOC_AGAIN. */
static int relay_stream_result(AdhocSocket *sock, int result)
{
	if (result == AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK)
		return ADHOC_AGAIN;
	/* It is not necessarily a relay failure, could simply be the other side disconnecting. */
	if (result == AEMU_POSTOFFICE_CLIENT_SESSION_DEAD)
	{
		sock->data.ptp.state = ADHOC_PTP_STATE_CLOSED;
		return ADHOC_FAILED;
	}
	return ADHOC_DONE;
}

int adhoc_ptp_send(int id, const void *data, int *size)
{
	AdhocSocket *sock = adhocSockets[id - 1];
	int result;

	take_from_gpu(data, *size);
	if (serverHasRelay)
	{
		void *ptp = sock->postofficeHandle;

		if (relay_disabled)
			result = AEMU_POSTOFFICE_CLIENT_SESSION_DEAD;
		else if (!ptp)
			result = AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK;
		else
		{
			/* What isn't taken is up to the game. */
			result = adhocOverLink ? adhoclink_ptp_send(ptp, data, size) : ptp_send(ptp, (const char *)data, size);
		}
		result = relay_stream_result(sock, result);
	}
	else
	{
		const int sent  = (int)send(sock->data.ptp.id, (const char *)data, *size, MSG_NOSIGNAL);
		const int error = sent < 0 ? socket_errno : 0;

		if (sent > 0)
			*size = sent;
		else if (sent < 0 && stream_would_block(sock, error))
			return ADHOC_AGAIN;
		else
		{
			DEBUG_LOG(LOG_sceNet, "Socket Error (%i) sending to PTP socket %i", error, id);
			/* FIXME: Does Alerted Socket should be closed too? */
			sock->data.ptp.state = ADHOC_PTP_STATE_CLOSED;
			return ADHOC_FAILED;
		}
		result = ADHOC_DONE;
	}
	if (result == ADHOC_DONE && sock->data.ptp.state == ADHOC_PTP_STATE_SYN_SENT)
		sock->data.ptp.state = ADHOC_PTP_STATE_ESTABLISHED;
	return result;
}

int adhoc_ptp_recv(int id, void *data, int *size)
{
	AdhocSocket *sock = adhocSockets[id - 1];
	int got, error;

	take_from_gpu(data, *size);
	if (serverHasRelay)
	{
		void *ptp = sock->postofficeHandle;
		int result, room = *size;

		if (relay_disabled)
			result = AEMU_POSTOFFICE_CLIENT_SESSION_DEAD;
		else if (!ptp)
			result = AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK;
		else
			result = adhocOverLink ? adhoclink_ptp_recv(ptp, data, &room) : ptp_recv(ptp, (char *)data, &room);
		result = relay_stream_result(sock, result);
		if (result == ADHOC_DONE)
			*size = room;
		return result;
	}

	/* May received 0 bytes when the remote peer already closed the connection. */
	got   = (int)recv(sock->data.ptp.id, (char *)data, MAX(*size, 0), MSG_NOSIGNAL);
	error = got < 0 ? socket_errno : 0;
	if (got > 0)
	{
		*size = got;
		heard_of(&sock->data.ptp.paddr);
		if (sock->data.ptp.state == ADHOC_PTP_STATE_SYN_SENT)
			sock->data.ptp.state = ADHOC_PTP_STATE_ESTABLISHED;
		return ADHOC_DONE;
	}
	if (got < 0 && stream_would_block(sock, error))
		return ADHOC_AGAIN;
	DEBUG_LOG(LOG_sceNet, "PTP socket %i has ended (%i)", id, error);
	sock->data.ptp.state = ADHOC_PTP_STATE_CLOSED;
	return ADHOC_FAILED;
}

/* There are two ways to flush, you can either set TCP_NODELAY to 1 or TCP_CORK to 0. The relay's client has no delay. */
int adhoc_ptp_flush(int id)
{
	const int fd = adhocSockets[id - 1]->data.ptp.id;
	int before, sent, error;

	if (serverHasRelay)
		return ADHOC_DONE;
	before = getSockNoDelay(fd);
	setSockNoDelay(fd, 1);
	/* Do we need to trigger this at all or is it automatically flushed? */
	sent  = (int)send(fd, "", 0, MSG_NOSIGNAL);
	error = sent < 0 ? socket_errno : 0;
	setSockNoDelay(fd, before);
	return sent >= 0 ? ADHOC_DONE : would_block(error) ? ADHOC_AGAIN : ADHOC_FAILED;
}

/* GvG Next Plus relies on GetPtpStat to determine if Connection has been Established or not, but should not be updated too
 * long for GvG to work, and should not be updated too fast(need to be 1 frame after PollSocket checking for
 * ADHOC_EV_CONNECT) for Bleach Heat the Soul 7 to work properly. */
void adhoc_ptp_update(int id)
{
	AdhocSocket *sock = adhocSockets[id - 1];
	const int fd      = sock->data.ptp.id;

	if ((sock->data.ptp.state == ADHOC_PTP_STATE_SYN_SENT || sock->data.ptp.state == ADHOC_PTP_STATE_SYN_RCVD) && (s64)(coretiming_us() - sock->lastAttempt) > 33333)
	{
		struct sockaddr_in peer;
		socklen_t size = sizeof(peer);

		/* FIXME: May be we should poll all of them together on a single poll call instead of each socket separately? */
		if (serverHasRelay ? sock->postofficeHandle != NULL : IsSocketReady(fd, true, true, NULL, 0) > 0
			&& getpeername(fd, (struct sockaddr *)&peer, &size) != SOCKET_ERROR)
			sock->data.ptp.state = ADHOC_PTP_STATE_ESTABLISHED;
	}

	if (serverHasRelay)
	{
		void *ptp       = sock->postofficeHandle;
		const int there = !ptp ? 0 : adhocOverLink ? adhoclink_ptp_buffered(ptp) : ptp_peek_next_size(ptp);

		sock->data.ptp.rcv_sb_cc = MAX(there, 0);
		return;
	}
	/* It seems real PSP respecting the socket buffer size arg, so we may need to cap the value to the buffer size arg since we
	 * use larger buffer */
	sock->data.ptp.rcv_sb_cc = MIN((u32)getAvailToRecv(fd), sock->buffer_size);
	/* There might be a possibility for the data to be taken by the OS, thus FIONREAD returns 0, but can be Received */
	if (sock->data.ptp.rcv_sb_cc == 0 && peek_buffer)
	{
		const int got = (int)recv(fd, peek_buffer, MIN((u32)PEEK_BYTES, sock->buffer_size), MSG_PEEK | MSG_NOSIGNAL);

		if (got > 0)
			sock->data.ptp.rcv_sb_cc = got;
	}
}

/* --- polling --- */

/* Over a relay */
bool adhoc_can_recv(int id)
{
	AdhocSocket *sock = adhocSockets[id - 1];
	void *handle;
	int there;

	if (sock->type == SOCK_PTP && !is_listener(sock))
	{
		handle = sock->postofficeHandle;
		return sock->data.ptp.state == ADHOC_PTP_STATE_ESTABLISHED && handle && (adhocOverLink ? adhoclink_ptp_buffered(handle) : ptp_peek_next_size(handle)) > 0;
	}
	handle = relay_handle(sock);
	if (!handle)
		return false;
	if (sock->type == SOCK_PDP)
		there = adhocOverLink ? adhoclink_pdp_buffered(handle) : pdp_buffered_data_size(handle);
	else
		there = adhocOverLink ? adhoclink_ptp_has_request(handle) : ptp_listen_has_request(handle);
	if (there == AEMU_POSTOFFICE_CLIENT_SESSION_DEAD)
		drop_handle(sock);
	return there > 0;
}

bool adhoc_can_send(int id)
{
	AdhocSocket *sock = adhocSockets[id - 1];
	void *handle;

	if (sock->type == SOCK_PTP)
	{
		handle = sock->postofficeHandle;
		if (sock->data.ptp.state != ADHOC_PTP_STATE_ESTABLISHED || !handle)
			return false;
		if (adhocOverLink)
			return !adhoclink_ptp_is_dead(handle) && adhoclink_ptp_can_send(handle);
		return ptp_can_send(handle);
	}
	handle = relay_handle(sock);
	if (!handle || adhocOverLink)
		return handle != NULL;
	return pdp_can_send(handle);
}

int adhoc_poll(SceNetAdhocPollSd *sockets, int count)
{
	fd_set reads, writes, errors;
	struct timeval at_once;
	int most     = -1;
	int affected = 0;
	int i;

	FD_ZERO(&reads);
	FD_ZERO(&writes);
	FD_ZERO(&errors);
	for (i = 0; i < count && !serverHasRelay; i++)
	{
		const AdhocSocket *sock = adhoc_socket(sockets[i].id);
		const int fd            = !sock ? -1 : sock->type == SOCK_PTP ? sock->data.ptp.id : sock->data.pdp.id;

#if !PPSSPP_PLATFORM(WINDOWS)
		if (fd >= FD_SETSIZE)
			continue;
#endif
		if (fd < 0)
			continue;
		if (fd > most)
			most = fd;
		FD_SET((SOCKET)fd, &reads);
		FD_SET((SOCKET)fd, &writes);
		FD_SET((SOCKET)fd, &errors);
	}
	/* WSAPoll only available for Vista or newer, so we'll use an alternative way for XP */
	at_once.tv_sec  = 0;
	at_once.tv_usec = 0;
	if (!serverHasRelay && most >= 0 && select(most + 1, &reads, &writes, &errors, &at_once) < 0)
		return (int)SCE_NET_ADHOC_ERROR_EXCEPTION_EVENT;

	for (i = 0; i < count; i++)
	{
		AdhocSocket *sock = adhoc_socket(sockets[i].id);
		const s32 events  = sockets[i].events;
		s32 found         = 0;
		int fd;

		if (!sock)
		{
			sockets[i].revents = ADHOC_EV_INVALID;
			affected++;
			continue;
		}
		fd = sock->type == SOCK_PTP ? sock->data.ptp.id : sock->data.pdp.id;
		if ((events & ADHOC_EV_RECV) && (serverHasRelay ? adhoc_can_recv(sockets[i].id) : FD_ISSET(fd, &reads) != 0))
			found |= ADHOC_EV_RECV;
		if ((events & ADHOC_EV_SEND) && (serverHasRelay ? adhoc_can_send(sockets[i].id) : FD_ISSET(fd, &writes) != 0))
			found |= ADHOC_EV_SEND;
		if (!serverHasRelay && sock->alerted_flags)
			found |= ADHOC_EV_ALERT & events;

		if (sock->type == SOCK_PTP)
		{
			const int state = sock->data.ptp.state;

			/* FIXME: Should we also make use "retry_interval" for ADHOC_EV_ACCEPT, similar to ADHOC_EV_CONNECT ? */
			if ((events & ADHOC_EV_ACCEPT) && state == ADHOC_PTP_STATE_LISTEN)
			{
				if (serverHasRelay ? adhoc_can_recv(sockets[i].id) : FD_ISSET(fd, &reads) != 0)
					found |= ADHOC_EV_ACCEPT;
			}
			/* Fate Unlimited Codes and Carnage Heart EXA relies on AdhocPollSocket in order to retry a failed PtpConnect, but the
			 * interval must not be too long (about 1 frame before state became Established by GetPtpStat) for Bleach Heat the Soul 7
			 * to work properly. */
			else if ((events & ADHOC_EV_CONNECT) && ((state == ADHOC_PTP_STATE_CLOSED && sock->attemptCount == 0)
				|| (state == ADHOC_PTP_STATE_SYN_SENT && (s64)(coretiming_us() - sock->lastAttempt) > 1000)))
				found |= ADHOC_EV_CONNECT;
			/* Regardless of events, similar to POLLHUP on posix poll: remote peer has closed the socket */
			if (state == ADHOC_PTP_STATE_CLOSED && sock->attemptCount > 0)
				found |= ADHOC_EV_DISCONNECT;
		}
		sockets[i].revents = found;
		if (sock->flags & ADHOC_F_ALERTPOLL)
		{
			sock->alerted_flags |= ADHOC_F_ALERTPOLL;
			return (int)SCE_NET_ADHOC_ERROR_SOCKET_ALERTED;
		}
		if (found)
			affected++;
	}
	return affected;
}
