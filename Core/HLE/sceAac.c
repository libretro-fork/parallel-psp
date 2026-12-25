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

#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceAac.h"
#include "Core/HW/AudioStream.h"

#define ERROR_AAC_INVALID_ADDRESS   0x80691002u
#define ERROR_AAC_INVALID_PARAMETER 0x80691003u

static audio_stream_t *streams;

void __AACShutdown(void)
{
	audio_stream_clear(&streams);
}

void __AACDoState(PointerWrap *p)
{
	if (!state_section(p, "sceAAC", 0, 1))
	{
		if (state_loading(p))
			__AACShutdown();
		return;
	}
	audio_stream_list_state(p, &streams);
	state_section_end(p, "sceAAC");
}

static u32 sceAacExit(u32 id)
{
	if (!audio_stream_remove(&streams, id))
		return hleLogError(LOG_ME, -1, "bad aac ID");
	return hleLogInfo(LOG_ME, 0);
}

static u32 sceAacInit(u32 id)
{
	audio_stream_t *s;
	u64 start;
	u32 end, buf, buf_size, pcm, pcm_size;
	int freq;

	if (!IsValidRange(id, 36))
		return hleLogError(LOG_ME, ERROR_AAC_INVALID_ADDRESS, "AAC Invalid id address %08x", id);

	start    = ReadUnchecked_U64(id);
	end      = ReadUnchecked_U32(id + 8);
	buf      = ReadUnchecked_U32(id + 16);
	buf_size = ReadUnchecked_U32(id + 20);
	pcm      = ReadUnchecked_U32(id + 24);
	pcm_size = ReadUnchecked_U32(id + 28);
	freq     = ReadUnchecked_U32(id + 32);
	if (buf == 0 || pcm == 0)
		return hleLogError(LOG_ME, ERROR_AAC_INVALID_ADDRESS, "AAC INVALID ADDRESS AuBuf %08x PCMBuf %08x", buf, pcm);
	if (start > end)
		return hleLogError(LOG_ME, ERROR_AAC_INVALID_PARAMETER, "AAC INVALID startPos %08x endPos %08x", (u32)start, end);
	if (buf_size < 8192 || pcm_size < 8192)
		return hleLogError(LOG_ME, ERROR_AAC_INVALID_PARAMETER, "AAC INVALID PARAMETER, bufferSize %i outputSize %i", buf_size, pcm_size);
	if (freq != 24000 && freq != 32000 && freq != 44100 && freq != 48000)
		return hleLogError(LOG_ME, ERROR_AAC_INVALID_PARAMETER, "AAC INVALID freq %i", freq);

	/* In place of one that the id already has. */
	s = audio_stream_add(&streams, id, PSP_CODEC_AAC);
	if (!s)
		return hleLogError(LOG_ME, -1, "out of memory");
	s->start       = start;
	s->end         = end;
	s->buf         = buf;
	s->buf_size    = buf_size;
	s->pcm         = pcm;
	s->pcm_size    = pcm_size;
	s->freq        = freq;
	s->channels    = 2;
	s->max_samples = pcm_size / 4;
	s->read_pos    = (int)start;
	return hleLogDebug(LOG_ME, id, "startPos %08x endPos %08x AuBuf %08x AuBufSize %08x PCMbuf %08x PCMbufSize %08x freq %d", (u32)start, end, buf, buf_size, pcm, pcm_size, freq);
}

static u32 sceAacInitResource(u32 numberIds)
{
	(void)numberIds;
	/* Do nothing here */
	return hleLogWarning(LOG_ME, 0);
}

static u32 sceAacTermResource(void)
{
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

/* return the size of output pcm, <0 error */
static u32 sceAacDecode(u32 id, u32 pcmAddr)
{
	audio_stream_t *s = audio_stream_find(streams, id);

	if (!s)
		return hleLogError(LOG_ME, -1, "bad aac id");
	return hleLogDebug(LOG_ME, audio_stream_decode(s, pcmAddr));
}

static u32 sceAacGetLoopNum(u32 id)
{
	const audio_stream_t *s = audio_stream_find(streams, id);

	if (!s)
		return hleLogError(LOG_ME, -1, "bad aac id");
	return hleLogInfo(LOG_ME, s->loops);
}

static u32 sceAacSetLoopNum(u32 id, int loop)
{
	audio_stream_t *s = audio_stream_find(streams, id);

	if (!s)
		return hleLogError(LOG_ME, -1, "bad aac id");
	s->loops = loop;
	return hleLogInfo(LOG_ME, 0);
}

/* return 1 to read more data stream, 0 don't read, <0 error */
static int sceAacCheckStreamDataNeeded(u32 id)
{
	const audio_stream_t *s = audio_stream_find(streams, id);

	if (!s)
		return hleLogError(LOG_ME, -1, "bad aac id");
	return hleLogDebug(LOG_ME, audio_stream_needed(s) > 0);
}

/* check how many bytes we have read from source file */
static u32 sceAacNotifyAddStreamData(u32 id, int size)
{
	audio_stream_t *s = audio_stream_find(streams, id);

	if (!s)
		return hleLogError(LOG_ME, -1, "bad aac id");
	audio_stream_added(s, size);
	return hleLogDebug(LOG_ME, 0);
}

/* read from stream position srcPos of size bytes into buff */
static u32 sceAacGetInfoToAddStreamData(u32 id, u32 buff, u32 size, u32 srcPos)
{
	audio_stream_t *s = audio_stream_find(streams, id);

	if (!s)
		return hleLogError(LOG_ME, -1, "bad aac id");
	audio_stream_get_info(s, buff, size, srcPos);
	return hleLogDebug(LOG_ME, 0);
}

static u32 sceAacGetMaxOutputSample(u32 id)
{
	const audio_stream_t *s = audio_stream_find(streams, id);

	if (!s)
		return hleLogError(LOG_ME, -1, "bad aac id");
	return hleLogDebug(LOG_ME, s->max_samples);
}

static u32 sceAacGetSumDecodedSample(u32 id)
{
	const audio_stream_t *s = audio_stream_find(streams, id);

	if (!s)
		return hleLogError(LOG_ME, -1, "bad aac id");
	return hleLogDebug(LOG_ME, s->decoded_samples);
}

static u32 sceAacResetPlayPosition(u32 id)
{
	audio_stream_t *s = audio_stream_find(streams, id);

	if (!s)
		return hleLogError(LOG_ME, -1, "bad aac id");
	audio_stream_rewind(s);
	return hleLogInfo(LOG_ME, 0);
}

HLE_WRAP1(HLE_RET, sceAacInit, N)
HLE_WRAP1(HLE_RET, sceAacExit, N)
HLE_WRAP1(HLE_RET, sceAacInitResource, N)
HLE_WRAP0(HLE_RET, sceAacTermResource)
HLE_WRAP2(HLE_RET, sceAacDecode, N, N)
HLE_WRAP1(HLE_RET, sceAacGetLoopNum, N)
HLE_WRAP2(HLE_RET, sceAacSetLoopNum, N, N)
HLE_WRAP1(HLE_RET, sceAacCheckStreamDataNeeded, N)
HLE_WRAP2(HLE_RET, sceAacNotifyAddStreamData, N, N)
HLE_WRAP4(HLE_RET, sceAacGetInfoToAddStreamData, N, N, N, N)
HLE_WRAP1(HLE_RET, sceAacGetMaxOutputSample, N)
HLE_WRAP1(HLE_RET, sceAacGetSumDecodedSample, N)
HLE_WRAP1(HLE_RET, sceAacResetPlayPosition, N)

static const HLEFunction sceAac[] = {
	{ 0xE0C89ACA, Wrap_sceAacInit,                   "sceAacInit",                   'x', "x",    0, 0 },
	{ 0x33B8C009, Wrap_sceAacExit,                   "sceAacExit",                   'x', "x",    0, 0 },
	{ 0x5CFFC57C, Wrap_sceAacInitResource,           "sceAacInitResource",           'x', "x",    0, 0 },
	{ 0x23D35CAE, Wrap_sceAacTermResource,           "sceAacTermResource",           'x', "",     0, 0 },
	{ 0x7E4CFEE4, Wrap_sceAacDecode,                 "sceAacDecode",                 'x', "xx",   0, 0 },
	{ 0x523347D9, Wrap_sceAacGetLoopNum,             "sceAacGetLoopNum",             'x', "x",    0, 0 },
	{ 0xBBDD6403, Wrap_sceAacSetLoopNum,             "sceAacSetLoopNum",             'x', "xi",   0, 0 },
	{ 0xD7C51541, Wrap_sceAacCheckStreamDataNeeded,  "sceAacCheckStreamDataNeeded",  'i', "x",    0, 0 },
	{ 0xAC6DCBE3, Wrap_sceAacNotifyAddStreamData,    "sceAacNotifyAddStreamData",    'x', "xi",   0, 0 },
	{ 0x02098C69, Wrap_sceAacGetInfoToAddStreamData, "sceAacGetInfoToAddStreamData", 'x', "xxxx", 0, 0 },
	{ 0x6DC7758A, Wrap_sceAacGetMaxOutputSample,     "sceAacGetMaxOutputSample",     'x', "x",    0, 0 },
	{ 0x506BF66C, Wrap_sceAacGetSumDecodedSample,    "sceAacGetSumDecodedSample",    'x', "x",    0, 0 },
	{ 0xD2DA2BBA, Wrap_sceAacResetPlayPosition,      "sceAacResetPlayPosition",      'x', "x",    0, 0 },
	{ 0xE955E83A, NULL,                              "sceAacLowLevelInit",           '?', "",     0, 0 },
	{ 0xFA01FCB6, NULL,                              "sceAacLowLevelDecode",         '?', "",     0, 0 }
};

void Register_sceAac(void)
{
	RegisterHLEModule("sceAac", ARRAY_SIZE(sceAac), sceAac);
}
