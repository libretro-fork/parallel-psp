/* Copyright (c) 2020- PPSSPP Project.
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

/* The player's plugins: PRX files in PSP/PLUGINS of the memory stick that run along with a game. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/Serializer.h"

typedef struct plugin
{
	char name[128];
	char path[384];  /* the guest's */
} plugin_t;

#ifdef __cplusplus
extern "C" {
#endif

/* Finds those for the game. Before the memory is there: they can ask for more of it. */
void plugins_init(void);
void plugins_shutdown(void);
void plugins_do_state(PointerWrap *p);

/* The next one that is to run, or the first after NULL. */
const plugin_t *plugins_next(const plugin_t *plugin);

#ifdef __cplusplus
}
#endif
