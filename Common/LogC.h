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

/* Logging, for C and C++ alike. C++ has the same types as enum classes in Common/Log.h, and
 * the same macros. */

#pragma once

#include <boolean.h>

#define	NOTICE_LEVEL  1  /* VERY important information that is NOT errors. Like startup and debugprintfs from the game itself. */
#define	ERROR_LEVEL   2  /* Important errors. */
#define	WARNING_LEVEL 3  /* Something is suspicious. */
#define	INFO_LEVEL    4  /* General information. */
#define	DEBUG_LEVEL   5  /* Detailed debugging - might make things slow. */
#define	VERBOSE_LEVEL 6  /* Noisy debugging - sometimes needed but usually unimportant. */

/* What is above it isn't compiled in. For more detail, change this to DEBUG_LEVEL or VERBOSE_LEVEL. */
#ifndef MAX_LOGLEVEL
#define MAX_LOGLEVEL INFO_LEVEL
#endif

#define LOG_TYPE_LIST(X) \
	X(System)  /* Catch-all for uncategorized things */ \
	X(Config) \
	X(Boot) \
	X(Common) \
	X(CPU) \
	X(FileSystem) \
	X(G3D) \
	X(TexCache) \
	X(HLE) \
	X(JIT) \
	X(Loader) \
	X(Mpeg) \
	X(Atrac) \
	X(ME) \
	X(MemMap) \
	X(SasMix) \
	X(SaveState) \
	X(FrameBuf) \
	X(Audio) \
	X(IO) \
	X(Achievements) \
	X(HTTP) \
	X(Printf) \
	X(TexReplacement) \
	X(Debugger) \
	X(GeDebugger) \
	X(UI) \
	X(IAP) \
	X(CwCheats) \
	X(Net)  /* Non-sce related networking logs. */ \
	X(sceAudio) \
	X(sceCtrl) \
	X(sceDisplay) \
	X(sceFont) \
	X(sceGe) \
	X(sceIntc) \
	X(sceIo) \
	X(sceKernel) \
	X(sceModule) \
	X(sceNet) \
	X(sceRtc) \
	X(sceSas) \
	X(sceUtility) \
	X(sceMisc) \
	X(sceReg)

#ifdef __cplusplus
extern "C" {
#endif
/* Where the lines go: nowhere until it is set, or with NULL. channel is the name of a LogType, and text ends in a newline.
 * They can come from any thread. */
typedef void (*log_output_t)(int level, const char *channel, const char *text);
void log_set_output(log_output_t output);

void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...)
#ifdef __GNUC__
	__attribute__((format(printf, 5, 6)))
#endif
	;

/* An assertion that failed. True to carry on, which it always is. */
bool HandleAssert(bool is_debug, const char *function, const char *file, int line, const char *expression, const char *format, ...)
#ifdef __GNUC__
	__attribute__((format(printf, 6, 7)))
#endif
	;
bool HitAnyAsserts(void);
void ResetHitAnyAsserts(void);

/* What had happened by then is in its message: these count to 15. */
enum
{
	DEBUG_COUNTER_GAME_BOOT = 1,
	DEBUG_COUNTER_GAME_SHUTDOWN = 2,
	DEBUG_COUNTER_CPUCORE_SWITCHES = 3
};
void IncrementDebugCounter(int counter);
#ifdef __cplusplus
}
#endif

#ifndef __cplusplus

#define LOG_TYPE_ENUM(name) LOG_##name,
enum LogType {
	LOG_TYPE_LIST(LOG_TYPE_ENUM)
	LOG_NUMBER_OF_LOGS
};
#undef LOG_TYPE_ENUM

#define GENERIC_LOG_ENABLED(t, v) ((v) <= MAX_LOGLEVEL)

#define GENERIC_LOG(t, v, ...) \
	do { if (GENERIC_LOG_ENABLED(t, v)) GenericLog(t, v, __FILE__, __LINE__, __VA_ARGS__); } while (0)

#define ERROR_LOG(t, ...)   GENERIC_LOG(t, ERROR_LEVEL,   __VA_ARGS__)
#define WARN_LOG(t, ...)    GENERIC_LOG(t, WARNING_LEVEL, __VA_ARGS__)
#define NOTICE_LOG(t, ...)  GENERIC_LOG(t, NOTICE_LEVEL,  __VA_ARGS__)
#define INFO_LOG(t, ...)    GENERIC_LOG(t, INFO_LEVEL,    __VA_ARGS__)
#define DEBUG_LOG(t, ...)   GENERIC_LOG(t, DEBUG_LEVEL,   __VA_ARGS__)
#define VERBOSE_LOG(t, ...) GENERIC_LOG(t, VERBOSE_LEVEL, __VA_ARGS__)

#endif
