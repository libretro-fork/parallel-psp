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

/* The display's scanout: the vertical blank and the lines that went by. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Since the start, not in save states. */
int __DisplayGetNumVblanks(void);
int __DisplayGetVCount(void);
bool DisplayIsVblank(void);
u64 DisplayFrameStartTicks(void);
u32 __DisplayGetCurrentHcount(void);
u32 __DisplayGetAccumulatedHcount(void);
void DisplayAdjustAccumulatedHcount(u32 diff);

void DisplayFireVblankStart(void);
void DisplayFireVblankEnd(void);

void DisplayHWInit(void);
/* old is for states that have the lines as a double. */
void DisplayHWDoState(PointerWrap *p, bool old);

#ifdef __cplusplus
}
#endif
