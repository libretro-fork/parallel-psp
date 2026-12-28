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

/* The emulated machine's clock, for C and C++ alike, and the events that are to come. Time is measured
 * in main CPU clock cycles.
 *
 * A callback gets how many cycles late it is, so it goes on with:
 *
 *	coretiming_schedule(period - cycles_late, event, userdata);
 */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/Serializer.h"

/* Far more than there are. */
#define CORETIMING_MAX_TYPES 4096

#ifdef __cplusplus
extern "C" {
#endif

extern int CPU_HZ;

/* For the program that starts, whose CPU is there, and after it. */
void coretiming_init(void);
void coretiming_shutdown(void);
void coretiming_do_state(PointerWrap *p);

/* False if that was it already. */
bool coretiming_set_clock(int hz);
/* CPU cycles since the start of the game. */
u64 coretiming_ticks(void);
u64 coretiming_us(void);

#define US_TO_CYCLES(us)     ((s64)(CPU_HZ / 1000000) * (s64)(us))
#define CYCLES_TO_US(cycles) (((s64)(cycles) * 1000000) / CPU_HZ)

typedef void (*coretiming_callback_t)(u64 userdata, int cycles_late);
/* The number of the event. The name is kept, not copied. */
int coretiming_register(const char *name, coretiming_callback_t callback);
/* The same for a number out of a state, or -1 for an event that the state doesn't have. The number that
 * it has from then on. */
int coretiming_restore(int event, const char *name, coretiming_callback_t callback);

/* userdata gets written to states, so no pointers. */
void coretiming_schedule(s64 cycles, int event, u64 userdata);
/* The cycles that were left. */
s64 coretiming_unschedule(int event, u64 userdata);
/* Runs the events that are due. */
void coretiming_advance(void);
/* Those are looked for right away, whatever is left of the slice. */
void coretiming_force_check(void);
/* No events, and no kinds of them */
void coretiming_reset(void);
/* Skips the time to the next one. */
void coretiming_idle(void);
bool coretiming_is_scheduled(int event);
/* All there are of that event. */
void coretiming_remove(int event);

#ifdef __cplusplus
}
#endif
