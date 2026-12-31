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

#pragma once

/* Draws the picture into what goes to the frontend */

#include "Common/GPU/thin3d.h"
#include "GPU/Common/DisplayRect.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Of presentation_prepare(), as bits. It filters without PRESENT_NEAREST. */
enum {
	PRESENT_NEAREST = 1,
	PRESENT_RB_SWIZZLE = 2,
	PRESENT_FLIPPED = 4,   /* Y goes up in the backbuffer. */
	PRESENT_PILLARBOX = 8  /* narrower, for the stretch of Darkstalkers */
};

typedef struct presentation_vertex {
	float x;
	float y;
	float z;
	float u;
	float v;
	u32 rgba;
} presentation_vertex_t;

typedef struct presentation {
	DrawContext *draw;
	DrawPipeline *pipeline;
	DrawPipeline *pipeline_rb;
	DrawSampler *nearest;
	DrawSampler *linear;

	/* One of them, or none: then it is blank. */
	DrawTexture *texture;
	DrawFramebuffer *framebuffer;

	presentation_vertex_t vertices[4];
	int flags;
	int width;   /* of the output */
	int height;
	bool presented;  /* in this frame */
} presentation_t;

/* draw is NULL when the device is lost: everything goes. */
void presentation_set_device(presentation_t *p, DrawContext *draw);

/* One of these is to be called for each frame. */
void presentation_source_blank(presentation_t *p);
void presentation_source_texture(presentation_t *p, DrawTexture *texture);
void presentation_source_framebuffer(presentation_t *p, DrawFramebuffer *framebuffer);

/* The part of the source that is shown */
void presentation_prepare(presentation_t *p, int flags, float u0, float v0, float u1, float v1);
/* To the target that is bound */
void presentation_copy_to_output(presentation_t *p);

/* What the settings ask for */
void presentation_render_size(int *width, int *height, int *scale);

#ifdef __cplusplus
}
#endif
