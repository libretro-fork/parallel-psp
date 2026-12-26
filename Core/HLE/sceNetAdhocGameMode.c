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
/* Game mode: each player's area of memory is copied to the others'. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/LogC.h"
#include "Common/System/OSD.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/AdhocC.h"
#include "Core/HLE/AdhocInternal.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/GameMode.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/NetAdhocCommon.h"
#include "Core/HLE/proAdhoc.h"
#include "Core/MemMapC.h"

bool netAdhocGameModeEntered;
int gamemode_event = -1;

static void send_master(const gamemode_area_t *to, int *sent)
{
	*sent = adhoc_pdp_send_call(gameModeSocket, &to->mac, gamemode_port(&to->mac, ADHOC_GAMEMODE_PORT), gamemode_master.data, gamemode_master.size, 0, ADHOC_F_NONBLOCK);
}

static void send_to_all(int fd)
{
	int count = 0;
	int i, sent;

	for (i = 0; i < gamemode_replica_count; i++)
	{
		gamemode_area_t *area = &gamemode_replicas[i];

		if (!area->dataSent && (serverHasRelay || IsSocketReady(fd, false, true, NULL, 0) > 0))
		{
			send_master(area, &sent);
			if ((u32)sent != SCE_NET_ADHOC_ERROR_WOULD_BLOCK)
				area->dataSent = 1;
		}
		if (area->dataSent)
			count++;
	}
	if (count == gamemode_replica_count)
		gamemode_master.dataUpdated = 0;
}

/* Need to sync (send + recv) all players initial data (data from CreateMaster) after Master + All Replicas are created, and
 * before the first UpdateMaster / UpdateReplica is called for Star Wars The Force Unleashed to show the correct players
 * color on minimap (also prevent Starting issue on other GameMode games) */
static void sync_first_data(SceUID thread)
{
	const u64 now = coretiming_us();
	int received  = 0;
	u32 error     = 0;
	int i, sent;

	if (__KernelGetWaitID(thread, WAITTYPE_NET, &error) != GAMEMODE_WAITID || error != 0)
		return;
	for (i = 0; i < gamemode_replica_count; i++)
	{
		const gamemode_area_t *area = &gamemode_replicas[i];

		/* Either replicas new data has been received or that player has been disconnected */
		if (area->dataUpdated || area->updateTimestamp == 0)
			received++;
		/* Since we're able to receive data, now we're certain that remote player is listening and ready to receive data, so we
		 * send initial data one more time in case they're not listening yet on previous attempt (ie. Pocket Pool) */
		if (area->dataUpdated)
			send_master(area, &sent);
	}
	if (received == gamemode_replica_count)
	{
		const u32 value = __KernelGetWaitValue(thread, &error);

		if (error == 0)
			__KernelResumeThreadFromWait(thread, value);
	}
	/* Attempt to Re-Send initial Master data (in case previous packets were lost) */
	else if ((s64)(now - gamemode_master.updateTimestamp) > GAMEMODE_SYNC_TIMEOUT)
	{
		for (i = 0; i < gamemode_replica_count; i++)
		{
			if (!gamemode_replicas[i].dataUpdated && gamemode_replicas[i].updateTimestamp != 0)
				gamemode_replicas[i].dataSent = 0;
		}
		gamemode_master.updateTimestamp = now;
		gamemode_master.dataUpdated     = 1;
	}
}

static void receive_replica(int fd)
{
	SceNetEtherAddr mac;
	u16 port = ADHOC_GAMEMODE_PORT;
	s32 size = gameModeBuffSize;
	gamemode_area_t *area;

	if (!serverHasRelay && IsSocketReady(fd, true, false, NULL, 0) <= 0)
		return;
	if (adhoc_pdp_recv_call(gameModeSocket, &mac, &port, gameModeBuffer, &size, 0, ADHOC_F_NONBLOCK) < 0 || size <= 0)
		return;
	if (port != ADHOC_GAMEMODE_PORT && port != gamemode_port(&mac, 0))
	{
		char text[64];

		snprintf(text, sizeof(text), MAC_FORMAT ":%u -> %u (%u)", MAC_ARGS(&mac), port, ADHOC_GAMEMODE_PORT, portOffset);
		osd_message_translated("GM: Data from Unknown Port", text);
	}
	/* Keeping track of the source port for further communication, in case it was re-mapped by router or ISP for some reason. */
	gamemode_set_port(&mac, port);
	area = gamemode_find_mac(&mac);
	if (!area)
		return;
	memcpy(area->data, gameModeBuffer, MIN(area->size, size));
	area->dataUpdated     = 1;
	area->updateTimestamp = coretiming_us();
}

/* Those that wait for it go on. */
static void resume_waiting(SceUID thread)
{
	u32 error       = 0;
	const u32 value = __KernelGetWaitValue(thread, &error);

	if (error == 0)
		__KernelResumeThreadFromWait(thread, value);
}

void gamemode_notify(u64 userdata, int cycles_late)
{
	const SceUID thread = (SceUID)(userdata >> 32);

	if (!netAdhocGameModeEntered || !gamemode_master.data)
	{
		INFO_LOG(LOG_sceNet, "GameMode: the scheduler has ended (%d, %d)", gameModeSocket, gameModeBuffSize);
		resume_waiting(thread);
		return;
	}
	if (gamemode_complete())
	{
		/* Socket's buffer size should fit the largest size from master/replicas, so we waited until Master & all Replicas to be
		 * created first before creating the socket, since there are games (ie. Fading Shadows) that use different buffer size
		 * for Master and Replica. */
		if (gameModeSocket < 0 && !isZeroMAC(&gamemode_master.mac))
		{
			gameModeSocket = adhoc_pdp_create_call(&gamemode_master.mac, ADHOC_GAMEMODE_PORT, gameModeBuffSize, 0);
			if (gameModeSocket < 0)
			{
				ERROR_LOG(LOG_sceNet, "GameMode: Failed to create socket (Error %08x)", gameModeSocket);
				__KernelResumeThreadFromWait(thread, gameModeSocket);
				return;
			}
			INFO_LOG(LOG_sceNet, "GameMode: the scheduler has started (%d, %d)", gameModeSocket, gameModeBuffSize);
		}
		if (gameModeSocket >= 0)
		{
			const AdhocSocket *sock = adhoc_socket(gameModeSocket);

			if (!sock)
			{
				WARN_LOG(LOG_sceNet, "GameMode: Socket (%d) got deleted", gameModeSocket);
				resume_waiting(thread);
				return;
			}
			if (gamemode_master.dataUpdated)
				send_to_all(sock->data.pdp.id);
			else
				sync_first_data(thread);
			receive_replica(sock->data.pdp.id);
		}
	}
	coretiming_schedule(US_TO_CYCLES(GAMEMODE_UPDATE_INTERVAL) - cycles_late, gamemode_event, userdata);
}

/* What is received goes here first: the largest area has to fit. */
static bool make_room(int size)
{
	u8 *more;

	if (gameModeBuffer && size <= gameModeBuffSize)
		return true;
	size = MAX(size, gameModeBuffSize);
	more = (u8 *)realloc(gameModeBuffer, MAX(size, 1));
	if (!more)
		return false;
	gameModeBuffer   = more;
	gameModeBuffSize = size;
	return true;
}

/* 0, or an error */
static u32 not_in_game_mode(void)
{
	if (!netAdhocctlInited)
		return SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED;
	if (adhocctlCurrentMode != ADHOCCTL_MODE_GAMEMODE)
		return SCE_NET_ADHOC_ERROR_NOT_IN_GAMEMODE;
	if (!netAdhocGameModeEntered)
		return SCE_NET_ADHOCCTL_ERROR_NOT_ENTER_GAMEMODE;
	return 0;
}

/* Block current thread to sync initial master data after Master and all Replicas have been created */
static void wait_for_first_data(int result)
{
	if (gamemode_master.data && gamemode_complete() && coretiming_is_scheduled(gamemode_event))
		__KernelWaitCurThread(WAITTYPE_NET, GAMEMODE_WAITID, result, 0, false, "syncing master data");
}

/* This console's area */
int sceNetAdhocGameModeCreateMaster(u32 addr, int size)
{
	const u32 error = not_in_game_mode();
	u8 *data;

	if (error)
		return (int)hleLogError(LOG_sceNet, error);
	if (size < 0 || !IsValidAddress(addr) || !IsValidRange(addr, size))
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
	/* FIXME: Should we return a success instead? (need to test this on a homebrew) */
	if (gamemode_master.data)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOC_ERROR_ALREADY_CREATED);
	hleEatMicro(1000);

	data = make_room(size) ? (u8 *)malloc(MAX(size, 1)) : NULL;
	if (!data)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOC_ERROR_NOT_CREATED);
	MemcpyFromGuestUnchecked(data, addr, size);
	gamemode_master.id              = 0;
	gamemode_master.size            = size;
	gamemode_master.addr            = addr;
	gamemode_master.updateTimestamp = coretiming_us();
	gamemode_master.dataUpdated     = 1;
	gamemode_master.dataSent        = 0;
	gamemode_master.data            = data;
	getLocalMac(&gamemode_master.mac);
	if (!coretiming_is_scheduled(gamemode_event))
		coretiming_schedule(US_TO_CYCLES(GAMEMODE_INIT_DELAY), gamemode_event, ((u64)__KernelGetCurThread()) << 32);
	wait_for_first_data(0);
	/* returned an id just like CreateReplica? always return 0? */
	return (int)hleLogWarning(LOG_sceNet, 0, "UNTESTED");
}

/* Another's */
int sceNetAdhocGameModeCreateReplica(const char *mac, u32 addr, int size)
{
	const u32 error = not_in_game_mode();
	const SceNetAdhocctlPeerInfo *peer;
	gamemode_area_t *area;
	int id;

	if (error)
		return (int)hleLogError(LOG_sceNet, error);
	if (!mac || size < 0 || !IsValidAddress(addr) || !IsValidRange(addr, size))
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
	hleEatMicro(1000);

	area = gamemode_find_mac((const SceNetEtherAddr *)mac);
	if (area)
		return (int)hleLogWarning(LOG_sceNet, area->id, "it is there already");
	if (make_room(size))
		area = gamemode_add_replica((const SceNetEtherAddr *)mac, addr, size, coretiming_us());
	if (!area)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOC_ERROR_NOT_CREATED);
	/* One that has left already sends nothing to wait for */
	peer = findFriend(&area->mac);
	if (peer && peer->last_recv == 0)
		area->updateTimestamp = 0;
	id = area->id;
	wait_for_first_data(id);
	return (int)hleLogInfo(LOG_sceNet, id, "UNTESTED");
}

int sceNetAdhocGameModeUpdateMaster(void)
{
	const u32 error = not_in_game_mode();
	int i;

	if (error)
		return (int)hleLogError(LOG_sceNet, error);
	if (gamemode_master.data)
	{
		MemcpyFromGuest(gamemode_master.data, gamemode_master.addr, gamemode_master.size);
		gamemode_master.dataUpdated     = 1;
		gamemode_master.updateTimestamp = coretiming_us();
		for (i = 0; i < gamemode_replica_count; i++)
			gamemode_replicas[i].dataSent = 0;
	}
	hleEatMicro(100);
	return (int)hleLogDebug(LOG_sceNet, 0);
}

void gamemode_delete_master(void)
{
	if (coretiming_is_scheduled(gamemode_event))
		__KernelWaitCurThread(WAITTYPE_NET, GAMEMODE_WAITID, 0, 0, false, "deleting master data");
	free(gamemode_master.data);
	gamemode_forget_port(&gamemode_master.mac);
	memset(&gamemode_master, 0, sizeof(gamemode_master));
	if (gamemode_replica_count == 0)
	{
		NetAdhocPdp_Delete(gameModeSocket, 0);
		gameModeSocket = -1;
	}
}

int sceNetAdhocGameModeDeleteMaster(void)
{
	if (isZeroMAC(&gamemode_master.mac))
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOC_ERROR_NOT_CREATED);
	gamemode_delete_master();
	return (int)hleLogWarning(LOG_sceNet, 0, "UNTESTED");
}

/* Bomberman Panic Bomber is using 0/null on infoAddr, so i guess it's optional. */
int sceNetAdhocGameModeUpdateReplica(int id, u32 info_addr)
{
	const u32 error          = not_in_game_mode();
	gamemode_area_t *area    = gamemode_find_id(id);
	GameModeUpdateInfo *info = GUEST_PTR(GameModeUpdateInfo, info_addr);
	const u64 now            = coretiming_us();

	if (error)
		return (int)hleLogError(LOG_sceNet, error);
	if (!area)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOC_ERROR_NOT_CREATED);
	if (area->data && area->dataUpdated)
	{
		MemcpyToGuest(area->addr, area->data, area->size);
		area->dataUpdated = 0;
		if (info)
		{
			info->length    = sizeof(*info);
			info->updated   = 1;
			info->timeStamp = MAX(area->updateTimestamp, now - defaultLastRecvDelta);
		}
	}
	else if (info)
		info->updated = 0;
	hleEatMicro(100);
	return (int)hleLogDebug(LOG_sceNet, 0);
}

int sceNetAdhocGameModeDeleteReplica(int id)
{
	gamemode_area_t *area = gamemode_find_id(id);

	if (!area)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOC_ERROR_NOT_CREATED);
	gamemode_forget_port(&area->mac);
	gamemode_remove_replica(area);
	return (int)hleLogWarning(LOG_sceNet, 0, "UNTESTED");
}
