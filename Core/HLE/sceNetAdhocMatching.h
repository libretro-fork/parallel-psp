/* Copyright (c) 2025- PPSSPP Project.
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

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"

/* Ad hoc matching: a host and its guests, or two equals, find each other and exchange small data. */

#ifdef __cplusplus
extern "C" {
#endif

void Register_sceNetAdhocMatching(void);
void __NetAdhocMatchingInit(void);
/* The code its threads run and its callbacks */
void matching_init_callbacks(void);
void __NetAdhocMatchingShutdown(void);
/* Ends every match, but the library stays as it is. */
void matching_term(void);

/* The parts of sceNetAdhoc's section, in this order, for each version of it */
void matching_state_inited(PointerWrap *p);
void matching_state_action(PointerWrap *p, bool there);
void matching_state_loop(PointerWrap *p, bool there);
void matching_state_threads(PointerWrap *p, bool there);
void matching_state_tick(PointerWrap *p, bool there);
/* After a load. What was waiting is forgotten, and whether the library is inited doesn't change: it
 * would leak the ports. */
void matching_state_loaded(void);

/* On a link everything goes on: all of the matches. */
void matching_state_link(PointerWrap *p);
void matching_forget(void);
/* After a load that ends in nothing */
void matching_state_undo(void);

#ifdef __cplusplus
}
#endif
