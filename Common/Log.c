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
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <compat/msvc.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>

#include "Common/CommonTypes.h"
#include "Common/LogC.h"

#define LOG_TYPE_NAME(name) #name,
static const char *const channels[] =
{
	LOG_TYPE_LIST(LOG_TYPE_NAME)
};

/* The function stays when it is turned off: another thread can be about to call it. */
static log_output_t output;
static retro_atomic_int_t has_output = RETRO_ATOMIC_INT_INITIALIZER(0);

static bool hit_any_asserts;
/* By DEBUG_COUNTER_*. They have a digit each. */
static u8 debug_counters[8];

void log_set_output(log_output_t function)
{
	if (function)
		output = function;
	retro_atomic_store_release_int(&has_output, function != NULL);
}

void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...)
{
	char buffer[1024];
	char *text = buffer;
	va_list args;
	int length;

	if (!retro_atomic_load_acquire_int(&has_output))
		return;
	va_start(args, fmt);
	length = vsnprintf(buffer, sizeof(buffer) - 1, fmt, args);
	va_end(args);
	if (length < 0)
		return;
	/* Hardly ever: a shader that doesn't compile. */
	if ((size_t)length >= sizeof(buffer) - 1)
	{
		text = (char *)malloc((size_t)length + 2);
		if (text)
		{
			va_start(args, fmt);
			vsnprintf(text, (size_t)length + 1, fmt, args);
			va_end(args);
		}
		else
		{
			text   = buffer;
			length = (int)strlen(buffer);
		}
	}
	text[length]     = '\n';
	text[length + 1] = '\0';

	output(level, channels[type], text);
#ifdef _WIN32
	if (IsDebuggerPresent())
	{
		char place[512];

		snprintf(place, sizeof(place), "%s:%d [%s]: ", file, line, channels[type]);
		OutputDebugStringA(place);
		OutputDebugStringA(text);
	}
#else
	(void)file;
	(void)line;
#endif
	if (text != buffer)
		free(text);
}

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
