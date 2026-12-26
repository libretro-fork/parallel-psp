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

#include <stdlib.h>
#include <string.h>

#include "Core/HLE/GameMode.h"
#include "Core/MemMapC.h"

typedef struct
{
	SceNetEtherAddr mac;
	u16 port;
} peer_port_t;

gamemode_area_t gamemode_master;
gamemode_area_t gamemode_replicas[GAMEMODE_MEMBERS];
int gamemode_replica_count;
mac_list_t gamemode_required;
mac_list_t gamemode_joined;

static peer_port_t ports[GAMEMODE_MEMBERS];
static int port_count;

static bool same_mac(const SceNetEtherAddr *a, const SceNetEtherAddr *b)
{
	return memcmp(a->data + 1, b->data + 1, ETHER_ADDR_LEN - 1) == 0;
}

/* --- lists of consoles --- */

int mac_list_find(const mac_list_t *list, const SceNetEtherAddr *mac)
{
	int i;

	for (i = 0; i < list->count; i++)
		if (same_mac(&list->macs[i], mac))
			return i;
	return -1;
}

void mac_list_insert(mac_list_t *list, int at, const SceNetEtherAddr *mac)
{
	if (list->count >= GAMEMODE_MEMBERS)
		return;
	if (at > list->count)
		at = list->count;
	memmove(&list->macs[at + 1], &list->macs[at], (list->count - at) * sizeof(list->macs[0]));
	list->macs[at] = *mac;
	list->count++;
}

void mac_list_add(mac_list_t *list, const SceNetEtherAddr *mac)
{
	mac_list_insert(list, list->count, mac);
}

/* --- areas --- */

gamemode_area_t *gamemode_find_id(int id)
{
	int i;

	for (i = 0; i < gamemode_replica_count; i++)
		if (gamemode_replicas[i].id == id)
			return &gamemode_replicas[i];
	return NULL;
}

gamemode_area_t *gamemode_find_mac(const SceNetEtherAddr *mac)
{
	int i;

	for (i = 0; i < gamemode_replica_count; i++)
		if (same_mac(&gamemode_replicas[i].mac, mac))
			return &gamemode_replicas[i];
	return NULL;
}

gamemode_area_t *gamemode_add_replica(const SceNetEtherAddr *mac, u32 addr, int size, u64 now)
{
	gamemode_area_t *area = &gamemode_replicas[gamemode_replica_count];
	int id                = 0;
	int i;

	if (gamemode_replica_count >= GAMEMODE_MEMBERS)
		return NULL;
	for (i = 0; i < gamemode_replica_count; i++)
		if (gamemode_replicas[i].id > id)
			id = gamemode_replicas[i].id;
	memset(area, 0, sizeof(*area));
	area->data = (u8 *)calloc(1, size > 0 ? size : 1);
	if (!area->data)
		return NULL;
	MemcpyFromGuest(area->data, addr, size);
	area->id              = id + 1;
	area->size            = size;
	area->addr            = addr;
	area->updateTimestamp = now;
	area->mac             = *mac;
	gamemode_replica_count++;
	return area;
}

void gamemode_remove_replica(gamemode_area_t *area)
{
	const int after = gamemode_replica_count - 1 - (int)(area - gamemode_replicas);

	free(area->data);
	memmove(area, area + 1, after * sizeof(*area));
	gamemode_replica_count--;
}

bool gamemode_complete(void)
{
	return gamemode_replica_count == gamemode_joined.count - 1;
}

void gamemode_clear(void)
{
	int i;

	free(gamemode_master.data);
	memset(&gamemode_master, 0, sizeof(gamemode_master));
	for (i = 0; i < gamemode_replica_count; i++)
		free(gamemode_replicas[i].data);
	gamemode_replica_count  = 0;
	gamemode_joined.count   = 0;
	gamemode_required.count = 0;
}

/* --- ports --- */

static peer_port_t *find_port(const SceNetEtherAddr *mac)
{
	int i;

	for (i = 0; i < port_count; i++)
		if (same_mac(&ports[i].mac, mac))
			return &ports[i];
	return NULL;
}

int gamemode_port(const SceNetEtherAddr *mac, int otherwise)
{
	const peer_port_t *port = find_port(mac);

	return port ? port->port : otherwise;
}

void gamemode_set_port(const SceNetEtherAddr *mac, int port)
{
	peer_port_t *p = find_port(mac);

	if (!p)
	{
		/* The oldest makes room. */
		if (port_count == GAMEMODE_MEMBERS)
			gamemode_forget_port(&ports[0].mac);
		p      = &ports[port_count++];
		p->mac = *mac;
	}
	p->port = (u16)port;
}

void gamemode_forget_port(const SceNetEtherAddr *mac)
{
	peer_port_t *p = find_port(mac);

	if (!p)
		return;
	port_count--;
	memmove(p, p + 1, (port_count - (p - ports)) * sizeof(*p));
}

void gamemode_clear_ports(void)
{
	port_count = 0;
}

/* --- states --- */

static void area_state(PointerWrap *p, gamemode_area_t *area)
{
	bool there = area->data != NULL;

	STATE_DO(p, area->id);
	STATE_DO(p, area->size);
	STATE_DO(p, area->addr);
	STATE_DO(p, area->updateTimestamp);
	STATE_DO(p, area->dataUpdated);
	STATE_DO(p, area->dataSent);
	STATE_DO(p, area->mac);

	/* The data, if there is any */
	there = there && area->size > 0;
	STATE_DO(p, there);
	if (state_loading(p))
	{
		area->data = NULL;
		if (!there || state_failed(p))
			return;
		if (area->size > 0 && (size_t)area->size <= state_remaining(p))
			area->data = (u8 *)malloc(area->size);
		if (!area->data)
		{
			state_fail(p);
			return;
		}
	}
	if (there)
		state_do(p, area->data, area->size);
}

static void list_state(PointerWrap *p, mac_list_t *list)
{
	int count = state_count(p, list->count, sizeof(list->macs[0]));
	int i;

	if (!state_loading(p))
	{
		state_do(p, list->macs, count * sizeof(list->macs[0]));
		return;
	}
	list->count = 0;
	for (i = 0; i < count; i++)
	{
		SceNetEtherAddr mac;

		STATE_DO(p, mac);
		mac_list_add(list, &mac);
	}
}

void gamemode_do_state(PointerWrap *p)
{
	int count, i;

	area_state(p, &gamemode_master);
	count = state_count(p, gamemode_replica_count, 1);
	if (count > GAMEMODE_MEMBERS)
	{
		state_fail(p);
		return;
	}
	if (state_loading(p))
	{
		memset(gamemode_replicas, 0, sizeof(gamemode_replicas));
		gamemode_replica_count = count;
	}
	for (i = 0; i < count; i++)
		area_state(p, &gamemode_replicas[i]);
	list_state(p, &gamemode_required);
	list_state(p, &gamemode_joined);

	count = state_count(p, port_count, sizeof(SceNetEtherAddr) + sizeof(u16));
	if (state_loading(p))
		port_count = 0;
	for (i = 0; i < count; i++)
	{
		peer_port_t port;

		if (!state_loading(p))
			port = ports[i];
		STATE_DO(p, port.mac);
		STATE_DO(p, port.port);
		if (state_loading(p))
			gamemode_set_port(&port.mac, port.port);
	}
}
