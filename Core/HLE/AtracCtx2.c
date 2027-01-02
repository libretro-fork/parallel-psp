/* See the big comment in sceAtrac.c for an overview of the different modes of operation.
 *
 * To run the tests on the real PSP, without gentest.py:
 * cmd1> C:\dev\ppsspp\pspautotests\tests\audio\atrac> make
 * cmd2> C:\dev\ppsspp\pspautotests> usbhostfs_pc -b 4000
 * cmd3> C:\dev\ppsspp\pspautotests> pspsh -p 4000
 * cmd3> > cd host0:/test/audio/atrac
 * cmd3> stream.prx
 * cmd1> C:\dev\ppsspp\pspautotests\tests\audio\atrac>copy /Y ..\..\..\__testoutput.txt stream.expected */

#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Common/LogC.h"
#include "Core/HLE/AtracBase.h"
#include "Core/HLE/ErrorCodes.h"

/* Nearly everything is in the context. */
typedef struct
{
	atrac_t base;

	/* This is hidden state inside sceSas, really. Not visible in the context.
	 * But it doesn't really matter whether it's here or there. */
	struct
	{
		u32 buffer[2];
		u32 size[2];
		int offset;        /* in the current buffer */
		int file_offset;
		int current;
		bool streaming;
	} sas;

	/* From the track header (RIFF fmt or OMA). The bitrate alone doesn't determine it (#8647). */
	bool joint_stereo;
} atrac2_t;

/* There is always one: states with another address are refused. */
static SceAtracContext *context_of(const atrac_t *a)
{
	return (SceAtracContext *)GetPointerWriteUnchecked(a->context);
}

static SceAtracIdInfo *info_of(const atrac_t *a)
{
	return &context_of(a)->info;
}

static int min_int(int a, int b)
{
	return a < b ? a : b;
}

static int max_int(int a, int b)
{
	return a > b ? a : b;
}

static int clamp_int(int value, int low, int high)
{
	return value < low ? low : (value > high ? high : value);
}

static bool is_streaming(const SceAtracIdInfo *info)
{
	return (info->state & ATRAC_STATUS_STREAMED_MASK) != 0;
}

/* Has to work with negative numbers, and others than powers of two. */
static int round_down(int size, int grain)
{
	return size - (size % grain);
}

static int round_down_from(int offset, int size, int grain)
{
	return size > offset ? ((size - offset) / grain) * grain + offset : size;
}

/* True if the position is in the samples that are skipped at the start of a frame. */
static bool in_skipped(const SceAtracIdInfo *info, int position)
{
	return (position & (atrac_frame_samples(info->codec) - 1)) < atrac_skip_samples(info->codec);
}

/* No idea why this is the rule, but this is the rule. */
static int frames_to_skip(const SceAtracIdInfo *info, int position)
{
	return in_skipped(info, position) ? 2 : 1;
}

static int file_offset_of(const SceAtracIdInfo *info, int position)
{
	int offset = (position / atrac_frame_samples(info->codec) - 1) * info->sampleSize;

	if (in_skipped(info, position) && offset != 0)
		offset -= info->sampleSize;
	return offset + info->dataOff;
}

/* Unlike the above, this one need to be inclusive. */
static int loop_end_offset(const SceAtracIdInfo *info)
{
	return (info->loopEnd / atrac_frame_samples(info->codec) + 1) * info->sampleSize + info->dataOff;
}

/* Setting it up */

static void init_length(SceAtracIdInfo *info, const atrac_info_t *track)
{
	const int skip  = atrac_skip_samples(info->codec);
	const int shift = info->codec == PSP_CODEC_AT3PLUS ? 11 : 10;
	int samples;

	info->firstValidSample = track->first_sample + skip;
	if (track->end_sample == 0)
		samples = (int)track->data_size / info->sampleSize << shift;
	else
		samples = track->end_sample + info->firstValidSample;
	info->decodePos     = info->firstValidSample;
	info->loopNum       = 0;
	info->endSample     = samples - 1;
	info->numSkipFrames = (u8)(info->firstValidSample >> shift);
	info->loopStart     = 0;
	info->loopEnd       = 0;
	if ((int)track->loop_start >= 0)
	{
		info->loopStart = track->loop_start + skip;
		info->loopEnd   = track->loop_end + skip;
	}
}

static int init_state(SceAtracIdInfo *info, u32 read_size, u32 buffer_size)
{
	if (buffer_size >= (u32)info->fileDataEnd)
	{
		info->state = read_size >= (u32)info->fileDataEnd ? ATRAC_STATUS_ALL_DATA_LOADED : ATRAC_STATUS_HALFWAY_BUFFER;
		return 0;
	}

	/* 3 frames would be more accurate, but we increase tolerance for GTA LCS custom music (#20692). */
	if (info->streamDataByte < (s32)info->sampleSize * 2)
		return SCE_ERROR_ATRAC_SIZE_TOO_SMALL;
	if (info->loopEnd == 0)
		info->state = ATRAC_STATUS_STREAMED_WITHOUT_LOOP;
	else if (info->loopEnd == info->endSample)
		info->state = ATRAC_STATUS_STREAMED_LOOP_FROM_END;
	else
	{
		info->state            = ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER;
		info->streamDataByte   = min_int(info->streamDataByte, loop_end_offset(info) - info->dataOff + 1);
		info->secondStreamOff  = 0;
		info->secondBuffer     = 0;
		info->secondBufferByte = 0;
	}
	return 0;
}

static int init_context(SceAtracContext *context, const atrac_info_t *track, const atrac_source_t *source, u32 read_size)
{
	/* The hardware codec parameter by the bytes of a frame and joint stereo. */
	static const struct
	{
		u16 bytes;
		u8 param;
		u8 joint_stereo;
	} params[5] = {
		{ 0x180, 0x04, 0 },
		{ 0x130, 0x06, 0 },
		{ 0x0C0, 0x0B, 1 },
		{ 0x0C0, 0x0E, 0 },
		{ 0x098, 0x0F, 0 }
	};
	SceAtracIdInfo *info = &context->info;
	int result;
	int i;

	/* A packet larger than the buffer can't be streamed or assembled for SAS. */
	if (track->frame_bytes == 0 || track->frame_bytes > source->buffer_size)
		return SCE_ERROR_ATRAC_BAD_CODEC_PARAMS;
	info->numChan    = (u8)track->channels;
	info->sampleSize = track->frame_bytes;
	init_length(info, track);
	info->streamDataByte = read_size - track->data_offset;
	info->buffer         = source->buffer;
	info->curFileOff     = track->data_offset;
	info->dataOff        = track->data_offset;
	info->fileDataEnd    = track->data_size + track->data_offset;
	info->curBuffer      = 0;
	info->bufferByte     = source->buffer_size;
	info->streamOff      = track->data_offset;
	if (info->loopEnd > info->endSample)
		return SCE_ERROR_ATRAC_BAD_CODEC_PARAMS;
	if ((u32)(info->endSample >> (info->codec == PSP_CODEC_AT3PLUS ? 11 : 10)) * info->sampleSize >= track->data_size)
		return SCE_ERROR_ATRAC_BAD_CODEC_PARAMS;

	result = init_state(info, read_size, source->buffer_size);
	if (result)
		return result;
	if (info->codec != PSP_CODEC_AT3)
	{
		/* Configure the codec for the sample size, or whatever that data is. */
		context->codec.fmt.at3.formatByte1 = track->format1;
		context->codec.fmt.at3.formatByte2 = track->format2;
		context->codec.fmt.at3.at3Related  = 0;
		return 0;
	}
	/* Atrac3. Set up the hardware codec parameter as libatrac3plus.prx's SetData (0880645c) does:
	 * keyed by frame size and the joint-stereo flag, it stores the
	 * data byte, as a word. We don't decode through it, but it's what the game sees. */
	for (i = 4; i >= 0; i--)
	{
		if (params[i].bytes == info->sampleSize && params[i].joint_stereo == track->format1)
		{
			context->codec.fmt.at3.formatByte1 = params[i].param;
			context->codec.fmt.at3.formatByte2 = 0;
			context->codec.fmt.at3.unk2a       = 0;
			context->codec.fmt.at3.unk2b       = 0;
			break;
		}
	}
	return 0;
}

/* Where to stream */

static int space_used(const SceAtracIdInfo *info)
{
	int space;

	/* The normal case. */
	if (info->decodePos <= info->loopEnd || info->curBuffer != 1)
		return info->streamDataByte;

	/* The odd case: If streaming from the second buffer, and we're past the loop end (we're in the tail)... */
	space = round_down_from(info->secondStreamOff, info->secondBufferByte, info->sampleSize) - info->secondStreamOff;
	return space >= 0 && space < info->streamDataByte ? info->streamDataByte - space : 0;
}

static int remaining_unlooped(const SceAtracIdInfo *info)
{
	/* Already done. */
	if (info->streamDataByte >= info->fileDataEnd - info->curFileOff)
		return PSP_ATRAC_NONLOOP_STREAM_DATA_IS_ON_MEMORY;
	/* Since we're streaming, the remaining frames are what's valid in the buffer. */
	return max_int(0, info->streamDataByte / info->sampleSize - info->numSkipFrames);
}

/* This got so complicated! */
static int remaining_looped(const SceAtracIdInfo *info)
{
	const int frame_bytes = info->sampleSize;
	const int loop_start  = file_offset_of(info, info->loopStart);
	const int loop_end    = loop_end_offset(info);
	const int loop_length = loop_end - loop_start;
	const int data_end    = info->curFileOff + info->streamDataByte;
	const int over        = data_end - loop_end;
	int frames;

	if (over <= 0)
		/* Simple case - just divide to find the number of frames remaining in the buffer. */
		frames = info->streamDataByte / frame_bytes;
	else
	{
		/* Darn, we need to take looping into account...
		 * Sum up all the parts (the buffered, the space remaining before the loop point
		 * and the space after the loop point), each divided by sample size, need to take skipped frames into account. */
		const int skip = frames_to_skip(info, info->loopStart);
		const int rest = over % loop_length;

		frames = (loop_end - info->curFileOff) / frame_bytes + over / loop_length * (loop_length / frame_bytes - skip);
		if (rest > skip * frame_bytes)
			frames += rest / frame_bytes - skip;
	}

	/* Infinite looping while streaming, we never return that we're done reading data.
	 * But if we're looping a finite amount of times, check for the distance to the end of playback. */
	if (info->loopNum >= 0 && over >= 0 && info->loopNum <= over / loop_length)
		return PSP_ATRAC_LOOP_STREAM_DATA_IS_ON_MEMORY;
	return max_int(0, frames - info->numSkipFrames);
}

static int remaining_frames(atrac_t *a)
{
	const SceAtracIdInfo *info = info_of(a);
	int size;

	switch (info->state)
	{
	case ATRAC_STATUS_UNINITIALIZED:
	case ATRAC_STATUS_NO_DATA:
		return 0;
	case ATRAC_STATUS_ALL_DATA_LOADED:
		return PSP_ATRAC_ALLDATA_IS_ON_MEMORY;  /* Not sure about no data. */
	case ATRAC_STATUS_HALFWAY_BUFFER:
		/* Pretty simple - compute the remaining space, and divide by the sample size, adjusting for frames-to-skip. */
		size = info->dataOff + info->streamDataByte - info->curFileOff;
		return size > 0 ? max_int(0, size / info->sampleSize - info->numSkipFrames) : 0;
	case ATRAC_STATUS_STREAMED_WITHOUT_LOOP:
		return remaining_unlooped(info);
	case ATRAC_STATUS_STREAMED_LOOP_FROM_END:
		return remaining_looped(info);
	case ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER:
		/* If before the tail, just treat it as looped. */
		return info->decodePos <= info->loopEnd ? remaining_looped(info) : remaining_unlooped(info);
	default:
		return SCE_ERROR_ATRAC_BAD_ATRACID;
	}
}

static int wrap_offset(int offset, int size, int count, int grain)
{
	const int end = round_down_from(offset, size, grain);
	const int sum = offset + count;

	return end <= sum ? sum - end : sum;
}

/* This really is the core logic of sceAtrac. Initially I had it quite complicated, but boiled it
 * all down to fairly simple logic. And then boiled it down further and fixed bugs.
 * And then had to make it WAY complicated again to support looping... Sigh. */
static void streaming_info(const SceAtracIdInfo *info, u32 *write_addr, u32 *writable, u32 *file_offset)
{
	const int used       = space_used(info);
	const int offset     = info->curBuffer != 1 ? info->streamOff : 0;
	const int end        = round_down_from(offset, info->bufferByte, info->sampleSize);
	const int loop_start = file_offset_of(info, info->loopStart);
	const int loop_end   = loop_end_offset(info);
	const int data_end   = info->curFileOff + info->streamDataByte;
	/* One with a trailer behaves like one that loops from the end, or like one without a loop, by the decode position. */
	const bool trailer   = info->state == ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER;
	const bool looped    = info->state == ATRAC_STATUS_STREAMED_LOOP_FROM_END || (trailer && info->decodePos <= info->loopEnd);
	int space            = end - used;

	if (offset + used < end)
		space -= offset;
	if (space < 0)
	{
		/* Most likely, the file was truncated. */
		WARN_LOG(LOG_Atrac, "File corruption detected: spaceLeftInBuffer < 0: %d. Stumbling along.", space);
		space = 0;
	}

	if (looped)
	{
		const int length = loop_end - loop_start;
		const int over   = data_end - loop_end;

		*writable    = min_int(over >= 0 ? length - over % length : -over, space);
		*file_offset = over >= 0 ? loop_start + over % length : data_end;
	}
	else
	{
		*writable    = clamp_int(info->fileDataEnd - data_end, 0, space);
		*file_offset = data_end < info->fileDataEnd ? data_end : 0;
	}

	if (!looped && !trailer && data_end >= info->fileDataEnd)
		*write_addr = info->buffer;
	else if (!looped && trailer && info->curBuffer == 1)
		*write_addr = info->buffer + wrap_offset(0, info->bufferByte, used, info->sampleSize);
	else
		*write_addr = info->buffer + wrap_offset(info->streamOff, info->bufferByte, info->streamDataByte, info->sampleSize);
}

static void stream_info(atrac_t *a, u32 *write_addr, u32 *writable, u32 *file_offset)
{
	const SceAtracIdInfo *info = info_of(a);

	*write_addr  = info->buffer;
	*writable    = 0;
	*file_offset = 0;
	if (info->state == ATRAC_STATUS_HALFWAY_BUFFER)
	{
		/* This is both the file offset and the offset in the buffer, since it's direct mapped
		 * in this mode (no wrapping or any other trickery).
		 * Just ask for the rest of the data. The game can supply as much of it as it wants at a time. */
		*file_offset = info->dataOff + info->streamDataByte;
		*write_addr += *file_offset;
		*writable    = info->fileDataEnd - *file_offset;
	}
	else if (is_streaming(info))
		streaming_info(info, write_addr, writable, file_offset);
}

/* WARNING: size might not be frame aligned, even though we return a frame aligned size
 * in stream_info, so other parts of the code still has to handle unaligned data amounts. */
static int add_data(atrac_t *a, u32 size)
{
	SceAtracIdInfo *info = info_of(a);

	/* TODO: Check for SCE_ERROR_ATRAC_ADD_DATA_IS_TOO_BIG in the other modes too. */
	if (info->state == ATRAC_STATUS_HALFWAY_BUFFER)
	{
		const int end = info->streamDataByte + info->dataOff + size;

		if (end > info->fileDataEnd)
			return SCE_ERROR_ATRAC_ADD_DATA_IS_TOO_BIG;
		if (end == info->fileDataEnd)
			info->state = ATRAC_STATUS_ALL_DATA_LOADED;
	}
	info->streamDataByte += size;
	return 0;
}

/* Where to read from to fill the second buffer. */
static int second_buffer_info(atrac_t *a, u32 *file_offset, u32 *size)
{
	const SceAtracIdInfo *info = info_of(a);

	/* No second buffer needed in this state. */
	*file_offset = 0;
	*size        = 0;
	if (info->state != ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER)
		return SCE_ERROR_ATRAC_SECOND_BUFFER_NOT_NEEDED;
	*file_offset = loop_end_offset(info);
	*size        = info->fileDataEnd - *file_offset;
	return 0;
}

static int set_second_buffer(atrac_t *a, u32 buffer, u32 size)
{
	SceAtracIdInfo *info = info_of(a);

	if (info->sampleSize * 3 > (int)size && (u32)(info->fileDataEnd - loop_end_offset(info)) > size)
		return SCE_ERROR_ATRAC_SIZE_TOO_SMALL;
	if (info->state != ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER)
		return SCE_ERROR_ATRAC_SECOND_BUFFER_NOT_NEEDED;
	info->secondBuffer     = buffer;
	info->secondBufferByte = size;
	info->secondStreamOff  = 0;
	return 0;
}

/* Playing */

/* TODO: Need to reformulate this. */
static u32 next_samples(atrac_t *a)
{
	const SceAtracIdInfo *info = info_of(a);
	const int frame            = atrac_frame_samples(info->codec);
	const int frame_end        = info->decodePos | (frame - 1);  /* bit trick! */
	const int over             = max_int(0, frame_end - info->endSample);

	return max_int(0, frame - (info->decodePos & (frame - 1)) - over);
}

static int next_position(atrac_t *a, int *position)
{
	const SceAtracIdInfo *info = info_of(a);

	/* Check if we reached the end, or if remaining data in the file is smaller than a frame. */
	if (info->decodePos > info->endSample || info->fileDataEnd - info->curFileOff < info->sampleSize)
		return SCE_ERROR_ATRAC_ALL_DATA_DECODED;
	*position = info->decodePos - info->firstValidSample;
	return 0;
}

/* Moves on to the next frame in the buffers. */
static void advance_stream(SceAtracIdInfo *info)
{
	const int frame_bytes = info->sampleSize;

	info->streamDataByte -= frame_bytes;
	if (info->curBuffer == 1)
	{
		/* If currently streaming from the second buffer... */
		info->secondStreamOff += frame_bytes;
		if ((int)info->secondBufferByte < info->secondStreamOff + frame_bytes)
		{
			/* Done/ran out */
			info->streamOff       = 0;
			info->secondStreamOff = 0;
			info->curBuffer       = 2;
		}
		return;
	}

	/* Normal streaming from the main buffer. Let's first look at wrapping around the end... */
	info->streamOff += frame_bytes;
	if (info->streamOff + frame_bytes > (int)info->bufferByte)
		info->streamOff = 0;

	/* OK, that's the simple stuff done. Moving on to second buffer streaming...
	 * This is quite a condition!
	 * Basically, if we're in state LOOP_WITH_TRAILER and currently streaming from the main buffer,
	 * and either there's no loop or we're just done with the final loop and haven't reached the loop point yet...
	 * If, at that point, our file streaming offset has indeed reached the loop point... */
	if (info->state == ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER && info->curBuffer == 0 &&
		(info->loopEnd == 0 || (info->loopNum == 0 && info->loopEnd < info->decodePos)) &&
		info->curFileOff >= loop_end_offset(info))
	{
		/* Then we switch to streaming from the secondary buffer, and also let's copy the last partial
		 * packet from the second buffer back to the start of the main buffer... */
		const u32 rest = info->secondBufferByte % frame_bytes;

		info->curBuffer       = 1;
		info->streamDataByte  = info->secondBufferByte;
		info->secondStreamOff = 0;
		if (rest)
			MemcpyGuest(info->buffer, info->secondBuffer + info->secondBufferByte - rest, rest < info->bufferByte ? rest : info->bufferByte);
	}
}

/* samples is NULL for frames to skip. */
static int decode_frame(atrac_t *a, s16 *out, u32 out_addr, int *samples, int *finish)
{
	SceAtracContext *context = context_of(a);
	SceAtracIdInfo *info     = &context->info;
	const int frame_bytes    = info->sampleSize;
	const int count          = next_samples(a);
	const int file_end       = info->curFileOff + frame_bytes;
	u32 address;
	int used, decoded = 0;

	/* Check for end of file. */
	if (file_end > info->fileDataEnd || info->decodePos > info->endSample)
	{
		*finish = 1;
		return SCE_ERROR_ATRAC_ALL_DATA_DECODED;
	}
	DEBUG_LOG(LOG_Atrac, "Decode(%08x): samplesToDecode: %d nextFileOff: %d", out_addr, count, file_end);

	/* Check for streaming buffer run-out, or the end of a halfway buffer. */
	*finish = 0;
	if (is_streaming(info) ? info->streamDataByte < frame_bytes :
		(info->state == ATRAC_STATUS_HALFWAY_BUFFER && info->dataOff + info->streamDataByte < file_end))
		return SCE_ERROR_ATRAC_BUFFER_IS_EMPTY;

	if (!is_streaming(info))
		address = info->buffer + info->curFileOff;
	else if (info->curBuffer & 1)
		address = info->secondBuffer + info->secondStreamOff;
	else
		address = info->buffer + info->streamOff;
	context->codec.inBuf  = address;
	context->codec.outBuf = out_addr;
	if (!IsValidRange(address, frame_bytes))
	{
		ERROR_LOG(LOG_Atrac, "Bad address to decode from: %08x", address);
		return SCE_ERROR_ATRAC_API_FAIL;
	}

	/* TODO: The error code here varies based on what the problem is, but not sure of the right values.
	 * 0000020b and 0000020c have been observed for 0xFF and/or garbage data, there may be more codes. */
	if (!audio_decoder_decode(&a->decoder, GetPointerUnchecked(address), frame_bytes, &used, a->out_channels, info->numSkipFrames ? NULL : out, &decoded))
	{
		context->codec.err = 0x20b;
		return SCE_ERROR_ATRAC_API_FAIL;  /* tested. */
	}
	context->codec.err = 0;

	info->curFileOff += frame_bytes;
	if (info->numSkipFrames != 0)
		info->numSkipFrames--;
	else
	{
		if (samples)
			*samples = count;
		*finish = info->endSample < info->decodePos + count && info->loopNum == 0;

		/* Handle increments and looping. */
		info->decodePos += count;
		if (info->loopEnd != 0 && info->loopNum != 0 && info->decodePos > info->loopEnd)
		{
			info->curFileOff    = file_offset_of(info, info->loopStart);
			info->numSkipFrames = frames_to_skip(info, info->loopStart);
			info->decodePos     = info->loopStart;
			if (info->loopNum > 0)
				info->loopNum--;
		}
	}
	if (is_streaming(info))
		advance_stream(info);
	return 0;
}

static int decode(atrac_t *a, s16 *out, u32 out_addr, int *samples, int *finish, int *remains)
{
	int tries = info_of(a)->numSkipFrames + 1;

	while (tries--)
	{
		const int result = decode_frame(a, out, out_addr, samples, finish);

		if (result)
		{
			*samples = 0;
			return result;
		}
	}
	*remains = remaining_frames(a);
	return 0;
}

/* Returns how many of them it was. */
static int skip_frames(atrac_t *a, int *result)
{
	const SceAtracIdInfo *info = info_of(a);
	int skipped                = 0;
	int finish;

	for (*result = 0; info->numSkipFrames != 0; skipped++)
	{
		*result = decode_frame(a, NULL, 0, NULL, &finish);
		if (*result == (int)SCE_ERROR_ATRAC_API_FAIL)
		{
			WARN_LOG(LOG_Atrac, "Failed during skip-frame, ignoring: %08x", *result);
			return skipped + 1;
		}
		if (*result)
			return skipped;
	}
	return skipped;
}

/* If streaming, we need to handle wrapping the overshot partial packet at the end. */
static void wrap_last_packet(const SceAtracIdInfo *info)
{
	/* This logic is similar to stream_info. */
	const int to_end = round_down(info->bufferByte - info->streamOff, info->sampleSize);
	const int rest   = info->bufferByte - info->streamOff - to_end;

	/* There's space left without wrapping.
	 * In this case, seems we need to zero some bytes. In one test, this seems to be 336.
	 * Maybe there's a logical bug and the copy happens even when not needed, it's just that it'll
	 * copy zeroes. Either way, let's just copy some bytes to make our sanity check hexdump pass. */
	if (info->streamDataByte < to_end)
		MemsetGuest(info->buffer, 0, 128);
	else if (rest)
		MemcpyGuest(info->buffer, info->buffer + info->streamOff + to_end, rest);
}

static int set_data(atrac_t *base, const atrac_track_t *track, const atrac_source_t *source)
{
	atrac2_t *a          = (atrac2_t *)base;
	SceAtracIdInfo *info = info_of(base);
	/* Turns out that games can abuse the buffer size, so we can't verify that it's a valid length. */
	const u32 read_size  = ClampValidSizeAt(source->buffer, source->read_size);
	atrac_info_t parsed;
	int result;

	if (read_size != source->read_size)
		WARN_LOG(LOG_Atrac, "Bad buffer range %08x+%08x - clamping to mapped size.", source->buffer, source->read_size);
	/* What the first parser took is at an address. */
	if (source->aa3)
		result = atrac_parse_aa3(GetPointerUnchecked(source->buffer), read_size, source->file_size, &parsed);
	else
		result = atrac_parse_riff(GetPointerUnchecked(source->buffer), read_size, &parsed);
	if (result >= 0)
		result = init_context(context_of(base), &parsed, source, read_size);
	if (result < 0)
	{
		ERROR_LOG(LOG_Atrac, "Setting data failed with %08x", result);
		return result;
	}

	a->joint_stereo    = track->joint_stereo != 0;
	base->out_channels = source->out_channels;
	atrac_open_decoder(base, info->codec, info->sampleSize, info->numChan, a->joint_stereo);
	INFO_LOG(LOG_Atrac, "sampleSize: %d buffer: %08x bufferByte: %d firstValidSample: %d endSample: %d loopStart: %d loopEnd: %d",
		info->sampleSize, info->buffer, info->bufferByte, info->firstValidSample, info->endSample, info->loopStart, info->loopEnd);
	INFO_LOG(LOG_Atrac, "dataOff: %d curFileOff: %d streamOff: %d streamDataByte: %d fileDataEnd: %d decodePos: %d numSkipFrames: %d channels: %d",
		info->dataOff, info->curFileOff, info->streamOff, info->streamDataByte, info->fileDataEnd, info->decodePos, info->numSkipFrames, info->numChan);

	/* A bad frame was seen in Mui Mui house. Things go very wrong after this.. */
	base->skipped_frames = skip_frames(base, &result);
	if (result)
		ERROR_LOG(LOG_Atrac, "Skipping the first frames returned an error: %08x", result);
	if (is_streaming(info))
		wrap_last_packet(info);
	return result;
}

static void init_low_level(atrac_t *base, const Atrac3LowLevelParams *params, int codec)
{
	atrac2_t *a          = (atrac2_t *)base;
	SceAtracIdInfo *info = info_of(base);

	info->codec        = codec;
	info->numChan      = params->encodedChannels;
	info->sampleSize   = params->bytesPerFrame;
	info->dataOff      = 0;
	info->decodePos    = 0;
	info->state        = ATRAC_STATUS_LOW_LEVEL;
	base->out_channels = params->outputChannels;
	/* There's no track header here, so go by the bitrate. */
	a->joint_stereo    = IsAtrac3StreamJointStereo(codec, info->sampleSize, info->numChan);
	atrac_open_decoder(base, codec, info->sampleSize, info->numChan, a->joint_stereo);
}

/* Seeking */

static void get_reset_info(const SceAtracIdInfo *info, AtracResetBufferInfo *reset, int position)
{
	const int file_offset = file_offset_of(info, position);
	const int buffer_end  = round_down(info->bufferByte, info->sampleSize);
	/* Can't forget those skipped frames. */
	const int needed      = (frames_to_skip(info, position) + 1) * info->sampleSize;
	/* If everything is loaded, nothing needs to be read. */
	u32 address           = info->buffer;
	int writable          = 0;
	int minimum           = 0;
	int from              = 0;

	switch (info->state)
	{
	case ATRAC_STATUS_HALFWAY_BUFFER:
		/* Not too hard, we just ask to fill up the missing part of the buffer. */
		from     = info->dataOff + info->streamDataByte;
		address += from;
		writable = info->fileDataEnd - from;
		minimum  = max_int(0, info->dataOff + (position / atrac_frame_samples(info->codec) + 1) * info->sampleSize - from);
		break;
	case ATRAC_STATUS_STREAMED_WITHOUT_LOOP:
	case ATRAC_STATUS_STREAMED_LOOP_FROM_END:
		from     = file_offset;
		writable = min_int(info->fileDataEnd - from, buffer_end);
		minimum  = needed;
		break;
	case ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER:
	{
		/* As usual, with the second buffer, things get crazy complicated... */
		const int loop_end   = loop_end_offset(info);
		const int second_end = loop_end + round_down(info->secondBufferByte, info->sampleSize);

		if (file_offset < loop_end - 1)
		{
			from     = file_offset;
			writable = min_int(buffer_end, loop_end - from);
			minimum  = min_int(needed, loop_end - from);
		}
		else if (second_end - 1 <= file_offset)
		{
			from     = file_offset;
			writable = min_int(info->fileDataEnd - from, buffer_end);
			minimum  = needed;
		}
		else if (loop_end + (int)info->secondBufferByte < info->fileDataEnd)
		{
			from     = second_end;
			writable = min_int(info->fileDataEnd - from, buffer_end);
			minimum  = max_int(0, file_offset + needed - from);
		}
		break;
	}
	default:
		break;
	}

	reset->first.writePosPtr    = address;
	reset->first.writableBytes  = writable;
	reset->first.minWriteBytes  = minimum;
	reset->first.filePos        = from;
	/* Reset never needs a second buffer write, since the loop is in a fixed place.
	 * It seems like second.writePosPtr is always the same as the first buffer's pos, weirdly (doesn't make sense). */
	reset->second.writePosPtr   = info->buffer;
	reset->second.writableBytes = 0;
	reset->second.minWriteBytes = 0;
	reset->second.filePos       = 0;
}

/* The position of a sample of the track. */
static int check_position(const SceAtracIdInfo *info, int *position)
{
	if (info->state == ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER && info->secondBufferByte == 0)
		return SCE_ERROR_ATRAC_SECOND_BUFFER_NEEDED;
	*position = (int)((u32)*position + (u32)info->firstValidSample);
	return (u32)*position > (u32)info->endSample ? (int)SCE_ERROR_ATRAC_BAD_SAMPLE : 0;
}

/* Yes, if there are any frames to skip, they get skipped!
 * Even though this looks like a function that shouldn't change the state. */
static int reset_info(atrac_t *a, AtracResetBufferInfo *reset, int sample, bool *delay)
{
	int result = check_position(info_of(a), &sample);

	if (result)
		return result;
	get_reset_info(info_of(a), reset, sample);
	*delay = skip_frames(a, &result) > 0;
	return result;
}

static int reset_position(atrac_t *a, int position, int first_size, int second_size, bool *delay)
{
	SceAtracIdInfo *info = info_of(a);
	AtracResetBufferInfo reset;
	int result = check_position(info, &position);
	int loop_end, second_size_used;

	*delay = false;
	if (result)
		return result;
	/* Redo the same calculation as before, for input validation. */
	get_reset_info(info, &reset, position);
	if ((u32)first_size < reset.first.minWriteBytes || (u32)first_size > reset.first.writableBytes)
		return SCE_ERROR_ATRAC_BAD_FIRST_RESET_SIZE;
	if (second_size != 0)
		return SCE_ERROR_ATRAC_BAD_SECOND_RESET_SIZE;

	info->decodePos            = position;
	info->numSkipFrames        = frames_to_skip(info, position);
	info->loopNum              = 0;
	info->curFileOff           = file_offset_of(info, position);
	context_of(a)->codec.err   = 0x20b; /* wtf? testing shows it. */

	if (info->state == ATRAC_STATUS_HALFWAY_BUFFER)
	{
		info->streamDataByte += first_size;
		/* Buffer full, we can transition to a full buffer here, if all the bytes were written. Let's do it. */
		if (info->dataOff + info->streamDataByte >= info->fileDataEnd)
			info->state = ATRAC_STATUS_ALL_DATA_LOADED;
	}
	else if (is_streaming(info))
	{
		loop_end         = loop_end_offset(info);
		second_size_used = round_down(info->secondBufferByte, info->sampleSize);
		if (info->state != ATRAC_STATUS_STREAMED_LOOP_WITH_TRAILER || info->curFileOff < loop_end)
		{
			/* We just adopt the bytes that were written as our stream data, no math needed. */
			info->streamDataByte = first_size;
			info->curBuffer      = 0;
			info->streamOff      = 0;
		}
		/* As usual with the second buffer and trailer, things get tricky here. */
		else if (info->curFileOff < loop_end + second_size_used)
		{
			info->streamDataByte  = loop_end + second_size_used - info->curFileOff + first_size;
			info->curBuffer       = 1;
			info->secondStreamOff = info->curFileOff - loop_end;
		}
		else
		{
			info->streamDataByte = first_size;
			info->curBuffer      = 2;  /* Temporary value! Will immediately switch back to 0. */
			info->streamOff      = 0;
		}
	}

	*delay = skip_frames(a, &result) > 0;
	return result;
}

/* Asking about it */

static int set_loops(atrac_t *a, int loops)
{
	SceAtracIdInfo *info = info_of(a);

	/* File doesn't contain loop information, looping isn't allowed. */
	if (info->loopEnd <= 0)
		return SCE_ERROR_ATRAC_NO_LOOP_INFORMATION;
	/* Just override the current loop counter. */
	info->loopNum = loops;
	return 0;
}

static int sound_sample(atrac_t *a, int *end, int *loop_start, int *loop_end)
{
	const SceAtracIdInfo *info = info_of(a);

	*end        = info->endSample - info->firstValidSample;
	*loop_start = info->loopEnd == 0 ? -1 : info->loopStart - info->firstValidSample;
	*loop_end   = info->loopEnd == 0 ? -1 : info->loopEnd - info->firstValidSample;
	return 0;
}

static void get_props(atrac_t *a, atrac_props_t *props)
{
	const SceAtracIdInfo *info = info_of(a);

	props->state       = info->state;
	props->codec       = info->codec;
	props->channels    = info->numChan;
	props->frame_bytes = info->sampleSize;
	props->loops       = info->loopNum;
	/* 1 if there is a loop, and we've got at least one to go or haven't passed the loop point. */
	props->loop_status = info->loopEnd != 0 && (info->loopNum != 0 || info->decodePos <= info->loopEnd);
	props->error       = context_of(a)->codec.err;
}

/* The game always has it. */
static void show_context(atrac_t *a, int id)
{
	(void)a;
	(void)id;
}

static void refresh(atrac_t *a)
{
	(void)a;
}

/* For SAS */

static void sas_start(atrac_t *base)
{
	atrac2_t *a                = (atrac2_t *)base;
	const SceAtracIdInfo *info = info_of(base);

	if (info->numChan != 1)
		WARN_LOG(LOG_Atrac, "Caller forgot to set channels to 1");
	if (info->state != ATRAC_STATUS_FOR_SCESAS)
		WARN_LOG(LOG_Atrac, "Caller forgot to set state to 0x10");
	a->sas.streaming = info->fileDataEnd > (s32)info->bufferByte;
	INFO_LOG(LOG_Atrac, "SasAtrac %sstreaming mode", a->sas.streaming ? "" : "non-");
}

/* Set the new buffer up to be adopted by the next call to decode that needs more data.
 * Note: Can't call this if the decoder isn't asking for another buffer to be queued. */
static int sas_add(atrac_t *a, u32 address, u32 size)
{
	SceAtracIdInfo *info = info_of(a);

	if (info->secondBuffer != 0xFFFFFFFF)
		return SCE_SAS_ERROR_ATRAC3_ALREADY_QUEUED;
	if (address == 0 && size == 0)
		WARN_LOG(LOG_Atrac, "Caller tries to send us a zero buffer. Something went wrong.");
	DEBUG_LOG(LOG_Atrac, "Second buffer updated to %08x, sz: %08x", address, size);
	info->secondBuffer     = address;
	info->secondBufferByte = size;
	return 0;
}

/* The next frame, which can be in two buffers: then it is put together in joined, of size bytes. NULL
 * if there is none, and then finish is set at the end.
 * Completely different streaming setup! */
static const u8 *next_sas_frame(atrac2_t *a, u8 *joined, u32 size, int *finish)
{
	SceAtracIdInfo *info  = info_of(&a->base);
	const int frame_bytes = info->sampleSize;
	const int current     = a->sas.current & 1;
	const int left        = a->sas.size[current] - a->sas.offset;
	const u32 address     = a->sas.buffer[current] + a->sas.offset;

	if (left >= frame_bytes)
	{
		a->sas.offset += frame_bytes;
		return IsValidRange(address, frame_bytes) ? GetPointerUnchecked(address) : NULL;
	}
	if (!a->sas.streaming)
		return NULL;

	/* TODO: Do we need special handling for the first buffer, since SetData will wrap around that packet? I think yes! */
	DEBUG_LOG(LOG_Atrac, "Streaming atrac through sas, and hit the end of buffer %d", current);
	*finish = 1;
	if ((u32)frame_bytes > size || left < 0)
	{
		ERROR_LOG(LOG_Atrac, "SAS packet too large for assembly buffer: %d", frame_bytes);
		return NULL;
	}
	if (a->sas.file_offset >= info->fileDataEnd)
	{
		DEBUG_LOG(LOG_Atrac, "Streaming and hit the file end.");
		return NULL;
	}
	/* Check that a new buffer actually exists */
	if (info->secondBuffer == a->sas.buffer[current])
	{
		ERROR_LOG(LOG_Atrac, "Can't enqueue the same buffer twice in a row!");
		return NULL;
	}
	if ((int)info->secondBuffer < 0)
	{
		ERROR_LOG(LOG_Atrac, "AtracSas streaming ran out of data, no secondbuffer pending");
		return NULL;
	}
	*finish = 0;

	/* Switch to the other buffer. */
	a->sas.current              = current ^ 1;
	a->sas.buffer[current ^ 1]  = info->secondBuffer;
	a->sas.size[current ^ 1]    = info->secondBufferByte;
	a->sas.file_offset         += info->secondBufferByte;
	a->sas.offset               = frame_bytes - left;

	/* If we'll reach the end during this buffer, set second buffer to 0, signaling that we don't need more data.
	 * Otherwise signal to the caller that we accept a new next buffer. */
	info->secondBuffer = a->sas.file_offset >= info->fileDataEnd ? 0 : 0xFFFFFFFF;
	DEBUG_LOG(LOG_Atrac, "Switching over to buffer %d, updating buffer to %08x, sz: %08x.", a->sas.current, info->secondBuffer, info->secondBufferByte);

	MemcpyFromGuest(joined, address, left);
	MemcpyFromGuest(joined + left, a->sas.buffer[current ^ 1], frame_bytes - left);
	return joined;
}

static void sas_decode(atrac_t *base, s16 *out, int *samples, int *finish)
{
	atrac2_t *a          = (atrac2_t *)base;
	SceAtracIdInfo *info = info_of(base);
	const u8 *frame;
	u8 joined[1000];
	int used;

	*samples = 0;
	/* First frame handling. Not sure if accurate. Set up the initial buffer as the current streaming buffer.
	 * Also works for the non-streaming case. */
	if (info->buffer)
	{
		a->sas.current     = 0;
		a->sas.buffer[0]   = info->buffer;
		a->sas.size[0]     = info->bufferByte - info->streamOff;  /* also equals info->streamDataByte */
		a->sas.offset      = 0;
		a->sas.file_offset = info->bufferByte;  /* Possibly should just set it to info->curFileOff */
		info->buffer       = 0;  /* yes, this happens. */
	}

	memset(joined, 0, sizeof(joined));
	frame = next_sas_frame(a, joined, sizeof(joined), finish);
	if (frame && !audio_decoder_decode_sas(&base->decoder, frame, info->sampleSize, &used, 1, out, samples))
		ERROR_LOG(LOG_Atrac, "SAS failed to decode a packet");
}

static void free_atrac(atrac_t *a)
{
	/* The context is freed by the HLE. */
	audio_decoder_close(&a->decoder);
	pool_free(a);
}

static void do_state(PointerWrap *p, atrac_t *base)
{
	atrac2_t *a   = (atrac2_t *)base;
	const int ver = state_section(p, "Atrac2", 1, 5);
	const SceAtracIdInfo *info;

	if (!ver)
		return;
	STATE_DO(p, base->out_channels);
	STATE_DO(p, base->context);
	/* Actually, now we also need to save sas state. I guess this could also be saved on the Sas side, but this is easier. */
	if (ver >= 2)
	{
		STATE_DO(p, a->sas.offset);
		STATE_DO(p, a->sas.buffer[0]);
	}
	/* Added support for streaming sas audio, need some more context state. */
	if (ver >= 3)
	{
		STATE_DO(p, a->sas.buffer[1]);
		STATE_DO(p, a->sas.size[0]);
		STATE_DO(p, a->sas.size[1]);
		STATE_DO(p, a->sas.streaming);
		STATE_DO(p, a->sas.current);
		STATE_DO(p, a->sas.file_offset);
	}
	if (ver >= 4)
		STATE_DO(p, a->joint_stereo);

	if (!IsValidRange(base->context, sizeof(SceAtracContext)))
	{
		state_fail(p);
		return;
	}
	if (state_loading(p))
	{
		info = info_of(base);
		if (ver < 4)
			a->joint_stereo = IsAtrac3StreamJointStereo(info->codec, info->sampleSize, info->numChan);
		if (info->state != ATRAC_STATUS_NO_DATA)
			atrac_open_decoder(base, info->codec, info->sampleSize, info->numChan, a->joint_stereo);
	}
	if (ver >= 5)
		audio_decoder_state(p, &base->decoder);
	state_section_end(p, "Atrac2");
}

static const atrac_ops_t ops = {
	2,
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

atrac_t *atrac2_new(u32 context, int codec)
{
	atrac2_t *a = (atrac2_t *)pool_alloc(sizeof(*a));

	if (!a)
		return NULL;
	a->base.ops          = &ops;
	a->base.out_channels = 2;
	a->base.context      = context;
	if (context)
	{
		/* First-time initialization. The rest is initialized with the data. */
		SceAtracIdInfo *info = info_of(&a->base);

		info->codec     = codec;
		info->state     = ATRAC_STATUS_NO_DATA;
		info->curBuffer = 0;
	}
	return &a->base;
}
