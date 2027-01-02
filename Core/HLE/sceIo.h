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

/* Files and directories, as games have them. */

#pragma once

#include <time.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/Serializer.h"
#include "Core/HLE/sceRtc.h"

void __IoInit(void);
void __IoDoState(PointerWrap *p);
void __IoShutdown(void);
void __IoVblank(void);
/* Reads that the game hasn't been told of yet may still go on. These wait for them, or for those to there. */
void __IoFinishReads(void);
void __IoFinishReadsAt(u32 address, u32 size);

/* What sceIoIoctl does, but for the delay: that is added to usec. */
int __IoIoctl(u32 id, u32 cmd, u32 in, u32 in_size, u32 out, u32 out_size, int *usec);

/* -1 with an error if there is none. */
u32 __IoGetFileHandleFromId(u32 id, u32 *error);
/* What sceIoOpen and sceIoRead charge, for loaders that read whole files without going through them. */
int __IoOpenDelayUs(const char *filename);
int __IoReadDelayUs(int size);
void ConvertTmToPspDateTime(ScePspDateTime *out, const struct tm *in, int microseconds);

void Register_IoFileMgrForKernel(void);
void Register_IoFileMgrForUser(void);
void Register_StdioForKernel(void);
void Register_StdioForUser(void);
