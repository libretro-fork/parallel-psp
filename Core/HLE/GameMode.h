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

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/AdhocC.h"

/* What the consoles share in ad hoc's game mode: each one's area is a replica on the others. */

/* ADHOCCTL_GAMEMODE_MAX_MEMBERS */
#define GAMEMODE_MEMBERS 16

typedef struct
{
	int id;                    /* started from 1 for a replica */
	int size;
	u32 addr;
	u64 updateTimestamp;       /* 0 for one that has left */
	int dataUpdated;
	int dataSent;
	SceNetEtherAddr mac;
	u8 *data;                  /* "size" bytes started from "addr" */
} gamemode_area_t;

typedef struct
{
	int count;
	SceNetEtherAddr macs[GAMEMODE_MEMBERS];
} mac_list_t;

#ifdef __cplusplus
extern "C" {
#endif

extern gamemode_area_t gamemode_master;
extern gamemode_area_t gamemode_replicas[GAMEMODE_MEMBERS];
extern int gamemode_replica_count;
/* Those that are to join, host first, and those that have */
extern mac_list_t gamemode_required;
extern mac_list_t gamemode_joined;

/* Where it is, or -1. The first byte doesn't count: some games (ie. Gran Turismo) tamper with it. */
int mac_list_find(const mac_list_t *list, const SceNetEtherAddr *mac);
/* Before the one at that place, or last. One too many is left out. */
void mac_list_insert(mac_list_t *list, int at, const SceNetEtherAddr *mac);
void mac_list_add(mac_list_t *list, const SceNetEtherAddr *mac);

/* NULL if there is none. */
gamemode_area_t *gamemode_find_id(int id);
gamemode_area_t *gamemode_find_mac(const SceNetEtherAddr *mac);
/* A copy of size bytes at addr. NULL if there are too many or there is no memory. */
gamemode_area_t *gamemode_add_replica(const SceNetEtherAddr *mac, u32 addr, int size, u64 now);
void gamemode_remove_replica(gamemode_area_t *area);
/* Every master and replica are there. */
bool gamemode_complete(void);

/* The port that a console's data comes from: it can have been re-mapped by its router. */
int gamemode_port(const SceNetEtherAddr *mac, int otherwise);
void gamemode_set_port(const SceNetEtherAddr *mac, int port);
void gamemode_forget_port(const SceNetEtherAddr *mac);
void gamemode_clear_ports(void);

/* All but the ports */
void gamemode_clear(void);
void gamemode_do_state(PointerWrap *p);

#ifdef __cplusplus
}
#endif
