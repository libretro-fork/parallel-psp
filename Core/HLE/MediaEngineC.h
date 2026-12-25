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

/* What the Media Engine does for other modules, for C and C++ alike. */

#pragma once

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Runs a job of the given length on the Media Engine, after whatever it's already busy with -
 * video decode, audio decode and SAS mixing all share it. Returns how long the caller waits for it
 * to finish, in microseconds. */
int MEScheduleJob(int us);

/* ATRAC3 for the SAS voices, see ATRAC_STATUS_FOR_SCESAS. */
u32 AtracSasAddStreamData(int atracID, u32 bufPtr, u32 bytesToAdd);
/* A frame, of at most 0x1000 samples. finish is set at the end, and left alone otherwise. */
void AtracSasDecodeData(int atracID, u8 *outbuf, int *SamplesNum, int *finish);
int AtracSasBindContextAndGetID(u32 contextAddr);

#ifdef __cplusplus
}
#endif
