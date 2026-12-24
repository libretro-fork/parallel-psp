// Copyright (C) 2003 Dolphin Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official SVN repository and contact information can be found at
// http://code.google.com/p/dolphin-emu/

#include <string>
#include <retro_atomic.h>

#include "ppsspp_config.h"

#include "Common/CommonTypes.h"
#include "Common/Log.h"
#include "Common/StringUtils.h"
#include "Common/Data/Encoding/Utf8.h"
#include "Common/Thread/ThreadUtil.h"
#include "Common/System/System.h"

#if PPSSPP_PLATFORM(ANDROID)
#include <android/log.h>
#elif PPSSPP_PLATFORM(WINDOWS)
#include "CommonWindows.h"
#endif

#define LOG_BUF_SIZE 2048

static bool hitAnyAsserts = false;

// Rotating slots: the writer fills one, then publishes its index. A reader racing a
// writer several updates ahead may see a torn string; it's only assert decoration.
struct AssertInfoSlot {
	char text[64];
};
static AssertInfoSlot g_extraAssertInfo[4] = { { "menu" } };
static retro_atomic_int_t g_extraAssertInfoIndex;
static retro_atomic_int_t g_extraAssertInfoNext;
static bool g_exitOnAssert;
static AssertNoCallbackFunc g_assertCancelCallback = 0;
static void *g_assertCancelCallbackUserData = 0;

u8 g_debugCounters[8];

void IncrementDebugCounter(DebugCounter counter) {
	int value = g_debugCounters[(int)counter] + 1;
	if (value > 15)
		value = 15;
	if (value < 0)
		value = 0;
	g_debugCounters[(int)counter] = value;
}

bool HandleAssert(bool isDebugAssert, const char *function, const char *file, int line, const char *expression, const char* format, ...) {
	// Read message and write it to the log
	char text[LOG_BUF_SIZE];
	va_list args;
	va_start(args, format);
	vsnprintf(text, sizeof(text), format, args);
	va_end(args);

	// Secondary formatting. Wonder if this can be combined into the vsnprintf somehow.
	char formatted[LOG_BUF_SIZE + 128];
	{
		const AssertInfoSlot &slot = g_extraAssertInfo[retro_atomic_load_acquire_int(&g_extraAssertInfoIndex) & 3];
		char info[sizeof(slot.text)];
		memcpy(info, slot.text, sizeof(info));
		info[sizeof(info) - 1] = '\0';
		u32 debugCounters = 0;
		for (int i = 0; i < 8; i++) {
			debugCounters |= g_debugCounters[7 - i] << (i * 4);
		}
		snprintf(formatted, sizeof(formatted), "(%s:%s:%d:%08x): [%s] (%s) %s", file, function, line, debugCounters, expression, info, text);
	}

	// A core reports through the frontend's log and carries on: no message box, no stderr,
	// no exit. What the assertion guarded against may still go wrong after it; the log says where.
	ERROR_LOG(Log::System, "%s", formatted);

	hitAnyAsserts = true;
	return true;
}

// These are mainly used for unit testing.
bool HitAnyAsserts() {
	return hitAnyAsserts;
}
void ResetHitAnyAsserts() {
	hitAnyAsserts = false;
}
