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

#include <string.h>

#include <compat/msvc.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>

#include "Common/LogC.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/AdhocC.h"
#include "Core/HLE/AdhocInternal.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/GameMode.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/NetAdhocCommon.h"
#include "Core/HLE/adhoc_link.h"
#include "Core/HLE/proAdhoc.h"
#include "Core/HLE/sceKernelThread.h"
#include "Core/HLE/sceNetAdhoc.h"
#include "Core/HLE/sceNetAdhocMatching.h"
#include "Core/MemMapC.h"

/* As the console shows a player that it hears */
#define PEER_FLAGS 0x0400

bool netAdhocctlInited;

AdhocctlHandler adhocctl_handlers[MAX_ADHOCCTL_HANDLERS];
adhocctl_request_t adhocctl_requests[ADHOCCTL_REQUESTS];
adhocctl_event_t adhocctl_events[ADHOCCTL_EVENTS];
int adhocctl_event_count;
SceUID adhoc_thread;
int adhocctl_notify_event = -1;
int adhocctl_state_event  = -1;

static adhocctl_request_t *find_request(int uid)
{
	int i;

	for (i = 0; i < ADHOCCTL_REQUESTS; i++)
	{
		if (adhocctl_requests[i].uid == uid)
			return &adhocctl_requests[i];
	}
	return NULL;
}

/* True once it is out, or never will be. */
static bool send_request(adhocctl_request_t *request)
{
	/* The opcode, and the group's name */
	u8 packet[1 + ADHOCCTL_GROUPNAME_LEN];
	int length = 0;
	int error;

	packet[0] = request->opcode;
	memcpy(packet + 1, request->group.data, ADHOCCTL_GROUPNAME_LEN);
	if (request->opcode == OPCODE_CONNECT)
		length = sizeof(packet);
	else if (request->opcode == OPCODE_SCAN || request->opcode == OPCODE_DISCONNECT)
		length = 1;
	/* The friend finder logs in, and stops this from waiting any longer when it can't connect. */
	if (length == 0)
		return request->opcode != OPCODE_LOGIN || g_adhocServerConnected || g_adhocServerLoginFailed;
	if (isAdhocctlNeedLogin)
		return false;
	if (adhocOverLink)
	{
		if (SendToRoom(packet, length) < 0)
			return false;
	}
	else
	{
		if (IsSocketReady(MetaSocket(), false, true, NULL, 0) <= 0)
			return false;
		if (send(MetaSocket(), (const char *)packet, length, MSG_NOSIGNAL) < 0)
		{
			error = socket_errno;
			if (error == EAGAIN || error == EWOULDBLOCK)
				return false;
			DEBUG_LOG(LOG_sceNet, "The ad hoc server isn't told %d (%i)", request->opcode, error);
		}
	}
	request->opcode = 0;
	return true;
}

void adhocctl_notify(u64 userdata, int cycles_late)
{
	const SceUID thread = (SceUID)(userdata >> 32);
	const int uid       = (int)(u32)userdata;
	u32 result          = 0;
	u32 error           = 0;
	adhocctl_request_t *request;
	SceUID waits;

	FriendFinderProcess();

	request = find_request(uid);
	waits   = __KernelGetWaitID(thread, WAITTYPE_NET, &error);
	if (waits == 0 || error != 0)
	{
		WARN_LOG(LOG_sceNet, "Thread %i doesn't wait for adhocctl anymore (%08x)", thread, error);
		if (request)
			request->uid = 0;
		return;
	}
	/* From an old state, which has none. The game tries again. */
	if (!request)
	{
		WARN_LOG(LOG_sceNet, "Thread %i waits for adhocctl, with nothing to do", thread);
		__KernelResumeThreadFromWait(thread, SCE_NET_ADHOCCTL_ERROR_BUSY);
		return;
	}

	if (!config_wlan_enabled())
		result = SCE_NET_ADHOCCTL_ERROR_WLAN_SWITCH_OFF;
	else if (!send_request(request))
	{
		if (AdhocNowUs() - adhocctlStartTime <= (u64)adhocDefaultTimeout + ADHOC_RETRY_US)
		{
			coretiming_schedule(US_TO_CYCLES(ADHOC_RETRY_US) - cycles_late, adhocctl_notify_event, userdata);
			return;
		}
		if (request->opcode != OPCODE_LOGIN)
			result = SCE_NET_ADHOCCTL_ERROR_BUSY;
	}
	DEBUG_LOG(LOG_sceNet, "Adhocctl's thread %i goes on with %08x", thread, result);
	__KernelResumeThreadFromWait64(thread, result);
	request->uid = 0;
}

/* Blocks the thread until the ad hoc server has it. */
static int wait_for_server(int opcode, int usec, const char *reason)
{
	const int uid               = MetaSocket() <= 0 ? 1 : MetaSocket();
	adhocctl_request_t *request = find_request(uid) ? NULL : find_request(0);

	if (!request)
	{
		WARN_LOG(LOG_sceNet, "Adhocctl is busy with the server already");
		return (int)SCE_NET_ADHOCCTL_ERROR_BUSY;
	}
	adhocctlStartTime = AdhocNowUs();
	FriendFinderWake();
	request->uid    = uid;
	request->opcode = (u8)opcode;
	if (opcode == OPCODE_CONNECT)
		request->group = parameter.group_name;
	else
		memset(&request->group, 0, sizeof(request->group));
	coretiming_schedule(US_TO_CYCLES(usec), adhocctl_notify_event, ((u64)__KernelGetCurThread()) << 32 | (u32)uid);
	__KernelWaitCurThread(WAITTYPE_NET, uid, opcode, 0, false, reason);
	/* The thread gets another one if it fails. */
	return 0;
}

/* --- the game's handlers --- */

/* TODO: How many handlers can the PSP actually have for Adhocctl?
 * TODO: Should we allow the same handler to be added more than once?
 * FIXME: Do all Adhocctl HLE returning 0 and expecting error code through callback handler if there were error, instead of
 * returning error code through the HLE ? */
static u32 sceNetAdhocctlAddHandler(u32 func, u32 argument)
{
	int id = -1;
	int i;

	if (!IsValidAddress(func))
		return hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
	for (i = MAX_ADHOCCTL_HANDLERS - 1; i >= 0; i--)
	{
		if (adhocctl_handlers[i].entryPoint == func)
			return hleLogError(LOG_sceNet, 0, "it is there already"); /* Faking success */
		if (!adhocctl_handlers[i].entryPoint)
			id = i;
	}
	if (id < 0)
		return hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_TOO_MANY_HANDLERS);
	adhocctl_handlers[id].entryPoint = func;
	adhocctl_handlers[id].argument   = argument;
	return hleLogInfo(LOG_sceNet, id);
}

static u32 sceNetAdhocctlDelHandler(u32 id)
{
	if (!netAdhocctlInited)
		return hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED);
	if (id >= MAX_ADHOCCTL_HANDLERS || !adhocctl_handlers[id].entryPoint)
		return hleLogWarning(LOG_sceNet, 0, "Invalid Handler ID");
	adhocctl_handlers[id].entryPoint = 0;
	return hleLogInfo(LOG_sceNet, 0);
}

void __UpdateAdhocctlHandlers(u32 flag, u32 error)
{
	if (adhocctl_event_count == ADHOCCTL_EVENTS)
	{
		WARN_LOG(LOG_sceNet, "Adhocctl event %u is lost: the game takes none", flag);
		return;
	}
	adhocctl_events[adhocctl_event_count].flag  = flag;
	adhocctl_events[adhocctl_event_count].error = error;
	adhocctl_event_count++;
}

void adhocctl_state_change(u64 userdata, int cycles_late)
{
	const SceUID thread = (SceUID)(userdata >> 32);
	u32 error           = 0;
	const SceUID waits  = __KernelGetWaitID(thread, WAITTYPE_NET, &error);
	u32 state;
	int i;

	if (waits == 0 || error != 0)
	{
		WARN_LOG(LOG_sceNet, "Thread %i doesn't wait for adhocctl's state anymore (%08x)", thread, error);
		return;
	}
	state = __KernelGetWaitValue(thread, &error);
	if (error == 0)
	{
		adhocctlState = (int)state;
		/* FIXME: It seems Adhocctl is still busy within the Adhocctl Handler function (ie. during callbacks), so we should
		 * probably set isAdhocctlBusy to false after mispscall are fully executed (ie. in afterAction). But since Adhocctl
		 * Handler is optional, there might be cases where there are no handler thus no callback/mipcall being triggered, so we
		 * should probably need to set isAdhocctlBusy to false here too as a workaround (or may be there is internal handler by
		 * default?) */
		for (i = 0; i < MAX_ADHOCCTL_HANDLERS && !adhocctl_handlers[i].entryPoint; i++)
			;
		if (i == MAX_ADHOCCTL_HANDLERS)
			isAdhocctlBusy = false;
	}
	__KernelResumeThreadFromWait64(thread, 0);
}

/* The new state and how long it takes, in microseconds */
static int state_after(u32 flag, int *state)
{
	/* May need to add an extra delay if a certain I/O Timing method causing disconnection issue */
	int delay = adhocEventPollDelay;
	int i;

	switch (flag)
	{
		case ADHOCCTL_EVENT_CONNECT:
			*state = ADHOCCTL_STATE_CONNECTED;
			if (adhocConnectionType == ADHOC_CREATE)
				delay = adhocEventDelay; /* May affects Dissidia 012 and GTA VCS */
			else if (adhocConnectionType == ADHOC_CONNECT)
				delay = adhocEventDelay / 2;
			break;
		case ADHOCCTL_EVENT_SCAN: /* notified only when scan completed? */
			*state = ADHOCCTL_STATE_DISCONNECTED;
			break;
		case ADHOCCTL_EVENT_DISCONNECT:
			*state = ADHOCCTL_STATE_DISCONNECTED;
			delay  = adhocDefaultDelay; /* Tekken 5 expects AdhocctlDisconnect to be done within ~17ms (a frame?) */
			break;
		case ADHOCCTL_EVENT_GAME:
			*state = ADHOCCTL_STATE_GAMEMODE;
			/* TODO: Use blocking PTP connection to sync the timing just like official prx did (which is done before notifying
			 * user-defined Adhocctl Handlers)
			 * Workaround: Extra delay to prevent Joining player to progress faster than the Creator on Pocket Pool, but unbalanced
			 * delays could cause an issue on Shaun White Snowboarding :( */
			delay = adhocEventDelay;
			if (adhocConnectionType == ADHOC_JOIN)
				delay += adhocExtraDelay * 3;
			for (i = 0; i < gamemode_joined.count; i++)
				INFO_LOG(LOG_sceNet, "GameMode: player %d is " MAC_FORMAT, i, MAC_ARGS(&gamemode_joined.macs[i]));
			break;
		case ADHOCCTL_EVENT_DISCOVER:
			*state = ADHOCCTL_STATE_DISCOVER;
			break;
		case ADHOCCTL_EVENT_WOL_INTERRUPT:
			*state = ADHOCCTL_STATE_WOL;
			break;
		case ADHOCCTL_EVENT_ERROR:
			delay = adhocDefaultDelay * 3;
			break;
	}
	return delay;
}

/* What adhocctl's thread does all the time */
void __NetTriggerCallbacks(void)
{
	adhocctl_event_t event;
	int state = adhocctlState;
	int delay, i;

	FriendFinderProcess();
	hleSkipDeadbeef();

	/* FIXME: When Joining a group, Do we need to wait for group creator's peer data before triggering the callback to make
	 * sure the game not to thinks we're the group creator? */
	if (adhocctl_event_count == 0 || ((adhocctl_events[0].flag == ADHOCCTL_EVENT_CONNECT || adhocctl_events[0].flag == ADHOCCTL_EVENT_GAME)
		&& adhocConnectionType == ADHOC_JOIN && count_active_friends() == 0 && (s64)(AdhocNowUs() - adhocctlStartTime) <= adhocDefaultTimeout))
	{
		/* Must be delayed long enough whenever there is a pending callback. Should it be 100-500ms for Adhocctl Events? or Not
		 * Less than the delays on sceNetAdhocctl HLE? */
		hle_push_call("ThreadManForUser", "sceKernelDelayThread");
		sceKernelDelayThread(adhocDefaultDelay);
		hleNoLogVoid();
		return;
	}

	event = adhocctl_events[0];
	adhocctl_event_count--;
	memmove(adhocctl_events, adhocctl_events + 1, adhocctl_event_count * sizeof(adhocctl_events[0]));
	delay = state_after(event.flag, &state);
	for (i = 0; i < MAX_ADHOCCTL_HANDLERS; i++)
	{
		u32 args[3];
		u32 data[MIPS_ACTION_DATA];

		if (!adhocctl_handlers[i].entryPoint)
			continue;
		DEBUG_LOG(LOG_sceNet, "Adhocctl's handler %i gets event %u, error %08x", i, event.flag, event.error);
		args[0] = event.flag;
		args[1] = event.error;
		args[2] = adhocctl_handlers[i].argument;
		memset(data, 0, sizeof(data));
		data[0] = i;
		data[1] = event.flag;
		data[2] = args[2];
		hleEnqueueCall(adhocctl_handlers[i].entryPoint, 3, args, adhocctl_action(), data);
	}
	/* The state changes after a while, and before the handlers run. */
	coretiming_schedule(US_TO_CYCLES(delay), adhocctl_state_event, ((u64)__KernelGetCurThread()) << 32 | (event.flag + 1));
	__KernelWaitCurThread(WAITTYPE_NET, event.flag + 1, state, 0, false, "adhocctl callback state");
	hleNoLogVoid();
}

/* --- the library --- */

int sceNetAdhocctlInit(int stack_size, int priority, u32 product_addr)
{
	const SceNetAdhocctlAdhocId *product = GUEST_PTR(SceNetAdhocctlAdhocId, product_addr);

	/* FIXME: Returning 0x8002013a (SCE_KERNEL_ERROR_LIBRARY_NOT_YET_LINKED) without adhoc module loaded first?
	 * FIXME: Sometimes returning 0x80410601 (SCE_NET_ADHOC_ERROR_AUTH_ALREADY_INITIALIZED / Library module is already
	 * initialized ?) when AdhocctlTerm is not fully done? */
	if (netAdhocctlInited)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_ALREADY_INITIALIZED);
	if (product)
		product_code = *product;
	adhocctl_event_count = 0;
	/* needed for cleanup during AdhocctlTerm even when it failed to connect to Adhoc Server (since it's being faked as
	 * success) */
	netAdhocctlInited        = true;
	g_adhocServerLoginFailed = false;
	isAdhocctlNeedLogin      = true;
	FriendFinderWake();

	/* Create fake PSP Thread for callback
	 * TODO: Should use a separated threads for friendFinder, matchingEvent, and matchingInput and created on AdhocctlInit &
	 * AdhocMatchingStart instead of here */
	netAdhocValidateLoopMemory();
	adhoc_thread = __KernelCreateThread("AdhocThread", __KernelGetCurThreadModuleId(), dummyThreadHackAddr, priority, stack_size, PSP_THREAD_ATTR_USER, 0, true, NULL, NULL);
	if (adhoc_thread > 0)
		__KernelStartThread(adhoc_thread, 0, 0, false);
	FriendFinderStart();

	/* Need to make sure to be connected to Adhoc Server before returning to prevent GTA VCS failed to create/join a group and
	 * unable to see any game room */
	if (config_wlan_enabled() && !g_adhocServerConnected)
		return (int)hleLogDebugOrWarn(LOG_sceNet, wait_for_server(OPCODE_LOGIN, adhocDefaultDelay, "adhocctl init"));
	/* Give a little time for friendFinder thread to be ready before the game use the next sceNet functions */
	hleEatMicro(adhocDefaultDelay);
	return (int)hleLogDebug(LOG_sceNet, 0);
}

/* Out of the group. The server would kick one that isn't in one (ie. some games tries to disconnect more than once within a
 * short time). */
static int leave_group(void)
{
	const u8 opcode = OPCODE_DISCONNECT;
	int error       = 0;

	if (!netAdhocctlInited)
		return (int)SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED;
	/* We might need to have at least 16ms (1 frame?) delay before the game calls the next Adhocctl syscall for Tekken 6 not
	 * to stuck when exiting Lobby */
	hleEatMicro(16667);
	if (isAdhocctlBusy && coretiming_is_scheduled(adhocctl_notify_event))
		return (int)SCE_NET_ADHOCCTL_ERROR_BUSY;

	if (adhocctlState != ADHOCCTL_STATE_DISCONNECTED)
	{
		isAdhocctlBusy = true;
		memset(&parameter.group_name, 0, sizeof(parameter.group_name));
		if (adhocOverLink)
			error = SendToRoom(&opcode, 1) < 0 ? -1 : 0;
		else if (send(MetaSocket(), (const char *)&opcode, 1, MSG_NOSIGNAL) < 0)
			error = socket_errno;
		/* Sending may get socket error 10053 if the AdhocServer is already shutted down */
		if (error != 0 && error != EAGAIN && error != EWOULDBLOCK)
		{
			ERROR_LOG(LOG_sceNet, "Socket error (%i) when leaving the group", error);
			adhocctlState = ADHOCCTL_STATE_DISCONNECTED;
		}
		else if (error != 0)
		{
			if (!FriendFinderIsRunning())
				return (int)SCE_NET_ADHOCCTL_ERROR_BUSY;
			wait_for_server(OPCODE_DISCONNECT, 0, "adhocctl disconnect");
		}
	}

	/* since games are moving to a different a group when the mission started may be we shouldn't free all peers yet */
	friends_time_out();
	adhocctlCurrentMode = ADHOCCTL_MODE_NONE;
	/* Notify Event Handlers (even if we weren't connected, not doing this will freeze games like God Eater, which expect this
	 * behaviour)
	 * FIXME: When there are no handler the state will immediately became ADHOCCTL_STATE_DISCONNECTED ?
	 * Note: Metal Gear Acid [2] never register a handler until it's successfully connected to a group and have a connected
	 * socket to other player, thus there are no handlers here. */
	__UpdateAdhocctlHandlers(ADHOCCTL_EVENT_DISCONNECT, 0);
	/* some games might ignore returned value and always treat it as success, otherwise repeatedly calling this function */
	return 0;
}

int sceNetAdhocctlDisconnect(void)
{
	return (int)hleLogDebug(LOG_sceNet, leave_group());
}

int gamemode_exit(void)
{
	if (gameModeSocket > 0)
	{
		NetAdhocPdp_Delete(gameModeSocket, 0);
		gameModeSocket = -1;
	}
	deleteAllGMB();
	gamemode_clear_ports();
	adhocctlCurrentMode     = ADHOCCTL_MODE_NONE;
	netAdhocGameModeEntered = false;
	return leave_group();
}

static int sceNetAdhocctlExitGameMode(void)
{
	return (int)hleLogWarning(LOG_sceNet, gamemode_exit(), "UNTESTED");
}

void adhocctl_term(void)
{
	if (!netAdhocctlInited)
		return;
	/* Note: This might block current thread if the first attempt to send OPCODE_DISCONNECT to AdhocServer failed with EAGAIN
	 * error */
	if (adhocctlState != ADHOCCTL_STATE_DISCONNECTED)
	{
		if (netAdhocGameModeEntered)
			gamemode_exit();
		else
			leave_group();
	}
	FriendFinderStop();
	/* The ad hoc server would tell the others when the connection closes, whatever state we are in. */
	if (adhocOverLink)
		adhoclink_logout();

	/* TODO: May need to block current thread to make sure all Adhocctl callbacks have been fully executed before terminating
	 * Adhoc PSPThread. */
	gamemode_delete_master();
	deleteAllGMB();
	friends_free();
	memset(adhocctl_handlers, 0, sizeof(adhocctl_handlers));
	g_adhocServerConnected = false;
	CloseMetaSocket();
	/* kernelObjects may already been cleared early during a Shutdown */
	if (adhoc_thread > 0 && !string_is_equal(__KernelGetThreadName(adhoc_thread), "ERROR"))
	{
		__KernelStopThread(adhoc_thread, SCE_KERNEL_ERROR_THREAD_TERMINATED, "AdhocThread stopped");
		__KernelDeleteThread(adhoc_thread, SCE_KERNEL_ERROR_THREAD_TERMINATED, "AdhocThread deleted");
	}
	adhoc_thread        = 0;
	adhocctlCurrentMode = ADHOCCTL_MODE_NONE;
	isAdhocctlBusy      = false;
	netAdhocctlInited   = false;
}

int sceNetAdhocctlTerm(void)
{
	adhocctl_term();
	hleEatMicro(adhocDefaultDelay);
	return (int)hleLogInfo(LOG_sceNet, 0);
}

/* --- groups --- */

static bool in_a_group(void)
{
	return adhocctlState == ADHOCCTL_STATE_CONNECTED || adhocctlState == ADHOCCTL_STATE_GAMEMODE;
}

/* FIXME: When tested with JPCSP + official prx files it seems when adhocctl in a connected state (ie. joined to a group)
 * attempting to create/connect/join/scan will return a success (without doing anything?)
 * TODO: Valhalla Knights 2 need handler notification, but need to test this on games that doesn't use Adhocctl Handler too
 * (not sure if there are games like that tho) */
static int already_connected(void)
{
	__UpdateAdhocctlHandlers(ADHOCCTL_EVENT_ERROR, SCE_NET_ADHOCCTL_ERROR_ALREADY_CONNECTED);
	hleEatMicro(500);
	return 0;
}

static void begin_with_server(void)
{
	isAdhocctlBusy           = true;
	g_adhocServerLoginFailed = false;
	isAdhocctlNeedLogin      = true;
	FriendFinderWake();
}

/* FIXME: Scan probably not a blocking function since there is ADHOCCTL_STATE_SCANNING state that can be polled by the game,
 * right? But apparently it need to be delayed for Naruto Shippuden Ultimate Ninja Heroes 3 */
int sceNetAdhocctlScan(void)
{
	if (!config_wlan_enabled())
		return (int)hleLogError(LOG_sceNet, -1, "WLAN off");
	if (!netAdhocctlInited)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED);
	if (in_a_group())
		return (int)hleLogInfo(LOG_sceNet, already_connected());
	/* Only scan when in Disconnected state, otherwise AdhocServer will kick you out
	 * FIXME: Returning BUSY when previous adhocctl handler's callback is not fully executed yet, But returning success and
	 * notifying handler's callback with error (ie. ALREADY_CONNECTED) when previous adhocctl handler's callback is fully
	 * executed? Is there a case where error = BUSY sent through handler's callback? */
	if (adhocctlState != ADHOCCTL_STATE_DISCONNECTED || isAdhocctlBusy)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_BUSY);

	begin_with_server();
	adhocctlState       = ADHOCCTL_STATE_SCANNING;
	adhocctlCurrentMode = ADHOCCTL_MODE_NORMAL;
	networks_free(false);
	if (FriendFinderIsRunning())
		return (int)hleLogDebugOrError(LOG_sceNet, wait_for_server(OPCODE_SCAN, adhocDefaultDelay, "adhocctl scan"));
	adhocctlState = ADHOCCTL_STATE_DISCONNECTED;
	/* Not delaying here may cause Naruto Shippuden Ultimate Ninja Heroes 3 to get disconnected when the mission started */
	hleEatMicro(adhocDefaultDelay);
	/* FIXME: When tested using JPCSP + official prx files it seems sceNetAdhocctlScan switching to a different thread for at
	 * least 100ms after returning success and before executing the next line? */
	return (int)hleDelayResult(hleLogDebug(LOG_sceNet, 0), "scan delay", adhocEventPollDelay);
}

/* We can ignore minor connection process differences here
 * TODO: Adhoc Server may need to be changed to differentiate between Host/Create and Join, otherwise it can't support
 * multiple Host using the same Group name, thus causing one of the Host to be confused being treated as Join. */
static int enter_group(const char *group)
{
	if (!netAdhocctlInited)
		return (int)SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED;
	if (!validNetworkName(group))
		return (int)SCE_NET_ADHOC_ERROR_INVALID_ARG;
	if (in_a_group())
		return already_connected();
	/* May trigger the game (ie. Ford Street Racing) to call sceNetAdhocctlDisconnect */
	if (adhocctlState != ADHOCCTL_STATE_DISCONNECTED || isAdhocctlBusy)
		return (int)SCE_NET_ADHOCCTL_ERROR_BUSY;

	begin_with_server();
	memset(&parameter.group_name, 0, sizeof(parameter.group_name));
	if (group)
		memcpy(parameter.group_name.data, group, strnlen(group, ADHOCCTL_GROUPNAME_LEN));
	/* Wait for Status to be connected to prevent Ford Street Racing from Failed to create game session */
	if (FriendFinderIsRunning())
		return wait_for_server(OPCODE_CONNECT, adhocDefaultDelay, "adhocctl connect");

	/* Faking success, to prevent Full Auto 2 from freezing while Initializing Network. The Nickname needs the event to be
	 * shown on the screen. */
	adhocctlStartTime = AdhocNowUs();
	FriendFinderWake();
	if (adhocctlCurrentMode == ADHOCCTL_MODE_GAMEMODE)
	{
		adhocctlState = ADHOCCTL_STATE_GAMEMODE;
		__UpdateAdhocctlHandlers(ADHOCCTL_EVENT_GAME, 0);
	}
	else
	{
		adhocctlState = ADHOCCTL_STATE_CONNECTED;
		__UpdateAdhocctlHandlers(ADHOCCTL_EVENT_CONNECT, 0);
	}
	hleEatMicro(adhocDefaultDelay);
	/* FIXME: When tested using JPCSP + official prx files it seems sceNetAdhocctlCreate switching to a different thread for at
	 * least 100ms after returning success and before executing the next line. */
	return 0;
}

static int enter_normal_group(const char *group, int type)
{
	/* Not sure about the correct error code here. */
	if (!config_wlan_enabled())
		return -1;
	adhocctlCurrentMode = ADHOCCTL_MODE_NORMAL;
	adhocConnectionType = type;
	return enter_group(group);
}

int sceNetAdhocctlCreate(const char *group)
{
	return (int)hleLogInfo(LOG_sceNet, enter_normal_group(group, ADHOC_CREATE));
}

int sceNetAdhocctlConnect(const char *group)
{
	return (int)hleLogInfo(LOG_sceNet, enter_normal_group(group, ADHOC_CONNECT));
}

int sceNetAdhocctlJoin(u32 scan_info_addr)
{
	const SceNetAdhocctlScanInfoEmu *info = GUEST_PTR(SceNetAdhocctlScanInfoEmu, scan_info_addr);
	char group[ADHOCCTL_GROUPNAME_LEN + 1];

	if (!config_wlan_enabled())
		return (int)hleLogError(LOG_sceNet, -1, "WLAN off");
	if (!netAdhocctlInited)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED);
	if (!info)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
	memcpy(group, info->group_name.data, ADHOCCTL_GROUPNAME_LEN);
	group[ADHOCCTL_GROUPNAME_LEN] = 0;
	return (int)hleLogInfo(LOG_sceNet, enter_normal_group(group, ADHOC_JOIN), "group %s", group);
}

/* We have to wait for all the MACs to have joined to go into CONNECTED state
 *
 * FIXME: There seems to be an internal Adhocctl Handler on official prx (running on "SceNetAdhocctl" thread) that will try to
 * sync GameMode timings, by using blocking PTP socket. The creator:
 * 1). PtpListen (srcMacAddress=0x09F20CB4, srcPort=0x8001, bufSize=0x2000, retryDelay=0x30D40, retryCount=0x33, queue=0x1,
 *     unk1=0x0)
 * 2). PtpAccpet (peerMacAddr=0x09FE2020, peerPortAddr=0x09FE2010, timeout=0x765BB0, nonblock=0x0) - probably for each clients
 * 3). PtpSend (data=0x09F20E18, dataSizeAddr=0x09FE2094, timeout=0x627EDA, nonblock=0x0) - not sure what kind of data nor the
 *     size (more than 6 bytes)
 * 4). PtpFlush (timeout=0x2DC6C0, nonblock=0x0)
 * 5 & 6). PtpClose (accepted socket & listen socket)
 * One that joins:
 * 1). PtpOpen (srcMacAddress=0x09FE2080, srcPort=0x8001, destMacAddress=0x09F20CB4, destPort=0x8001, bufSize=0x2000,
 *     retryDelay=0x30D40, retryCount=0x33, unk1=0x0)
 * 2). PtpConnect (timeout=0x874CAC, nonblock=0x0) - to host/creator
 * 3). PtpRecv (data=0x09F20E18, dataSizeAddr=0x09FE2044, timeout=0x647553, nonblock=0x0) - repeated until data fully received
 *     with data address/offset adjusted (increased) and timeout adjusted (decreased), probably also adjusted data size
 *     (decreased) on each call
 * 4). PtpClose
 * When timeout reached, notify user-defined Adhocctl Handlers with ERROR event (SCE_NET_ADHOC_ERROR_TIMEOUT) instead of
 * GAMEMODE event */
static int enter_game_mode(const char *group, int type, u32 timeout)
{
	adhocctlCurrentMode          = ADHOCCTL_MODE_GAMEMODE;
	adhocConnectionType          = type;
	netAdhocGameModeEntered      = true;
	netAdhocEnterGameModeTimeout = (int)timeout;
	FriendFinderWake();
	return enter_group(group);
}

/* As a host. The members are their MAC addresses, this console's first. */
static int create_game_mode(const char *group, int type, int count, u32 members_addr, u32 timeout)
{
	const SceNetEtherAddr *members;
	SceNetEtherAddr own;
	int i;

	if (!netAdhocctlInited)
		return (int)SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED;
	if (type < ADHOCCTL_GAMETYPE_1A || type > ADHOCCTL_GAMETYPE_2A || count < 2 || count > ADHOCCTL_GAMEMODE_MAX_MEMBERS || (type == ADHOCCTL_GAMETYPE_1A && count > 4))
		return (int)SCE_NET_ADHOCCTL_ERROR_INVALID_ARG;
	if (!IsValidRange(members_addr, count * sizeof(*members)))
		return (int)SCE_NET_ADHOCCTL_ERROR_INVALID_ARG;
	deleteAllGMB();
	gamemode_clear_ports();
	members = (const SceNetEtherAddr *)GetPointerUnchecked(members_addr);
	for (i = 0; i < count; i++)
		mac_list_add(&gamemode_required, &members[i]);
	getLocalMac(&own);
	mac_list_add(&gamemode_joined, &own);
	return enter_game_mode(group, ADHOC_CREATE, timeout);
}

static int sceNetAdhocctlCreateEnterGameMode(const char *group, int type, int count, u32 members_addr, int timeout, int flag)
{
	return (int)hleLogInfo(LOG_sceNet, create_game_mode(group, type, count, members_addr, timeout), "UNTESTED");
}

/* We don't really need the Minimum User Check */
static int sceNetAdhocctlCreateEnterGameModeMin(const char *group, int type, int min_count, int count, u32 members_addr, u32 timeout, int flag)
{
	return (int)hleLogInfo(LOG_sceNet, create_game_mode(group, type, count, members_addr, timeout), "UNTESTED");
}

static int sceNetAdhocctlJoinEnterGameMode(const char *group, const char *host, int timeout, int flag)
{
	if (!netAdhocctlInited)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED);
	if (!host)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
	deleteAllGMB();
	mac_list_add(&gamemode_joined, (const SceNetEtherAddr *)host);
	return (int)hleLogInfo(LOG_sceNet, enter_game_mode(group, ADHOC_JOIN, timeout), "UNTESTED");
}

/* --- what there is to know --- */

int NetAdhocctl_GetState(void)
{
	return adhocctlState;
}

static int sceNetAdhocctlGetState(u32 state_addr)
{
	if (!netAdhocctlInited)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED);
	if (!IsValidRange(state_addr, 4))
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
	WriteUnchecked_U32(adhocctlState, state_addr);
	return (int)hleLogVerbose(LOG_sceNet, 0, "state = %d", adhocctlState);
}

static int sceNetAdhocctlGetParameter(u32 addr)
{
	SceNetAdhocctlParameter *out = GUEST_PTR(SceNetAdhocctlParameter, addr);

	parameter.nickname.data[ADHOCCTL_NICKNAME_LEN - 1] = 0;
	if (!config_wlan_enabled())
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_DISCONNECTED);
	if (!netAdhocctlInited)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED);
	if (!out)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
	*out = parameter;
	return (int)hleLogDebug(LOG_sceNet, 0);
}

static int sceNetAdhocctlGetAdhocId(u32 addr)
{
	SceNetAdhocctlAdhocId *out = GUEST_PTR(SceNetAdhocctlAdhocId, addr);

	if (!netAdhocctlInited)
		return (int)hleLogDebug(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED);
	if (!out)
		return (int)hleLogDebug(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
	*out = product_code;
	return (int)hleLogDebug(LOG_sceNet, 0);
}

/* The entries of a list that the game has room for, which begins as zeros. -1 if the room isn't all in memory. */
static int list_room(u32 size_addr, u32 addr, u32 entry)
{
	const u32 size = ReadUnchecked_U32(size_addr);

	if (!IsValidRange(addr, size))
		return -1;
	memset(GetPointerWriteUnchecked(addr), 0, size);
	return (int)(size / entry);
}

/* An entry begins with the address of the next one, 0 in the last. */
static u32 list_entry(u32 addr, u32 entry, int index)
{
	const u32 at = addr + index * entry;

	if (index > 0)
		WriteUnchecked_U32(at, at - entry);
	return at;
}

int sceNetAdhocctlGetScanInfo(u32 size_addr, u32 addr)
{
	const u32 entry = sizeof(SceNetAdhocctlScanInfoEmu);
	const SceNetAdhocctlScanInfo *group;
	int found = 0;
	int room;

	if (!config_wlan_enabled())
		return (int)hleLogWarning(LOG_sceNet, 0, "WLAN off");
	if (!netAdhocctlInited)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED);
	if (!IsValidRange(size_addr, 4))
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
	/* FIXME: When already connected to a group GetScanInfo will return size = 0 ? or may be only hides the group created by
	 * it's self? */
	if (!in_a_group())
	{
		if (!IsValidAddress(addr))
			found = count_networks();
		else
		{
			room = list_room(size_addr, addr, entry);
			if (room < 0)
				return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
			for (group = networks; group && found < room; group = group->next)
			{
				SceNetAdhocctlScanInfoEmu *out = (SceNetAdhocctlScanInfoEmu *)GetPointerWriteUnchecked(list_entry(addr, entry, found++));

				out->group_name = group->group_name;
				out->bssid      = group->bssid;
				out->mode       = group->mode;
				/* Ridge Racer 2 will ignore any groups with channel 0 or that doesn't matched with channel value returned from
				 * sceUtilityGetSystemParamInt (which mean sceUtilityGetSystemParamInt must not return channel 0 when connected to a
				 * network?) */
				out->channel    = group->channel;
			}
		}
	}
	WriteUnchecked_U32(found * entry, size_addr);
	hleEatMicro(200);
	return (int)hleLogDebug(LOG_sceNet, 0, "%d groups", found);
}

/* It doesn't look as if nothing had come from it for long. */
static u64 just_now(void)
{
	return coretiming_us() - defaultLastRecvDelta;
}

static void write_peer(u32 at, const SceNetAdhocctlNickname *nickname, const SceNetEtherAddr *mac, u64 last_recv)
{
	SceNetAdhocctlPeerInfoEmu *out = (SceNetAdhocctlPeerInfoEmu *)GetPointerWriteUnchecked(at);

	out->next      = 0;
	out->nickname  = *nickname;
	out->nickname.data[ADHOCCTL_NICKNAME_LEN - 1] = 0;
	out->mac_addr  = *mac;
	out->padding   = 0;
	out->flags     = PEER_FLAGS;
	out->last_recv = last_recv; /* This timestamp is important issue on Dissidia 012 */
}

static void write_own(u32 at, const SceNetAdhocctlNickname *nickname, const SceNetEtherAddr *mac)
{
	write_peer(at, nickname, mac, (u64)MAX((s64)just_now(), 0));
}

static void write_friend(u32 at, SceNetAdhocctlPeerInfo *peer)
{
	const u64 now = just_now();

	if (peer->last_recv < now)
		peer->last_recv = now;
	write_peer(at, &peer->nickname, &peer->mac_addr, peer->last_recv);
}

static bool has_name(const SceNetAdhocctlNickname *nickname, const char *name)
{
	return strncmp((const char *)nickname->data, name, ADHOCCTL_NICKNAME_LEN) == 0;
}

static int sceNetAdhocctlGetNameByAddr(const char *mac, u32 name_addr)
{
	SceNetAdhocctlNickname *out = GUEST_PTR(SceNetAdhocctlNickname, name_addr);
	const SceNetAdhocctlPeerInfo *peer;

	if (!netAdhocctlInited)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED);
	if (!mac || !out)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
	if (isLocalMAC((const SceNetEtherAddr *)mac))
	{
		*out = parameter.nickname;
		return (int)hleLogDebug(LOG_sceNet, 0);
	}
	for (peer = friends; peer; peer = peer->next)
	{
		if (peer->last_recv != 0 && isMacMatch(&peer->mac_addr, (const SceNetEtherAddr *)mac))
		{
			*out = peer->nickname;
			return (int)hleLogDebug(LOG_sceNet, 0);
		}
	}
	return (int)hleLogDebug(LOG_sceNet, SCE_NET_ADHOC_ERROR_NO_ENTRY);
}

static int sceNetAdhocctlGetPeerInfo(const char *mac, int size, u32 addr)
{
	u32 result = SCE_NET_ADHOC_ERROR_NO_ENTRY;

	if (!config_wlan_enabled())
		return (int)hleLogError(LOG_sceNet, -1, "WLAN off");
	if (!netAdhocctlInited)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED);
	if (!mac || size < (int)sizeof(SceNetAdhocctlPeerInfoEmu) || !IsValidRange(addr, sizeof(SceNetAdhocctlPeerInfoEmu)))
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
	if (isLocalMAC((const SceNetEtherAddr *)mac))
	{
		SceNetAdhocctlNickname nickname;

		memset(&nickname, 0, sizeof(nickname));
		strlcpy((char *)nickname.data, config_nickname(), sizeof(nickname.data));
		write_own(addr, &nickname, (const SceNetEtherAddr *)mac);
		result = 0;
	}
	else
	{
		SceNetAdhocctlPeerInfo *peer = findFriend((const SceNetEtherAddr *)mac);

		if (peer && peer->last_recv != 0)
		{
			write_friend(addr, peer);
			/* As the game has it */
			((SceNetAdhocctlPeerInfoEmu *)GetPointerWriteUnchecked(addr))->mac_addr = *(const SceNetEtherAddr *)mac;
			result = 0;
		}
	}
	hleEatMicro(50);
	return (int)hleLogVerbose(LOG_sceNet, result);
}

/* FIXME: Sometimes returing 0x80410682 when Adhocctl is still BUSY or before AdhocctlGetState became ADHOCCTL_STATE_CONNECTED
 * or related to Auth/Library ?
 * FIXME: When the buffer is smaller than what all of them take, simply return buffer size = 0 without filling the buffer? */
static int sceNetAdhocctlGetPeerList(u32 size_addr, u32 addr)
{
	const u32 entry = sizeof(SceNetAdhocctlPeerInfoEmu);
	SceNetAdhocctlPeerInfo *peer;
	int found = 0;
	int room;

	if (!config_wlan_enabled())
		return (int)hleLogError(LOG_sceNet, -1, "WLAN off");
	if (!netAdhocctlInited)
		return (int)hleLogDebug(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED);
	if (!IsValidRange(size_addr, 4))
		return (int)hleLogDebug(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
	if (!IsValidAddress(addr))
		found = count_active_friends();
	else
	{
		room = list_room(size_addr, addr, entry);
		if (room < 0)
			return (int)hleLogDebug(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
		for (peer = friends; peer && found < room; peer = peer->next)
		{
			if (peer->last_recv != 0)
				write_friend(list_entry(addr, entry, found++), peer);
		}
	}
	WriteUnchecked_U32(found * entry, size_addr);
	/* seems to have different thread running within the delay duration */
	return (int)hleDelayResult(hleLogDebug(LOG_sceNet, 0, "%d peers", found), "delay 100 ~ 1000us", 100);
}

static int sceNetAdhocctlGetAddrByName(const char *name, u32 size_addr, u32 addr)
{
	const u32 entry = sizeof(SceNetAdhocctlPeerInfoEmu);
	SceNetAdhocctlPeerInfo *peer;
	int found = 0;
	int room;

	if (!name || !IsValidRange(size_addr, 4))
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
	if (!netAdhocctlInited)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED);
	if (!IsValidAddress(addr))
		found = getNicknameCount(name);
	else
	{
		room = list_room(size_addr, addr, entry);
		if (room < 0)
			return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
		if (room > 0 && has_name(&parameter.nickname, name))
		{
			SceNetEtherAddr own;

			getLocalMac(&own);
			write_own(list_entry(addr, entry, found++), &parameter.nickname, &own);
		}
		for (peer = friends; peer && found < room; peer = peer->next)
		{
			if (peer->last_recv != 0 && has_name(&peer->nickname, name))
				write_friend(list_entry(addr, entry, found++), peer);
		}
	}
	WriteUnchecked_U32(found * entry, size_addr);
	/* FIXME: Might have similar delay with GetPeerList? need to know which games using this tho */
	return (int)hleDelayResult(hleLogDebug(LOG_sceNet, 0, "UNTESTED, %d peers", found), "delay 100 ~ 1000us", 100);
}

/* The players of game mode */
static int sceNetAdhocctlGetGameModeInfo(u32 addr)
{
	SceNetAdhocctlGameModeInfo *out = GUEST_PTR(SceNetAdhocctlGameModeInfo, addr);
	int i;

	if (!netAdhocctlInited)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED);
	if (!out)
		return (int)hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_INVALID_ARG);
	out->num = gamemode_joined.count;
	for (i = 0; i < gamemode_joined.count; i++)
		out->members[i] = gamemode_joined.macs[i];
	hleEatMicro(100);
	return (int)hleLogDebug(LOG_sceNet, 0);
}

/* --- AdhocC.h --- */

bool adhoc_group_tried(void)
{
	return adhocctlCurrentMode != ADHOCCTL_MODE_NONE;
}

int adhoc_wlan_channel(void)
{
	return config_adhoc_channel() ? config_adhoc_channel() : defaultWlanChannel;
}

void adhoc_grouping_init(int stack_size, int priority, u32 product)
{
	hle_push_call("sceNetAdhocctl", "sceNetAdhocctlInit");
	sceNetAdhocctlInit(stack_size, priority, product);
}

int adhoc_grouping_connect(void)
{
	hle_push_call("sceNetAdhocctl", "sceNetAdhocctlConnect");
	return sceNetAdhocctlConnect("INFRA");
}

void adhoc_grouping_disconnect(void)
{
	hle_push_call("sceNetAdhocctl", "sceNetAdhocctlDisconnect");
	sceNetAdhocctlDisconnect();
}

void adhoc_grouping_term(void)
{
	hle_push_call("sceNetAdhocctl", "sceNetAdhocctlTerm");
	sceNetAdhocctlTerm();
}

HLE_WRAP3(HLE_RET, sceNetAdhocctlInit, N, N, N)
HLE_WRAP0(HLE_RET, sceNetAdhocctlTerm)
HLE_WRAP2(HLE_RET, sceNetAdhocctlAddHandler, N, N)
HLE_WRAP1(HLE_RET, sceNetAdhocctlDelHandler, N)
HLE_WRAP0(HLE_RET, sceNetAdhocctlDisconnect)
HLE_WRAP1(HLE_RET, sceNetAdhocctlConnect, S)
HLE_WRAP0(HLE_RET, sceNetAdhocctlScan)
HLE_WRAP1(HLE_RET, sceNetAdhocctlGetState, N)
HLE_WRAP2(HLE_RET, sceNetAdhocctlGetNameByAddr, S, N)
HLE_WRAP1(HLE_RET, sceNetAdhocctlGetParameter, N)
HLE_WRAP2(HLE_RET, sceNetAdhocctlGetScanInfo, N, N)
HLE_WRAP1(HLE_RET, sceNetAdhocctlJoin, N)
HLE_WRAP3(HLE_RET, sceNetAdhocctlGetPeerInfo, S, N, N)
HLE_WRAP1(HLE_RET, sceNetAdhocctlCreate, S)
HLE_WRAP6(HLE_RET, sceNetAdhocctlCreateEnterGameMode, S, N, N, N, N, N)
HLE_WRAP4(HLE_RET, sceNetAdhocctlJoinEnterGameMode, S, S, N, N)
HLE_WRAP0(HLE_RET, sceNetAdhocctlExitGameMode)
HLE_WRAP2(HLE_RET, sceNetAdhocctlGetPeerList, N, N)
HLE_WRAP1(HLE_RET, sceNetAdhocctlGetAdhocId, N)
HLE_WRAP1(HLE_RET, sceNetAdhocctlGetGameModeInfo, N)
HLE_WRAP3(HLE_RET, sceNetAdhocctlGetAddrByName, S, N, N)
HLE_WRAP7(HLE_RET, sceNetAdhocctlCreateEnterGameModeMin, S, N, N, N, N, N, N)

static const HLEFunction sceNetAdhocctl[] =
{
	{0XE26F226E, Wrap_sceNetAdhocctlInit,                       "sceNetAdhocctlInit",                     'x', "iix"      },
	{0X9D689E13, Wrap_sceNetAdhocctlTerm,                       "sceNetAdhocctlTerm",                     'i', ""         },
	{0X20B317A0, Wrap_sceNetAdhocctlAddHandler,                 "sceNetAdhocctlAddHandler",               'x', "xx"       },
	{0X6402490B, Wrap_sceNetAdhocctlDelHandler,                 "sceNetAdhocctlDelHandler",               'x', "x"        },
	{0X34401D65, Wrap_sceNetAdhocctlDisconnect,                 "sceNetAdhocctlDisconnect",               'x', ""         },
	{0X0AD043ED, Wrap_sceNetAdhocctlConnect,                    "sceNetAdhocctlConnect",                  'i', "s"        },
	{0X08FFF7A0, Wrap_sceNetAdhocctlScan,                       "sceNetAdhocctlScan",                     'i', ""         },
	{0X75ECD386, Wrap_sceNetAdhocctlGetState,                   "sceNetAdhocctlGetState",                 'i', "x"        },
	{0X8916C003, Wrap_sceNetAdhocctlGetNameByAddr,              "sceNetAdhocctlGetNameByAddr",            'i', "sx"       },
	{0XDED9D28E, Wrap_sceNetAdhocctlGetParameter,               "sceNetAdhocctlGetParameter",             'i', "x"        },
	{0X81AEE1BE, Wrap_sceNetAdhocctlGetScanInfo,                "sceNetAdhocctlGetScanInfo",              'i', "xx"       },
	{0X5E7F79C9, Wrap_sceNetAdhocctlJoin,                       "sceNetAdhocctlJoin",                     'i', "x"        },
	{0X8DB83FDC, Wrap_sceNetAdhocctlGetPeerInfo,                "sceNetAdhocctlGetPeerInfo",              'i', "six"      },
	{0XEC0635C1, Wrap_sceNetAdhocctlCreate,                     "sceNetAdhocctlCreate",                   'i', "s"        },
	{0XA5C055CE, Wrap_sceNetAdhocctlCreateEnterGameMode,        "sceNetAdhocctlCreateEnterGameMode",      'i', "siixii"   },
	{0X1FF89745, Wrap_sceNetAdhocctlJoinEnterGameMode,          "sceNetAdhocctlJoinEnterGameMode",        'i', "ssii"     },
	{0XCF8E084D, Wrap_sceNetAdhocctlExitGameMode,               "sceNetAdhocctlExitGameMode",             'i', ""         },
	{0XE162CB14, Wrap_sceNetAdhocctlGetPeerList,                "sceNetAdhocctlGetPeerList",              'i', "xx"       },
	{0X362CBE8F, Wrap_sceNetAdhocctlGetAdhocId,                 "sceNetAdhocctlGetAdhocId",               'i', "x"        },
	{0X5A014CE0, Wrap_sceNetAdhocctlGetGameModeInfo,            "sceNetAdhocctlGetGameModeInfo",          'i', "x"        },
	{0X99560ABE, Wrap_sceNetAdhocctlGetAddrByName,              "sceNetAdhocctlGetAddrByName",            'i', "sxx"      },
	{0XB0B80E80, Wrap_sceNetAdhocctlCreateEnterGameModeMin,     "sceNetAdhocctlCreateEnterGameModeMin",   'i', "siiixxi"  }, /* ?? */
};

void Register_sceNetAdhocctl(void)
{
	RegisterHLEModule("sceNetAdhocctl", ARRAY_SIZE(sceNetAdhocctl), sceNetAdhocctl);
}
