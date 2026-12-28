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

struct PointerWrap;

#ifdef __cplusplus
extern "C" {
#endif

/* The whole console, as a frontend's state holds it. */
void save_state_do(struct PointerWrap *p);
/* Whether the game in the last one had gone wrong: it is to stay stopped then. */
bool save_state_was_halted(void);
/* A new game: nothing has loaded a state of it yet. */
void save_state_init(void);

#ifdef __cplusplus
}
#endif
