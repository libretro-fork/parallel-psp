// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#pragma once

// HLEC.h for the modules that are still C++.

#include <type_traits>

#include "Common/CommonTypes.h"
#include "Common/Log.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/HLEC.h"
#include "Core/MIPS/MIPS.h"
#include "Core/ConfigValues.h"

inline void hleReSchedule(const char *reason) {
	hle_reschedule(reason);
}

[[nodiscard]]
inline u32 hleDelayResult(u32 result, const char *reason, int usec) {
	return hle_delay_result(result, reason, usec);
}

// These unwind the log stack.
template <typename T>
[[nodiscard]]
inline T hleNoLog(T t) {
	hleLeave();
	return t;
}
inline void hleNoLogVoid() {
	hleLeave();
}

// Calls a syscall from another syscall, managing the logging stack.
template<class R, class F, typename... Args>
inline R hleCallImpl(const char *module, const char *funcName, F func, Args... args) {
	const int depth = hle_begin_call(module, funcName);
	const R result = func(args...);
	hle_end_call(depth);
	return result;
}

#define hleCall(module, retType, funcName, ...) hleCallImpl<retType>(#module, #funcName, funcName, __VA_ARGS__)

// IMPORTANT: These *must* only be used directly in HLE functions. They cannot be used by utility functions
// called by them. Use regular ERROR_LOG etc for those.

template <typename T>
inline u32 hleLogValue(T res) {
	static_assert(std::is_integral<T>::value && sizeof(T) <= 4, "The log takes 32-bit numbers");
	return (u32)res;
}

// Note: ## is to eat the last comma if it's not needed (no arguments).
#define hleLogReturnHelper(t, level, res, ...) \
	static_cast<std::decay<decltype(res)>::type>(hle_log((int)(t), (level), __FILE__, __LINE__, hleLogValue(res), ##__VA_ARGS__, nullptr))

#define hleLogError(t, res, ...) hleLogReturnHelper(t, ERROR_LEVEL, res, ##__VA_ARGS__)
#define hleLogWarning(t, res, ...) hleLogReturnHelper(t, WARNING_LEVEL, res, ##__VA_ARGS__)
#define hleLogDebug(t, res, ...) hleLogReturnHelper(t, DEBUG_LEVEL, res, ##__VA_ARGS__)
#define hleLogInfo(t, res, ...) hleLogReturnHelper(t, INFO_LEVEL, res, ##__VA_ARGS__)
#define hleLogVerbose(t, res, ...) hleLogReturnHelper(t, VERBOSE_LEVEL, res, ##__VA_ARGS__)

#define hleLogDebugOrWarn(t, res, ...) hleLogReturnHelper(t, WARNING_LEVEL | HLE_LOG_IF_ERROR, res, ##__VA_ARGS__)
#define hleLogDebugOrError(t, res, ...) hleLogReturnHelper(t, ERROR_LEVEL | HLE_LOG_IF_ERROR, res, ##__VA_ARGS__)
