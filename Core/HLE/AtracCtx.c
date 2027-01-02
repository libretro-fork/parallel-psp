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

#include <stdio.h>
#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Core/CompatFlags.h"
#include "Core/HLE/AtracBase.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"

/* Over-allocate the data to prevent going off the end if the bitstream is bad or if there are
 * bugs in the decoder. This happens, see issue #15788. Arbitrary, but let's make it a whole page on the popular
 * architecture that has the largest pages (M1). */
#define EXTRA_BYTES 16384

/* This is not a PSP-native struct.
 * But, it's stored in its entirety in savestates, which makes it awkward to change it.
 * The second one doesn't use all the fields. */
typedef struct
{
	/* Address of the buffer. */
	u32 addr;
	/* Size of data read so far into data (to be removed.) */
	u32 size;
	/* Offset into addr at which new data is added. */
	u32 offset;
	/* Last writable number (to be removed.) */
	u32 writable;
	/* Unused, always 0. */
	u32 needed;
	/* Total size of the entire file data: only for the state. */
	u32 file_size;
	/* Offset into the file at which new data is read. */
	u32 file_offset;
} input_buffer_t;

typedef struct
{
	atrac_t base;
	atrac_track_t track;
	input_buffer_t first;
	input_buffer_t second;

	/* The whole file, as far as it was streamed. NULL if it is used where the game has it. */
	u8 *data;

	int id;
	int status;          /* ATRAC_STATUS_* */
	int sample;          /* the next one to decode */
	u32 decode_pos;
	u32 buffer_size;
	int loops;

	/* Used to track streaming. */
	u32 buffer_pos;
	u32 valid_bytes;
	u32 header_size;
} atrac1_t;

static int min_int(int a, int b)
{
	return a < b ? a : b;
}

static u32 min_u32(u32 a, u32 b)
{
	return a < b ? a : b;
}

static bool is_streaming(const atrac1_t *a)
{
	return (a->status & ATRAC_STATUS_STREAMED_MASK) != 0;
}

static int frame_samples(const atrac1_t *a)
{
	return atrac_frame_samples(a->track.codec);
}

/* All samples in front of the first that is heard. */
static int first_samples(const atrac1_t *a)
{
	return atrac_skip_samples(a->track.codec) + a->track.first_sample;
}

/* This appears to be buggy, should probably include the skipped samples?
 * Actually the units don't even make sense here. */
static int decode_pos_of(const atrac1_t *a, int sample)
{
	return a->track.first_sample + sample / frame_samples(a) * a->track.frame_bytes;
}

/* This appears to be buggy, should probably include the skipped samples? */
static int file_offset_of(const atrac1_t *a, int sample)
{
	const int frame = (sample + a->track.first_sample) / frame_samples(a);

	return a->track.data_offset + a->track.frame_bytes + frame * a->track.frame_bytes;
}

/* Where the part of the file starts that is needed for the loop. */
static int loop_file_offset(const atrac1_t *a)
{
	return file_offset_of(a, a->track.loop_start - first_samples(a) - frame_samples(a) * 2);
}

/* The buffer is always aligned to a frame in size, not counting an optional header.
 * The header will only initially exist after the data is first set. */
static u32 stream_buffer_end(const atrac1_t *a)
{
	/* A low level one can have frames of nothing. */
	const u32 frames = a->track.frame_bytes ? (a->buffer_size - a->header_size) / a->track.frame_bytes : 0;

	return frames * a->track.frame_bytes + a->header_size;
}

static void update_status(atrac1_t *a)
{
	const atrac_track_t *track = &a->track;

	if (a->buffer_size >= track->file_size)
		/* The buffer is big enough in RAM, but we may not have all the data yet. */
		a->status = a->first.size < track->file_size ? ATRAC_STATUS_HALFWAY_BUFFER : ATRAC_STATUS_ALL_DATA_LOADED;
	else if (track->loop_end <= 0)
		/* There's no looping, but we need to stream the data in our buffer. */
		a->status = ATRAC_STATUS_STREAMED_WITHOUT_LOOP;
	else if (track->loop_end == track->end_sample + first_samples(a))
		a->status = ATRAC_STATUS_STREAMED_LOOP_FROM_END;
	else
		a->status = ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER;
}

static void write_context(const atrac1_t *a)
{
	const atrac_track_t *track = &a->track;
	SceAtracContext *context   = GUEST_PTR(SceAtracContext, a->base.context);
	SceAtracIdInfo *info;

	if (!context)
		return;
	info                   = &context->info;
	info->buffer           = a->first.addr;
	info->bufferByte       = a->buffer_size;
	info->secondBuffer     = a->second.addr;
	info->secondBufferByte = a->second.size;
	info->codec            = track->codec;
	info->loopNum          = a->loops;
	info->loopStart        = track->loop_start > 0 ? track->loop_start : 0;
	info->loopEnd          = track->loop_end > 0 ? track->loop_end : 0;
	/* Note that we read in the state for every call, so it's safe
	 * to update it back here all the time.  Some games, like Sol Trigger, change it.
	 * TODO: Should we just keep this in PSP ram then, or something? */
	info->state            = a->status;
	info->firstValidSample = track->first_sample != 0 ? first_samples(a) : frame_samples(a);
	info->sampleSize       = track->frame_bytes;
	info->numChan          = (u8)track->channels;
	info->dataOff          = track->data_offset;
	info->endSample        = track->end_sample + first_samples(a);
	info->fileDataEnd      = track->file_size;
	info->curFileOff       = a->first.file_offset;
	info->decodePos        = decode_pos_of(a, a->sample);
	info->streamDataByte   = a->first.size - track->data_offset;
	/* AtracSasBindContextAndGetID looks for this. */
	info->unk[13]          = a->id;
}

static void show_context(atrac_t *base, int id)
{
	if (!base->context)
	{
		u32 size = sizeof(SceAtracContext);
		char tag[32];
		u32 address;

		sprintf(tag, "AtracCtx/%d", id);
		/* This can increase the size to the "grain" size. */
		address = block_alloc(&kernelMemory, &size, false, tag);
		if (address != (u32)-1)
		{
			base->context = address;
			MemsetGuest(address, 0, size);
		}
		WARN_LOG(LOG_Atrac, "%08x=_sceAtracGetContextAddress(%i): allocated new context", base->context, id);
	}
	else
		WARN_LOG(LOG_Atrac, "%08x=_sceAtracGetContextAddress(%i)", base->context, id);
	write_context((atrac1_t *)base);
}

static void reset_data(atrac1_t *a)
{
	audio_decoder_close(&a->base.decoder);
	pool_free(a->data);
	a->data   = NULL;
	a->status = ATRAC_STATUS_NO_DATA;
}

static void free_atrac(atrac_t *base)
{
	reset_data((atrac1_t *)base);
	if (IsValidAddress(base->context))
		block_free(&kernelMemory, base->context);
	pool_free(base);
}

/* The frame at a place in the file. NULL if there isn't any. */
static const u8 *file_frame(const atrac1_t *a, u32 offset)
{
	const u32 address = a->first.addr + offset;

	if (a->data)
		return offset <= a->track.file_size ? a->data + offset : NULL;
	return IsValidRange(address, a->track.frame_bytes) ? GetPointerUnchecked(address) : NULL;
}

/* What was written to the buffer goes to where it is in the file. */
static void copy_data(atrac1_t *a, u32 offset, u32 address, u32 size)
{
	if (a->data && offset <= a->track.file_size + EXTRA_BYTES && size <= a->track.file_size + EXTRA_BYTES - offset)
		MemcpyFromGuest(a->data + offset, address, size);
}

/* Save states */

static bool alloc_data(atrac1_t *a)
{
	pool_free(a->data);
	a->data = a->track.file_size <= 0x7FFFFFFF - EXTRA_BYTES ? (u8 *)pool_alloc(a->track.file_size + EXTRA_BYTES) : NULL;
	return a->data != NULL;
}

static void state_loops(PointerWrap *p, atrac_track_t *track)
{
	const int count = state_count(p, track->has_loop ? 1 : 0, sizeof(track->loop));

	if (state_loading(p))
		track->has_loop = count > 0;
	if (count > 0)
	{
		STATE_DO(p, track->loop);
		state_skip(p, (count - 1) * sizeof(track->loop));
	}
}

static void do_state(PointerWrap *p, atrac_t *base)
{
	atrac1_t *a          = (atrac1_t *)base;
	atrac_track_t *track = &a->track;
	const int ver        = state_section(p, "Atrac", 1, 10);
	const bool loading   = state_loading(p);
	u32 has_data         = a->data != NULL;
	u8 status            = (u8)a->status;
	bool in_place        = !a->data && a->status != ATRAC_STATUS_NO_DATA && a->status != ATRAC_STATUS_LOW_LEVEL;
	int unused           = 42;

	if (!ver)
		return;
	STATE_DO(p, track->channels);
	STATE_DO(p, base->out_channels);
	if (ver >= 5)
		STATE_DO(p, track->joint_stereo);
	STATE_DO(p, a->id);
	a->first.file_size = track->file_size;
	STATE_DO(p, a->first);
	track->file_size = a->first.file_size;
	STATE_DO(p, a->buffer_size);
	STATE_DO(p, track->codec);
	STATE_DO(p, a->sample);
	STATE_DO(p, track->end_sample);
	STATE_DO(p, track->first_sample);
	if (ver >= 3)
		STATE_DO(p, track->data_offset);
	else
		track->data_offset = track->first_sample;

	STATE_DO(p, has_data);
	if (has_data)
	{
		if (loading && (track->file_size > state_remaining(p) || !alloc_data(a)))
		{
			state_fail(p);
			return;
		}
		state_do(p, a->data, track->file_size);
	}
	STATE_DO(p, a->second);

	STATE_DO(p, a->decode_pos);
	if (ver < 9)
		STATE_DO(p, unused);
	if (ver >= 4)
		STATE_DO(p, a->buffer_pos);
	else
		a->buffer_pos = a->decode_pos;

	STATE_DO(p, track->bitrate);
	STATE_DO(p, track->frame_bytes);
	state_loops(p, track);
	if (ver < 9)
		STATE_DO(p, unused);
	STATE_DO(p, track->loop_start);
	STATE_DO(p, track->loop_end);
	STATE_DO(p, a->loops);

	STATE_DO(p, base->context);
	if (ver >= 6)
	{
		STATE_DO(p, status);
		a->status = status;
	}
	else if (!a->data)
		a->status = ATRAC_STATUS_NO_DATA;
	else
		update_status(a);

	if (ver >= 7)
		STATE_DO(p, in_place);
	else
		in_place = false;

	/* It is divided by. */
	if (loading && (state_failed(p) || (track->frame_bytes == 0 && a->status != ATRAC_STATUS_NO_DATA)))
	{
		a->status = ATRAC_STATUS_NO_DATA;
		state_fail(p);
		return;
	}
	if (loading && in_place)
	{
		pool_free(a->data);
		a->data = NULL;
	}

	if (ver >= 9)
	{
		STATE_DO(p, a->valid_bytes);
		STATE_DO(p, a->header_size);
	}
	else if (a->status != ATRAC_STATUS_NO_DATA)
	{
		a->header_size = track->data_offset;
		a->valid_bytes = min_u32(a->first.size, stream_buffer_end(a)) - track->data_offset;
		if (is_streaming(a))
			a->buffer_pos = track->data_offset;
	}
	/* We didn't actually allow the second buffer to be set this far back.
	 * Pretend it's a regular loop, we'll just try our best. */
	if (ver < 8 && a->status == ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER)
		a->status = ATRAC_STATUS_STREAMED_LOOP_FROM_END;

	/* Make sure to do this late; it depends on track parameters. */
	if (loading && a->status != ATRAC_STATUS_NO_DATA)
		atrac_open_decoder(base, track->codec, track->frame_bytes, track->channels, track->joint_stereo != 0);
	if (ver >= 2 && ver < 9)
		STATE_DO(p, in_place);
	if (ver >= 10)
		audio_decoder_state(p, &base->decoder);
	state_section_end(p, "Atrac");
}

/* Streaming */

/* Where the game should put what: in first. Returns where in the file that is. */
static u32 update_stream(atrac1_t *a)
{
	const u32 file_size   = a->track.file_size;
	input_buffer_t *first = &a->first;
	u32 file_offset       = first->file_offset;

	if (a->status == ATRAC_STATUS_ALL_DATA_LOADED)
	{
		/* Nothing to write. */
		file_offset     = 0;
		first->offset   = 0;
		first->writable = 0;
	}
	else if (a->status == ATRAC_STATUS_HALFWAY_BUFFER)
	{
		/* If we're buffering the entire file, just give the same as the place in the file.
		 * In this case, the bytes writable are just the remaining bytes, always. */
		first->offset   = file_offset;
		first->writable = file_size - file_offset;
	}
	else
	{
		const u32 end   = stream_buffer_end(a);
		const u32 valid = a->buffer_pos + a->valid_bytes;

		if (valid < end)
		{
			first->offset   = valid;
			first->writable = end - valid;
		}
		else
		{
			first->offset   = valid - end;
			first->writable = a->buffer_pos - first->offset;
		}

		if (file_offset >= file_size)
		{
			if (a->status == ATRAC_STATUS_STREAMED_WITHOUT_LOOP)
			{
				/* We don't need anything more, so all 0s. */
				file_offset     = 0;
				first->offset   = 0;
				first->writable = 0;
			}
			else
				file_offset = loop_file_offset(a);
		}

		/* Never ask for past the end of file, even when the space is free. */
		if (file_offset + first->writable > file_size)
			first->writable = file_size - file_offset;

		/* If you don't think this should be here, remove it.  It's just a temporary safety check. */
		if (first->offset + first->writable > a->buffer_size)
		{
			ERROR_LOG(LOG_Atrac, "Somehow calculated too many writable bytes: %d + %d > %d", first->offset, first->writable, a->buffer_size);
			first->offset   = 0;
			first->writable = a->buffer_size;
		}
	}
	return file_offset;
}

static void stream_info(atrac_t *base, u32 *write_addr, u32 *writable, u32 *file_offset)
{
	atrac1_t *a = (atrac1_t *)base;

	*file_offset = update_stream(a);
	*write_addr  = a->first.addr + a->first.offset;
	*writable    = a->first.writable;
}

static int remaining_frames(atrac_t *base)
{
	const atrac1_t *a          = (const atrac1_t *)base;
	const atrac_track_t *track = &a->track;
	const int skip             = atrac_skip_samples(track->codec);
	int bytes;

	/* Meaning, infinite I guess?  We've got it all. */
	if (a->status == ATRAC_STATUS_ALL_DATA_LOADED)
		return PSP_ATRAC_ALLDATA_IS_ON_MEMORY;

	if (a->first.file_offset >= track->file_size)
	{
		if (a->status == ATRAC_STATUS_STREAMED_WITHOUT_LOOP)
			return PSP_ATRAC_NONLOOP_STREAM_DATA_IS_ON_MEMORY;
		/* No longer looping in this case, outside the loop. */
		if (a->status == ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER && a->sample > track->loop_end - first_samples(a))
			return PSP_ATRAC_NONLOOP_STREAM_DATA_IS_ON_MEMORY;
		if (is_streaming(a) && a->loops == 0)
			return PSP_ATRAC_LOOP_STREAM_DATA_IS_ON_MEMORY;
	}

	/* Since we're streaming, the remaining frames are what's valid in the buffer. */
	if (is_streaming(a))
		return a->valid_bytes / track->frame_bytes;

	/* Since the first frame is shorter by this offset, add to round up at this offset. */
	bytes = a->first.file_offset - file_offset_of(a, a->sample - frame_samples(a) + skip);
	/* Just in case.  Shouldn't happen, but once did by mistake. */
	return bytes < 0 ? 0 : bytes / track->frame_bytes;
}

static void seek_to(atrac1_t *a, int sample)
{
	const int frame_bytes = a->track.frame_bytes;
	const u32 data_offset = a->track.data_offset;

	if ((sample != a->sample || sample == 0) && a->base.decoder.codec != 0)
	{
		const int adjust = sample == 0 ? -(first_samples(a) % frame_samples(a)) : 0;
		const u32 end    = file_offset_of(a, sample + adjust);
		u32 offset       = end - data_offset < (u32)frame_bytes * 2 ? data_offset : end - frame_bytes * 2;

		/* Prefill the decoder with packets before the first sample offset. */
		audio_decoder_reset(&a->base.decoder);
		for (; frame_bytes && offset < end; offset += frame_bytes)
			audio_decoder_decode(&a->base.decoder, file_frame(a, offset), frame_bytes, NULL, 2, NULL, NULL);
	}
	a->sample = sample;
}

/* The game calls this after actually writing data to the buffer, as specified by the return values from stream_info.
 * So, we should not have to call update_stream again here (although, might not be a bad idea for safety). */
static int add_data(atrac_t *base, u32 size)
{
	atrac1_t *a           = (atrac1_t *)base;
	input_buffer_t *first = &a->first;
	const u32 file_size   = a->track.file_size;
	const u32 file_offset = update_stream(a);

	if (size > first->writable)
		return SCE_ERROR_ATRAC_ADD_DATA_IS_TOO_BIG;

	if (size > 0)
	{
		const u32 count = min_u32(size, file_size - file_offset);

		copy_data(a, file_offset, first->addr + first->offset, count);
		first->file_offset = file_offset + count;
	}
	first->size += size;
	if (first->size >= file_size)
	{
		first->size = file_size;
		if (a->status == ATRAC_STATUS_HALFWAY_BUFFER)
			a->status = ATRAC_STATUS_ALL_DATA_LOADED;
		write_context(a);
	}
	first->offset  += size;
	a->valid_bytes += size;

	if (psp_compat_flags()->AtracLoopHack && a->status == ATRAC_STATUS_STREAMED_LOOP_FROM_END && remaining_frames(base) > 2)
	{
		a->loops++;
		seek_to(a, a->track.loop_start - first_samples(a));
	}
	return 0;
}

static int second_buffer_info(atrac_t *base, u32 *file_offset, u32 *size)
{
	const atrac1_t *a = (const atrac1_t *)base;

	if (a->status != ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER)
	{
		/* Writes zeroes in this error case. */
		*file_offset = 0;
		*size        = 0;
		return SCE_ERROR_ATRAC_SECOND_BUFFER_NOT_NEEDED;
	}
	*file_offset = file_offset_of(a, a->track.loop_end - a->track.first_sample);
	*size        = a->track.file_size - *file_offset;
	return 0;
}

static int set_second_buffer(atrac_t *base, u32 buffer, u32 size)
{
	atrac1_t *a           = (atrac1_t *)base;
	const u32 file_offset = file_offset_of(a, a->track.loop_end - a->track.first_sample);

	/* 3 seems to be the number of frames required to handle a loop. */
	if (size < a->track.file_size - file_offset && size < (u32)a->track.frame_bytes * 3)
		return SCE_ERROR_ATRAC_SIZE_TOO_SMALL;
	if (a->status != ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER)
		return SCE_ERROR_ATRAC_SECOND_BUFFER_NOT_NEEDED;
	a->second.addr        = buffer;
	a->second.size        = size;
	a->second.file_offset = file_offset;
	return 0;
}

static int reset_info(atrac_t *base, AtracResetBufferInfo *info, int sample, bool *delay)
{
	const atrac1_t *a          = (const atrac1_t *)base;
	const atrac_track_t *track = &a->track;
	const u32 frame_bytes      = track->frame_bytes;
	AtracSingleResetBufferInfo first;

	*delay = false;
	if (a->status == ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER && a->second.size == 0)
		return SCE_ERROR_ATRAC_SECOND_BUFFER_NEEDED;
	/* NOTE: Here we have to add first_sample to both sides - we seem to rely on wraparound. */
	if ((u32)sample + track->first_sample > (u32)track->end_sample + track->first_sample)
		return SCE_ERROR_ATRAC_BAD_SAMPLE;

	/* If everything is loaded, nothing needs to be read. */
	memset(&first, 0, sizeof(first));
	first.writePosPtr = a->first.addr;
	if (a->status == ATRAC_STATUS_HALFWAY_BUFFER)
	{
		/* Here the message is: you need to read at least this many bytes to get to that position.
		 * This is because we're filling the buffer start to finish, not streaming. */
		const int needed = file_offset_of(a, sample) - a->first.size;

		first.writePosPtr  += a->first.size;
		first.writableBytes = track->file_size - a->first.size;
		first.minWriteBytes = needed > 0 ? needed : 0;
		first.filePos       = a->first.size;
	}
	else if (a->status != ATRAC_STATUS_ALL_DATA_LOADED)
	{
		/* This is without the sample offset.  The file offset also includes the previous batch of samples? */
		int file_offset = file_offset_of(a, sample - track->first_sample - frame_samples(a));

		/* Update the writable bytes.  When streaming, this is just the number of bytes until the end. */
		first.writableBytes = min_u32(track->file_size - file_offset, a->buffer_size / frame_bytes * frame_bytes);
		/* Not clear why, but it seems it wants a bit extra in case the sample is late? */
		if ((sample + track->first_sample) % frame_samples(a) >= frame_samples(a) - atrac_skip_samples(track->codec))
			first.minWriteBytes = frame_bytes * 3;
		else
			first.minWriteBytes = frame_bytes * 2;
		if ((u32)sample < (u32)track->first_sample && file_offset != track->data_offset)
			file_offset -= frame_bytes;
		first.filePos = file_offset;
		/* TODO: If we have a second buffer, minWriteBytes should be zero within it.
		 * The filePos should be after the end of the second buffer (or zero.)
		 * We actually need to ensure we READ from the second buffer before implementing that. */
	}

	info->first = first;
	/* It seems like this is always the same as the first buffer's pos, weirdly.
	 * Reset never needs a second buffer write, since the loop is in a fixed place. */
	memset(&info->second, 0, sizeof(info->second));
	info->second.writePosPtr = a->first.addr;
	return 0;
}

static int reset_position(atrac_t *base, int sample, int first_size, int second_size, bool *delay)
{
	atrac1_t *a           = (atrac1_t *)base;
	input_buffer_t *first = &a->first;
	AtracResetBufferInfo info;
	/* Reuse the same calculation as before. */
	const int result = reset_info(base, &info, sample, delay);

	if (result)
		return result;
	if ((u32)first_size < info.first.minWriteBytes || (u32)first_size > info.first.writableBytes)
		return SCE_ERROR_ATRAC_BAD_FIRST_RESET_SIZE;
	if (second_size != 0)
		return SCE_ERROR_ATRAC_BAD_SECOND_RESET_SIZE;

	if (a->status == ATRAC_STATUS_HALFWAY_BUFFER)
	{
		/* Okay, it's a valid number of bytes.  Let's set them up. */
		copy_data(a, first->size, first->addr + first->size, first_size);
		first->file_offset += first_size;
		first->size        += first_size;
		first->offset      += first_size;

		/* Did we transition to a full buffer? */
		if (first->size >= a->track.file_size)
		{
			first->size = a->track.file_size;
			a->status   = ATRAC_STATUS_ALL_DATA_LOADED;
		}
	}
	else if (a->status != ATRAC_STATUS_ALL_DATA_LOADED)
	{
		/* The decoder failed during skip-frame operation. */
		if (info.first.filePos > a->track.file_size)
		{
			*delay = true;
			return SCE_ERROR_ATRAC_API_FAIL;
		}

		/* Move the offset to the specified position. */
		copy_data(a, info.first.filePos, first->addr, first_size);
		first->file_offset = info.first.filePos + first_size;
		first->size        = first->file_offset;
		first->offset      = first_size;
		a->header_size     = 0;
		a->buffer_pos      = a->track.frame_bytes;
		a->valid_bytes     = first_size - a->buffer_pos;
	}

	seek_to(a, sample);
	write_context(a);
	return 0;
}

/* Playing */

static void consume_frame(atrac1_t *a)
{
	const u32 frame_bytes = a->track.frame_bytes;

	a->buffer_pos += frame_bytes;
	if (is_streaming(a))
		a->valid_bytes = a->valid_bytes > frame_bytes ? a->valid_bytes - frame_bytes : 0;
	if (a->buffer_pos >= stream_buffer_end(a))
	{
		/* Wrap around... theoretically, this should only happen at exactly the end. */
		a->buffer_pos -= stream_buffer_end(a);
		a->header_size = 0;
	}
}

static int next_position(atrac_t *base, int *position)
{
	const atrac1_t *a = (const atrac1_t *)base;

	if (a->sample >= a->track.end_sample)
	{
		*position = 0;
		return SCE_ERROR_ATRAC_ALL_DATA_DECODED;
	}
	*position = a->sample;
	return 0;
}

static u32 next_samples(atrac_t *base)
{
	atrac1_t *a     = (atrac1_t *)base;
	const int frame = frame_samples(a);
	const int skip  = first_samples(a);
	const int first = (frame - skip) % frame;
	const int odd   = (skip + a->sample) % frame;
	int count       = a->track.end_sample + 1 - a->sample;

	if (a->sample >= a->track.end_sample)
		return 0;

	/* It seems like the PSP aligns the sample position to 0x800...? */
	if (a->sample == 0 && first != 0)
		count = first;
	/* We're off alignment, possibly due to a loop.  Force it back on. */
	if (odd != 0)
		count = frame - odd;
	count = min_int(count, frame);
	/* This probably only happens in PPSSPP due to our internal buffer, which needs to go away. */
	if (a->status == ATRAC_STATUS_STREAMED_LOOP_FROM_END && count + a->sample > a->track.end_sample)
		a->status = ATRAC_STATUS_ALL_DATA_LOADED;
	return count;
}

static int decode(atrac_t *base, s16 *out, u32 out_addr, int *samples, int *finish, int *remains)
{
	atrac1_t *a          = (atrac1_t *)base;
	atrac_track_t *track = &a->track;
	const int frame      = frame_samples(a);
	/* TODO: Might need more testing. */
	const int loops      = a->status == ATRAC_STATUS_FOR_SCESAS ? 0 : a->loops;
	int count            = 0;
	int skip, wanted;
	u32 offset;
	bool at_end;

	(void)out_addr;
	/* We already passed the end - return an error (many games check for this.) */
	if (a->sample >= track->end_sample && loops == 0)
	{
		*samples = 0;
		*finish  = 1;
		write_context(a);
		return SCE_ERROR_ATRAC_ALL_DATA_DECODED;
	}

	/* It seems like the PSP aligns the sample position to 0x800...?
	 * If we're off alignment, possibly due to a loop, force it back on. */
	skip   = (u32)(first_samples(a) + a->sample) % (u32)frame;
	wanted = skip != 0 ? frame - skip : track->end_sample + 1 - a->sample;

	if (skip != 0 && a->header_size == 0)
	{
		/* Skip the initial frame used to load state for the looped frame.
		 * TODO: We will want to actually read this in.
		 * TODO again: This seems to happen on the first frame of playback regardless of loops.
		 * Actually, this is explained now if we look at AtracCtx2, although this isn't really accurate. */
		DEBUG_LOG(LOG_Atrac, "Skipping the initial frame");
		consume_frame(a);
	}

	seek_to(a, a->sample);

	offset = file_offset_of(a, a->sample - skip);
	DEBUG_LOG(LOG_Atrac, "Decode(%08x): nextFileOff: %d", out_addr, offset);
	if (offset < a->first.size)
	{
		int used, decoded;

		/* If we're at the end, clamp to samples we want.  It always returns a full chunk. */
		count   = min_int(wanted, frame - skip);
		decoded = count;
		if (!(base->on_sas ? audio_decoder_decode_sas : audio_decoder_decode)(&base->decoder, file_frame(a, offset), track->frame_bytes, &used, base->out_channels, out, &decoded))
		{
			*samples = 0;
			*finish  = 1;
			return SCE_ERROR_ATRAC_ALL_DATA_DECODED;
		}
		/* We only want one frame per call, let's continue the next time. */
	}
	/* Never got a frame.  We may have dropped a GHA frame or otherwise have a bug.
	 * For now, let's try to provide an extra "frame" if possible so games don't infinite loop. */
	else if (a->sample < track->end_sample && file_offset_of(a, a->sample) < (int)track->file_size)
	{
		count = min_int(wanted, frame);
		if (out)
			memset(out, 0, count * base->out_channels * sizeof(s16));
	}

	*samples      = count;
	a->sample    += count;
	a->decode_pos = decode_pos_of(a, a->sample);
	consume_frame(a);

	*finish = 0;
	/* TODO: Verify. */
	at_end = a->sample >= track->end_sample || (count == 0 && a->first.size >= track->file_size);
	if ((at_end || a->sample > track->loop_end - first_samples(a)) && loops != 0)
	{
		seek_to(a, track->loop_start - first_samples(a));
		if (a->status != ATRAC_STATUS_FOR_SCESAS && a->loops > 0)
			a->loops--;
		if (is_streaming(a))
		{
			/* Whatever bytes we have left were added from the loop. */
			const u32 loop_offset = loop_file_offset(a);

			/* TODO: Hmm, need to manage the buffer better.  But don't move file_offset if we already have valid data.
			 * Skip the initial frame at the start. */
			if (loop_offset > a->first.file_offset || loop_offset + a->valid_bytes < a->first.file_offset)
				a->first.file_offset = loop_offset;
		}
	}
	else if (at_end)
	{
		*finish = 1;
		/* Still move forward, so we know that we've read everything.
		 * This seems to be reflected in the context as well. */
		a->sample += frame - count;
	}

	if (remains)
		*remains = remaining_frames(base);
	write_context(a);
	return 0;
}

static int set_data(atrac_t *base, const atrac_track_t *track, const atrac_source_t *source)
{
	atrac1_t *a = (atrac1_t *)base;

	/* 72 is about the size of the minimum required data to even be valid. */
	if (source->read_size < 72)
		return SCE_ERROR_ATRAC_SIZE_TOO_SMALL;
	/* TODO: Check the range (addr, size) instead. */
	if (!IsValidAddress(source->buffer))
		return SCE_KERNEL_ERROR_ILLEGAL_ADDRESS;

	DEBUG_LOG(LOG_Atrac, "ATRAC analyzed: %s channels: %d filesize: %d bitrate: %d kbps jointStereo: %d",
		audio_codec_name(track->codec), track->channels, track->file_size, track->bitrate / 1024, track->joint_stereo);
	DEBUG_LOG(LOG_Atrac, "dataoff: %d firstSampleOffset: %d endSample: %d", track->data_offset, track->first_sample, track->end_sample);
	DEBUG_LOG(LOG_Atrac, "loopStartSample: %d loopEndSample: %d", track->loop_start, track->loop_end);
	DEBUG_LOG(LOG_Atrac, "sampleSize: %d (%03x)", track->frame_bytes, track->frame_bytes);
	if (source->out_channels != track->channels)
		WARN_LOG(LOG_Atrac, "%d output channels for a track with %d", source->out_channels, track->channels);

	/* some games may reuse an atracID for playing sound */
	reset_data(a);
	memset(&a->first, 0, sizeof(a->first));
	a->track             = *track;
	a->first.addr        = source->buffer;
	a->first.size        = min_u32(source->read_size, track->file_size);
	a->first.file_offset = a->first.size;
	a->first.offset      = a->first.size;
	a->buffer_size       = source->buffer_size;
	a->sample            = 0;
	a->loops             = 0;
	a->decode_pos        = 0;
	a->buffer_pos        = 0;
	base->out_channels   = source->out_channels;
	update_status(a);

	/* Otherwise it is all in the PSP's RAM or will be: that way, games can load data async into the
	 * buffer, and it still works.
	 * TODO: Support this always, even for streaming. */
	if (is_streaming(a))
	{
		a->header_size = track->data_offset;
		a->buffer_pos  = track->data_offset + track->frame_bytes;
		a->valid_bytes = a->first.size - a->buffer_pos;
		if (!alloc_data(a))
		{
			a->status = ATRAC_STATUS_NO_DATA;
			return SCE_KERNEL_ERROR_OUT_OF_MEMORY;
		}
		copy_data(a, 0, source->buffer, min_u32(source->buffer_size, track->file_size));
	}
	atrac_open_decoder(base, track->codec, track->frame_bytes, track->channels, track->joint_stereo != 0);
	INFO_LOG(LOG_Atrac, "buffer: %08x bufferSize: %d readSize: %d: %s, %d channels, state %d", source->buffer, source->buffer_size,
		source->read_size, audio_codec_name(track->codec), track->channels, a->status);

	/* We still do all the tasks, we just return this error. */
	if (track->channels == 2 && source->out_channels == 1)
	{
		WARN_LOG(LOG_Atrac, "Tried to load a stereo track into a mono context, returning NOT_MONO");
		return SCE_ERROR_ATRAC_NOT_MONO;
	}
	return 0;
}

static void init_low_level(atrac_t *base, const Atrac3LowLevelParams *params, int codec)
{
	atrac1_t *a          = (atrac1_t *)base;
	atrac_track_t *track = &a->track;

	reset_data(a);
	memset(track, 0, sizeof(*track));
	track->loop_start   = -1;
	track->loop_end     = -1;
	track->codec        = codec;
	track->channels     = params->encodedChannels;
	track->frame_bytes  = params->bytesPerFrame;
	track->bitrate      = atrac_bitrate(codec, track->frame_bytes);
	track->joint_stereo = IsAtrac3StreamJointStereo(codec, params->bytesPerFrame, params->encodedChannels);
	track->file_size    = track->frame_bytes; /* not really meaningful */
	base->out_channels  = params->outputChannels;
	a->buffer_size      = params->bytesPerFrame;
	a->first.writable   = track->frame_bytes;
	a->first.size       = 0;
	a->status           = ATRAC_STATUS_LOW_LEVEL;
	a->sample           = 0;
	atrac_open_decoder(base, codec, track->frame_bytes, track->channels, track->joint_stereo != 0);
	write_context(a);
}

static int set_loops(atrac_t *base, int loops)
{
	atrac1_t *a = (atrac1_t *)base;

	if (!a->track.has_loop)
		return SCE_ERROR_ATRAC_NO_LOOP_INFORMATION;
	/* Spammed in MHU */
	a->loops = loops;
	write_context(a);
	return 0;
}

static int sound_sample(atrac_t *base, int *end, int *loop_start, int *loop_end)
{
	const atrac1_t *a = (const atrac1_t *)base;

	*end        = a->track.end_sample;
	*loop_start = a->track.loop_start == -1 ? -1 : a->track.loop_start - first_samples(a);
	*loop_end   = a->track.loop_end == -1 ? -1 : a->track.loop_end - first_samples(a);
	return 0;
}

static void get_props(atrac_t *base, atrac_props_t *props)
{
	const atrac1_t *a = (const atrac1_t *)base;

	props->state       = a->status;
	props->codec       = a->track.codec;
	props->channels    = a->track.channels;
	props->frame_bytes = a->track.frame_bytes;
	props->loops       = a->loops;
	/* This doesn't match tests. */
	props->loop_status = a->track.has_loop;
	props->error       = 0;
}

/* For SAS */

static void sas_start(atrac_t *base)
{
	base->out_channels = 1;
}

static int sas_add(atrac_t *base, u32 address, u32 size)
{
	atrac1_t *a           = (atrac1_t *)base;
	input_buffer_t *first = &a->first;
	const u32 file_size   = a->track.file_size;
	const s64 offset      = (s64)first->file_offset + atrac_skip_samples(a->track.codec);
	const s64 space       = (s64)file_size - offset;
	const u32 count       = space <= 0 ? 0 : (space < size ? (u32)space : size);

	copy_data(a, (u32)offset, address, count);
	first->size += size;
	if (first->size >= file_size)
	{
		first->size = file_size;
		if (a->status == ATRAC_STATUS_HALFWAY_BUFFER)
			a->status = ATRAC_STATUS_ALL_DATA_LOADED;
	}
	first->file_offset += count;
	write_context(a);
	return 0;
}

/* Hack, but works. */
static void sas_decode(atrac_t *base, s16 *out, int *samples, int *finish)
{
	decode(base, out, 0, samples, finish, NULL);
}

/* Reads in any changes from the game to the context.
 * TODO: Might be better to just always track in RAM. Actually, Atrac2 does that. */
static void refresh(atrac_t *base)
{
	const SceAtracContext *context = GUEST_PTR(SceAtracContext, base->context);
	atrac1_t *a                    = (atrac1_t *)base;

	if (!context)
		return;
	a->status = context->info.state;
	/* This value is actually abused by games to store the SAS voice number. */
	a->loops  = context->info.loopNum;
}

static const atrac_ops_t ops = {
	1,
	free_atrac,
	do_state,
	refresh,
	get_props,
	show_context,
	set_data,
	init_low_level,
	set_loops,
	sound_sample,
	next_position,
	next_samples,
	remaining_frames,
	decode,
	stream_info,
	add_data,
	second_buffer_info,
	set_second_buffer,
	reset_info,
	reset_position,
	sas_start,
	sas_add,
	sas_decode
};

atrac_t *atrac1_new(int id, int codec)
{
	atrac1_t *a = (atrac1_t *)pool_alloc(sizeof(*a));

	if (!a)
		return NULL;
	a->base.ops          = &ops;
	a->base.out_channels = 2;
	a->id                = id;
	a->status            = ATRAC_STATUS_NO_DATA;
	a->track.codec       = codec;
	a->track.bitrate     = 64;
	a->track.channels    = 2;
	a->track.end_sample  = -1;
	a->track.loop_start  = -1;
	a->track.loop_end    = -1;
	return &a->base;
}
