/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "GPU/Common/temporal_upscaler.h"

/* Past this a target that is never displayed again stops keeping its draws. */
#define TU_MAX_TARGET_FLOATS ((size_t)16 * 1024 * 1024)
/* PSP depth steps a draw may differ by from the depth the frame left there:
 * what the colour pass rounds and clamps differently. */
#define TU_DEPTH_SLACK (4.0f / 65536.0f)
#define TU_MAX_TARGETS 4

/* Memory that only grows: none is made a frame once it is as large as frames need. */
typedef struct tu_buf
{
	void *data;
	size_t count;     /* elements in use */
	size_t capacity;  /* elements there is room for */
} tu_buf_t;

typedef struct tu_kept
{
	uint64_t signature;
	float to_screen[16];
	uint32_t first_vertex;
	uint32_t vertex_count;
	int32_t next;  /* the next of its signature, in the order sent */
} tu_kept_t;

typedef struct tu_rec
{
	tu_draw_desc_t desc;  /* positions and indices are in the target's own memory */
	uint32_t first_vertex;
	uint32_t first_index;
} tu_rec_t;

typedef struct tu_slot
{
	uint64_t signature;
	int32_t next;  /* the first of its signature not matched yet */
	uint32_t generation;
} tu_slot_t;

typedef struct tu_target
{
	uint32_t address;
	bool used;
	bool drawn;     /* drawn into since it was displayed */
	bool overflow;
	bool depth_inverted;
	uint32_t near_less, near_greater;
	uint32_t jitter_index;
	uint32_t last_use;
	tu_buf_t recs;            /* tu_rec_t */
	tu_buf_t positions;       /* float */
	tu_buf_t indices;         /* uint16_t */
} tu_target_t;

/* What the frame shown last drew, whichever framebuffer it was in: games flip between two. */
typedef struct tu_shown
{
	uint32_t address;
	uint32_t generation;
	tu_buf_t kept;            /* tu_kept_t */
	tu_buf_t positions;       /* float */
	tu_buf_t table;           /* tu_slot_t */
} tu_shown_t;

static const struct retro_hw_render_upscaler_interface *tu_iface;
static struct retro_hw_upscaler_request tu_request;
static struct retro_hw_upscaler_inputs tu_inputs;
static bool tu_supported;
static int tu_factor;
static bool tu_reset_pending = true;
static uint32_t tu_jitter_counter;
static uint32_t tu_use_counter;
static double tu_elapsed_ms;
static float tu_jitter_now[2];
static tu_target_t *tu_target;
static tu_target_t tu_targets[TU_MAX_TARGETS];
static tu_shown_t tu_shown;
static tu_buf_t tu_draws;           /* tu_draw_t */
static tu_buf_t tu_prev_first;      /* uint32_t a draw: where its vertices were the frame before */
/* What tu_frame_vertices() and tu_frame_indices() write from. */
static const float *tu_out_cur, *tu_out_old;
static const uint16_t *tu_out_indices;
static uint32_t tu_out_draws, tu_out_num_indices;
#define TU_NO_PREV 0xffffffffu

/* Room for count elements of size bytes each, what is there kept. False when out
 * of memory, with what room there was. */
static bool tu_buf_reserve(tu_buf_t *b, size_t count, size_t size)
{
	size_t capacity;
	void *data;
	if (count <= b->capacity)
		return true;
	capacity = b->capacity ? b->capacity : 256;
	while (capacity < count)
		capacity *= 2;
	data = realloc(b->data, capacity * size);
	if (!data)
		return false;
	b->data = data;
	b->capacity = capacity;
	return true;
}

uint64_t tu_hash_init(void)
{
	return ((uint64_t)0xcbf29ce4u << 32) | 0x84222325u;
}

uint64_t tu_hash(uint64_t h, uint32_t word)
{
	return (h ^ word) * (((uint64_t)0x100u << 32) | 0x000001b3u);
}

static void tu_target_clear(tu_target_t *t)
{
	t->recs.count = 0;
	t->positions.count = 0;
	t->indices.count = 0;
}

void tu_reset(void)
{
	int i;
	tu_reset_pending = true;
	tu_target = NULL;
	tu_jitter_now[0] = tu_jitter_now[1] = 0.0f;
	tu_shown.kept.count = 0;
	for (i = 0; i < TU_MAX_TARGETS; i++)
	{
		tu_targets[i].used = false;
		tu_target_clear(&tu_targets[i]);
	}
}

void tu_set_interface(const struct retro_hw_render_upscaler_interface *iface)
{
	tu_iface = iface;
	tu_factor = 0;
	memset(&tu_request, 0, sizeof(tu_request));
	tu_reset();
}

bool tu_has_interface(void)
{
	return tu_iface != NULL;
}

void tu_set_supported(bool supported)
{
	tu_supported = supported;
}

bool tu_active(void)
{
	return tu_factor != 0;
}

void tu_frame_shown(double hz)
{
	if (hz > 0.0)
		tu_elapsed_ms += 1000.0 / hz;
	/* None handed over for a second: unknown, as after no picture. */
	if (tu_elapsed_ms > 1000.0)
		tu_elapsed_ms = 0.0;
}

int tu_poll_factor(int max_factor)
{
	struct retro_hw_upscaler_request request;
	int factor = 0;
	memset(&request, 0, sizeof(request));
	if (tu_iface && tu_supported && tu_iface->get_request(tu_iface->handle, &request)
		&& request.render_width && request.render_height)
	{
		const bool same = request.render_width == tu_request.render_width
			&& request.render_height == tu_request.render_height
			&& request.min_render_width == tu_request.min_render_width
			&& request.max_render_width == tu_request.max_render_width
			&& request.min_render_height == tu_request.min_render_height
			&& request.max_render_height == tu_request.max_render_height;
		if (same && tu_factor != 0)
			factor = tu_factor;
		else
		{
			unsigned best = ~0u;
			int f;
			for (f = 1; f <= max_factor; f++)
			{
				const unsigned w = 480u * (unsigned)f, h = 272u * (unsigned)f;
				unsigned distance;
				if (w < request.min_render_width || w > request.max_render_width
					|| h < request.min_render_height || h > request.max_render_height)
					continue;
				distance = w > request.render_width ? w - request.render_width : request.render_width - w;
				if (distance <= best)
				{
					best = distance;
					factor = f;
				}
			}
		}
		tu_request = request;
	}
	else
		memset(&tu_request, 0, sizeof(tu_request));
	if (factor != tu_factor)
	{
		tu_factor = factor;
		tu_reset();
	}
	return tu_factor;
}

static float tu_halton(uint32_t index, uint32_t base)
{
	float r = 0.0f, f = 1.0f;
	for (index++; index > 0; index /= base)
	{
		f /= (float)base;
		r += f * (float)(index % base);
	}
	return r;
}

/* Halton (2, 3), over the phase the ratio of the sizes wants: at least 8 frames. */
static void tu_jitter_of(uint32_t index, float *x, float *y)
{
	uint32_t phase = 8;
	if (tu_factor != 0 && tu_request.output_width != 0)
	{
		const float ratio = (float)tu_request.output_width / (480.0f * (float)tu_factor);
		phase = (uint32_t)ceil((double)(8.0f * ratio * ratio));
		phase = phase < 8 ? 8 : phase > 64 ? 64 : phase;
	}
	index %= phase;
	*x = tu_halton(index, 2) - 0.5f;
	*y = tu_halton(index, 3) - 0.5f;
}

static tu_target_t *tu_find_target(uint32_t address, bool create)
{
	tu_target_t *oldest = &tu_targets[0];
	int i;
	for (i = 0; i < TU_MAX_TARGETS; i++)
	{
		tu_target_t *t = &tu_targets[i];
		if (t->used && t->address == address)
		{
			t->last_use = ++tu_use_counter;
			return t;
		}
		if (!t->used || (oldest->used && t->last_use < oldest->last_use))
			oldest = t;
	}
	if (!create)
		return NULL;
	oldest->used = true;
	oldest->address = address;
	oldest->drawn = false;
	oldest->overflow = false;
	oldest->depth_inverted = false;
	oldest->near_less = oldest->near_greater = 0;
	oldest->last_use = ++tu_use_counter;
	tu_target_clear(oldest);
	return oldest;
}

bool tu_begin_draw(uint32_t fb_address, bool displayed, int scale)
{
	float jitter[2];
	jitter[0] = jitter[1] = 0.0f;
	tu_target = NULL;
	if (tu_factor != 0 && displayed && scale == tu_factor)
	{
		tu_target_t *t = tu_find_target(fb_address, true);
		if (!t->drawn)
		{
			/* The first draw of its next frame. */
			t->drawn = true;
			t->jitter_index = tu_jitter_counter++;
		}
		tu_jitter_of(t->jitter_index, &jitter[0], &jitter[1]);
		jitter[0] /= (float)scale;
		jitter[1] /= (float)scale;
		tu_target = t;
	}
	if (jitter[0] == tu_jitter_now[0] && jitter[1] == tu_jitter_now[1])
		return false;
	tu_jitter_now[0] = jitter[0];
	tu_jitter_now[1] = jitter[1];
	return true;
}

void tu_jitter(float *x, float *y)
{
	*x = tu_jitter_now[0];
	*y = tu_jitter_now[1];
}

bool tu_recording(void)
{
	return tu_target != NULL;
}

void tu_record(const tu_draw_desc_t *desc)
{
	tu_target_t *t = tu_target;
	tu_rec_t *rec;
	float *dest;
	const uint8_t *src;
	uint32_t i;
	size_t floats, indices;
	if (!t || t->overflow || desc->vertex_count == 0)
		return;
	floats = t->positions.count + (size_t)desc->vertex_count * 4;
	indices = t->indices.count + (desc->indices ? desc->index_count : 0);
	if (floats > TU_MAX_TARGET_FLOATS
		|| !tu_buf_reserve(&t->positions, floats, sizeof(float))
		|| !tu_buf_reserve(&t->indices, indices, sizeof(uint16_t))
		|| !tu_buf_reserve(&t->recs, t->recs.count + 1, sizeof(tu_rec_t)))
	{
		t->overflow = true;
		return;
	}
	rec = (tu_rec_t *)t->recs.data + t->recs.count++;
	rec->desc = *desc;
	rec->desc.positions = NULL;
	rec->desc.indices = NULL;
	rec->first_vertex = (uint32_t)(t->positions.count / 4);
	rec->first_index = (uint32_t)t->indices.count;
	dest = (float *)t->positions.data + t->positions.count;
	src = (const uint8_t *)desc->positions;
	for (i = 0; i < desc->vertex_count; i++, dest += 4, src += desc->stride)
	{
		memcpy(dest, src, desc->has_w ? 16 : 12);
		if (!desc->has_w)
			dest[3] = 1.0f;
	}
	t->positions.count = floats;
	if (desc->indices && desc->index_count)
	{
		memcpy((uint16_t *)t->indices.data + t->indices.count, desc->indices, (size_t)desc->index_count * sizeof(uint16_t));
		t->indices.count = indices;
	}
	else
		rec->desc.index_count = 0;
	if (desc->depth == TU_DEPTH_LEQUAL)
		t->near_less++;
	else if (desc->depth == TU_DEPTH_GEQUAL)
		t->near_greater++;
}

/* out = N * to_screen, where N takes the PSP's screen to clip space:
 * x' = (x + offset_x) * scale_x - 1, z' = z / 65536 + bias, as the colour pass has it. */
static void tu_to_clip(float out[16], const float to_screen[16], const tu_draw_desc_t *d,
	float jitter_x, float jitter_y, float bias)
{
	const float tx = (d->offset_x + jitter_x) * d->scale_x - 1.0f;
	const float ty = (d->offset_y + jitter_y) * d->scale_y - 1.0f;
	int c;
	for (c = 0; c < 4; c++)
	{
		const float *s = &to_screen[c * 4];
		out[c * 4 + 0] = d->scale_x * s[0] + tx * s[3];
		out[c * 4 + 1] = d->scale_y * s[1] + ty * s[3];
		out[c * 4 + 2] = s[2] * (1.0f / 65536.0f) + bias * s[3];
		out[c * 4 + 3] = s[3];
	}
}

static uint32_t tu_slot_index(uint64_t signature, uint32_t mask)
{
	const uint64_t golden = ((uint64_t)0x9E3779B9u << 32) | 0x7F4A7C15u;
	return (uint32_t)(((signature ^ (signature >> 29)) * golden) >> 32) & mask;
}

bool tu_resolve(uint32_t fb_address, int scale, int src_x, int src_y, int width, int height, tu_frame_t *out)
{
	tu_shown_t *shown = &tu_shown;
	tu_target_t *t;
	tu_slot_t *table;
	tu_kept_t *kept_list;
	const tu_rec_t *recs;
	tu_draw_t *draws;
	uint32_t *prev_first;
	float jitter_x, jitter_y, jitter_psp_x, jitter_psp_y;
	float viewport_w = 0.0f, viewport_h = 0.0f;
	uint32_t table_size = 64, mask, num_draws = 0, n;
	size_t num_vertices, i;
	bool reset;
	int32_t k;

	if (tu_factor == 0 || scale != tu_factor)
		return false;
	t = tu_find_target(fb_address, false);
	/* Not drawn into under the upscaler yet: its next frame is. */
	if (!t)
		return false;
	if (tu_target == t)
	{
		/* The draw begun last belongs to the frame shown here. */
		tu_target = NULL;
		tu_jitter_now[0] = tu_jitter_now[1] = 0.0f;
	}
	reset = tu_reset_pending;
	if (t->overflow)
	{
		tu_target_clear(t);
		t->overflow = false;
		reset = true;
	}

	memset(out, 0, sizeof(*out));
	tu_out_draws = 0;
	tu_out_num_indices = 0;
	tu_jitter_of(t->jitter_index, &jitter_x, &jitter_y);
	out->jitter_x = jitter_x;
	out->jitter_y = jitter_y;
	out->src_x = src_x;
	out->src_y = src_y;
	out->width = width;
	out->height = height;
	out->frame_time_ms = (float)tu_elapsed_ms;
	out->reset = reset;
	tu_elapsed_ms = 0.0;
	tu_reset_pending = false;
	if (t->near_less != t->near_greater)
		t->depth_inverted = t->near_greater > t->near_less;
	t->near_less = t->near_greater = 0;
	out->depth_inverted = t->depth_inverted;
	out->scale_x = out->scale_y = 1.0f;
	out->draws = (const tu_draw_t *)tu_draws.data;

	/* An old frame shown again: nothing moved, and if another was shown since, what that drew is
	 * not where the next one's draws were. */
	if (reset || (!t->drawn && shown->address != fb_address))
		shown->kept.count = 0;
	shown->address = fb_address;
	if (!t->drawn)
		return true;
	t->drawn = false;

	/* The kept draws by signature, in the order sent. */
	while (table_size < shown->kept.count * 2)
		table_size *= 2;
	if (shown->table.capacity < table_size)
	{
		if (!tu_buf_reserve(&shown->table, table_size, sizeof(tu_slot_t)))
			shown->kept.count = 0;
		if (shown->table.data)
			memset(shown->table.data, 0, shown->table.capacity * sizeof(tu_slot_t));
		shown->generation = 0;
	}
	if (!shown->table.data || !tu_buf_reserve(&tu_draws, t->recs.count ? t->recs.count : 1, sizeof(tu_draw_t))
		|| !tu_buf_reserve(&tu_prev_first, t->recs.count ? t->recs.count : 1, sizeof(uint32_t))
		|| !tu_buf_reserve(&shown->kept, t->recs.count ? t->recs.count : 1, sizeof(tu_kept_t)))
	{
		/* Out of memory: this frame brings no vectors and the next starts over. */
		tu_target_clear(t);
		tu_reset_pending = true;
		return false;
	}
	mask = (uint32_t)shown->table.capacity - 1;
	if (++shown->generation == 0)
	{
		memset(shown->table.data, 0, shown->table.capacity * sizeof(tu_slot_t));
		shown->generation = 1;
	}
	table = (tu_slot_t *)shown->table.data;
	kept_list = (tu_kept_t *)shown->kept.data;
	for (k = (int32_t)shown->kept.count - 1; k >= 0; k--)
	{
		uint32_t s = tu_slot_index(kept_list[k].signature, mask);
		while (table[s].generation == shown->generation && table[s].signature != kept_list[k].signature)
			s = (s + 1) & mask;
		kept_list[k].next = table[s].generation == shown->generation ? table[s].next : -1;
		table[s].generation = shown->generation;
		table[s].signature = kept_list[k].signature;
		table[s].next = k;
	}

	num_vertices = t->positions.count / 4;
	prev_first = (uint32_t *)tu_prev_first.data;
	draws = (tu_draw_t *)tu_draws.data;
	recs = (const tu_rec_t *)t->recs.data;
	jitter_psp_x = jitter_x / (float)scale;
	jitter_psp_y = jitter_y / (float)scale;
	for (i = 0; i < t->recs.count; i++)
	{
		const tu_rec_t *rec = &recs[i];
		const tu_draw_desc_t *d = &rec->desc;
		const tu_kept_t *kept = NULL;
		tu_draw_t *draw;
		float bias;
		int x0, y0, x1, y1;
		uint32_t s;
		if (viewport_w == 0.0f)
		{
			viewport_w = d->viewport[2];
			viewport_h = d->viewport[3];
		}
		/* The stored vectors have one unit: a draw under another viewport has none. */
		if (d->viewport[2] != viewport_w || d->viewport[3] != viewport_h)
			continue;
		s = tu_slot_index(d->signature, mask);
		while (table[s].generation == shown->generation && table[s].signature != d->signature)
			s = (s + 1) & mask;
		if (table[s].generation == shown->generation && table[s].next >= 0)
		{
			kept = &kept_list[table[s].next];
			table[s].next = kept->next;
			if (kept->vertex_count != d->vertex_count)
				kept = NULL;
		}
		/* The scissor, in the frame's images. */
		x0 = d->scissor[0] - src_x;
		y0 = d->scissor[1] - src_y;
		x1 = x0 + d->scissor[2];
		y1 = y0 + d->scissor[3];
		x0 = x0 < 0 ? 0 : x0;
		y0 = y0 < 0 ? 0 : y0;
		x1 = x1 > width ? width : x1;
		y1 = y1 > height ? height : y1;
		if (x1 <= x0 || y1 <= y0)
			continue;
		prev_first[num_draws] = kept ? kept->first_vertex : TU_NO_PREV;
		draw = &draws[num_draws++];
		bias = d->depth == TU_DEPTH_LEQUAL ? -TU_DEPTH_SLACK : d->depth == TU_DEPTH_GEQUAL ? TU_DEPTH_SLACK : 0.0f;
		tu_to_clip(draw->cur, d->to_screen, d, jitter_psp_x, jitter_psp_y, bias);
		tu_to_clip(draw->prev, kept ? kept->to_screen : d->to_screen, d, jitter_psp_x, jitter_psp_y, 0.0f);
		draw->first_vertex = rec->first_vertex;
		draw->vertex_count = d->vertex_count;
		draw->first_index = rec->first_index;
		draw->index_count = d->index_count;
		draw->viewport[0] = d->viewport[0] - (float)src_x;
		draw->viewport[1] = d->viewport[1] - (float)src_y;
		draw->viewport[2] = d->viewport[2];
		draw->viewport[3] = d->viewport[3];
		draw->scissor[0] = x0;
		draw->scissor[1] = y0;
		draw->scissor[2] = x1 - x0;
		draw->scissor[3] = y1 - y0;
		draw->topology = d->topology;
		draw->cull = d->cull;
		draw->depth = d->depth;
		draw->clamp = d->clamp;
	}

	/* This frame's draws are the next one's kept ones. */
	for (i = 0; i < t->recs.count; i++)
	{
		kept_list[i].signature = recs[i].desc.signature;
		memcpy(kept_list[i].to_screen, recs[i].desc.to_screen, sizeof(kept_list[i].to_screen));
		kept_list[i].first_vertex = recs[i].first_vertex;
		kept_list[i].vertex_count = recs[i].desc.vertex_count;
		kept_list[i].next = -1;
	}
	shown->kept.count = t->recs.count;
	{
		const tu_buf_t swap = shown->positions;
		shown->positions = t->positions;
		t->positions = swap;
	}
	n = (uint32_t)t->indices.count;
	t->positions.count = 0;
	t->recs.count = 0;
	/* (the indices are read before the target's next draw is recorded) */
	t->indices.count = 0;

	out->draws = draws;
	out->num_draws = num_draws;
	out->num_vertices = (uint32_t)num_vertices;
	out->num_indices = n;
	/* (after the swap: this frame's are the shown one's, the one before's in positions) */
	tu_out_cur = (const float *)shown->positions.data;
	tu_out_old = (const float *)t->positions.data;
	tu_out_indices = (const uint16_t *)t->indices.data;
	tu_out_draws = num_draws;
	tu_out_num_indices = n;
	if (viewport_w > 0.0f)
		out->scale_x = 0.5f * viewport_w;
	if (viewport_h > 0.0f)
		out->scale_y = 0.5f * viewport_h;
	return true;
}

static void tu_copy_vertices(uint8_t *dest, uint32_t stride, const float *src, uint32_t count)
{
	uint32_t i;
	if (stride == 4 * sizeof(float))
	{
		memcpy(dest, src, (size_t)count * 4 * sizeof(float));
		return;
	}
	for (i = 0; i < count; i++)
		memcpy(dest + (size_t)i * stride, src + (size_t)i * 4, 4 * sizeof(float));
}

void tu_frame_vertices(void *cur, uint32_t cur_stride, void *prev, uint32_t prev_stride)
{
	const tu_draw_t *draws = (const tu_draw_t *)tu_draws.data;
	const uint32_t *prev_first = (const uint32_t *)tu_prev_first.data;
	uint32_t i;
	for (i = 0; i < tu_out_draws; i++)
	{
		const tu_draw_t *draw = &draws[i];
		const float *now = tu_out_cur + (size_t)draw->first_vertex * 4;
		tu_copy_vertices((uint8_t *)cur + (size_t)draw->first_vertex * cur_stride, cur_stride, now, draw->vertex_count);
		tu_copy_vertices((uint8_t *)prev + (size_t)draw->first_vertex * prev_stride, prev_stride,
			prev_first[i] != TU_NO_PREV ? tu_out_old + (size_t)prev_first[i] * 4 : now, draw->vertex_count);
	}
}

void tu_frame_indices(uint16_t *dest)
{
	if (tu_out_num_indices)
		memcpy(dest, tu_out_indices, (size_t)tu_out_num_indices * sizeof(uint16_t));
}

void tu_submit(const struct retro_hw_upscaler_image *motion, const struct retro_hw_upscaler_image *depth, const tu_frame_t *frame)
{
	const struct retro_hw_render_upscaler_interface *iface = tu_iface;
	if (!iface)
		return;
	memset(&tu_inputs, 0, sizeof(tu_inputs));
	tu_inputs.flags = (frame->reset ? RETRO_HW_UPSCALER_RESET : 0) | (frame->depth_inverted ? RETRO_HW_UPSCALER_DEPTH_INVERTED : 0);
	tu_inputs.motion_vectors = *motion;
	tu_inputs.depth = *depth;
	tu_inputs.jitter_x = frame->jitter_x;
	tu_inputs.jitter_y = frame->jitter_y;
	tu_inputs.mv_scale_x = frame->scale_x;
	tu_inputs.mv_scale_y = frame->scale_y;
	tu_inputs.pre_exposure = 1.0f;
	tu_inputs.exposure_scale = 1.0f;
	tu_inputs.frame_time_ms = frame->frame_time_ms;
	iface->set_inputs(iface->handle, &tu_inputs);
}
