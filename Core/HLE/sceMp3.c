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

/* Games known to support custom music and almost certainly use sceMp3, unless they use sceAudiocodec:
 *
 * * ATV Offroad Fury: Blazin' Trails
 * * Beats (/PSP/MUSIC)
 * * Crazy Taxi : Fare Wars  (/MUSIC)
 * * Dead or Alive Paradise
 * * Gran Turismo - You must first clear all driving challenges up to C to unlock this feature, then it will be available through the options menu.
 * * Grand Theft Auto : Liberty City Stories
 * * Grand Theft Auto : Vice City Stories
 * * Heroes' VS (#5866 ?)
 * * MLB 08 : The Show
 * * MotorStorm : Artic Edge
 * * NBA Live 09
 * * Need for Speed Carbon
 * * Need for Speed Pro Street
 * * Pro Evolution Soccer 2014
 * * SD Gundam G Generation Overworld
 * * TOCA Race Driver 2
 * * Untold Legends II
 * * Wipeout Pulse (/MUSIC/WIPEOUT)
 *
 * Games known to use LowLevelDecode:
 *
 * * Gundam G (custom BGM)
 * * Heroes' VS (custom BGM)
 *
 * Games that use sceMp3 internally
 *
 * * Kirameki School Life SP
 * * Breakquest (mini)
 * * Orbit (mini)
 * * SWAT Target Liberty ULES00927
 * * Geometry Wars (homebrew)
 * * Hanayaka Nari Wa ga Ichizoku
 * * Velocity (mini)
 * * N+ (mini) (#9379)
 * * Mighty Flip Champs DX (mini)
 * * EDGE (mini)
 * * Stellar Attack (mini)
 * * Hungry Giraffe (mini)
 * * OMG - Z (mini)
 * ...probably lots more minis...
 *
 * BUGS
 *
 * Custom music just repeats a small section:
 * * Crazy Taxi */

#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/sceMp3.h"
#include "Core/HW/AudioStream.h"

#define AU_BUF_MIN_SIZE  8192
#define PCM_BUF_MIN_SIZE 9216
#define MP3_MAX_HANDLES  2

#define DECODE_US 2400
#define PARSE_US  500

/* The handles are their ids. */
static audio_stream_t *streams;
static bool resource_inited;

void __Mp3Init(void)
{
	resource_inited = false;
}

void __Mp3Shutdown(void)
{
	audio_stream_clear(&streams);
}

/* From before sceMp3 and sceAac were the same. */
static void load_old_streams(PointerWrap *p)
{
	int count = state_count(p, 0, sizeof(u32));

	audio_stream_clear(&streams);
	for (; count > 0 && !state_failed(p); count--)
	{
		int start = 0, end = 0;
		audio_stream_t *s;
		u32 id = 0;

		STATE_DO(p, id);
		s = audio_stream_add(&streams, id, PSP_CODEC_MP3);
		if (!s)
		{
			state_fail(p);
			return;
		}
		if (!state_section(p, "Mp3Context", 1, 1))
			continue;
		STATE_DO(p, start);
		STATE_DO(p, end);
		STATE_DO(p, s->buf);
		STATE_DO(p, s->buf_size);
		STATE_DO(p, s->pcm);
		STATE_DO(p, s->pcm_size);
		STATE_DO(p, s->read_pos);
		/* Places in the buffer, and the decoded bytes */
		state_skip(p, 4 * sizeof(int));
		STATE_DO(p, s->loops);
		STATE_DO(p, s->max_samples);
		STATE_DO(p, s->decoded_samples);
		STATE_DO(p, s->channels);
		STATE_DO(p, s->bit_rate);
		STATE_DO(p, s->sample_rate);
		STATE_DO(p, s->version);
		s->start = start;
		s->end   = end;
		s->freq  = s->sample_rate;
		state_section_end(p, "Mp3Context");
	}
}

void __Mp3DoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceMp3", 0, 3);

	if (!ver)
	{
		if (state_loading(p))
		{
			__Mp3Shutdown();
			resource_inited = false;
		}
		return;
	}
	if (ver >= 2)
		audio_stream_list_state(p, &streams);
	else
		load_old_streams(p);
	if (ver >= 3)
		STATE_DO(p, resource_inited);
	else
		/* Previous behavior acted as if it was already inited. */
		resource_inited = true;
	state_section_end(p, "sceMp3");
}

/* The stream of a handle, for the different kinds of calls. NULL if there is none that would do: then
 * the call has ended with result. */

static audio_stream_t *get_stream(u32 mp3, u32 error, u32 *result)
{
	audio_stream_t *s = audio_stream_find(streams, mp3);

	if (!s && mp3 >= MP3_MAX_HANDLES)
		*result = hleLogError(LOG_ME, SCE_MP3_ERROR_INVALID_HANDLE, "invalid handle");
	else if (!s)
		*result = hleLogError(LOG_ME, error, "unreserved handle");
	return s;
}

/* One with buffers. */
static audio_stream_t *get_reserved(u32 mp3, u32 *result)
{
	audio_stream_t *s = get_stream(mp3, SCE_MP3_ERROR_UNRESERVED_HANDLE, result);

	if (!s || s->buf != 0)
		return s;
	*result = hleLogError(LOG_ME, SCE_MP3_ERROR_UNRESERVED_HANDLE, "incorrect handle type");
	return NULL;
}

/* One that sceMp3Init took. */
static audio_stream_t *get_inited(u32 mp3, u32 *result)
{
	audio_stream_t *s = get_stream(mp3, SCE_MP3_ERROR_NOT_YET_INIT_HANDLE, result);

	if (!s || (s->version >= 0 && s->buf != 0))
		return s;
	*result = hleLogError(LOG_ME, SCE_MP3_ERROR_NOT_YET_INIT_HANDLE, "not yet init");
	return NULL;
}

/* The same for asking what it is: for a low level one that is 0, with a warning. */
static audio_stream_t *get_known(u32 mp3, u32 error, const char *warning, u32 *result)
{
	audio_stream_t *s = get_stream(mp3, error, result);

	if (!s || (s->version >= 0 && s->buf != 0))
		return s;
	if (s->version < 0)
		*result = hleLogError(LOG_ME, error, "not yet init");
	else
		*result = hleLogWarning(LOG_ME, 0, warning);
	return NULL;
}

static int sceMp3Decode(u32 mp3, u32 outPcmPtr)
{
	u32 result        = 0;
	audio_stream_t *s = get_inited(mp3, &result);

	if (!s)
		return result;
	result = hleLogDebug(LOG_ME, audio_stream_decode(s, outPcmPtr));
	return result ? hleDelayResult(result, "mp3 decode", DECODE_US) : 0;
}

static int sceMp3ResetPlayPosition(u32 mp3)
{
	u32 result        = 0;
	audio_stream_t *s = get_inited(mp3, &result);

	if (!s)
		return result;
	audio_stream_rewind(s);
	return hleLogDebug(LOG_ME, 0);
}

static int sceMp3CheckStreamDataNeeded(u32 mp3)
{
	u32 result              = 0;
	const audio_stream_t *s = get_reserved(mp3, &result);

	return s ? hleLogDebug(LOG_ME, audio_stream_needed(s) > 0) : result;
}

static u32 sceMp3ReserveMp3Handle(u32 mp3Addr)
{
	audio_stream_t *s;
	u64 start = 0, end = 0;
	u32 buf = 0, buf_size = 0, pcm = 0, pcm_size = 0;
	u32 handle = 0;
	int count  = 0;

	if (!resource_inited)
		return hleLogError(LOG_ME, SCE_MP3_ERROR_NO_RESOURCE_AVAIL, "sceMp3InitResource must be called first");
	/* Take the lowest free handle. Using the count instead would hand back a handle that's
	 * already in use if a lower one was released first - releasing 0 while 1 is still open made
	 * the next reserve return 1 again, leaking that context and playing over the game's stream. */
	for (s = streams; s; s = s->next, count++)
		if (s->id == handle)
			handle++;
	if (count >= MP3_MAX_HANDLES)
		return hleLogError(LOG_ME, SCE_MP3_ERROR_NO_RESOURCE_AVAIL, "no free handles");
	/* The PSP would crash, but might as well return a proper error. */
	if (mp3Addr != 0 && !IsValidRange(mp3Addr, 32))
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_INVALID_POINTER, "bad mp3 pointer");

	if (mp3Addr)
	{
		start    = ReadUnchecked_U64(mp3Addr);
		end      = ReadUnchecked_U64(mp3Addr + 8);
		buf      = ReadUnchecked_U32(mp3Addr + 16);
		buf_size = ReadUnchecked_U32(mp3Addr + 20);
		pcm      = ReadUnchecked_U32(mp3Addr + 24);
		pcm_size = ReadUnchecked_U32(mp3Addr + 28);
		if (start >= end)
			return hleLogError(LOG_ME, SCE_MP3_ERROR_BAD_SIZE, "start must be before end");
		if (!buf || !pcm)
			return hleLogError(LOG_ME, SCE_MP3_ERROR_BAD_ADDR, "invalid buffer addresses");
		if ((int)buf_size < AU_BUF_MIN_SIZE || (int)pcm_size < PCM_BUF_MIN_SIZE)
			return hleLogError(LOG_ME, SCE_MP3_ERROR_BAD_SIZE, "buffers too small");
	}

	s = audio_stream_add(&streams, handle, PSP_CODEC_MP3);
	if (!s)
		return hleLogError(LOG_ME, SCE_MP3_ERROR_NO_RESOURCE_AVAIL, "out of memory");
	s->start    = start;
	s->end      = end;
	s->buf      = buf;
	s->buf_size = buf_size;
	s->pcm      = pcm;
	s->pcm_size = pcm_size;
	s->read_pos = (int)start;
	return hleLogDebug(LOG_ME, handle, "startPos %08x endPos %08x mp3buf %08x mp3bufSize %08x PCMbuf %08x PCMbufSize %08x", (u32)start, (u32)end, buf, buf_size, pcm, pcm_size);
}

static int sceMp3InitResource(void)
{
	/* TODO: Could validate the utility modules have been loaded? */
	if (resource_inited)
		return hleLogDebug(LOG_ME, 0);
	resource_inited = true;
	return hleDelayResult(hleLogDebug(LOG_ME, 0), "mp3 resource init", 200);
}

static int sceMp3TermResource(void)
{
	if (!resource_inited)
		return hleLogDebug(LOG_ME, 0);
	/* Free any handles that are still open. */
	audio_stream_clear(&streams);
	resource_inited = false;
	return hleDelayResult(hleLogDebug(LOG_ME, 0), "mp3 resource term", 100);
}

/* What the bits of a frame's header stand for. The version bits are 0 = MPEG2.5, 2 = MPEG2, 3 = MPEG1,
 * and the layer bits 1 = III, 2 = II, 3 = I. All of these are -1 for what isn't valid. */

static int header_sample_rate(int bits, int version)
{
	static const s16 rates[3] = { 22050, 24000, 16000 };

	if (version == 1 || bits == 3)
		return -1;
	return version == 3 ? rates[bits] * 2 : (version == 2 ? rates[bits] : rates[bits] / 2);
}

static int header_bitrate(int bits, int version, int layer)
{
	static const s16 mpeg1[3][16] = {
		{ 0, 32, 40, 48,  56,  64,  80,  96, 112, 128, 160, 192, 224, 256, 320, -1 },
		{ 0, 32, 48, 56,  64,  80,  96, 112, 128, 160, 192, 224, 256, 320, 384, -1 },
		{ 0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448, -1 }
	};
	static const s16 mpeg2[3][16] = {
		{ 0,  8, 16, 24,  32,  40,  48,  56,  64,  80,  96, 112, 128, 144, 160, -1 },
		{ 0,  8, 16, 24,  32,  40,  48,  56,  64,  80,  96, 112, 128, 144, 160, -1 },
		{ 0, 32, 48, 56,  64,  80,  96, 112, 128, 144, 160, 176, 192, 224, 256, -1 }
	};

	if (version == 1 || layer == 0)
		return -1;
	return version == 3 ? mpeg1[layer - 1][bits] : mpeg2[layer - 1][bits];
}

static int header_samples(int version, int layer)
{
	if (version == 1 || layer == 0)
		return -1;
	if (layer == 3)
		return 384;
	return layer == 2 || version == 3 ? 1152 : 576;
}

/* The first header in the stream's buffer. False if there is none.
 * It can be offset by at most 1439 bytes. If we have an ID3 tag, we'll get past it based on frame sync. */
static bool find_header(const audio_stream_t *s, u32 *header)
{
	const u32 address = s->buf + audio_stream_workarea(s);
	const u8 *data;
	int i;

	if (!IsValidRange(address, 1440 + 3))
		return false;
	data = GetPointerUnchecked(address);
	for (i = 0; i < 1440; i++)
	{
		if (data[i] != 0xFF || (data[i + 1] & 0xC0) != 0xC0)
			continue;
		*header = (u32)data[i] << 24 | data[i + 1] << 16 | data[i + 2] << 8 | data[i + 3];
		return true;
	}
	return false;
}

static int init_result(int result)
{
	return hleDelayResult(result, "mp3 init", PARSE_US);
}

static int sceMp3Init(u32 mp3)
{
	const int sdkver  = sceKernelGetCompiledSdkVersion();
	u32 result        = 0;
	audio_stream_t *s = get_reserved(mp3, &result);
	u32 header        = 0;
	int layer, version, bitrate, rate, channels;
	u32 bytes_per_second;

	if (!s)
		return result;
	if (!find_header(s, &header))
		return init_result(hleLogWarning(LOG_ME, SCE_AVCODEC_ERROR_INVALID_DATA, "no header found"));

	layer    = (header >> 17) & 0x3;
	version  = (header >> 19) & 0x3;
	bitrate  = header_bitrate((header >> 12) & 0xF, version, layer);
	rate     = header_sample_rate((header >> 10) & 0x3, version);
	channels = ((header >> 6) & 0x3) == 3 ? 1 : 2;
	DEBUG_LOG(LOG_ME, "sceMp3Init(): channels=%i, samplerate=%iHz, bitrate=%ikbps, layerBits=%d ,versionBits=%d,HEADER: %08x", channels, rate, bitrate, layer, version, header);

	/* TODO: Should return ERROR_AVCODEC_INVALID_DATA. */
	if (layer != 1)
		WARN_LOG(LOG_ME, "sceMp3Init: invalid data: not layer 3");
	if (bitrate == 0 || bitrate == -1)
		return init_result(hleLogError(LOG_ME, SCE_AVCODEC_ERROR_INVALID_DATA, "invalid bitrate v%d l%d rate %04x", version, layer, (header >> 12) & 0xF));
	if (rate == -1)
		return init_result(hleLogError(LOG_ME, SCE_AVCODEC_ERROR_INVALID_DATA, "invalid sample rate v%d l%d rate %02x", version, layer, (header >> 10) & 0x3));

	/* Before we allow init, newer SDK versions next require at least 156 bytes.
	 * That happens to be the size of the first frame header for VBR. */
	if (sdkver >= 0x06000000 && s->read_pos < 156)
		return init_result(hleLogError(LOG_ME, SCE_KERNEL_ERROR_INVALID_VALUE, "insufficient mp3 data for init"));

	s->sample_rate = rate;
	s->channels    = channels;
	s->bit_rate    = bitrate;
	s->max_samples = header_samples(version, layer);
	s->freq        = rate;

	/* TODO: Should return 0x80671301 (unsupported version?) */
	if (version != 3)
		WARN_LOG(LOG_ME, "sceMp3Init: invalid data: not MPEG v1");
	/* DELIBERATELY MORE LENIENT THAN A PSP.
	 *
	 * libmp3.prx only accepts a rate other than 44.1kHz from a game built with SDK 3.09.05 or
	 * later - it compares the compiled SDK version against 0x030904FF - and audio/mp3/init carries
	 * the hardware's answers for the rest: 48kHz and 32kHz both come back as 0x80671302.
	 *
	 * We only give that answer to something that declares no SDK version at all, which in practice
	 * means the test. Anything that declares one gets its rate accepted whatever it is. That is
	 * what PPSSPP has always done here, by accident - the threshold was written as decimal 3090500
	 * rather than 0x03090500, so every real version cleared it - but it is worth keeping on
	 * purpose. Beats and games like it build levels out of MP3s the user supplies, and refusing an
	 * ordinary 48kHz file looks like a bug to whoever supplied it.
	 *
	 * Note this only applies here. Under DisableHLE for sceMp3 the check is inside libmp3.prx and
	 * it does refuse the file, because the only thing we hand it is the sample rate index - which
	 * it also uses to look up the rate it plays at, so claiming 44.1kHz to get past the check would
	 * play the stream at the wrong speed. To be strict again, compare against 0x030904FF. */
	if (rate != 44100 && sdkver == 0)
		return init_result(hleLogError(LOG_ME, SCE_MP3_ERROR_BAD_SAMPLE_RATE, "invalid data: not 44.1kHz"));

	/* Based on bitrate, we can calculate the frame size in bytes.
	 * Note: this doesn't correctly handle padding or slot size, but the PSP doesn't either.
	 * The frame count ignores the upper bits of the positions, although they are used in cases. */
	bytes_per_second = (s->max_samples / 8) * s->bit_rate * 1000;
	s->frames        = (int)((((s->end & 0xFFFFFFFF) - (s->start & 0xFFFFFFFF)) * s->sample_rate) / bytes_per_second);
	s->version       = version;
	return init_result(hleLogDebug(LOG_ME, 0));
}

static int sceMp3GetLoopNum(u32 mp3)
{
	u32 result              = 0;
	const audio_stream_t *s = get_reserved(mp3, &result);

	return s ? hleLogDebug(LOG_ME, s->loops) : result;
}

static int sceMp3GetSumDecodedSample(u32 mp3)
{
	u32 result              = 0;
	const audio_stream_t *s = get_reserved(mp3, &result);

	return s ? hleLogDebug(LOG_ME, s->decoded_samples) : result;
}

static int sceMp3SetLoopNum(u32 mp3, int loop)
{
	u32 result        = 0;
	audio_stream_t *s = get_reserved(mp3, &result);

	if (!s)
		return result;
	s->loops = loop < 0 ? -1 : loop;
	return hleLogDebug(LOG_ME, 0);
}

static int sceMp3GetMaxOutputSample(u32 mp3)
{
	u32 result              = 0;
	const audio_stream_t *s = get_known(mp3, SCE_MP3_ERROR_NOT_YET_INIT_HANDLE, "no channel available for low level", &result);

	return s ? hleLogDebug(LOG_ME, s->max_samples) : result;
}

static int sceMp3GetMp3ChannelNum(u32 mp3)
{
	u32 result              = 0;
	const audio_stream_t *s = get_known(mp3, SCE_MP3_ERROR_NOT_YET_INIT_HANDLE, "no channel available for low level", &result);

	return s ? hleLogDebug(LOG_ME, s->channels) : result;
}

static int sceMp3GetBitRate(u32 mp3)
{
	u32 result              = 0;
	const audio_stream_t *s = get_known(mp3, SCE_MP3_ERROR_NOT_YET_INIT_HANDLE, "no bitrate available for low level", &result);

	return s ? hleLogDebug(LOG_ME, s->bit_rate) : result;
}

static int sceMp3GetSamplingRate(u32 mp3)
{
	u32 result              = 0;
	const audio_stream_t *s = get_known(mp3, SCE_MP3_ERROR_NOT_YET_INIT_HANDLE, "no sample rate available for low level", &result);

	return s ? hleLogDebug(LOG_ME, s->sample_rate) : result;
}

static int sceMp3GetInfoToAddStreamData(u32 mp3, u32 dstPtr, u32 towritePtr, u32 srcposPtr)
{
	u32 result        = 0;
	audio_stream_t *s = get_reserved(mp3, &result);

	if (!s)
		return result;
	audio_stream_get_info(s, dstPtr, towritePtr, srcposPtr);
	return hleLogDebug(LOG_ME, 0);
}

static int sceMp3NotifyAddStreamData(u32 mp3, int size)
{
	u32 result        = 0;
	audio_stream_t *s = get_reserved(mp3, &result);

	if (!s)
		return result;
	audio_stream_added(s, size);
	return hleLogDebug(LOG_ME, 0);
}

static int sceMp3ReleaseMp3Handle(u32 mp3)
{
	if (audio_stream_remove(&streams, mp3))
		return hleLogDebug(LOG_ME, 0);
	if (mp3 >= MP3_MAX_HANDLES)
		return hleLogError(LOG_ME, SCE_MP3_ERROR_INVALID_HANDLE, "invalid handle");
	/* Intentionally a zero result. */
	return hleLogDebug(LOG_ME, 0, "double free ignored");
}

static u32 sceMp3EndEntry(void)
{
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 sceMp3StartEntry(void)
{
	return hleLogError(LOG_ME, 0, "UNIMPL");
}

static u32 sceMp3GetFrameNum(u32 mp3)
{
	u32 result              = 0;
	const audio_stream_t *s = get_inited(mp3, &result);

	return s ? hleLogDebug(LOG_ME, s->frames) : result;
}

static u32 sceMp3GetMPEGVersion(u32 mp3)
{
	/* Seems to be the wrong error code. */
	u32 result              = 0;
	const audio_stream_t *s = get_known(mp3, SCE_MP3_ERROR_UNRESERVED_HANDLE, "no MPEG version available for low level", &result);

	/* Tests have not revealed how to expose more than "3" here as a result. */
	return s ? hleLogDebug(LOG_ME, s->version) : result;
}

static u32 sceMp3ResetPlayPositionByFrame(u32 mp3, u32 frame)
{
	u32 result        = 0;
	audio_stream_t *s = get_inited(mp3, &result);

	if (!s)
		return result;
	if (frame >= (u32)s->frames)
		return hleLogError(LOG_ME, SCE_MP3_ERROR_BAD_RESET_FRAME, "bad frame position");
	audio_stream_seek(s, frame);
	return hleLogDebug(LOG_ME, 0);
}

static u32 sceMp3LowLevelInit(u32 mp3, u32 unk)
{
	/* In place of one that is already there. */
	audio_stream_t *s = audio_stream_add(&streams, mp3, PSP_CODEC_MP3);

	(void)unk;
	if (!s)
		return hleLogError(LOG_ME, SCE_MP3_ERROR_NO_RESOURCE_AVAIL, "out of memory");
	/* Indicate that we've run low level init by setting version to 1. */
	s->version = 1;
	return hleDelayResult(hleLogInfo(LOG_ME, 0), "mp3 low level", 600);
}

/* Used by SD Gundam Overworld for custom BGM, and Heroes VS.
 *   sourceAddr: input mp3 stream buffer
 *   sourceBytesConsumedAddr: consumed bytes decoded in source
 *   samplesAddr: output pcm buffer
 *   sampleBytesAddr: output pcm size */
static u32 sceMp3LowLevelDecode(u32 mp3, u32 sourceAddr, u32 sourceBytesConsumedAddr, u32 samplesAddr, u32 sampleBytesAddr)
{
	audio_stream_t *s = audio_stream_find(streams, mp3);
	int samples       = 0;
	int used          = 0;

	if (!s)
		return hleLogError(LOG_ME, SCE_MP3_ERROR_INVALID_HANDLE, "invalid handle");
	if (!IsValidAddress(sourceAddr) || !IsValidAddress(sourceBytesConsumedAddr) ||
		!IsValidAddress(samplesAddr) || !IsValidAddress(sampleBytesAddr))
		return hleLogError(LOG_ME, -1, "invalid address in args");

	if (!audio_decoder_decode(&s->decoder, GetPointerUnchecked(sourceAddr), ClampValidSizeAt(sourceAddr, 4096), &used, 2, (s16 *)GetPointerWriteUnchecked(samplesAddr), &samples))
		WARN_LOG(LOG_ME, "sceMp3LowLevelDecode: Decode failed");
	WriteOrException_U32(used, sourceBytesConsumedAddr);
	WriteOrException_U32(samples * 2 * sizeof(s16), sampleBytesAddr);
	return hleLogDebug(LOG_ME, 0);
}

HLE_WRAP1(HLE_RET, sceMp3ReserveMp3Handle, N)
HLE_WRAP2(HLE_RET, sceMp3NotifyAddStreamData, N, N)
HLE_WRAP1(HLE_RET, sceMp3ResetPlayPosition, N)
HLE_WRAP1(HLE_RET, sceMp3GetSumDecodedSample, N)
HLE_WRAP0(HLE_RET, sceMp3InitResource)
HLE_WRAP0(HLE_RET, sceMp3TermResource)
HLE_WRAP2(HLE_RET, sceMp3SetLoopNum, N, N)
HLE_WRAP1(HLE_RET, sceMp3Init, N)
HLE_WRAP0(HLE_RET, sceMp3EndEntry)
HLE_WRAP1(HLE_RET, sceMp3GetMp3ChannelNum, N)
HLE_WRAP1(HLE_RET, sceMp3GetBitRate, N)
HLE_WRAP1(HLE_RET, sceMp3GetMaxOutputSample, N)
HLE_WRAP0(HLE_RET, sceMp3StartEntry)
HLE_WRAP1(HLE_RET, sceMp3GetSamplingRate, N)
HLE_WRAP4(HLE_RET, sceMp3GetInfoToAddStreamData, N, N, N, N)
HLE_WRAP2(HLE_RET, sceMp3Decode, N, N)
HLE_WRAP1(HLE_RET, sceMp3CheckStreamDataNeeded, N)
HLE_WRAP1(HLE_RET, sceMp3GetLoopNum, N)
HLE_WRAP1(HLE_RET, sceMp3ReleaseMp3Handle, N)
HLE_WRAP1(HLE_RET, sceMp3GetMPEGVersion, N)
HLE_WRAP1(HLE_RET, sceMp3GetFrameNum, N)
HLE_WRAP2(HLE_RET, sceMp3ResetPlayPositionByFrame, N, N)
HLE_WRAP2(HLE_RET, sceMp3LowLevelInit, N, N)
HLE_WRAP5(HLE_RET, sceMp3LowLevelDecode, N, N, N, N, N)

static const HLEFunction sceMp3[] = {
	{ 0x07EC321A, Wrap_sceMp3ReserveMp3Handle,         "sceMp3ReserveMp3Handle",         'x', "x",     0, 0 },
	{ 0x0DB149F4, Wrap_sceMp3NotifyAddStreamData,      "sceMp3NotifyAddStreamData",      'i', "xi",    0, 0 },
	{ 0x2A368661, Wrap_sceMp3ResetPlayPosition,        "sceMp3ResetPlayPosition",        'i', "x",     0, 0 },
	{ 0x354D27EA, Wrap_sceMp3GetSumDecodedSample,      "sceMp3GetSumDecodedSample",      'i', "x",     0, 0 },
	{ 0x35750070, Wrap_sceMp3InitResource,             "sceMp3InitResource",             'i', "",      0, 0 },
	{ 0x3C2FA058, Wrap_sceMp3TermResource,             "sceMp3TermResource",             'i', "",      0, 0 },
	{ 0x3CEF484F, Wrap_sceMp3SetLoopNum,               "sceMp3SetLoopNum",               'i', "xi",    0, 0 },
	{ 0x44E07129, Wrap_sceMp3Init,                     "sceMp3Init",                     'i', "x",     0, 0 },
	{ 0x732B042A, Wrap_sceMp3EndEntry,                 "sceMp3EndEntry",                 'x', "",      0, 0 },
	{ 0x7F696782, Wrap_sceMp3GetMp3ChannelNum,         "sceMp3GetMp3ChannelNum",         'i', "x",     0, 0 },
	{ 0x87677E40, Wrap_sceMp3GetBitRate,               "sceMp3GetBitRate",               'i', "x",     0, 0 },
	{ 0x87C263D1, Wrap_sceMp3GetMaxOutputSample,       "sceMp3GetMaxOutputSample",       'i', "x",     0, 0 },
	{ 0x8AB81558, Wrap_sceMp3StartEntry,               "sceMp3StartEntry",               'x', "",      0, 0 },
	{ 0x8F450998, Wrap_sceMp3GetSamplingRate,          "sceMp3GetSamplingRate",          'i', "x",     0, 0 },
	{ 0xA703FE0F, Wrap_sceMp3GetInfoToAddStreamData,   "sceMp3GetInfoToAddStreamData",   'i', "xppp",  0, 0 },
	{ 0xD021C0FB, Wrap_sceMp3Decode,                   "sceMp3Decode",                   'i', "xp",    0, 0 },
	{ 0xD0A56296, Wrap_sceMp3CheckStreamDataNeeded,    "sceMp3CheckStreamDataNeeded",    'i', "x",     0, 0 },
	{ 0xD8F54A51, Wrap_sceMp3GetLoopNum,               "sceMp3GetLoopNum",               'i', "x",     0, 0 },
	{ 0xF5478233, Wrap_sceMp3ReleaseMp3Handle,         "sceMp3ReleaseMp3Handle",         'i', "x",     0, 0 },
	{ 0xAE6D2027, Wrap_sceMp3GetMPEGVersion,           "sceMp3GetMPEGVersion",           'x', "x",     0, 0 },
	{ 0x3548AEC8, Wrap_sceMp3GetFrameNum,              "sceMp3GetFrameNum",              'i', "x",     0, 0 },
	{ 0x0840E808, Wrap_sceMp3ResetPlayPositionByFrame, "sceMp3ResetPlayPositionByFrame", 'i', "xi",    0, 0 },
	{ 0x1B839B83, Wrap_sceMp3LowLevelInit,             "sceMp3LowLevelInit",             'x', "xx",    0, 0 },
	{ 0xE3EE2C81, Wrap_sceMp3LowLevelDecode,           "sceMp3LowLevelDecode",           'x', "xxxxx", 0, 0 }
};

void Register_sceMp3(void)
{
	RegisterHLEModule("sceMp3", ARRAY_SIZE(sceMp3), sceMp3);
}
