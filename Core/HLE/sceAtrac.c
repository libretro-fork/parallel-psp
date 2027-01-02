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

#include <stdlib.h>
#include <string.h>

#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/AtracBase.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/MediaEngineC.h"
#include "Core/HLE/sceAtrac.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/scePower.h"
#include "Core/HLE/sceSas.h"

/* Notes about sceAtrac buffer management
 *
 * sceAtrac decodes from a buffer the game fills, where this buffer has a status, one of:
 *
 *   * Not yet initialized (state NO_DATA = 1)
 *   * The entire size of the audio data, and filled with audio data (state ALL_DATA_LOADED = 2)
 *   * The entire size, but only partially filled so far (state HALFWAY_BUFFER = 3)
 *   * Smaller than the audio, sliding without any loop (state STREAMED_WITHOUT_LOOP = 4)
 *   * Smaller than the audio, sliding with a loop at the end (state STREAMED_WITH_LOOP_AT_END = 5)
 *   * Smaller with a second buffer to help with a loop in the middle (state STREAMED_WITH_SECOND_BUF = 6)
 *   * Not managed, decoding using "low level" manual looping etc. (LOW_LEVEL = 8)
 *   * Not managed, reserved externally - possibly by sceSas - through low level (RESERVED = 16)
 *
 * When streaming (modes 3-6), a game will call sceAtracGetStreamDataInfo to figure out what data
 * to read and where to place it, and after doing that it'll call sceAtracAddStreamData with the amount
 * of data it actually read. This will move the various pointers forward.
 * Similarly, for a game to seek, it'll call sceAtracGetBufferInfoForResetting with a sample offset,
 * and read that data into the buffer.
 *
 * State 6 indicates a second buffer is needed.  This buffer is used to manage looping correctly.
 * To determine how to fill it, the game will call sceAtracGetSecondBufferInfo, then after filling
 * the buffer it will call sceAtracSetSecondBuffer.
 *
 * The second buffer will just contain the data for the end of loop. The "first" buffer may manage
 * only the looped portion, or some of the part after the loop (depending on second buf size.)
 *
 * TODO: What games use this?
 *
 * Most files will be in RIFF format.  It's also possible to load in an OMA/AA3 format file, but
 * ultimately this works the same, just the loading process is a little different.
 *
 * Low level decoding doesn't use the buffer, and decodes only a single packet at a time.
 *
 * Lastly, sceSas has some integration with sceAtrac, which allows setting an Atrac id as
 * a voice for an SAS core.  In this mode, the game will directly modify some of the context,
 * but will largely only interact using sceSas.
 *
 * Note that this buffer is THE view of the audio stream.  On a PSP, the firmware does not manage
 * any cache or separate version of the buffer - at most it manages decode state from earlier in
 * the buffer. Also, our AtracCtx2.c works like this. */

/* TODO: We should add checks that the utility module is loaded. */

#define MAX_IDS 6

/* Of 16 bit samples in two channels */
#define FRAME_BYTES (ATRAC3PLUS_MAX_SAMPLES * 2 * 2)

static bool inited = true;
static atrac_t *atracs[MAX_IDS];
/* PSP_CODEC_* that the IDs are for, 0 for none. */
static u32 types[MAX_IDS];
static int lib_version;
static u32 lib_crc;
static int max_ids = MAX_IDS;
static u32 lib_bss;

/* On a PSP, the Media Engine does the decoding, and the samples land in the output buffer when
 * sceAtracDecodeData returns, a frame decode later. A game can still be playing out of that
 * memory in the meantime: Fired Up decodes into a buffer that overlaps the first 16 samples of the
 * one it has just handed to sceAudio, and relies on the mixer having read them first. So the
 * samples are written just before the thread wakes rather than when the call is made. */
typedef struct
{
	u32 id;
	u32 address;
	u32 size;
	u8 data[FRAME_BYTES];
} output_t;

/* In the order they were decoded. One per thread that waits for it. */
static output_t *outputs;
static int output_count;
static int output_capacity;
static u32 output_id;
static int output_event = -1;

/* Room for one more, which only counts when output_count does. NULL without memory. */
static output_t *next_output(void)
{
	if (output_count == output_capacity)
	{
		const int capacity = output_capacity ? output_capacity * 2 : 2;
		output_t *grown    = (output_t *)realloc(outputs, capacity * sizeof(*grown));

		if (!grown)
			return NULL;
		outputs         = grown;
		output_capacity = capacity;
	}
	return &outputs[output_count];
}

static void write_output(u64 userdata, int cycles_late)
{
	int i;

	(void)cycles_late;
	for (i = 0; i < output_count && outputs[i].id != (u32)userdata; i++)
		;
	if (i == output_count)
		return;
	if (IsValidRange(outputs[i].address, outputs[i].size))
		MemcpyToGuestUnchecked(outputs[i].address, outputs[i].data, outputs[i].size);
	output_count--;
	memmove(&outputs[i], &outputs[i + 1], (output_count - i) * sizeof(*outputs));
}

void atrac_open_decoder(atrac_t *a, int codec, int frame_bytes, int channels, bool joint_stereo)
{
	/* The layout comes from the frame size and the joint stereo flag, as on hardware. A mono
	 * decoder still fills both output channels when the track says stereo. */
	if (codec == PSP_CODEC_AT3 && !Atrac3DecoderChannels(frame_bytes, joint_stereo, &channels))
		WARN_LOG(LOG_ME, "Atrac3: %d-byte frames with joint stereo %d aren't in libatrac3plus's table, decoding as %d channels", frame_bytes, (int)joint_stereo, channels);
	audio_decoder_open(&a->decoder, codec == PSP_CODEC_AT3 ? PSP_CODEC_AT3 : PSP_CODEC_AT3PLUS, 44100, channels, frame_bytes, joint_stereo);
}

static bool release_atrac(int id)
{
	if (id < 0 || id >= MAX_IDS || !atracs[id])
		return false;
	if (atracs[id]->on_sas)
		__SasWaitForMix();
	atracs[id]->ops->free(atracs[id]);
	atracs[id] = NULL;
	return true;
}

static void release_all(void)
{
	int i;

	for (i = 0; i < MAX_IDS; i++)
		release_atrac(i);
}

void __AtracInit(void)
{
	release_all();
	lib_version  = 0;
	lib_crc      = 0;
	max_ids      = MAX_IDS;
	lib_bss      = 0;
	inited       = true;  /* TODO: This should probably only happen in __AtracNotifyLoadModule. */
	output_count = 0;
	output_event = coretiming_register("AtracOutput", write_output);

	/* Start with 2 of each in this order. */
	types[0] = PSP_CODEC_AT3PLUS;
	types[1] = PSP_CODEC_AT3PLUS;
	types[2] = PSP_CODEC_AT3;
	types[3] = PSP_CODEC_AT3;
	types[4] = 0;
	types[5] = 0;
}

void __AtracShutdown(void)
{
	release_all();
	free(outputs);
	outputs         = NULL;
	output_count    = 0;
	output_capacity = 0;
}

void __AtracNotifyLoadModule(int version, u32 crc, u32 bss, int bss_size)
{
	INFO_LOG(LOG_Atrac, "Atrac module loaded: atracLibVersion 0x%0x, atracLibcrc %x, bss: %x (%x bytes)", version, crc, bss, bss_size);
	lib_version = version;
	lib_crc     = crc;
	lib_bss     = bss;
	max_ids     = version <= 0x101 ? 4 : MAX_IDS;  /* Need to figure out where the cutoff is. */
	MemsetGuest(bss, 0, max_ids * sizeof(SceAtracContext));
}

void __AtracNotifyUnloadModule(void)
{
	INFO_LOG(LOG_Atrac, "Atrac module unloaded.");
	lib_version = 0;
	lib_crc     = 0;
	lib_bss     = 0;
	max_ids     = MAX_IDS;  /* TODO: We should make this zero here. */
}

static void state_outputs(PointerWrap *p)
{
	const int count = state_count(p, output_count, 3 * sizeof(u32));
	int i;

	if (state_loading(p))
		output_count = 0;
	for (i = 0; i < count; i++)
	{
		output_t *output = state_loading(p) ? next_output() : &outputs[i];
		int size;

		if (!output)
		{
			state_fail(p);
			return;
		}
		STATE_DO(p, output->id);
		STATE_DO(p, output->address);
		size = state_count(p, output->size, 1);
		if (state_failed(p) || size > FRAME_BYTES)
		{
			state_fail(p);
			return;
		}
		output->size = size;
		state_do(p, output->data, size);
		if (state_loading(p))
			output_count++;
	}
}

void __AtracDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceAtrac", 1, 5);
	int i;

	if (!ver)
		return;
	/* It may be decoding one. */
	__SasWaitForMix();
	STATE_DO(p, inited);
	if (ver >= 4)
	{
		STATE_DO(p, lib_bss);
		STATE_DO(p, max_ids);
		if (max_ids > MAX_IDS)
			max_ids = MAX_IDS;
	}
	else
	{
		lib_bss = 0;
		max_ids = MAX_IDS;
	}

	for (i = 0; i < MAX_IDS; i++)
	{
		bool valid  = atracs[i] != NULL;
		int version = valid ? atracs[i]->ops->version : 0;

		STATE_DO(p, valid);
		if (valid && ver >= 4)
			STATE_DO(p, version);
		if (state_loading(p))
		{
			release_atrac(i);
			/* Old versions only support old contexts. */
			if (valid)
				atracs[i] = version == 2 ? atrac2_new(0, 0) : atrac1_new(i, 0);
			if (valid && !atracs[i])
				state_fail(p);
		}
		if (!atracs[i])
			continue;
		atracs[i]->ops->state(p, atracs[i]);
		/* It may be without a context. */
		if (state_failed(p))
			release_atrac(i);
	}
	STATE_DO(p, types);
	if (ver >= 2)
	{
		STATE_DO(p, lib_version);
		STATE_DO(p, lib_crc);
	}
	else
	{
		lib_version = 0;
		lib_crc     = 0;
	}

	if (ver >= 5)
	{
		state_outputs(p);
		STATE_DO(p, output_id);
		STATE_DO(p, output_event);
	}
	else if (state_loading(p))
	{
		output_count = 0;
		/* The state doesn't have it, so the id it got at boot may belong to another event in there. */
		output_event = -1;
	}
	output_event = coretiming_restore(output_event, "AtracOutput", write_output);
	state_section_end(p, "sceAtrac");
}

/* The one with the ID, and what it is now. NULL if there is none. */
static atrac_t *get_atrac(int id, atrac_props_t *props)
{
	atrac_t *a = id >= 0 && id < MAX_IDS ? atracs[id] : NULL;

	if (a)
	{
		if (a->on_sas)
			__SasWaitForMix();
		a->ops->refresh(a);
		a->ops->props(a, props);
	}
	return a;
}

/* 0 if it is there with data, or an error. */
static u32 check_data(const atrac_t *a, const atrac_props_t *props)
{
	if (!a)
		return SCE_ERROR_ATRAC_BAD_ATRACID;
	return props->state == ATRAC_STATUS_NO_DATA ? SCE_ERROR_ATRAC_NO_DATA : 0;
}

/* The same, but it has to be one whose buffer is managed too. */
static u32 check_managed(const atrac_t *a, const atrac_props_t *props)
{
	const u32 err = check_data(a, props);

	if (err)
		return err;
	if (props->state == ATRAC_STATUS_LOW_LEVEL)
		return SCE_ERROR_ATRAC_IS_LOW_LEVEL;
	return props->state == ATRAC_STATUS_FOR_SCESAS ? SCE_ERROR_ATRAC_IS_FOR_SCESAS : 0;
}

/* An ID, or an error. */
static int alloc_atrac(u32 codec)
{
	int i;

	for (i = 0; i < max_ids; i++)
	{
		if (types[i] != codec || atracs[i])
			continue;
		if (lib_bss != 0 && IsValidRange(lib_bss + i * sizeof(SceAtracContext), sizeof(SceAtracContext)))
			atracs[i] = atrac2_new(lib_bss + i * sizeof(SceAtracContext), codec);
		else
			atracs[i] = atrac1_new(i, codec);
		return atracs[i] ? i : (int)SCE_KERNEL_ERROR_OUT_OF_MEMORY;
	}
	return SCE_ERROR_ATRAC_NO_ATRACID;
}

/* The Media Engine does the decoding while the caller waits. Setting data decodes the frames before
 * the first sample (thrown away), which on hardware makes it cost a decoder setup plus a frame
 * decode: ~900us for mono Atrac3, ~3.5ms for stereo Atrac3+ (pspautotests threads/scheduling/callcosts).
 * These return how long the caller waits. */

static int frame_us(const atrac_props_t *props)
{
	return AudioCodecDecodeUs(props->codec, props->channels, props->frame_bytes);
}

static int decode_delay(const atrac_props_t *props)
{
	return MEScheduleJob(PowerScaleFromDefaultClock(frame_us(props)));
}

static int set_data_delay(atrac_t *a)
{
	atrac_props_t props;

	a->ops->props(a, &props);
	return MEScheduleJob(PowerScaleFromDefaultClock(AudioCodecInitUs(props.codec, props.channels == 1) + a->skipped_frames * frame_us(&props)));
}

/* Setting data fails with API_FAIL when the first frame (decoded and thrown away during setup) doesn't
 * decode. Unlike the other errors, that comes after setting up the codec and trying the frame on
 * the ME, so the thread waits for both (audio/atrac/c0mono). */
static int set_data_error(int result, const atrac_track_t *track)
{
	int us;

	if (result != (int)SCE_ERROR_ATRAC_API_FAIL)
		return hleLogError(LOG_Atrac, result);
	us = AudioCodecInitUs(track->codec, track->channels == 1) + (track->codec == PSP_CODEC_AT3PLUS ? 214 : 169);
	return hleDelayResult(hleLogError(LOG_Atrac, result, "first frame didn't decode"), "atrac set data", MEScheduleJob(PowerScaleFromDefaultClock(us)));
}

/* Really, allocate an Atrac context of a specific codec type.
 * Useful to initialize a context for low level decode. */
static u32 sceAtracGetAtracID(int codecType)
{
	int id;

	if (codecType != PSP_CODEC_AT3 && codecType != PSP_CODEC_AT3PLUS)
		return hleLogError(LOG_Atrac, SCE_ERROR_ATRAC_INVALID_CODECTYPE, "invalid codecType");
	id = alloc_atrac(codecType);
	if (id < 0)
		return hleLogError(LOG_Atrac, id, "no free ID");
	return hleLogInfo(LOG_Atrac, id);
}

/* Notifies that more data is (OR will be very soon) available in the buffer.
 * This implies it has been added to whatever position sceAtracGetStreamDataInfo would indicate. */
static u32 sceAtracAddStreamData(int atracID, u32 bytesToAdd)
{
	atrac_props_t props;
	atrac_t *a    = get_atrac(atracID, &props);
	const u32 err = check_managed(a, &props);

	if (err)
		return hleLogError(LOG_Atrac, err);
	if (props.state == ATRAC_STATUS_ALL_DATA_LOADED)
	{
		/* Let's avoid spurious warnings.  Some games call this with 0 which is pretty harmless. */
		if (bytesToAdd == 0)
			return hleLogDebug(LOG_Atrac, SCE_ERROR_ATRAC_ALL_DATA_LOADED, "stream entirely loaded");
		return hleLogWarning(LOG_Atrac, SCE_ERROR_ATRAC_ALL_DATA_LOADED, "stream entirely loaded");
	}
	return hleLogDebugOrError(LOG_Atrac, a->ops->add_data(a, bytesToAdd));
}

static void put(u32 address, u32 value)
{
	if (IsValidAddress(address))
		WriteUnchecked_U32(value, address);
}

/* Note that outAddr being null is completely valid here, used to skip data. */
static u32 sceAtracDecodeData(int atracID, u32 outAddr, u32 numSamplesAddr, u32 finishFlagAddr, u32 remainAddr)
{
	atrac_props_t props;
	atrac_t *a       = get_atrac(atracID, &props);
	u32 result       = check_data(a, &props);
	output_t *output = NULL;
	int samples      = 0;
	int finish       = 0;
	int remains      = 0;
	int delay;

	if (result)
		return hleLogError(LOG_Atrac, result);
	if (outAddr & 1)
		return hleLogError(LOG_Atrac, SCE_ERROR_ATRAC_BAD_ALIGNMENT);
	/* Dunno what error code to return here, but we have to bail in this case to avoid crashing. */
	if (outAddr != 0 && !IsValidAddress(outAddr))
		return hleLogError(LOG_Atrac, SCE_ERROR_ATRAC_SIZE_TOO_SMALL);

	if (outAddr)
		output = next_output();
	result = a->ops->decode(a, output ? (s16 *)output->data : NULL, outAddr, &samples, &finish, &remains);
	put(numSamplesAddr, samples);
	put(finishFlagAddr, finish);
	/* On error, no remaining frame value is written. */
	if (result == 0)
		put(remainAddr, remains);
	DEBUG_LOG(LOG_Atrac, "%08x=sceAtracDecodeData(%i, %08x, %08x[%08x], %08x[%08x], %08x[%d])", result, atracID, outAddr,
		numSamplesAddr, samples, finishFlagAddr, finish, remainAddr, remains);
	if (result != 0 && result != SCE_ERROR_ATRAC_API_FAIL)
		return hleNoLog(result);

	/* Decoded or at least attempted to decode data, delay thread */
	a->ops->props(a, &props);
	delay = decode_delay(&props);
	if (output && samples > 0)
	{
		output->id      = ++output_id;
		output->address = outAddr;
		output->size    = ClampValidSizeAt(outAddr, a->out_channels * 2 * samples);
		output_count++;
		/* Just ahead of the thread waking up. */
		coretiming_schedule(US_TO_CYCLES(delay) - 1, output_event, output_id);
	}
	return hleDelayResult(hleNoLog(result), "atrac decode data", delay);
}

static u32 sceAtracReleaseResources(void)
{
	/* In the real implementation, this just calls sceAudioCodecReleaseEDRAM if any has been allocated. */
	return hleLogDebug(LOG_Atrac, 0);
}

/* Obtains information about what needs to be in the buffer to seek (or "reset")
 * Generally called by games right before calling sceAtracResetPlayPosition(). */
static u32 sceAtracGetBufferInfoForResetting(int atracID, int sample, u32 bufferInfoAddr)
{
	atrac_props_t props;
	AtracResetBufferInfo *info = GUEST_PTR(AtracResetBufferInfo, bufferInfoAddr);
	atrac_t *a                 = get_atrac(atracID, &props);
	const u32 err              = check_managed(a, &props);
	bool delay                 = false;
	u32 result;

	if (err)
		return hleLogError(LOG_Atrac, err);
	if (!info)
		return hleLogError(LOG_Atrac, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "invalid buffer, should crash");

	/* Note: If we error here, it's because of the frames that are skipped.
	 * We delay the result if we skip any, which indeed can happen. */
	result = a->ops->reset_info(a, info, sample, &delay);
	result = hleLogDebugOrError(LOG_Atrac, result);
	return delay ? hleDelayResult(result, "getreset_frameskip", 300) : result;
}

static u32 sceAtracGetBitrate(int atracID, u32 outBitrateAddr)
{
	atrac_props_t props;
	const u32 err = check_data(get_atrac(atracID, &props), &props);

	if (err)
		return hleLogError(LOG_Atrac, err);
	if (!IsValidAddress(outBitrateAddr))
		return hleLogError(LOG_Atrac, 0, "invalid address");
	WriteUnchecked_U32(atrac_bitrate(props.codec, props.frame_bytes), outBitrateAddr);
	return hleLogDebug(LOG_Atrac, 0);
}

static u32 sceAtracGetChannel(int atracID, u32 channelAddr)
{
	atrac_props_t props;
	const u32 err = check_data(get_atrac(atracID, &props), &props);

	if (err)
		return hleLogError(LOG_Atrac, err);
	if (!IsValidAddress(channelAddr))
		return hleLogError(LOG_Atrac, 0, "invalid address");
	WriteUnchecked_U32(props.channels, channelAddr);
	return hleLogDebug(LOG_Atrac, 0);
}

static u32 sceAtracGetLoopStatus(int atracID, u32 loopNumAddr, u32 statusAddr)
{
	atrac_props_t props;
	const u32 err = check_data(get_atrac(atracID, &props), &props);

	if (err)
		return hleLogError(LOG_Atrac, err);
	put(loopNumAddr, props.loops);
	if (!IsValidAddress(statusAddr))
		return hleLogError(LOG_Atrac, 0, "invalid address");
	WriteUnchecked_U32(props.loop_status, statusAddr);
	return hleLogDebug(LOG_Atrac, 0);
}

static u32 sceAtracGetInternalErrorInfo(int atracID, u32 errorAddr)
{
	atrac_props_t props;
	const u32 err = check_data(get_atrac(atracID, &props), &props);

	if (err)
		return hleLogError(LOG_Atrac, err);
	put(errorAddr, props.error);
	if (props.error)
		return hleLogWarning(LOG_Atrac, 0, "code: %08x", props.error);
	return hleLogDebug(LOG_Atrac, 0);
}

static u32 sceAtracGetMaxSample(int atracID, u32 maxSamplesAddr)
{
	atrac_props_t props;
	const u32 err = check_data(get_atrac(atracID, &props), &props);

	if (err)
		return hleLogError(LOG_Atrac, err);
	if (!IsValidAddress(maxSamplesAddr))
		return hleLogError(LOG_Atrac, 0, "invalid address");
	WriteUnchecked_U32(atrac_frame_samples(props.codec), maxSamplesAddr);
	return hleLogDebug(LOG_Atrac, 0);
}

static u32 sceAtracGetNextDecodePosition(int atracID, u32 outposAddr)
{
	atrac_props_t props;
	atrac_t *a   = get_atrac(atracID, &props);
	u32 result   = check_data(a, &props);
	int position = 0;

	if (result)
		return hleLogError(LOG_Atrac, result);
	if (!IsValidAddress(outposAddr))
		return hleLogError(LOG_Atrac, 0, "invalid address");
	/* The end is benign, and the only error there is. */
	result = a->ops->next_position(a, &position);
	if (result == 0)
		WriteUnchecked_U32(position, outposAddr);
	return hleLogDebug(LOG_Atrac, result);
}

static u32 sceAtracGetNextSample(int atracID, u32 outNAddr)
{
	atrac_props_t props;
	atrac_t *a    = get_atrac(atracID, &props);
	const u32 err = check_data(a, &props);
	u32 samples;

	if (err)
		return hleLogError(LOG_Atrac, err);
	samples = a->ops->next_samples(a);
	put(outNAddr, samples);
	return hleLogDebug(LOG_Atrac, 0, "%d samples left", samples);
}

/* Obtains the number of frames remaining in the buffer which can be decoded.
 * When no more data would be needed, this returns a negative number. */
static u32 sceAtracGetRemainFrame(int atracID, u32 remainAddr)
{
	atrac_props_t props;
	atrac_t *a    = get_atrac(atracID, &props);
	const u32 err = check_managed(a, &props);

	if (err)
		return hleLogError(LOG_Atrac, err);
	/* Would crash. */
	if (!IsValidAddress(remainAddr))
		return hleLogError(LOG_Atrac, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "invalid remainingFrames pointer");
	WriteUnchecked_U32(a->ops->remaining_frames(a), remainAddr);
	return hleLogDebug(LOG_Atrac, 0);
}

static u32 sceAtracGetSecondBufferInfo(int atracID, u32 fileOffsetAddr, u32 desiredSizeAddr)
{
	atrac_props_t props;
	atrac_t *a      = get_atrac(atracID, &props);
	u32 result      = check_managed(a, &props);
	u32 file_offset = 0;
	u32 size        = 0;

	if (result)
		return hleLogError(LOG_Atrac, result);
	/* Would crash. */
	if (!IsValidRange(fileOffsetAddr, 4) || !IsValidRange(desiredSizeAddr, 4))
		return hleLogError(LOG_Atrac, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "invalid addresses");
	result = a->ops->second_buffer_info(a, &file_offset, &size);
	WriteUnchecked_U32(file_offset, fileOffsetAddr);
	WriteUnchecked_U32(size, desiredSizeAddr);
	return hleLogDebug(LOG_Atrac, result);
}

static u32 sceAtracGetSoundSample(int atracID, u32 outEndSampleAddr, u32 outLoopStartSampleAddr, u32 outLoopEndSampleAddr)
{
	atrac_props_t props;
	atrac_t *a     = get_atrac(atracID, &props);
	u32 result     = check_managed(a, &props);
	int end        = -1;
	int loop_start = -1;
	int loop_end   = -1;

	if (result)
		return hleLogError(LOG_Atrac, result);
	result = a->ops->sound_sample(a, &end, &loop_start, &loop_end);
	put(outEndSampleAddr, end);
	put(outLoopStartSampleAddr, loop_start);
	put(outLoopEndSampleAddr, loop_end);
	return hleLogDebug(LOG_Atrac, result);
}

/* Games call this function to get some info for add more stream data,
 * such as where the data read from, where the data add to,
 * and how many bytes are allowed to add. */
static u32 sceAtracGetStreamDataInfo(int atracID, u32 writePtrAddr, u32 writableBytesAddr, u32 readOffsetAddr)
{
	atrac_props_t props;
	atrac_t *a    = get_atrac(atracID, &props);
	const u32 err = check_managed(a, &props);
	u32 address, writable, file_offset;

	if (err)
		return hleLogError(LOG_Atrac, err);
	a->ops->stream_info(a, &address, &writable, &file_offset);
	put(writePtrAddr, address);
	put(writableBytesAddr, writable);
	put(readOffsetAddr, file_offset);
	return hleLogDebug(LOG_Atrac, 0);
}

static u32 sceAtracReleaseAtracID(int atracID)
{
	if (release_atrac(atracID))
		return hleLogDebug(LOG_Atrac, 0);
	if (atracID >= 0)
		return hleLogError(LOG_Atrac, SCE_ERROR_ATRAC_BAD_ATRACID, "did not exist");
	return hleLogWarning(LOG_Atrac, SCE_ERROR_ATRAC_BAD_ATRACID, "did not exist");
}

/* This is called when a game wants to seek (or "reset") to a specific position in the audio data.
 * Normally, sceAtracGetBufferInfoForResetting() is called to determine how to buffer.
 * The game must add sufficient packets to the buffer in order to complete the seek. */
static u32 sceAtracResetPlayPosition(int atracID, int sample, int bytesWrittenFirstBuf, int bytesWrittenSecondBuf)
{
	atrac_props_t props;
	atrac_t *a    = get_atrac(atracID, &props);
	const u32 err = check_managed(a, &props);
	bool delay    = false;
	int result;

	if (err)
		return hleLogError(LOG_Atrac, err);
	result = a->ops->reset(a, sample, bytesWrittenFirstBuf, bytesWrittenSecondBuf, &delay);
	if (result >= 0)
		return hleDelayResult(hleLogDebug(LOG_Atrac, result), "reset play pos", 3000);
	result = hleLogError(LOG_Atrac, result);
	return delay ? (int)hleDelayResult(result, "reset play pos", 200) : result;
}

static u32 sceAtracSetSecondBuffer(int atracID, u32 secondBuffer, u32 secondBufferSize)
{
	atrac_props_t props;
	atrac_t *a    = get_atrac(atracID, &props);
	const u32 err = check_managed(a, &props);

	if (err)
		return hleLogError(LOG_Atrac, err);
	return hleLogDebugOrError(LOG_Atrac, a->ops->set_second_buffer(a, secondBuffer, secondBufferSize));
}

/* The calls that set data: they come with an ID or get one, and for stereo or mono output. */

static bool analyze(const atrac_source_t *source, atrac_track_t *track, int *result)
{
	const u8 *data = GetPointerOrNull(source->buffer);
	const char *error;
	int err;

	if (source->read_size > source->buffer_size)
	{
		*result = hleLogError(LOG_Atrac, SCE_ERROR_ATRAC_INCORRECT_READ_SIZE, "read size too large");
		return false;
	}
	/* We let zero-pointer through, so the small size check can kick in before it's accessed.
	 * This is needed in Tomb Raider Legend (#20145). */
	if (source->aa3)
		err = atrac_analyze_aa3(data, source->read_size, source->file_size, track, &error);
	else
		err = atrac_analyze_riff(data, source->read_size, MaxSizeAtAddress(source->buffer), track, &error);
	if (err)
		*result = hleLogError(LOG_Atrac, err, "%s", error);
	return err == 0;
}

/* Data for one that is there. */
static int set_data(int id, u32 buffer, u32 read_size, u32 buffer_size, int out_channels)
{
	atrac_props_t props;
	atrac_t *a = get_atrac(id, &props);
	atrac_source_t source;
	atrac_track_t track;
	int result = 0;

	/* It can be without any, so nothing else is checked here. */
	if (!a)
		return hleLogError(LOG_Atrac, SCE_ERROR_ATRAC_BAD_ATRACID, "bad atrac ID");
	source.buffer       = buffer;
	source.read_size    = read_size;
	source.buffer_size  = buffer_size;
	source.file_size    = 0;
	source.out_channels = out_channels;
	source.aa3          = false;
	if (!analyze(&source, &track, &result))
		return result;
	/* TODO: Should this not change the buffer size? */
	if (out_channels == 2 && track.codec != types[id])
		return hleLogError(LOG_Atrac, SCE_ERROR_ATRAC_WRONG_CODECTYPE, "atracID uses different codec type than data");

	result = a->ops->set_data(a, &track, &source);
	if (result < 0 && !(out_channels == 1 && result == (int)SCE_ERROR_ATRAC_NOT_MONO))
		return set_data_error(result, &track);
	return hleDelayResult(hleLogDebugOrError(LOG_Atrac, result), "atrac set data", set_data_delay(a));
}

/* Data for a new one, whose ID is returned. */
static int set_new_data(const atrac_source_t *source)
{
	atrac_track_t track;
	int result = 0;
	int id;

	if (!analyze(source, &track, &result))
		return result;
	if (source->out_channels == 1 && track.channels != 1)
		return hleLogError(LOG_Atrac, SCE_ERROR_ATRAC_NOT_MONO, "not mono data");
	id = alloc_atrac(track.codec);
	if (id < 0)
		return hleLogError(LOG_Atrac, id, "no free ID");

	result = atracs[id]->ops->set_data(atracs[id], &track, source);
	if (result < 0)
	{
		release_atrac(id);
		return set_data_error(result, &track);
	}
	return hleDelayResult(hleLogDebug(LOG_Atrac, id), "atrac set data", set_data_delay(atracs[id]));
}

static int set_new_riff(u32 buffer, u32 read_size, u32 buffer_size, int out_channels)
{
	atrac_source_t source;

	source.buffer       = buffer;
	source.read_size    = read_size;
	source.buffer_size  = buffer_size;
	source.file_size    = 0;
	source.out_channels = out_channels;
	source.aa3          = false;
	return set_new_data(&source);
}

static u32 sceAtracSetHalfwayBuffer(int atracID, u32 buffer, u32 readSize, u32 bufferSize)
{
	return set_data(atracID, buffer, readSize, bufferSize, 2);
}

static u32 sceAtracSetData(int atracID, u32 buffer, u32 bufferSize)
{
	return set_data(atracID, buffer, bufferSize, bufferSize, 2);
}

static int sceAtracSetMOutHalfwayBuffer(int atracID, u32 buffer, u32 readSize, u32 bufferSize)
{
	return set_data(atracID, buffer, readSize, bufferSize, 1);
}

/* Note: This doesn't seem to be part of any available libatrac3plus library.
 * So we should probably remove it?
 * HalfwayBuffer can fully replace it though, of course (just set readSize == bufferSize). */
static u32 sceAtracSetMOutData(int atracID, u32 buffer, u32 bufferSize)
{
	return set_data(atracID, buffer, bufferSize, bufferSize, 1);
}

static int sceAtracSetDataAndGetID(u32 buffer, int bufferSize)
{
	/* A large value happens in Tales of VS, and isn't handled somewhere properly as a u32.
	 * It's impossible for it to be that big anyway, so cap it. */
	if (bufferSize < 0)
	{
		WARN_LOG(LOG_Atrac, "sceAtracSetDataAndGetID(%08x, %08x): negative bufferSize", buffer, bufferSize);
		bufferSize = 0x10000000;
	}
	return set_new_riff(buffer, bufferSize, bufferSize, 2);
}

static int sceAtracSetHalfwayBufferAndGetID(u32 buffer, u32 readSize, u32 bufferSize)
{
	return set_new_riff(buffer, readSize, bufferSize, 2);
}

/* Note: This doesn't seem to be part of any available libatrac3plus library.
 * See note in above function. */
static int sceAtracSetMOutDataAndGetID(u32 buffer, u32 bufferSize)
{
	return set_new_riff(buffer, bufferSize, bufferSize, 1);
}

static int sceAtracSetMOutHalfwayBufferAndGetID(u32 buffer, u32 readSize, u32 bufferSize)
{
	return set_new_riff(buffer, readSize, bufferSize, 1);
}

static int sceAtracSetAA3HalfwayBufferAndGetID(u32 buffer, u32 readSize, u32 bufferSize, u32 fileSize)
{
	atrac_source_t source;

	source.buffer       = buffer;
	source.read_size    = readSize;
	source.buffer_size  = bufferSize;
	source.file_size    = fileSize;
	source.out_channels = 2;
	source.aa3          = true;
	return set_new_data(&source);
}

static int sceAtracSetAA3DataAndGetID(u32 buffer, u32 bufferSize, u32 fileSize, u32 metadataSizeAddr)
{
	(void)metadataSizeAddr;
	return sceAtracSetAA3HalfwayBufferAndGetID(buffer, bufferSize, bufferSize, fileSize);
}

static u32 sceAtracStartEntry(void)
{
	return hleLogError(LOG_Atrac, 0, "UNIMPL");
}

static u32 sceAtracSetLoopNum(int atracID, int loopNum)
{
	atrac_props_t props;
	atrac_t *a = get_atrac(atracID, &props);
	u32 result = check_data(a, &props);

	if (result)
		return hleLogError(LOG_Atrac, result);
	result = a->ops->set_loops(a, loopNum);
	/* Not really an issue */
	if (result == SCE_ERROR_ATRAC_NO_LOOP_INFORMATION && (loopNum == -1 || loopNum == 0))
		return hleLogDebug(LOG_Atrac, result);
	return hleLogDebugOrError(LOG_Atrac, result);
}

static int sceAtracReinit(int at3Count, int at3plusCount)
{
	const bool was_inited = inited;
	int space             = max_ids;
	int next              = 0;
	int result;
	int i;

	for (i = 0; i < MAX_IDS; i++)
		if (atracs[i])
			return hleLogError(LOG_Atrac, SCE_KERNEL_ERROR_BUSY, "cannot reinit while IDs in use");
	/* Setting up the codec fails in an interrupt handler, while deinit still works
	 * (pspautotests intr/delays). */
	if (!inited && (at3Count > 0 || at3plusCount > 0) && __IsInInterrupt())
		return hleLogError(LOG_Atrac, SCE_AVCODEC_ERROR_INVALID_DATA, "in interrupt");

	memset(types, 0, sizeof(types));
	/* This seems to deinit things.  Mostly, it cause a reschedule on next deinit (but -1, -1 does not.) */
	if (at3Count == 0 && at3plusCount == 0)
	{
		inited = false;
		return hleDelayResult(hleLogInfo(LOG_Atrac, 0, "deinit"), "atrac reinit", 200);
	}

	/* First, ATRAC3+.  These IDs seem to cost double (probably memory.)
	 * Intentionally signed.  9999 tries to allocate, -1 does not.
	 * If we run out of space, we still initialize some, but return an error. */
	for (i = 0; i < at3plusCount && space >= 0; i++)
	{
		space -= 2;
		if (space >= 0)
			types[next++] = PSP_CODEC_AT3PLUS;
	}
	for (i = 0; i < at3Count && space >= 0; i++)
	{
		space--;
		if (space >= 0)
			types[next++] = PSP_CODEC_AT3;
	}
	inited = true;
	result = hleLogInfo(LOG_Atrac, space >= 0 ? 0 : SCE_KERNEL_ERROR_OUT_OF_MEMORY);
	return was_inited || next == 0 ? result : (int)hleDelayResult(result, "atrac reinit", 400);
}

static int sceAtracGetOutputChannel(int atracID, u32 outputChanPtr)
{
	atrac_props_t props;
	const atrac_t *a = get_atrac(atracID, &props);
	const u32 err    = check_data(a, &props);

	if (err)
		return hleLogError(LOG_Atrac, err);
	if (!IsValidAddress(outputChanPtr))
		return hleLogError(LOG_Atrac, 0, "invalid address");
	WriteUnchecked_U32(a->out_channels, outputChanPtr);
	return hleLogDebug(LOG_Atrac, 0);
}

static int sceAtracIsSecondBufferNeeded(int atracID)
{
	atrac_props_t props;
	const u32 err = check_managed(get_atrac(atracID, &props), &props);

	if (err)
		return hleLogError(LOG_Atrac, err);
	/* Note that this returns true whether the buffer is already set or not. */
	return hleLogDebug(LOG_Atrac, props.state == ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER);
}

/* TODO: Should see if these are stored contiguously in memory somewhere, or if there really are
 * individual allocations being used. */
static u32 _sceAtracGetContextAddress(int atracID)
{
	atrac_props_t props;
	atrac_t *a = get_atrac(atracID, &props);

	if (!a)
		return hleLogError(LOG_Atrac, 0, "bad atrac id");
	a->ops->show_context(a, atracID);
	return hleLogDebug(LOG_Atrac, a->context);
}

static int sceAtracLowLevelInitDecoder(int atracID, u32 paramsAddr)
{
	atrac_props_t props;
	atrac_t *a                         = get_atrac(atracID, &props);
	const Atrac3LowLevelParams *params = GUEST_PTR(Atrac3LowLevelParams, paramsAddr);

	if (!a)
		return hleLogError(LOG_Atrac, SCE_ERROR_ATRAC_BAD_ATRACID, "bad atrac ID");
	/* The real library will probably just crash here. */
	if (!params)
		return hleLogError(LOG_Atrac, 0, "invalid pointers");
	a->ops->init_low_level(a, params, types[atracID]);
	return hleLogInfo(LOG_Atrac, 0, "%s %s->%s audio", audio_codec_name(types[atracID]),
		params->encodedChannels == 1 ? "mono" : "stereo", params->outputChannels == 1 ? "mono" : "stereo");
}

static int sceAtracLowLevelDecode(int atracID, u32 sourceAddr, u32 sourceBytesConsumedAddr, u32 samplesAddr, u32 sampleBytesAddr)
{
	atrac_props_t props;
	atrac_t *a  = get_atrac(atracID, &props);
	int used    = 0;
	int samples = 0;

	if (!a)
		return hleLogError(LOG_Atrac, SCE_ERROR_ATRAC_BAD_ATRACID, "bad atrac ID");
	/* TODO: Returning zero as code was before.  Needs testing. */
	if (!IsValidRange(sourceAddr, props.frame_bytes) || !IsValidRange(sourceBytesConsumedAddr, 4) || !IsValidRange(samplesAddr, 2) || !IsValidRange(sampleBytesAddr, 4))
		return hleLogError(LOG_Atrac, 0, "invalid pointers");

	/* We proceed anyway, see issue #20452
	 * TODO: Possibly return a decode error on bad data. */
	if (!audio_decoder_decode(&a->decoder, GetPointerUnchecked(sourceAddr), props.frame_bytes, &used, a->out_channels, (s16 *)GetPointerWriteUnchecked(samplesAddr), &samples))
		ERROR_LOG(LOG_Atrac, "Low level decoding failed: sampleSize: %d bytesConsumed: %d", props.frame_bytes, used);
	WriteUnchecked_U32(used, sourceBytesConsumedAddr);
	WriteUnchecked_U32(samples * a->out_channels * sizeof(s16), sampleBytesAddr);
	return hleDelayResult(hleLogDebug(LOG_Atrac, 0), "low level atrac decode data", decode_delay(&props));
}

/* These three are the external interface used by sceSas' AT3 integration. */

/* This is __sceSasConcatenateATRAC3.
 * The context's fileOff is incremented by the caller. No other pointers are bumped, except
 * internally in sceSas on the real hardware. */
u32 AtracSasAddStreamData(int atracID, u32 bufPtr, u32 bytesToAdd)
{
	atrac_props_t props;
	atrac_t *a = get_atrac(atracID, &props);

	if (a)
		return a->ops->sas_add(a, bufPtr, bytesToAdd);
	WARN_LOG(LOG_Atrac, "bad atrac ID");
	return 0;
}

void AtracSasDecodeData(int atracID, u8 *outbuf, int *SamplesNum, int *finish)
{
	/* Not get_atrac, which waits for the mix that this is part of. */
	atrac_t *a = atracID >= 0 && atracID < MAX_IDS ? atracs[atracID] : NULL;

	if (!a)
	{
		/* Released while the voice still plays. */
		WARN_LOG(LOG_Atrac, "bad atrac ID");
		*SamplesNum = 0;
		*finish     = 1;
		return;
	}
	/* NOTE: If streaming, this will write 0xFFFFFFFF to secondBuffer in the context when close to running
	 * out of data. It'll then expect __sceSasConcatenateATRAC3 to concatenate a new buffer, which cannot
	 * be at the same address as the old one. I think you need to double buffer, and we in fact continouously
	 * read out of these. */
	a->ops->refresh(a);
	a->ops->sas_decode(a, (s16 *)outbuf, SamplesNum, finish);
}

int AtracSasBindContextAndGetID(u32 contextAddr)
{
	atrac_props_t props;
	atrac_t *a;
	int id;

	for (id = 0; id < MAX_IDS; id++)
		if (atracs[id] && atracs[id]->context == contextAddr)
			break;
	a = get_atrac(id, &props);
	if (!a)
	{
		WARN_LOG(LOG_Atrac, "no atrac ID has the context %08x", contextAddr);
		return -1;
	}
	a->ops->sas_start(a);
	a->on_sas = true;
	audio_decoder_prepare(&a->decoder);
	return id;
}

void AtracSasResume(int atracID)
{
	if (atracID >= 0 && atracID < MAX_IDS && atracs[atracID])
		atracs[atracID]->on_sas = true;
}

HLE_WRAP2(HLE_RET, sceAtracAddStreamData, N, N)
HLE_WRAP5(HLE_RET, sceAtracDecodeData, N, N, N, N, N)
HLE_WRAP0(HLE_RET, sceAtracReleaseResources)
HLE_WRAP1(HLE_RET, sceAtracGetAtracID, N)
HLE_WRAP3(HLE_RET, sceAtracGetBufferInfoForResetting, N, N, N)
HLE_WRAP2(HLE_RET, sceAtracGetBitrate, N, N)
HLE_WRAP2(HLE_RET, sceAtracGetChannel, N, N)
HLE_WRAP3(HLE_RET, sceAtracGetLoopStatus, N, N, N)
HLE_WRAP2(HLE_RET, sceAtracGetInternalErrorInfo, N, N)
HLE_WRAP2(HLE_RET, sceAtracGetMaxSample, N, N)
HLE_WRAP2(HLE_RET, sceAtracGetNextDecodePosition, N, N)
HLE_WRAP2(HLE_RET, sceAtracGetNextSample, N, N)
HLE_WRAP2(HLE_RET, sceAtracGetRemainFrame, N, N)
HLE_WRAP3(HLE_RET, sceAtracGetSecondBufferInfo, N, N, N)
HLE_WRAP4(HLE_RET, sceAtracGetSoundSample, N, N, N, N)
HLE_WRAP4(HLE_RET, sceAtracGetStreamDataInfo, N, N, N, N)
HLE_WRAP1(HLE_RET, sceAtracReleaseAtracID, N)
HLE_WRAP4(HLE_RET, sceAtracResetPlayPosition, N, N, N, N)
HLE_WRAP4(HLE_RET, sceAtracSetHalfwayBuffer, N, N, N, N)
HLE_WRAP3(HLE_RET, sceAtracSetSecondBuffer, N, N, N)
HLE_WRAP3(HLE_RET, sceAtracSetData, N, N, N)
HLE_WRAP2(HLE_RET, sceAtracSetDataAndGetID, N, N)
HLE_WRAP0(HLE_RET, sceAtracStartEntry)
HLE_WRAP2(HLE_RET, sceAtracSetLoopNum, N, N)
HLE_WRAP2(HLE_RET, sceAtracReinit, N, N)
HLE_WRAP1(HLE_RET, sceAtracIsSecondBufferNeeded, N)
HLE_WRAP3(HLE_RET, sceAtracSetHalfwayBufferAndGetID, N, N, N)
HLE_WRAP4(HLE_RET, sceAtracSetMOutHalfwayBuffer, N, N, N, N)
HLE_WRAP3(HLE_RET, sceAtracSetMOutData, N, N, N)
HLE_WRAP2(HLE_RET, sceAtracSetMOutDataAndGetID, N, N)
HLE_WRAP3(HLE_RET, sceAtracSetMOutHalfwayBufferAndGetID, N, N, N)
HLE_WRAP2(HLE_RET, sceAtracGetOutputChannel, N, N)
HLE_WRAP4(HLE_RET, sceAtracSetAA3DataAndGetID, N, N, N, N)
HLE_WRAP4(HLE_RET, sceAtracSetAA3HalfwayBufferAndGetID, N, N, N, N)
HLE_WRAP1(HLE_RET, _sceAtracGetContextAddress, N)
HLE_WRAP2(HLE_RET, sceAtracLowLevelInitDecoder, N, N)
HLE_WRAP5(HLE_RET, sceAtracLowLevelDecode, N, N, N, N, N)

static const HLEFunction sceAtrac3plus[] = {
	{ 0x7DB31251, Wrap_sceAtracAddStreamData,                "sceAtracAddStreamData",                'x', "ix",    0, 0 },
	{ 0x6A8C3CD5, Wrap_sceAtracDecodeData,                   "sceAtracDecodeData",                   'x', "ixppp", 0, 0 },
	{ 0xD5C28CC0, Wrap_sceAtracReleaseResources,             "sceAtracReleaseResources",             'x', "",      0, 0 },
	{ 0x780F88D1, Wrap_sceAtracGetAtracID,                   "sceAtracGetAtracID",                   'i', "x",     0, 0 },
	{ 0xCA3CA3D2, Wrap_sceAtracGetBufferInfoForResetting,    "sceAtracGetBufferInfoForReseting",     'x', "iix",   0, 0 },
	{ 0xA554A158, Wrap_sceAtracGetBitrate,                   "sceAtracGetBitrate",                   'x', "ip",    0, 0 },
	{ 0x31668BAA, Wrap_sceAtracGetChannel,                   "sceAtracGetChannel",                   'x', "ip",    0, 0 },
	{ 0xFAA4F89B, Wrap_sceAtracGetLoopStatus,                "sceAtracGetLoopStatus",                'x', "ipp",   0, 0 },
	{ 0xE88F759B, Wrap_sceAtracGetInternalErrorInfo,         "sceAtracGetInternalErrorInfo",         'x', "ip",    0, 0 },
	{ 0xD6A5F2F7, Wrap_sceAtracGetMaxSample,                 "sceAtracGetMaxSample",                 'x', "ip",    0, 0 },
	{ 0xE23E3A35, Wrap_sceAtracGetNextDecodePosition,        "sceAtracGetNextDecodePosition",        'x', "ip",    0, 0 },
	{ 0x36FAABFB, Wrap_sceAtracGetNextSample,                "sceAtracGetNextSample",                'x', "ip",    0, 0 },
	{ 0x9AE849A7, Wrap_sceAtracGetRemainFrame,               "sceAtracGetRemainFrame",               'x', "ip",    0, 0 },
	{ 0x83E85EA0, Wrap_sceAtracGetSecondBufferInfo,          "sceAtracGetSecondBufferInfo",          'x', "ipp",   0, 0 },
	{ 0xA2BBA8BE, Wrap_sceAtracGetSoundSample,               "sceAtracGetSoundSample",               'x', "ippp",  0, 0 },
	{ 0x5D268707, Wrap_sceAtracGetStreamDataInfo,            "sceAtracGetStreamDataInfo",            'x', "ippp",  0, 0 },
	{ 0x61EB33F5, Wrap_sceAtracReleaseAtracID,               "sceAtracReleaseAtracID",               'x', "i",     0, 0 },
	{ 0x644E5607, Wrap_sceAtracResetPlayPosition,            "sceAtracResetPlayPosition",            'x', "iiii",  0, 0 },
	{ 0x3F6E26B5, Wrap_sceAtracSetHalfwayBuffer,             "sceAtracSetHalfwayBuffer",             'x', "ixxx",  0, 0 },
	{ 0x83BF7AFD, Wrap_sceAtracSetSecondBuffer,              "sceAtracSetSecondBuffer",              'x', "ixx",   0, 0 },
	{ 0x0E2A73AB, Wrap_sceAtracSetData,                      "sceAtracSetData",                      'x', "ixx",   0, 0 },
	{ 0x7A20E7AF, Wrap_sceAtracSetDataAndGetID,              "sceAtracSetDataAndGetID",              'i', "xx",    0, 0 },
	{ 0xD1F59FDB, Wrap_sceAtracStartEntry,                   "sceAtracStartEntry",                   'x', "",      0, 0 },
	{ 0x868120B5, Wrap_sceAtracSetLoopNum,                   "sceAtracSetLoopNum",                   'x', "ii",    0, 0 },
	{ 0x132F1ECA, Wrap_sceAtracReinit,                       "sceAtracReinit",                       'x', "ii",    0, 0 },
	{ 0xECA32A99, Wrap_sceAtracIsSecondBufferNeeded,         "sceAtracIsSecondBufferNeeded",         'i', "i",     0, 0 },
	{ 0x0FAE370E, Wrap_sceAtracSetHalfwayBufferAndGetID,     "sceAtracSetHalfwayBufferAndGetID",     'i', "xxx",   0, 0 },
	{ 0x2DD3E298, Wrap_sceAtracGetBufferInfoForResetting,    "sceAtracGetBufferInfoForResetting",    'x', "iix",   0, 0 },
	{ 0x5CF9D852, Wrap_sceAtracSetMOutHalfwayBuffer,         "sceAtracSetMOutHalfwayBuffer",         'x', "ixxx",  0, 0 },
	{ 0xF6837A1A, Wrap_sceAtracSetMOutData,                  "sceAtracSetMOutData",                  'x', "ixx",   0, 0 },
	{ 0x472E3825, Wrap_sceAtracSetMOutDataAndGetID,          "sceAtracSetMOutDataAndGetID",          'i', "xx",    0, 0 },
	{ 0x9CD7DE03, Wrap_sceAtracSetMOutHalfwayBufferAndGetID, "sceAtracSetMOutHalfwayBufferAndGetID", 'i', "xxx",   0, 0 },
	{ 0xB3B5D042, Wrap_sceAtracGetOutputChannel,             "sceAtracGetOutputChannel",             'x', "ip",    0, 0 },
	{ 0x5622B7C1, Wrap_sceAtracSetAA3DataAndGetID,           "sceAtracSetAA3DataAndGetID",           'i', "xxxp",  0, 0 },
	{ 0x5DD66588, Wrap_sceAtracSetAA3HalfwayBufferAndGetID,  "sceAtracSetAA3HalfwayBufferAndGetID",  'i', "xxxx",  0, 0 },
	{ 0x231FC6B7, Wrap__sceAtracGetContextAddress,           "_sceAtracGetContextAddress",           'x', "i",     0, 0 },
	{ 0x1575D64B, Wrap_sceAtracLowLevelInitDecoder,          "sceAtracLowLevelInitDecoder",          'x', "ix",    0, 0 },
	{ 0x0C116E1B, Wrap_sceAtracLowLevelDecode,               "sceAtracLowLevelDecode",               'x', "ixpxp", 0, 0 }
};

void Register_sceAtrac3plus(void)
{
	/* Two names */
	RegisterHLEModule("sceATRAC3plus_Library", ARRAY_SIZE(sceAtrac3plus), sceAtrac3plus);
	RegisterHLEModule("sceAtrac3plus", ARRAY_SIZE(sceAtrac3plus), sceAtrac3plus);
}
