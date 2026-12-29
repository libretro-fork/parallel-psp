/* Copyright (c) 2022- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include <retro_posix_source.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>

#include "Common/BitScan.h"
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/Thread/Parking.h"
#include "Common/Thread/Workers.h"
#include "Core/MemMapC.h"
#include "GPU/Common/TextureDecoderC.h"
#include "GPU/GPUState.h"
#include "GPU/Software/BinManager.h"
#include "GPU/Software/RasterizerRectangle.h"

/* With threads, how many queued items are put in tiles at once. */
#define DISTRIBUTE_BATCH 16
/* How large a primitive drawn in order (draw_split) has to be for threads to share it. */
#define SPLIT_MIN_ROW_PAIRS 8
#define SPLIT_MIN_PIXELS (128 * 64)
/* How many tile pieces of work are worth waking the threads for. */
#define WAKE_ENTRIES 48

#if PPSSPP_ARCH(32BIT)
/* Use less memory and less address space.  We're unlikely to have 32 cores on a 32-bit CPU. */
#define MAX_POSSIBLE_TASKS 16
#else
#define MAX_POSSIBLE_TASKS 64
#endif
/* A bitmask, 32 tasks per word */
#define CHAIN_WORDS ((MAX_POSSIBLE_TASKS + 31) / 32)

/* States to start with. A full ring flushes, then doubles, up to MAX_QUEUED_STATES (state_index is
 * 16 bits). */
#define QUEUED_STATES 4096
#define MAX_QUEUED_STATES 32768
/* These are 1KB each, so half an MB. */
#define QUEUED_CLUTS 512
#define QUEUED_PRIMS 2048

/* The smallest that tiles can be, in pixels */
#define MIN_TILE_W 64
#define MIN_TILE_H 16
#define MAX_TILES ((1024 / MIN_TILE_W) * (1024 / MIN_TILE_H))

/* VRAM has mirrors. */
#define MIRROR_MASK 0x041FFFFF

typedef enum bin_type_t
{
	BIN_TRIANGLE,
	BIN_CLEAR_RECT,
	BIN_RECT,
	BIN_SPRITE,
	BIN_LINE,
	BIN_POINT
} bin_type_t;

typedef struct bin_item_t
{
	bin_type_t type;
	u16 state_index;
	BinCoords range;
	VertexData v[3];
} bin_item_t;

/* What's in use of a ring. Indices are the GPU thread's; workers only read items it published through the tiles. */
typedef struct ring_t
{
	size_t head;
	size_t tail;
	size_t size;
	size_t capacity;
} ring_t;

/* What the binner alone keeps for each state, by the state's index. The drawing threads read the
 * states, whole at times, so nothing in a state changes once they may be drawing with it. */
typedef struct state_note_t
{
	/* The tile generation in which threads may be drawing with the state (distribute_to). */
	u32 live_gen;
	/* TEXFLUSHes before the state (self_texture_snapshot). */
	u32 tex_flush_gen;
	/* Textures from the buffer it draws to (self_texture_snapshot). */
	bool self_texture;
} state_note_t;

/* What a thread that draws is handed. */
typedef struct bin_task_t
{
	BinManager *binner;
	int index;
} bin_task_t;

/* A range of memory that's drawn to or textured from. None if the base is 0 */
typedef struct dirty_range_t
{
	u32 base;
	u32 stride;
	/* In bytes as well */
	u32 width;
	u32 height;
} dirty_range_t;

typedef struct pending_read_t
{
	/* The address that was read */
	u32 key;
	dirty_range_t range;
} pending_read_t;

typedef struct tile_t
{
	/* Indices into the items, as a ring: head is how many have been drawn, tail how many were pushed. */
	retro_atomic_int_t head;
	retro_atomic_int_t tail;
	retro_atomic_int_t busy;
	u16 items[QUEUED_PRIMS];
} tile_t;

/* A texture as it was before the primitive being drawn, for one that textures from what it draws to */
typedef struct snapshot_t
{
	u8 *data;
	size_t capacity;
	/* In use */
	size_t size;
	u32 addr;
} snapshot_t;

struct BinManager
{
	ring_t state_ring;
	RasterizerState *states;
	state_note_t *notes;
	ring_t clut_ring;
	u8 (*cluts)[1024];
	ring_t item_ring;
	bin_item_t *items;

	u16 state_index;
	u16 clut_index;
	BinCoords scissor;
	/* Anything was queued since the last flush (drawn or not). */
	bool queued_since_flush;
	SoftDirty dirty;

	int max_tasks;
	bin_task_t tasks[MAX_POSSIBLE_TASKS];
	retro_atomic_int_t task_status[MAX_POSSIBLE_TASKS];
	/* Threads whose tasks the first one woken enqueues: waking a thread is a system call, kept off this one. */
	retro_atomic_int_t chain_wake[CHAIN_WORDS];
	/* Up while make_room() is parked; workers letting go of a tile then wake it. */
	retro_atomic_int_t room_waiting;
	/* Tasks that run */
	retro_atomic_int_t running;

	/* With threads, queued items are binned into screen tiles. Any thread can take a tile with work and
	 * draws its items in order; only one at a time, so each pixel still sees the primitives in order.
	 * Larger tiles set up fewer triangles more than once, smaller ones spread the work over more threads.
	 * The size is picked at startup for the thread count (pick_tile_size). */
	int tile_shift_x;
	int tile_shift_y;
	/* Pixels; the shifts are for subpixels. */
	int tile_w;
	int tile_h;
	int tiles_x;
	int tiles_y;
	tile_t *tiles;
	/* For each queued item, how many tiles still have to draw it. It's reclaimed at zero. */
	retro_atomic_int_t item_refs[QUEUED_PRIMS];
	/* The tiles given work since the last flush, for the threads to look through. */
	u16 active_tiles[MAX_TILES];
	retro_atomic_int_t active_count;
	bool tile_active[MAX_TILES];
	/* The index of the first item not yet put in tiles, and how many have been added since. */
	size_t distribute_pos;
	int undistributed;
	int entries_since_wake;
	/* The tiles queued primitives write, and that queued primitives texturing from the target read
	 * (needs_order). Cleared when the queue is empty. */
	u8 tile_writes[MAX_TILES];
	u8 tile_reads[MAX_TILES];
	bool any_tile_reads;

	/* Color and depth */
	dirty_range_t pending_writes[2];
	pending_read_t *pending_reads;
	int num_pending_reads;
	int max_pending_reads;

	/* Whether the current state textures from what it draws to, and those textures. */
	bool self_render;
	/* The scissor reaches past the framebuffer's stride. */
	bool past_stride;
	RasterizerState self_tex_state;
	snapshot_t snapshots[8];
	bool self_tex_valid;
	/* The snapshot is of a texture small enough to stay in the GE's 8 KB texture cache. */
	bool self_tex_cached;
	u32 tex_flush_gen;
	u32 self_tex_flush_gen;
	BinCoords self_tex_last_range;
	bool creating_state;
	/* JIT clear generations when the current state was computed. */
	int jit_gen;
	u16 pending_state_index;
	/* Advances when every tile has been drawn and reset: a state whose live_gen is this one can be in use by
	 * the threads, so it isn't changed (add_flags). */
	u32 tile_gen;

	/* The framebuffer the queued draws render to. A framebuffer change flushes first, so it's one for all
	 * of them, and during that flush gstate already has the new one. */
	u32 draw_target_addr;
};

static void drain(BinManager *binner);

static void ring_reset(ring_t *ring)
{
	ring->head = 0;
	ring->tail = 0;
	ring->size = 0;
}

/* Where to put the next */
static INLINE size_t ring_push(ring_t *ring)
{
	const size_t index = ring->tail;

	ring->tail = index + 1 == ring->capacity ? 0 : index + 1;
	ring->size++;
	return index;
}

static INLINE void ring_pop(ring_t *ring)
{
	ring->head = ring->head + 1 == ring->capacity ? 0 : ring->head + 1;
	ring->size--;
}

static INLINE bool ring_full(const ring_t *ring)
{
	return ring->size >= ring->capacity - 1;
}

/* All but the newest */
static void ring_trim(ring_t *ring)
{
	while (ring->size > 1)
		ring_pop(ring);
}

static INLINE int clamp_int(int x, int low, int high)
{
	return x < low ? low : x > high ? high : x;
}

static INLINE BinCoords intersect(const BinCoords *a, const BinCoords *b)
{
	BinCoords sub;

	sub.x1 = MAX(a->x1, b->x1);
	sub.y1 = MAX(a->y1, b->y1);
	sub.x2 = MIN(a->x2, b->x2);
	sub.y2 = MIN(a->y2, b->y2);
	return sub;
}

static INLINE bool range_invalid(const BinCoords *range)
{
	return range->x2 < range->x1 || range->y2 < range->y1;
}

static void draw_item(const bin_item_t *item, const BinCoords *range, const RasterizerState *state)
{
	const VertexData *v = item->v;

	switch (item->type)
	{
	case BIN_TRIANGLE:
		draw_triangle(&v[0], &v[1], &v[2], range, state);
		break;
	case BIN_CLEAR_RECT:
		clear_rectangle(&v[0], &v[1], range, state);
		break;
	case BIN_RECT:
		draw_rectangle(&v[0], &v[1], range, state);
		break;
	case BIN_SPRITE:
		draw_sprite(&v[0], &v[1], range, state);
		break;
	case BIN_LINE:
		draw_line(&v[0], &v[1], range, state);
		break;
	case BIN_POINT:
		draw_point(&v[0], state);
		break;
	}
}

static INLINE bool tile_has_work(tile_t *tile)
{
	return retro_atomic_load_relaxed_int(&tile->head) != retro_atomic_load_acquire_int(&tile->tail);
}

/* Draws what there is, of tiles that no other thread is drawing. Whether that was anything */
static bool process_tiles(BinManager *binner, int start)
{
	bool any = false;
	bool found;

	do
	{
		const int count = retro_atomic_load_acquire_int(&binner->active_count);
		int n;

		found = false;
		for (n = 0; n < count; n++)
		{
			const int t  = binner->active_tiles[(start + n) % count];
			const int tx = t % binner->tiles_x;
			const int ty = t / binner->tiles_x;
			tile_t *tile = &binner->tiles[t];
			BinCoords tile_range;
			u32 head, tail;

			if (!tile_has_work(tile))
				continue;
			if (retro_atomic_load_relaxed_int(&tile->busy) || retro_atomic_exchange_int(&tile->busy, 1))
				continue;

			tile_range.x1 = tx << binner->tile_shift_x;
			tile_range.y1 = ty << binner->tile_shift_y;
			tile_range.x2 = ((tx + 1) << binner->tile_shift_x) - 1;
			tile_range.y2 = ((ty + 1) << binner->tile_shift_y) - 1;
			head          = (u32)retro_atomic_load_relaxed_int(&tile->head);
			while (head != (tail = (u32)retro_atomic_load_acquire_int(&tile->tail)))
			{
				for (; head != tail; head++)
				{
					const u16 index        = tile->items[head % QUEUED_PRIMS];
					const bin_item_t *item = &binner->items[index];
					/* Clamping to the grid can put an item in an edge tile it doesn't reach. */
					const BinCoords range  = intersect(&tile_range, &item->range);

					if (!range_invalid(&range))
						draw_item(item, &range, &binner->states[item->state_index]);
					retro_atomic_fetch_sub_int(&binner->item_refs[index], 1);
				}
				retro_atomic_store_release_int(&tile->head, (int)head);
			}
			retro_atomic_store_release_int(&tile->busy, 0);
			/* Paired with the fence in make_room(): either it sees this tile idle, or we see it waiting. */
			retro_atomic_thread_fence_seq_cst();
			if (retro_atomic_load_relaxed_int(&binner->room_waiting))
				parking_notify(&binner->room_waiting);
			found = true;
			any   = true;
		}
	} while (found);
	return any;
}

static void draw_task(void *arg)
{
	const bin_task_t *task      = (const bin_task_t *)arg;
	BinManager *binner          = task->binner;
	retro_atomic_int_t *running = &binner->running;
	int w;

	for (w = 0; w < CHAIN_WORDS; w++)
	{
		u32 chain;

		if (retro_atomic_load_relaxed_int(&binner->chain_wake[w]) == 0)
			continue;
		for (chain = (u32)retro_atomic_exchange_int(&binner->chain_wake[w], 0); chain; chain &= chain - 1)
			workers_compute(draw_task, &binner->tasks[w * 32 + 31 - clz32_nonzero(chain & (0u - chain))]);
	}

	process_tiles(binner, task->index);
	retro_atomic_store_release_int(&binner->task_status[task->index], 0);
	/* Work queued after the last look, but before the status said we were done, would otherwise wait.
	 * Paired with the fence in wake_tasks(). */
	retro_atomic_thread_fence_seq_cst();
	process_tiles(binner, task->index);
	/* The last thing done with the binner, as it may be deleted the moment the count reaches zero. */
	if (retro_atomic_fetch_sub_int(running, 1) == 1)
		parking_notify(running);
}

static void wake_tasks(BinManager *binner)
{
	/* No more threads than tiles with work. */
	int pending = 0;
	int first   = -1;
	u32 chain[CHAIN_WORDS];
	int count, i;

	/* Paired with the fence in draw_task(): either it sees the new items or we see it running. */
	retro_atomic_thread_fence_seq_cst();
	count = retro_atomic_load_relaxed_int(&binner->active_count);
	for (i = 0; i < count && pending < binner->max_tasks; i++)
	{
		if (tile_has_work(&binner->tiles[binner->active_tiles[i]]))
			pending++;
	}

	memset(chain, 0, sizeof(chain));
	for (i = 0; i < binner->max_tasks && pending > 0; i++, pending--)
	{
		if (retro_atomic_load_acquire_int(&binner->task_status[i]))
			continue;
		retro_atomic_fetch_add_int(&binner->running, 1);
		retro_atomic_store_relaxed_int(&binner->task_status[i], 1);
		if (first < 0)
			first = i;
		else
			chain[i / 32] |= 1u << (i % 32);
	}
	if (first < 0)
		return;
	for (i = 0; i < CHAIN_WORDS; i++)
		if (chain[i])
			retro_atomic_fetch_or_int(&binner->chain_wake[i], (int)chain[i]);
	workers_compute(draw_task, &binner->tasks[first]);
}

/* Each extra tile a triangle touches sets it up again, so tiles are as large as they can be with plenty to
 * spare for every thread: at least sixteen per thread over a 480x272 screen. With fewer, a scene whose
 * drawing is concentrated on part of the screen leaves threads idle (LocoRoco took a third longer with four
 * per thread on eight threads).
 * The multiplier trades the repeated setup against the load balance, so the best one depends on what drawing
 * a pixel costs. When that gets cheaper, larger tiles can win: with faster span drawing, four per thread was
 * as fast in wall time and used less CPU. Measure again (Tools/headless_bench.py, wall and CPU time on
 * several games) after changes to the per-pixel cost. */
static void pick_tile_size(BinManager *binner, int threads)
{
	static const int sizes[3][2] = { { 128, 32 }, { 64, 32 }, { MIN_TILE_W, MIN_TILE_H } };
	int i = 0;

	while (i < 2 && ((480 + sizes[i][0] - 1) / sizes[i][0]) * ((272 + sizes[i][1] - 1) / sizes[i][1]) < 16 * threads)
		i++;
	binner->tile_w       = sizes[i][0];
	binner->tile_h       = sizes[i][1];
	binner->tile_shift_x = 31 - clz32_nonzero((u32)(binner->tile_w * SCREEN_SCALE_FACTOR));
	binner->tile_shift_y = 31 - clz32_nonzero((u32)(binner->tile_h * SCREEN_SCALE_FACTOR));
	binner->tiles_x      = 1024 / binner->tile_w;
	binner->tiles_y      = 1024 / binner->tile_h;
}

BinManager *binner_create(void)
{
	BinManager *binner = (BinManager *)calloc(1, sizeof(*binner));
	int i;

	if (!binner)
		return NULL;

	binner->max_tasks = clamp_int(workers_count(), 1, MAX_POSSIBLE_TASKS);
	for (i = 0; i < MAX_POSSIBLE_TASKS; i++)
	{
		binner->tasks[i].binner = binner;
		binner->tasks[i].index  = i;
		retro_atomic_int_init(&binner->task_status[i], 0);
	}
	for (i = 0; i < CHAIN_WORDS; i++)
		retro_atomic_int_init(&binner->chain_wake[i], 0);
	for (i = 0; i < QUEUED_PRIMS; i++)
		retro_atomic_int_init(&binner->item_refs[i], 0);
	retro_atomic_int_init(&binner->room_waiting, 0);
	retro_atomic_int_init(&binner->running, 0);
	retro_atomic_int_init(&binner->active_count, 0);

	pick_tile_size(binner, binner->max_tasks);
	binner->tile_gen            = 1;
	binner->jit_gen             = -1;
	binner->state_ring.capacity = QUEUED_STATES;
	binner->clut_ring.capacity  = QUEUED_CLUTS;
	binner->item_ring.capacity  = QUEUED_PRIMS;
	binner->max_pending_reads   = 256;

	binner->states        = (RasterizerState *)malloc(QUEUED_STATES * sizeof(RasterizerState));
	binner->notes         = (state_note_t *)calloc(QUEUED_STATES, sizeof(state_note_t));
	binner->cluts         = (u8 (*)[1024])malloc(QUEUED_CLUTS * sizeof(binner->cluts[0]));
	binner->items         = (bin_item_t *)malloc(QUEUED_PRIMS * sizeof(bin_item_t));
	binner->pending_reads = (pending_read_t *)malloc(binner->max_pending_reads * sizeof(pending_read_t));
	binner->tiles         = (tile_t *)AllocateAlignedMemory(sizeof(tile_t) * binner->tiles_x * binner->tiles_y, 64);
	if (!binner->states || !binner->notes || !binner->cluts || !binner->items || !binner->pending_reads || !binner->tiles)
	{
		binner_free(binner);
		return NULL;
	}
	for (i = 0; i < binner->tiles_x * binner->tiles_y; i++)
	{
		retro_atomic_int_init(&binner->tiles[i].head, 0);
		retro_atomic_int_init(&binner->tiles[i].tail, 0);
		retro_atomic_int_init(&binner->tiles[i].busy, 0);
	}
	return binner;
}

void binner_free(BinManager *binner)
{
	int i;

	if (!binner)
		return;
	/* A worker may still be on its way out of a task. */
	parking_wait_for_zero(&binner->running);
	for (i = 0; i < 8; i++)
		free(binner->snapshots[i].data);
	if (binner->tiles)
		FreeAlignedMemory(binner->tiles);
	free(binner->pending_reads);
	free(binner->items);
	free(binner->cluts);
	free(binner->notes);
	free(binner->states);
	free(binner);
}

const RasterizerState *binner_state(BinManager *binner)
{
	return &binner->states[binner->state_index];
}

void binner_set_dirty(BinManager *binner, SoftDirty flags)
{
	binner->dirty |= flags;
}

void binner_clear_dirty(BinManager *binner, SoftDirty flags)
{
	binner->dirty &= ~flags;
}

SoftDirty binner_get_dirty(const BinManager *binner)
{
	return binner->dirty;
}

void binner_notify_tex_flush(BinManager *binner)
{
	binner->tex_flush_gen++;
	binner->dirty |= SOFT_DIRTY_SAMPLER_TEXLIST;
}

static int jit_generation(void)
{
	return pixel_jit_clear_generation() + sampler_jit_clear_generation();
}

/* Twice as large, with the states in order from index 0. Only when nothing's drawing. */
static void grow_states(BinManager *binner)
{
	ring_t *ring           = &binner->state_ring;
	const size_t capacity  = ring->capacity;
	const size_t head      = ring->head;
	RasterizerState *states = (RasterizerState *)malloc(capacity * 2 * sizeof(*states));
	state_note_t *notes    = (state_note_t *)calloc(capacity * 2, sizeof(*notes));
	size_t i;

	if (!states || !notes)
	{
		free(states);
		free(notes);
		return;
	}
	for (i = 0; i < ring->size; i++)
	{
		states[i] = binner->states[(head + i) % capacity];
		notes[i]  = binner->notes[(head + i) % capacity];
	}
	free(binner->states);
	free(binner->notes);
	binner->states              = states;
	binner->notes               = notes;
	binner->state_index         = (u16)((binner->state_index + capacity - head) % capacity);
	binner->pending_state_index = (u16)((binner->pending_state_index + capacity - head) % capacity);
	ring->head                  = 0;
	ring->tail                  = ring->size;
	ring->capacity              = capacity * 2;
	INFO_LOG(LOG_G3D, "Software: state ring grown to %d", (int)ring->capacity);
}

/* A new current state, from gstate, unoptimized and without primitives yet. */
static void push_state(BinManager *binner)
{
	RasterizerState *state;
	int tries;

	if (ring_full(&binner->state_ring))
	{
		binner_flush(binner);
		if (binner->state_ring.capacity < MAX_QUEUED_STATES)
			grow_states(binner);
	}
	binner->creating_state = true;
	binner->state_index    = (u16)ring_push(&binner->state_ring);
	state                  = &binner->states[binner->state_index];
	memset(&binner->notes[binner->state_index], 0, sizeof(state_note_t));
	/* When new funcs are compiled, we need to flush if WX exclusive. Compiling can also clear the caches,
	 * losing the funcs picked before it, so then compute it again. */
	for (tries = 0; tries < 3; tries++)
	{
		binner->jit_gen = jit_generation();
		compute_rasterizer_state(state, binner);
		if (binner->jit_gen == jit_generation())
			break;
	}
	state->samplerID.cached.clut = binner->cluts[binner->clut_index];
	binner->creating_state       = false;
}

/* Adds a rectangle of a buffer. */
static void expand_range(dirty_range_t *range, u32 base, u32 bpp, u32 stride, const DrawingCoords *tl, const DrawingCoords *br)
{
	const u32 w = (u32)(br->x - tl->x + 1) * bpp;
	const u32 h = (u32)(br->y - tl->y + 1);
	u64 end, new_end;

	stride *= bpp;
	base   += tl->y * stride + tl->x * bpp;
	if (range->base == 0)
	{
		range->base   = base;
		range->stride = stride;
		range->width  = w;
		range->height = h;
		return;
	}

	if (range->base == base && range->stride == stride)
	{
		range->height = MAX(range->height, h);
		range->width  = MAX(range->width, w);
		return;
	}

	/* Otherwise whole rows from the lower start to the higher end, which covers both. */
	end           = (u64)range->base + (u64)(range->height - 1) * range->stride + range->width;
	new_end       = (u64)base + (u64)(h - 1) * stride + w;
	end           = MAX(end, new_end);
	range->base   = MIN(range->base, base);
	range->stride = MAX(range->stride, stride);
	range->width  = range->stride;
	if (range->stride != 0)
		range->height = (u32)((end - range->base + range->stride - 1) / range->stride);
}

/* The range read at that address, empty if it's new */
static dirty_range_t *pending_read(BinManager *binner, u32 key)
{
	pending_read_t *read;
	int i;

	for (i = 0; i < binner->num_pending_reads; i++)
		if (binner->pending_reads[i].key == key)
			return &binner->pending_reads[i].range;

	if (binner->num_pending_reads == binner->max_pending_reads)
	{
		/* Kept for the next time */
		read = (pending_read_t *)realloc(binner->pending_reads, binner->max_pending_reads * 2 * sizeof(*read));
		if (!read)
			return &binner->pending_reads[0].range;
		binner->pending_reads      = read;
		binner->max_pending_reads *= 2;
	}
	read = &binner->pending_reads[binner->num_pending_reads++];
	memset(read, 0, sizeof(*read));
	read->key = key;
	return &read->range;
}

static void mark_pending_reads(BinManager *binner, const RasterizerState *state)
{
	u32 bits;
	int i;

	if (!state->enableTextures)
		return;

	bits = textureBitsPerPixel[state->samplerID.texfmt];
	for (i = 0; i <= state->maxTexLevel; i++)
	{
		const u32 stride     = (state->texbufw[i] * bits) / 8;
		const u32 width      = (state->samplerID.cached.sizes[i].w * bits) / 8;
		const u32 h          = state->samplerID.cached.sizes[i].h;
		dirty_range_t *range = pending_read(binner, state->texaddr[i]);

		if (range->base == 0)
		{
			range->base   = state->texaddr[i];
			range->stride = stride;
			range->width  = width;
			range->height = h;
		}
		else if (range->stride * (range->height - 1) + range->width < stride * (h - 1) + width)
		{
			range->stride = MAX(range->stride, stride);
			range->width  = MAX(range->width, width);
			range->height = MAX(range->height, h);
		}
	}
}

static void scissor_corners(DrawingCoords *tl, DrawingCoords *br)
{
	tl->x = (s16)gstate_scissor_x1();
	tl->y = (s16)gstate_scissor_y1();
	br->x = (s16)MIN(gstate_scissor_x2(), gstate_region_x2());
	br->y = (s16)MIN(gstate_scissor_y2(), gstate_region_y2());
}

static INLINE u32 bytes_per_pixel(const RasterizerState *state)
{
	return state->pixelID.fbFormat == GE_FORMAT_8888 ? 4 : 2;
}

static void mark_pending_writes(BinManager *binner, const RasterizerState *state)
{
	const u32 depth_addr = gstate_depth_buf_address() & MIRROR_MASK;
	DrawingCoords tl, br;

	scissor_corners(&tl, &br);
	expand_range(&binner->pending_writes[0], gstate_frame_buf_address() & MIRROR_MASK, bytes_per_pixel(state), gstate_frame_buf_stride(), &tl, &br);
	if (state->pixelID.depthWrite)
		expand_range(&binner->pending_writes[1], depth_addr, 2, gstate_depth_buf_stride(), &tl, &br);
	else if (gstate_is_depth_test_enabled() && !gstate_is_mode_clear())
	{
		/* Testing without writing still reads the depth buffer, so a transfer into it has to wait. */
		expand_range(pending_read(binner, depth_addr), depth_addr, 2, gstate_depth_buf_stride(), &tl, &br);
	}
}

static bool pending_write_in(const dirty_range_t *range, u32 start, u32 stride, u32 w, u32 h)
{
	u32 y;

	start &= MIRROR_MASK;
	if (range->base == 0 || range->stride == 0)
		return false;
	if (start >= range->base + range->height * range->stride || start + stride * (h - 1) + w <= range->base)
		return false;

	/* Let's simply go through each line.  Might be in the stride gap. */
	for (y = 0; y < h; y++, start += stride)
	{
		const s32 offset  = (s32)(start - range->base);
		const s32 range_y = offset / (s32)range->stride;
		const u32 range_x = (u32)(offset % (s32)range->stride);

		/* If this row is either within width, or extends beyond stride, overlap. */
		if (range_y >= 0 && (u32)range_y < range->height && (range_x < range->width || range_x + w >= range->stride))
			return true;
	}
	return false;
}

bool binner_has_pending_write(const BinManager *binner, u32 start, u32 stride, u32 w, u32 h)
{
	/* We can only write to VRAM. */
	return IsVRAMAddress(start)
			&& (pending_write_in(&binner->pending_writes[0], start, stride, w, h) || pending_write_in(&binner->pending_writes[1], start, stride, w, h));
}

bool binner_has_pending_read(const BinManager *binner, u32 start, u32 stride, u32 w, u32 h)
{
	const u32 size = stride * (h - 1) + w;
	int i;

	/* Ignore VRAM mirrors, or only regular RAM mirrors. */
	start &= IsVRAMAddress(start) ? MIRROR_MASK : 0x3FFFFFFF;
	for (i = 0; i < binner->num_pending_reads; i++)
	{
		const dirty_range_t *range = &binner->pending_reads[i].range;

		/* Stride gaps are uncommon with reads, so don't bother. */
		if (start < range->base + range->height * range->stride && start + size > range->base)
			return true;
	}
	return false;
}

static bool has_texture_write(const BinManager *binner, const RasterizerState *state)
{
	u32 bits;
	int i;

	if (!state->enableTextures)
		return false;

	bits = textureBitsPerPixel[state->samplerID.texfmt];
	for (i = 0; i <= state->maxTexLevel; i++)
	{
		if (binner_has_pending_write(binner, state->texaddr[i], state->texbufw[i] * bits / 8,
				state->samplerID.cached.sizes[i].w * bits / 8, state->samplerID.cached.sizes[i].h))
			return true;
	}
	return false;
}

void binner_update_state(BinManager *binner)
{
	const SoftDirty state_dirty = SOFT_DIRTY_PIXEL_ALL | SOFT_DIRTY_SAMPLER_ALL | SOFT_DIRTY_RAST_ALL;
	const bool had_depth        = binner->pending_writes[1].base != 0;

	/* A JIT clear frees the code the current state's function pointers point into. */
	if ((binner->dirty & state_dirty) || binner->jit_gen != jit_generation())
	{
		push_state(binner);
		binner->dirty &= ~state_dirty;
	}

	if (binner->dirty & SOFT_DIRTY_BINNER_RANGE)
	{
		DrawingCoords tl, br;

		binner->draw_target_addr = gstate_frame_buf_address();
		scissor_corners(&tl, &br);
		binner->scissor.x1 = tl.x * SCREEN_SCALE_FACTOR;
		binner->scissor.y1 = tl.y * SCREEN_SCALE_FACTOR;
		binner->scissor.x2 = br.x * SCREEN_SCALE_FACTOR + SCREEN_SCALE_FACTOR - 1;
		binner->scissor.y2 = br.y * SCREEN_SCALE_FACTOR + SCREEN_SCALE_FACTOR - 1;

		/* Pixels past the stride land in the next row, which another task may be drawing (Tokimeki
		 * Memorial's 128 wide blur buffer under a full screen scissor). */
		binner->past_stride = br.x >= gstate_frame_buf_stride();

		/* Okay, now update what's pending. Texturing from it is ordered per primitive (needs_order), so
		 * whether the texture overlaps has to be decided again. */
		mark_pending_writes(binner, binner_state(binner));
		binner->dirty |= SOFT_DIRTY_BINNER_OVERLAP;
		binner->dirty &= ~SOFT_DIRTY_BINNER_RANGE;
	}

	if (binner->dirty & SOFT_DIRTY_BINNER_OVERLAP)
	{
		const RasterizerState *state = binner_state(binner);

		/* This is a good place to record any dependencies for block transfer overlap. */
		mark_pending_reads(binner, state);

		/* Drawing that textures from its target, or with a scissor past the stride, stays threaded: a
		 * primitive that reads what's being drawn or reaches past the stride is drawn alone, in order (item_queued). */
		binner->self_render = has_texture_write(binner, state);

		/* Lastly, we have to check if we're newly writing depth we were texturing before.
		 * This happens in Call of Duty (depth clear after depth texture), for example. */
		if (!had_depth && state->pixelID.depthWrite)
		{
			const ring_t *ring = &binner->state_ring;
			size_t i;

			for (i = 0; i < ring->size; i++)
			{
				if (!has_texture_write(binner, &binner->states[(ring->head + i) % ring->capacity]))
					continue;
				binner_flush(binner);
				/* The flush forgot what this draw writes and reads, so record it again. */
				mark_pending_writes(binner, state);
				mark_pending_reads(binner, state);
				binner->dirty &= ~SOFT_DIRTY_BINNER_RANGE;
				break;
			}
		}
		binner->dirty &= ~SOFT_DIRTY_BINNER_OVERLAP;
	}
	binner->notes[binner->state_index].self_texture  = binner->self_render;
	binner->notes[binner->state_index].tex_flush_gen = binner->tex_flush_gen;
}

/* Copies what changed of a texture that is drawn to, or all of it. */
static bool update_snapshot(BinManager *binner, snapshot_t *snapshot, const RasterizerState *state, u32 addr, const u8 *src, size_t bytes)
{
	if (!binner->self_tex_valid || snapshot->addr != addr || snapshot->size != bytes)
	{
		if (snapshot->capacity < bytes)
		{
			u8 *data = (u8 *)realloc(snapshot->data, bytes);

			if (!data)
				return false;
			snapshot->data     = data;
			snapshot->capacity = bytes;
		}
		memcpy(snapshot->data, src, bytes);
		snapshot->size = bytes;
		snapshot->addr = addr;
	}
	else
	{
		/* Only what the previous primitive drew has changed: its columns, in its rows (by address, so a
		 * pixel past the stride is in the next row's bytes). */
		const BinCoords *last   = &binner->self_tex_last_range;
		const DrawingCoords tl  = screen_to_drawing(last->x1, last->y1);
		const DrawingCoords br  = screen_to_drawing(last->x2, last->y2);
		const u32 bpp           = bytes_per_pixel(state);
		const s64 tex_start     = addr & MIRROR_MASK;
		int y;

		for (y = tl.y; y <= br.y; y++)
		{
			const s64 row = (s64)(binner->draw_target_addr & MIRROR_MASK) + (s64)y * state->pixelID.cached.framebufStride * bpp - tex_start;
			s64 start     = row + (s64)tl.x * bpp;
			s64 end       = row + (s64)(br.x + 1) * bpp;

			start = MAX(start, 0);
			end   = MIN(end, (s64)bytes);
			if (start < end)
				memcpy(snapshot->data + start, src + start, (size_t)(end - start));
		}
	}
	return true;
}

/* The GE samples through its texture cache, so a primitive that textures from the buffer it draws to
 * mostly sees that buffer as it was before the primitive (exp81, exp159, exp160). The cache actually
 * fills 8-row blocks as the primitive first reads them, so rows drawn before then show through; this
 * doesn't model that. A texture that fits in the 8 KB cache stays there until TEXFLUSH, so later
 * primitives and draws see it as it was when first read (FF Type-0's 16x16 4444 blur, three passes over
 * one buffer without a flush). */
static const RasterizerState *self_texture_snapshot(BinManager *binner, const bin_item_t *item, const RasterizerState *state)
{
	const u32 bits          = textureBitsPerPixel[state->samplerID.texfmt];
	const u32 tex_flush_gen = binner->notes[item->state_index].tex_flush_gen;
	RasterizerState *copy   = &binner->self_tex_state;
	u32 total               = 0;
	bool same               = true;
	bool cache_sized;
	int i;

	*copy = *state;
	for (i = 0; i <= state->maxTexLevel; i++)
	{
		const u32 h = state->samplerID.cached.sizes[i].h;

		total += state->samplerID.cached.sizes[i].w * bits / 8 * h;
		same   = same && binner->snapshots[i].addr == state->texaddr[i] && binner->snapshots[i].size == state->texbufw[i] * bits / 8 * h;
	}
	cache_sized = total <= 8192;
	if (cache_sized && binner->self_tex_cached && same && binner->self_tex_flush_gen == tex_flush_gen)
	{
		for (i = 0; i <= state->maxTexLevel; i++)
			if (binner->snapshots[i].size)
				copy->texptr[i] = binner->snapshots[i].data;
		return copy;
	}
	if (cache_sized && !(binner->self_tex_cached && same))
		binner->self_tex_valid = false;
	binner->self_tex_cached    = cache_sized;
	binner->self_tex_flush_gen = tex_flush_gen;

	for (i = 0; i <= state->maxTexLevel; i++)
	{
		const u32 bytes = state->texbufw[i] * bits / 8 * state->samplerID.cached.sizes[i].h;

		if (state->texptr[i] && IsValidRange(state->texaddr[i], bytes)
				&& update_snapshot(binner, &binner->snapshots[i], state, state->texaddr[i], state->texptr[i], bytes))
			copy->texptr[i] = binner->snapshots[i].data;
	}

	/* A depth write could change the texture outside the color rows, so then copy all of it each time. */
	binner->self_tex_valid      = !state->pixelID.depthWrite;
	binner->self_tex_last_range = item->range;
	return copy;
}

void binner_update_clut(BinManager *binner, const void *src)
{
	if (ring_full(&binner->clut_ring))
		binner_flush(binner);
	binner->clut_index = (u16)ring_push(&binner->clut_ring);
	memcpy(binner->cluts[binner->clut_index], src, sizeof(binner->cluts[0]));
}

/* Adds a primitive's vertex flags to the current state. The threads may already be drawing with that one, and
 * read its flags: then it is left as it is, and the primitive starts a new, unoptimized state instead. */
static void add_flags(BinManager *binner, u32 flags)
{
	RasterizerState *state = &binner->states[binner->state_index];

	if ((state->flags | flags) == state->flags)
		return;
	if (binner->notes[binner->state_index].live_gen == binner->tile_gen)
	{
		const state_note_t note = binner->notes[binner->state_index];

		push_state(binner);
		binner->notes[binner->state_index].self_texture  = note.self_texture;
		binner->notes[binner->state_index].tex_flush_gen = note.tex_flush_gen;
	}
	binner->states[binner->state_index].flags |= flags;
}

static void reclaim_items(BinManager *binner)
{
	ring_t *ring = &binner->item_ring;

	while (ring->size && ring->head != binner->distribute_pos && retro_atomic_load_acquire_int(&binner->item_refs[ring->head]) == 0)
		ring_pop(ring);
}

/* What make_room() waits for: an item that was drawn, or a tile with work that no worker has. This is the GPU thread's own
 * view: it is the only writer of active_count and tail. */
static bool room_or_work(void *arg)
{
	BinManager *binner = (BinManager *)arg;
	const int count    = retro_atomic_load_relaxed_int(&binner->active_count);
	int i;

	reclaim_items(binner);
	if (!ring_full(&binner->item_ring))
		return true;
	for (i = 0; i < count; i++)
	{
		tile_t *tile = &binner->tiles[binner->active_tiles[i]];

		if (retro_atomic_load_acquire_int(&tile->head) != retro_atomic_load_relaxed_int(&tile->tail) && !retro_atomic_load_acquire_int(&tile->busy))
			return true;
	}
	return false;
}

/* The queue is full: with threads, wait for drawn items to free up, helping with the drawing. */
static void make_room(BinManager *binner)
{
	drain(binner);
	if (binner->max_tasks <= 1)
		return;
	reclaim_items(binner);
	while (ring_full(&binner->item_ring))
	{
		if (!process_tiles(binner, 0))
		{
			/* Every tile with work is held by a worker. Park until one lets go of a tile
			 * (workers only notify while room_waiting is up) or room frees up. */
			retro_atomic_store_release_int(&binner->room_waiting, 1);
			retro_atomic_thread_fence_seq_cst();
			parking_wait(&binner->room_waiting, room_or_work, binner);
			retro_atomic_store_relaxed_int(&binner->room_waiting, 0);
		}
		reclaim_items(binner);
	}
}

static void optimize_pending_states(BinManager *binner)
{
	const size_t capacity = binner->state_ring.capacity;
	size_t i              = binner->pending_state_index;
	size_t last           = binner->state_index;

	binner->pending_state_index = binner->state_index;
	/* We can sometimes hit this when compiling new funcs while creating a state.
	 * At that point, the state isn't loaded fully yet, so don't touch it. */
	if (binner->creating_state)
	{
		if (i == last)
			return;
		last = (last + capacity - 1) % capacity;
	}

	for (;; i = (i + 1) % capacity)
	{
		/* The threads may be drawing with it. */
		if (binner->notes[i].live_gen != binner->tile_gen)
			optimize_raster_state(&binner->states[i]);
		if (i == last)
			break;
	}
}

/* The tiles that a range touches */
static BinCoords range_tiles(const BinManager *binner, const BinCoords *range)
{
	BinCoords tiles;

	tiles.x1 = clamp_int(range->x1 >> binner->tile_shift_x, 0, binner->tiles_x - 1);
	tiles.x2 = clamp_int(range->x2 >> binner->tile_shift_x, 0, binner->tiles_x - 1);
	tiles.y1 = clamp_int(range->y1 >> binner->tile_shift_y, 0, binner->tiles_y - 1);
	tiles.y2 = clamp_int(range->y2 >> binner->tile_shift_y, 0, binner->tiles_y - 1);
	return tiles;
}

/* Puts the items before that index in the tiles. */
static void distribute_to(BinManager *binner, size_t end)
{
	binner->undistributed = 0;

	while (binner->distribute_pos != end)
	{
		const size_t index     = binner->distribute_pos;
		const bin_item_t *item = &binner->items[index];
		const BinCoords tiles  = range_tiles(binner, &item->range);
		int tx, ty;

		/* From now on the threads may draw with it, so it doesn't change (add_flags). */
		binner->notes[item->state_index].live_gen = binner->tile_gen;
		/* Set before any tile can draw it. */
		retro_atomic_store_relaxed_int(&binner->item_refs[index], (tiles.x2 - tiles.x1 + 1) * (tiles.y2 - tiles.y1 + 1));
		for (ty = tiles.y1; ty <= tiles.y2; ty++)
		{
			for (tx = tiles.x1; tx <= tiles.x2; tx++)
			{
				const int t    = ty * binner->tiles_x + tx;
				tile_t *tile   = &binner->tiles[t];
				const u32 tail = (u32)retro_atomic_load_relaxed_int(&tile->tail);

				tile->items[tail % QUEUED_PRIMS] = (u16)index;
				binner->entries_since_wake++;
				retro_atomic_store_release_int(&tile->tail, (int)(tail + 1));
				if (!binner->tile_active[t])
				{
					const int count = retro_atomic_load_relaxed_int(&binner->active_count);

					binner->tile_active[t]      = true;
					binner->active_tiles[count] = (u16)t;
					retro_atomic_store_release_int(&binner->active_count, count + 1);
				}
			}
		}
		binner->distribute_pos = index + 1 == QUEUED_PRIMS ? 0 : index + 1;
	}
}

/* Draws all that is in the tiles. */
static void finish_tiles(BinManager *binner)
{
	int count, i;

	/* Help with the drawing, then wait for what the threads are still on. */
	while (process_tiles(binner, 0))
	{
	}
	parking_wait_for_zero(&binner->running);

	/* Workers are all done here, so relaxed is enough; their next run is enqueued after this. */
	count = retro_atomic_load_relaxed_int(&binner->active_count);
	for (i = 0; i < count; i++)
	{
		const int t = binner->active_tiles[i];

		retro_atomic_store_relaxed_int(&binner->tiles[t].head, 0);
		retro_atomic_store_relaxed_int(&binner->tiles[t].tail, 0);
		binner->tile_active[t] = false;
	}
	retro_atomic_store_relaxed_int(&binner->active_count, 0);
	binner->entries_since_wake = 0;
	binner->tile_gen++;
}

/* Nothing is queued any more, and no tile is marked. */
static void reset_items(BinManager *binner)
{
	ring_reset(&binner->item_ring);
	binner->distribute_pos = 0;
	binner->undistributed  = 0;
	memset(binner->tile_writes, 0, sizeof(binner->tile_writes));
	if (binner->any_tile_reads)
		memset(binner->tile_reads, 0, sizeof(binner->tile_reads));
	binner->any_tile_reads = false;
}

typedef struct split_t
{
	const bin_item_t *item;
	const RasterizerState *state;
} split_t;

static void draw_band(void *arg, int lower, int upper)
{
	const split_t *split = (const split_t *)arg;
	BinCoords band       = split->item->range;
	const int end        = band.y1 + upper * SCREEN_SCALE_FACTOR * 2 - 1;

	band.y1 += lower * SCREEN_SCALE_FACTOR * 2;
	band.y2  = MIN(end, band.y2);
	draw_item(split->item, &band, split->state);
}

/* One thread draws in order, primitive after primitive, for one that textures from what it draws to (from a
 * snapshot taken before it, see self_texture_snapshot). Within a primitive each pixel only reads the snapshot
 * and its own pixel, so a large one is still drawn by several threads, in bands of rows. Not when pixels
 * can wrap past the stride into a row another band draws. */
static void draw_split(BinManager *binner, const bin_item_t *item)
{
	const BinCoords *range = &item->range;
	const int row_pairs    = (range->y2 - range->y1 + SCREEN_SCALE_FACTOR * 2) / (SCREEN_SCALE_FACTOR * 2);
	const int width        = (range->x2 - range->x1 + SCREEN_SCALE_FACTOR) / SCREEN_SCALE_FACTOR;
	split_t split;

	split.item  = item;
	split.state = &binner->states[item->state_index];
	if (binner->notes[item->state_index].self_texture)
		split.state = self_texture_snapshot(binner, item, split.state);
	else
		binner->self_tex_valid = false;

	/* Bands start an even number of rows from the top, so the 2x2 quads are the same as unsplit. */
	if (item->type == BIN_LINE || item->type == BIN_POINT || binner->past_stride || row_pairs < 2 * SPLIT_MIN_ROW_PAIRS || width * row_pairs * 2 < SPLIT_MIN_PIXELS)
		draw_item(item, range, split.state);
	else
		parallel_range(draw_band, &split, 0, row_pairs, SPLIT_MIN_ROW_PAIRS);
}

static void drain(BinManager *binner)
{
	/* Let's try to optimize states, if we can. */
	optimize_pending_states(binner);

	/* Also when switching to one thread: what's left goes to the tiles, which hold the earlier items. */
	if (binner->max_tasks > 1 || retro_atomic_load_relaxed_int(&binner->active_count) != 0)
	{
		distribute_to(binner, binner->item_ring.tail);
		/* Waking threads costs more than drawing a little: the flush draws that itself. */
		if (binner->entries_since_wake >= WAKE_ENTRIES)
		{
			wake_tasks(binner);
			binner->entries_since_wake = 0;
		}
		return;
	}

	/* Anything (transfers, the CPU) may have written memory since the last drain. */
	binner->self_tex_valid = false;
	while (binner->item_ring.size)
	{
		draw_split(binner, &binner->items[binner->item_ring.head]);
		ring_pop(&binner->item_ring);
	}
	binner->distribute_pos = binner->item_ring.tail;
}

/* The newest queued primitive needs order (needs_order): draw everything before it, then it alone (one that
 * textures from what's drawn sees a snapshot of the texture as it was before it). */
static void drain_dependent(BinManager *binner)
{
	const size_t last = (binner->item_ring.tail + QUEUED_PRIMS - 1) % QUEUED_PRIMS;

	/* Also for this primitive's flags. */
	optimize_pending_states(binner);
	distribute_to(binner, last);
	if (retro_atomic_load_relaxed_int(&binner->active_count) != 0)
	{
		if (binner->entries_since_wake >= WAKE_ENTRIES)
			wake_tasks(binner);
		finish_tiles(binner);
		/* The tiles drew what the snapshot may have seen before. */
		binner->self_tex_valid = false;
	}

	draw_split(binner, &binner->items[last]);
	reset_items(binner);
}

void soft_jit_flush_binner(void *binner)
{
	binner_flush((BinManager *)binner);
}

void binner_flush(BinManager *binner)
{
	if (!binner->queued_since_flush)
	{
		/* Nothing queued, so nothing refers to the older states and CLUTs. Trim them anyway: callers
		 * flush because one of these rings is full, and push into it right after. */
		ring_trim(&binner->state_ring);
		ring_trim(&binner->clut_ring);
		return;
	}

	drain(binner);
	finish_tiles(binner);
	/* The CPU and transfers may write memory after a flush. */
	binner->self_tex_valid = false;

	reset_items(binner);
	ring_trim(&binner->state_ring);
	ring_trim(&binner->clut_ring);

	pixel_jit_flush();
	sampler_jit_flush();

	binner->queued_since_flush     = false;
	binner->pending_writes[0].base = 0;
	binner->pending_writes[1].base = 0;
	binner->num_pending_reads      = 0;

	/* We'll need to set the pending writes and reads again, since we just flushed it. */
	binner->dirty |= SOFT_DIRTY_BINNER_RANGE | SOFT_DIRTY_BINNER_OVERLAP;
}

/* Marks the tiles of the render target that a texel region's memory falls in, or, without marks, whether any of them is
 * written. */
static bool target_tiles(BinManager *binner, const RasterizerState *state, const dirty_range_t *region, bool mark)
{
	const u32 bpp       = bytes_per_pixel(state);
	const u32 fb_stride = state->pixelID.cached.framebufStride * bpp;
	const s64 fb_base   = binner->draw_target_addr & MIRROR_MASK;
	const s64 end_y     = binner->tiles_y * binner->tile_h;
	int last_ty         = -1;
	int last_tx1        = -1;
	int last_tx2        = -1;
	u32 r;

	if (fb_stride == 0)
		return false;
	for (r = 0; r < region->height; r++)
	{
		const s64 start = (s64)(region->base & MIRROR_MASK) + (s64)r * region->stride - fb_base;
		const s64 off1  = start + region->width - 1;
		const s64 off0  = MAX(start, 0);
		s64 y           = off0 / fb_stride;
		const s64 y1    = off1 / fb_stride;
		int tx1         = 0;
		int tx2         = 1023;

		if (off1 < 0)
			continue;
		if (y >= end_y)
			break;
		if (y == y1)
		{
			tx1 = (int)((off0 % fb_stride) / bpp);
			tx2 = (int)((off1 % fb_stride) / bpp);
		}
		tx1 = MIN(tx1 / binner->tile_w, binner->tiles_x - 1);
		tx2 = MIN(tx2 / binner->tile_w, binner->tiles_x - 1);
		for (; y <= y1 && y < end_y; y++)
		{
			const int ty = (int)(y / binner->tile_h);

			if (ty == last_ty && tx1 == last_tx1 && tx2 == last_tx2)
				continue;
			last_ty  = ty;
			last_tx1 = tx1;
			last_tx2 = tx2;
			if (mark)
				memset(binner->tile_reads + ty * binner->tiles_x + tx1, 1, tx2 - tx1 + 1);
			else if (memchr(binner->tile_writes + ty * binner->tiles_x + tx1, 1, tx2 - tx1 + 1))
				return true;
		}
	}
	return false;
}

static void texel_span(float low, float high, int size, bool clamp, int *first, int *last)
{
	*first = (int)floorf(low) - 1;
	*last  = (int)floorf(high) + 1;
	if (clamp)
	{
		*first = MAX(*first, 0);
		*last  = MIN(*last, size - 1);
	}
	else if (*first < 0 || *last >= size)
	{
		*first = 0;
		*last  = size - 1;
	}
}

/* The texels a primitive that textures from what's being drawn reads, as memory rows: within its vertices'
 * coordinates (also with perspective), plus the bilinear neighbors. False for anything less simple, which is
 * then treated as reading what's drawn. */
static bool self_read_region(const RasterizerState *state, const bin_item_t *item, dirty_range_t *region)
{
	const u32 addr = state->texaddr[0];
	const int w    = state->samplerID.cached.sizes[0].w;
	const int h    = state->samplerID.cached.sizes[0].h;
	const u32 bits = textureBitsPerPixel[state->samplerID.texfmt];
	const int count = item->type == BIN_TRIANGLE ? 3 : 2;
	float low[2], high[2];
	int u0, u1, v0, v1;
	u32 start;
	int i, c;

	if (!state->enableTextures || state->maxTexLevel != 0 || state->textureProj || state->samplerID.swizzle)
		return false;
	if (state->samplerID.texfmt >= GE_TFMT_DXT1)
		return false;
	/* Plain VRAM, not the depth mirrors. */
	if ((addr & 0x0FE00000) != 0x04000000)
		return false;
	/* A texture that fits the GE's texture cache can stay cached across draws (self_texture_snapshot). */
	if (w > 512 || h > 512 || (u32)w * h * bits / 8 <= 8192)
		return false;
	if (item->type != BIN_TRIANGLE && item->type != BIN_RECT && item->type != BIN_SPRITE)
		return false;

	for (c = 0; c < 2; c++)
	{
		low[c]  = item->v[0].tex[c];
		high[c] = item->v[0].tex[c];
		for (i = 1; i < count; i++)
		{
			low[c]  = MIN(item->v[i].tex[c], low[c]);
			high[c] = MAX(item->v[i].tex[c], high[c]);
		}
		if (!state->throughMode)
		{
			low[c]  *= c == 0 ? w : h;
			high[c] *= c == 0 ? w : h;
		}
		if (!(low[c] >= -1024.0f && high[c] <= 1024.0f))
			return false;
	}
	texel_span(low[0], high[0], w, state->samplerID.clampS, &u0, &u1);
	texel_span(low[1], high[1], h, state->samplerID.clampT, &v0, &v1);
	if (u0 > u1 || v0 > v1)
		return false;

	start          = u0 * bits / 8;
	region->stride = state->texbufw[0] * bits / 8;
	region->width  = ((u1 + 1) * bits + 7) / 8 - start;
	region->base   = addr + v0 * region->stride + start;
	region->height = v1 - v0 + 1;
	return true;
}

/* Whether a primitive has to be drawn after all queued ones and before the next: one whose pixels past the
 * stride land in the next row (which another tile may be drawing), one that writes what a queued primitive
 * still has to read, and one that textures from what's drawn, reading texels a queued primitive (or itself)
 * writes. Otherwise it's queued, and what it writes and reads is noted for the next ones. */
static bool needs_order(BinManager *binner, const bin_item_t *item)
{
	const RasterizerState *state = &binner->states[item->state_index];
	const BinCoords tiles        = range_tiles(binner, &item->range);
	const int count              = tiles.x2 - tiles.x1 + 1;
	dirty_range_t region;
	int ty;

	if (binner->past_stride && item->range.x2 / SCREEN_SCALE_FACTOR >= (int)state->pixelID.cached.framebufStride)
		return true;

	if (binner->any_tile_reads)
	{
		for (ty = tiles.y1; ty <= tiles.y2; ty++)
			if (memchr(binner->tile_reads + ty * binner->tiles_x + tiles.x1, 1, count))
				return true;
	}
	for (ty = tiles.y1; ty <= tiles.y2; ty++)
		memset(binner->tile_writes + ty * binner->tiles_x + tiles.x1, 1, count);

	if (!binner->self_render)
		return false;
	if (!self_read_region(state, item, &region))
		return true;
	/* The depth buffer isn't in the tile marks. */
	if (pending_write_in(&binner->pending_writes[1], region.base, region.stride, region.width, region.height))
		return true;
	if (target_tiles(binner, state, &region, false))
		return true;
	target_tiles(binner, state, &region, true);
	binner->any_tile_reads = true;
	return false;
}

/* Queues a primitive, and draws it now, alone, or later in a batch. */
static void add_item(BinManager *binner, bin_type_t type, const VertexData *v0, const VertexData *v1, const VertexData *v2)
{
	const int mask = SCREEN_SCALE_FACTOR - 1;
	BinCoords range;
	bin_item_t *item;
	u32 flags;

	range.x1 = range.x2 = v0->screenpos.x;
	range.y1 = range.y2 = v0->screenpos.y;
	if (v1)
	{
		range.x1 = MIN(range.x1, v1->screenpos.x);
		range.y1 = MIN(range.y1, v1->screenpos.y);
		range.x2 = MAX(range.x2, v1->screenpos.x);
		range.y2 = MAX(range.y2, v1->screenpos.y);
	}
	if (v2)
	{
		range.x1 = MIN(range.x1, v2->screenpos.x);
		range.y1 = MIN(range.y1, v2->screenpos.y);
		range.x2 = MAX(range.x2, v2->screenpos.x);
		range.y2 = MAX(range.y2, v2->screenpos.y);
	}
	range.x1 &= ~mask;
	range.y1 &= ~mask;
	range.x2 |= mask;
	range.y2 |= mask;

	/* Was it fully outside the scissor? */
	range = intersect(&range, &binner->scissor);
	if (range_invalid(&range))
		return;

	if (ring_full(&binner->item_ring))
		make_room(binner);
	switch (type)
	{
	case BIN_TRIANGLE:
		flags = vertex_flags_triangle(binner_state(binner), v0, v1, v2);
		break;
	case BIN_LINE:
		flags = vertex_flags_line(binner_state(binner), v0, v1);
		break;
	case BIN_POINT:
		flags = vertex_flags_point(v0);
		break;
	default:
		flags = vertex_flags_rect(v0, v1);
		break;
	}
	add_flags(binner, flags);

	item              = &binner->items[ring_push(&binner->item_ring)];
	item->type        = type;
	item->state_index = binner->state_index;
	item->range       = range;
	item->v[0]        = *v0;
	if (v1)
		item->v[1] = *v1;
	if (v2)
		item->v[2] = *v2;

	binner->queued_since_flush = true;
	if (binner->max_tasks == 1)
		drain(binner);
	else if (needs_order(binner, item))
		drain_dependent(binner);
	else if (++binner->undistributed >= DISTRIBUTE_BATCH)
		drain(binner);
}

void binner_add_triangle(BinManager *binner, const VertexData *v0, const VertexData *v1, const VertexData *v2)
{
	const s64 x1 = v0->screenpos.x - v1->screenpos.x;
	const s64 y1 = v0->screenpos.y - v1->screenpos.y;
	const s64 x2 = v0->screenpos.x - v2->screenpos.x;
	const s64 y2 = v0->screenpos.y - v2->screenpos.y;

	/* Drop primitives which are not in CCW order by checking the cross product, and ones with zero
	 * area, which light no pixels even on an edge through pixel centers (gpu/probe exp118).
	 * In 64 bits: with vertices far apart in the 4096 pixel space the products overflow 32 (gpu/probe exp132). */
	if (x1 * y2 - y1 * x2 > 0)
		add_item(binner, BIN_TRIANGLE, v0, v1, v2);
}

void binner_add_clear_rect(BinManager *binner, const VertexData *v0, const VertexData *v1)
{
	add_item(binner, BIN_CLEAR_RECT, v0, v1, NULL);
}

void binner_add_rect(BinManager *binner, const VertexData *v0, const VertexData *v1)
{
	add_item(binner, BIN_RECT, v0, v1, NULL);
}

void binner_add_sprite(BinManager *binner, const VertexData *v0, const VertexData *v1)
{
	add_item(binner, BIN_SPRITE, v0, v1, NULL);
}

void binner_add_line(BinManager *binner, const VertexData *v0, const VertexData *v1)
{
	add_item(binner, BIN_LINE, v0, v1, NULL);
}

void binner_add_point(BinManager *binner, const VertexData *v0)
{
	add_item(binner, BIN_POINT, v0, NULL, NULL);
}
