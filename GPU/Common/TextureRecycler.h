/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* A texture cache drops a texture when its contents or palette change and builds another the same size: every frame, for
 * a game that animates a palette or rewrites a texture, with the old ones dropped in bursts of hundreds when the cache
 * decimates. This holds the device objects of dropped textures for a while, so the next texture that matches one is
 * uploaded into it and no image, view or memory is made on the draw path.
 *
 * An upload runs ahead of the draws of the frame it is recorded in, so an object dropped in the current frame, which a
 * draw of this frame may still sample, is not handed out until the next. The holder is bounded in count, in bytes and in
 * age. Used from the GE thread only. */

#pragma once

#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

enum
{
	TEXTURE_RECYCLER_COUNT = 512,
	TEXTURE_RECYCLER_FRAMES = 600,
	TEXTURE_RECYCLER_BYTES = 32 * 1024 * 1024
};

typedef struct texture_recycler
{
	/* What becomes of those that it doesn't keep */
	void (*destroy)(void *user, void *texture);
	void *user;
	struct
	{
		void *texture;
		int frame;              /* it was dropped in */
		int bytes;
	} items[TEXTURE_RECYCLER_COUNT];
	int count;
	int bytes;
	int frame;
	/* How many textures asked for a held object so far, and how many got one */
	int asked;
	int taken;
} texture_recycler_t;

/* From zeros, but for destroy and user. Once per host frame: lets go of what is too old. */
void texture_recycler_next_frame(texture_recycler_t *r);
/* Takes the texture. Those that must make room, and it itself if it can't be kept, are destroyed. */
void texture_recycler_put(texture_recycler_t *r, void *texture, int bytes);
/* The first held object that matches and was not dropped in this frame, or NULL */
void *texture_recycler_take(texture_recycler_t *r, bool (*matches)(const void *wanted, const void *texture), const void *wanted);
void texture_recycler_drop_all(texture_recycler_t *r);

#ifdef __cplusplus
}
#endif
