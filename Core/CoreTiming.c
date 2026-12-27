/* Copyright (c) 2012- PPSSPP Project / Dolphin Project.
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

/* The events, which are due at a time in CPU cycles.
 *
 * The downcount is in currentMIPS, to save a couple of clocks in every ARM JIT block
 * as we can already reach that structure through a register. */

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/LogC.h"
#include "Core/CoreC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/__sceAudio.h"
#include "Core/MIPS/MIPSC.h"

#define INITIAL_HZ           222000000
/* is this really necessary? */
#define INITIAL_SLICE_LENGTH 20000
#define MAX_SLICE_LENGTH     100000000

typedef struct
{
	coretiming_callback_t callback;
	const char *name;
	/* Since the state began to be loaded, or written. */
	bool restored;
} event_type_t;

/* As states before version 3 have it. */
typedef struct
{
	s64 time;
	u64 userdata;
	int type;
} event_t;

int CPU_HZ = INITIAL_HZ;

static event_type_t *types;
static int type_count;
static int type_capacity;
/* The next number for one that a state doesn't have. */
static int next_type = -1;

/* The next one last. Those for the same time run in the order they came. */
static event_t *events;
static int event_count;
static int event_capacity;

static int slice_length;
static s64 global_timer;
static s64 idled_cycles;
static s64 last_ticks;
static s64 last_us;

static bool set_type_count(int count)
{
	if (count > type_capacity)
	{
		const int capacity = MAX(count, MAX(type_capacity * 2, 64));
		event_type_t *more = (event_type_t *)realloc(types, capacity * sizeof(*types));

		if (!more)
			return false;
		types         = more;
		type_capacity = capacity;
	}
	if (count > type_count)
		memset(&types[type_count], 0, (count - type_count) * sizeof(*types));
	type_count = count;
	return true;
}

static bool more_events(void)
{
	if (event_count == event_capacity)
	{
		const int capacity = event_capacity ? event_capacity * 2 : 64;
		event_t *more      = (event_t *)realloc(events, capacity * sizeof(*events));

		if (!more)
			return false;
		events         = more;
		event_capacity = capacity;
	}
	return true;
}

static event_t *first_event(void)
{
	return event_count ? &events[event_count - 1] : NULL;
}

u64 coretiming_ticks(void)
{
	/* Reporting can actually end up here during weird task switching sequences on Android */
	return currentMIPS ? (u64)global_timer + slice_length - currentMIPS->downcount : 0;
}

u64 coretiming_us(void)
{
	const s64 ticks = coretiming_ticks() - last_ticks;
	const s64 us    = ticks * 1000000 / CPU_HZ;

	/* Adjust the calculated value to avoid overflow errors. */
	if (ticks > (s64)0xFFFFFFFFu)
	{
		last_us   += us;
		last_ticks = coretiming_ticks();
		return last_us;
	}
	return last_us + us;
}

bool coretiming_set_clock(int hz)
{
	/* Paranoid check, protecting against division by zero and similar nonsense. */
	if (hz <= 0)
		return true;  /* encourage logging */
	if (hz == CPU_HZ)
		return false;

	/* When the mhz changes, we keep track of what "time" it was before hand.
	 * This way, time always moves forward, even if mhz is changed. */
	last_us    = coretiming_us();
	last_ticks = coretiming_ticks();
	CPU_HZ     = hz;

	/* TODO: Rescale times of scheduled events? */
	__AudioCPUMHzChange();
	return true;
}

int coretiming_register(const char *name, coretiming_callback_t callback)
{
	int i;

	/* Try to make sure it doesn't work so we notice for sure. */
	for (i = 0; i < type_count; i++)
		if (!strcmp(types[i].name, name))
			return -1;
	if (!set_type_count(type_count + 1))
		return -1;
	types[i].callback = callback;
	types[i].name     = name;
	return i;
}

static void broken_event(u64 userdata, int cycles_late)
{
	(void)userdata;
	(void)cycles_late;
	ERROR_LOG(LOG_SaveState, "Savestate broken: an unregistered event was called.");
	SET_CORE_STATE(CORE_RUNTIME_ERROR);
}

/* From one on. */
static void break_types(int i)
{
	for (; i < type_count; i++)
	{
		types[i].callback = broken_event;
		types[i].name     = "INVALID EVENT";
	}
}

int coretiming_restore(int event, const char *name, coretiming_callback_t callback)
{
	/* Some old states have a duplicate restore, do our best to fix... */
	if (event < 0 || (event < type_count && types[event].restored))
	{
		if (next_type < 0)
			return -1;
		event = next_type++;
	}
	/* An event the state doesn't have. Grow the table: an unused slot below may still belong to
	 * a state event whose module restores it later. */
	if (event >= type_count)
	{
		const int before = type_count;

		if (event >= CORETIMING_MAX_TYPES || !set_type_count(event + 1))
			return -1;
		break_types(before);
	}
	types[event].callback = callback;
	types[event].name     = name;
	types[event].restored = true;
	return event;
}

void coretiming_init(void)
{
	currentMIPS->downcount = INITIAL_SLICE_LENGTH;
	slice_length           = INITIAL_SLICE_LENGTH;
	global_timer           = 0;
	idled_cycles           = 0;
	last_ticks             = 0;
	last_us                = 0;
	CPU_HZ                 = INITIAL_HZ;
}

void coretiming_reset(void)
{
	event_count = 0;
	type_count  = 0;
}

void coretiming_shutdown(void)
{
	coretiming_reset();
	free(events);
	free(types);
	events         = NULL;
	types          = NULL;
	event_capacity = 0;
	type_capacity  = 0;
}

void coretiming_schedule(s64 cycles, int event, u64 userdata)
{
	const s64 time = coretiming_ticks() + cycles;
	int i;

	if (!more_events())
		return;
	for (i = event_count++; i > 0 && events[i - 1].time <= time; i--)
		events[i] = events[i - 1];
	events[i].time     = time;
	events[i].userdata = userdata;
	events[i].type     = event;

	/* The slice was sized to end at the next event. If this one is due sooner, end it there, or it
	 * fires late: an alarm set by a thread that keeps running went off hundreds of us late
	 * (pspautotests threads/scheduling/alarmcosts). */
	if (cycles < currentMIPS->downcount)
	{
		const int diff          = (int)MAX(cycles, 0) - currentMIPS->downcount;
		slice_length           += diff;
		currentMIPS->downcount += diff;
	}
}

/* Of that kind, and with that data unless any will do. */
static s64 remove_events(int event, u64 userdata, bool any)
{
	/* The latest of them. */
	s64 time = coretiming_ticks();
	int kept = 0;
	int i;

	for (i = 0; i < event_count; i++)
	{
		if (events[i].type == event && (any || events[i].userdata == userdata))
		{
			if (kept == i)
				time = events[i].time;
			continue;
		}
		events[kept++] = events[i];
	}
	event_count = kept;
	return time - (s64)coretiming_ticks();
}

s64 coretiming_unschedule(int event, u64 userdata)
{
	return remove_events(event, userdata, false);
}

void coretiming_remove(int event)
{
	remove_events(event, 0, true);
}

bool coretiming_is_scheduled(int event)
{
	int i;

	for (i = 0; i < event_count; i++)
		if (events[i].type == event)
			return true;
	return false;
}

void coretiming_force_check(void)
{
	global_timer += slice_length - currentMIPS->downcount;
	/* This will cause us to check for new events immediately. */
	currentMIPS->downcount = -1;
	/* But let's not eat a bunch more time in coretiming_advance() because of this. */
	slice_length           = -1;
}

void coretiming_advance(void)
{
	event_t *next;

	global_timer          += slice_length - currentMIPS->downcount;
	currentMIPS->downcount = slice_length;

	/* An event may schedule others, and may eat cycles. */
	while ((next = first_event()) && next->time <= (s64)coretiming_ticks())
	{
		const event_t event = *next;

		event_count--;
		if (event.type >= 0 && event.type < type_count)
			types[event.type].callback(event.userdata, (int)(coretiming_ticks() - event.time));
	}

	if (next)
	{
		const int target        = (int)(next->time - global_timer);
		const int diff          = MIN(target, MAX_SLICE_LENGTH) - slice_length;
		slice_length           += diff;
		currentMIPS->downcount += diff;
	}
	/* This should never happen in PPSSPP. */
	else if (slice_length < 10000)
	{
		slice_length           += 10000;
		currentMIPS->downcount += 10000;
	}
}

void coretiming_idle(void)
{
	const event_t *next = first_event();
	int cycles          = currentMIPS->downcount;

	if (next && cycles > 0)
	{
		const int executed   = slice_length - currentMIPS->downcount;
		const int next_event = (int)(next->time - global_timer);

		if (next_event < executed + cycles)
			cycles = next_event - executed;
	}
	/* Now, now... no time machines, please. */
	cycles = MAX(cycles, 0);

	idled_cycles           += cycles;
	currentMIPS->downcount -= cycles;
	if (currentMIPS->downcount == 0)
		currentMIPS->downcount = -1;
}

/* In the order they come, with a 1 before each and a 0 after them. */
static void events_do_state(PointerWrap *p, int ver)
{
	int i;
	u8 there;

	if (state_loading(p))
		event_count = 0;
	for (i = event_count - 1; ; i--)
	{
		event_t event;

		there = i >= 0;
		if (there)
			event = events[i];
		else
			memset(&event, 0, sizeof(event));
		STATE_DO(p, there);
		if (there != 1 || state_failed(p))
			break;
		if (ver >= 3)
		{
			/* There may be padding, so do each one individually. */
			STATE_DO(p, event.time);
			STATE_DO(p, event.userdata);
			STATE_DO(p, event.type);
		}
		else
			STATE_DO(p, event);
		if (state_loading(p))
		{
			if (!more_events())
			{
				state_fail(p);
				break;
			}
			events[event_count++] = event;
		}
	}
	if (there != 0)
		state_fail(p);

	if (state_loading(p))
		for (i = 0; i < event_count / 2; i++)
		{
			const event_t event         = events[i];
			events[i]                   = events[event_count - 1 - i];
			events[event_count - 1 - i] = event;
		}
}

void coretiming_do_state(PointerWrap *p)
{
	const int ver = state_section(p, "CoreTiming", 1, 3);
	int count     = type_count;
	u8 unused     = 0;
	int i;

	if (!ver)
		return;

	STATE_DO(p, count);
	/* These (should) be filled in later by the modules. Only when loading: a save that fails partway
	 * wouldn't get to all the restores, and would leave the running game with broken events. */
	if (state_loading(p))
	{
		/* An older state can have event types that have since been merged or removed, like the
		 * per-object wait timeouts. Keep their slots: modules that still know them restore them
		 * below, and the rest stay harmless placeholders. */
		if (state_failed(p) || count < 0 || count > CORETIMING_MAX_TYPES || !set_type_count(MAX(count, type_count)))
		{
			state_fail(p);
			return;
		}
		break_types(0);
		/* The state's own events are 0..count-1, so one it doesn't have gets the first id after those. */
		next_type = count;
	}
	/* Needed in every pass, or each restore would look like a duplicate and get a new id. */
	for (i = 0; i < type_count; i++)
		types[i].restored = false;

	events_do_state(p, ver);
	/* Once a second queue of "threadsafe" events. Remove in the next section version upgrade. */
	STATE_DO(p, unused);
	if (unused)
		state_fail(p);

	STATE_DO(p, CPU_HZ);
	if (state_loading(p) && CPU_HZ <= 0)
	{
		CPU_HZ = INITIAL_HZ;
		state_fail(p);
	}
	STATE_DO(p, slice_length);
	STATE_DO(p, global_timer);
	STATE_DO(p, idled_cycles);

	if (ver >= 2)
	{
		STATE_DO(p, last_ticks);
		STATE_DO(p, last_us);
	}
	else
	{
		last_ticks = 0;
		last_us    = 0;
	}

	__AudioCPUMHzChange();
	state_section_end(p, "CoreTiming");
}
