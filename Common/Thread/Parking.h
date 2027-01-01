/* Copyright (c) 2026- PPSSPP Project.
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

/* Waiting for something without owning what is waited on: whoever is woken may free it at once, as
 * the one who wakes doesn't look at it afterwards. */

#pragma once

#include <boolean.h>
#include <retro_atomic.h>

#ifdef __cplusplus
extern "C" {
#endif

/* workers_start() and workers_stop() do this. */
void parking_init(void);
void parking_free(void);

/* After what is at that address was changed */
void parking_notify(const void *address);
/* Until done(arg), which is asked again after each of those */
typedef bool (*parking_done_t)(void *arg);
void parking_wait(const void *address, parking_done_t done, void *arg);
void parking_wait_for_zero(retro_atomic_int_t *value);

#ifdef __cplusplus
}
#endif
