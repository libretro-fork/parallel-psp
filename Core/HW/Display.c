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

#include "Core/CoreTimingC.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/HLE/sceIo.h"
#include "Core/HW/Display.h"

#define HCOUNT_PER_VBLANK 286

static u64 frame_start;
static int vblanks;
/* The hcount is computed from the clock. */
static int vcount;
/* The accumulated hcount can be adjusted, this is the base. */
static u32 hcount_base;
static int is_vblank;

int __DisplayGetNumVblanks(void)
{
	return vblanks;
}

int __DisplayGetVCount(void)
{
	return vcount;
}

bool DisplayIsVblank(void)
{
	return is_vblank != 0;
}

u64 DisplayFrameStartTicks(void)
{
	return frame_start;
}

u32 __DisplayGetCurrentHcount(void)
{
	const int ticks_into_frame = (int)(coretiming_ticks() - frame_start);
	const int ticks_per_line   = CPU_HZ / 60 / HCOUNT_PER_VBLANK;

	/* Can't seem to produce a 0 on real hardware, offsetting by 1 makes things look right. */
	return 1 + (ticks_into_frame / ticks_per_line);
}

u32 __DisplayGetAccumulatedHcount(void)
{
	/* The hCount is always a positive int, and wraps from 0x7FFFFFFF -> 0. */
	return (hcount_base + __DisplayGetCurrentHcount()) & 0x7FFFFFFF;
}

void DisplayAdjustAccumulatedHcount(u32 diff)
{
	hcount_base += diff;
}

void DisplayFireVblankStart(void)
{
	frame_start = coretiming_ticks();
	vblanks++;
	is_vblank    = 1;
	vcount++;
	hcount_base += HCOUNT_PER_VBLANK;
	if (hcount_base > 0x7FFFFFFF)
		hcount_base -= 0x80000000u;
}

void DisplayFireVblankEnd(void)
{
	is_vblank = 0;
	__IoVblank();
	__CtrlVblank();
}

void DisplayHWInit(void)
{
	frame_start = 0;
	vblanks     = 0;
	is_vblank   = 0;
	vcount      = 0;
	hcount_base = 0;
}

void DisplayHWDoState(PointerWrap *p, bool old)
{
	STATE_DO(p, frame_start);
	STATE_DO(p, vcount);
	if (old)
	{
		double base = 0.0;

		STATE_DO(p, base);
		hcount_base = (u32)(int)base;
	}
	else
		STATE_DO(p, hcount_base);
	STATE_DO(p, is_vblank);
}
