/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef GPU_COMMON_TEMPORAL_UPSCALER_H
#define GPU_COMMON_TEMPORAL_UPSCALER_H

/* The frontend's temporal upscaler (RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE,
 * DLSS, FSR, XeSS): the render scale it asks for, the jitter each frame is drawn
 * under, and the motion vectors of what a frame drew.
 *
 * The GE hands the renderer model-space vertices with their matrices, or screen-space
 * ones. Each draw into a framebuffer the game displays that leaves a surface is kept:
 * its positions as decoded (after skinning and morphing) and the matrix that takes
 * them to the PSP's screen. When that framebuffer is displayed, a draw is matched with
 * the draw of the frame shown before that was sent the same way (vertex type,
 * primitive, counts, texture) with the same ordinal among those, and the motion vector
 * pass draws it again: each vertex where it is, with where the matched draw's vertex
 * was. A draw without a match stands still. Draws blended over the frame that write
 * no depth are not kept: they move with what is under them.
 *
 * One upscaler a process. Runs on the thread that executes GE commands, except
 * tu_submit(). C89. */

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>
#include <libretro.h>

RETRO_BEGIN_DECLS

enum { TU_TRIANGLE_LIST = 0, TU_TRIANGLE_STRIP, TU_TRIANGLE_FAN, TU_TOPOLOGY_COUNT };
enum { TU_CULL_NONE = 0, TU_CULL_FRONT, TU_CULL_BACK, TU_CULL_COUNT };
/* What a draw is tested with against the depth the frame left: nothing, or its own
 * comparison made inclusive. */
enum { TU_DEPTH_ALWAYS = 0, TU_DEPTH_LEQUAL, TU_DEPTH_GEQUAL, TU_DEPTH_COUNT };

typedef struct tu_draw
{
	/* Position to clip space, now and the frame before: column-major 4x4. */
	float cur[16];
	float prev[16];
	uint32_t first_vertex;
	uint32_t vertex_count;
	uint32_t first_index;
	uint32_t index_count;  /* 0: not indexed */
	float viewport[4];     /* x, y, w, h in pixels of the frame's images */
	int32_t scissor[4];
	uint8_t topology;      /* TU_TRIANGLE_* */
	uint8_t cull;          /* TU_CULL_* */
	uint8_t depth;         /* TU_DEPTH_* */
	uint8_t clamp;         /* depth is clamped, not clipped */
} tu_draw_t;

/* What tu_record() is told of a draw. */
typedef struct tu_draw_desc
{
	/* Four floats a vertex (x, y, z, w) when has_w, else three. */
	const void *positions;
	uint32_t stride;
	uint32_t vertex_count;
	bool has_w;
	const uint16_t *indices;  /* NULL: the vertices in order */
	uint32_t index_count;
	/* Position to the PSP's screen, homogeneous, the drawing offset taken off. */
	float to_screen[16];
	/* The screen to the render target: (x + offset) * scale - 1. */
	float offset_x, offset_y;
	float scale_x, scale_y;
	float viewport[4];
	int32_t scissor[4];
	uint64_t signature;
	uint8_t topology, cull, depth, clamp;
} tu_draw_desc_t;

/* The motion vector pass of a displayed frame, valid until the next tu_resolve().
 * Its vertices and indices are written where they are drawn from: tu_frame_vertices(),
 * tu_frame_indices(). */
typedef struct tu_frame
{
	const tu_draw_t *draws;
	uint32_t num_draws;
	uint32_t num_vertices;
	uint32_t num_indices;
	/* The frame within its framebuffer, in render pixels. */
	int src_x, src_y;
	int width, height;
	/* Half the viewport: what a unit of the stored vectors is, in pixels. */
	float scale_x, scale_y;
	float jitter_x, jitter_y;
	float frame_time_ms;
	bool reset;
	/* Depth runs 1 near to 0 far: what most of the frame's draws were tested as. */
	bool depth_inverted;
} tu_frame_t;

/* The interface the frontend answered with, NULL when the context goes. */
void tu_set_interface(const struct retro_hw_render_upscaler_interface *iface);
bool tu_has_interface(void);
/* Whether the renderer in use draws the vectors: without, frames are shown as they are. */
void tu_set_supported(bool supported);

/* Once a frame, before it runs: the render scale (1 to max_factor times the PSP's
 * 480x272) the frontend's request is best served with, 0 when it has none or none
 * fits. The one chosen stands while the request does. */
int tu_poll_factor(int max_factor);
bool tu_active(void);

/* The next frame does not follow the last (a reset, a state load, a new size). */
void tu_reset(void);
/* Once per frame shown, with its rate. */
void tu_frame_shown(double hz);

/* Before a draw into the framebuffer at fb_address, rendered at scale: true when the
 * jitter the draw is placed with differs from the last draw's. */
bool tu_begin_draw(uint32_t fb_address, bool displayed, int scale);
/* The jitter of the draw begun last, in PSP pixels: added to its positions. */
void tu_jitter(float *x, float *y);
/* Whether the draw begun last is kept. */
bool tu_recording(void);
void tu_record(const tu_draw_desc_t *desc);

/* The framebuffer at fb_address is displayed, from (src_x, src_y), in render pixels.
 * False when it brings no motion vectors. */
bool tu_resolve(uint32_t fb_address, int scale, int src_x, int src_y, int width, int height, tu_frame_t *out);
/* The resolved frame's vertices, four floats each, straight into the memory they are
 * drawn from: num_vertices of them at cur and at prev, stride bytes apart. Only the
 * frame's draws are written, and nothing is read back from either. Before the next
 * tu_record() or tu_resolve(). */
void tu_frame_vertices(void *cur, uint32_t cur_stride, void *prev, uint32_t prev_stride);
/* Its num_indices indices. */
void tu_frame_indices(uint16_t *dest);

/* The frame's inputs, before its picture is handed over. Any thread. */
void tu_submit(const struct retro_hw_upscaler_image *motion, const struct retro_hw_upscaler_image *depth, const tu_frame_t *frame);

/* A draw's signature: tu_hash() over what it was sent with, from tu_hash_init(). */
uint64_t tu_hash_init(void);
uint64_t tu_hash(uint64_t h, uint32_t word);

RETRO_END_DECLS

#endif
