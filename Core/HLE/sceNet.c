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

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/msvc.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>

#include "Common/LogC.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/InfraDNS.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/NetWaits.h"
#include "Core/HLE/sceKernelThread.h"
#include "Core/HLE/sceNet.h"
#include "Core/HLE/sceNetApctl.h"
#include "Core/HLE/sceNetInet.h"
#include "Core/HLE/sceNetResolver.h"
#include "Core/HLE/sceNp.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemMapC.h"
#include "Core/Util/BlockAllocator.h"

#define WIFI_NAME          "Wifi" /* fake AP/hotspot */
#define NO_IP              "0.0.0.0" /* Driver 76 needs a dot formatted IP instead of a zeroed buffer */

/* TODO: Determine how many handlers we can actually have */
#define APCTL_HANDLERS     32

#define APCTL_LOOP_TAG     "apctlThreadHack"

/* SceNetAdhocctlAdhocId: the type of the ID, 9 characters of it, and padding */
#define ADHOC_ID_SIZE      16
#define ADHOC_ID_CHARS     9

/* These two and malloc_stat_t are in states as they are. */
typedef struct
{
	u32 entry;                 /* 0 if there is none */
	u32 argument;
} handler_t;

typedef struct
{
	u32 data[5];               /* old state, new state, event, error, argument */
} event_t;

typedef struct
{
	s32 pool;                  /* On Vantage Master Portable this is 0x1ffe0, while the poolSize arg on sceNetInit was 0x20000 */
	s32 maximum;               /* On Vantage Master Portable this is 0x4050, Footprint of Highest amount allocated so far? */
	s32 free;                  /* On Vantage Master Portable this is 0x1f300, VMP compares this value with required size before sending data */
} malloc_stat_t;

bool g_netInited;
bool g_netApctlInited;
SceNetApctlInfoInternal netApctlInfo;
u32 netApctlState;

static u32 drop_rate;
static u32 drop_duration;
static u32 pool_addr;
static u32 thread1_addr;
static u32 thread2_addr;
static malloc_stat_t malloc_stat;

/* The place is the ID. */
static handler_t handlers[APCTL_HANDLERS];

static int apctl_config;       /* the one that is connected with */
static u32 adhoc_id_addr;
static u32 loop_addr;
static u32 loop_code[3];
static SceUID apctl_thread;
static int state_event = -1;
static int handler_action;

/* What is to happen, in order. Each has the next one put before the others. */
static event_t *events;
static int event_count;
static int event_size;

static void default_info(void);

static int unimplemented(void)
{
	return hleLogError(LOG_sceNet, 0, "UNIMPL");
}

/* --- events --- */

static event_t *add_event(bool first, u32 old_state, u32 new_state, u32 event)
{
	event_t *e;

	if (event_count == event_size)
	{
		const int size = event_size ? event_size * 2 : 16;

		e = (event_t *)realloc(events, size * sizeof(*events));
		if (!e)
			return NULL;
		events     = e;
		event_size = size;
	}
	e = &events[first ? 0 : event_count];
	if (first)
		memmove(events + 1, events, event_count * sizeof(*events));
	event_count++;
	e->data[0] = old_state;
	e->data[1] = new_state;
	e->data[2] = event;
	e->data[3] = 0;
	e->data[4] = 0;
	return e;
}

/* After an Apctl handler: its ID, the old and the new state, the event, the error and the argument. */
static void after_handler_state(PointerWrap *p, u32 *data)
{
	if (!state_section(p, "AfterApctlMipsCall", 1, 1))
		return;
	state_do(p, data, 6 * sizeof(u32));
	state_section_end(p, "AfterApctlMipsCall");
}

static void after_handler_run(const u32 *data, mips_result_t *result)
{
	(void)result;
	DEBUG_LOG(LOG_sceNet, "After Apctl handler %i: old state %d, new state %d, event %d, error %d, argument %08x, result %08x",
			data[0], data[1], data[2], data[3], data[4], data[5], currentMIPS->r[MIPS_REG_V0]);
}

static const mips_action_type_t after_handler = { after_handler_run, after_handler_state };

static void set_state(u64 userdata, int cycles_late)
{
	const SceUID thread = (SceUID)(userdata >> 32);
	const int id        = (int)(userdata & 0xFFFFFFFF);
	u32 error           = 0;
	const SceUID wait   = __KernelGetWaitID(thread, WAITTYPE_NET, &error);
	u32 state;

	(void)cycles_late;
	if (wait == 0 || error != 0)
	{
		WARN_LOG(LOG_sceNet, "sceNetApctl State WaitID(%i) on Thread(%i) already woken up? (error: %08x)", id, thread, error);
		return;
	}
	state = __KernelGetWaitValue(thread, &error);
	if (error == 0)
		netApctlState = state;
	__KernelResumeThreadFromWait64(thread, 0);
	DEBUG_LOG(LOG_sceNet, "Apctl event %d is over, state: %d", id - 1, netApctlState);
}

/* --- all of the network --- */

u32 net_make_loop(u32 *code, const char *module, const char *func, const char *tag)
{
	u32 size = 3 * sizeof(u32);
	u32 addr;

	code[0] = hle_syscall_op_by_name(module, func);
	code[1] = MIPS_MAKE_B(-2);
	code[2] = MIPS_MAKE_NOP();
	addr    = block_alloc(&kernelMemory, &size, false, tag);
	/* This area will be cleared again after loading an old savestate :( */
	MemcpyToGuest(addr, code, 3 * sizeof(u32));
	return addr;
}

static void reset(void)
{
	g_netInited   = false;
	netInetInited = false; /* shouldn't this actually do something? */
	memset(&malloc_stat, 0, sizeof(malloc_stat));
}

void __NetInit(void)
{
	infra_dns_reset();
	/* Windows: Assuming WSAStartup already called beforehand */
	adhoc_init();
	reset();
	g_netApctlInited = false;
	netApctlState    = PSP_NET_APCTL_STATE_DISCONNECTED;
	state_event      = coretiming_register("__ApctlState", set_state);
	event_count      = 0;
	memset(handlers, 0, sizeof(handlers));
	memset(&netApctlInfo, 0, sizeof(netApctlInfo));

	/* Newer one should be placed last to prevent callbacks going to the wrong after action after loading from old
	 * save state */
	adhoc_init_callbacks();
	loop_addr      = net_make_loop(loop_code, "sceNetApctl", "__NetApctlCallbacks", APCTL_LOOP_TAG);
	handler_action = mips_action_register(&after_handler);
	__NetWaitsInit();
}

static u32 alloc_user(u32 size, bool from_top, const char *name)
{
	const u32 addr = block_alloc(&userMemory, &size, from_top, name);

	return addr == (u32)-1 ? 0 : addr;
}

static void free_user(u32 *addr)
{
	if (*addr != 0)
		block_free(&userMemory, *addr);
	*addr = 0;
}

static void apctl_term(void)
{
	if (g_netApctlInited)
		adhoc_grouping_term();
	free_user(&adhoc_id_addr);
	if (apctl_thread != 0)
	{
		__KernelStopThread(apctl_thread, (int)SCE_KERNEL_ERROR_THREAD_TERMINATED, "ApctlThread stopped");
		__KernelDeleteThread(apctl_thread, (int)SCE_KERNEL_ERROR_THREAD_TERMINATED, "ApctlThread deleted");
		apctl_thread = 0;
	}
	memset(handlers, 0, sizeof(handlers));
	g_netApctlInited = false;
	netApctlState    = PSP_NET_APCTL_STATE_DISCONNECTED;
}

/* May also need to Terminate netAdhocctl and netAdhoc to free some resources & threads, since the game (ie. GTA:VCS,
 * Wipeout Pulse, etc) might not have called them before calling sceNetTerm and causing them to behave strangely on the
 * next sceNetInit & sceNetAdhocInit */
static void net_term(void)
{
	adhoc_term();
	apctl_term();
	if (g_netInited)
		adhoc_close_sockets();
	free_user(&pool_addr);
	free_user(&thread1_addr);
	free_user(&thread2_addr);
	g_netInited = false;
	infra_dns_reset();
}

void __NetShutdown(void)
{
	/* A Netconf dialog may have started this. Don't leave it running past us. */
	infra_dns_shutdown();
	net_term();
	__NetResolverShutdown();
	__NetInetShutdown();
	__NetWaitsShutdown();
	if (loop_addr)
		block_free(&kernelMemory, loop_addr);
	loop_addr = 0;
	free(events);
	events      = NULL;
	event_count = 0;
	event_size  = 0;
	reset();
	adhoc_shutdown();
}

static void handlers_state(PointerWrap *p)
{
	int count = 0;
	int i;

	for (i = 0; i < APCTL_HANDLERS; i++)
		count += handlers[i].entry != 0;
	count = state_count(p, count, sizeof(int) + sizeof(handler_t));
	if (state_loading(p))
	{
		memset(handlers, 0, sizeof(handlers));
		for (; count > 0; count--)
		{
			handler_t handler;

			STATE_DO(p, i);
			STATE_DO(p, handler);
			if (i >= 0 && i < APCTL_HANDLERS)
				handlers[i] = handler;
		}
		return;
	}
	for (i = 0; i < APCTL_HANDLERS; i++)
	{
		if (handlers[i].entry == 0)
			continue;
		STATE_DO(p, i);
		STATE_DO(p, handlers[i]);
	}
}

static void events_state(PointerWrap *p)
{
	const int count = state_count(p, event_count, sizeof(event_t));

	if (state_loading(p))
	{
		event_count = 0;
		while (event_count < count)
			if (!add_event(false, 0, 0, 0))
			{
				state_fail(p);
				return;
			}
	}
	if (count > 0)
		state_do(p, events, count * sizeof(*events));
}

/* This feels like a dubious proposition, mostly... */
void __NetDoState(PointerWrap *p)
{
	const bool net_inited   = g_netInited;
	const bool inet_inited  = netInetInited;
	const bool apctl_inited = g_netApctlInited;
	const int ver           = state_section(p, "sceNet", 1, 8);

	if (!ver)
		return;
	STATE_DO(p, g_netInited);
	STATE_DO(p, netInetInited);
	STATE_DO(p, g_netApctlInited);
	handlers_state(p);
	STATE_DO(p, malloc_stat);
	if (ver < 2)
	{
		drop_rate     = 0;
		drop_duration = 0;
	}
	else
	{
		STATE_DO(p, drop_rate);
		STATE_DO(p, drop_duration);
	}
	if (ver < 3)
	{
		pool_addr    = 0;
		thread1_addr = 0;
		thread2_addr = 0;
	}
	else
	{
		STATE_DO(p, pool_addr);
		STATE_DO(p, thread1_addr);
		STATE_DO(p, thread2_addr);
	}
	if (ver >= 4)
	{
		STATE_DO(p, netApctlState);
		STATE_DO(p, netApctlInfo);
		STATE_DO(p, handler_action);
		if (handler_action != -1)
			mips_action_restore(handler_action, &after_handler);
		STATE_DO(p, loop_addr);
		STATE_DO(p, apctl_thread);
	}
	else
	{
		handler_action = -1;
		loop_addr      = 0;
		apctl_thread   = 0;
	}
	if (ver >= 5)
		STATE_DO(p, state_event);
	else
		state_event = -1;
	state_event = coretiming_restore(state_event, "__ApctlState", set_state);
	if (ver >= 6)
	{
		STATE_DO(p, apctl_config);
		STATE_DO(p, netApctlInfo);
	}
	else
	{
		apctl_config = 0;
		default_info();
	}
	if (ver >= 7)
	{
		/* The state only moves on when an event is processed, and each queues the next, so a connect in progress
		 * would never finish without them. */
		events_state(p);
		/* Allocated from user memory, which the load just replaced. */
		STATE_DO(p, adhoc_id_addr);
	}
	else if (state_loading(p))
	{
		event_count   = 0;
		adhoc_id_addr = 0;
	}
	__NetWaitsDoState(p, ver >= 8);
	if (state_loading(p))
	{
		/* Let's not change "Inited" value when Loading SaveState in the middle of multiplayer to prevent memory &
		 * port leaks */
		g_netApctlInited = apctl_inited;
		netInetInited    = inet_inited;
		/* On a link nothing leaks: the state has it all (AdhocState.c). */
		if (!adhoc_over_link())
			g_netInited = net_inited;
		/* Discard created resolvers for now (since i'm not sure whether the information in the struct is sufficient
		 * or not, and we don't support multi-threading yet anyway) */
		__NetResolverShutdown();
	}
	state_section_end(p, "sceNet");
}

/* --- sceNet --- */

static int sceNetTerm(void)
{
	net_term();
	/* Give time to make sure everything are cleaned up */
	hleEatMicro(adhocDefaultDelay);
	return hleLogInfo(LOG_sceNet, 0);
}

/* pool_size: Memory pool size (appears to be for the whole of the networking library).
 * callout_*: SceNetCallout thread, intr_*: SceNetNetintr thread. Their stacks default to 4096 on non 1.5 firmware
 * regardless of what value is passed.
 * TODO: Create Network Threads using given priority & stack */
static int sceNetInit(u32 pool_size, u32 callout_priority, u32 callout_stack, u32 intr_priority, u32 intr_stack)
{
	/* TODO: Respect the stack size if firmware set to 1.50? */
	const u32 stack_size = 4096;

	/* TODO: The correct behavior is actually to allocate more and leak the other threads/pool.
	 * But we reset here for historic reasons (GTA:VCS potentially triggers this.)
	 * This cleanup attempt might not worked when SaveState were loaded in the middle of multiplayer game and
	 * re-entering multiplayer, thus causing memory leaks & wasting binded ports.
	 * Maybe we shouldn't save/load "Inited" vars on SaveState? */
	if (g_netInited)
		net_term();

	if (pool_size == 0)
		return hleLogError(LOG_sceNet, SCE_KERNEL_ERROR_ILLEGAL_MEMSIZE, "invalid pool size");
	if (callout_priority < 0x08 || callout_priority > 0x77)
		return hleLogError(LOG_sceNet, SCE_KERNEL_ERROR_ILLEGAL_PRIORITY, "invalid callout thread priority");
	if (intr_priority < 0x08 || intr_priority > 0x77)
		return hleLogError(LOG_sceNet, SCE_KERNEL_ERROR_ILLEGAL_PRIORITY, "invalid init thread priority");

	/* TODO: Should also start the threads, probably?  For now, let's just allocate. */
	thread1_addr = alloc_user(stack_size, true, "netstack1");
	thread2_addr = thread1_addr ? alloc_user(stack_size, true, "netstack2") : 0;
	pool_addr    = thread2_addr ? alloc_user(pool_size, false, "netpool") : 0;
	if (pool_addr == 0)
	{
		free_user(&thread1_addr);
		free_user(&thread2_addr);
		return hleLogError(LOG_sceNet, SCE_KERNEL_ERROR_NO_MEMORY, "unable to allocate threads and pool");
	}
	INFO_LOG(LOG_sceNet, "sceNetInit(poolsize=%d, calloutpri=%i, calloutstack=%d, netintrpri=%i, netintrstack=%d)",
			pool_size, callout_priority, callout_stack, intr_priority, intr_stack);

	/* On Vantage Master Portable this is slightly (32 bytes) smaller than the poolSize arg when tested with JPCSP +
	 * prx files */
	malloc_stat.pool    = pool_size - 0x20;
	malloc_stat.maximum = 0x4050; /* Dummy maximum foot print */
	/* Dummy free size, we should set this high enough to prevent any issue (ie. Vantage Master Portable), this is
	 * probably the only field being checked by games? */
	malloc_stat.free    = malloc_stat.pool;
	adhoc_clear_sockets();
	g_netInited = true;
	return hleLogDebug(LOG_sceNet, 0);
}

static int sceNetGetMallocStat(u32 addr)
{
	if (!IsValidRange(addr, sizeof(malloc_stat)))
		return hleLogError(LOG_sceNet, 0, "invalid address");
	MemcpyToGuestUnchecked(addr, &malloc_stat, sizeof(malloc_stat));
	return hleLogVerbose(LOG_sceNet, 0);
}

static int sceWlanGetEtherAddr(u32 addr)
{
	/* More correctly, it should crash. */
	if (!IsValidRange(addr, ETHER_ADDR_LEN))
		return hleLogError(LOG_sceNet, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "illegal address");
	net_local_mac(GetPointerWriteUnchecked(addr));
	return hleDelayResult(hleLogDebug(LOG_sceNet, 0), "get ether mac", 200);
}

static int sceNetGetLocalEtherAddr(u32 addr)
{
	/* FIXME: Return 0x80410180 (pspnet[_core] error code?) before successful attempt to Create/Connect/Join a Group? */
	if (!adhoc_group_tried())
		return hleLogDebug(LOG_sceNet, 0x80410180, "address not available?");
	return sceWlanGetEtherAddr(addr);
}

static int wlan_enabled(void)
{
	return hleLogVerbose(LOG_sceNet, config_wlan_enabled() ? 1 : 0);
}

/* Probably a void function, but often returns a useful value. */
static void sceNetEtherNtostr(u32 mac_addr, u32 out)
{
	/* MAC address is always 6 bytes / 48 bits. */
	if (IsValidRange(mac_addr, ETHER_ADDR_LEN) && IsValidRange(out, 18))
	{
		const u8 *mac = GetPointerUnchecked(mac_addr);
		char text[18];

		snprintf(text, sizeof(text), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
		MemcpyToGuestUnchecked(out, text, sizeof(text));
		DEBUG_LOG(LOG_sceNet, "sceNetEtherNtostr(%08x, %08x): %s", mac_addr, out, text);
	}
	hleNoLogVoid();
}

static u8 hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return 0;
}

/* Probably a void function, but sometimes returns a useful-ish value: the last byte. */
static void sceNetEtherStrton(u32 text_addr, u32 out)
{
	DEBUG_LOG(LOG_sceNet, "sceNetEtherStrton(%08x, %08x)", text_addr, out);
	if (IsValidNullTerminatedString(text_addr) && IsValidRange(out, ETHER_ADDR_LEN))
	{
		const char *text = GetCharPointerUnchecked(text_addr);
		u8 *mac          = GetPointerWriteUnchecked(out);
		int i;

		/* MAC address is always 6 pairs of hex digits.
		 * TODO: Funny stuff happens if it's too short. */
		for (i = 0; i < ETHER_ADDR_LEN && *text; i++)
		{
			mac[i] = hex_digit(*text++) << 4;
			if (*text)
				mac[i] |= hex_digit(*text++);
			/* Skip a single character in between.
			 * TODO: Strange behavior on the PSP, let's just null check. */
			if (*text)
				text++;
		}
	}
	hleNoLogVoid();
}

/* --- sceNetApctl --- */

/* Until there is a connection. Set dummy/fake parameters, assuming this is the currently selected Network Configuration
 * profile.
 * FIXME: Some of these info supposed to be taken from netConfInfo */
static void default_info(void)
{
	SceNetApctlInfoInternal *info = &netApctlInfo;

	memset(info, 0, sizeof(*info));
	/* Should be: sceUtilityGetNetParamLatestID(validConfId); */
	snprintf(info->name, sizeof(info->name), NET_CONFIG_NAME "%d", MAX(1, apctl_config));
	strlcpy(info->ssid, WIFI_NAME, sizeof(info->ssid));
	strlcpy(info->ip, NO_IP, sizeof(info->ip));
	strlcpy(info->gateway, NO_IP, sizeof(info->gateway));
	strlcpy(info->primaryDns, NO_IP, sizeof(info->primaryDns));
	strlcpy(info->secondaryDns, NO_IP, sizeof(info->secondaryDns));
	strlcpy(info->subNetMask, NO_IP, sizeof(info->subNetMask));
}

static void connected_info(void)
{
	static const u8 bssid[ETHER_ADDR_LEN] = { 1, 1, 2, 2, 3, 3 }; /* fake AP's mac address */
	SceNetApctlInfoInternal *info         = &netApctlInfo;
	const char *dns                       = config_infra_auto_dns() ? infra_dns_server() : config_infra_dns_server();
	u8 ip[4]                              = { 127, 0, 0, 1 };
	u32 local;

	memset(info, 0, sizeof(*info));
	snprintf(info->name, sizeof(info->name), NET_CONFIG_NAME "%d", apctl_config);
	strlcpy(info->ssid, WIFI_NAME, sizeof(info->ssid));
	memcpy(info->bssid, bssid, sizeof(info->bssid));
	info->ssidLength = (u32)strlen(info->ssid);
	info->strength   = 99;
	info->channel    = (u8)adhoc_wlan_channel();
	if (adhoc_local_ip(&local))
		memcpy(ip, &local, sizeof(ip));
	snprintf(info->ip, sizeof(info->ip), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
	/* Change the last number to 1 to indicate a common dns server/internet gateway */
	snprintf(info->gateway, sizeof(info->gateway), "%u.%u.%u.1", ip[0], ip[1], ip[2]);

	/* We use the configured DNS server, whether manually or auto configured.
	 * Games (for example, Wipeout Pulse) often use this to perform their own DNS lookups through UDP, so we need to
	 * pass in the configured server.
	 * The reason we need autoconfig is that private Servers may need to use custom DNS Server - and most games are now
	 * best played on private servers (only a few official ones remain, if any). */
	INFO_LOG(LOG_sceNet, "Responding to game query with DNS address: %s", dns);
	strlcpy(info->primaryDns, dns, sizeof(info->primaryDns));
	/* Fireteam Bravo 2 seems to try to use secondary DNS too if it's not 0.0.0.0 */
	strlcpy(info->secondaryDns, NO_IP, sizeof(info->secondaryDns));
	strlcpy(info->subNetMask, "255.255.255.0", sizeof(info->subNetMask));
}

/* What happens at each event: the state that it leads to, and the next one. */
typedef struct
{
	s8 state;                  /* -1 for that of the event */
	s8 next;                   /* or -1 */
	bool slow;
} step_t;

static const step_t steps[] = {
	{ PSP_NET_APCTL_STATE_JOINING,      PSP_NET_APCTL_EVENT_ESTABLISHED,     true  }, /* CONNECT_REQUEST */
	{ PSP_NET_APCTL_STATE_SCANNING,     PSP_NET_APCTL_EVENT_SCAN_COMPLETE,   true  }, /* SCAN_REQUEST */
	{ PSP_NET_APCTL_STATE_DISCONNECTED, PSP_NET_APCTL_EVENT_SCAN_STOP,       false }, /* SCAN_COMPLETE */
	{ PSP_NET_APCTL_STATE_GETTING_IP,   PSP_NET_APCTL_EVENT_GET_IP,          true  }, /* ESTABLISHED */
	{ PSP_NET_APCTL_STATE_GOT_IP,       -1,                                  true  }, /* GET_IP */
	{ PSP_NET_APCTL_STATE_DISCONNECTED, -1,                                  false }, /* DISCONNECT_REQUEST */
	{ PSP_NET_APCTL_STATE_DISCONNECTED, -1,                                  false }, /* ERROR */
	{ -1,                               -1,                                  false }, /* INFO */
	{ PSP_NET_APCTL_STATE_EAP_AUTH,     PSP_NET_APCTL_EVENT_KEY_EXCHANGE,    false }, /* EAP_AUTH */
	{ PSP_NET_APCTL_STATE_KEY_EXCHANGE, PSP_NET_APCTL_EVENT_ESTABLISHED,     false }, /* KEY_EXCHANGE */
	{ PSP_NET_APCTL_STATE_DISCONNECTED, PSP_NET_APCTL_EVENT_CONNECT_REQUEST, false }, /* RECONNECT */
	{ PSP_NET_APCTL_STATE_DISCONNECTED, -1,                                  false }  /* SCAN_STOP */
};

/* How AP works probably like this: Game use sceNetApctl function -> sceNetApctl let the hardware know and do their's
 * thing and have a new State -> Let the game know the resulting State through Event on their handler */
static void __NetApctlCallbacks(void)
{
	event_t e;
	int delay_us;
	int i;

	hleSkipDeadbeef();
	if (event_count == 0)
	{
		/* We are temporarily borrowing APctl thread for NpAuth callbacks for testing to simulate authentication.
		 * Must be delayed long enough whenever there is a pending callback to make sure previous callback & it's
		 * afterAction are fully executed */
		delay_us = NpAuthProcessEvents() ? adhocEventDelay + adhocExtraDelay : 10000;
		hle_push_call("ThreadManForUser", "sceKernelDelayThread");
		sceKernelDelayThread(delay_us);
		hleNoLogVoid();
		return;
	}
	NpAuthProcessEvents();
	e = events[0];
	memmove(events, events + 1, --event_count * sizeof(*events));

	/* Need to make sure netApctlState is updated before calling the callback's mipscall so the game can
	 * GetState()/GetInfo() within their handler's subroutine and make use the new State/Info */
	if (e.data[3] == 0)
		netApctlState = e.data[1];
	delay_us = adhocEventPollDelay;
	if (e.data[2] < ARRAY_SIZE(steps))
	{
		const step_t *step = &steps[e.data[2]];

		if (step->state >= 0)
			e.data[1] = step->state;
		if (step->next >= 0)
			add_event(true, e.data[0], e.data[1], step->next);
		if (step->slow)
			delay_us = adhocEventDelay;
		if (e.data[2] == PSP_NET_APCTL_EVENT_GET_IP)
			connected_info();
		/* FIXME: Similar to Adhocctl Disconnect, we probably need to change the state within a frame-time (or less to be
		 * safer) */
		if (e.data[2] == PSP_NET_APCTL_EVENT_DISCONNECT_REQUEST)
			delay_us = adhocDefaultDelay / 2;
	}

	/* Since 0 is a valid number we use -1 to detects if it was loaded from an old save state */
	if (handler_action < 0)
		handler_action = mips_action_register(&after_handler);
	for (i = 0; i < APCTL_HANDLERS; i++)
	{
		u32 data[MIPS_ACTION_DATA];

		if (handlers[i].entry == 0)
			continue;
		e.data[4] = handlers[i].argument;
		data[0]   = i;
		memcpy(data + 1, e.data, sizeof(e.data));
		DEBUG_LOG(LOG_sceNet, "Apctl handler %i: old state %d, new state %d, event %d, error %08x, argument %08x",
				i, e.data[0], e.data[1], e.data[2], e.data[3], e.data[4]);
		hleEnqueueCall(handlers[i].entry, 5, e.data, handler_action, data);
	}
	/* Similar to Adhocctl, new State might need to be set after delayed, right before executing the mipscall (ie.
	 * simulated beforeAction) */
	coretiming_schedule(US_TO_CYCLES(delay_us), state_event, ((u64)__KernelGetCurThread() << 32) | (e.data[2] + 1));
	__KernelWaitCurThread(WAITTYPE_NET, e.data[2] + 1, e.data[1], 0, false, "apctl callback state");
	hleNoLogVoid();
}

static int sceNetApctlInit(int stack_size, int priority)
{
	if (g_netApctlInited)
		return hleLogError(LOG_sceNet, SCE_NET_APCTL_ERROR_ALREADY_INITIALIZED);
	event_count   = 0;
	netApctlState = PSP_NET_APCTL_STATE_DISCONNECTED;
	default_info();

	/* Allocate Memory if it wasn't valid/allocated after loaded from old SaveState */
	if (!loop_addr || !string_is_equal(block_tag(&kernelMemory, loop_addr), APCTL_LOOP_TAG))
	{
		u32 code_size = sizeof(loop_code);

		loop_addr = block_alloc(&kernelMemory, &code_size, false, APCTL_LOOP_TAG);
		if (loop_addr)
			MemcpyToGuest(loop_addr, loop_code, sizeof(loop_code));
	}
	apctl_thread = __KernelCreateThread("ApctlThread", __KernelGetCurThreadModuleId(), loop_addr, priority, stack_size,
			PSP_THREAD_ATTR_USER, 0, true, NULL, NULL);
	if (apctl_thread > 0)
		__KernelStartThread(apctl_thread, 0, 0, false);

	/* Note: Borrowing AdhocServer for Grouping purpose */
	free_user(&adhoc_id_addr);
	adhoc_id_addr = alloc_user(ADHOC_ID_SIZE, false, "ApctlAdhocId");
	if (adhoc_id_addr != 0)
	{
		char game[32];

		/* TODO: Use a 9-characters product id instead of disc id (ie. not null-terminated(VT_UTF8_SPE) and shouldn't
		 * be variable size?) */
		psp_disc_id(game, sizeof(game));
		MemsetGuest(adhoc_id_addr, 0, ADHOC_ID_SIZE);
		WriteUnchecked_U32(1, adhoc_id_addr); /* VT_UTF8 since we're using DiscID instead of product id */
		MemcpyToGuestUnchecked(adhoc_id_addr + 4, game, MIN(ADHOC_ID_CHARS, (u32)strlen(game)));
	}
	/* Actually connect sceNetAdhocctl. TODO: Can we move this to sceNetApctlConnect? Would be good because a lot of
	 * games call Init but not Connect on startup. */
	if (infra_dns_grouping())
		adhoc_grouping_init(stack_size, priority, adhoc_id_addr);
	g_netApctlInited = true;
	return hleLogInfo(LOG_sceNet, 0);
}

static int sceNetApctlTerm(void)
{
	apctl_term();
	hleEatMicro(adhocDefaultDelay);
	return hleLogInfo(LOG_sceNet, 0);
}

#define INFO_FIELD(field) { offsetof(SceNetApctlInfoInternal, field), sizeof(((SceNetApctlInfoInternal *)0)->field) }

static int sceNetApctlGetInfo(int code, u32 out)
{
	/* By PSP_NET_APCTL_INFO_* */
	static const struct
	{
		u16 offset;
		u16 size;
	} fields[] = {
		INFO_FIELD(name), INFO_FIELD(bssid), INFO_FIELD(ssid), INFO_FIELD(ssidLength), INFO_FIELD(securityType),
		INFO_FIELD(strength), INFO_FIELD(channel), INFO_FIELD(powerSave), INFO_FIELD(ip), INFO_FIELD(subNetMask),
		INFO_FIELD(gateway), INFO_FIELD(primaryDns), INFO_FIELD(secondaryDns), INFO_FIELD(useProxy), INFO_FIELD(proxyUrl),
		INFO_FIELD(proxyPort), INFO_FIELD(eapType), INFO_FIELD(startBrowser), INFO_FIELD(wifisp)
	};

	if (code < 0 || code >= (int)ARRAY_SIZE(fields))
		return hleLogError(LOG_sceNet, SCE_NET_APCTL_ERROR_INVALID_CODE, "apctl invalid code");
	if (!IsValidRange(out, fields[code].size))
		return hleLogError(LOG_sceNet, -1, "apctl invalid arg");
	MemcpyToGuestUnchecked(out, (const u8 *)&netApctlInfo + fields[code].offset, fields[code].size);
	return hleLogDebug(LOG_sceNet, 0);
}

/* TODO: How many handlers can the PSP actually have for Apctl?
 * TODO: Should we allow the same handler to be added more than once? */
static int sceNetApctlAddHandler(u32 entry, u32 argument)
{
	int id = -1;
	int i;

	for (i = APCTL_HANDLERS - 1; i >= 0; i--)
	{
		if (handlers[i].entry == 0)
			id = i;
		else if (handlers[i].entry == entry)
			break;
	}
	if (i >= 0 || !IsValidAddress(entry))
	{
		/* What it would have been */
		for (id = 0; id < APCTL_HANDLERS && handlers[id].entry != 0; id++)
			;
		return hleLogError(LOG_sceNet, id, "Existing Apctl handler(%x, %x)", entry, argument);
	}
	/* TODO: What's the proper error code for Apctl's TOO_MANY_HANDLERS? */
	if (id < 0)
		return hleLogError(LOG_sceNet, SCE_NET_ADHOCCTL_ERROR_TOO_MANY_HANDLERS, "Too many handlers");
	handlers[id].entry    = entry;
	handlers[id].argument = argument;
	return hleLogInfo(LOG_sceNet, id, "Added Apctl handler(%x, %x)", entry, argument);
}

static int sceNetApctlDelHandler(u32 id)
{
	if (id >= APCTL_HANDLERS || handlers[id].entry == 0)
		return hleLogError(LOG_sceNet, -1, "Invalid Apctl handler: %d", id);
	handlers[id].entry = 0;
	return hleLogInfo(LOG_sceNet, 0, "Deleted Apctl handler: %d", id);
}

/* TODO: Blocks current thread and wait for a state change to prevent user-triggered connection attempt from causing
 * events to piles up */
int sceNetApctlConnect(int config)
{
	int ret = 0;

	if (!config_wlan_enabled())
		return hleLogError(LOG_sceNet, SCE_NET_APCTL_ERROR_WLAN_SWITCH_OFF);
	if (netApctlState != PSP_NET_APCTL_STATE_DISCONNECTED)
		return hleLogError(LOG_sceNet, SCE_NET_APCTL_ERROR_NOT_DISCONNECTED);
	/* Is this confId is the index to the scanning's result data or sceNetApctlGetBSSDescIDListUser result? */
	apctl_config = config;
	if (infra_dns_grouping())
		ret = adhoc_grouping_connect();
	add_event(false, 0, PSP_NET_APCTL_STATE_JOINING, PSP_NET_APCTL_EVENT_CONNECT_REQUEST);
	return hleLogInfo(LOG_sceNet, 0, "connect = %i", ret);
}

static int apctl_connect_ps3(int config, u32 mac_addr)
{
	(void)mac_addr;
	return sceNetApctlConnect(config);
}

/* Like its 'sister' function sceNetAdhocctlDisconnect, we need to alert Apctl handlers that a disconnect took place
 * or else games like Phantasy Star Portable 2 will hang at certain points (e.g. returning to the main menu after trying
 * to connect to PSN).
 * TODO: Blocks current thread and wait for a state change, but the state should probably need to be changed within 1
 * frame-time (~16ms) */
int sceNetApctlDisconnect(void)
{
	if (infra_dns_grouping())
		adhoc_grouping_disconnect();
	/* Discards any pending events so we can disconnect immediately */
	event_count = 0;
	add_event(false, netApctlState, PSP_NET_APCTL_STATE_DISCONNECTED, PSP_NET_APCTL_EVENT_DISCONNECT_REQUEST);
	return hleLogInfo(LOG_sceNet, 0);
}

static int sceNetApctlGetState(u32 out)
{
	if (!IsValidRange(out, 4))
		return hleLogError(LOG_sceNet, -1, "apctl invalid arg"); /* 0x8002013A or ERROR_NET_WLAN_INVALID_ARG ? */
	WriteUnchecked_U32(netApctlState, out);
	return hleLogDebug(LOG_sceNet, 0);
}

static int apctl_scan(void)
{
	if (!config_wlan_enabled())
		return hleLogError(LOG_sceNet, SCE_NET_APCTL_ERROR_WLAN_SWITCH_OFF);
	/* Scan probably only works when not in connected state, right? */
	if (netApctlState != PSP_NET_APCTL_STATE_DISCONNECTED)
		return hleLogError(LOG_sceNet, SCE_NET_APCTL_ERROR_NOT_DISCONNECTED);
	add_event(false, 0, PSP_NET_APCTL_STATE_SCANNING, PSP_NET_APCTL_EVENT_SCAN_REQUEST);
	return hleLogInfo(LOG_sceNet, 0);
}

/* A linked list: the next one's address and the entry's number.
 * Faking 4 entries, games like MGS:PW Recruit will need to have a different AP for each entry */
static int apctl_list(u32 size_addr, u32 out)
{
	const u32 entry_size = 8;
	u32 size, i;
	u32 count = 4;

	if (!IsValid4AlignedRange(size_addr, 4) || !IsValidAddress(out))
		return hleLogError(LOG_sceNet, -1, "apctl invalid arg"); /* 0x8002013A or ERROR_NET_WLAN_INVALID_ARG ? */
	size = ReadUnchecked_U32(size_addr);
	/* Return size required */
	WriteUnchecked_U32(count * entry_size, size_addr);
	/* As many as there is room for */
	count = (s32)size > 0 ? MIN(count, size / entry_size) : 0;
	if (!IsValidRange(out, count * entry_size))
		return hleLogError(LOG_sceNet, -1, "apctl invalid arg");
	for (i = 0; i < count; i++, out += entry_size)
	{
		WriteUnchecked_U32(i + 1 < count ? out + entry_size : 0, out);
		WriteUnchecked_U32(i, out + 4);
	}
	return hleLogInfo(LOG_sceNet, 0);
}

/* The size and the most there can be, two more numbers that nobody knows (ie. 0x100, 0/1) */
static int apctl_list2(u32 size_addr, u32 out, u32 most, u32 flag)
{
	(void)most;
	(void)flag;
	return apctl_list(size_addr, out);
}

/* The first one is what there would be a connection with, the others are made up. */
static int apctl_entry(int entry, int code, u32 out)
{
	const SceNetApctlInfoInternal *info = &netApctlInfo;
	char ssid[APCTL_SSID_MAXLEN]        = "WifiAP0";
	u8 mac[ETHER_ADDR_LEN];
	u8 byte;
	u32 word;
	const void *value;
	u32 size;

	ssid[6] += (char)entry;
	switch (code)
	{
		case PSP_NET_APCTL_DESC_IBSS:
			memset(mac, entry, sizeof(mac));
			/* Making sure the 1st 2-bits on the 1st byte of OUI are zero to prevent issue with some games (ie. Gran
			 * Turismo) */
			mac[0] &= 0xfc;
			value   = entry == 0 ? info->bssid : mac;
			size    = sizeof(mac);
			break;
		case PSP_NET_APCTL_DESC_SSID_NAME:
			value = entry == 0 ? info->ssid : ssid;
			size  = sizeof(ssid);
			break;
		case PSP_NET_APCTL_DESC_SSID_NAME_LENGTH:
			word  = entry == 0 ? info->ssidLength : (u32)strlen(ssid);
			value = &word;
			size  = sizeof(word);
			break;
		case PSP_NET_APCTL_DESC_CHANNEL:
			/* FIXME: Return one 1 byte value or may be 32-bit if this is not a channel?
			 * Not even sure whether this is channel or not, MGS:PW seems to treat the data as u8 */
			byte  = entry == 0 ? info->channel : (u8)entry;
			value = &byte;
			size  = sizeof(byte);
			break;
		case PSP_NET_APCTL_DESC_SIGNAL_STRENGTH:
			/* Randomize signal strength between 1%~99% since games like MGS:PW are using signal strength to determine
			 * the strength of the recruit */
			byte  = entry == 0 ? info->strength : (u8)(((float)rand() / (float)RAND_MAX) * 99.0 + 1.0);
			value = &byte;
			size  = sizeof(byte);
			break;
		case PSP_NET_APCTL_DESC_SECURITY:
			value = &info->securityType;
			size  = sizeof(info->securityType);
			break;
		default:
			return hleLogError(LOG_sceNet, SCE_NET_APCTL_ERROR_INVALID_CODE, "unknown info id");
	}
	if (!IsValidRange(out, size))
		return hleLogError(LOG_sceNet, -1, "apctl invalid arg"); /* 0x8002013A or ERROR_NET_WLAN_INVALID_ARG ? */
	MemcpyToGuestUnchecked(out, value, size);
	return hleLogDebug(LOG_sceNet, 0);
}

/* --- sceNetIfhandle --- */

static int sceNetGetDropRate(u32 rate_addr, u32 duration_addr)
{
	WriteOrException_U32(drop_rate, rate_addr);
	WriteOrException_U32(drop_duration, duration_addr);
	return hleLogInfo(LOG_sceNet, 0);
}

static int sceNetSetDropRate(u32 rate, u32 duration)
{
	drop_rate     = rate;
	drop_duration = duration;
	return hleLogInfo(LOG_sceNet, 0);
}

HLE_WRAP0(HLE_RET, unimplemented)
HLE_WRAP5(HLE_RET, sceNetInit, N, N, N, N, N)
HLE_WRAP0(HLE_RET, sceNetTerm)
HLE_WRAP2(HLE_VOID, sceNetEtherNtostr, N, N)
HLE_WRAP2(HLE_VOID, sceNetEtherStrton, N, N)
HLE_WRAP1(HLE_RET, sceNetGetLocalEtherAddr, N)
HLE_WRAP1(HLE_RET, sceNetGetMallocStat, N)
HLE_WRAP1(HLE_RET, sceNetApctlConnect, N)
HLE_WRAP2(HLE_RET, apctl_connect_ps3, N, N)
HLE_WRAP0(HLE_RET, sceNetApctlDisconnect)
HLE_WRAP1(HLE_RET, sceNetApctlGetState, N)
HLE_WRAP2(HLE_RET, sceNetApctlAddHandler, N, N)
HLE_WRAP1(HLE_RET, sceNetApctlDelHandler, N)
HLE_WRAP2(HLE_RET, sceNetApctlInit, N, N)
HLE_WRAP0(HLE_RET, sceNetApctlTerm)
HLE_WRAP2(HLE_RET, sceNetApctlGetInfo, N, N)
HLE_WRAP0(HLE_RET, apctl_scan)
HLE_WRAP2(HLE_RET, apctl_list, N, N)
HLE_WRAP4(HLE_RET, apctl_list2, N, N, N, N)
HLE_WRAP3(HLE_RET, apctl_entry, N, N, N)
HLE_WRAP0(HLE_VOID, __NetApctlCallbacks)
HLE_WRAP0(HLE_RET, wlan_enabled)
HLE_WRAP1(HLE_RET, sceWlanGetEtherAddr, N)
HLE_WRAP2(HLE_RET, sceNetGetDropRate, N, N)
HLE_WRAP2(HLE_RET, sceNetSetDropRate, N, N)

static const HLEFunction sceNet[] = {
	{ 0X39AF39A6, Wrap_sceNetInit,              "sceNetInit",              'i', "xxxxx" },
	{ 0X281928A9, Wrap_sceNetTerm,              "sceNetTerm",              'x', ""      },
	{ 0X89360950, Wrap_sceNetEtherNtostr,       "sceNetEtherNtostr",       'v', "xx"    },
	{ 0XD27961C9, Wrap_sceNetEtherStrton,       "sceNetEtherStrton",       'v', "xx"    },
	{ 0X0BF0A3AE, Wrap_sceNetGetLocalEtherAddr, "sceNetGetLocalEtherAddr", 'x', "x"     },
	{ 0X50647530, Wrap_unimplemented,           "sceNetFreeThreadinfo",    'i', "i"     },
	{ 0XCC393E48, Wrap_sceNetGetMallocStat,     "sceNetGetMallocStat",     'i', "p"     },
	{ 0XAD6844C6, Wrap_unimplemented,           "sceNetThreadAbort",       'i', "i"     }
};

/* The internal handlers seem to be a 2nd and a 3rd kind. */
static const HLEFunction sceNetApctl[] = {
	{ 0XCFB957C6, Wrap_sceNetApctlConnect,    "sceNetApctlConnect",              'i', "i"    },
	{ 0X24FE91A1, Wrap_sceNetApctlDisconnect, "sceNetApctlDisconnect",           'i', ""     },
	{ 0X5DEAC81B, Wrap_sceNetApctlGetState,   "sceNetApctlGetState",             'i', "x"    },
	{ 0X8ABADD51, Wrap_sceNetApctlAddHandler, "sceNetApctlAddHandler",           'x', "xx"   },
	{ 0XE2F91F9B, Wrap_sceNetApctlInit,       "sceNetApctlInit",                 'i', "ii"   },
	{ 0X5963991B, Wrap_sceNetApctlDelHandler, "sceNetApctlDelHandler",           'i', "x"    },
	{ 0XB3EDD0EC, Wrap_sceNetApctlTerm,       "sceNetApctlTerm",                 'i', ""     },
	{ 0X2BEFDF23, Wrap_sceNetApctlGetInfo,    "sceNetApctlGetInfo",              'i', "ix"   },
	{ 0XA3E77E13, Wrap_apctl_scan,            "sceNetApctlScanSSID2",            'i', ""     },
	{ 0XE9B2E5E6, Wrap_apctl_scan,            "sceNetApctlScanUser",             'i', ""     },
	{ 0XF25A5006, Wrap_apctl_list2,           "sceNetApctlGetBSSDescIDList2",    'i', "xxxx" },
	{ 0X2935C45B, Wrap_apctl_entry,           "sceNetApctlGetBSSDescEntry2",     'i', "iix"  },
	{ 0X04776994, Wrap_apctl_entry,           "sceNetApctlGetBSSDescEntryUser",  'i', "iix"  },
	{ 0X6BDDCB8C, Wrap_apctl_list,            "sceNetApctlGetBSSDescIDListUser", 'i', "xx"   },
	{ 0X7CFAB990, Wrap_sceNetApctlAddHandler, "sceNetApctlAddInternalHandler",   'i', "xx"   },
	{ 0XE11BAFAB, Wrap_sceNetApctlDelHandler, "sceNetApctlDelInternalHandler",   'i', "x"    },
	{ 0XA7BB73DF, Wrap_sceNetApctlAddHandler, "sceNetApctlAddInternal03Handler", 'i', "xx"   },
	{ 0X6F5D2981, Wrap_sceNetApctlDelHandler, "sceNetApctlDelInternal03Handler", 'i', "x"    },
	{ 0X69745F0A, Wrap_unimplemented,         "sceNetApctl_lib2_69745F0A",       'i', "i"    },
	{ 0X4C19731F, Wrap_sceNetApctlGetInfo,    "sceNetApctl_lib2_4C19731F",       'i', "ix"   },
	{ 0XB3CF6849, Wrap_apctl_scan,            "sceNetApctlScan",                 'i', ""     },
	{ 0X0C7FFA5C, Wrap_apctl_list,            "sceNetApctlGetBSSDescIDList",     'i', "xx"   },
	{ 0X96BEB231, Wrap_apctl_entry,           "sceNetApctlGetBSSDescEntry",      'i', "iix"  },
	{ 0XC20A144C, Wrap_apctl_connect_ps3,     "sceNetApctl_lib2_C20A144C",       'i', "ix"   },
	/* Fake function for PPSSPP's use. */
	{ 0X756E6F10, Wrap___NetApctlCallbacks,   "__NetApctlCallbacks",             'v', ""     }
};

static const HLEFunction sceWlanDrv[] = {
	{ 0XD7763699, Wrap_wlan_enabled,        "sceWlanGetSwitchState", 'x', ""  },
	{ 0X0C622081, Wrap_sceWlanGetEtherAddr, "sceWlanGetEtherAddr",   'x', "x" },
	{ 0X93440B11, Wrap_wlan_enabled,        "sceWlanDevIsPowerOn",   'x', ""  }
};

/* see http://www.kingx.de/forum/showthread.php?tid=35164 */
static const HLEFunction sceNetUpnp[] = {
	{ 0X27045362, Wrap_unimplemented, "sceNetUpnpGetNatInfo", 'i', ""   },
	{ 0X3432B2E5, Wrap_unimplemented, "sceNetUpnpStart",      'i', ""   },
	{ 0X3E32ED9E, Wrap_unimplemented, "sceNetUpnpStop",       'i', ""   },
	{ 0X540491EF, Wrap_unimplemented, "sceNetUpnpTerm",       'i', ""   },
	{ 0XE24220B5, Wrap_unimplemented, "sceNetUpnpInit",       'i', "ii" }
};

static const HLEFunction sceNetIfhandle[] = {
	{ 0xC80181A2, Wrap_sceNetGetDropRate, "sceNetGetDropRate", 'i', "pp" },
	{ 0xFD8585E1, Wrap_sceNetSetDropRate, "sceNetSetDropRate", 'i', "ii" }
};

void Register_sceNet(void)
{
	RegisterHLEModule("sceNet", ARRAY_SIZE(sceNet), sceNet);
}

void Register_sceNetApctl(void)
{
	RegisterHLEModule("sceNetApctl", ARRAY_SIZE(sceNetApctl), sceNetApctl);
}

void Register_sceWlanDrv(void)
{
	RegisterHLEModule("sceWlanDrv", ARRAY_SIZE(sceWlanDrv), sceWlanDrv);
}

void Register_sceNetUpnp(void)
{
	RegisterHLEModule("sceNetUpnp", ARRAY_SIZE(sceNetUpnp), sceNetUpnp);
}

void Register_sceNetIfhandle(void)
{
	RegisterHLEModule("sceNetIfhandle", ARRAY_SIZE(sceNetIfhandle), sceNetIfhandle);
}
