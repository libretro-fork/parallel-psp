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

#include "Common/Serialize/SerializeC.h"

/* The header of a PSMF, which is at the start of a movie. */
#define PSMF_MAGIC                  0x464D5350u
#define PSMF_STREAM_VERSION_OFFSET  0x4
#define PSMF_STREAM_OFFSET_OFFSET   0x8
#define PSMF_STREAM_SIZE_OFFSET     0xC
#define PSMF_FIRST_TIMESTAMP_OFFSET 0x54
#define PSMF_LAST_TIMESTAMP_OFFSET  0x5A
#define PSMF_STREAM_COUNT_OFFSET    0x80
#define PSMF_STREAMS_OFFSET         0x82

#define PSMF_VIDEO_STREAM_ID        0xE0
#define PSMF_AUDIO_STREAM_ID        0xBD

/* In the host's order, and as mpeg_au_read() gives it: a game's has the halves of the time stamps
 * the other way around. */
typedef struct
{
	s64 pts;         /* presentation time stamp */
	s64 dts;         /* decode time stamp */
	u32 es_buffer;   /* WARNING: We abuse this to keep track of the stream number! */
	u32 es_size;
} mpeg_au_t;

/* One block of the scatter-gather list sceMpegBasePESpacketCopy walks. Shared because the PMP
 * video path reads the same list back. */
typedef struct
{
	u32 pSrc;
	u32 pDst;
	u32 Next;
	s32 iSize;
} SceMpegLLI;

#ifdef __cplusplus
extern "C" {
#endif

void __MpegInit(void);
void __MpegDoState(PointerWrap *p);
void __MpegShutdown(void);
void __MpegLoadModule(int version, u32 crc);

void Register_sceMpeg(void);

/* sceMpegBasePESpacketCopy hands the list it just walked to the PMP path, which decodes from it. */
void MpegSetPmpVideoSource(u32 addr, int blocks);

void __VideoPmpDoState(PointerWrap *p);

/* These numbers are big endian in a PSMF. */
u32 psmf_u32(const u8 *p);
s64 psmf_time_stamp(const u8 *p);

#ifdef __cplusplus
}
#endif
