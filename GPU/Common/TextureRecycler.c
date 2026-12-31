/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

#include <retro_posix_source.h>

#include <stddef.h>

#include "GPU/Common/TextureRecycler.h"

static void *take_out(texture_recycler_t *r, int i)
{
	void *texture = r->items[i].texture;

	r->bytes -= r->items[i].bytes;
	r->items[i] = r->items[--r->count];
	return texture;
}

static void drop(texture_recycler_t *r, int i)
{
	r->destroy(r->user, take_out(r, i));
}

static void drop_older(texture_recycler_t *r, int frame)
{
	int i = 0;

	while (i < r->count)
		if (r->items[i].frame < frame)
			drop(r, i);
		else
			i++;
}

void texture_recycler_next_frame(texture_recycler_t *r)
{
	r->frame++;
	drop_older(r, r->frame - TEXTURE_RECYCLER_FRAMES);
}

void texture_recycler_drop_all(texture_recycler_t *r)
{
	drop_older(r, r->frame + 1);
}

void texture_recycler_put(texture_recycler_t *r, void *texture, int bytes)
{
	if (bytes > TEXTURE_RECYCLER_BYTES)
	{
		r->destroy(r->user, texture);
		return;
	}
	while (r->count == TEXTURE_RECYCLER_COUNT || (r->count > 0 && r->bytes + bytes > TEXTURE_RECYCLER_BYTES))
	{
		int oldest = 0;
		int i;

		for (i = 1; i < r->count; i++)
			if (r->items[i].frame < r->items[oldest].frame)
				oldest = i;
		drop(r, oldest);
	}
	r->items[r->count].texture = texture;
	r->items[r->count].frame = r->frame;
	r->items[r->count].bytes = bytes;
	r->count++;
	r->bytes += bytes;
}

void *texture_recycler_take(texture_recycler_t *r, bool (*matches)(const void *wanted, const void *texture), const void *wanted)
{
	int i;

	r->asked++;
	for (i = 0; i < r->count; i++)
	{
		if (r->items[i].frame != r->frame && matches(wanted, r->items[i].texture))
		{
			r->taken++;
			return take_out(r, i);
		}
	}
	return NULL;
}
