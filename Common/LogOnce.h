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

#pragma once

#include <boolean.h>

#ifdef __cplusplus
#include "Common/Log.h"
#else
#include "Common/LogC.h"
#endif

/* The name of a message, n, is only compared by address: one a place is enough. */
#define DEBUG_LOG_ONCE(n, t, ...)  do { if (should_log_n_times(#n, 1)) { DEBUG_LOG(t, __VA_ARGS__); } } while (0)
#define ERROR_LOG_ONCE(n, t, ...)  do { if (should_log_n_times(#n, 1)) { ERROR_LOG(t, __VA_ARGS__); } } while (0)
#define WARN_LOG_ONCE(n, t, ...)   do { if (should_log_n_times(#n, 1)) { WARN_LOG(t, __VA_ARGS__); } } while (0)
#define NOTICE_LOG_ONCE(n, t, ...) do { if (should_log_n_times(#n, 1)) { NOTICE_LOG(t, __VA_ARGS__); } } while (0)
#define INFO_LOG_ONCE(n, t, ...)   do { if (should_log_n_times(#n, 1)) { INFO_LOG(t, __VA_ARGS__); } } while (0)

#define ERROR_LOG_N_TIMES(s, n, t, ...)  do { if (should_log_n_times(#s, n)) { ERROR_LOG(t, __VA_ARGS__); } } while (0)
#define WARN_LOG_N_TIMES(s, n, t, ...)   do { if (should_log_n_times(#s, n)) { WARN_LOG(t, __VA_ARGS__); } } while (0)
#define NOTICE_LOG_N_TIMES(s, n, t, ...) do { if (should_log_n_times(#s, n)) { NOTICE_LOG(t, __VA_ARGS__); } } while (0)
#define INFO_LOG_N_TIMES(s, n, t, ...)   do { if (should_log_n_times(#s, n)) { INFO_LOG(t, __VA_ARGS__); } } while (0)

#ifdef __cplusplus
extern "C" {
#endif

/* Any thread. */
bool should_log_n_times(const char *identifier, int n);
void log_n_times_reset(void);

#ifdef __cplusplus
}
#endif
