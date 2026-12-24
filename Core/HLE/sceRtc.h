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

/* The console's calendar. */

#pragma once

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"

typedef struct PSPTimeval {
	s32 tv_sec;
	s32 tv_usec;
} PSPTimeval;

typedef struct ScePspDateTime {
	s16 year;
	s16 month;
	s16 day;
	s16 hour;
	s16 minute;
	s16 second;
	u32 microsecond;
} ScePspDateTime;

#ifdef __cplusplus
extern "C" {
#endif

void __RtcInit(void);
void __RtcDoState(PointerWrap *p);

void __RtcTimeOfDay(PSPTimeval *tv);
u64 __RtcGetCurrentTick(void);
/* UTC seconds that the console's clock starts at in this boot. */
s64 RtcStartTime(void);

void Register_sceRtc(void);
void Register_sceRtc_driver(void);

#ifdef __cplusplus
}
#endif
