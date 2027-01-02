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

#include <formats/video_hw_frame.h>

#include "Common/LogOnce.h"
#include "Core/HLE/sceSas.h"
#include "Core/HLE/sceVideocodec.h"
#include "Core/HW/TiledVideoSurface.h"
#include "Core/HW/VideoMemory.h"
#include "Core/MemMapC.h"

#define SURFACES 8

typedef struct
{
	gpu_video_t *video;     /* NULL: there is none */
	u32 buffers[8];
	int sizes[8];
	int width;
	int height;
	u32 age;
	bool me;
	bool pending;
	bool resolving;
} surface_t;

static surface_t surfaces[SURFACES];
static u32 next_age;
/* The planes of the last frame that was read back. Kept for the next one. */
static u8 *readback;
static size_t readback_size;

static bool overlaps(u32 a, u32 size, u32 b, u32 bytes)
{
	return size && bytes && (u64)a < (u64)b + bytes && (u64)b < (u64)a + size;
}

static bool in_use(const surface_t *s)
{
	return s->video && s->pending && (s->me || HasVideoMemoryOwner(s));
}

static bool matches(const surface_t *s, const u32 buffers[8], int width, int height)
{
	int i;

	if (!in_use(s) || s->width != width || s->height != height)
		return false;
	for (i = 0; i < 8; i++)
		if (s->buffers[i] != (s->me ? buffers[i] : video_memory_canonical(buffers[i])))
			return false;
	return true;
}

/* One of the eight buffers, from the packed planes. */
static void tile(const surface_t *s, int b, u8 *dest)
{
	const int chroma = b >= 4 ? 1 : 0;
	const int right  = b & 1;
	const int odd    = (b & 3) >> 1;
	const int width  = s->width >> chroma;
	const int height = s->height >> chroma;
	const int run    = chroma ? 8 : 16;
	int band, row, x;

	for (band = right ? run : 0; band < width; band += run * 2)
	{
		for (row = odd; row < height; row += 2)
		{
			const u8 *pixel = readback + ((size_t)(row << chroma) * s->width + ((size_t)band << chroma)) * 4;

			if (chroma)
			{
				for (x = 0; x < run; x++, pixel += 8, dest += 2)
				{
					dest[0] = pixel[1];
					dest[1] = pixel[2];
				}
			}
			else
			{
				for (x = 0; x < run; x++, pixel += 4)
					*dest++ = pixel[0];
			}
		}
	}
}

static bool materialize(void *owner)
{
	surface_t *s = (surface_t *)owner;
	size_t size;
	int b;

	if (!s->pending || s->resolving)
		return true;
	if (!s->video)
		return false;
	size = (size_t)s->width * s->height * 4;
	if (readback_size < size)
	{
		u8 *grown = (u8 *)realloc(readback, size);

		if (!grown)
			return false;
		readback      = grown;
		readback_size = size;
	}
	s->resolving = true;
	if (!gpu_video_read_planes(s->video, readback, s->width))
	{
		s->resolving = false;
		return false;
	}
	/* All guest components were unprotected together before entering this callback. */
	for (b = 0; b < 8; b++)
	{
		u8 *dest;

		if (!s->sizes[b])
			continue;
		dest = s->me ? MEGetPointerRange(s->buffers[b], s->sizes[b]) : GetPointerWriteUnchecked(s->buffers[b]);
		if (!dest)
		{
			s->resolving = false;
			return false;
		}
		tile(s, b, dest);
	}
	s->pending   = false;
	s->resolving = false;
	gpu_video_release(s->video);
	s->video = NULL;
	return true;
}

/* Lets go of those that are in memory, or that nothing can read anymore. */
static void collect(void)
{
	int i;

	for (i = 0; i < SURFACES; i++)
	{
		if (!surfaces[i].video || in_use(&surfaces[i]))
			continue;
		gpu_video_release(surfaces[i].video);
		surfaces[i].video = NULL;
	}
}

static bool resolve_surface(surface_t *s)
{
	return s->me ? materialize(s) : ResolveVideoMemoryOwner(s);
}

/* A free one, if need be by reading back the oldest. */
static surface_t *free_surface(void)
{
	surface_t *oldest = &surfaces[0];
	int i;

	collect();
	for (i = 0; i < SURFACES; i++)
	{
		if (!surfaces[i].video)
			return &surfaces[i];
		if ((s32)(surfaces[i].age - oldest->age) < 0)
			oldest = &surfaces[i];
	}
	if (!resolve_surface(oldest))
		return NULL;
	collect();
	return oldest->video ? NULL : oldest;
}

gpu_video_t *tiled_video_find(const u32 buffers[8], int width, int height)
{
	int i;

	for (i = 0; i < SURFACES; i++)
		if (matches(&surfaces[i], buffers, width, height))
			return surfaces[i].video;
	return NULL;
}

bool tiled_video_remember(gpu_video_t *video, const u32 buffers[8], int width, int height, bool me_memory)
{
	surface_t *s;
	int sizes[8];
	int i;

	if (!video || !CanDeferVideoMemory() || width <= 0 || height <= 0 || width > 1024 || height > 1024
			|| (width & 15) || (height & 15))
		return false;
	/* A mix may be using what is on the same pages. */
	__SasWaitForMix();
	VideocodecFrameBufferLayout(width, height, sizes, NULL);
	for (i = 0; i < 8; i++)
	{
		if (sizes[i] && !(me_memory ? MEIsValidRange(buffers[i], sizes[i])
				: IsRAMAddress(buffers[i]) && IsValidRange(buffers[i], sizes[i])))
			return false;
	}
	/* The source can also be the overwritten destination. */
	gpu_video_add_ref(video);
	for (i = 0; i < SURFACES; i++)
	{
		if (surfaces[i].me != me_memory || !matches(&surfaces[i], buffers, width, height))
			continue;
		if (!me_memory && !DiscardVideoMemoryOwner(&surfaces[i]))
		{
			gpu_video_release(video);
			return false;
		}
		surfaces[i].pending = false;
	}
	s = free_surface();
	if (!s)
	{
		gpu_video_release(video);
		return false;
	}
	s->video     = video;
	s->width     = width;
	s->height    = height;
	s->me        = me_memory;
	s->pending   = true;
	s->resolving = false;
	s->age       = next_age++;
	for (i = 0; i < 8; i++)
	{
		s->buffers[i] = me_memory ? buffers[i] : video_memory_canonical(buffers[i]);
		s->sizes[i]   = sizes[i];
	}
	if (me_memory)
		return true;
	for (i = 0; i < 8; i++)
	{
		if (sizes[i] && !TrackVideoMemory(buffers[i], sizes[i], s, materialize))
		{
			if (ResolveVideoMemoryOwner(s))
				materialize(s);
			return false;
		}
	}
	for (i = 0; i < 8; i++)
		if (sizes[i])
			gpu_memory_changed(buffers[i], sizes[i]);
	return true;
}

bool tiled_video_defer(avc_decoder_t *decoder, const u32 buffers[8], int width, int height)
{
	video_hw_frame_t frame;
	gpu_video_t *video;
	bool remembered;

	if (!gpu_video_supported() || !CanDeferVideoMemory())
	{
		INFO_LOG_ONCE(tiledvideoneeds, LOG_ME, "GPU surface prerequisites unavailable (import=%d, memory=%d)",
			gpu_video_supported(), CanDeferVideoMemory());
		return false;
	}
	if (!avc_decoder_export(decoder, &frame))
		return false;
	video = gpu_video_import(&frame);
	if (!video)
	{
		INFO_LOG_ONCE(tiledvideoimport, LOG_ME, "GPU surface import unavailable (api=%u, format=%u, views=%d)",
			frame.api, frame.pixfmt, frame.plane_views[0] != 0);
		video_hw_frame_abandon(&frame);
		return false;
	}
	remembered = tiled_video_remember(video, buffers, width, height, true);
	if (remembered)
		INFO_LOG_ONCE(tiledvideoactive, LOG_ME, "GPU-backed tiled video frames active (%dx%d)", width, height);
	gpu_video_release(video);
	return remembered;
}

bool tiled_video_resolve(u32 address, u32 size)
{
	int i, b;

	for (i = 0; i < SURFACES; i++)
	{
		surface_t *s = &surfaces[i];

		if (!s->video || !s->me || !s->pending || s->resolving)
			continue;
		for (b = 0; b < 8; b++)
		{
			if (overlaps(address, size, s->buffers[b], s->sizes[b]))
			{
				if (!materialize(s))
					return false;
				break;
			}
		}
	}
	return true;
}

bool tiled_video_resolve_all(void)
{
	int i;

	for (i = 0; i < SURFACES; i++)
		if (surfaces[i].video && surfaces[i].pending && !resolve_surface(&surfaces[i]))
			return false;
	collect();
	return true;
}

void tiled_video_discard(u32 address, u32 size)
{
	int i;

	for (i = 0; i < SURFACES; i++)
	{
		surface_t *s = &surfaces[i];

		if (s->video && s->me && s->pending && address <= s->buffers[0]
				&& (u64)address + size >= (u64)s->buffers[7] + s->sizes[7])
			s->pending = false;
	}
	collect();
}

void tiled_video_clear(void)
{
	int i;

	if (!tiled_video_resolve_all())
	{
		ERROR_LOG(LOG_ME, "Could not preserve tiled video during context teardown");
		for (i = 0; i < SURFACES; i++)
			if (surfaces[i].video && !surfaces[i].me)
				DiscardVideoMemoryOwner(&surfaces[i]);
	}
	/* No texture or protected-page callback may outlive its graphics context. */
	for (i = 0; i < SURFACES; i++)
	{
		if (surfaces[i].video)
			gpu_video_release(surfaces[i].video);
		surfaces[i].video = NULL;
	}
	free(readback);
	readback      = NULL;
	readback_size = 0;
}
