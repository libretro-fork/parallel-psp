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

#pragma once

#include <cstddef>

#include "ppsspp_config.h"
#include "CommonFuncs.h"

#include "Common/LogC.h"

#define LOG_TYPE_ENUM(name) name,
enum class Log {
	LOG_TYPE_LIST(LOG_TYPE_ENUM)
	NUMBER_OF_LOGS,  // Must be last
};
#undef LOG_TYPE_ENUM

enum class LogLevel : int {
	LNOTICE = NOTICE_LEVEL,
	LERROR = ERROR_LEVEL,
	LWARNING = WARNING_LEVEL,
	LINFO = INFO_LEVEL,
	LDEBUG = DEBUG_LEVEL,
	LVERBOSE = VERBOSE_LEVEL,
};

// Level and enabled flag packed in one atomic word: any thread may log while
// another changes the settings.
struct LogChannel {
	enum { DISABLED_BIT = LOG_CHANNEL_DISABLED, LEVEL_MASK = LOG_CHANNEL_LEVEL };

	LogChannel() {
		retro_atomic_int_init(&state_, (int)LogLevel::LDEBUG);
	}

	LogLevel Level() const {
		return (LogLevel)(Load() & LEVEL_MASK);
	}
	bool Enabled() const {
		return (Load() & DISABLED_BIT) == 0;
	}
	void SetLevel(LogLevel level) {
		Store(level, Enabled());
	}
	void Set(LogLevel level, bool enabled) {
		Store(level, enabled);
	}

	bool IsEnabled(LogLevel logLevel) const {
		const int s = Load();
		return (s & DISABLED_BIT) == 0 && (int)logLevel <= (s & LEVEL_MASK);
	}

private:
	int Load() const {
		return retro_atomic_load_relaxed_int(const_cast<retro_atomic_int_t *>(&state_));
	}
	void Store(LogLevel level, bool enabled) {
		retro_atomic_store_relaxed_int(&state_, ((int)level & LEVEL_MASK) | (enabled ? 0 : DISABLED_BIT));
	}
	retro_atomic_int_t state_;
};

// C sees the channels as the words they are.
static_assert(sizeof(LogChannel) == sizeof(retro_atomic_int_t), "LogChannel is one word");
extern "C" bool *g_bLogEnabledSetting;
extern "C" LogChannel g_log[(size_t)Log::NUMBER_OF_LOGS];

inline bool GenericLogEnabled(Log type, LogLevel level) {
	return g_log[(int)type].IsEnabled(level) && (*g_bLogEnabledSetting);
}

extern "C" ATTR_FORMAT_PRINTF(5, 6) void GenericLog(Log type, LogLevel level, const char *file, int line, MSVC_FORMAT_PRINTF const char *fmt, ...);

// Let the compiler optimize this out.
// TODO: Compute a dynamic max level as well that can be checked here.
#define GENERIC_LOG(t, v, ...) \
	if ((int)v <= MAX_LOGLEVEL && GenericLogEnabled(t, v)) { \
		GenericLog(t, v, __FILE__, __LINE__, __VA_ARGS__); \
	}

#define ERROR_LOG(t,...)   do { GENERIC_LOG(t, LogLevel::LERROR,   __VA_ARGS__) } while (false)
#define WARN_LOG(t,...)    do { GENERIC_LOG(t, LogLevel::LWARNING, __VA_ARGS__) } while (false)
#define NOTICE_LOG(t,...)  do { GENERIC_LOG(t, LogLevel::LNOTICE,  __VA_ARGS__) } while (false)
#define INFO_LOG(t,...)    do { GENERIC_LOG(t, LogLevel::LINFO,    __VA_ARGS__) } while (false)
#define DEBUG_LOG(t,...)   do { GENERIC_LOG(t, LogLevel::LDEBUG,   __VA_ARGS__) } while (false)
#define VERBOSE_LOG(t,...) do { GENERIC_LOG(t, LogLevel::LVERBOSE, __VA_ARGS__) } while (false)

// Currently only actually shows a dialog box on Windows.
ATTR_FORMAT_PRINTF(6, 7) bool HandleAssert(bool isDebugAssert, const char *function, const char *file, int line, const char *expression, MSVC_FORMAT_PRINTF const char *format, ...);

// These allow us to get a small amount of information into assert messages.
// They can have a value between 0 and 15.
enum class DebugCounter {
	APP_BOOT = 0,
	GAME_BOOT = 1,
	GAME_SHUTDOWN = 2,
	CPUCORE_SWITCHES = 3,
};

bool HitAnyAsserts();
void ResetHitAnyAsserts();
void IncrementDebugCounter(DebugCounter counter);
typedef void (*AssertNoCallbackFunc)(const char *message, void *userdata);

#if defined(__ANDROID__)
// Tricky macro to get the basename, that also works if *built* on Win32.
// Doesn't mean this macro can be used on Win32 though.
#define __FILENAME__ (__builtin_strrchr(__FILE__, '/') ? __builtin_strrchr(__FILE__, '/') + 1 : (__builtin_strrchr(__FILE__, '\\') ? __builtin_strrchr(__FILE__, '\\') + 1 : __FILE__))
#else
#define __FILENAME__ __FILE__
#endif

// If we're a debug build, _dbg_assert_ is active. Not otherwise, even on Windows.
#if defined(_DEBUG)

#define _dbg_assert_(_a_) \
	if (!(_a_)) {\
		if (!HandleAssert(true, __FUNCTION__, __FILENAME__, __LINE__, #_a_, "Assert!\n")) Crash(); \
	}

#define _dbg_assert_or_log_(_a_) \
	if (!(_a_)) {\
		if (!HandleAssert(true, __FUNCTION__, __FILENAME__, __LINE__, #_a_, "Assert!\n")) Crash(); \
	}

#define _dbg_assert_msg_(_a_, ...) \
	if (!(_a_)) { \
		if (!HandleAssert(true, __FUNCTION__, __FILENAME__, __LINE__, #_a_, __VA_ARGS__)) Crash(); \
	}

#define _dbg_assert_msg_or_log_(_a_, log, ...) \
	if (!(_a_)) { \
		if (!HandleAssert(true, __FUNCTION__, __FILENAME__, __LINE__, #_a_, __VA_ARGS__)) Crash(); \
	}

#else // not debug

#ifndef _dbg_assert_
#define _dbg_assert_(_a_) {}
#define _dbg_assert_or_log_(_a_) \
	if (!(_a_)) { \
		ERROR_LOG(Log::System, "Assert! " ## #_a_); \
	}
#define _dbg_assert_msg_(_a_, _desc_, ...) {}
#define _dbg_assert_msg_or_log_(_a_, log, ...) \
	if (!(_a_)) { \
		ERROR_LOG(log, __VA_ARGS__); \
	}

#endif // dbg_assert

#endif // MAX_LOGLEVEL DEBUG

// Just INFO_LOGs on nonWindows. On Windows it outputs to the VS output console.
void OutputDebugStringUTF8(const char *p);
