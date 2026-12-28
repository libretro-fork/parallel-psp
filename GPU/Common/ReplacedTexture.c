/* Copyright (c) 2016- PPSSPP Project.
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

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/Data/Format/PNGLoad.h"
#include "Common/Data/Format/ZIMLoad.h"
#include "Common/LogC.h"
#include "Common/Thread/Parking.h"
#include "Common/Thread/Workers.h"
#include "Core/Util/SafePath.h"
#include "GPU/Common/Ktx2.h"
#include "GPU/Common/ReplacedTexture.h"
#include "GPU/Common/TextureDecoderC.h"

#define FOURCC(a, b, c, d) ((u32)(a) | ((u32)(b) << 8) | ((u32)(c) << 16) | ((u32)(d) << 24))

/* The header of a DDS file, with its magic: the 32-bit values that matter */
#define DDS_HEADER_SIZE 128
#define DDS_HEIGHT      3
#define DDS_WIDTH       4
#define DDS_LEVELS      7
#define DDS_FLAGS       20
#define DDS_FOURCC      21
#define DDS_DXGI_FORMAT 32
#define DDS_DX10_SIZE   20     /* what comes after it for "DX10" */
#define DDPF_FOURCC     4

static u32 read_u32(const u8 *data, int index)
{
	u32 value;

	memcpy(&value, data + index * 4, sizeof(value));
	return value;
}

int replaced_block_size(replaced_format_t format)
{
	switch (format)
	{
	case REPLACED_RGBA8:
		return 0;
	case REPLACED_BC1:
	case REPLACED_ETC2:
		return 8;
	default:
		return 16;
	}
}

replacement_state_t replaced_texture_state(const replaced_texture_t *t)
{
	return (replacement_state_t)retro_atomic_load_acquire_int((retro_atomic_int_t *)&t->state);
}

static void set_state(replaced_texture_t *t, replacement_state_t state)
{
	retro_atomic_store_release_int(&t->state, (int)state);
}

static bool is_loading(const replaced_texture_t *t)
{
	return retro_atomic_load_acquire_int((retro_atomic_int_t *)&t->loading) != 0;
}

/* Of what is in the file, in blocks of 4x4 or pixels */
static size_t data_size(replaced_format_t format, int width, int height)
{
	const int block = replaced_block_size(format);

	return block ? (size_t)((width + 3) / 4) * ((height + 3) / 4) * block : (size_t)width * height * 4;
}

static void free_levels(replaced_texture_t *t)
{
	int i;

	for (i = 0; i < REPLACED_MAX_LEVELS; i++)
		free(t->levels[i].memory);
	memset(t->levels, 0, sizeof(t->levels));
	t->level_count = 0;
	t->format = REPLACED_RGBA8;
	t->solid = false;
}

/* memory is the texture's from here on, whatever happens. */
static bool add_level(replaced_texture_t *t, int width, int height, const u8 *data, size_t size, void *memory)
{
	replaced_level_t *level = &t->levels[t->level_count];

	if (t->level_count == REPLACED_MAX_LEVELS || width <= 0 || height <= 0)
	{
		free(memory);
		return false;
	}
	level->width = width;
	level->height = height;
	level->data = data;
	level->size = size;
	level->memory = memory;
	t->level_count++;
	return true;
}

static void check_alignment(int width, int height, const char *name)
{
	if ((width & 3) || (height & 3))
		WARN_LOG(LOG_TexReplacement, "Block compressed replacement texture '%s' not divisible by 4x4 (%dx%d). In D3D11 (only!) we will have to expand (potentially causing glitches).", name, width, height);
}

static bool load_ktx2(replaced_texture_t *t, const u8 *file, size_t size, const char *name)
{
	ktx2_t *ktx = ktx2_open(file, size);
	const unsigned gpu = t->gpu_formats;
	int count, i;

	if (!ktx)
	{
		WARN_LOG(LOG_TexReplacement, "Error reading the KTX file '%s'. Only basis/UASTC textures are supported in it.", name);
		return false;
	}
	t->solid = ktx2_is_etc1s(ktx);
	if (t->solid)
		t->format = (gpu & REPLACED_HAS_BC123) ? REPLACED_BC1 : (gpu & REPLACED_HAS_ETC2) ? REPLACED_ETC2 : REPLACED_RGBA8;
	else
		t->format = (gpu & REPLACED_HAS_BC7) ? REPLACED_BC7 : (gpu & REPLACED_HAS_ASTC) ? REPLACED_ASTC : REPLACED_RGBA8;
	/* A bit slow and takes a lot of memory, but better than nothing. */
	if (t->format == REPLACED_RGBA8)
		WARN_LOG(LOG_TexReplacement, "Replacement texture format not supported - transcoding to RGBA8888");

	count = MAX(1, MIN(ktx2_level_count(ktx), REPLACED_MAX_LEVELS));
	for (i = 0; i < count; i++)
	{
		int width = 0;
		int height = 0;
		const size_t bytes = ktx2_level_size(ktx, i, t->format, &width, &height);
		u8 *out = bytes ? (u8 *)malloc(bytes) : NULL;

		if (i == 0 && t->format != REPLACED_RGBA8)
			check_alignment(width, height, name);
		if (!out || !ktx2_decode(ktx, i, t->format, out, bytes))
		{
			WARN_LOG(LOG_TexReplacement, "Failed to transcode level %d of the KTX file: '%s'", i, name);
			free(out);
			ktx2_close(ktx);
			return false;
		}
		add_level(t, width, height, out, bytes, out);
	}
	ktx2_close(ktx);
	return true;
}

static bool dds_format(const u8 *file, size_t size, unsigned gpu, replaced_format_t *format)
{
	unsigned needs = REPLACED_HAS_BC123;

	if (!(read_u32(file, DDS_FLAGS) & DDPF_FOURCC))
	{
		ERROR_LOG(LOG_TexReplacement, "DDS non-fourCC format not supported.");
		return false;
	}
	switch (read_u32(file, DDS_FOURCC))
	{
	case FOURCC('D', 'X', 'T', '1'):
		*format = REPLACED_BC1;
		break;
	case FOURCC('D', 'X', 'T', '3'):
		*format = REPLACED_BC2;
		break;
	case FOURCC('D', 'X', 'T', '5'):
		*format = REPLACED_BC3;
		break;
	case FOURCC('D', 'X', '1', '0'):
		if (size < DDS_HEADER_SIZE + DDS_DX10_SIZE)
			return false;
		switch (read_u32(file, DDS_DXGI_FORMAT))
		{
		case 71:  /* DXGI_FORMAT_BC1_UNORM, and _SRGB */
		case 72:
			*format = REPLACED_BC1;
			break;
		case 74:
		case 75:
			*format = REPLACED_BC2;
			break;
		case 77:
		case 78:
			*format = REPLACED_BC3;
			break;
		case 98:
		case 99:
			*format = REPLACED_BC7;
			needs = REPLACED_HAS_BC7;
			break;
		default:
			WARN_LOG(LOG_TexReplacement, "DXGI pixel format %u not supported.", read_u32(file, DDS_DXGI_FORMAT));
			return false;
		}
		break;
	default:
		ERROR_LOG(LOG_TexReplacement, "DDS pixel format not supported.");
		return false;
	}
	if ((gpu & needs) != needs)
	{
		WARN_LOG(LOG_TexReplacement, "The GPU doesn't support the format of this DDS texture, skipping it");
		return false;
	}
	return true;
}

/* The levels stay where they are in the file, which is the first one's memory. */
static bool load_dds(replaced_texture_t *t, u8 *file, size_t size, const char *name)
{
	size_t at = DDS_HEADER_SIZE;
	int width, height, count, i;

	if (size < DDS_HEADER_SIZE || !dds_format(file, size, t->gpu_formats, &t->format))
	{
		free(file);
		return false;
	}
	if (read_u32(file, DDS_FOURCC) == FOURCC('D', 'X', '1', '0'))
		at += DDS_DX10_SIZE;
	width = (int)read_u32(file, DDS_WIDTH);
	height = (int)read_u32(file, DDS_HEIGHT);
	if (width <= 0 || height <= 0 || width > 32768 || height > 32768)
	{
		free(file);
		return false;
	}
	check_alignment(width, height, name);

	count = (int)MIN(read_u32(file, DDS_LEVELS), REPLACED_MAX_LEVELS);
	for (i = 0; i < MAX(count, 1); i++)
	{
		const size_t bytes = data_size(t->format, width, height);
		const size_t left = size - at;
		const u8 *data = file + at;
		void *memory = i == 0 ? file : NULL;

		if (left < bytes)
		{
			/* Cut short: the rest is black. */
			u8 *whole = (u8 *)calloc(1, bytes);

			WARN_LOG(LOG_TexReplacement, "DDS: Expected %d bytes, got %d", (int)bytes, (int)left);
			if (whole)
				memcpy(whole, data, left);
			free(memory);
			if (!whole)
				return i != 0;
			data = whole;
			memory = whole;
		}
		add_level(t, width, height, data, bytes, memory);
		if (left < bytes)
			break;
		at += bytes;
		width = MAX(width / 2, 1);
		height = MAX(height / 2, 1);
	}
	return true;
}

/* RGBA, of one level. What there is has to have the size that is expected of it. */
static bool add_pixels(replaced_texture_t *t, int width, int height, u8 *pixels)
{
	u32 mask = 0xFFFFFFFF;
	bool solid;

	CheckMask32((const u32 *)pixels, width * height, &mask);
	solid = (mask & 0xFF000000) == 0xFF000000;
	if (!solid || t->level_count == 0)
		t->solid = solid;
	return add_level(t, width, height, pixels, (size_t)width * height * 4, pixels);
}

static bool level_fits(const replaced_texture_t *t, int width, int height)
{
	const int level = t->level_count;
	int expected_width, expected_height;

	if (level == 0)
		return true;
	expected_width = MAX(1, t->levels[0].width >> level);
	expected_height = MAX(1, t->levels[0].height >> level);
	if (width == expected_width && height == expected_height)
		return true;
	WARN_LOG(LOG_TexReplacement, "Replacement mipmap invalid: size=%dx%d, expected=%dx%d (level %d)", width, height, expected_width, expected_height, level);
	return false;
}

static bool load_zim(replaced_texture_t *t, const u8 *file, size_t size)
{
	int width[ZIM_MAX_MIP_LEVELS];
	int height[ZIM_MAX_MIP_LEVELS];
	int flags;
	u8 *image[ZIM_MAX_MIP_LEVELS];

	if (size < 16 || (read_u32(file, 3) & ZIM_FORMAT_MASK) != ZIM_RGBA8888 || !level_fits(t, (int)read_u32(file, 1), (int)read_u32(file, 2)))
		return false;
	/* No tool has ever made one with more levels: only the first is used. */
	if (LoadZIMPtr(file, size, width, height, &flags, image) <= 0)
		return false;
	return add_pixels(t, width[0], height[0], image[0]);
}

static bool load_png(replaced_texture_t *t, const u8 *file, size_t size)
{
	int width = 0;
	int height = 0;
	u8 *pixels = NULL;

	if (size < sizeof(png_header_t) || !png_header_size((const png_header_t *)file, &width, &height) || !level_fits(t, width, height) ||
		!pngLoadPtr(file, size, &width, &height, &pixels, width, height))
		return false;
	return add_pixels(t, width, height, pixels);
}

typedef enum file_type
{
	IS_UNKNOWN,
	IS_ZIM,
	IS_PNG,
	IS_DDS,
	IS_KTX2
} file_type_t;

static file_type_t identify(const u8 *file, size_t size)
{
	if (size < 4)
		return IS_UNKNOWN;
	if (!memcmp(file, "ZIMG", 4))
		return IS_ZIM;
	if (!memcmp(file, "\x89PNG", 4))
		return IS_PNG;
	if (!memcmp(file, "DDS ", 4))
		return IS_DDS;
	if (!memcmp(file, "\xabKTX", 4))
		return IS_KTX2;
	return IS_UNKNOWN;
}

/* DDS and KTX2 files have all levels in them. The other types have a file for each. */
static void load_files(replaced_texture_t *t)
{
	const char *next = t->files;
	file_type_t type = IS_UNKNOWN;
	int i;

	for (i = 0; i < REPLACED_MAX_LEVELS && *next && *next != '|'; i++)
	{
		const char *end = strchr(next, '|');
		const size_t length = end ? (size_t)(end - next) : strlen(next);
		char name[1024];
		file_type_t this_type;
		size_t size = 0;
		u8 *file;
		bool ok;

		if (replaced_texture_state(t) == REPLACEMENT_CANCELLED || length >= sizeof(name))
			return;
		memcpy(name, next, length);
		name[length] = 0;
		next += length + (end != NULL);
		/* The ini was checked already. */
		if (path_has_parent(name, length))
			return;

		file = texture_pack_read(t->pack, name, &size);
		if (!file)
		{
			if (i == 0)
				INFO_LOG(LOG_TexReplacement, "Texture replacement file '%s' not found", name);
			return;
		}
		this_type = identify(file, size);
		if (i == 0)
			type = this_type;
		else if (type != this_type)
		{
			WARN_LOG(LOG_TexReplacement, "Replacement mipmap '%s' is another type of file than the first one. Stopping.", name);
			free(file);
			return;
		}

		switch (type)
		{
		case IS_DDS:
			ok = load_dds(t, file, size, name);
			file = NULL;
			break;
		case IS_KTX2:
			ok = load_ktx2(t, file, size, name);
			break;
		case IS_ZIM:
			ok = load_zim(t, file, size);
			break;
		case IS_PNG:
			ok = load_png(t, file, size);
			break;
		default:
			/* (.basis files are among these: basisu texture.png -uastc -ktx2 -mipmap) */
			ok = false;
			break;
		}
		free(file);
		if (!ok)
			WARN_LOG(LOG_TexReplacement, "Failed to load replacement texture '%s'", name);
		if (!ok || type == IS_DDS || type == IS_KTX2)
			return;
	}
}

static void load(void *arg)
{
	replaced_texture_t *t = (replaced_texture_t *)arg;
	int i;

	load_files(t);
	for (i = 0; i < t->level_count; i++)
	{
		replaced_level_t *level = &t->levels[i];

		level->full_width = (level->width * t->width) / t->used_width;
		level->full_height = (level->height * t->height) / t->used_height;
		level->full_size = (int)data_size(t->format, level->full_width, level->full_height);
	}
	set_state(t, t->level_count ? REPLACEMENT_ACTIVE : REPLACEMENT_NOT_FOUND);
	/* The last thing done with it: who waits may free it at once. */
	retro_atomic_store_release_int(&t->loading, 0);
	parking_notify(&t->loading);
}

bool replaced_texture_poll(replaced_texture_t *t, u32 frame)
{
	const replacement_state_t state = replaced_texture_state(t);

	if (state == REPLACEMENT_CANCELLED || state == REPLACEMENT_PENDING)
		return false;
	t->last_used = frame;
	if (state == REPLACEMENT_UNLOADED)
	{
		if (!t->pack)
			return false;
		set_state(t, REPLACEMENT_PENDING);
		retro_atomic_store_relaxed_int(&t->loading, 1);
		workers_wait_for_files(load, t);
	}
	return !is_loading(t);
}

size_t replaced_texture_total_size(const replaced_texture_t *t)
{
	size_t total = 0;
	int i;

	for (i = 0; i < t->level_count; i++)
		total += t->levels[i].size;
	return total;
}

void replaced_texture_purge(replaced_texture_t *t)
{
	if (replaced_texture_state(t) != REPLACEMENT_ACTIVE || is_loading(t))
		return;
	free_levels(t);
	set_state(t, REPLACEMENT_UNLOADED);
}

void replaced_texture_unload(replaced_texture_t *t)
{
	parking_wait_for_zero(&t->loading);
	free_levels(t);
	set_state(t, REPLACEMENT_UNLOADED);
	t->pack = NULL;
}

void replaced_texture_free(replaced_texture_t *t)
{
	if (!t)
		return;
	if (is_loading(t))
	{
		set_state(t, REPLACEMENT_CANCELLED);
		parking_wait_for_zero(&t->loading);
	}
	free_levels(t);
	free(t);
}

typedef struct copy_job
{
	u8 *out;
	const u8 *in;
	int pitch;
	size_t size;
	size_t padding;
} copy_job_t;

static void copy_rows(void *arg, int lower, int upper)
{
	const copy_job_t *job = (const copy_job_t *)arg;
	int y;

	for (y = lower; y < upper; y++)
	{
		u8 *out = job->out + (size_t)job->pitch * y;

		memcpy(out, job->in + job->size * y, job->size);
		memset(out + job->size, 0, job->padding);
	}
}

bool replaced_texture_copy(const replaced_texture_t *t, int index, u8 *out, int pitch)
{
	const replaced_level_t *level = &t->levels[index];
	const int block = replaced_block_size(t->format);
	copy_job_t job;
	int rows, full_rows;

	if (replaced_texture_state(t) != REPLACEMENT_ACTIVE || index >= t->level_count)
		return false;

	/* The rest of the game's texture is black. */
	job.out = out;
	job.in = level->data;
	job.pitch = pitch;
	if (block)
	{
		/* These have no pitch of their own. */
		job.size = (size_t)((level->width + 3) / 4) * block;
		job.pitch = (level->full_width + 3) / 4 * block;
		job.padding = job.pitch - job.size;
		rows = (level->height + 3) / 4;
		full_rows = (level->full_height + 3) / 4;
	}
	else
	{
		job.size = (size_t)level->width * 4;
		job.padding = (size_t)(level->full_width - level->width) * 4;
		rows = level->height;
		full_rows = level->full_height;
		if (job.pitch < (int)job.size)
		{
			ERROR_LOG(LOG_TexReplacement, "Replacement pitch=%d, but w=%d (level=%d) (too small)", pitch, level->width, index);
			return false;
		}
	}

	if (job.pitch == (int)job.size)
		parallel_memcpy(out, job.in, job.size * rows);
	else
		parallel_range(copy_rows, &job, 0, rows, 4);
	for (; rows < full_rows; rows++)
		memset(out + (size_t)job.pitch * rows, 0, job.size + job.padding);
	return true;
}
