/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* The device core of Common/GPU/D3D12/psp_d3d12.h on deko3d, the graphics API
 * of the Nintendo Switch, and on the Switch 2's drako3d: docs/deko3d.md. C89.
 *
 * deko3d's release library ends the process on any error it meets and has no
 * other way to report one. So memory is allocated here and handed over, and
 * room for a command is made sure of before it is recorded.
 *
 * There are no pipeline states: a pipeline is its shaders, which are all in
 * the GPU's memory from the start, and the state it sets. Nothing is ever
 * held, and there is no cache of keys. */

#include <malloc.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/GPU/D3D12/D3D12ShaderBank.h"
#include "Common/GPU/D3D12/psp_d3d12.h"
#include "Common/GPU/Deko3D/psp_deko3d_library.h"

#define SLOTS_MIN       3
#define SLOTS_MAX       8
#define CHUNKS_MAX      64
#ifndef PDK3D_CHUNK_BYTES
#define PDK3D_CHUNK_BYTES (1024u * 1024u)
#endif
#ifndef PDK3D_COMMAND_BYTES
#define PDK3D_COMMAND_BYTES (128u * 1024u)
#endif
#define TARGETS_MAX     9
#define RETIRED_MAX     64
#define TEXTURES_MAX    32768 /* image descriptors: two for a texture */
#define SAMPLERS_MAX    2048
#define SPEC_BLOCKS     4096
#define SPEC_BYTES      256
#define UNIFORM_BYTES   1024u /* what a bound block can be read of */
/* The images' memory: blocks shared by the textures, and memory of its own for
 * what is drawn into and for what is larger than half a block. */
#define HEAP_BLOCKS     64
#define HEAP_BYTES      (8u * 1024u * 1024u)
#define RANGES_MAX      16384
#define NO_RANGE        0xffffu
/* Textures kept on release for the next of the same shape (psp_d3d12.c). */
#define RECYCLE_MAX     512
#define RECYCLE_BYTES   (32u * 1024u * 1024u)
#define RECYCLE_FRAMES  600u
/* A full barrier takes two pieces of the list deko3d keeps beside the commands,
 * in runs of 1 KB with room for some 60, of which dkCmdBufClear() loses all but
 * the last: after this many the list is given to the GPU and begun again. */
#define LIST_PIECES     48u

/* The commands' sizes: what deko3d 0.5.0 asks its list for each. */
#define WORDS(n)         ((n) * 4u)
#define COST_SHADERS     WORDS(64)
#define COST_TEXTURE     WORDS(4)
#define COST_UNIFORM     WORDS(8)
#define COST_SCISSOR     WORDS(3)
#define COST_VTX_STATE   WORDS(33 + 19)
#define COST_VTX_BUFFER  WORDS(5)
#define COST_IDX_BUFFER  WORDS(5)
#define COST_RASTERIZER  WORDS(15)
#define COST_COLOR       WORDS(5)
#define COST_WRITE       WORDS(2)
#define COST_BLEND       WORDS(7)
#define COST_BLEND_CONST WORDS(5)
#define COST_DEPTH       WORDS(3)
#define COST_STENCIL     WORDS(6)
#define COST_BARRIER     WORDS(12)
#define COST_COPY        WORDS(28)
#define COST_CLEAR       WORDS(13)
#define COST_TARGET      WORDS(2 + 9 + 7 + 26 + 4)
#define COST_VIEWPORT    WORDS(12)
#define COST_DRAW        WORDS(8)
#define COST_SETS        WORDS(8)
#define COST_REGISTER    WORDS(2)
/* A draw with everything it can have changed, and the barrier before it. */
#define DRAW_ROOM        1536u
/* (what a list keeps back for the barrier that ends it) */
#define COMMAND_MARGIN   256u

#define DIRTY_TARGET   1u
#define DIRTY_VIEWPORT 2u
#define DIRTY_SCISSOR  4u
#define DIRTY_BLEND    8u
#define DIRTY_STENCIL  16u
#define DIRTY_VB       32u
#define DIRTY_IB       64u
#define DIRTY_PIPELINE 128u
#define DIRTY_ALL      255u

#define STAGES   2
#define UNIFORMS 5 /* the bank's bindings: 0 thin3d's, 2 the specialization words, 3 and 4 the game's */
#define UNITS    4
#define BINDING_SPEC 2

#define DEAD_TEXTURE  0
#define DEAD_BUFFER   1
#define DEAD_PIPELINE 2

/* What is released once the GPU has run the list that may use it. */
typedef struct pdk3d_dead
{
	struct pdk3d_dead *next;
	unsigned serial;
	int kind;
} pdk3d_dead_t;

typedef struct pdk3d_memory
{
	DkMemBlock block;
	void *storage;
	uint8_t *cpu;
	DkGpuAddr gpu;
	uint32_t size;
} pdk3d_memory_t;

struct pd3d12_texture
{
	pdk3d_dead_t dead;
	DkImage image;
	pd3d12_texture_desc_t desc;
	pdk3d_memory_t own;
	uint32_t heap_offset, heap_size; /* size 0: memory of its own */
	uint16_t heap_block;
	int descriptor;
	int descriptor_array;      /* the same as an array of one: some shaders read it so */
	unsigned drawn, sampled;   /* the count of fragment barriers when it last was */
	unsigned given;            /* a backbuffer: the sync index it was handed over under, plus one */
};

struct pd3d12_buffer
{
	pdk3d_dead_t dead;
	uint8_t *shadow;
	size_t size;
	uint64_t address;
	unsigned address_serial;
};

struct pd3d12_layout
{
	unsigned count;
	pd3d12_binding_t bindings[PD3D12_PARAMS_MAX];
	int sampler[PD3D12_PARAMS_MAX]; /* a texture's: the parameter of its sampler */
};

struct pd3d12_pipeline
{
	pdk3d_dead_t dead;
	pd3d12_layout_t *layout;
	unsigned vs, ps;
	unsigned planes; /* the distances the vertex shader clips by, and culls by in the high four bits */
	unsigned arrays; /* the texture bindings the pixel shader reads as arrays */
	unsigned stride;
	unsigned spec_param;
	uint64_t spec_address;
	DkPrimitive primitive;
	unsigned attribute_count;
	DkVtxAttribState attributes[DK_MAX_VERTEX_ATTRIBS];
	DkRasterizerState raster;
	DkColorState color;
	DkColorWriteState write;
	DkBlendState blend;
	DkDepthStencilState depth;
	uint8_t stencil_read_mask, stencil_write_mask;
};

/* A frame's commands and the memory they read. */
typedef struct pdk3d_slot
{
	DkCmdBuf cmd;
	DkFence fence;
	bool pending;
	unsigned serial;
	pdk3d_memory_t commands[CHUNKS_MAX];
	unsigned command_count, command;
	uint32_t command_used;
	pdk3d_memory_t chunks[CHUNKS_MAX];
	unsigned chunk_count, chunk;
	size_t used;
} pdk3d_slot_t;

typedef struct pdk3d_param
{
	pd3d12_texture_t *texture;
	uint64_t address;
	unsigned sampler;
} pdk3d_param_t;

/* A free range of a heap block, in the order of the offsets. */
typedef struct pdk3d_range
{
	uint32_t offset, size;
	uint16_t next;
} pdk3d_range_t;

struct pd3d12
{
	pd3d12_log_t log;
	void *user;
	const struct retro_hw_render_interface_deko3d *iface;
	DkDevice device;
	DkQueue queue;
	bool target_backbuffer;
	bool warned_room;
	bool descriptors_new; /* since the GPU last dropped its copies */
	bool copied, drawn;   /* since the last full barrier */
	bool list_open;

	pdk3d_slot_t slots[SLOTS_MAX];
	unsigned slot_count, slot;
	unsigned serial, serial_done;
	unsigned pieces;
	unsigned fragments;   /* fragment barriers so far, from 1 */

	pdk3d_memory_t code;
	DkShader *shaders;    /* one for each module of the bank */
	bool *shader_there;
	unsigned shader_count;

	pdk3d_memory_t descriptors; /* the images', and the samplers' after them */
	unsigned descriptor_next, descriptor_free_count;
	uint16_t *descriptor_free;
	pd3d12_sampler_desc_t samplers[SAMPLERS_MAX];
	unsigned sampler_count;

	pdk3d_memory_t heap[HEAP_BLOCKS];
	uint16_t heap_first[HEAP_BLOCKS];
	pdk3d_range_t *ranges;
	uint16_t range_free;

	pdk3d_dead_t *dead_head, *dead_tail;
	pd3d12_texture_t *recycle[RECYCLE_MAX];
	unsigned recycle_frame[RECYCLE_MAX];
	unsigned recycle_count, recycle_bytes;

	pdk3d_memory_t spec;
	unsigned spec_count;
	pdk3d_memory_t readback;

	/* One more than the frontend's sync indexes: one is drawn into again when
	 * the index it was given under has come round and another was given since. */
	pd3d12_texture_t *targets[TARGETS_MAX];
	unsigned target_count, target;
	pd3d12_texture_t *handed;
	pd3d12_texture_t *bb_depth;
	unsigned bb_width, bb_height, bb_format, bb_flags;
	/* pictures of another size, which the frontend may still read */
	pd3d12_texture_t *retired[RETIRED_MAX];
	unsigned retired_frame[RETIRED_MAX];
	unsigned retired_count;

	/* what is wanted */
	pd3d12_texture_t *target_color, *target_depth;
	pd3d12_pipeline_t *pipeline;
	pdk3d_param_t params[PD3D12_PARAMS_MAX];
	pd3d12_buffer_t *vb, *ib;
	uint64_t vb_address, ib_address;
	size_t vb_size, ib_size, vb_offset, ib_offset;
	float viewport[6];
	int scissor[4];
	float blend_factor[4];
	unsigned stencil_ref;
	/* what the queue has */
	unsigned dirty;
	bool params_dirty;
	const pd3d12_pipeline_t *bound_pipeline;
	DkResHandle bound_textures[UNITS];
	uint64_t bound_uniforms[STAGES][UNIFORMS];
	unsigned bound_stride;

	pd3d12_stats_t stats;
};

static void pdk3d_logf(pd3d12_t *d, int level, const char *format, ...)
{
	/* (short formats with numbers only) */
	char text[512];
	va_list ap;
	if (d->log == NULL)
		return;
	va_start(ap, format);
	vsprintf(text, format, ap);
	va_end(ap);
	d->log(d->user, level, text);
}

bool pdk3d_library_there(void)
{
#define THERE(f) && f != NULL
	return true PDK3D_LIBRARY(THERE);
#undef THERE
}

/* ---- Memory ---- */

static bool memory_make(pd3d12_t *d, pdk3d_memory_t *m, uint32_t size, uint32_t flags)
{
	DkMemBlockMaker maker;
	memset(m, 0, sizeof(*m));
	size = (size + DK_MEMBLOCK_ALIGNMENT - 1) & ~(uint32_t)(DK_MEMBLOCK_ALIGNMENT - 1);
	m->storage = memalign(DK_MEMBLOCK_ALIGNMENT, size);
	if (m->storage == NULL)
		return false;
	dkMemBlockMakerDefaults(&maker, d->device, size);
	maker.flags = flags;
	maker.storage = m->storage;
	m->block = dkMemBlockCreate(&maker);
	if (m->block == NULL)
	{
		free(m->storage);
		m->storage = NULL;
		return false;
	}
	if (flags & DkMemBlockFlags_CpuAccessMask)
		m->cpu = (uint8_t *)dkMemBlockGetCpuAddr(m->block);
	if (!(flags & DkMemBlockFlags_Code))
		m->gpu = dkMemBlockGetGpuAddr(m->block);
	m->size = size;
	return true;
}

/* Memory the processor writes and the GPU reads in place. */
static bool memory_shared(pd3d12_t *d, pdk3d_memory_t *m, uint32_t size)
{
	return memory_make(d, m, size, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
}

static void memory_free(pdk3d_memory_t *m)
{
	if (m->block != NULL)
		dkMemBlockDestroy(m->block);
	free(m->storage);
	memset(m, 0, sizeof(*m));
}

/* ---- The images' heap ---- */

static uint16_t range_take(pd3d12_t *d)
{
	const uint16_t at = d->range_free;
	if (at != NO_RANGE)
		d->range_free = d->ranges[at].next;
	return at;
}

static void range_give(pd3d12_t *d, uint16_t at)
{
	d->ranges[at].next = d->range_free;
	d->range_free = at;
}

static bool heap_take(pd3d12_t *d, uint32_t size, uint32_t align, uint16_t *block, uint32_t *offset)
{
	unsigned b;
	for (b = 0; b < HEAP_BLOCKS; b++)
	{
		uint16_t *link = &d->heap_first[b];
		if (d->heap[b].block == NULL)
		{
			const uint16_t whole = range_take(d);
			if (whole == NO_RANGE)
				return false;
			if (!memory_make(d, &d->heap[b], HEAP_BYTES, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image))
			{
				range_give(d, whole);
				return false;
			}
			d->ranges[whole].offset = 0;
			d->ranges[whole].size = HEAP_BYTES;
			d->ranges[whole].next = NO_RANGE;
			*link = whole;
		}
		for (; *link != NO_RANGE; link = &d->ranges[*link].next)
		{
			const uint16_t at = *link;
			pdk3d_range_t *r = &d->ranges[at];
			const uint32_t from = (r->offset + align - 1) & ~(align - 1), before = from - r->offset;
			uint32_t after;
			if (before >= r->size || r->size - before < size)
				continue;
			after = r->size - before - size;
			if (before != 0 && after != 0)
			{
				const uint16_t rest = range_take(d);
				if (rest == NO_RANGE)
					return false;
				d->ranges[rest].offset = from + size;
				d->ranges[rest].size = after;
				d->ranges[rest].next = r->next;
				r->next = rest;
				r->size = before;
			}
			else if (before != 0)
				r->size = before;
			else if (after != 0)
			{
				r->offset = from + size;
				r->size = after;
			}
			else
			{
				*link = r->next;
				range_give(d, at);
			}
			*block = (uint16_t)b;
			*offset = from;
			return true;
		}
	}
	return false;
}

static void heap_give(pd3d12_t *d, uint16_t block, uint32_t offset, uint32_t size)
{
	uint16_t *link = &d->heap_first[block];
	uint16_t before = NO_RANGE, after;
	while (*link != NO_RANGE && d->ranges[*link].offset < offset)
	{
		before = *link;
		link = &d->ranges[before].next;
	}
	after = *link;
	if (before != NO_RANGE && d->ranges[before].offset + d->ranges[before].size == offset)
	{
		d->ranges[before].size += size;
		if (after != NO_RANGE && offset + size == d->ranges[after].offset)
		{
			d->ranges[before].size += d->ranges[after].size;
			d->ranges[before].next = d->ranges[after].next;
			range_give(d, after);
		}
	}
	else if (after != NO_RANGE && offset + size == d->ranges[after].offset)
	{
		d->ranges[after].offset = offset;
		d->ranges[after].size += size;
	}
	else
	{
		const uint16_t at = range_take(d);
		if (at == NO_RANGE)
			return; /* (lost until the device goes) */
		d->ranges[at].offset = offset;
		d->ranges[at].size = size;
		d->ranges[at].next = after;
		*link = at;
	}
}

/* ---- Release, once the GPU is past ---- */

static void descriptor_give(pd3d12_t *d, int index)
{
	if (index >= 0)
		d->descriptor_free[d->descriptor_free_count++] = (uint16_t)index;
}

static int descriptor_take(pd3d12_t *d)
{
	if (d->descriptor_free_count != 0)
		return d->descriptor_free[--d->descriptor_free_count];
	return d->descriptor_next < TEXTURES_MAX ? (int)d->descriptor_next++ : -1;
}

static void dead_free(pd3d12_t *d, pdk3d_dead_t *dead)
{
	if (dead->kind == DEAD_TEXTURE)
	{
		pd3d12_texture_t *t = (pd3d12_texture_t *)dead;
		descriptor_give(d, t->descriptor);
		descriptor_give(d, t->descriptor_array);
		if (t->heap_size != 0)
			heap_give(d, t->heap_block, t->heap_offset, t->heap_size);
		memory_free(&t->own);
	}
	else if (dead->kind == DEAD_BUFFER)
		free(((pd3d12_buffer_t *)dead)->shadow);
	free(dead);
}

static void dead_add(pd3d12_t *d, pdk3d_dead_t *dead, int kind)
{
	dead->next = NULL;
	dead->kind = kind;
	dead->serial = d->serial;
	if (d->dead_tail != NULL)
		d->dead_tail->next = dead;
	else
		d->dead_head = dead;
	d->dead_tail = dead;
}

static void dead_reap(pd3d12_t *d)
{
	while (d->dead_head != NULL && (int)(d->serial_done - d->dead_head->serial) >= 0)
	{
		pdk3d_dead_t *dead = d->dead_head;
		d->dead_head = dead->next;
		if (d->dead_head == NULL)
			d->dead_tail = NULL;
		dead_free(d, dead);
	}
}

/* ---- The list ---- */

static bool slot_idle(pd3d12_t *d, pdk3d_slot_t *s, bool wait)
{
	if (!s->pending)
		return true;
	if (dkFenceWait(&s->fence, 0) != DkResult_Success)
	{
		if (!wait)
			return false;
		d->stats.fence_waits++;
		dkFenceWait(&s->fence, -1);
	}
	s->pending = false;
	/* (one queue: what came before it is done too) */
	if ((int)(s->serial - d->serial_done) > 0)
		d->serial_done = s->serial;
	return true;
}

static bool slot_open(pd3d12_t *d, pdk3d_slot_t *s)
{
	DkCmdBufMaker maker;
	memset(s, 0, sizeof(*s));
	if (!memory_shared(d, &s->commands[0], PDK3D_COMMAND_BYTES))
		return false;
	s->command_count = 1;
	/* (a bound block may be read past the end of what was pushed) */
	if (!memory_shared(d, &s->chunks[0], PDK3D_CHUNK_BYTES + UNIFORM_BYTES))
		return false;
	s->chunk_count = 1;
	dkCmdBufMakerDefaults(&maker, d->device);
	s->cmd = dkCmdBufCreate(&maker);
	if (s->cmd == NULL)
		return false;
	d->stats.slots++;
	d->stats.chunks++;
	return true;
}

static void slot_close(pdk3d_slot_t *s)
{
	unsigned i;
	if (s->cmd != NULL)
		dkCmdBufDestroy(s->cmd);
	for (i = 0; i < CHUNKS_MAX; i++)
	{
		memory_free(&s->commands[i]);
		memory_free(&s->chunks[i]);
	}
	memset(s, 0, sizeof(*s));
}

#define SLOT     (&d->slots[d->slot])
#define CMD      (d->slots[d->slot].cmd)
#define SPENT(n) (d->slots[d->slot].command_used += (n))

/* What is recorded goes to the GPU, and the list goes on behind it. What is
 * bound in the queue stays so from one list to the next. */
static void list_begin(pd3d12_t *d)
{
	pdk3d_slot_t *s = SLOT;
	dkCmdBufClear(s->cmd);
	dkCmdBufAddMemory(s->cmd, s->commands[s->command].block, s->command_used, PDK3D_COMMAND_BYTES - s->command_used);
	d->pieces = 0;
}

static void list_submit(pd3d12_t *d)
{
	dkQueueSubmitCommands(d->queue, dkCmdBufFinishList(CMD));
}

/* Room for bytes of commands. False when there is no memory for them. */
static bool room(pd3d12_t *d, uint32_t bytes)
{
	pdk3d_slot_t *s = SLOT;
	if (!d->list_open)
		return false;
	if (s->command_used + bytes + COMMAND_MARGIN > PDK3D_COMMAND_BYTES)
	{
		if (s->command + 1 == s->command_count)
		{
			if (s->command_count == CHUNKS_MAX || !memory_shared(d, &s->commands[s->command_count], PDK3D_COMMAND_BYTES))
			{
				if (!d->warned_room)
					pdk3d_logf(d, PD3D12_LOG_ERROR, "deko3d: no memory for commands");
				d->warned_room = true;
				return false;
			}
			s->command_count++;
		}
		list_submit(d);
		s->command++;
		s->command_used = 0;
		list_begin(d);
	}
	else if (d->pieces >= LIST_PIECES)
	{
		list_submit(d);
		list_begin(d);
	}
	return true;
}

static void barrier(pd3d12_t *d, DkBarrier mode, uint32_t invalidate)
{
	if (d->descriptors_new)
		invalidate |= DkInvalidateFlags_Descriptors;
	d->descriptors_new = false;
	dkCmdBufBarrier(CMD, mode, invalidate);
	SPENT(COST_BARRIER);
	if (mode == DkBarrier_Full)
	{
		d->pieces += 2;
		d->copied = d->drawn = false;
	}
	if (mode != DkBarrier_None)
		d->fragments++;
}

static void forget_bound(pd3d12_t *d)
{
	unsigned i, k;
	d->dirty = DIRTY_ALL;
	d->params_dirty = true;
	d->bound_pipeline = NULL;
	d->bound_stride = 0;
	for (i = 0; i < UNITS; i++)
		d->bound_textures[i] = 0xffffffffu;
	for (i = 0; i < STAGES; i++)
		for (k = 0; k < UNIFORMS; k++)
			d->bound_uniforms[i][k] = 0;
}

static void slot_begin(pd3d12_t *d, unsigned pick)
{
	pdk3d_slot_t *s = &d->slots[pick];
	d->slot = pick;
	s->command = 0;
	s->command_used = 0;
	s->chunk = 0;
	s->used = 0;
	s->serial = ++d->serial;
	d->list_open = true;
	list_begin(d);
	forget_bound(d);
	dkCmdBufBindImageDescriptorSet(s->cmd, d->descriptors.gpu, TEXTURES_MAX);
	dkCmdBufBindSamplerDescriptorSet(s->cmd, d->descriptors.gpu + TEXTURES_MAX * sizeof(DkImageDescriptor), SAMPLERS_MAX);
	SPENT(COST_SETS);
	/* The slot's memory has new constants where the shaders have read others. */
	barrier(d, DkBarrier_None, DkInvalidateFlags_Shader);
}

/* A slot the GPU is done with; a new one while there may be more; else the wait
 * for the oldest. */
static void slot_acquire(pd3d12_t *d)
{
	unsigned i, pick = SLOTS_MAX, oldest = SLOTS_MAX;
	for (i = 0; i < d->slot_count; i++)
	{
		/* (not the one just sent: what was pushed for it can still be read) */
		if (i == d->slot)
			continue;
		if (slot_idle(d, &d->slots[i], false))
		{
			pick = i;
			break;
		}
		if (oldest == SLOTS_MAX || (int)(d->slots[i].serial - d->slots[oldest].serial) < 0)
			oldest = i;
	}
	if (pick == SLOTS_MAX && d->slot_count < SLOTS_MAX)
	{
		if (slot_open(d, &d->slots[d->slot_count]))
			pick = d->slot_count++;
		else
			slot_close(&d->slots[d->slot_count]);
	}
	if (pick == SLOTS_MAX)
	{
		pick = oldest;
		d->stats.slot_waits++;
		slot_idle(d, &d->slots[pick], true);
	}
	dead_reap(d);
	slot_begin(d, pick);
}

/* Everything recorded to the GPU, with the slot's fence behind it. */
static void submit(pd3d12_t *d)
{
	pdk3d_slot_t *s = SLOT;
	if (!d->list_open)
		return;
	/* (the fence is the 3D engine's, which does not wait for the copies) */
	if (d->copied)
		barrier(d, DkBarrier_Full, DkInvalidateFlags_Image);
	list_submit(d);
	dkQueueSignalFence(d->queue, &s->fence, true);
	dkQueueFlush(d->queue);
	s->pending = true;
	d->list_open = false;
}

void pd3d12_flush(pd3d12_t *d)
{
	submit(d);
	slot_acquire(d);
}

void *pd3d12_push(pd3d12_t *d, size_t size, size_t align, uint64_t *address)
{
	pdk3d_slot_t *s = SLOT;
	for (;;)
	{
		pdk3d_memory_t *c = &s->chunks[s->chunk];
		const size_t at = (s->used + align - 1) & ~(align - 1);
		if (at + size + UNIFORM_BYTES <= c->size)
		{
			s->used = at + size;
			if (address != NULL)
				*address = c->gpu + at;
			return c->cpu + at;
		}
		if (s->chunk + 1 == s->chunk_count)
		{
			if (s->chunk_count == CHUNKS_MAX || !memory_shared(d, &s->chunks[s->chunk_count],
					(uint32_t)(size > PDK3D_CHUNK_BYTES ? size : PDK3D_CHUNK_BYTES) + UNIFORM_BYTES))
			{
				if (!d->warned_room)
					pdk3d_logf(d, PD3D12_LOG_ERROR, "deko3d: no upload memory for %u bytes", (unsigned)size);
				d->warned_room = true;
				return NULL;
			}
			s->chunk_count++;
			d->stats.chunks++;
		}
		s->chunk++;
		s->used = 0;
	}
}

/* ---- Formats: DXGI_FORMAT's numbers ---- */

typedef struct pdk3d_format
{
	uint8_t dxgi;
	uint8_t bytes;    /* a texel, or a block of 4x4 */
	uint8_t block;
	uint8_t support;
	uint8_t image;    /* DkImageFormat */
	uint8_t red_high; /* deko3d's red is where Direct3D has blue */
	uint8_t size;     /* DkVtxAttribSize, and the type */
	uint8_t type;
} pdk3d_format_t;

#define TEX PD3D12_FMT_TEXTURE
#define TGT PD3D12_FMT_RENDER_TARGET
#define VTX PD3D12_FMT_VERTEX
static const pdk3d_format_t formats[] = {
	{ 2, 16, 0, TEX | VTX, DkImageFormat_RGBA32_Float, 0, DkVtxAttribSize_4x32, DkVtxAttribType_Float },
	{ 6, 12, 0, VTX, DkImageFormat_None, 0, DkVtxAttribSize_3x32, DkVtxAttribType_Float },
	{ 10, 8, 0, TEX | TGT, DkImageFormat_RGBA16_Float, 0, 0, 0 },
	{ 11, 8, 0, TEX | VTX, DkImageFormat_RGBA16_Unorm, 0, DkVtxAttribSize_4x16, DkVtxAttribType_Unorm },
	{ 13, 8, 0, VTX, DkImageFormat_None, 0, DkVtxAttribSize_4x16, DkVtxAttribType_Snorm },
	{ 16, 8, 0, TEX | VTX, DkImageFormat_RG32_Float, 0, DkVtxAttribSize_2x32, DkVtxAttribType_Float },
	{ 28, 4, 0, TEX | TGT | VTX, DkImageFormat_RGBA8_Unorm, 0, DkVtxAttribSize_4x8, DkVtxAttribType_Unorm },
	{ 29, 4, 0, TEX | TGT, DkImageFormat_RGBA8_Unorm_sRGB, 0, 0, 0 },
	{ 31, 4, 0, VTX, DkImageFormat_None, 0, DkVtxAttribSize_4x8, DkVtxAttribType_Snorm },
	{ 34, 4, 0, TEX | TGT, DkImageFormat_RG16_Float, 0, 0, 0 },
	{ 35, 4, 0, TEX | VTX, DkImageFormat_RG16_Unorm, 0, DkVtxAttribSize_2x16, DkVtxAttribType_Unorm },
	{ 41, 4, 0, TEX | VTX, DkImageFormat_R32_Float, 0, DkVtxAttribSize_1x32, DkVtxAttribType_Float },
	{ 45, 4, 0, TEX | PD3D12_FMT_DEPTH, DkImageFormat_Z24S8, 0, 0, 0 },
	{ 49, 2, 0, TEX, DkImageFormat_RG8_Unorm, 0, 0, 0 },
	{ 54, 2, 0, TEX, DkImageFormat_R16_Float, 0, 0, 0 },
	{ 56, 2, 0, TEX, DkImageFormat_R16_Unorm, 0, 0, 0 },
	{ 61, 1, 0, TEX, DkImageFormat_R8_Unorm, 0, 0, 0 },
	{ 71, 8, 4, TEX, DkImageFormat_RGBA_BC1, 0, 0, 0 },
	{ 74, 16, 4, TEX, DkImageFormat_RGBA_BC2, 0, 0, 0 },
	{ 77, 16, 4, TEX, DkImageFormat_RGBA_BC3, 0, 0, 0 },
	{ 80, 8, 4, TEX, DkImageFormat_R_BC4_Unorm, 0, 0, 0 },
	{ 83, 16, 4, TEX, DkImageFormat_RG_BC5_Unorm, 0, 0, 0 },
	{ 85, 2, 0, TEX, DkImageFormat_RGB565_Unorm, 1, 0, 0 },
	{ 86, 2, 0, TEX, DkImageFormat_RGB5A1_Unorm, 1, 0, 0 },
	{ 87, 4, 0, TEX | TGT, DkImageFormat_BGRA8_Unorm, 0, 0, 0 },
	{ 91, 4, 0, TEX | TGT, DkImageFormat_BGRA8_Unorm_sRGB, 0, 0, 0 },
	{ 98, 16, 4, TEX, DkImageFormat_RGBA_BC7_Unorm, 0, 0, 0 },
	{ 115, 2, 0, TEX, DkImageFormat_RGBA4_Unorm, 1, 0, 0 }
};
#undef TEX
#undef TGT
#undef VTX

static const pdk3d_format_t *format_of(unsigned dxgi)
{
	unsigned i;
	for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++)
		if (formats[i].dxgi == dxgi)
			return &formats[i];
	return NULL;
}

unsigned pd3d12_format_bytes(unsigned format)
{
	const pdk3d_format_t *f = format_of(format);
	return f != NULL && f->block == 0 ? f->bytes : 0;
}

unsigned pd3d12_format_support(pd3d12_t *d, unsigned format)
{
	const pdk3d_format_t *f = format_of(format);
	(void)d;
	return f != NULL ? f->support : 0;
}

/* ---- Layouts ---- */

pd3d12_layout_t *pd3d12_layout_create(pd3d12_t *d, const pd3d12_binding_t *bindings, unsigned count)
{
	pd3d12_layout_t *l;
	unsigned i, k;
	if (count > PD3D12_PARAMS_MAX)
		return NULL;
	for (i = 0; i < count; i++)
	{
		const bool constants = bindings[i].kind == PD3D12_BIND_CONSTANTS;
		if (bindings[i].reg >= (constants ? UNIFORMS : UNITS))
		{
			pdk3d_logf(d, PD3D12_LOG_ERROR, "deko3d: no binding %u", (unsigned)bindings[i].reg);
			return NULL;
		}
	}
	l = (pd3d12_layout_t *)calloc(1, sizeof(*l));
	if (l == NULL)
		return NULL;
	l->count = count;
	memcpy(l->bindings, bindings, count * sizeof(*bindings));
	for (i = 0; i < count; i++)
	{
		l->sampler[i] = -1;
		for (k = 0; k < count; k++)
			if (bindings[k].kind == PD3D12_BIND_SAMPLER && bindings[k].reg == bindings[i].reg)
				l->sampler[i] = (int)k;
	}
	return l;
}

void pd3d12_layout_release(pd3d12_t *d, pd3d12_layout_t *layout)
{
	/* (the GPU knows nothing of one) */
	if (d->pipeline != NULL && d->pipeline->layout == layout)
		d->pipeline = NULL;
	free(layout);
}

/* ---- Textures ---- */

static void descriptor_write(pd3d12_t *d, int index, const DkImageView *view)
{
	DkImageDescriptor made;
	dkImageDescriptorInitialize(&made, view, false, false);
	memcpy(d->descriptors.cpu + (size_t)index * sizeof(made), &made, sizeof(made));
	d->descriptors_new = true;
}

static pd3d12_texture_t *texture_new(pd3d12_t *d, const pd3d12_texture_desc_t *desc, uint32_t more_flags)
{
	const pdk3d_format_t *f = format_of(desc->format);
	const bool drawn_into = (desc->flags & (PD3D12_TEX_RENDER_TARGET | PD3D12_TEX_DEPTH)) != 0;
	pd3d12_texture_t *t = (pd3d12_texture_t *)calloc(1, sizeof(*t));
	DkImageLayoutMaker maker;
	DkImageLayout layout;
	DkImageView view;
	DkMemBlock block;
	uint32_t size, align, offset = 0;
	unsigned i;
	if (t == NULL)
		return NULL;
	t->desc = *desc;
	if (t->desc.mips == 0)
		t->desc.mips = 1;
	if (t->desc.depth == 0)
		t->desc.depth = 1;
	t->descriptor = t->descriptor_array = -1;
	t->dead.kind = DEAD_TEXTURE;
	if (f == NULL || f->image == DkImageFormat_None || desc->width == 0 || desc->height == 0
			|| (t->descriptor = descriptor_take(d)) < 0
			|| (!(desc->flags & PD3D12_TEX_3D) && (t->descriptor_array = descriptor_take(d)) < 0))
		goto fail;
	dkImageLayoutMakerDefaults(&maker, d->device);
	maker.type = (desc->flags & PD3D12_TEX_3D) ? DkImageType_3D : DkImageType_2D;
	maker.format = (DkImageFormat)f->image;
	maker.dimensions[0] = desc->width;
	maker.dimensions[1] = desc->height;
	if (desc->flags & PD3D12_TEX_3D)
		maker.dimensions[2] = t->desc.depth;
	maker.mipLevels = t->desc.mips;
	maker.flags = more_flags | (drawn_into ? DkImageFlags_UsageRender : 0);
	dkImageLayoutInitialize(&layout, &maker);
	size = (uint32_t)dkImageLayoutGetSize(&layout);
	align = dkImageLayoutGetAlignment(&layout);
	if (!drawn_into && size <= HEAP_BYTES / 2 && heap_take(d, size, align, &t->heap_block, &offset))
	{
		block = d->heap[t->heap_block].block;
		t->heap_offset = offset;
		t->heap_size = size;
	}
	else if (memory_make(d, &t->own, size, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image))
		block = t->own.block;
	else
		goto fail;
	dkImageInitialize(&t->image, &layout, block, offset);
	dkImageViewDefaults(&view, &t->image);
	for (i = 0; i < 4; i++)
	{
		static const DkImageSwizzle straight[4] = { DkImageSwizzle_Red, DkImageSwizzle_Green, DkImageSwizzle_Blue, DkImageSwizzle_Alpha };
		/* (Direct3D's mapping: a component of memory, 4 for zero, 5 for one) */
		unsigned from = desc->mapping ? (desc->mapping >> (3 * i)) & 7 : i;
		if (f->red_high && from < 3)
			from = 2 - from;
		view.swizzle[i] = from < 4 ? straight[from] : from == 4 ? DkImageSwizzle_Zero : DkImageSwizzle_One;
	}
	descriptor_write(d, t->descriptor, &view);
	if (t->descriptor_array >= 0)
	{
		view.type = DkImageType_2DArray;
		descriptor_write(d, t->descriptor_array, &view);
	}
	return t;
fail:
	pdk3d_logf(d, PD3D12_LOG_ERROR, "deko3d: no %ux%u texture of format %u", desc->width, desc->height, desc->format);
	dead_free(d, &t->dead);
	return NULL;
}

/* An estimate is enough: the budget only keeps the holder from holding much. */
static unsigned recycle_size(const pd3d12_texture_t *t)
{
	return t->desc.width * t->desc.height * (t->desc.mips > 1 ? 6u : 4u);
}

static pd3d12_texture_t *recycle_remove(pd3d12_t *d, unsigned i)
{
	pd3d12_texture_t *t = d->recycle[i];
	d->recycle_bytes -= recycle_size(t);
	d->recycle_count--;
	d->recycle[i] = d->recycle[d->recycle_count];
	d->recycle_frame[i] = d->recycle_frame[d->recycle_count];
	return t;
}

static void recycle_drop_oldest(pd3d12_t *d)
{
	unsigned i, oldest = 0;
	pd3d12_texture_t *t;
	for (i = 1; i < d->recycle_count; i++)
		if (d->stats.frames - d->recycle_frame[i] > d->stats.frames - d->recycle_frame[oldest])
			oldest = i;
	t = recycle_remove(d, oldest);
	dead_add(d, &t->dead, DEAD_TEXTURE);
}

/* Once a frame: what nothing asked for in a long while goes. */
static void recycle_age(pd3d12_t *d)
{
	unsigned i = 0;
	while (i < d->recycle_count)
	{
		if (d->stats.frames - d->recycle_frame[i] > RECYCLE_FRAMES)
		{
			pd3d12_texture_t *t = recycle_remove(d, i);
			dead_add(d, &t->dead, DEAD_TEXTURE);
		}
		else
			i++;
	}
}

pd3d12_texture_t *pd3d12_texture_create(pd3d12_t *d, const pd3d12_texture_desc_t *desc)
{
	if (desc->flags & PD3D12_TEX_RECYCLE)
	{
		/* (a copy into it is done after the draws recorded so far) */
		unsigned i;
		for (i = 0; i < d->recycle_count; i++)
		{
			const pd3d12_texture_desc_t *had = &d->recycle[i]->desc;
			if (had->width == desc->width && had->height == desc->height && had->format == desc->format
					&& had->flags == desc->flags && had->mapping == desc->mapping
					&& had->mips == (desc->mips ? desc->mips : 1) && had->depth == (desc->depth ? desc->depth : 1))
			{
				d->stats.textures_reused++;
				return recycle_remove(d, i);
			}
		}
		d->stats.textures_made++;
	}
	return texture_new(d, desc, 0);
}

void pd3d12_texture_release(pd3d12_t *d, pd3d12_texture_t *t)
{
	unsigned i;
	if (t == NULL)
		return;
	for (i = 0; i < PD3D12_PARAMS_MAX; i++)
		if (d->params[i].texture == t)
		{
			d->params[i].texture = NULL;
			d->params_dirty = true;
		}
	if (d->target_color == t || d->target_depth == t)
	{
		d->target_color = NULL;
		d->target_depth = NULL;
		d->target_backbuffer = true;
		d->dirty |= DIRTY_TARGET;
	}
	if ((t->desc.flags & PD3D12_TEX_RECYCLE) && recycle_size(t) <= RECYCLE_BYTES)
	{
		/* over the count or the bytes: the oldest make room */
		while (d->recycle_count == RECYCLE_MAX
				|| (d->recycle_count > 0 && d->recycle_bytes + recycle_size(t) > RECYCLE_BYTES))
			recycle_drop_oldest(d);
		d->recycle[d->recycle_count] = t;
		d->recycle_frame[d->recycle_count] = d->stats.frames;
		d->recycle_count++;
		d->recycle_bytes += recycle_size(t);
		return;
	}
	dead_add(d, &t->dead, DEAD_TEXTURE);
}

void pd3d12_texture_size(const pd3d12_texture_t *t, unsigned *w, unsigned *h)
{
	*w = t->desc.width;
	*h = t->desc.height;
}

static unsigned level_size(unsigned size, unsigned level)
{
	return size >> level ? size >> level : 1;
}

/* The copy engine runs beside the 3D engine, and only a full barrier has one
 * wait for the other. */
static bool copy_room(pd3d12_t *d, unsigned copies)
{
	if (!room(d, COST_BARRIER + COST_COPY * copies))
		return false;
	if (d->drawn)
		barrier(d, DkBarrier_Full, 0);
	SPENT(COST_COPY * copies);
	d->copied = true;
	return true;
}

static void rect_set(DkImageRect *r, unsigned x, unsigned y, unsigned z, unsigned w, unsigned h, unsigned depth)
{
	r->x = x;
	r->y = y;
	r->z = z;
	r->width = w;
	r->height = h;
	r->depth = depth;
}

void *pd3d12_texture_write(pd3d12_t *d, pd3d12_texture_t *t, unsigned level, unsigned x, unsigned y, unsigned z,
		unsigned w, unsigned h, unsigned depth, unsigned *row_pitch, unsigned *slice_pitch)
{
	const pdk3d_format_t *f = format_of(t->desc.format);
	const unsigned lw = level_size(t->desc.width, level), lh = level_size(t->desc.height, level);
	DkImageView view;
	DkImageRect rect;
	DkCopyBuf from;
	unsigned rows = h, row = w * f->bytes, pitch;
	uint64_t address;
	void *memory;
	if (f->block != 0)
	{
		rows = (h + 3) / 4;
		row = (w + 3) / 4 * f->bytes;
	}
	if (row == 0 || rows == 0 || depth == 0 || level >= t->desc.mips || x >= lw || y >= lh)
		return NULL;
	pitch = (row + 63) & ~63u;
	memory = pd3d12_push(d, (size_t)pitch * rows * depth, 64, &address);
	if (memory == NULL || !copy_room(d, depth))
		return NULL;
	dkImageViewDefaults(&view, &t->image);
	view.mipLevelOffset = (uint8_t)level;
	/* (a level of blocks is rounded up to them; the copy is of its texels) */
	rect_set(&rect, x, y, z, x + w > lw ? lw - x : w, y + h > lh ? lh - y : h, depth);
	from.addr = address;
	from.rowLength = pitch;
	from.imageHeight = pitch * rows;
	dkCmdBufCopyBufferToImage(CMD, &from, &view, &rect, 0);
	*row_pitch = pitch;
	if (slice_pitch != NULL)
		*slice_pitch = pitch * rows;
	return memory;
}

bool pd3d12_texture_upload(pd3d12_t *d, pd3d12_texture_t *t, unsigned level, unsigned x, unsigned y,
		unsigned w, unsigned h, const void *data, unsigned stride)
{
	const pdk3d_format_t *f = format_of(t->desc.format);
	const unsigned rows = f->block ? (h + 3) / 4 : h, row = f->block ? (w + 3) / 4 * f->bytes : w * f->bytes;
	const uint8_t *from = (const uint8_t *)data;
	unsigned pitch, i;
	uint8_t *to = (uint8_t *)pd3d12_texture_write(d, t, level, x, y, 0, w, h, 1, &pitch, NULL);
	if (to == NULL)
		return false;
	if (stride == pitch)
		memcpy(to, from, (size_t)pitch * (rows - 1) + row);
	else
		for (i = 0; i < rows; i++)
			memcpy(to + (size_t)i * pitch, from + (size_t)i * stride, row);
	return true;
}

/* (no upscaler reads the core's textures on this console) */
void *pd3d12_texture_resource(pd3d12_t *d, pd3d12_texture_t *t, unsigned state)
{
	(void)d;
	(void)t;
	(void)state;
	return NULL;
}

void pd3d12_texture_retire(pd3d12_t *d, pd3d12_texture_t *t)
{
	pd3d12_texture_release(d, t);
}

bool pd3d12_texture_copy(pd3d12_t *d, pd3d12_texture_t *dst, unsigned dx, unsigned dy,
		pd3d12_texture_t *src, unsigned sx, unsigned sy, unsigned w, unsigned h)
{
	DkImageView to, from;
	DkImageRect to_rect, from_rect;
	if (w == 0)
	{
		w = src->desc.width;
		h = src->desc.height;
	}
	if (dst == src || dst->desc.format != src->desc.format || sx >= src->desc.width || sy >= src->desc.height
			|| dx >= dst->desc.width || dy >= dst->desc.height)
		return false;
	if (w > src->desc.width - sx)
		w = src->desc.width - sx;
	if (w > dst->desc.width - dx)
		w = dst->desc.width - dx;
	if (h > src->desc.height - sy)
		h = src->desc.height - sy;
	if (h > dst->desc.height - dy)
		h = dst->desc.height - dy;
	if (w == 0 || h == 0 || !copy_room(d, 1))
		return false;
	dkImageViewDefaults(&to, &dst->image);
	dkImageViewDefaults(&from, &src->image);
	rect_set(&to_rect, dx, dy, 0, w, h, 1);
	rect_set(&from_rect, sx, sy, 0, w, h, 1);
	dkCmdBufCopyImage(CMD, &from, &from_rect, &to, &to_rect, 0);
	return true;
}

static pd3d12_texture_t *target_color(const pd3d12_t *d)
{
	return d->target_backbuffer ? d->targets[d->target] : d->target_color;
}

static pd3d12_texture_t *target_depth(const pd3d12_t *d)
{
	return d->target_backbuffer ? d->bb_depth : d->target_depth;
}

/* Nothing tells when guest memory is looked at there, so no read can be put off. */
int pd3d12_read_start(pd3d12_t *d, pd3d12_texture_t *t, unsigned x, unsigned y, unsigned w, unsigned h)
{
	(void)d;
	(void)t;
	(void)x;
	(void)y;
	(void)w;
	(void)h;
	return 0;
}

bool pd3d12_read_done(pd3d12_t *d, int read)
{
	(void)d;
	(void)read;
	return true;
}

const void *pd3d12_read_lend(pd3d12_t *d, int read, unsigned *pitch, unsigned *w, unsigned *h, bool *sent)
{
	(void)d;
	(void)read;
	(void)pitch;
	(void)w;
	(void)h;
	(void)sent;
	return NULL;
}

void pd3d12_read_end(pd3d12_t *d, int read)
{
	(void)d;
	(void)read;
}

const void *pd3d12_texture_read_lend(pd3d12_t *d, pd3d12_texture_t *t, unsigned plane, unsigned x, unsigned y,
		unsigned w, unsigned h, unsigned *pitch, unsigned *texel_bytes)
{
	const pdk3d_format_t *f;
	DkImageView view;
	DkImageRect rect;
	DkCopyBuf to;
	pdk3d_slot_t *s;
	unsigned row, i, k;
	uint32_t size;
	if (t == NULL)
		t = d->targets[d->target];
	if (t == NULL || w == 0 || h == 0 || x + w > t->desc.width || y + h > t->desc.height
			|| (plane != 0 && !(t->desc.flags & PD3D12_TEX_DEPTH)))
		return NULL;
	f = format_of(t->desc.format);
	row = (w * f->bytes + 63) & ~63u;
	size = row * h;
	if (d->readback.size < size)
	{
		/* (no list still uses the old one: each read has waited for the GPU) */
		memory_free(&d->readback);
		if (!memory_make(d, &d->readback, size, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached))
			return NULL;
	}
	if (!copy_room(d, 1))
		return NULL;
	/* (what the processor's cache has of it would be written over the copy) */
	dkMemBlockFlushCpuCache(d->readback.block, 0, d->readback.size);
	dkImageViewDefaults(&view, &t->image);
	rect_set(&rect, x, y, 0, w, h, 1);
	to.addr = d->readback.gpu;
	to.rowLength = row;
	to.imageHeight = 0;
	dkCmdBufCopyImageToBuffer(CMD, &view, &rect, &to, 0);
	s = SLOT;
	pd3d12_flush(d);
	/* the one wait a synchronous read cannot do without */
	slot_idle(d, s, true);
	dkMemBlockFlushCpuCache(d->readback.block, 0, d->readback.size);
	*pitch = row;
	if (texel_bytes != NULL)
		*texel_bytes = plane != 0 ? 1 : f->bytes;
	/* Depth is the low 24 bits of a word, and stencil the high 8. */
	if (plane != 0)
		for (i = 0; i < h; i++)
		{
			uint8_t *line = d->readback.cpu + (size_t)i * row;
			for (k = 0; k < w; k++)
				line[k] = line[k * 4 + 3];
		}
	return d->readback.cpu;
}

bool pd3d12_texture_read(pd3d12_t *d, pd3d12_texture_t *t, unsigned plane, unsigned x, unsigned y,
		unsigned w, unsigned h, void *pixels, unsigned pitch)
{
	unsigned from_pitch = 0, bytes = 0, i;
	const uint8_t *rows = (const uint8_t *)pd3d12_texture_read_lend(d, t, plane, x, y, w, h, &from_pitch, &bytes);
	if (rows == NULL)
		return false;
	for (i = 0; i < h; i++)
		memcpy((uint8_t *)pixels + (size_t)i * pitch, rows + (size_t)i * from_pitch, (size_t)w * bytes);
	return true;
}

/* ---- Buffers: kept in the processor's memory, sent with the lists that use them ---- */

pd3d12_buffer_t *pd3d12_buffer_create(pd3d12_t *d, size_t size, unsigned flags)
{
	pd3d12_buffer_t *b = (pd3d12_buffer_t *)calloc(1, sizeof(*b));
	(void)d;
	(void)flags;
	if (b == NULL)
		return NULL;
	b->size = size;
	b->shadow = (uint8_t *)calloc(1, size ? size : 1);
	if (b->shadow == NULL)
	{
		free(b);
		return NULL;
	}
	return b;
}

void pd3d12_buffer_release(pd3d12_t *d, pd3d12_buffer_t *b)
{
	if (b == NULL)
		return;
	if (d->vb == b)
		d->vb = NULL;
	if (d->ib == b)
		d->ib = NULL;
	dead_add(d, &b->dead, DEAD_BUFFER);
}

void pd3d12_buffer_update(pd3d12_t *d, pd3d12_buffer_t *b, size_t offset, const void *data, size_t size)
{
	if (offset > b->size || size > b->size - offset)
		return;
	memcpy(b->shadow + offset, data, size);
	b->address_serial = 0;
	d->dirty |= (d->vb == b ? DIRTY_VB : 0) | (d->ib == b ? DIRTY_IB : 0);
}

static uint64_t buffer_address(pd3d12_t *d, pd3d12_buffer_t *b)
{
	if (b->address_serial != d->serial)
	{
		void *memory = pd3d12_push(d, b->size, 16, &b->address);
		if (memory == NULL)
			return 0;
		memcpy(memory, b->shadow, b->size);
		b->address_serial = d->serial;
	}
	return b->address;
}

/* ---- Samplers ---- */

unsigned pd3d12_sampler(pd3d12_t *d, const pd3d12_sampler_desc_t *desc)
{
	/* D3D12_TEXTURE_ADDRESS_MODE: wrap 1, mirror 2, clamp 3, border 4, mirror once 5 */
	static const DkWrapMode wraps[6] = { DkWrapMode_ClampToEdge, DkWrapMode_Repeat, DkWrapMode_MirroredRepeat,
			DkWrapMode_ClampToEdge, DkWrapMode_ClampToBorder, DkWrapMode_MirrorClampToEdge };
	pd3d12_sampler_desc_t key;
	DkSamplerDescriptor made;
	DkSampler s;
	unsigned i, k;
	/* (the padding too: descriptions are compared as bytes) */
	memset(&key, 0, sizeof(key));
	key.filter = desc->filter;
	key.address[0] = desc->address[0];
	key.address[1] = desc->address[1];
	key.address[2] = desc->address[2];
	key.compare = desc->compare;
	key.border = (uint8_t)(desc->border < 3 ? desc->border : 0);
	key.aniso = desc->aniso;
	key.max_lod = desc->max_lod;
	key.min_lod = desc->min_lod;
	key.lod_bias = desc->lod_bias;
	for (i = 0; i < d->sampler_count; i++)
		if (!memcmp(&d->samplers[i], &key, sizeof(key)))
			return i;
	if (d->sampler_count == SAMPLERS_MAX)
		return 0;
	dkSamplerDefaults(&s);
	/* D3D12_FILTER: bit 0 the levels, 2 magnifying, 4 minifying, 6 anisotropic, 7 comparing */
	s.minFilter = (key.filter & 0x10) ? DkFilter_Linear : DkFilter_Nearest;
	s.magFilter = (key.filter & 0x04) ? DkFilter_Linear : DkFilter_Nearest;
	s.mipFilter = (key.filter & 0x01) ? DkMipFilter_Linear : DkMipFilter_Nearest;
	for (k = 0; k < 3; k++)
		s.wrapMode[k] = wraps[key.address[k] < 6 ? key.address[k] : 0];
	s.lodClampMin = key.min_lod;
	s.lodClampMax = key.max_lod;
	s.lodBias = key.lod_bias;
	if (key.filter & 0x80)
	{
		s.compareEnable = true;
		s.compareOp = (DkCompareOp)(key.compare ? key.compare : DkCompareOp_Never);
	}
	for (k = 0; k < 4; k++)
		s.borderColor[k].value_f = key.border == 2 || (key.border == 1 && k == 3) ? 1.0f : 0.0f;
	s.maxAnisotropy = (key.filter & 0x40) && key.aniso ? (float)key.aniso : 1.0f;
	dkSamplerDescriptorInitialize(&made, &s);
	memcpy(d->descriptors.cpu + TEXTURES_MAX * sizeof(DkImageDescriptor) + i * sizeof(made), &made, sizeof(made));
	d->descriptors_new = true;
	d->samplers[i] = key;
	d->sampler_count++;
	return i;
}

/* ---- Pipelines ---- */

uint64_t pd3d12_spec_block(pd3d12_t *d, const uint32_t *words)
{
	const uint32_t bytes = D3D12_BANK_SPEC_WORDS * (uint32_t)sizeof(uint32_t);
	unsigned i;
	for (i = 0; i < d->spec_count; i++)
		if (!memcmp(d->spec.cpu + (size_t)i * SPEC_BYTES, words, bytes))
			return d->spec.gpu + (uint64_t)i * SPEC_BYTES;
	if (d->spec_count == SPEC_BLOCKS)
		return d->spec.gpu;
	/* (one never bound before: no shader has read what was there) */
	memcpy(d->spec.cpu + (size_t)i * SPEC_BYTES, words, bytes);
	d->spec_count++;
	return d->spec.gpu + (uint64_t)i * SPEC_BYTES;
}

pd3d12_pipeline_t *pd3d12_pipeline_create(pd3d12_t *d, const pd3d12_pipeline_desc_t *desc)
{
	static const uint32_t none[D3D12_BANK_SPEC_WORDS] = { 0 };
	const unsigned vs = D3D12_BANK_ID_INDEX(desc->vs_id), ps = D3D12_BANK_ID_INDEX(desc->ps_id);
	pd3d12_pipeline_t *p;
	unsigned i;
	if (desc->layout == NULL || desc->vs_id == 0 || desc->ps_id == 0 || vs >= d->shader_count || ps >= d->shader_count
			|| !d->shader_there[vs] || !d->shader_there[ps])
		return NULL;
	p = (pd3d12_pipeline_t *)calloc(1, sizeof(*p));
	if (p == NULL)
		return NULL;
	p->layout = desc->layout;
	p->vs = vs;
	p->ps = ps;
	p->planes = d3d12_bank_entry(vs)->family;
	p->arrays = d3d12_bank_entry(ps)->family;
	p->stride = desc->stride;
	p->spec_param = desc->spec_param;
	if (p->spec_param < PD3D12_PARAMS_MAX)
		p->spec_address = pd3d12_spec_block(d, desc->spec != NULL ? desc->spec : none);
	for (i = 0; i < DK_MAX_VERTEX_ATTRIBS; i++)
	{
		p->attributes[i].isFixed = 1;
		p->attributes[i].size = DkVtxAttribSize_1x32;
		p->attributes[i].type = DkVtxAttribType_Float;
	}
	for (i = 0; i < desc->attribute_count; i++)
	{
		const pd3d12_attribute_t *a = &desc->attributes[i];
		const pdk3d_format_t *f = format_of(a->format);
		if (f == NULL || !(f->support & PD3D12_FMT_VERTEX) || a->location >= DK_MAX_VERTEX_ATTRIBS)
		{
			free(p);
			return NULL;
		}
		p->attributes[a->location].isFixed = 0;
		p->attributes[a->location].offset = a->offset;
		p->attributes[a->location].size = (DkVtxAttribSize)f->size;
		p->attributes[a->location].type = (DkVtxAttribType)f->type;
		if (p->attribute_count <= a->location)
			p->attribute_count = a->location + 1u;
	}
	switch (desc->topology)
	{
		case 1: p->primitive = DkPrimitive_Points; break;
		case 2: p->primitive = DkPrimitive_Lines; break;
		case 3: p->primitive = DkPrimitive_LineStrip; break;
		case 5: p->primitive = DkPrimitive_TriangleStrip; break;
		default: p->primitive = DkPrimitive_Triangles; break;
	}
	dkRasterizerStateDefaults(&p->raster);
	/* D3D12_CULL_MODE: none 1, front 2, back 3 */
	p->raster.cullMode = desc->cull == 2 ? DkFace_Front : desc->cull == 3 ? DkFace_Back : DkFace_None;
	p->raster.frontFace = desc->front_ccw ? DkFrontFace_CCW : DkFrontFace_CW;
	p->raster.depthClampEnable = !desc->depth_clip;
	/* the PSP's: a flat triangle has its last vertex's colour */
	p->raster.provokingVertex = DkProvokingVertex_Last;
	dkColorStateDefaults(&p->color);
	dkColorStateSetBlendEnable(&p->color, 0, desc->blend_enable);
	dkColorWriteStateDefaults(&p->write);
	dkColorWriteStateSetMask(&p->write, 0, desc->write_mask);
	/* (Direct3D 12's factors, operations and comparisons have deko3d's numbers;
	 * its blend factor is deko3d's constant colour) */
	dkBlendStateDefaults(&p->blend);
#define FACTOR(f) ((f) == 14 ? DkBlendFactor_ConstColor : (f) == 15 ? DkBlendFactor_InvConstColor : (DkBlendFactor)(f))
	if (desc->blend_enable)
	{
		p->blend.srcColorBlendFactor = FACTOR(desc->blend_src);
		p->blend.dstColorBlendFactor = FACTOR(desc->blend_dst);
		p->blend.colorBlendOp = (DkBlendOp)desc->blend_op;
		p->blend.srcAlphaBlendFactor = FACTOR(desc->blend_src_alpha);
		p->blend.dstAlphaBlendFactor = FACTOR(desc->blend_dst_alpha);
		p->blend.alphaBlendOp = (DkBlendOp)desc->blend_op_alpha;
	}
#undef FACTOR
	dkDepthStencilStateDefaults(&p->depth);
	p->depth.depthTestEnable = desc->depth_test;
	p->depth.depthWriteEnable = desc->depth_test && desc->depth_write;
	p->depth.depthCompareOp = (DkCompareOp)(desc->depth_func ? desc->depth_func : DkCompareOp_Always);
	p->depth.stencilTestEnable = desc->stencil_enable;
	if (desc->stencil_enable)
	{
		p->depth.stencilFrontFailOp = p->depth.stencilBackFailOp = (DkStencilOp)desc->stencil_fail;
		p->depth.stencilFrontDepthFailOp = p->depth.stencilBackDepthFailOp = (DkStencilOp)desc->stencil_depth_fail;
		p->depth.stencilFrontPassOp = p->depth.stencilBackPassOp = (DkStencilOp)desc->stencil_pass;
		p->depth.stencilFrontCompareOp = p->depth.stencilBackCompareOp = (DkCompareOp)desc->stencil_func;
	}
	p->stencil_read_mask = desc->stencil_read_mask;
	p->stencil_write_mask = desc->stencil_write_mask;
	d->stats.pipelines++;
	return p;
}

void pd3d12_pipeline_release(pd3d12_t *d, pd3d12_pipeline_t *p)
{
	if (p == NULL)
		return;
	if (d->pipeline == p)
		d->pipeline = NULL;
	/* (the GPU knows nothing of it either: another may have its address) */
	if (d->bound_pipeline == p)
		d->bound_pipeline = NULL;
	free(p);
}

unsigned pd3d12_pipeline_keys(pd3d12_t *d, pd3d12_pipeline_key_t *keys, unsigned max)
{
	(void)d;
	(void)keys;
	(void)max;
	return 0;
}

bool pd3d12_pipeline_preload(pd3d12_t *d, const pd3d12_pipeline_key_t *key, pd3d12_layout_t *layout,
		const void *vs, size_t vs_size, const void *ps, size_t ps_size)
{
	(void)d;
	(void)key;
	(void)layout;
	(void)vs;
	(void)vs_size;
	(void)ps;
	(void)ps_size;
	return true;
}

/* ---- Drawing ---- */

static bool target_apply(pd3d12_t *d)
{
	pd3d12_texture_t *c = target_color(d), *z = target_depth(d);
	DkImageView color, depth;
	const DkImageView *colors[1];
	if (c == NULL)
		return false;
	/* drawn into after it was sampled, or by the copies */
	if (d->copied)
		barrier(d, DkBarrier_Full, DkInvalidateFlags_Image);
	else if (c->sampled == d->fragments || (z != NULL && z->sampled == d->fragments))
		barrier(d, DkBarrier_Fragments, DkInvalidateFlags_Image);
	if (d->dirty & DIRTY_TARGET)
	{
		dkImageViewDefaults(&color, &c->image);
		colors[0] = &color;
		if (z != NULL)
			dkImageViewDefaults(&depth, &z->image);
		dkCmdBufBindRenderTargets(CMD, colors, 1, z != NULL ? &depth : NULL);
		SPENT(COST_TARGET);
		d->dirty &= ~DIRTY_TARGET;
	}
	c->drawn = d->fragments;
	if (z != NULL)
		z->drawn = d->fragments;
	d->drawn = true;
	return true;
}

void pd3d12_target_size(const pd3d12_t *d, unsigned *w, unsigned *h)
{
	const pd3d12_texture_t *c = target_color(d);
	*w = c != NULL ? c->desc.width : d->bb_width;
	*h = c != NULL ? c->desc.height : d->bb_height;
}

void pd3d12_clear(pd3d12_t *d, unsigned clear, const float *rgba, float z, unsigned stencil)
{
	DkScissor whole;
	if (clear == 0 || !room(d, DRAW_ROOM) || !target_apply(d))
		return;
	/* (a clear is within the scissor) */
	whole.x = whole.y = 0;
	pd3d12_target_size(d, &whole.width, &whole.height);
	dkCmdBufSetScissors(CMD, 0, &whole, 1);
	SPENT(COST_SCISSOR);
	d->dirty |= DIRTY_SCISSOR;
	if (clear & PD3D12_CLEAR_COLOR)
	{
		dkCmdBufClearColor(CMD, 0, DkColorMask_RGBA, rgba);
		SPENT(COST_CLEAR);
	}
	if (target_depth(d) != NULL && (clear & (PD3D12_CLEAR_DEPTH | PD3D12_CLEAR_STENCIL)))
	{
		dkCmdBufClearDepthStencil(CMD, (clear & PD3D12_CLEAR_DEPTH) != 0, z,
				(clear & PD3D12_CLEAR_STENCIL) ? 0xff : 0, (uint8_t)stencil);
		SPENT(COST_CLEAR);
	}
}

void pd3d12_bind_target(pd3d12_t *d, pd3d12_texture_t *color, pd3d12_texture_t *depth,
		unsigned clear, const float *rgba, float z, unsigned stencil)
{
	unsigned w, h;
	d->target_backbuffer = color == NULL;
	d->target_color = color;
	d->target_depth = color != NULL ? depth : NULL;
	d->dirty |= DIRTY_TARGET;
	pd3d12_target_size(d, &w, &h);
	pd3d12_set_viewport(d, 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f);
	pd3d12_set_scissor(d, 0, 0, (int)w, (int)h);
	if (clear != 0)
		pd3d12_clear(d, clear, rgba, z, stencil);
}

void pd3d12_bind_pipeline(pd3d12_t *d, pd3d12_pipeline_t *p)
{
	d->pipeline = p;
	if (p != NULL && p->spec_param < PD3D12_PARAMS_MAX && d->params[p->spec_param].address != p->spec_address)
	{
		d->params[p->spec_param].address = p->spec_address;
		d->params_dirty = true;
	}
}

void pd3d12_bind_texture(pd3d12_t *d, unsigned param, pd3d12_texture_t *t)
{
	if (param < PD3D12_PARAMS_MAX && d->params[param].texture != t)
	{
		d->params[param].texture = t;
		d->params_dirty = true;
	}
}

pd3d12_texture_t *pd3d12_bound_texture(const pd3d12_t *d, unsigned param)
{
	return param < PD3D12_PARAMS_MAX ? d->params[param].texture : NULL;
}

void pd3d12_bind_sampler(pd3d12_t *d, unsigned param, unsigned sampler)
{
	if (param < PD3D12_PARAMS_MAX && d->params[param].sampler != sampler)
	{
		d->params[param].sampler = sampler;
		d->params_dirty = true;
	}
}

void pd3d12_bind_constants(pd3d12_t *d, unsigned param, uint64_t address)
{
	if (param < PD3D12_PARAMS_MAX && d->params[param].address != address)
	{
		d->params[param].address = address;
		d->params_dirty = true;
	}
}

void pd3d12_bind_vertex_buffer(pd3d12_t *d, pd3d12_buffer_t *b, size_t offset)
{
	d->vb = b;
	d->vb_offset = offset;
	d->dirty |= DIRTY_VB;
}

void pd3d12_bind_index_buffer(pd3d12_t *d, pd3d12_buffer_t *b, size_t offset)
{
	d->ib = b;
	d->ib_offset = offset;
	d->dirty |= DIRTY_IB;
}

void pd3d12_bind_vertices(pd3d12_t *d, uint64_t address, size_t size)
{
	d->vb = NULL;
	d->vb_address = address;
	d->vb_size = size;
	d->dirty |= DIRTY_VB;
}

void pd3d12_bind_indices(pd3d12_t *d, uint64_t address, size_t size)
{
	d->ib = NULL;
	d->ib_address = address;
	d->ib_size = size;
	d->dirty |= DIRTY_IB;
}

void pd3d12_set_viewport(pd3d12_t *d, float x, float y, float w, float h, float min_z, float max_z)
{
	d->viewport[0] = x;
	d->viewport[1] = y;
	d->viewport[2] = w;
	d->viewport[3] = h;
	d->viewport[4] = min_z;
	d->viewport[5] = max_z;
	d->dirty |= DIRTY_VIEWPORT;
}

void pd3d12_set_scissor(pd3d12_t *d, int x, int y, int w, int h)
{
	d->scissor[0] = x < 0 ? 0 : x;
	d->scissor[1] = y < 0 ? 0 : y;
	d->scissor[2] = x + w;
	d->scissor[3] = y + h;
	d->dirty |= DIRTY_SCISSOR;
}

void pd3d12_set_blend_factor(pd3d12_t *d, const float *rgba)
{
	memcpy(d->blend_factor, rgba, sizeof(d->blend_factor));
	d->dirty |= DIRTY_BLEND;
}

void pd3d12_set_stencil_ref(pd3d12_t *d, unsigned ref)
{
	if (d->stencil_ref != ref)
	{
		d->stencil_ref = ref;
		d->dirty |= DIRTY_STENCIL;
	}
}

/* A register of the 3D engine that deko3d has no call for. */
static void register_write(pd3d12_t *d, uint32_t at, uint32_t value)
{
	uint32_t words[2];
	words[0] = (1u << 29) | (1u << 16) | (at >> 2);
	words[1] = value;
	dkCmdBufReplayCmds(CMD, words, 2);
	SPENT(COST_REGISTER);
}

/* Which of the eight distances there are (SET_USER_CLIP_ENABLE), and a nibble each
 * whether one clips or culls the triangles it is negative all over
 * (SET_USER_CLIP_OP): the same registers on both consoles. deko3d has the GPU clip
 * by all eight, and the compilers write them by the four, those a shader has not
 * with whatever is in the register. Those that cull are numbered after those that
 * clip. */
static void distances_apply(pd3d12_t *d, unsigned planes)
{
	const unsigned clips = planes & 15, all = clips + (planes >> 4);
	uint32_t culls = 0;
	unsigned i;
	for (i = clips; i < all; i++)
		culls |= 1u << (4 * i);
	register_write(d, 0x1510, (1u << all) - 1);
	register_write(d, 0x1940, culls);
}

#ifndef __SWITCH2__
/* deko3d 0.5.0 writes the colour's destination factor for the alpha as well.
 * Where they differ the register is written again: the 3D engine's
 * IndependentBlend[0].FuncAlphaDst. A deko3d that has it right is given what it
 * wrote already. */
static void alpha_factor(pd3d12_t *d, const DkBlendState *blend)
{
	const uint32_t factor = (uint32_t)blend->dstAlphaBlendFactor;
	if (blend->dstAlphaBlendFactor == blend->dstColorBlendFactor)
		return;
	register_write(d, 0x1e18, (factor & 0x1fu) | ((factor & 0x20u) ? 0xc000u : 0u));
}
#endif

static void pipeline_apply(pd3d12_t *d, const pd3d12_pipeline_t *p)
{
	const pd3d12_pipeline_t *was = d->bound_pipeline;
	const bool blends = p->color.blendEnableMask != 0;
	if (was == p)
		return;
	if (was == NULL || was->vs != p->vs || was->ps != p->ps)
	{
		const DkShader *shaders[2];
		shaders[0] = &d->shaders[p->vs];
		shaders[1] = &d->shaders[p->ps];
		dkCmdBufBindShaders(CMD, DkStageFlag_GraphicsMask, shaders, 2);
		SPENT(COST_SHADERS);
		if (was == NULL || was->planes != p->planes)
			distances_apply(d, p->planes);
	}
	if (was == NULL || memcmp(&was->raster, &p->raster, sizeof(p->raster)))
	{
		dkCmdBufBindRasterizerState(CMD, &p->raster);
		SPENT(COST_RASTERIZER);
	}
	if (was == NULL || memcmp(&was->color, &p->color, sizeof(p->color)))
	{
		dkCmdBufBindColorState(CMD, &p->color);
		SPENT(COST_COLOR);
	}
	if (was == NULL || memcmp(&was->write, &p->write, sizeof(p->write)))
	{
		dkCmdBufBindColorWriteState(CMD, &p->write);
		SPENT(COST_WRITE);
	}
	if (blends && (was == NULL || was->color.blendEnableMask == 0 || memcmp(&was->blend, &p->blend, sizeof(p->blend))))
	{
		dkCmdBufBindBlendStates(CMD, 0, &p->blend, 1);
#ifndef __SWITCH2__
		alpha_factor(d, &p->blend);
#endif
		SPENT(COST_BLEND);
	}
	if (was == NULL || memcmp(&was->depth, &p->depth, sizeof(p->depth)))
	{
		dkCmdBufBindDepthStencilState(CMD, &p->depth);
		SPENT(COST_DEPTH);
	}
	if (was == NULL || was->stencil_read_mask != p->stencil_read_mask || was->stencil_write_mask != p->stencil_write_mask)
		d->dirty |= DIRTY_STENCIL;
	if (was == NULL || was->attribute_count != p->attribute_count
			|| memcmp(was->attributes, p->attributes, p->attribute_count * sizeof(p->attributes[0])))
	{
		dkCmdBufBindVtxAttribState(CMD, p->attributes, p->attribute_count);
		SPENT(COST_VTX_STATE);
	}
	if (was == NULL || was->layout != p->layout || was->arrays != p->arrays)
		d->params_dirty = true;
	d->bound_pipeline = p;
}

/* The textures and blocks the layout has, to the queue. */
static void params_apply(pd3d12_t *d, const pd3d12_layout_t *l, unsigned arrays)
{
	unsigned i, stage;
	for (i = 0; i < l->count; i++)
	{
		const pd3d12_binding_t *b = &l->bindings[i];
		if (b->kind == PD3D12_BIND_CONSTANTS)
		{
			const uint64_t address = d->params[i].address;
			const unsigned at = b->space == 2 ? BINDING_SPEC : b->reg;
			DkBufExtents block;
			if (address == 0)
				continue;
			block.addr = address;
			block.size = b->space == 2 ? SPEC_BYTES : UNIFORM_BYTES;
			for (stage = 0; stage < STAGES; stage++)
				if ((b->stages & (stage == 0 ? PD3D12_STAGE_VERTEX : PD3D12_STAGE_PIXEL)) && d->bound_uniforms[stage][at] != address)
				{
					dkCmdBufBindUniformBuffers(CMD, stage == 0 ? DkStage_Vertex : DkStage_Fragment, at, &block, 1);
					SPENT(COST_UNIFORM);
					d->bound_uniforms[stage][at] = address;
				}
		}
		else if (b->kind != PD3D12_BIND_SAMPLER)
		{
			const pd3d12_texture_t *t = d->params[i].texture;
			const bool array = (arrays >> b->reg) & 1;
			const int image = t == NULL ? (array ? 1 : 0) : !array ? t->descriptor : t->descriptor_array >= 0 ? t->descriptor_array : 1;
			unsigned sampler = l->sampler[i] >= 0 ? d->params[l->sampler[i]].sampler : 0;
			DkResHandle handle;
			if (sampler >= d->sampler_count)
				sampler = 0;
			handle = dkMakeTextureHandle((uint32_t)image, sampler);
			if (d->bound_textures[b->reg] != handle)
			{
				dkCmdBufBindTextures(CMD, DkStage_Fragment, b->reg, &handle, 1);
				SPENT(COST_TEXTURE);
				d->bound_textures[b->reg] = handle;
			}
		}
	}
	d->params_dirty = false;
}

/* What changed since the last draw, to the list. */
static bool apply(pd3d12_t *d, bool indexed)
{
	const pd3d12_pipeline_t *p = d->pipeline;
	const pd3d12_layout_t *l;
	const pd3d12_texture_t *color, *depth;
	bool wait = false;
	unsigned i, w, h;
	if (p == NULL)
		return false;
	color = target_color(d);
	depth = target_depth(d);
	pd3d12_target_size(d, &w, &h);
	if (color == NULL || d->scissor[2] <= d->scissor[0] || d->scissor[3] <= d->scissor[1]
			|| d->scissor[0] >= (int)w || d->scissor[1] >= (int)h || !(d->viewport[2] > 0.0f) || !(d->viewport[3] > 0.0f))
		return false;
	/* (pushed first: the memory for a buffer may be new) */
	if ((d->dirty & DIRTY_VB) && d->vb != NULL)
	{
		d->vb_address = buffer_address(d, d->vb) + d->vb_offset;
		d->vb_size = d->vb->size - d->vb_offset;
	}
	if (indexed && (d->dirty & DIRTY_IB) && d->ib != NULL)
	{
		d->ib_address = buffer_address(d, d->ib) + d->ib_offset;
		d->ib_size = d->ib->size - d->ib_offset;
	}
	if (d->vb_address == 0 || (indexed && d->ib_address == 0) || !room(d, DRAW_ROOM))
		return false;
	/* a texture that was drawn into since it could last be sampled */
	l = p->layout;
	for (i = 0; i < l->count; i++)
	{
		const pd3d12_texture_t *t = d->params[i].texture;
		if ((l->bindings[i].kind == PD3D12_BIND_TEXTURE || l->bindings[i].kind == PD3D12_BIND_TEXTURE_ARRAY)
				&& t != NULL && t->drawn == d->fragments)
			wait = true;
	}
	if (d->copied)
		barrier(d, DkBarrier_Full, DkInvalidateFlags_Image);
	else if (wait)
		barrier(d, DkBarrier_Fragments, DkInvalidateFlags_Image);
	else if (d->descriptors_new)
		barrier(d, DkBarrier_None, 0);
	if (!target_apply(d))
		return false;
	for (i = 0; i < l->count; i++)
	{
		pd3d12_texture_t *t = d->params[i].texture;
		if ((l->bindings[i].kind == PD3D12_BIND_TEXTURE || l->bindings[i].kind == PD3D12_BIND_TEXTURE_ARRAY)
				&& t != NULL && t != color && t != depth)
			t->sampled = d->fragments;
	}
	pipeline_apply(d, p);
	if (d->params_dirty)
		params_apply(d, l, p->arrays);
	if (d->bound_stride != p->stride)
	{
		DkVtxBufferState state;
		state.stride = p->stride;
		state.divisor = 0;
		dkCmdBufBindVtxBufferState(CMD, &state, 1);
		SPENT(COST_VTX_STATE);
		d->bound_stride = p->stride;
	}
	if (d->dirty & DIRTY_VB)
	{
		DkBufExtents vertices;
		vertices.addr = d->vb_address;
		vertices.size = d->vb_size;
		dkCmdBufBindVtxBuffers(CMD, 0, &vertices, 1);
		SPENT(COST_VTX_BUFFER);
	}
	if (indexed && (d->dirty & DIRTY_IB))
	{
		dkCmdBufBindIdxBuffer(CMD, DkIdxFormat_Uint16, d->ib_address);
		SPENT(COST_IDX_BUFFER);
		d->dirty &= ~DIRTY_IB;
	}
	if (d->dirty & DIRTY_VIEWPORT)
	{
		DkViewport viewport;
		viewport.x = d->viewport[0];
		viewport.y = d->viewport[1];
		viewport.width = d->viewport[2];
		viewport.height = d->viewport[3];
		viewport.near = d->viewport[4];
		viewport.far = d->viewport[5];
		dkCmdBufSetViewports(CMD, 0, &viewport, 1);
		SPENT(COST_VIEWPORT);
	}
	if (d->dirty & DIRTY_SCISSOR)
	{
		DkScissor scissor;
		scissor.x = (uint32_t)d->scissor[0];
		scissor.y = (uint32_t)d->scissor[1];
		scissor.width = (uint32_t)((d->scissor[2] < (int)w ? d->scissor[2] : (int)w) - d->scissor[0]);
		scissor.height = (uint32_t)((d->scissor[3] < (int)h ? d->scissor[3] : (int)h) - d->scissor[1]);
		dkCmdBufSetScissors(CMD, 0, &scissor, 1);
		SPENT(COST_SCISSOR);
	}
	if (d->dirty & DIRTY_BLEND)
	{
		dkCmdBufSetBlendConst(CMD, d->blend_factor[0], d->blend_factor[1], d->blend_factor[2], d->blend_factor[3]);
		SPENT(COST_BLEND_CONST);
	}
	if (d->dirty & DIRTY_STENCIL)
	{
		dkCmdBufSetStencil(CMD, DkFace_FrontAndBack, p->stencil_write_mask, (uint8_t)d->stencil_ref, p->stencil_read_mask);
		SPENT(COST_STENCIL);
	}
	d->dirty &= DIRTY_IB;
	return true;
}

void pd3d12_draw(pd3d12_t *d, unsigned count, unsigned first)
{
	if (count == 0 || !apply(d, false))
		return;
	dkCmdBufDraw(CMD, d->pipeline->primitive, count, 1, first, 0);
	SPENT(COST_DRAW);
}

void pd3d12_draw_indexed(pd3d12_t *d, unsigned count, unsigned first, int base_vertex)
{
	if (count == 0 || !apply(d, true))
		return;
	dkCmdBufDrawIndexed(CMD, d->pipeline->primitive, count, 1, first, base_vertex, 0);
	SPENT(COST_DRAW);
}

bool pd3d12_held(const pd3d12_t *d)
{
	(void)d;
	return false;
}

bool pd3d12_queue_behind(const pd3d12_t *d)
{
	unsigned i;
	if (d->slot_count < SLOTS_MAX)
		return false;
	for (i = 0; i < d->slot_count; i++)
	{
		DkFence fence = d->slots[i].fence;
		if (i != d->slot && (!d->slots[i].pending || dkFenceWait(&fence, 0) == DkResult_Success))
			return false;
	}
	return true;
}

/* ---- The frame ---- */

/* What was given under the index the frontend has now is done with: it waits
 * for an index before the retro_run that has it. The last one is shown again
 * until it has another. */
static void target_pick(pd3d12_t *d)
{
	const unsigned given = d->iface->get_sync_index(d->iface->handle) + 1;
	unsigned i;
	for (i = 0; i < d->target_count; i++)
		if (d->targets[i] != NULL && d->targets[i]->given == given && d->targets[i] != d->handed)
			d->targets[i]->given = 0;
	if (d->targets[d->target] != NULL && d->targets[d->target]->given == 0 && d->targets[d->target] != d->handed)
		return; /* (one drawn and not handed over is drawn over) */
	for (i = 0; i < d->target_count; i++)
		if (d->targets[i] != NULL && d->targets[i]->given == 0 && d->targets[i] != d->handed)
		{
			d->target = i;
			if (d->target_backbuffer)
				d->dirty |= DIRTY_TARGET;
			return;
		}
}

static pd3d12_texture_t *backbuffer_new(pd3d12_t *d)
{
	pd3d12_texture_desc_t desc;
	memset(&desc, 0, sizeof(desc));
	desc.width = d->bb_width;
	desc.height = d->bb_height;
	desc.format = d->bb_format;
	desc.flags = PD3D12_TEX_RENDER_TARGET;
	/* (copied from by the frontend's 2D engine) */
	return texture_new(d, &desc, DkImageFlags_Usage2DEngine);
}

/* The frontend reads a picture until it has shown another under every index:
 * twice round, and those of another size are no one's. */
static void retired_age(pd3d12_t *d, bool all)
{
	unsigned i = 0;
	while (i < d->retired_count)
	{
		if (all || d->stats.frames - d->retired_frame[i] > 2 * d->target_count)
		{
			dead_add(d, &d->retired[i]->dead, DEAD_TEXTURE);
			d->retired_count--;
			d->retired[i] = d->retired[d->retired_count];
			d->retired_frame[i] = d->retired_frame[d->retired_count];
		}
		else
			i++;
	}
}

static void backbuffers_release(pd3d12_t *d)
{
	unsigned i;
	d->handed = NULL;
	if (d->retired_count + d->target_count > RETIRED_MAX)
	{
		/* (resized time and again with nothing shown in between) */
		d->iface->set_image(d->iface->handle, NULL, NULL);
		d->iface->wait_sync_index(d->iface->handle);
		retired_age(d, true);
	}
	for (i = 0; i < d->target_count; i++)
	{
		if (d->targets[i] != NULL)
		{
			d->retired[d->retired_count] = d->targets[i];
			d->retired_frame[d->retired_count++] = d->stats.frames;
		}
		d->targets[i] = NULL;
	}
	if (d->bb_depth != NULL)
		pd3d12_texture_release(d, d->bb_depth);
	d->bb_depth = NULL;
}

bool pd3d12_backbuffer_size(pd3d12_t *d, unsigned width, unsigned height, unsigned format, unsigned flags)
{
	bool ok = true;
	unsigned i;
	if (width != d->bb_width || height != d->bb_height || format != d->bb_format || flags != d->bb_flags || width == 0 || height == 0)
	{
		backbuffers_release(d);
		d->bb_width = width;
		d->bb_height = height;
		d->bb_format = format;
		d->bb_flags = flags;
		if (d->target_backbuffer)
			d->dirty |= DIRTY_TARGET;
	}
	if (width == 0 || height == 0)
		return true;
	for (i = 0; i < d->target_count; i++)
		if (d->targets[i] == NULL)
		{
			d->targets[i] = backbuffer_new(d);
			ok = ok && d->targets[i] != NULL;
		}
	if ((flags & PD3D12_BACKBUFFER_DEPTH) && d->bb_depth == NULL)
	{
		pd3d12_texture_desc_t desc;
		memset(&desc, 0, sizeof(desc));
		desc.width = width;
		desc.height = height;
		desc.format = 45; /* DXGI_FORMAT_D24_UNORM_S8_UINT */
		desc.flags = PD3D12_TEX_DEPTH;
		d->bb_depth = texture_new(d, &desc, 0);
		ok = ok && d->bb_depth != NULL;
	}
	return ok;
}

void pd3d12_frame_begin(pd3d12_t *d)
{
	target_pick(d);
}

bool pd3d12_frame_end(pd3d12_t *d)
{
	pd3d12_texture_t *bb = d->targets[d->target];
	struct retro_deko3d_image image;
	const DkFence *fence = &SLOT->fence;
	if (bb == NULL || dkQueueIsInErrorState(d->queue))
	{
		pd3d12_flush(d);
		return false;
	}
	submit(d);
	image.image = &bb->image;
	image.x = image.y = 0;
	image.width = image.image_width = bb->desc.width;
	image.height = image.image_height = bb->desc.height;
	d->iface->set_image(d->iface->handle, &image, fence);
	bb->given = d->iface->get_sync_index(d->iface->handle) + 1;
	/* The one before, given under this same index (the frontend showed none of
	 * it, and the index stayed), is no longer read. */
	if (d->handed != NULL && d->handed != bb && d->handed->given == bb->given)
		d->handed->given = 0;
	d->handed = bb;
	d->stats.frames++;
	recycle_age(d);
	if (d->retired_count != 0)
		retired_age(d, false);
	slot_acquire(d);
	return true;
}

unsigned pd3d12_frame_index(const pd3d12_t *d, unsigned *mask)
{
	if (mask != NULL)
		*mask = d->iface->get_sync_index_mask(d->iface->handle);
	return d->iface->get_sync_index(d->iface->handle);
}

void pd3d12_bound_save(const pd3d12_t *d, pd3d12_bound_t *b)
{
	unsigned i;
	b->backbuffer = d->target_backbuffer;
	b->color = d->target_color;
	b->depth = d->target_depth;
	b->pipeline = d->pipeline;
	for (i = 0; i < PD3D12_PARAMS_MAX; i++)
	{
		b->textures[i] = d->params[i].texture;
		b->addresses[i] = d->params[i].address;
		b->samplers[i] = d->params[i].sampler;
	}
	b->vb = d->vb;
	b->ib = d->ib;
	b->vb_address = d->vb_address;
	b->ib_address = d->ib_address;
	b->vb_size = d->vb_size;
	b->ib_size = d->ib_size;
	b->vb_offset = d->vb_offset;
	b->ib_offset = d->ib_offset;
	memcpy(b->viewport, d->viewport, sizeof(b->viewport));
	memcpy(b->scissor, d->scissor, sizeof(b->scissor));
}

void pd3d12_bound_restore(pd3d12_t *d, const pd3d12_bound_t *b)
{
	unsigned i;
	d->target_backbuffer = b->backbuffer;
	d->target_color = b->color;
	d->target_depth = b->depth;
	d->pipeline = b->pipeline;
	for (i = 0; i < PD3D12_PARAMS_MAX; i++)
	{
		d->params[i].texture = b->textures[i];
		d->params[i].address = b->addresses[i];
		d->params[i].sampler = b->samplers[i];
	}
	d->vb = b->vb;
	d->ib = b->ib;
	d->vb_address = b->vb_address;
	d->ib_address = b->ib_address;
	d->vb_size = b->vb_size;
	d->ib_size = b->ib_size;
	d->vb_offset = b->vb_offset;
	d->ib_offset = b->ib_offset;
	memcpy(d->viewport, b->viewport, sizeof(d->viewport));
	memcpy(d->scissor, b->scissor, sizeof(d->scissor));
	d->dirty |= DIRTY_TARGET | DIRTY_VIEWPORT | DIRTY_SCISSOR | DIRTY_VB | DIRTY_IB;
	d->params_dirty = true;
}

unsigned pd3d12_serial(const pd3d12_t *d)
{
	return d->serial;
}

/* ---- The device ---- */

const pd3d12_stats_t *pd3d12_stats(const pd3d12_t *d)
{
	return &d->stats;
}

unsigned pd3d12_interface_version(const pd3d12_t *d)
{
	(void)d;
	return 2; /* (the frame goes with its fence) */
}

/* Every shader of the bank, into the memory the GPU runs them from. */
static bool shaders_make(pd3d12_t *d)
{
	uint32_t size = 0;
	unsigned i;
	int pass;
	d->shader_count = d3d12_bank_count();
	d->shaders = (DkShader *)calloc(d->shader_count, sizeof(*d->shaders));
	d->shader_there = (bool *)calloc(d->shader_count, sizeof(*d->shader_there));
	if (d->shaders == NULL || d->shader_there == NULL)
		return false;
	for (pass = 0; pass < 2; pass++)
	{
		uint32_t at = 0;
		for (i = 0; i < d->shader_count; i++)
		{
			size_t bytes = 0;
			const uint32_t *words = (const uint32_t *)d3d12_bank_container(i, 0, &bytes);
			/* (a DKSH is its control section, which only deko3d reads, now, and
			 * then the code, which is the GPU's: words 2 and 3 say how large) */
			if (words == NULL)
				continue;
			if (words[2] > bytes || words[3] > bytes - words[2])
				return false;
			if (pass == 1)
			{
				DkShaderMaker maker;
				memcpy(d->code.cpu + at, (const uint8_t *)words + words[2], words[3]);
				dkShaderMakerDefaults(&maker, d->code.block, at);
				maker.control = words;
				dkShaderInitialize(&d->shaders[i], &maker);
				if (!dkShaderIsValid(&d->shaders[i]))
					return false;
				d->shader_there[i] = true;
			}
			at += (words[3] + DK_SHADER_CODE_ALIGNMENT - 1) & ~(uint32_t)(DK_SHADER_CODE_ALIGNMENT - 1);
		}
		size = at;
		/* (the end of code memory is not to be used: the GPU reads ahead) */
		if (pass == 0 && !memory_make(d, &d->code, size + DK_SHADER_CODE_UNUSABLE_SIZE,
				DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code))
			return false;
	}
	return true;
}

/* Descriptors 0 and 1: the texture, and the array of one, of a parameter that
 * nothing is bound to. */
static bool nothing_make(pd3d12_t *d)
{
	static const uint8_t black[4] = { 0, 0, 0, 0 };
	pd3d12_texture_desc_t desc;
	pd3d12_texture_t *t;
	memset(&desc, 0, sizeof(desc));
	desc.width = desc.height = 1;
	desc.format = 28; /* DXGI_FORMAT_R8G8B8A8_UNORM */
	desc.flags = PD3D12_TEX_RENDER_TARGET;
	t = texture_new(d, &desc, 0);
	/* (the first two there are; it stays until the device goes) */
	if (t == NULL || t->descriptor != 0 || t->descriptor_array != 1)
		return false;
	d->targets[TARGETS_MAX - 1] = t;
	return pd3d12_texture_upload(d, t, 0, 0, 0, 1, 1, black, 4);
}

pd3d12_t *pd3d12_create(const PD3D12_INTERFACE *iface, pd3d12_log_t log, void *user)
{
	pd3d12_t *d;
	DkQueueMaker maker;
	pd3d12_sampler_desc_t sampler;
	uint32_t mask;
	unsigned i;
	if (iface == NULL || iface->device == NULL || !pdk3d_library_there())
		return NULL;
	d = (pd3d12_t *)calloc(1, sizeof(*d));
	if (d == NULL)
		return NULL;
	d->log = log;
	d->user = user;
	d->iface = iface;
	d->device = iface->device;
	d->target_backbuffer = true;
	d->fragments = 1;
	d->target_count = 1;
	for (mask = iface->get_sync_index_mask(iface->handle); mask != 0; mask >>= 1)
		d->target_count += mask & 1;
	if (d->target_count > TARGETS_MAX - 1)
		d->target_count = TARGETS_MAX - 1;
	for (i = 0; i < HEAP_BLOCKS; i++)
		d->heap_first[i] = NO_RANGE;
	d->range_free = NO_RANGE;
	d->ranges = (pdk3d_range_t *)malloc(RANGES_MAX * sizeof(*d->ranges));
	d->descriptor_free = (uint16_t *)malloc(TEXTURES_MAX * sizeof(*d->descriptor_free));
	for (i = RANGES_MAX; d->ranges != NULL && i-- > 0;)
		range_give(d, (uint16_t)i);
	dkQueueMakerDefaults(&maker, d->device);
	maker.flags = DkQueueFlags_Graphics;
	maker.commandMemorySize = 4 * DK_QUEUE_MIN_CMDMEM_SIZE;
	maker.flushThreshold = maker.commandMemorySize / 8;
	d->queue = dkQueueCreate(&maker);
	if (d->queue == NULL || d->ranges == NULL || d->descriptor_free == NULL
			|| !memory_shared(d, &d->descriptors, TEXTURES_MAX * sizeof(DkImageDescriptor) + SAMPLERS_MAX * sizeof(DkSamplerDescriptor))
			|| !memory_shared(d, &d->spec, SPEC_BLOCKS * SPEC_BYTES) || !shaders_make(d))
		goto fail;
	/* block 0: every word zero */
	memset(d->spec.cpu, 0, SPEC_BYTES);
	d->spec_count = 1;
	for (i = 0; i < SLOTS_MIN; i++)
	{
		if (!slot_open(d, &d->slots[i]))
			goto fail;
		d->slot_count++;
	}
	slot_begin(d, 0);
	if (!nothing_make(d))
		goto fail;
	/* sampler 0: nearest, clamped */
	memset(&sampler, 0, sizeof(sampler));
	sampler.address[0] = sampler.address[1] = sampler.address[2] = 3;
	pd3d12_sampler(d, &sampler);
	pdk3d_logf(d, PD3D12_LOG_INFO, "deko3d: %u pictures, %u KB of shaders", d->target_count, (unsigned)(d->code.size >> 10));
	return d;
fail:
	pdk3d_logf(d, PD3D12_LOG_ERROR, "deko3d: the device core could not be set up");
	pd3d12_destroy(d);
	return NULL;
}

void pd3d12_destroy(pd3d12_t *d)
{
	unsigned i;
	if (d == NULL)
		return;
	if (d->stats.frames != 0)
	{
		/* the frontend shows none of the pictures any longer, and has read them */
		d->iface->set_image(d->iface->handle, NULL, NULL);
		d->iface->wait_sync_index(d->iface->handle);
	}
	submit(d);
	if (d->queue != NULL)
		dkQueueWaitIdle(d->queue);
	pdk3d_logf(d, PD3D12_LOG_INFO, "deko3d: %u frames, %u pipelines, %u waits, %u of them for a list the GPU still had",
			d->stats.frames, d->stats.pipelines, d->stats.fence_waits, d->stats.slot_waits);
	if (d->stats.textures_made || d->stats.textures_reused)
		pdk3d_logf(d, PD3D12_LOG_INFO, "deko3d: %u textures made, %u more uploaded into one that was released",
				d->stats.textures_made, d->stats.textures_reused);
	backbuffers_release(d);
	retired_age(d, true);
	if (d->targets[TARGETS_MAX - 1] != NULL)
		dead_add(d, &d->targets[TARGETS_MAX - 1]->dead, DEAD_TEXTURE);
	for (i = 0; i < d->recycle_count; i++)
		dead_add(d, &d->recycle[i]->dead, DEAD_TEXTURE);
	d->serial_done = d->serial;
	dead_reap(d);
	for (i = 0; i < SLOTS_MAX; i++)
		slot_close(&d->slots[i]);
	if (d->queue != NULL)
		dkQueueDestroy(d->queue);
	memory_free(&d->readback);
	memory_free(&d->spec);
	memory_free(&d->descriptors);
	memory_free(&d->code);
	for (i = 0; i < HEAP_BLOCKS; i++)
		memory_free(&d->heap[i]);
	free(d->ranges);
	free(d->descriptor_free);
	free(d->shaders);
	free(d->shader_there);
	free(d);
}
