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

#include <retro_posix_source.h>

#include "Common/Net/SocketCompat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/msvc.h>
#include <compat/strl.h>
#include <net/net_socket.h>
#include <retro_miscellaneous.h>
#include <rthreads/rthreads.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "Common/Data/Format/JsonRead.h"
#include "Common/File/VFS/AssetC.h"
#include "Common/HostClock.h"
#include "Common/LogC.h"
#include "Common/Net/NetWait.h"
#include "Common/Net/Resolve.h"
#include "Common/System/OSD.h"
#include "Common/Thread/ThreadUtil.h"
#include "Core/ConfigC.h"
#include "Core/HLE/AdhocC.h"
#include "Core/HLE/AdhocServer.h"

#define BACKLOG       128
#define USERS         1024
/* In seconds */
#define USER_TIMEOUT  15

#define NAME_SIZE     128
#define GAME_SIZE     9        /* "ULUS12345" */
#define GROUP_SIZE    8
#define MESSAGE_SIZE  64

/* The first byte of each packet. Those with more: what the client sends, and what it gets. Nothing is aligned, and an
 * IP is in network order. */
enum
{
	OPCODE_PING,
	OPCODE_LOGIN,              /* MAC, name, game */
	OPCODE_CONNECT,            /* group; name, MAC, IP */
	OPCODE_DISCONNECT,         /* ; IP */
	OPCODE_SCAN,               /* ; group, MAC of its founder */
	OPCODE_SCAN_COMPLETE,
	OPCODE_CONNECT_BSSID,      /* ; MAC of the group's founder */
	OPCODE_CHAT                /* message; message, name */
};
#define LOGIN_SIZE    (1 + ETHER_ADDR_LEN + NAME_SIZE + GAME_SIZE)
#define JOIN_SIZE     (1 + GROUP_SIZE)
#define SAY_SIZE      (1 + MESSAGE_SIZE)

/* A group is there as long as there is someone in it. Its founder is who has been there the longest. */
typedef struct
{
	SOCKET stream;
	u32 ip;                    /* in network order */
	int64_t last_recv;
	u32 joined;                /* a number that goes up, 0 for one that is in no group */
	u32 founded;               /* the same for the group */
	SceNetEtherAddr mac;
	char name[NAME_SIZE];
	char game[GAME_SIZE + 1];  /* empty until the login */
	char group[GROUP_SIZE + 1];
	u8 rx[1024];
	u32 rxpos;
} user_t;

static struct
{
	sthread_t *thread;
	cancel_token_t cancel;
	char host[256];
	int port;
	/* The thread's only */
	user_t *users;
	uintptr_t *socks;          /* room for the users' and the server's own */
	int count;
	int size;
	u32 number;
} server;

/* For cross region play: the first goes by the second. */
static const char crosslinks[][2][GAME_SIZE + 1] = {
	/* Ace Combat X2 - Joint Assault */
	{ "ULES01408", "ULUS10511" },
	{ "NPJH50263", "ULUS10511" },

	/* Armored Core 3 Portable */
	{ "ULJM05492", "NPUH10023" },

	/* BlazBlue - Continuum Shift 2 */
	{ "NPJH50401", "ULUS10579" },

	/* Blood Bowl */
	{ "ULES01230", "ULUS10516" },

	/* Bomberman */
	{ "ULJM05034", "ULUS10121" },
	{ "ULES00469", "ULUS10121" },
	{ "ULJM05316", "ULUS10121" },

	/* Bomberman Land */
	{ "ULJM05181", "ULUS10319" },
	{ "ULJM05319", "ULUS10319" },
	{ "ULES00959", "ULUS10319" },

	/* Call of Duty - Roads to Victory */
	{ "ULES00643", "ULUS10218" },

	/* Dissidia 012 Duodecim Final Fantasy */
	{ "ULES01505", "ULUS10566" },
	{ "NPJH50377", "ULUS10566" },

	/* Dissidia Final Fantasy */
	{ "ULES01270", "ULUS10437" },
	{ "ULJM05262", "ULUS10437" },

	/* Dragon Ball Z - Shin Budokai */
	{ "ULJS00049", "ULUS10081" },
	{ "ULKS46085", "ULUS10081" },
	{ "ULES00309", "ULUS10081" },

	/* Dragon Ball Z - Shin Budokai 2 */
	{ "ULJS00107", "ULUS10234" },
	{ "ULES00789", "ULUS10234" },

	/* Dragon Ball Z - Tenkaichi Tag Team */
	{ "ULES01456", "ULUS10537" },

	/* Dungeon Siege - Throne of Agony */
	{ "ULES00569", "ULUS10177" },

	/* Everybody's Tennis */
	{ "UCJS10101", "UCUS98701" },
	{ "UCES01420", "UCUS98701" },

	/* Fat Princess - Fistful of Cake */
	{ "UCES01312", "UCUS98740" },
	{ "NPHG00025", "UCUS98740" },

	/* God Eater Burst */
	{ "ULES01519", "ULUS10563" },
	{ "NPJH50352", "ULUS10563" },

	/* Gran Turismo */
	{ "UCES01245", "UCUS98632" },
	{ "UCES00543", "UCUS98645" },

	/* Gundam VS Gundam - Next Plus */
	{ "ULJS00250", "NPJH50107" },
	{ "ULJS19048", "NPJH50107" },

	/* Hatsune Miku - Project Diva Extend */
	{ "NPJH50465", "ULJM05933" },

	/* Hot Pixel */
	{ "ULES00642", "ULUS10298" },

	/* Lord of Arcana */
	{ "ULJM05767", "ULES01507" },
	{ "ULUS10479", "ULES01507" },

	/* M.A.C.H. - Modified Air Combat Heroes */
	{ "ULES00565", "ULUS10180" },
	{ "ULES00566", "ULUS10180" },
	{ "ULJM05202", "ULUS10180" },

	/* Metal Gear Solid - Peace Walker */
	{ "ULES01372", "NPJH50045" },
	{ "ULUS10509", "NPJH50045" },

	/* Metal Gear Solid - Portable Ops */
	{ "ULES00645", "ULUS10202" },
	{ "ULJM05193", "ULUS10202" },

	/* Metal Gear Solid - Portable Ops + */
	{ "ULES01003", "ULUS10290" },
	{ "ULJM05261", "ULUS10290" },

	/* Midnight Club - LA Remix */
	{ "ULES01144", "ULUS10383" },
	{ "ULJS00180", "ULUS10383" },

	/* Mod Nation Racers */
	{ "UCES01327", "UCUS98741" },
	{ "UCJS10112", "UCUS98741" },
	{ "UCAS40306", "UCUS98741" },

	/* Monster Hunter Freedom */
	{ "ULJM05066", "ULUS10084" },
	{ "ULES00318", "ULUS10084" },

	/* Monster Hunter Freedom 2 */
	{ "ULJM05156", "ULUS10266" },
	{ "ULES00851", "ULUS10266" },

	/* Monster Hunter Freedom Unite */
	{ "ULES01213", "ULUS10391" },
	{ "ULJM05500", "ULUS10391" },

	/* N+ */
	{ "ULES01026", "ULUS10340" },

	/* Need for Speed - Undercover */
	{ "ULJM05403", "ULUS10376" },
	{ "ULJM05612", "ULUS10376" },
	{ "ULES01145", "ULUS10376" },

	/* Outrun 2006 - Coast 2 Coast */
	{ "ULES00262", "ULUS10064" },

	/* Pangya! - Fantasy Golf */
	{ "ULJM05440", "ULUS10438" },
	{ "ULKS46164", "ULUS10438" },

	/* PRO Evolution Soccer 2012 */
	{ "ULES01540", "ULUS10586" },
	{ "ULES01541", "ULUS10586" },
	{ "ULES01542", "ULUS10586" },
	{ "ULAS42289", "ULUS10586" },

	/* Patapon 2 */
	{ "UCJS10089", "UCUS98732" },
	{ "PSPJ30000", "UCUS98732" },
	{ "UCES01177", "UCUS98732" },
	{ "UCJS18036", "UCUS98732" },

	/* Patapon 3 */
	{ "UCES01421", "UCUS98751" },
	{ "NPJG00122", "UCUS98751" },

	/* Phantasy Star Portable */
	{ "ULJM05309", "ULUS10410" },
	{ "ULES01218", "ULUS10410" },
	{ "ULJM08023", "ULUS10410" },

	/* Phantasy Star Portable 2 */
	{ "ULJM05493", "ULUS10529" },
	{ "ULJM08030", "ULUS10529" },
	{ "ULES01439", "ULUS10529" },

	/* Resistance - Retribution */
	{ "UCES01184", "UCJS10090" },
	{ "UCUS98668", "UCJS10090" },

	/* Rocky Balboa */
	{ "ULUS10233", "ULES00670" },

	/* SOCOM - Fireteam Bravo */
	{ "UCES00038", "UCUS98615" },
	{ "UCJS10102", "UCUS98615" },

	/* SOCOM - Fireteam Bravo 3 */
	{ "UCES01242", "UCUS98716" },
	{ "NPJG00035", "UCUS98716" },

	/* Shrek - Smash and Crash Racing */
	{ "ULES00618", "ULUS10194" },

	/* Smash Court Tennis 3 */
	{ "ULJS00098", "UCES00758" },
	{ "ULUS10269", "UCES00758" },

	/* Soul Calibur - Broken Destiny */
	{ "ULES01298", "ULUS10457" },
	{ "ULJS00202", "ULUS10457" },

	/* Split Second - Velocity */
	{ "ULES01402", "ULUS10513" },
	{ "ULJM05812", "ULUS10513" },

	/* Street Fighter Alpha 3 MAX */
	{ "ULJM05082", "ULUS10062" },
	{ "ULES00235", "ULUS10062" },
	{ "ULJM05225", "ULUS10062" },

	/* Taiko no Tatsujin Portable DX */
	{ "ULJS00383", "NPJH50426" },

	/* Tekken 6 */
	{ "ULES01376", "ULUS10466" },
	{ "NPJH50184", "ULUS10466" },
	{ "ULJS00224", "ULUS10466" },

	/* TRON - Evolution */
	{ "ULES01495", "ULUS10548" },

	/* Untold Legends - Brotherhood of the Blade */
	{ "ULES00046", "ULUS10003" },
	{ "ULJM05087", "ULUS10003" },
	{ "ULKS46015", "ULUS10003" },

	/* Untold Legends - The Warrior's Code */
	{ "ULES00301", "ULUS10086" },
	{ "ULJM05179", "ULUS10086" },
	{ "ULKS46069", "ULUS10086" },

	/* Virtua Tennis 3 */
	{ "ULES00763", "ULUS10246" },

	/* World Series of Poker 2008 - Battle for the Bracelets */
	{ "ULES00991", "ULUS10321" },

	/* Worms Battle Islands */
	{ "NPEH00019", "NPUH10045" },

	/* Worms Open Warfare */
	{ "ULES00268", "ULUS10065" },

	/* Worms Open Warfare 2 */
	{ "ULES00819", "ULUS10260" },

	/* Yu-Gi-Oh! 5D's Tag Force 5 */
	{ "ULUS10555", "ULJM05734" },
	{ "ULES01474", "ULJM05734" }
};

/* --- what there is --- */

/* The member that joined last before that number, or NULL */
static user_t *next_member(const user_t *of, u32 before)
{
	user_t *found = NULL;
	int i;

	for (i = 0; i < server.count; i++)
	{
		user_t *u = &server.users[i];

		if (u->founded == of->founded && u->joined != 0 && u->joined < before && (!found || u->joined > found->joined))
			found = u;
	}
	return found;
}

/* A member of the group that was founded last before that number, among those of a game */
static user_t *next_group(const char *game, u32 before)
{
	user_t *found = NULL;
	int i;

	for (i = 0; i < server.count; i++)
	{
		user_t *u = &server.users[i];

		if (u->joined != 0 && u->founded < before && (!found || u->founded > found->founded) && string_is_equal(u->game, game))
			found = u;
	}
	return found;
}

static const user_t *founder(const user_t *of)
{
	const user_t *found = of;
	int i;

	for (i = 0; i < server.count; i++)
	{
		const user_t *u = &server.users[i];

		if (u->founded == of->founded && u->joined != 0 && u->joined < found->joined)
			found = u;
	}
	return found;
}

static void send_to(const user_t *to, const u8 *packet, size_t size)
{
	if (send(to->stream, (const char *)packet, (int)size, MSG_NOSIGNAL) < 0)
		ERROR_LOG(LOG_sceNet, "AdhocServer: sending opcode %d (Socket error %d)", packet[0], socket_errno);
}

static u8 *put(u8 *out, const void *data, size_t size)
{
	memcpy(out, data, size);
	return out + size;
}

/* An IP to look at: that of a player from outside isn't all there. Good until the next one. */
static const char *ip_text(u32 address)
{
	static char text[16];
	const u8 *ip      = (const u8 *)&address;
	const bool inside = ip[0] == 10 || ip[0] == 127 || (ip[0] == 172 && (ip[1] & 0xf0) == 16)
			|| (ip[0] == 192 && ip[1] == 168) || (ip[0] == 169 && ip[1] == 254);

	if (inside)
		snprintf(text, sizeof(text), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
	else
		snprintf(text, sizeof(text), "%u.%u.xx.%u", ip[0], ip[1], ip[3]);
	return text;
}

static void log_user(const user_t *u, const char *what, const char *of)
{
	INFO_LOG(LOG_sceNet, "AdhocServer: %s (%02x:%02x:%02x:%02x:%02x:%02x, %s) %s %s", u->name, u->mac.data[0], u->mac.data[1],
			u->mac.data[2], u->mac.data[3], u->mac.data[4], u->mac.data[5], ip_text(u->ip), what, of);
}

/* --- what users do: false if they have to go --- */

static bool login(user_t *user, const u8 *packet)
{
	static const u8 nobody[ETHER_ADDR_LEN]   = { 0, 0, 0, 0, 0, 0 };
	static const u8 everybody[ETHER_ADDR_LEN] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	const u8 *mac                            = packet + 1;
	const char *name                         = (const char *)mac + ETHER_ADDR_LEN;
	char game[GAME_SIZE + 1];
	size_t i;

	memcpy(game, name + NAME_SIZE, GAME_SIZE);
	game[GAME_SIZE] = '\0';
	if (strspn(game, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != GAME_SIZE || !name[0]
			|| !memcmp(mac, nobody, ETHER_ADDR_LEN) || !memcmp(mac, everybody, ETHER_ADDR_LEN))
	{
		WARN_LOG(LOG_sceNet, "AdhocServer: Invalid Login Packet Contents from %s", ip_text(user->ip));
		return false;
	}
	/* Most games identify Players by MAC */
	for (i = 0; i < (size_t)server.count; i++)
		if (server.users[i].game[0] && !memcmp(server.users[i].mac.data, mac, ETHER_ADDR_LEN))
			WARN_LOG(LOG_sceNet, "AdhocServer: Already Existing MAC [%s]", ip_text(server.users[i].ip));
	for (i = 0; i < ARRAY_SIZE(crosslinks); i++)
	{
		if (!string_is_equal(crosslinks[i][0], game))
			continue;
		INFO_LOG(LOG_sceNet, "AdhocServer: Crosslinked %s to %s", game, crosslinks[i][1]);
		strlcpy(game, crosslinks[i][1], sizeof(game));
		break;
	}
	memcpy(user->mac.data, mac, ETHER_ADDR_LEN);
	memcpy(user->name, name, NAME_SIZE);
	user->name[NAME_SIZE - 1] = '\0';
	strlcpy(user->game, game, sizeof(user->game));
	log_user(user, "started playing", user->game);
	return true;
}

/* A OPCODE_CONNECT packet about someone */
static void introduce(const user_t *who, const user_t *to)
{
	u8 packet[1 + NAME_SIZE + ETHER_ADDR_LEN + 4];
	u8 *out = packet;

	*out++ = OPCODE_CONNECT;
	out    = put(out, who->name, NAME_SIZE);
	out    = put(out, who->mac.data, ETHER_ADDR_LEN);
	put(out, &who->ip, 4);
	send_to(to, packet, sizeof(packet));
}

static bool join(user_t *user, const u8 *packet)
{
	u8 bssid[1 + ETHER_ADDR_LEN];
	char group[GROUP_SIZE + 1];
	user_t *peer;
	int i;

	memcpy(group, packet + 1, GROUP_SIZE);
	group[GROUP_SIZE] = '\0';
	if (strspn(group, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") != strlen(group))
	{
		log_user(user, "attempted to join invalid group", group);
		return false;
	}
	if (user->joined != 0)
	{
		log_user(user, "attempted to join another group without disconnecting first:", group);
		return false;
	}
	user->founded = server.number + 1;
	for (i = 0; i < server.count; i++)
	{
		const user_t *u = &server.users[i];

		if (u->joined != 0 && string_is_equal(u->game, user->game) && string_is_equal(u->group, group))
			user->founded = u->founded;
	}
	/* The last to come is the first that a new one hears of: clients count on it. */
	for (peer = next_member(user, (u32)-1); peer; peer = next_member(user, peer->joined))
	{
		introduce(user, peer);
		introduce(peer, user);
	}
	user->joined = ++server.number;
	strlcpy(user->group, group, sizeof(user->group));
	bssid[0] = OPCODE_CONNECT_BSSID;
	put(bssid + 1, founder(user)->mac.data, ETHER_ADDR_LEN);
	send_to(user, bssid, sizeof(bssid));
	log_user(user, "joined group", group);
	return true;
}

static bool leave(user_t *user)
{
	u8 packet[1 + 4];
	user_t *peer;

	if (user->joined == 0)
	{
		log_user(user, "attempted to leave a group without joining one first:", user->game);
		return false;
	}
	user->joined = 0;
	packet[0]    = OPCODE_DISCONNECT;
	put(packet + 1, &user->ip, 4);
	for (peer = next_member(user, (u32)-1); peer; peer = next_member(user, peer->joined))
		send_to(peer, packet, sizeof(packet));
	log_user(user, "left group", user->group);
	return true;
}

static bool scan(const user_t *user)
{
	const u8 complete = OPCODE_SCAN_COMPLETE;
	const user_t *group;

	if (user->joined != 0)
	{
		log_user(user, "attempted to scan for groups without disconnecting from", user->group);
		return false;
	}
	for (group = next_group(user->game, (u32)-1); group; group = next_group(user->game, group->founded))
	{
		u8 packet[1 + GROUP_SIZE + ETHER_ADDR_LEN];

		packet[0] = OPCODE_SCAN;
		put(put(packet + 1, group->group, GROUP_SIZE), founder(group)->mac.data, ETHER_ADDR_LEN);
		send_to(user, packet, sizeof(packet));
	}
	send_to(user, &complete, 1);
	log_user(user, "requested the groups of", user->game);
	return true;
}

/* from: NULL for the server itself */
static void say(const user_t *from, const user_t *to, const char *message)
{
	u8 packet[1 + MESSAGE_SIZE + NAME_SIZE];

	memset(packet, 0, sizeof(packet));
	packet[0] = OPCODE_CHAT;
	strlcpy((char *)packet + 1, message, MESSAGE_SIZE);
	if (from)
		put(packet + 1 + MESSAGE_SIZE, from->name, NAME_SIZE);
	send_to(to, packet, sizeof(packet));
}

static bool chat(const user_t *user, const u8 *packet)
{
	char message[MESSAGE_SIZE];
	user_t *peer;

	if (user->joined == 0)
	{
		log_user(user, "attempted to send a text message without joining a group first in", user->game);
		return false;
	}
	memcpy(message, packet + 1, sizeof(message));
	message[sizeof(message) - 1] = '\0';
	for (peer = next_member(user, (u32)-1); peer; peer = next_member(user, peer->joined))
		if (peer != user)
			say(user, peer, message);
	log_user(user, "said to the group:", message);
	return true;
}

/* All the whole packets that are there */
static bool handle(user_t *user)
{
	u32 at  = 0;
	bool ok = true;

	while (ok && at < user->rxpos)
	{
		const u8 *packet = user->rx + at;
		u32 size         = 1;

		if (user->game[0] ? packet[0] == OPCODE_CONNECT : packet[0] == OPCODE_LOGIN)
			size = user->game[0] ? JOIN_SIZE : LOGIN_SIZE;
		else if (user->game[0] && packet[0] == OPCODE_CHAT)
			size = SAY_SIZE;
		if (user->rxpos - at < size)
			break;
		at += size;
		if (!user->game[0])
			ok = packet[0] == OPCODE_LOGIN && login(user, packet);
		else if (packet[0] == OPCODE_CONNECT)
			ok = join(user, packet);
		else if (packet[0] == OPCODE_DISCONNECT)
			ok = leave(user);
		else if (packet[0] == OPCODE_SCAN)
			ok = scan(user);
		else if (packet[0] == OPCODE_CHAT)
			ok = chat(user, packet);
		else
			ok = packet[0] == OPCODE_PING;
	}
	user->rxpos -= at;
	memmove(user->rx, user->rx + at, user->rxpos);
	return ok;
}

/* --- the thread --- */

static bool make_room(void)
{
	const int size = server.size ? server.size * 2 : 16;
	user_t *users;
	uintptr_t *socks;

	if (server.count < server.size)
		return true;
	if (server.size >= USERS)
		return false;
	users = (user_t *)realloc(server.users, size * sizeof(*users));
	if (!users)
		return false;
	server.users = users;
	socks        = (uintptr_t *)realloc(server.socks, (size + 1) * sizeof(*socks));
	if (!socks)
		return false;
	server.socks = socks;
	server.size  = size;
	return true;
}

static void add_user(SOCKET stream, u32 ip)
{
	user_t *user;
	int i;

	for (i = 0; i < server.count; i++)
		if (server.users[i].ip == ip)
			break;
	if (i < server.count || !make_room())
	{
		WARN_LOG(LOG_sceNet, "AdhocServer: %s: %s", i < server.count ? "Already Existing IP" : "No room for", ip_text(ip));
		closesocket(stream);
		return;
	}
	user = &server.users[server.count++];
	memset(user, 0, sizeof(*user));
	user->stream    = stream;
	user->ip        = ip;
	user->last_recv = HOST_CLOCK_SECONDS();
	INFO_LOG(LOG_sceNet, "AdhocServer: New Connection from %s", ip_text(ip));
}

static void remove_user(user_t *user)
{
	if (user->joined != 0)
		leave(user);
	INFO_LOG(LOG_sceNet, "AdhocServer: Dropped Connection to %s", ip_text(user->ip));
	closesocket(user->stream);
	*user = server.users[--server.count];
}

/* False if there is nothing left to hear from the user. */
static bool receive(user_t *user)
{
	const int got = (int)recv(user->stream, (char *)user->rx + user->rxpos, (int)(sizeof(user->rx) - user->rxpos), MSG_NOSIGNAL);
	const int e   = got < 0 ? socket_errno : 0;

	if (got == 0 || (got < 0 && e != EAGAIN && e != EWOULDBLOCK))
		return false;
	if (got > 0)
	{
		user->rxpos    += got;
		user->last_recv = HOST_CLOCK_SECONDS();
		return handle(user);
	}
	return HOST_CLOCK_SECONDS() - user->last_recv < USER_TIMEOUT;
}

static SOCKET listen_on(int port)
{
	struct sockaddr_in local;
	int on         = 1;
	const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);

	if (s == INVALID_SOCKET)
	{
		ERROR_LOG(LOG_sceNet, "AdhocServer: no socket (Socket error %d)", socket_errno);
		return s;
	}
	/* Ignore SIGPIPE when supported (ie. BSD/MacOS) */
#ifdef SO_NOSIGPIPE
	setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&on, sizeof(on));
#endif
	setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, (const char *)&on, sizeof(on));
#ifdef SO_REUSEPORT
	setsockopt(s, SOL_SOCKET, SO_REUSEPORT, (const char *)&on, sizeof(on));
#endif
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof(on));
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof(on));
	socket_nonblock((int)s);
	memset(&local, 0, sizeof(local));
	local.sin_family      = AF_INET;
	local.sin_addr.s_addr = INADDR_ANY;
	local.sin_port        = htons((u16)port);
	if (bind(s, (struct sockaddr *)&local, sizeof(local)) != SOCKET_ERROR && listen(s, BACKLOG) != SOCKET_ERROR)
		return s;
	{
		char detail[16];

		ERROR_LOG(LOG_sceNet, "AdhocServer: Bind failed (Socket error %d)", socket_errno);
		snprintf(detail, sizeof(detail), "%d", port);
		osd_message_translated("AdhocServer Failed to Bind Port", detail);
	}
	closesocket(s);
	return INVALID_SOCKET;
}

static void accept_users(SOCKET s)
{
	for (;;)
	{
		struct sockaddr_in address;
		socklen_t size = sizeof(address);
		SOCKET stream;

		memset(&address, 0, sizeof(address));
		stream = accept(s, (struct sockaddr *)&address, &size);
		if (stream == INVALID_SOCKET)
			return;
		socket_nonblock((int)stream);
		add_user(stream, address.sin_addr.s_addr);
	}
}

static void run(void *arg)
{
	SOCKET s;
	int i;

	(void)arg;
	SetCurrentThreadName("AdhocServer");
	if (net_host_port_exists(server.host, server.port, 200))
	{
		INFO_LOG(LOG_sceNet, "AdhocServer: Skipped starting because the server is already available");
		return;
	}
	s = make_room() ? listen_on(server.port) : INVALID_SOCKET;
	if (s == INVALID_SOCKET)
		return;
	INFO_LOG(LOG_sceNet, "AdhocServer: Listening for Connections on TCP Port %u", server.port);
	while (!cancel_token_is_cancelled(&server.cancel))
	{
		int64_t left = -1;

		accept_users(s);
		/* What takes a removed one's place has had its turn. */
		for (i = server.count - 1; i >= 0; i--)
			if (!receive(&server.users[i]))
				remove_user(&server.users[i]);

		/* Until a login, something from a user, the end, or the first user's timeout */
		server.socks[0] = (uintptr_t)s;
		for (i = 0; i < server.count; i++)
		{
			const int64_t user_left = server.users[i].last_recv + USER_TIMEOUT - HOST_CLOCK_SECONDS();

			server.socks[i + 1] = (uintptr_t)server.users[i].stream;
			if (left < 0 || user_left < left)
				left = MAX(user_left, 1);
		}
		if (net_wait(server.socks, NULL, server.count + 1, false, left < 0 ? NET_WAIT_FOREVER : (int)left * 1000,
				NULL, &server.cancel) == NET_WAIT_FAILED)
		{
			ERROR_LOG(LOG_sceNet, "AdhocServer: wait failed, stopping");
			break;
		}
	}
	for (i = 0; i < server.count; i++)
		if (server.users[i].joined != 0)
			say(NULL, &server.users[i], "ADHOC SERVER HUB IS SHUTTING DOWN!");
	while (server.count > 0)
		remove_user(&server.users[server.count - 1]);
	closesocket(s);
	INFO_LOG(LOG_sceNet, "AdhocServer: Shutdown complete");
}

void adhoc_server_start(const char *host, int port)
{
	adhoc_server_stop();
	strlcpy(server.host, host, sizeof(server.host));
	server.port = port;
	cancel_token_init(&server.cancel);
	server.thread = sthread_create(run, NULL);
	if (!server.thread)
		cancel_token_free(&server.cancel);
}

void adhoc_server_stop(void)
{
	if (server.thread)
	{
		cancel_token_cancel(&server.cancel);
		sthread_join(server.thread);
		cancel_token_free(&server.cancel);
	}
	free(server.users);
	free(server.socks);
	memset(&server, 0, sizeof(server));
}

/* --- the servers there are --- */

/* 1 if the list has the host with a relay, 0 without, -1 if it doesn't have it, -2 if it is no list */
static int find_in_list(const char *json, size_t size, const char *host)
{
	rjson_t *reader = rjson_open_buffer(json, size);
	int found       = -1;
	bool list       = false;
	enum rjson_type type;

	if (!reader)
		return -2;
	if (rjson_next(reader) == RJSON_OBJECT)
	{
		while (rjson_next(reader) == RJSON_STRING)
		{
			const bool servers = string_is_equal(rjson_get_string(reader, NULL), "servers");

			type = rjson_next(reader);
			if (!servers || type != RJSON_ARRAY)
			{
				json_skip(reader, type);
				continue;
			}
			list = true;
			while ((type = rjson_next(reader)) != RJSON_ARRAY_END && type != RJSON_ERROR)
			{
				char its_host[256];
				char mode[32];

				if (type != RJSON_OBJECT || found >= 0)
				{
					json_skip(reader, type);
					continue;
				}
				its_host[0] = '\0';
				mode[0]     = '\0';
				while (rjson_next(reader) == RJSON_STRING)
				{
					const char *key = rjson_get_string(reader, NULL);

					if (string_is_equal(key, "host"))
						json_text(reader, its_host, sizeof(its_host));
					else if (string_is_equal(key, "data_mode"))
						json_text(reader, mode, sizeof(mode));
					else
						json_skip(reader, rjson_next(reader));
				}
				if (its_host[0] && string_is_equal(its_host, host))
					found = string_is_equal(mode, "AemuPostoffice");
			}
		}
	}
	if (!list || *rjson_get_error(reader))
	{
		ERROR_LOG(LOG_sceNet, "Error parsing adhoc server list JSON: %s", rjson_get_error(reader));
		found = -2;
	}
	rjson_free(reader);
	return found;
}

/* The list comes with the assets, or from a local file if the setting has its path. Nothing is downloaded in-game. */
bool adhoc_server_has_relay(const char *host)
{
	const char *path = config_adhoc_server_list();
	int found        = -2;

	if (path[0] && !string_starts_with(path, "http"))
	{
		void *text   = NULL;
		int64_t size = 0;

		if (filestream_read_file(path, &text, &size) && text)
			found = find_in_list((const char *)text, (size_t)size, host);
		else
			ERROR_LOG(LOG_sceNet, "Failed to load list from %s, falling back.", path);
		free(text);
	}
	if (found == -2)
	{
		size_t size;
		u8 *text = asset_read("adhoc-servers.json", &size);

		if (text)
			found = find_in_list((const char *)text, size, host);
		else
			ERROR_LOG(LOG_sceNet, "Failed to load adhoc server list from assets! Something is badly wrong.");
		asset_free(text);
	}
	if (found < 0)
		found = config_custom_adhoc_server(host);
	INFO_LOG(LOG_sceNet, "server %s is %s, %s", host, found < 0 ? "not in known list" : "known", found > 0 ? "with a relay" : "without relay");
	return found > 0;
}
