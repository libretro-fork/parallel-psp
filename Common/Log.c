/* Copyright (C) 2003 Dolphin Project.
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
 * Official SVN repository and contact information can be found at
 * http://code.google.com/p/dolphin-emu/ */

#include <retro_posix_source.h>

#include <stdarg.h>
#include <stdio.h>

#include <compat/msvc.h>
#include <retro_miscellaneous.h>

#include "Common/CommonTypes.h"
#include "Common/LogC.h"

static bool hit_any_asserts;
/* By DEBUG_COUNTER_*. They have a digit each. */
static u8 debug_counters[8];

void IncrementDebugCounter(int counter)
{
	debug_counters[counter] = (u8)MIN(debug_counters[counter] + 1, 15);
}

/* It is said through the frontend's log, and the core carries on: no message box, no stderr, no exit. What the assertion
 * guarded against may still go wrong after it. */
bool HandleAssert(bool is_debug, const char *function, const char *file, int line, const char *expression, const char *format, ...)
{
	char text[2048];
	u32 counters = 0;
	va_list args;
	int i;

	(void)is_debug;
	va_start(args, format);
	vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	for (i = 0; i < 8; i++)
		counters |= (u32)debug_counters[7 - i] << (i * 4);
	ERROR_LOG(LOG_System, "(%s:%s:%d:%08x): [%s] %s", file, function, line, counters, expression, text);
	hit_any_asserts = true;
	return true;
}

bool HitAnyAsserts(void)
{
	return hit_any_asserts;
}

void ResetHitAnyAsserts(void)
{
	hit_any_asserts = false;
}
