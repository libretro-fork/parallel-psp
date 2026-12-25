#include <string.h>

#include "Common/LogC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/sceAudiocodec.h"
#include "Core/Util/AtracTrack.h"

#define RIFF_CHUNK_MAGIC 0x46464952
#define RIFF_WAVE_MAGIC  0x45564157
#define FMT_CHUNK_MAGIC  0x20746D66
#define DATA_CHUNK_MAGIC 0x61746164
#define SMPL_CHUNK_MAGIC 0x6C706D73
#define FACT_CHUNK_MAGIC 0x74636166

#define WAVE_FORMAT_EXTENSIBLE 0xFFFE
#define WAVE_FORMAT_AT3        0x270

int atrac_frame_samples(int codec)
{
	return codec == PSP_CODEC_AT3PLUS ? ATRAC3PLUS_MAX_SAMPLES : ATRAC3_MAX_SAMPLES;
}

int atrac_skip_samples(int codec)
{
	return codec == PSP_CODEC_AT3PLUS ? 0x170 : 0x45;
}

int atrac_bitrate(int codec, int frame_bytes)
{
	const int bitrate = (int)((u32)frame_bytes * 352800) / 1000;

	return codec == PSP_CODEC_AT3PLUS ? ((bitrate >> 11) + 8) & ~0xF : (bitrate + 511) >> 10;
}

static u32 read16(const u8 *data)
{
	return data[0] | data[1] << 8;
}

static u32 read32(const u8 *data)
{
	return data[0] | data[1] << 8 | data[2] << 16 | (u32)data[3] << 24;
}

static int fail(const char **error, const char *text, int result)
{
	*error = text;
	return result;
}

static int analyze_fmt(const u8 *chunk, u32 size, atrac_track_t *track, const char **error)
{
	const u32 tag = read16(chunk);

	if (track->codec != 0)
		return fail(error, "multiple fmt chunks is not valid", SCE_ERROR_ATRAC_UNKNOWN_FORMAT);
	if (size < 32 || (tag == WAVE_FORMAT_EXTENSIBLE && size < 52))
		return fail(error, "fmt definition too small", SCE_ERROR_ATRAC_UNKNOWN_FORMAT);
	if (tag != WAVE_FORMAT_AT3 && tag != WAVE_FORMAT_EXTENSIBLE)
		return fail(error, "invalid fmt magic", SCE_ERROR_ATRAC_UNKNOWN_FORMAT);

	track->codec       = tag == WAVE_FORMAT_AT3 ? PSP_CODEC_AT3 : PSP_CODEC_AT3PLUS;
	track->channels    = (u16)read16(chunk + 2);
	track->bitrate     = read32(chunk + 8) * 8;
	track->frame_bytes = (u16)read16(chunk + 12);
	if (track->channels != 1 && track->channels != 2)
		return fail(error, "unsupported channel count", SCE_ERROR_ATRAC_UNKNOWN_FORMAT);
	if (read32(chunk + 4) != 44100)
		return fail(error, "unsupported sample rate", SCE_ERROR_ATRAC_UNKNOWN_FORMAT);
	if (track->frame_bytes == 0)
		return fail(error, "invalid bytes per frame", SCE_ERROR_ATRAC_UNKNOWN_FORMAT);
	if (tag == WAVE_FORMAT_AT3)
		track->joint_stereo = read16(chunk + 24);
	return 0;
}

static int analyze_smpl(const u8 *chunk, u32 size, atrac_track_t *track, const char **error)
{
	int loops;
	int i;

	if (size < 32)
		return fail(error, "smpl chunk too small", SCE_ERROR_ATRAC_UNKNOWN_FORMAT);
	loops = read32(chunk + 28);
	if (loops != 0 && size < 36 + 20)
		return fail(error, "smpl chunk too small for loop", SCE_ERROR_ATRAC_UNKNOWN_FORMAT);
	if (loops < 0 || (u32)loops > (size >= 36 ? (size - 36) / 24 : 0))
		return fail(error, "bad number of loops", SCE_ERROR_ATRAC_UNKNOWN_FORMAT);

	track->has_loop = loops > 0;
	for (i = 0; i < 6 && track->has_loop; i++)
		track->loop[i] = read32(chunk + 36 + i * 4);
	if (track->has_loop && track->loop[2] >= track->loop[3])
		return fail(error, "loop starts after it ends", SCE_ERROR_ATRAC_BAD_CODEC_PARAMS);
	return 0;
}

static void clear_track(atrac_track_t *track)
{
	memset(track, 0, sizeof(*track));
	track->bitrate    = 64;
	track->channels   = 2;
	track->end_sample = -1;
	track->loop_start = -1;
	track->loop_end   = -1;
}

int atrac_analyze_riff(const u8 *data, u32 size, u32 mapped, atrac_track_t *track, const char **error)
{
	bool found    = false;
	u32 data_size = 0;
	int adjust    = 0;
	u32 offset    = 8;
	u32 limit;
	int skip;

	*error = "";
	clear_track(track);
	/* 72 is about the size of the minimum required data to even be valid. */
	if (size < 72)
		return SCE_ERROR_ATRAC_SIZE_TOO_SMALL;
	/* If the pointer is bad, let's try to survive, although I'm pretty sure that on a real PSP,
	 * we crash here. */
	if (!data)
		return SCE_KERNEL_ERROR_INVALID_POINTER;

	/* TODO: Validate stuff more. */
	if (read32(data) != RIFF_CHUNK_MAGIC)
		return fail(error, "Couldn't find RIFF header", SCE_ERROR_ATRAC_UNKNOWN_FORMAT);
	while (read32(data + offset) != RIFF_WAVE_MAGIC)
	{
		/* Get the size preceding the magic. */
		const u32 chunk = read32(data + offset - 4);

		/* Rounded up to the nearest 2, and with room for the next one. */
		if (chunk > 0x7FFFFFFF || (u64)offset + chunk + (chunk & 1) + 12 > size)
			return fail(error, "too small for WAVE chunk", SCE_ERROR_ATRAC_SIZE_TOO_SMALL);
		offset += chunk + (chunk & 1);
		if (read32(data + offset) != RIFF_CHUNK_MAGIC)
			return fail(error, "RIFF chunk did not contain WAVE", SCE_ERROR_ATRAC_UNKNOWN_FORMAT);
		offset += 8;
	}
	offset += 4;
	if (offset != 12)
		WARN_LOG(LOG_ME, "RIFF chunk at offset: %d", offset);

	/* RIFF size excluding chunk header. */
	track->file_size = read32(data + offset - 8) + 8;

	/* Even if the RIFF size is too low, it may simply be incorrect.  This works on real firmware.
	 * It's ok for the DATA chunk to be larger than RAM as it will get streamed in in a looping fashion,
	 * but all that is read here has to be there. */
	limit = track->file_size > size ? track->file_size : size;
	if (limit > mapped)
		limit = mapped;

	while (limit >= offset + 8 && !found)
	{
		const u32 magic = read32(data + offset);
		u32 chunk_size  = read32(data + offset + 4);
		const u8 *chunk;
		int result = 0;

		/* Account for odd sized chunks. */
		if (chunk_size & 1)
			WARN_LOG(LOG_ME, "RIFF chunk had uneven size");
		chunk_size += chunk_size & 1;
		offset     += 8;
		chunk       = data + offset;
		if (chunk_size > limit - offset && magic != DATA_CHUNK_MAGIC)
		{
			ERROR_LOG(LOG_Atrac, "Chunk size %d exceeds available data and is not DATA", chunk_size);
			break;
		}
		switch (magic)
		{
		case FMT_CHUNK_MAGIC:
			if (chunk_size < 2)
				result = fail(error, "fmt definition too small", SCE_ERROR_ATRAC_UNKNOWN_FORMAT);
			else
				result = analyze_fmt(chunk, chunk_size, track, error);
			break;
		case FACT_CHUNK_MAGIC:
			if (chunk_size >= 4)
				track->end_sample = read32(chunk);
			if (chunk_size >= 8)
				track->first_sample = read32(chunk + 4);
			/* Works, but why? */
			if (chunk_size >= 12)
				adjust = track->first_sample - read32(chunk + 8);
			break;
		case SMPL_CHUNK_MAGIC:
			result = analyze_smpl(chunk, chunk_size, track, error);
			break;
		case DATA_CHUNK_MAGIC:
			found              = true;
			track->data_offset = offset;
			data_size          = chunk_size;
			if (track->file_size < offset + chunk_size)
			{
				WARN_LOG(LOG_ME, "Atrac data chunk extends beyond riff chunk");
				track->file_size = offset + chunk_size;
			}
			break;
		}
		if (result)
			return result;
		offset += chunk_size;
	}

	if (track->codec == 0)
		return fail(error, "Could not detect codec", SCE_ERROR_ATRAC_UNKNOWN_FORMAT);
	if (!found)
		return fail(error, "No data chunk found", SCE_ERROR_ATRAC_SIZE_TOO_SMALL);

	skip = atrac_skip_samples(track->codec);
	if (track->has_loop)
	{
		track->loop_start = track->loop[2] + skip + adjust;
		track->loop_end   = track->loop[3] + skip + adjust;
	}
	/* if there is no correct endsample, try to guess it */
	if (track->end_sample <= 0)
		track->end_sample = (data_size / track->frame_bytes) * atrac_frame_samples(track->codec) - skip - track->first_sample;
	track->end_sample--;
	if (track->loop_end != -1 && track->loop_end > track->end_sample + skip + track->first_sample)
		return fail(error, "loop after end of data", SCE_ERROR_ATRAC_BAD_CODEC_PARAMS);
	return 0;
}

int atrac_analyze_aa3(const u8 *data, u32 size, u32 file_size, atrac_track_t *track, const char **error)
{
	/* Based on FFmpeg's code. */
	static const u32 rates[8] = { 32000, 44100, 48000, 88200, 96000, 0, 0, 0 };
	u32 tag_size, params, rate;

	*error = "";
	clear_track(track);
	/* TODO: Make sure this validation is correct, more testing. */
	if (size < 10)
		return SCE_ERROR_ATRAC_AA3_SIZE_TOO_SMALL;
	/* If the pointer is bad, let's try to survive, although I'm pretty sure that on a real PSP,
	 * we crash here. */
	if (!data)
		return SCE_KERNEL_ERROR_INVALID_POINTER;
	if (memcmp(data, "ea3", 3))
		return SCE_ERROR_ATRAC_AA3_INVALID_DATA;

	/* It starts with an id3 header (replaced with ea3.)  This is the size. The EA3 header comes after
	 * it, and is looked at up to its byte 35. */
	tag_size = data[9] | (data[8] << 7) | (data[7] << 14) | (data[6] << 21);
	if (size < tag_size + 46)
		return SCE_ERROR_ATRAC_AA3_SIZE_TOO_SMALL;
	data += 10 + tag_size;
	if (memcmp(data, "EA3", 3))
		return fail(error, "Invalid EA3 magic bytes", SCE_ERROR_ATRAC_AA3_INVALID_DATA);

	params = data[33] | (data[34] << 8) | (data[35] << 16);
	rate   = rates[(params >> 13) & 7];
	switch (data[32])
	{
	case 0:
		track->codec        = PSP_CODEC_AT3;
		track->frame_bytes  = (params & 0x03FF) * 8;
		track->bitrate      = rate * track->frame_bytes * 8 / 1024;
		track->channels     = 2;
		track->joint_stereo = (params >> 17) & 1;
		break;
	case 1:
		track->codec       = PSP_CODEC_AT3PLUS;
		track->frame_bytes = (params & 0x03FF) * 8 + 8;
		track->bitrate     = rate * track->frame_bytes * 8 / 2048;
		track->channels    = (params >> 10) & 7;
		break;
	default:
		return fail(error, "unsupported codec type", SCE_ERROR_ATRAC_AA3_INVALID_DATA);
	}
	if (track->frame_bytes == 0)
		return fail(error, "invalid bytes per frame", SCE_ERROR_ATRAC_AA3_INVALID_DATA);

	track->file_size   = file_size;
	track->data_offset = 10 + tag_size + 96;
	track->end_sample  = ((file_size - track->data_offset) / track->frame_bytes) * atrac_frame_samples(track->codec) - 1;
	return 0;
}

/* The fmt chunk. Returns the codec, or an error. */
static int parse_fmt(const u8 *chunk, int size, atrac_info_t *info)
{
	static const u8 guid[16] = {
		0xBF, 0xAA, 0x23, 0xE9, 0x58, 0xCB, 0x71, 0x44,
		0xA1, 0x19, 0xFF, 0xFA, 0x01, 0xE4, 0xCE, 0x62
	};
	u32 tag;

	if (size < 0x20)
		return SCE_ERROR_ATRAC_UNKNOWN_FORMAT;
	tag               = read16(chunk);
	info->channels    = (u16)read16(chunk + 2);
	info->frame_bytes = (u16)read16(chunk + 12);
	/* Only stereo and mono are supported, and a single sample rate. */
	if ((info->channels != 1 && info->channels != 2) || read32(chunk + 4) != 44100 || info->frame_bytes == 0)
		return SCE_ERROR_ATRAC_UNKNOWN_FORMAT;

	if (tag == WAVE_FORMAT_AT3)
	{
		/* The joint stereo flag is there twice. Don't know what the last is, but it seems to be always 1. */
		if (read16(chunk + 18) != 1 || read16(chunk + 24) != read16(chunk + 26) || read32(chunk + 28) != 1)
			return SCE_ERROR_ATRAC_UNKNOWN_FORMAT;
		info->format1 = chunk[24];
		info->format2 = chunk[25];
		return PSP_CODEC_AT3;
	}
	/* Atrac3+, probably. */
	if (tag != WAVE_FORMAT_EXTENSIBLE || size < 0x34 || memcmp(chunk + 24, guid, sizeof(guid)))
		return SCE_ERROR_ATRAC_UNKNOWN_FORMAT;
	info->format1 = chunk[42];
	info->format2 = chunk[43];
	/* The channels are in there too, with a sign. */
	if ((info->format1 & 0x10) || ((info->format1 >> 2) & 7) != info->channels)
		return SCE_ERROR_ATRAC_UNKNOWN_FORMAT;
	return PSP_CODEC_AT3PLUS;
}

int atrac_parse_riff(const u8 *data, u32 size, atrac_info_t *info)
{
	int codec     = 0;
	bool modified = false;
	u32 offset    = 0;

	memset(info, 0, sizeof(*info));
	info->loop_start = 0xFFFFFFFF;
	info->loop_end   = 0xFFFFFFFF;

	/* Scan RIFF chunks for the RIFFWAVE header. Normally we find this immediately. */
	for (;;)
	{
		u32 block;

		if (offset + 0xC >= size)
			return SCE_ERROR_ATRAC_SIZE_TOO_SMALL;
		if (read32(data + offset) != RIFF_CHUNK_MAGIC)
			return SCE_ERROR_ATRAC_UNKNOWN_FORMAT;
		block   = (read32(data + offset + 4) + 1) & ~1;
		offset += 0xC;
		if (read32(data + offset - 4) == RIFF_WAVE_MAGIC)
			break;
		if (block < 4 || (u64)offset + block - 4 > size)
		{
			ERROR_LOG(LOG_Atrac, "Invalid RIFF block size %d at offset %d: less than 4 or exceeds data length (%d)", block, offset, size);
			return SCE_ERROR_ATRAC_SIZE_TOO_SMALL;
		}
		offset += block - 4;
	}

	/* Now that we have the header, loop through the rest of the chunks. */
	for (;;)
	{
		const u8 *chunk;
		u32 id;
		u32 chunk_size;

		if (offset + 8 >= size)
			return SCE_ERROR_ATRAC_SIZE_TOO_SMALL;
		id         = read32(data + offset);
		chunk_size = (read32(data + offset + 4) + 1) & ~1;
		offset    += 8;
		chunk      = data + offset;
		/* We allow the data chunk to be bigger than what is there, as we may not have read the whole file. */
		if (chunk_size > size - offset && id != DATA_CHUNK_MAGIC)
			return SCE_ERROR_ATRAC_SIZE_TOO_SMALL;

		switch (id)
		{
		case DATA_CHUNK_MAGIC:
			/* This should be the last chunk we find, it lasts to the end of the file.
			 * I guess another order is possible, but not if streaming. */
			info->data_size   = chunk_size;
			info->data_offset = offset;
			if (!info->first_sample)
			{
				INFO_LOG(LOG_Atrac, "DATA chunk found at offset %d with size %d", offset, chunk_size);
				info->first_sample = codec == PSP_CODEC_AT3 ? 0x400 : 0x800;
			}
			if (modified && codec == PSP_CODEC_AT3PLUS)
			{
				info->first_sample -= 0xb8;
				if (info->loop_end != 0xFFFFFFFF)
				{
					info->loop_end   -= 0xb8;
					info->loop_start -= 0xb8;
				}
			}
			return codec ? codec : (int)SCE_ERROR_ATRAC_UNKNOWN_FORMAT;
		case FMT_CHUNK_MAGIC:
			/* Dual FMT chunks are not valid. */
			codec = codec ? (int)SCE_ERROR_ATRAC_UNKNOWN_FORMAT : parse_fmt(chunk, chunk_size, info);
			if (codec < 0)
				return codec;
			break;
		case SMPL_CHUNK_MAGIC:
			if ((int)info->loop_start >= 0)
				break;
			if (chunk_size < 0x20)
				return SCE_ERROR_ATRAC_UNKNOWN_FORMAT;
			if (read32(chunk + 0x1c) == 0)
				break;
			if (chunk_size < 0x34)
				return SCE_ERROR_ATRAC_SIZE_TOO_SMALL;
			info->loop_start = read32(chunk + 0x2c);
			info->loop_end   = read32(chunk + 0x30);
			if (info->loop_end <= info->loop_start)
				return SCE_ERROR_ATRAC_BAD_CODEC_PARAMS;
			break;
		case FACT_CHUNK_MAGIC:
			if (chunk_size < 4)
				return SCE_ERROR_ATRAC_UNKNOWN_FORMAT;
			info->end_sample = read32(chunk);
			if (chunk_size == 8)
				info->first_sample = read32(chunk + 4);
			else if (chunk_size >= 12)
			{
				info->first_sample = read32(chunk + 8);
				modified           = true;
			}
			break;
		default:
			INFO_LOG(LOG_Atrac, "Skipping unknown block ID %08x at offset %d with size %d", id, offset - 8, chunk_size);
			break;
		}
		offset += chunk_size;
	}
}

static u32 read32_big(const u8 *data)
{
	return (u32)data[0] << 24 | data[1] << 16 | data[2] << 8 | data[3];
}

int atrac_parse_aa3(const u8 *data, u32 size, u32 file_size, atrac_info_t *info)
{
	u32 offset = 0;
	const u8 *header;
	u32 params;

	memset(info, 0, sizeof(*info));
	if (size < 10)
		return SCE_ERROR_ATRAC_AA3_SIZE_TOO_SMALL;
	/* Might be that the file just starts with the EA3 header. */
	if (!memcmp(data, "ea3", 3) || !memcmp(data, "ID3", 3))
	{
		if (data[3] != 3 || data[4] != 0)
			return SCE_ERROR_ATRAC_AA3_OTHER_FAILURE;
		/* 7 bits in each */
		offset = 10 + ((data[6] & 0x7F) << 21 | (data[7] & 0x7F) << 14 | (data[8] & 0x7F) << 7 | (data[9] & 0x7F));
		if (offset >= size)
			return SCE_ERROR_ATRAC_AA3_SIZE_TOO_SMALL;
		if (data[offset] == 0)
			offset += 0x10;
	}

	if (offset + 0x24 > size)
		return SCE_ERROR_ATRAC_AA3_SIZE_TOO_SMALL;
	header = data + offset;
	if (memcmp(header, "EA3", 3) || header[6] != 0xFF || header[7] != 0xFF || header[32] > 1)
		return SCE_ERROR_ATRAC_AA3_INVALID_DATA;
	params            = read32_big(header + 32);
	info->data_offset = offset + (header[4] << 8 | header[5]);
	info->data_size   = file_size - info->data_offset;
	info->loop_start  = 0xFFFFFFFF;
	info->loop_end    = 0xFFFFFFFF;
	info->channels    = 2;
	if ((params & 0xe000) != 0x2000)
		return SCE_ERROR_ATRAC_AA3_BAD_CODEC_PARAMS;
	if (header[32] == 0)
	{
		info->first_sample = 0x400;
		info->frame_bytes  = (u16)((params & 0x3ff) << 3);
		info->format1      = (params & 0x20000) != 0;
		return PSP_CODEC_AT3;
	}
	if ((params & 0x1c00) != 0x800)
		return SCE_ERROR_ATRAC_AA3_BAD_CODEC_PARAMS;
	info->first_sample = 0x800;
	info->frame_bytes  = (u16)((params & 0x3ff) * 8 + 8);
	info->format1      = (u8)(((params >> 8) & 0x3) | 0x28);
	info->format2      = params & 0xFF;
	return PSP_CODEC_AT3PLUS;
}
