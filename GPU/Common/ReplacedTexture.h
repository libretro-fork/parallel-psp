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

/* A texture of a texture pack, in place of one of a game's. */

#pragma once

#include <stddef.h>
#include <boolean.h>
#include <retro_atomic.h>

#include "Common/CommonTypes.h"
#include "GPU/Common/TexturePack.h"

typedef enum replaced_format
{
	REPLACED_RGBA8,
	/* These have blocks of 4x4. */
	REPLACED_BC1,
	REPLACED_BC2,
	REPLACED_BC3,
	REPLACED_BC7,
	REPLACED_ETC2,  /* without alpha */
	REPLACED_ASTC
} replaced_format_t;

/* What the GPU can do */
#define REPLACED_HAS_BC123 1
#define REPLACED_HAS_BC7   2
#define REPLACED_HAS_ETC2  4
#define REPLACED_HAS_ASTC  8

typedef enum replacement_state
{
	REPLACEMENT_UNLOADED,
	REPLACEMENT_PENDING,
	REPLACEMENT_NOT_FOUND,  /* or it can't be loaded */
	REPLACEMENT_ACTIVE,
	REPLACEMENT_CANCELLED
} replacement_state_t;

/* The PSP has 8 at most. */
#define REPLACED_MAX_LEVELS 12

typedef struct replaced_level
{
	/* Of what is in the file */
	int width;
	int height;
	/* That, with the padding that the game's texture has */
	int full_width;
	int full_height;
	int full_size;

	const u8 *data;
	size_t size;
	void *memory;  /* to be freed: it can be another level's that data is in */
} replaced_level_t;

typedef struct replaced_texture
{
	/* The loader publishes the rest with its last state, and nothing reads it before that. */
	retro_atomic_int_t state;
	retro_atomic_int_t loading;  /* a thread has it */

	replaced_level_t levels[REPLACED_MAX_LEVELS];
	int level_count;
	replaced_format_t format;
	bool solid;  /* no alpha in it */

	const texture_pack_t *pack;
	unsigned gpu_formats;
	u32 last_used;  /* a frame */

	/* The size of the game's texture, and of the part of it that is replaced */
	int width;
	int height;
	int used_width;
	int used_height;
	int filter;  /* TEX_FILTER_*, 0 if the pack doesn't say */

	u32 next;     /* for texture_replacer_t */
	char files[1];  /* of the levels, with a '|' after each. As long as it has to be. */
} replaced_texture_t;

#ifdef __cplusplus
extern "C" {
#endif

/* Bytes of a block, 0 without them */
int replaced_block_size(replaced_format_t format);

replacement_state_t replaced_texture_state(const replaced_texture_t *t);

/* Starts loading it if it isn't. True once that is over: it is active, or not found. */
bool replaced_texture_poll(replaced_texture_t *t, u32 frame);

/* These are for one that is active. */
bool replaced_texture_copy(const replaced_texture_t *t, int level, u8 *out, int pitch);
size_t replaced_texture_total_size(const replaced_texture_t *t);

/* Forgets the data. Not if it is loading. */
void replaced_texture_purge(replaced_texture_t *t);
/* Waits for the loader, and forgets the data and the pack. */
void replaced_texture_unload(replaced_texture_t *t);
/* The same, but the loader stops as soon as it can. */
void replaced_texture_free(replaced_texture_t *t);

#ifdef __cplusplus
}
#endif
