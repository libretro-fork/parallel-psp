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

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/msvc.h>
#include <compat/strl.h>
#include <net/net_socket.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <retro_spsc.h>
#include <rthreads/rthreads.h>

#include "Common/HostClock.h"
#include "Common/LogC.h"
#include "Common/Net/NetWait.h"
#include "Common/Net/Resolve.h"
#include "Common/System/OSD.h"
#include "Common/Thread/ThreadUtil.h"
#include "Core/ConfigC.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/GameMode.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/NetAdhocCommon.h"
#include "Core/HLE/SystemParam.h"
#include "Core/HLE/adhoc_link.h"
#include "Core/HLE/proAdhoc.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceNetInet.h"
#include "Core/Instance.h"
#include "ext/aemu_postoffice_client/postoffice_client.h"

/* What comes from the server: the opcode, and behind it, not aligned:
 *	CONNECT        the name of who joined, its MAC and IP address
 *	DISCONNECT     the IP address of who left
 *	SCAN           the name of a group, and the MAC address of its founder
 *	CONNECT_BSSID  that of the founder of the group that was joined
 *	CHAT           a message, and the name of who said it */
#define OPCODE_PING          0
#define OPCODE_SCAN_COMPLETE 5
#define OPCODE_CONNECT_BSSID 6
#define OPCODE_CHAT          7

#define MESSAGE_LEN          64
#define CONNECT_SIZE         (1 + ADHOCCTL_NICKNAME_LEN + ETHER_ADDR_LEN + 4)
#define DISCONNECT_SIZE      (1 + 4)
#define SCAN_SIZE            (1 + ADHOCCTL_GROUPNAME_LEN + ETHER_ADDR_LEN)
#define BSSID_SIZE           (1 + ETHER_ADDR_LEN)
#define CHAT_SIZE            (1 + MESSAGE_LEN + ADHOCCTL_NICKNAME_LEN)
#define PACKET_MOST          CHAT_SIZE
#define LOGIN_SIZE           (1 + ETHER_ADDR_LEN + ADHOCCTL_NICKNAME_LEN + PRODUCT_CODE_LENGTH)

/* Older headers for Windows don't have them. */
#if PPSSPP_PLATFORM(WINDOWS)
#ifndef TCP_KEEPALIVE
#define TCP_KEEPALIVE 3
#endif
#ifndef TCP_MAXSEG
#define TCP_MAXSEG 4
#endif
#ifndef TCP_KEEPCNT
#define TCP_KEEPCNT 16
#endif
#ifndef TCP_KEEPINTVL
#define TCP_KEEPINTVL 17
#endif
#endif
/* TCP_KEEPIDLE on Linux is equivalent to TCP_KEEPALIVE on macOS */
#if !defined(TCP_KEEPIDLE) && !PPSSPP_PLATFORM(SWITCH)
#define TCP_KEEPIDLE TCP_KEEPALIVE
#endif

/* What the friend finder has to say. The thread only talks to the server: everything it learns is applied by
 * FriendFinderProcess(), so the game's state is only ever touched on the emulation thread. */
enum
{
	NEWS_RESOLVED,             /* the server's address */
	NEWS_CONNECTED,
	NEWS_LOGIN_FAILED,
	NEWS_DISCONNECTED,         /* the socket's error */
	NEWS_PACKET                /* what came from the server */
};

typedef struct
{
	int type;
	int size;                  /* of what follows */
} news_t;

/* The address of the server. The host's lookups can take long and can't be stopped, so each has a thread
 * that the friend finder doesn't wait for when it is to stop. */
typedef struct lookup
{
	struct lookup *next;
	sthread_t *thread;
	retro_atomic_int_t done;
	struct addrinfo *found;
	char name[256];
} lookup_t;

/* There are always a few of those that are no packets on the way at most. */
#define NEWS_BYTES     0x8000
#define NEWS_RESERVED  0x400

typedef struct
{
	sthread_t *thread;
	retro_atomic_int_t running;
	wake_socket_t wake;
	bool can_wake;             /* Made once before the first start and kept, so a wake never races a free. */
	/* The thread opens it. The emulation thread sends on it, and closes it once the thread has ended. */
	retro_atomic_int_t sock;
	char server[256];          /* empty for none */
	lookup_t *lookup;          /* of the thread, and of the emulation thread once that has ended */
	lookup_t *old_lookups;     /* not over yet when the finder was stopped */
	/* The emulation thread fills it in and sets the flag, and the thread clears that. */
	retro_atomic_int_t login_there;
	u8 login[LOGIN_SIZE];
	struct sockaddr_in login_from;
	bool login_pending;        /* its answer hasn't been applied yet */
	retro_spsc_t news;
} finder_t;

SceNetAdhocctlParameter parameter;
SceNetAdhocctlAdhocId product_code;
u16 portOffset;
u32 minSocketTimeoutUS;
bool isLocalServer;
struct sockaddr_in g_adhocServerIP;
struct sockaddr_in g_localhostIP;
int defaultWlanChannel = PSP_SYSTEMPARAM_ADHOC_CHANNEL_11; /* Don't put 0(Auto) here, it needed to be a valid/actual channel number */
u32 fakePoolSize;
u64 adhocctlStartTime;
bool isAdhocctlNeedLogin;
bool isAdhocctlBusy;
int adhocctlState       = ADHOCCTL_STATE_DISCONNECTED;
int adhocctlCurrentMode = ADHOCCTL_MODE_NONE;
int adhocConnectionType = ADHOC_CONNECT;
AdhocSocket *adhocSockets[MAX_SOCKET];
int gameModeSocket      = (int)INVALID_SOCKET;
int gameModeBuffSize;
u8 *gameModeBuffer;

SceNetAdhocctlPeerInfo *friends;
SceNetAdhocctlScanInfo *networks;
SceNetAdhocctlScanInfo *newnetworks;

static finder_t finder = { NULL, 0, { -1 }, false, (int)INVALID_SOCKET };
static int after_call;

/* --- addresses --- */

bool isMacMatch(const SceNetEtherAddr *a, const SceNetEtherAddr *b)
{
	return memcmp(a->data + 1, b->data + 1, ETHER_ADDR_LEN - 1) == 0;
}

bool isLocalMAC(const SceNetEtherAddr *mac)
{
	SceNetEtherAddr local;

	getLocalMac(&local);
	return isMacMatch(mac, &local);
}

bool isZeroMAC(const SceNetEtherAddr *mac)
{
	static const u8 zero[ETHER_ADDR_LEN];

	return memcmp(mac->data, zero, ETHER_ADDR_LEN) == 0;
}

bool isBroadcastMAC(const SceNetEtherAddr *mac)
{
	static const u8 all[ETHER_ADDR_LEN] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

	return memcmp(mac->data, all, ETHER_ADDR_LEN) == 0;
}

static int hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	c = (char)(c | 0x20);
	return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* One or two digits for each byte */
static bool parse_mac(const char *text, u8 *mac)
{
	int i;

	for (i = 0; i < ETHER_ADDR_LEN; i++)
	{
		int value = hex_digit(*text);

		if (value < 0)
			return false;
		text++;
		if (hex_digit(*text) >= 0)
			value = value * 16 + hex_digit(*text++);
		if (i < ETHER_ADDR_LEN - 1 && *text++ != ':')
			return false;
		mac[i] = (u8)value;
	}
	return true;
}

void getLocalMac(SceNetEtherAddr *mac)
{
	if (PPSSPP_ID > 1)
	{
		memset(mac->data, PPSSPP_ID, ETHER_ADDR_LEN);
		/* Making sure the 1st 2-bits on the 1st byte of OUI are zero to prevent issue with some games (ie. Gran
		 * Turismo) */
		mac->data[0] &= 0xfc;
	}
	else if (!parse_mac(config_mac_address(), mac->data))
	{
		ERROR_LOG(LOG_sceNet, "Error parsing mac address %s", config_mac_address());
		memset(mac->data, 0, ETHER_ADDR_LEN);
	}
}

void net_local_mac(u8 mac[6])
{
	SceNetEtherAddr local;

	getLocalMac(&local);
	memcpy(mac, local.data, ETHER_ADDR_LEN);
}

void fixGameMac(SceNetEtherAddr *mac)
{
	const SceNetAdhocctlPeerInfo *peer;
	SceNetEtherAddr local;

	getLocalMac(&local);
	peer = isMacMatch(&local, mac) ? NULL : findFriend(mac);
	if (peer)
		*mac = peer->mac_addr;
	else if (isMacMatch(&local, mac))
		*mac = local;
}

bool resolveIP(u32 ip, SceNetEtherAddr *mac)
{
	const SceNetAdhocctlPeerInfo *peer;
	struct sockaddr_in local;

	memset(&local, 0, sizeof(local));
	getLocalIp(&local);
	if (ip == local.sin_addr.s_addr || ip == g_localhostIP.sin_addr.s_addr)
	{
		getLocalMac(mac);
		return true;
	}
	for (peer = friends; peer; peer = peer->next)
		if (peer->ip_addr == ip)
		{
			*mac = peer->mac_addr;
			return true;
		}
	return false;
}

bool resolveMAC(const SceNetEtherAddr *mac, u32 *ip, u16 *offset)
{
	const SceNetAdhocctlPeerInfo *peer;

	if (isLocalMAC(mac))
	{
		struct sockaddr_in local;

		memset(&local, 0, sizeof(local));
		getLocalIp(&local);
		*ip = local.sin_addr.s_addr;
		if (offset)
			*offset = portOffset;
		return true;
	}
	peer = findFriend(mac);
	if (!peer)
		return false;
	*ip = peer->ip_addr;
	if (offset)
		*offset = peer->port_offset;
	return true;
}

static bool is_loopback(u32 ip)
{
	return ((const u8 *)&ip)[0] == 127;
}

const char *ip_text(u32 ip, char *text)
{
	const u8 *b = (const u8 *)&ip;

	if (b[0] == 10 || b[0] == 127 || (b[0] == 192 && b[1] == 168) || (b[0] == 172 && (b[1] & 0xF0) == 16) || (b[0] == 169 && b[1] == 254))
		snprintf(text, 16, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
	else
		snprintf(text, 16, "%u.%u.xx.%u", b[0], b[1], b[3]);
	return text;
}

int getLocalIp(struct sockaddr_in *address)
{
	if (isLocalServer)
	{
		address->sin_addr = g_localhostIP.sin_addr;
		return 0;
	}

#if !PPSSPP_PLATFORM(SWITCH)
	if (MetaSocket() != (int)INVALID_SOCKET)
	{
		struct sockaddr_in local;
		socklen_t size = sizeof(local);

		memset(&local, 0, sizeof(local));
		/* Note: Sometimes metasocket still contains a valid socket fd right after failed to connect to AdhocServer on a
		 * different thread, thus ended with 0.0.0.0 here */
		if (getsockname(MetaSocket(), (struct sockaddr *)&local, &size) != SOCKET_ERROR && local.sin_addr.s_addr != 0)
		{
			address->sin_addr = local.sin_addr;
			return 0;
		}
	}
#endif

/* Fallback if not connected to AdhocServer
 * getifaddrs first appeared in glibc 2.3, On Android officially supported since __ANDROID_API__ >= 24 */
#if (defined(_IFADDRS_H_) || (__GLIBC__ > 2) || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 3) || (__ANDROID_API__ >= 24))
	{
		struct ifaddrs *all = NULL;
		const struct ifaddrs *a;

		getifaddrs(&all);
		if (all)
		{
			/* The first that isn't 127.0.0.1, or that */
			for (a = all; a; a = a->ifa_next)
			{
				if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET)
					continue;
				memcpy(&address->sin_addr, &((const struct sockaddr_in *)a->ifa_addr)->sin_addr, sizeof(address->sin_addr));
				if (address->sin_addr.s_addr != htonl(0x7F000001))
					break;
			}
			freeifaddrs(all);
			return 0;
		}
	}
#else
	{
		/* Google's DNS server doesn't need to be reachable, the host only has to say which way it would go. */
		const int fd = (int)socket(AF_INET, SOCK_DGRAM, 0);

		if (fd != SOCKET_ERROR)
		{
			struct sockaddr_in there;
			struct sockaddr_in local;
			socklen_t size = sizeof(local);
			bool known;

			memset(&there, 0, sizeof(there));
			memset(&local, 0, sizeof(local));
			there.sin_family      = AF_INET;
			there.sin_addr.s_addr = htonl(0x08080808);
			there.sin_port        = htons(53);
			known = connect(fd, (struct sockaddr *)&there, sizeof(there)) != SOCKET_ERROR
				&& getsockname(fd, (struct sockaddr *)&local, &size) != SOCKET_ERROR;
			closesocket(fd);
			if (known)
			{
				address->sin_addr = local.sin_addr;
				return 0;
			}
		}
	}
#endif
	return -1;
}

bool adhoc_server_is_local(void)
{
	return isLocalServer;
}

bool adhoc_server_enabled(void)
{
	return config_adhoc_server_enabled();
}

bool adhoc_local_ip(u32 *ip)
{
	struct sockaddr_in local;

	memset(&local, 0, sizeof(local));
	if (getLocalIp(&local) != 0)
		return false;
	*ip = local.sin_addr.s_addr;
	return true;
}

bool validNetworkName(const char *name)
{
	int i;

	for (i = 0; name && i < ADHOCCTL_GROUPNAME_LEN && name[i]; i++)
		if (!((name[i] >= '0' && name[i] <= '9') || (name[i] >= 'A' && name[i] <= 'Z') || (name[i] >= 'a' && name[i] <= 'z')))
			return false;
	return true;
}

/* --- other consoles --- */

SceNetAdhocctlPeerInfo *findFriend(const SceNetEtherAddr *mac)
{
	SceNetAdhocctlPeerInfo *peer = mac ? friends : NULL;

	while (peer && !isMacMatch(&peer->mac_addr, mac))
		peer = peer->next;
	return peer;
}

static SceNetAdhocctlPeerInfo *find_friend_by_ip(u32 ip)
{
	SceNetAdhocctlPeerInfo *peer = friends;

	while (peer && peer->ip_addr != ip)
		peer = peer->next;
	return peer;
}

static void add_friend(const char *name, const SceNetEtherAddr *mac, u32 ip)
{
	SceNetAdhocctlPeerInfo *peer = findFriend(mac);

	if (!peer)
	{
		peer = (SceNetAdhocctlPeerInfo *)calloc(1, sizeof(*peer));
		if (!peer)
			return;
		peer->next = friends;
		friends    = peer;
	}
	memcpy(peer->nickname.data, name, ADHOCCTL_NICKNAME_LEN);
	peer->nickname.data[ADHOCCTL_NICKNAME_LEN - 1] = 0;
	peer->mac_addr    = *mac;
	peer->ip_addr     = ip;
	peer->port_offset = portOffset;
	peer->last_recv   = coretiming_us();
}

int count_active_friends(void)
{
	const SceNetAdhocctlPeerInfo *peer;
	int count = 0;

	for (peer = friends; peer; peer = peer->next)
		if (peer->last_recv != 0)
			count++;
	return count;
}

void friends_time_out(void)
{
	SceNetAdhocctlPeerInfo *peer;

	for (peer = friends; peer; peer = peer->next)
		peer->last_recv = 0;
}

void friends_free(void)
{
	while (friends)
	{
		SceNetAdhocctlPeerInfo *next = friends->next;

		free(friends);
		friends = next;
	}
}

int getNicknameCount(const char *nickname)
{
	const SceNetAdhocctlPeerInfo *peer;
	int count = strncmp((const char *)parameter.nickname.data, nickname, ADHOCCTL_NICKNAME_LEN) == 0;

	for (peer = friends; peer; peer = peer->next)
		if (peer->last_recv != 0 && strncmp((const char *)peer->nickname.data, nickname, ADHOCCTL_NICKNAME_LEN) == 0)
			count++;
	return count;
}

/* Does skipping timed out friends cause desync when players move group at the time an MP game started? */
int adhoc_peers(u32 *ips, int most)
{
	const SceNetAdhocctlPeerInfo *peer;
	int count = 0;

	for (peer = friends; peer && count < most; peer = peer->next)
		if (peer->last_recv != 0)
			ips[count++] = peer->ip_addr;
	return count;
}

int count_networks(void)
{
	const SceNetAdhocctlScanInfo *group;
	int count = 0;

	for (group = networks; group; group = group->next)
		count++;
	return count;
}

static void free_groups(SceNetAdhocctlScanInfo **list)
{
	while (*list)
	{
		SceNetAdhocctlScanInfo *next = (*list)->next;

		free(*list);
		*list = next;
	}
}

void networks_free(bool new_too)
{
	free_groups(&networks);
	if (new_too)
		free_groups(&newnetworks);
}

/* --- sockets --- */

bool isPDPPortInUse(u16 port)
{
	int i;

	for (i = 0; i < MAX_SOCKET; i++)
	{
		const AdhocSocket *sock = adhocSockets[i];

		if (sock && sock->type == SOCK_PDP && sock->data.pdp.lport == port)
			return true;
	}
	return false;
}

/* It's allowed to Listen and Open the same PTP port, But it's not allowed to Listen or Open the same PTP port twice
 * (unless destination mac or port are different). */
bool isPTPPortInUse(u16 port, bool listening, const SceNetEtherAddr *peer, u16 peer_port)
{
	int i;

	for (i = 0; i < MAX_SOCKET; i++)
	{
		const AdhocSocket *sock = adhocSockets[i];

		if (!sock || sock->type != SOCK_PTP || sock->data.ptp.lport != port || (sock->data.ptp.state == ADHOC_PTP_STATE_LISTEN) != listening)
			continue;
		if (listening || (sock->data.ptp.pport == peer_port && peer && isMacMatch(&sock->data.ptp.paddr, peer)))
			return true;
	}
	return false;
}

int count_sockets(int type)
{
	int count = 0;
	int i;

	for (i = 0; i < MAX_SOCKET; i++)
		if (adhocSockets[i] && adhocSockets[i]->type == type)
			count++;
	return count;
}

void deleteAllAdhocSockets(void)
{
	int i;

	for (i = 0; i < MAX_SOCKET; i++)
	{
		AdhocSocket *sock = adhocSockets[i];

		if (!sock)
			continue;
		if (serverHasRelay)
		{
			if (sock->type == SOCK_PTP)
				adhoc_stream_give_up(sock);
			if (sock->postofficeHandle)
			{
				if (sock->type != SOCK_PTP)
					PdpDelete(sock->postofficeHandle);
				else if (sock->data.ptp.state == ADHOC_PTP_STATE_LISTEN)
					PtpListenClose(sock->postofficeHandle);
				else
					PtpClose(sock->postofficeHandle);
			}
		}
		else
		{
			const int fd = sock->type == SOCK_PTP ? sock->data.ptp.id : sock->type == SOCK_PDP ? sock->data.pdp.id : -1;

			if (fd > 0)
			{
				shutdown(fd, SD_RECEIVE);
				closesocket(fd);
			}
		}
		free(sock);
		adhocSockets[i] = NULL;
	}
}

void deleteAllGMB(void)
{
	if (gameModeBuffer)
	{
		free(gameModeBuffer);
		gameModeBuffer   = NULL;
		gameModeBuffSize = 0;
	}
	gamemode_clear();
}

bool adhoc_stream_connected(AdhocSocket *sock)
{
	if (!sock->connecting)
		return sock->postofficeHandle != NULL;
	if (adhocOverLink)
	{
		if (!adhoclink_ptp_connected(sock->connecting))
			return false;
	}
	else
	{
		const int state = aemu_post_office_state(sock->connecting);

		if (state == AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK)
			return false;
		/* It says nothing of the relay: it could be the other console that doesn't take it. */
		if (state != AEMU_POSTOFFICE_CLIENT_OK)
		{
			adhoc_stream_give_up(sock);
			return false;
		}
	}
	sock->postofficeHandle = sock->connecting;
	sock->connecting       = NULL;
	return true;
}

void adhoc_stream_give_up(AdhocSocket *sock)
{
	if (sock->connecting)
		PtpClose(sock->connecting);
	sock->connecting = NULL;
}

int IsSocketReady(int fd, bool for_read, bool for_write, int *error, int timeout_us)
{
	fd_set reads;
	fd_set writes;
	struct timeval timeout;
	int ready;

	if (error)
		*error = EBADF;
	if (fd < 0)
		return SOCKET_ERROR;
#if !PPSSPP_PLATFORM(WINDOWS)
	if (fd >= FD_SETSIZE)
		return SOCKET_ERROR;
#endif
	FD_ZERO(&reads);
	FD_ZERO(&writes);
	if (for_read)
		FD_SET((SOCKET)fd, &reads);
	if (for_write)
		FD_SET((SOCKET)fd, &writes);
	timeout.tv_sec  = timeout_us / 1000000;
	timeout.tv_usec = timeout_us % 1000000;
	/* Note: select will flags an unconnected TCP socket (ie. a freshly created socket without connecting first, or when
	 * connect failed with ECONNREFUSED on linux) as writeable/readable, thus can't be used to tell whether the connection
	 * has established or not. */
	ready = select(fd + 1, for_read ? &reads : NULL, for_write ? &writes : NULL, NULL, &timeout);
	if (error)
		*error = ready < 0 ? socket_errno : 0;
	return ready;
}

int getLocalPort(int fd)
{
	struct sockaddr_in local;
	socklen_t size = sizeof(local);

	memset(&local, 0, sizeof(local));
	getsockname(fd, (struct sockaddr *)&local, &size);
	return ntohs(local.sin_port);
}

/* Note: FIONREAD may have different behavior depends on the platform, according to
 * https://stackoverflow.com/questions/9278189/how-do-i-get-amount-of-queued-data-for-udp-socket/9296481#9296481
 * TODO: May need to filter out packets from an IP that can't be translated to MAC address
 * TODO: Cap number of bytes of full DGRAM message(s) up to buffer size, but may cause Warriors Orochi 2 to get FPS
 * drops */
int getAvailToRecv(int fd)
{
#if PPSSPP_PLATFORM(WINDOWS)
	u_long count = 0;

	return ioctlsocket(fd, FIONREAD, &count) < 0 ? 0 : (int)count;
#else
	int count = 0;

	return ioctl(fd, FIONREAD, &count) < 0 ? 0 : count;
#endif
}

/* FIXME: The minimum (doubled) value for SO_RCVBUF is 256 ? (2048+MTU+padding on newer OS? TCP_SKB_MIN_TRUESIZE), and
 * for SO_SNDBUF 2048 ? (twice the minimum of SO_RCVBUF on newer OS? TCP_SKB_MIN_TRUESIZE * 2) */
int setSockBufferSize(int fd, int opt, int size)
{
	int value = MAX(size, opt == SO_RCVBUF ? 128 : 1024);

	return setsockopt(fd, SOL_SOCKET, opt, (const char *)&value, sizeof(value));
}

int setSockMSS(int fd, int size)
{
	return setsockopt(fd, IPPROTO_TCP, TCP_MAXSEG, (const char *)&size, sizeof(size));
}

int setSockTimeout(int fd, int opt, unsigned long usec)
{
#if PPSSPP_PLATFORM(WINDOWS)
	unsigned long value;
#else
	struct timeval value;
#endif

	/* Override timeout for high latency multiplayer */
	if (usec > 0 && usec < minSocketTimeoutUS)
		usec = minSocketTimeoutUS;
#if PPSSPP_PLATFORM(WINDOWS)
	/* Since there are games that use 100 usec timeout, we should set it to minimum value on Windows (1 msec) instead of
	 * using 0 (0 = indefinitely timeout) */
	value = usec > 0 && usec < 1000 ? 1 : usec / 1000;
#else
	value.tv_sec  = (long)usec / 1000000L;
	value.tv_usec = (long)usec % 1000000L;
#endif
	return setsockopt(fd, SOL_SOCKET, opt, (const char *)&value, sizeof(value));
}

int getSockNoDelay(int fd)
{
	int value      = 0;
	socklen_t size = sizeof(value);

	getsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (char *)&value, &size);
	return value;
}

/* Disables Nagle Algo, and the delay of ACKs where that can be */
int setSockNoDelay(int fd, int on)
{
#if defined(TCP_QUICKACK)
	setsockopt(fd, IPPROTO_TCP, TCP_QUICKACK, (const char *)&on, sizeof(on));
#elif PPSSPP_PLATFORM(WINDOWS)
#if !defined(SIO_TCP_SET_ACK_FREQUENCY)
#define SIO_TCP_SET_ACK_FREQUENCY _WSAIOW(IOC_VENDOR, 23)
#endif
	int frequency = on ? 1 : 2; /* can be 1..255, default is 2 (delayed 200ms) */
	DWORD bytes   = 0;

	WSAIoctl(fd, SIO_TCP_SET_ACK_FREQUENCY, &frequency, sizeof(frequency), NULL, 0, &bytes, NULL, NULL);
#endif
	return setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof(on));
}

/* Note: Linux might have SO_NOSIGPIPE defined too, but using it on setsockopt will result to EINVAL error */
int setSockNoSIGPIPE(int fd, int on)
{
#if defined(SO_NOSIGPIPE)
	return setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&on, sizeof(on));
#else
	(void)fd;
	(void)on;
	return -1;
#endif
}

int setSockReuseAddrPort(int fd)
{
	const int on = 1;

	/* Should we set SO_BROADCAST too for SO_REUSEADDR to works like SO_REUSEPORT ? */
#if defined(SO_REUSEPORT)
	setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, (const char *)&on, sizeof(on));
#endif
	return setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof(on));
}

/* On Windows: Connection Reset error on UDP could cause a strange behavior
 * https://stackoverflow.com/questions/34242622/windows-udp-sockets-recvfrom-fails-with-error-10054 */
int setUDPConnReset(int fd, bool enabled)
{
#if PPSSPP_PLATFORM(WINDOWS)
#if !defined(SIO_UDP_CONNRESET)
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
	BOOL value  = enabled;
	DWORD bytes = 0;

	return WSAIoctl(fd, SIO_UDP_CONNRESET, &value, sizeof(value), NULL, 0, &bytes, NULL, NULL);
#else
	(void)fd;
	(void)enabled;
	return -1;
#endif
}

int setSockKeepAlive(int fd, bool on, int interval, int count)
{
	int value        = on ? 1 : 0;
	const int result = setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, (const char *)&value, sizeof(value));

#if !PPSSPP_PLATFORM(SWITCH) && !PPSSPP_PLATFORM(OPENBSD)
	socklen_t size = sizeof(value);

	if (result == 0 && on && getsockopt(fd, SOL_SOCKET, SO_TYPE, (char *)&value, &size) == 0 && value == SOCK_STREAM)
	{
		const int idle = 180; /* seconds */

		setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, (const char *)&idle, sizeof(idle));
		setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, (const char *)&interval, sizeof(interval));
		setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, (const char *)&count, sizeof(count));
	}
#else
	(void)interval;
	(void)count;
#endif
	return result;
}

/* --- after a handler --- */

static void after_call_state(PointerWrap *p, u32 *data)
{
	const int ver = state_section(p, "AfterAdhocMipsCall", 1, 4);

	if (!ver)
		return;
	if (ver >= 3)
		state_do(p, data, 3 * sizeof(u32));
	else
	{
		data[0] = (u32)-1;
		data[1] = (u32)-1;
	}
	state_section_end(p, "AfterAdhocMipsCall");
}

static void after_call_run(const u32 *data, mips_result_t *result)
{
	(void)result;
	if (__IsInInterrupt())
		ERROR_LOG(LOG_sceNet, "AfterAdhocMipsCall::run [ID=%i][Event=%d] is Returning Inside an Interrupt!", data[0], data[1]);
	isAdhocctlBusy = false;
}

static const mips_action_type_t after_call_type = { after_call_run, after_call_state };

void adhocctl_action_init(void)
{
	after_call = mips_action_register(&after_call_type);
}

void adhocctl_action_restore(int action)
{
	after_call = action;
	if (action != -1)
		mips_action_restore(action, &after_call_type);
}

int adhocctl_action(void)
{
	if (after_call < 0)
		adhocctl_action_init();
	return after_call;
}

/* --- the friend finder's thread --- */

int MetaSocket(void)
{
	return retro_atomic_load_acquire_int(&finder.sock);
}

void CloseMetaSocket(void)
{
	const int fd = MetaSocket();

	if (fd == (int)INVALID_SOCKET)
		return;
	shutdown(fd, SD_BOTH);
	closesocket(fd);
	retro_atomic_store_release_int(&finder.sock, (int)INVALID_SOCKET);
}

bool FriendFinderIsRunning(void)
{
	return retro_atomic_load_acquire_int(&finder.running) != 0;
}

void FriendFinderSetRunning(bool running)
{
	retro_atomic_store_release_int(&finder.running, running ? 1 : 0);
}

void FriendFinderWake(void)
{
	if (finder.can_wake)
		wake_socket_wake(&finder.wake);
}

static void post_news(int type, const void *data, int size)
{
	u8 whole[sizeof(news_t) + PACKET_MOST];
	news_t news;

	news.type = type;
	news.size = size;
	memcpy(whole, &news, sizeof(news));
	if (size > 0)
		memcpy(whole + sizeof(news), data, size);
	/* At once, so that the other end never sees a part of it */
	retro_spsc_write(&finder.news, whole, sizeof(news) + size);
}

/* False if there is no connection. */
static bool wait_for_connect(int fd, int *error)
{
	const u64 start = HOST_CLOCK_USEC();

	for (;;)
	{
		const u64 waited = HOST_CLOCK_USEC() - start;
		const int left   = waited < (u64)adhocDefaultTimeout ? (int)((adhocDefaultTimeout - waited + 999) / 1000) : 0;
		uintptr_t sock   = (uintptr_t)(intptr_t)fd;

		if (CORE_STATE() == CORE_POWERDOWN || !FriendFinderIsRunning())
			return false;
		if (net_wait(&sock, NULL, 1, true, left, &finder.wake, NULL) == NET_WAIT_CANCELLED)
		{
			wake_socket_drain(&finder.wake);
			continue;
		}
		if (IsSocketReady(fd, false, true, NULL, 0) > 0)
		{
			struct sockaddr_in peer;
			socklen_t size = sizeof(peer);
			int failed     = 0;

			memset(&peer, 0, sizeof(peer));
			/* Ensure that the connection really established or not, since "select" alone can't accurately detects it */
			if (getpeername(fd, (struct sockaddr *)&peer, &size) != SOCKET_ERROR)
				return true;
			size = sizeof(failed);
			if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *)&failed, &size) == 0 && failed != 0)
				*error = failed;
			return false;
		}
		if (left == 0)
		{
			if (connectInProgress(*error))
				*error = ETIMEDOUT;
			return false;
		}
	}
}

/* Connects to the server and sends the login. */
static bool log_in(const struct sockaddr_in *server)
{
	const int fd = (int)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	char text[16];

	if (fd == (int)INVALID_SOCKET)
	{
		ERROR_LOG(LOG_sceNet, "Invalid socket");
		return false;
	}
	retro_atomic_store_release_int(&finder.sock, fd);
	setSockKeepAlive(fd, true, 60, 20);
	setSockNoDelay(fd, 1);
	socket_nonblock(fd);
	setSockNoSIGPIPE(fd, 1);

	/* If Server is at localhost Try to Bind socket to specific adapter before connecting to prevent 2nd instance being
	 * recognized as already existing 127.0.0.1 by AdhocServer
	 * (may not works in WinXP/2003 for IPv4 due to "Weak End System" model) */
	if (is_loopback(server->sin_addr.s_addr))
	{
		const int on = 1;

		/* Not sure what is this SO_DONTROUTE supposed to fix, but i do remembered there were issue related to
		 * multiple-instances without SO_DONTROUTE, but forgot how to reproduce it :( */
		setsockopt(fd, SOL_SOCKET, SO_DONTROUTE, (const char *)&on, sizeof(on));
		setSockReuseAddrPort(fd);
		if (bind(fd, (const struct sockaddr *)&finder.login_from, sizeof(finder.login_from)) == SOCKET_ERROR)
		{
			ERROR_LOG(LOG_sceNet, "Bind to alternate localhost[%s] failed(%i).", ip_text(finder.login_from.sin_addr.s_addr, text), socket_errno);
			osd_message_translated("Failed to Bind Localhost IP", text);
		}
	}

	/* It was not resolved. */
	if (server->sin_addr.s_addr == INADDR_NONE)
		return false;
	if (connect(fd, (const struct sockaddr *)server, sizeof(*server)) == SOCKET_ERROR)
	{
		int error = socket_errno;

		if (error != EISCONN && !wait_for_connect(fd, &error))
		{
			ERROR_LOG(LOG_sceNet, "Socket error (%i) when connecting to AdhocServer [%s/%s:%u]", error, finder.server, ip_text(server->sin_addr.s_addr, text), ntohs(server->sin_port));
			if (FriendFinderIsRunning())
			{
				snprintf(text, sizeof(text), "%d", error);
				osd_message_translated("Failed to connect to Adhoc Server", text);
			}
			return false;
		}
	}
	return send(fd, (const char *)finder.login, sizeof(finder.login), MSG_NOSIGNAL) > 0;
}

/* The size of a whole packet, or 0 for one that isn't known */
static int packet_size(u8 opcode)
{
	switch (opcode)
	{
	case OPCODE_CONNECT_BSSID:
		return BSSID_SIZE;
	case OPCODE_CHAT:
		return CHAT_SIZE;
	case OPCODE_CONNECT:
		return CONNECT_SIZE;
	case OPCODE_DISCONNECT:
		return DISCONNECT_SIZE;
	case OPCODE_SCAN:
		return SCAN_SIZE;
	case OPCODE_SCAN_COMPLETE:
		return 1;
	default:
		return 0;
	}
}

/* Hands over the whole packets there are room for, and returns what is left. */
static int hand_over(u8 *rx, int count, bool *full)
{
	int at = 0;

	*full = false;
	while (at < count)
	{
		const int size = packet_size(rx[at]);

		if (size == 0)
		{
			ERROR_LOG(LOG_sceNet, "FriendFinder: Unknown opcode %d from the server, dropping %d bytes", rx[at], count - at);
			return 0;
		}
		if (count - at < size)
			break;
		if (retro_spsc_write_avail(&finder.news) < NEWS_RESERVED)
		{
			*full = true;
			break;
		}
		post_news(NEWS_PACKET, rx + at, size);
		at += size;
	}
	memmove(rx, rx + at, count - at);
	return count - at;
}

static void lose_connection(int error)
{
	CloseMetaSocket();
	post_news(NEWS_DISCONNECTED, &error, sizeof(error));
}

static void run_lookup(void *arg)
{
	lookup_t *l = (lookup_t *)arg;

	l->found = net_resolve(l->name, NULL, AF_UNSPEC, NULL);
	retro_atomic_store_release_int(&l->done, 1);
	FriendFinderWake();
}

/* NULL without memory or a thread. */
static lookup_t *lookup_start(const char *name)
{
	lookup_t *l = (lookup_t *)calloc(1, sizeof(*l));

	if (!l)
		return NULL;
	retro_atomic_int_init(&l->done, 0);
	strlcpy(l->name, name, sizeof(l->name));
	l->thread = sthread_create(run_lookup, l);
	if (l->thread)
		return l;
	free(l);
	return NULL;
}

static bool lookup_done(const lookup_t *l)
{
	return retro_atomic_load_acquire_int((retro_atomic_int_t *)&l->done) != 0;
}

/* Waits for those that aren't over only if all of them are to go. */
static void free_old_lookups(bool all)
{
	lookup_t **at = &finder.old_lookups;

	while (*at)
	{
		lookup_t *l = *at;

		if (!all && !lookup_done(l))
		{
			at = &l->next;
			continue;
		}
		*at = l->next;
		sthread_join(l->thread);
		net_resolve_free(l->found);
		free(l);
	}
}

/* What the host has for the name, or NULL. Ends early if the finder is to stop. */
static struct addrinfo *look_up(const char *name)
{
	struct addrinfo *found;

	finder.lookup = lookup_start(name);
	if (!finder.lookup)
		return net_resolve(name, NULL, AF_UNSPEC, NULL);
	while (!lookup_done(finder.lookup))
	{
		if (!FriendFinderIsRunning())
			return NULL;
		if (net_wait(NULL, NULL, 0, false, NET_WAIT_FOREVER, &finder.wake, NULL) == NET_WAIT_FAILED)
			return NULL;
		wake_socket_drain(&finder.wake);
	}
	found                = finder.lookup->found;
	finder.lookup->found = NULL;
	return found;
}

static void resolve_server(struct sockaddr_in *server)
{
	struct addrinfo *found = NULL;
	const struct addrinfo *a;

	memset(server, 0, sizeof(*server));
	server->sin_family      = AF_INET;
	server->sin_addr.s_addr = INADDR_NONE;
	if (finder.server[0] && !(found = look_up(finder.server)) && FriendFinderIsRunning())
	{
		ERROR_LOG(LOG_sceNet, "DNS Error Resolving %s", finder.server);
		osd_message_translated("DNS Error Resolving", finder.server);
	}
	for (a = found; a; a = a->ai_next)
		if (a->ai_family == AF_INET)
			memcpy(server, a->ai_addr, sizeof(*server));
	if (found)
		net_resolve_free(found);
	server->sin_port = htons(SERVER_PORT);
}

static void run_finder(void *arg)
{
	static const char ping = OPCODE_PING;
	struct sockaddr_in server;
	u8 rx[1024];
	int count      = 0;
	u64 last_ping  = 0;
	bool connected = false;
	bool full      = false;    /* no room for more news */

	(void)arg;
	SetCurrentThreadName("FriendFinder");
	resolve_server(&server);
	post_news(NEWS_RESOLVED, &server, sizeof(server));

	while (FriendFinderIsRunning())
	{
		uintptr_t sock = (uintptr_t)(intptr_t)-1;
		bool for_write = false;
		int timeout    = NET_WAIT_FOREVER;
		s64 left;

		if (retro_atomic_load_acquire_int(&finder.login_there))
		{
			if (!connected && MetaSocket() == (int)INVALID_SOCKET)
			{
				connected = log_in(&server);
				count     = 0;
				last_ping = 0;
				if (!connected)
					CloseMetaSocket();
			}
			retro_atomic_store_release_int(&finder.login_there, 0);
			post_news(connected ? NEWS_CONNECTED : NEWS_LOGIN_FAILED, NULL, 0);
		}

		/* We may need to use lower interval to prevent getting timeout at Pro Adhoc Server through internet */
		if (connected && (s64)(HOST_CLOCK_USEC() - last_ping) >= PSP_ADHOCCTL_PING_TIMEOUT && IsSocketReady(MetaSocket(), false, true, NULL, 0) > 0)
		{
			/* May failed with socket error 10054/10053 if someone else with the same IP already connected to AdHoc Server
			 * (the server might need to be modified to differentiate MAC instead of IP). KHBBS seems to be getting error
			 * 10053 often */
			if (send(MetaSocket(), &ping, 1, MSG_NOSIGNAL) != SOCKET_ERROR)
				last_ping = HOST_CLOCK_USEC();
			else
			{
				const int error = socket_errno;

				ERROR_LOG(LOG_sceNet, "FriendFinder: Socket Error (%i) when sending OPCODE_PING", error);
				if (error != EAGAIN && error != EWOULDBLOCK)
				{
					connected = false;
					lose_connection(error);
				}
			}
		}

		if (connected)
		{
			if (count < (int)sizeof(rx) && IsSocketReady(MetaSocket(), true, false, NULL, 0) > 0)
			{
				const int got = (int)recv(MetaSocket(), (char *)rx + count, sizeof(rx) - count, MSG_NOSIGNAL);

				const int error = got == 0 ? ECONNRESET : socket_errno;

				if (got > 0)
					count += got;
				else if (got == 0 || (error != EAGAIN && error != EWOULDBLOCK && error != EINTR))
				{
					/* The server is gone. What it said before that counts. */
					hand_over(rx, count, &full);
					connected = false;
					lose_connection(error);
					continue;
				}
			}
			count = hand_over(rx, count, &full);

			/* A ping that is due but couldn't go out waits for the socket to take it. Without room it only waits to be
			 * woken, which FriendFinderProcess() does once it has made some. */
			left      = PSP_ADHOCCTL_PING_TIMEOUT - (s64)(HOST_CLOCK_USEC() - last_ping);
			for_write = left <= 0;
			timeout   = for_write ? NET_WAIT_FOREVER : (int)((left + 999) / 1000);
			if (!full || for_write)
				sock = (uintptr_t)(intptr_t)MetaSocket();
		}
		if (net_wait(&sock, NULL, 1, for_write, timeout, &finder.wake, NULL) == NET_WAIT_FAILED && !connected)
		{
			ERROR_LOG(LOG_sceNet, "FriendFinder: nothing to wait on, stopping");
			break;
		}
		wake_socket_drain(&finder.wake);
	}
}

/* --- the emulation thread's side --- */

void FriendFinderStart(void)
{
	if (FriendFinderIsRunning())
		return;
	/* It has ended by itself. */
	if (finder.thread)
		FriendFinderStop();
	if (!finder.can_wake)
		finder.can_wake = wake_socket_open(&finder.wake);
	/* Set before the thread starts, not by it: a stop before it got going would be lost. */
	FriendFinderSetRunning(true);
	/* The link's news comes with the frame. */
	if (adhocOverLink || !finder.can_wake)
		return;
	if (!finder.news.buffer && !retro_spsc_init(&finder.news, NEWS_BYTES))
		return;
	/* The options belong to the emulation thread. None without the WLAN switch. */
	strlcpy(finder.server, config_wlan_enabled() ? config_adhoc_server() : "", sizeof(finder.server));
	finder.thread = sthread_create(run_finder, NULL);
}

void FriendFinderStop(void)
{
	FriendFinderSetRunning(false);
	if (finder.thread)
	{
		FriendFinderWake();
		sthread_join(finder.thread);
		finder.thread = NULL;
		retro_spsc_clear(&finder.news);
	}
	if (finder.lookup)
	{
		finder.lookup->next = finder.old_lookups;
		finder.old_lookups  = finder.lookup;
		finder.lookup       = NULL;
	}
	free_old_lookups(false);
	retro_atomic_store_release_int(&finder.login_there, 0);
	finder.login_pending = false;
	/* Prevent the games from having trouble to reInitiate Adhoc (the next NetInit -> PdpCreate after NetTerm) */
	adhocctlState = ADHOCCTL_STATE_DISCONNECTED;
}

void FriendFinderFree(void)
{
	FriendFinderStop();
	free_old_lookups(true);
	if (finder.news.buffer)
		retro_spsc_free(&finder.news);
	if (finder.can_wake)
		wake_socket_close(&finder.wake);
	memset(&finder.news, 0, sizeof(finder.news));
	finder.can_wake = false;
}

/* What the server says, or the consoles in the room */

static void peer_joined(const char *name, const SceNetEtherAddr *mac, u32 ip)
{
	char text[16];

	INFO_LOG(LOG_sceNet, "FriendFinder: %.8s joined [" MAC_FORMAT "][%s]", name, MAC_ARGS(mac), ip_text(ip, text));
	add_friend(name, mac, ip);
	if (adhocctlCurrentMode != ADHOCCTL_MODE_GAMEMODE)
		return;
	if (mac_list_find(&gamemode_joined, mac) >= 0)
	{
		WARN_LOG(LOG_sceNet, "GameMode Member [" MAC_FORMAT "] Already Existed!", MAC_ARGS(mac));
		return;
	}
	/* Arrange the order to be consistent on all players (Host on top), Existing players are sent in reverse by
	 * AdhocServer. Starting from our self the rest of new players will be added to the back */
	{
		SceNetEtherAddr local;

		getLocalMac(&local);
		mac_list_insert(&gamemode_joined, mac_list_find(&gamemode_joined, &local) >= 0 ? gamemode_joined.count : 1, mac);
	}
	/* From JPCSP: Join complete when all the required MACs have joined
	 * TODO: Should we replace gamemode_joined contents with gamemode_required contents to make sure they are in the same
	 * order with macs from sceNetAdhocctlCreateEnterGameMode? But may not be consistent with the list on client side! */
	if (netAdhocGameModeEntered && gamemode_required.count > 0 && gamemode_joined.count == gamemode_required.count)
		__UpdateAdhocctlHandlers(ADHOCCTL_EVENT_GAME, 0);
}

static void peer_left(u32 ip)
{
	/* Delete User by IP, should delete by MAC since IP can be shared (behind NAT) isn't? */
	SceNetAdhocctlPeerInfo *peer = find_friend_by_ip(ip);

	if (!peer)
		return;
	INFO_LOG(LOG_sceNet, "FriendFinder: %.8s left [" MAC_FORMAT "]", (const char *)peer->nickname.data, MAC_ARGS(&peer->mac_addr));
	if (adhocctlCurrentMode == ADHOCCTL_MODE_GAMEMODE)
	{
		gamemode_area_t *area = gamemode_find_mac(&peer->mac_addr);

		if (area)
			area->updateTimestamp = 0;
	}
	/* Instead of removing it from the list we'll make it timed out since most Matching games are moving group and may
	 * still need the peer data thus not recognizing it as Unknown peer */
	peer->last_recv = 0;
}

/* mac is that of the group's creator (similar to AP's BSSID) so it shouldn't get mixed up with local MAC address. Note:
 * On JPCSP + prx files params.bssid is hardcoded to "Jpcsp\0" and doesn't match to any of player's mac */
static void group_joined(const SceNetEtherAddr *mac)
{
	SceNetEtherAddr local;

	INFO_LOG(LOG_sceNet, "FriendFinder: in the group of [" MAC_FORMAT "]", MAC_ARGS(mac));
	parameter.bssid.mac_addr = *mac;
	/* From JPCSP: Some games have problems when the PSP_ADHOCCTL_EVENT_CONNECTED is sent too quickly after connecting to a
	 * network. The connection will be set CONNECTED with a small delay (200ms or 200us?) */
	if (adhocctlCurrentMode != ADHOCCTL_MODE_GAMEMODE)
	{
		__UpdateAdhocctlHandlers(ADHOCCTL_EVENT_CONNECT, 0);
		return;
	}
	getLocalMac(&local);
	if (mac_list_find(&gamemode_joined, &local) >= 0)
	{
		WARN_LOG(LOG_sceNet, "GameMode SelfMember [" MAC_FORMAT "] Already Existed!", MAC_ARGS(&local));
		return;
	}
	/* Arrange the order to be consistent on all players (Host on top), Starting from our self the rest of new players
	 * will be added to the back */
	mac_list_add(&gamemode_joined, &local);
	/* FIXME: OPCODE_CONNECT_BSSID only triggered once, but the timing of ADHOCCTL_EVENT_GAME notification could be too
	 * soon, since there could be more players that need to join before the event should be notified */
	if (netAdhocGameModeEntered && gamemode_joined.count >= gamemode_required.count)
		__UpdateAdhocctlHandlers(ADHOCCTL_EVENT_GAME, 0);
}

static void group_found(const u8 *name, const SceNetEtherAddr *mac)
{
	SceNetAdhocctlScanInfo *group = (SceNetAdhocctlScanInfo *)calloc(1, sizeof(*group));

	if (!group)
		return;
	memcpy(group->group_name.data, name, ADHOCCTL_GROUPNAME_LEN);
	group->bssid.mac_addr = *mac;
	/* Since 0 is not a valid active channel we fake the channel for Automatic Channel (JPCSP use 11 as default). Ridge Racer
	 * 2 will ignore any groups with channel 0 or that doesn't matched with channel value returned from
	 * sceUtilityGetSystemParamInt (which mean sceUtilityGetSystemParamInt must not return channel 0 when connected to a
	 * network?) */
	group->channel = parameter.channel;
	/* This Mode should be a valid mode (>=0), probably should be sent by AdhocServer since there are 2 possibilities (Normal
	 * and GameMode). Air Conflicts - Aces Of World War 2 (which use GameMode) seems to relies on this Mode value. */
	group->mode = MAX(ADHOCCTL_MODE_NORMAL, adhocctlCurrentMode);
	group->next = newnetworks;
	newnetworks = group;
}

static void scan_done(void)
{
	/* A group that is gone isn't listed again. */
	free_groups(&networks);
	networks    = newnetworks;
	newnetworks = NULL;
	__UpdateAdhocctlHandlers(ADHOCCTL_EVENT_SCAN, 0);
}

static void apply_packet(const u8 *packet)
{
	SceNetEtherAddr mac;
	u32 ip;

	switch (packet[0])
	{
	case OPCODE_CONNECT:
		memcpy(mac.data, packet + 1 + ADHOCCTL_NICKNAME_LEN, ETHER_ADDR_LEN);
		memcpy(&ip, packet + 1 + ADHOCCTL_NICKNAME_LEN + ETHER_ADDR_LEN, sizeof(ip));
		peer_joined((const char *)packet + 1, &mac, ip);
		break;
	case OPCODE_DISCONNECT:
		memcpy(&ip, packet + 1, sizeof(ip));
		peer_left(ip);
		break;
	case OPCODE_SCAN:
		memcpy(mac.data, packet + 1 + ADHOCCTL_GROUPNAME_LEN, ETHER_ADDR_LEN);
		group_found(packet + 1, &mac);
		break;
	case OPCODE_SCAN_COMPLETE:
		scan_done();
		break;
	case OPCODE_CONNECT_BSSID:
		memcpy(mac.data, packet + 1, ETHER_ADDR_LEN);
		group_joined(&mac);
		break;
	case OPCODE_CHAT:
		NOTICE_LOG(LOG_sceNet, "Received chat message from %.8s: %.64s", (const char *)packet + 1 + MESSAGE_LEN, (const char *)packet + 1);
		break;
	}
}

/* An address for each console, from its number: the peer list goes by it. */
static u32 room_ip(int number)
{
	return htonl(0x0A000000 | (u32)(number & 0xFF));
}

static void apply_room_events(void)
{
	struct adhoclink_event event;
	SceNetEtherAddr mac;

	while (adhoclink_next_event(&event))
	{
		memcpy(mac.data, event.mac, ETHER_ADDR_LEN);
		switch (event.type)
		{
		case ADHOCLINK_PEER_JOINED:
			peer_joined(event.nick, &mac, room_ip(event.number));
			break;
		case ADHOCLINK_PEER_LEFT:
			peer_left(room_ip(event.number));
			break;
		case ADHOCLINK_JOINED:
			group_joined(&mac);
			break;
		case ADHOCLINK_GROUP_FOUND:
			group_found(event.group, &mac);
			break;
		case ADHOCLINK_SCAN_DONE:
			scan_done();
			break;
		}
	}
}

static void server_connected(void)
{
	finder.login_pending = false;
	isAdhocctlNeedLogin  = false;
	if (g_adhocServerConnected)
		return;
	g_adhocServerConnected = true;
	/* At this point we are most-likely not in a Group within the Adhoc Server, so we should probably reset AdhocctlState */
	adhocctlState           = ADHOCCTL_STATE_DISCONNECTED;
	netAdhocGameModeEntered = false;
	isAdhocctlBusy          = false;
}

static void apply_news(const news_t *news, const u8 *data)
{
	switch (news->type)
	{
	case NEWS_RESOLVED:
		memcpy(&g_adhocServerIP, data, sizeof(g_adhocServerIP));
		break;
	case NEWS_CONNECTED:
		server_connected();
		break;
	case NEWS_LOGIN_FAILED:
		finder.login_pending     = false;
		isAdhocctlNeedLogin      = false;
		g_adhocServerConnected   = false;
		g_adhocServerLoginFailed = true;
		break;
	case NEWS_DISCONNECTED:
	{
		char text[16];
		int error;

		memcpy(&error, data, sizeof(error));
		snprintf(text, sizeof(text), "%d", error);
		osd_message_translated("Disconnected from AdhocServer", text);
		g_adhocServerConnected = false;
		/* We won't be able to detects disconnected friends anymore without being connected to Adhoc Server */
		friends_time_out();
		break;
	}
	case NEWS_PACKET:
		if (g_adhocServerConnected)
			apply_packet(data);
		break;
	}
}

static void queue_login(void)
{
	SceNetEtherAddr mac;
	u8 *at = finder.login;

	getLocalMac(&mac);
	*at++ = OPCODE_LOGIN;
	memcpy(at, mac.data, ETHER_ADDR_LEN);
	at += ETHER_ADDR_LEN;
	memcpy(at, parameter.nickname.data, ADHOCCTL_NICKNAME_LEN);
	at += ADHOCCTL_NICKNAME_LEN;
	memcpy(at, product_code.data, PRODUCT_CODE_LENGTH);
	finder.login_from    = g_localhostIP;
	finder.login_pending = true;
	retro_atomic_store_release_int(&finder.login_there, 1);
	FriendFinderWake();
}

void FriendFinderProcess(void)
{
	if (finder.thread)
	{
		u8 data[PACKET_MOST];
		size_t taken = 0;
		news_t news;

		while (retro_spsc_read_avail(&finder.news) >= sizeof(news))
		{
			retro_spsc_read(&finder.news, &news, sizeof(news));
			retro_spsc_read(&finder.news, data, news.size);
			taken += sizeof(news) + news.size;
			apply_news(&news, data);
		}
		/* The thread can only have run out of room with more than this. */
		if (taken > NEWS_BYTES / 2)
			FriendFinderWake();
	}
	if (!FriendFinderIsRunning())
		return;
	if (adhocOverLink)
		apply_room_events();

	/* Reconnect when disconnected while Adhocctl is still inited. Retries only on demand. */
	if (isAdhocctlNeedLogin && !finder.login_pending)
	{
		if (MetaSocket() == (int)INVALID_SOCKET && netAdhocctlInited && config_wlan_enabled())
		{
			memset(&parameter, 0, sizeof(parameter));
			strlcpy((char *)parameter.nickname.data, config_nickname(), ADHOCCTL_NICKNAME_LEN);
			/* Assign a Valid Channel when connected to AP/Adhoc if it's Auto. JPCSP use 11 as default for Auto (Commonly for
			 * Auto: 1, 6, 11) */
			parameter.channel = config_adhoc_channel();
			if (parameter.channel == PSP_SYSTEMPARAM_ADHOC_CHANNEL_AUTOMATIC)
				parameter.channel = defaultWlanChannel;
			if (adhocOverLink)
			{
				adhoclink_login(product_code.data);
				server_connected();
				return;
			}
			queue_login();
		}
		else
			isAdhocctlNeedLogin = false;
	}

	/* Calculate EnterGameMode Timeout to prevent waiting forever for disconnected players */
	if (g_adhocServerConnected && isAdhocctlBusy && adhocctlState == ADHOCCTL_STATE_DISCONNECTED && adhocctlCurrentMode == ADHOCCTL_MODE_GAMEMODE
		&& netAdhocGameModeEntered && (s64)(AdhocNowUs() - adhocctlStartTime) > netAdhocEnterGameModeTimeout)
	{
		netAdhocGameModeEntered = false;
		__UpdateAdhocctlHandlers(ADHOCCTL_EVENT_ERROR, SCE_NET_ADHOC_ERROR_TIMEOUT);
	}
}

u64 AdhocNowUs(void)
{
	return adhocOverLink ? coretiming_us() : HOST_CLOCK_USEC();
}

int SendToRoom(const u8 *packet, int len)
{
	switch (packet[0])
	{
	case OPCODE_CONNECT:
		adhoclink_join(packet + 1);
		break;
	case OPCODE_DISCONNECT:
		adhoclink_leave();
		break;
	case OPCODE_SCAN:
		adhoclink_scan();
		break;
	}
	return len;
}

void adhoc_frame(void)
{
	if (adhocOverLink)
		adhoclink_frame();
	else if (serverHasRelay)
		aemu_post_office_frame();
}
