/* Copyright (c) 2017- PPSSPP Project. */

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

#include <limits.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <encodings/rzstd.h>
#include <retro_inline.h>
#include <retro_miscellaneous.h>

#include "Common/CommonTypes.h"
#include "Common/Data/Format/SnappyDecode.h"
#include "Common/LogC.h"
#include "Core/Config.h"
#include "Core/CoreTimingC.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceDisplay.h"
#include "Core/HLE/sceKernelMemory.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/PSPLoaders.h"
#include "Core/Util/SafePath.h"
#include "GPU/GPUC.h"
#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"

/* The format of the files */

#define DUMP_MAGIC       "PPSSPPGE"
/* 2 is compressed with Snappy, 3 has FRAMEBUF0 and on, 4 the game's ID, 5 is compressed with Zstandard, and 6 corrects
 * the flag for changed VRAM. */
#define DUMP_VERSION     6
#define DUMP_MIN_VERSION 2

typedef struct {
	char magic[8];
	u32 version;
	char game_id[9];
	u8 pad[3];
} dump_header_t;

enum {
	DUMP_INIT        = 0,
	DUMP_REGISTERS   = 1,
	DUMP_VERTICES    = 2,
	DUMP_INDICES     = 3,
	DUMP_CLUT        = 4,
	DUMP_TRANSFERSRC = 5,
	DUMP_MEMSET      = 6,
	DUMP_MEMCPYDEST  = 7,
	DUMP_MEMCPYDATA  = 8,
	DUMP_DISPLAY     = 9,
	DUMP_CLUTADDR    = 10,
	DUMP_EDRAMTRANS  = 11,
	DUMP_TEXTURE0    = 0x10,  /* to 0x17, by level */
	DUMP_FRAMEBUF0   = 0x18   /* to 0x1F */
};

/* A command is a type, and the size and the place of what it has in the data, without gaps. */
#define COMMAND_SIZE 9
/* Zeros after the data, for those that always read as much as they are supposed to have */
#define DATA_PADDING 4096

/* Dumps can be larger than the memory of a PSP, because they have generated data too. So the data is mapped there in
 * slabs as it is needed, and what is not all in one of them gets memory of its own. The slabs that were not used for
 * the longest go first, and the others go around. The numbers are low as there are only 24 MB, but it may take 10 at
 * the same time: textures, vertices and indices. */
#define SLAB_SIZE     (1024 * 1024)
#define SLAB_COUNT    10
#define EXTRA_COUNT   10
#define LIST_BUF_SIZE (256 * 1024)

typedef struct {
	u32 address;    /* 0 without memory */
	u32 pos;        /* in the data */
	u32 last_used;  /* for a slab */
	u32 size;       /* for the others */
} mapping_t;

/* The framebuffers drawn to so far, by where they are in VRAM, and the areas that the draws could reach */
typedef struct {
	u32 start;
	u32 stride;  /* in bytes */
	u32 bpp;
} drawn_target_t;

typedef struct {
	int target;
	int x1, y1, x2, y2;
} drawn_rect_t;

typedef struct {
	s32 begin;
	s32 end;
} span_t;

typedef struct {
	/* The file */
	char path[PSP_PATH_SIZE];
	u32 version;    /* 0 for none */
	u8 *commands;
	u32 count;
	u8 *data;
	u32 data_size;

	/* Where it is. A command that has to let the GPU go on returns, and is run again from its start once that is
	 * done. step is how many times it did. */
	bool running;
	u32 index;
	int step;
	bool stalled;   /* the last was for the list to go on */

	mapping_t slabs[SLAB_COUNT];
	mapping_t extra[EXTRA_COUNT];
	u32 generation;
	int next_extra;

	/* The display list */
	u32 list_buf;
	u32 list_pos;
	u32 list_id;

	u32 memcpy_dest;
	u32 clut_addr;
	u32 clut_flags;
	u16 last_bufw[8];
	u32 last_tex[8];
	u32 last_base;

	/* The registers that say where a draw goes */
	u32 fb_ptr;
	u32 fb_width;
	u32 fb_format;
	u32 region2;
	u32 scissor2;
	u32 vert_type;
	u32 zb_ptr;
	u32 zb_width;
	bool z_test;
	bool z_write_disable;
	u32 clear_mode;
	/* The vertices for the next draw */
	u32 verts_pos;
	u32 verts_size;
} replay_t;

/* These stay from one frame to the next. */
typedef struct {
	void *data;
	int count;
	int capacity;
} array_t;

static replay_t replay;
static array_t list_queue;     /* commands for the list before the next registers, u32 */
static array_t drawn_targets;
static array_t drawn_rects;
static array_t drawn_spans;    /* the ones in what is copied */

/* One more at the end, NULL without memory */
static void *array_add(array_t *array, size_t size)
{
	if (array->count == array->capacity)
	{
		const int capacity = array->capacity ? array->capacity * 2 : 64;
		void *data         = realloc(array->data, capacity * size);

		if (!data)
			return NULL;
		array->data     = data;
		array->capacity = capacity;
	}
	return (u8 *)array->data + array->count++ * size;
}

static void array_free(array_t *array)
{
	free(array->data);
	memset(array, 0, sizeof(*array));
}

static void queue_command(u32 cmd, u32 param)
{
	u32 *op = (u32 *)array_add(&list_queue, sizeof(u32));

	if (op)
		*op = (cmd << 24) | param;
}

/* True if the command has to return, for the GPU to draw what there is in the list. n counts the places in a command
 * where it does that. */
static bool sync_stall(replay_t *r, int n)
{
	bool run;

	if (r->step > n || r->list_buf == 0)
		return false;
	r->step    = n + 1;
	r->stalled = true;
	hleEatCycles(190);
	hleCoreTimingForceCheck();
	gpu_replay_update_stall(r->list_id, r->list_pos, &run);
	if (run)
		hleSplitSyscallOverGe();
	return true;
}

/* The time that the list took */
static void stall_done(replay_t *r)
{
	const s64 ticks = gpu_list_ticks(r->list_id);
	const s64 now   = coretiming_ticks();

	r->stalled = false;
	if (ticks != -1 && ticks > now)
		currentMIPS->downcount -= (int)(ticks - now);
}

static u32 map_alloc(u32 size, bool from_top, const char *tag)
{
	const u32 address = block_alloc(&userMemory, &size, from_top, tag);

	return address == (u32)-1 ? 0 : address;
}

static void map_free(mapping_t *map)
{
	if (map->address)
		block_free(&userMemory, map->address);
	memset(map, 0, sizeof(*map));
}

/* Contiguous memory for a part of the data. False if the command has to return first. address is 0 if there is none. */
static bool map_data(replay_t *r, u32 pos, u32 size, u32 *address)
{
	const u32 slab_pos = pos / SLAB_SIZE * SLAB_SIZE;
	mapping_t *map;
	int i;

	*address = 0;
	if (slab_pos == (pos + size - 1) / SLAB_SIZE * SLAB_SIZE)
	{
		map = &r->slabs[0];
		for (i = 0; i < SLAB_COUNT; i++)
		{
			mapping_t *slab = &r->slabs[i];

			if (slab->address && slab->pos == slab_pos)
			{
				slab->last_used = r->generation;
				*address        = slab->address + (pos - slab_pos);
				return true;
			}
			/* One without memory counts as the oldest. */
			if (map->address && (!slab->address || slab->last_used < map->last_used))
				map = slab;
		}

		/* What is drawn yet may be with what was there. */
		if (sync_stall(r, 0))
			return false;
		if (!map->address && !(map->address = map_alloc(SLAB_SIZE, false, "Slab")))
			return true;
		map->pos       = slab_pos;
		map->last_used = ++r->generation;
		MemcpyToGuestUnchecked(map->address, r->data + slab_pos, MIN(SLAB_SIZE, r->data_size - slab_pos));
		*address       = map->address + (pos - slab_pos);
		return true;
	}

	/* It's likely that large ones are used again. */
	for (i = 0; i < EXTRA_COUNT; i++)
	{
		map = &r->extra[i];
		if (map->address && map->pos == pos && map->size >= size)
		{
			*address = map->address;
			return true;
		}
	}

	if (sync_stall(r, 0))
		return false;
	map           = &r->extra[r->next_extra];
	r->next_extra = (r->next_extra + 1) % EXTRA_COUNT;
	map_free(map);
	if (!(map->address = map_alloc(size, false, "Straddle extra")))
	{
		/* Hopefully none of these are still in use. */
		for (i = 0; i < EXTRA_COUNT; i++)
			map_free(&r->extra[i]);
		if (!(map->address = map_alloc(size, false, "Straddle extra")))
			return true;
	}
	map->pos  = pos;
	map->size = size;
	MemcpyToGuestUnchecked(map->address, r->data + pos, size);
	*address  = map->address;
	return true;
}

/* The bounds of what a draw in through mode has, in pixels, or false if they aren't simple to read (indexed, morphed
 * or not in through mode) */
static bool through_mode_bounds(u32 vtype, const u8 *data, u32 size, u32 count, drawn_rect_t *bounds)
{
	static const u8 comp_sizes[4]  = { 0, 1, 2, 4 };
	static const u8 color_sizes[8] = { 0, 0, 0, 0, 2, 2, 2, 4 };
	u32 sizes[5], counts[5];
	u32 offset = 0, align = 1, pos_offset = 0, stride, i;

	if ((vtype & GE_VTYPE_THROUGH) == 0 || (vtype & GE_VTYPE_IDX_MASK) != 0 || (vtype & GE_VTYPE_MORPHCOUNT_MASK) != 0 || count == 0)
		return false;

	sizes[0]  = comp_sizes[(vtype & GE_VTYPE_WEIGHT_MASK) >> GE_VTYPE_WEIGHT_SHIFT];
	counts[0] = ((vtype & GE_VTYPE_WEIGHTCOUNT_MASK) >> GE_VTYPE_WEIGHTCOUNT_SHIFT) + 1;
	sizes[1]  = comp_sizes[(vtype & GE_VTYPE_TC_MASK) >> GE_VTYPE_TC_SHIFT];
	counts[1] = 2;
	sizes[2]  = color_sizes[(vtype & GE_VTYPE_COL_MASK) >> GE_VTYPE_COL_SHIFT];
	counts[2] = 1;
	sizes[3]  = comp_sizes[(vtype & GE_VTYPE_NRM_MASK) >> GE_VTYPE_NRM_SHIFT];
	counts[3] = 3;
	sizes[4]  = comp_sizes[(vtype & GE_VTYPE_POS_MASK) >> GE_VTYPE_POS_SHIFT];
	counts[4] = 3;
	if (sizes[4] == 0)
		return false;

	/* Each is aligned to its own size, and the vertex to the largest. */
	for (i = 0; i < 5; i++)
	{
		if (sizes[i] == 0)
			continue;
		offset     = (offset + sizes[i] - 1) & ~(sizes[i] - 1);
		pos_offset = offset;
		offset    += sizes[i] * counts[i];
		align      = MAX(align, sizes[i]);
	}
	stride = (offset + align - 1) & ~(align - 1);
	if (stride * count > size)
		return false;

	bounds->x1 = bounds->y1 = INT_MAX;
	bounds->x2 = bounds->y2 = INT_MIN;
	for (i = 0; i < count; i++)
	{
		const u8 *p = data + i * stride + pos_offset;
		int x, y;

		if (sizes[4] == 4)
		{
			float pos[2];

			memcpy(pos, p, sizeof(pos));
			if (!(pos[0] >= -4096.0f && pos[0] <= 4096.0f && pos[1] >= -4096.0f && pos[1] <= 4096.0f))
				return false;
			x = (int)pos[0];
			y = (int)pos[1];
		}
		else if (sizes[4] == 2)
		{
			x = (s16)(p[0] | (p[1] << 8));
			y = (s16)(p[2] | (p[3] << 8));
		}
		else
		{
			x = (s8)p[0];
			y = (s8)p[1];
		}
		/* That can be a pixel short at either end. The bounds only need to be generous. */
		bounds->x1 = MIN(bounds->x1, x - 1);
		bounds->y1 = MIN(bounds->y1, y - 1);
		bounds->x2 = MAX(bounds->x2, x + 1);
		bounds->y2 = MAX(bounds->y2, y + 1);
	}
	return true;
}

static void add_drawn(u32 start, u32 stride, u32 bpp, int x1, int y1, int x2, int y2)
{
	drawn_target_t *targets = (drawn_target_t *)drawn_targets.data;
	drawn_rect_t *rects     = (drawn_rect_t *)drawn_rects.data;
	drawn_rect_t *rect;
	int target, i;

	for (target = 0; target < drawn_targets.count && targets[target].start != start; target++)
		;
	if (target == drawn_targets.count)
	{
		if (!array_add(&drawn_targets, sizeof(*targets)))
			return;
		targets               = (drawn_target_t *)drawn_targets.data;
		targets[target].start = start;
	}
	targets[target].stride = stride;
	targets[target].bpp    = bpp;

	for (i = 0; i < drawn_rects.count; i++)
	{
		const drawn_rect_t *has = &rects[i];

		if (has->target == target && x1 >= has->x1 && x1 <= has->x2 && y1 >= has->y1 && y1 <= has->y2
			&& x2 >= has->x1 && x2 <= has->x2 && y2 >= has->y1 && y2 <= has->y2)
			return;
	}
	if (!(rect = (drawn_rect_t *)array_add(&drawn_rects, sizeof(*rect))))
		return;
	rect->target = target;
	rect->x1     = x1;
	rect->y1     = y1;
	rect->x2     = x2;
	rect->y2     = y2;
}

static void mark_drawn(const replay_t *r, u32 prim)
{
	const u32 start = ((r->fb_ptr & 0xFFFFF0) | ((r->fb_width & 0xFF0000) << 8)) & 0x001FFFFF;
	const u32 bpp   = r->fb_format == GE_FORMAT_8888 ? 4 : 2;
	const int zbw   = r->zb_width & 0x07FC;
	int x1          = 0;
	int y1          = 0;
	int x2          = MIN(r->region2 & 0x3FF, r->scissor2 & 0x3FF);
	int y2          = MIN((r->region2 >> 10) & 0x3FF, (r->scissor2 >> 10) & 0x3FF);
	drawn_rect_t bounds;

	/* A 2D draw can say where it is exactly: a sprite into a small buffer whose nominal area overlaps textures,
	 * Burnout. */
	if (prim != 0 && r->verts_size != 0
		&& through_mode_bounds(r->vert_type, r->data + r->verts_pos, r->verts_size, prim & 0xFFFF, &bounds))
	{
		x1 = MAX(x1, bounds.x1);
		y1 = MAX(y1, bounds.y1);
		x2 = MIN(x2, bounds.x2);
		y2 = MIN(y2, bounds.y2);
		if (x1 > x2 || y1 > y2)
			return;
	}

	add_drawn(start, (r->fb_width & 0x07FC) * bpp, bpp, x1, y1, x2, y2);
	/* The PSP stores depth swizzled, so what lands in a drawn area is spread over whole rows in bands (SOCOM's frame
	 * texture copy ran into its depth buffer's columns 480-511). */
	if (zbw != 0 && ((r->clear_mode & 1) ? (r->clear_mode & 0x400) != 0 : (r->z_test && !r->z_write_disable)))
		add_drawn(r->zb_ptr & 0x001FFFF0, zbw * 2, 2, 0, y1 & ~7, zbw - 1, y2 | 7);
}

static int compare_spans(const void *a, const void *b)
{
	const s32 x = ((const span_t *)a)->begin;
	const s32 y = ((const span_t *)b)->begin;

	return (x > y) - (x < y);
}

/* The software renderer has the real contents of what this drew, while the dump's copy can be stale (a hardware
 * backend that didn't read it back, GTA LCS). So a copy leaves out the areas that the draws could reach: a texture
 * inside one (Princess Maker 5 textures from the right half of its 1024 wide framebuffer), or one whose recorded size
 * runs over a buffer drawn next to it (Rainbow Six copies its 512x512 frame texture before each strip it draws into the
 * display buffer inside that range). A texture beside the drawn area still comes through (Burnout keeps one in columns
 * 480-511). */
static void copy_around_drawn(u32 addr, const u8 *data, u32 size)
{
	const s32 start               = addr & 0x001FFFFF;
	const drawn_target_t *targets = (const drawn_target_t *)drawn_targets.data;
	const drawn_rect_t *rects     = (const drawn_rect_t *)drawn_rects.data;
	const span_t *spans;
	s32 pos                       = start;
	s32 end;
	int i, y;

	/* A texture recorded at its full size can run past the end of VRAM, into the depth swizzle mirror (Princess Maker
	 * 5's 1024x1024 one at 0x04000400). That isn't the game's data. */
	if (IsVRAMAddress(addr))
		size = MIN(size, 0x00200000 - (u32)start);
	end               = start + (s32)size;

	drawn_spans.count = 0;
	for (i = 0; g_Config.bSoftwareRendering && i < drawn_rects.count; i++)
	{
		const drawn_rect_t *rect = &rects[i];
		const s32 stride         = (s32)targets[rect->target].stride;
		const s32 bpp            = (s32)targets[rect->target].bpp;

		for (y = MAX(rect->y1, 0); stride != 0 && y <= rect->y2; y++)
		{
			const s32 row   = (s32)targets[rect->target].start + y * stride;
			const s32 begin = row + MAX(rect->x1, 0) * bpp;
			const s32 stop  = row + (rect->x2 + 1) * bpp;
			span_t *span;

			if (stop > start && begin < end && (span = (span_t *)array_add(&drawn_spans, sizeof(*span))))
			{
				span->begin = MAX(begin, start);
				span->end   = MIN(stop, end);
			}
		}
	}
	if (drawn_spans.count > 1)
		qsort(drawn_spans.data, drawn_spans.count, sizeof(*spans), compare_spans);

	spans = (const span_t *)drawn_spans.data;
	for (i = 0; i < drawn_spans.count; i++)
	{
		if (spans[i].begin > pos)
			MemcpyToGuestUnchecked(addr + (u32)(pos - start), data + (pos - start), (u32)(spans[i].begin - pos));
		pos = MAX(pos, spans[i].end);
	}
	if (end > pos)
		MemcpyToGuestUnchecked(addr + (u32)(pos - start), data + (pos - start), (u32)(end - pos));
}

/* The commands. Each returns false if it is to be run again, once the GPU has done what it has. */

static bool run_init(replay_t *r, const u8 *data)
{
	if (r->step == 0)
	{
		r->step = 1;
		gpu_restore_context((const u32 *)data);
		return false;
	}

	r->fb_ptr          = gstate.fbptr & 0x00FFFFFF;
	r->fb_width        = gstate.fbwidth & 0x00FFFFFF;
	r->fb_format       = gstate.framebufpixformat & 3;
	r->region2         = gstate.region2 & 0x000FFFFF;
	r->scissor2        = gstate.scissor2 & 0x000FFFFF;
	r->vert_type       = gstate.vertType & 0x00FFFFFF;
	r->zb_ptr          = gstate.zbptr & 0x00FFFFFF;
	r->zb_width        = gstate.zbwidth & 0x00FFFFFF;
	r->z_test          = (gstate.zTestEnable & 1) != 0;
	r->z_write_disable = (gstate.zmsk & 1) != 0;
	r->clear_mode      = gstate.clearmode & 0xFFFF;
	memset(r->last_bufw, 0, sizeof(r->last_bufw));
	memset(r->last_tex, 0, sizeof(r->last_tex));
	r->last_base       = 0xFFFFFFFF;
	return true;
}

/* Begins the list. False if there is no memory for it. */
static bool begin_list(replay_t *r)
{
	bool run;

	if (!(r->list_buf = map_alloc(LIST_BUF_SIZE, true, "List buf")))
	{
		ERROR_LOG(LOG_GeDebugger, "Unable to allocate for display list");
		return false;
	}
	WriteUnchecked_U32(GE_CMD_NOP << 24, r->list_buf);
	r->list_pos = r->list_buf + 4;
	r->list_id  = gpu_replay_enqueue(r->list_buf, r->list_pos, &run);
	if (run)
		hleSplitSyscallOverGe();
	hleEatCycles(490);
	hleCoreTimingForceCheck();
	return true;
}

/* What the registers that were put in the list say about where things are drawn. Changes those that have been seen to
 * already. */
static void follow_registers(replay_t *r, u32 *ops, u32 count)
{
	u32 tex_high[8];
	u32 i;

	for (i = 0; i < 8; i++)
		tex_high[i] = ((r->last_tex[i] & 0xFF000000) >> 8) | ((GE_CMD_TEXBUFWIDTH0 + i) << 24);

	for (i = 0; i < count; i++)
	{
		const u32 cmd   = ops[i] >> 24;
		const u32 value = ops[i] & 0x00FFFFFF;

		switch (cmd)
		{
			case GE_CMD_FRAMEBUFPTR:
				r->fb_ptr          = value;
				break;
			case GE_CMD_FRAMEBUFWIDTH:
				r->fb_width        = value;
				break;
			case GE_CMD_FRAMEBUFPIXFORMAT:
				r->fb_format       = value & 3;
				break;
			case GE_CMD_REGION2:
				r->region2         = value & 0x000FFFFF;
				break;
			case GE_CMD_SCISSOR2:
				r->scissor2        = value & 0x000FFFFF;
				break;
			case GE_CMD_VERTEXTYPE:
				r->vert_type       = value;
				break;
			case GE_CMD_ZBUFPTR:
				r->zb_ptr          = value;
				break;
			case GE_CMD_ZBUFWIDTH:
				r->zb_width        = value;
				break;
			case GE_CMD_ZTESTENABLE:
				r->z_test          = (value & 1) != 0;
				break;
			case GE_CMD_ZWRITEDISABLE:
				r->z_write_disable = (value & 1) != 0;
				break;
			case GE_CMD_CLEARMODE:
				r->clear_mode      = value & 0xFFFF;
				break;
			case GE_CMD_PRIM:
				mark_drawn(r, value);
				break;
			case GE_CMD_BEZIER:
			case GE_CMD_SPLINE:
				mark_drawn(r, 0);
				break;
			case GE_CMD_SIGNAL:
			case GE_CMD_BASE:
				r->last_base       = 0xFFFFFFFF;
				break;
			default:
				if (cmd >= GE_CMD_TEXBUFWIDTH0 && cmd <= GE_CMD_TEXBUFWIDTH7)
				{
					/* Without the part of the address, and not at all if it's the same, so that it doesn't flush: that's
					 * for draws to be combined as they really are. */
					const int level     = cmd - GE_CMD_TEXBUFWIDTH0;
					const u16 bufw      = value & 0xFFFF;

					ops[i]              = bufw == r->last_bufw[level] ? (u32)GE_CMD_NOP << 24 : tex_high[level] | bufw;
					r->last_bufw[level] = bufw;
				}
				else if (cmd >= GE_CMD_TEXADDR0 && cmd <= GE_CMD_TEXADDR7)
					/* last_tex relies on these not being there. */
					ops[i] = (u32)GE_CMD_NOP << 24;
				break;
		}
	}
}

static bool run_registers(replay_t *r, const u8 *data, u32 size)
{
	const u32 queued = (u32)list_queue.count * sizeof(u32);

	if (r->list_buf == 0)
		return !begin_list(r);

	/* Space for a jump, too */
	if (r->step == 0 && r->list_pos + queued + size + 8 >= r->list_buf + LIST_BUF_SIZE)
	{
		WriteUnchecked_U32((GE_CMD_BASE << 24) | ((r->list_buf >> 8) & 0x00FF0000), r->list_pos);
		WriteUnchecked_U32((GE_CMD_JUMP << 24) | (r->list_buf & 0x00FFFFFF), r->list_pos + 4);

		r->list_pos = r->list_buf;
		/* The queued vertex, index and texture addresses were made for the previous base, which the jump just
		 * replaced (Tiger Woods ULUS10420 then read draw 21026's indices from 16 MB away). */
		if (r->last_base != 0xFFFFFFFF && r->last_base != (r->list_buf & 0xFF000000))
		{
			WriteUnchecked_U32((GE_CMD_BASE << 24) | ((r->last_base >> 8) & 0x00FF0000), r->list_pos);
			r->list_pos += 4;
		}
		else
			r->last_base = r->list_buf & 0xFF000000;

		/* TODO: Is this really needed? It seems fine without it. */
		sync_stall(r, 0);
		return false;
	}

	if (queued != 0)
		MemcpyToGuestUnchecked(r->list_pos, list_queue.data, queued);
	r->list_pos     += queued;
	list_queue.count = 0;
	MemcpyToGuestUnchecked(r->list_pos, data, size);
	follow_registers(r, (u32 *)GetPointerWriteUnchecked(r->list_pos), size / 4);
	r->list_pos     += size;
	return true;
}

/* Vertices or indices */
static bool run_address(replay_t *r, u32 cmd, u32 pos, u32 size)
{
	u32 address;

	if (!map_data(r, pos, size, &address))
		return false;
	if (address == 0)
	{
		ERROR_LOG(LOG_GeDebugger, "Unable to allocate for %s", cmd == GE_CMD_VADDR ? "vertices" : "indices");
		return true;
	}

	if (r->last_base != (address & 0xFF000000))
	{
		queue_command(GE_CMD_BASE, (address >> 8) & 0x00FF0000);
		r->last_base = address & 0xFF000000;
	}
	queue_command(cmd, address & 0x00FFFFFF);
	return true;
}

static bool run_clut(replay_t *r, u32 pos, u32 size)
{
	u32 address;

	/* There always is one when we have the real address. */
	if (r->clut_addr != 0)
	{
		const bool is_target = (r->clut_flags & 1) != 0;

		/* We could always skip it otherwise, but this is safe for textures at an offset. It isn't uploaded here on
		 * purpose. */
		if (IsValidRange(r->clut_addr, size) && (!is_target || !g_Config.bSoftwareRendering))
			MemcpyToGuestUnchecked(r->clut_addr, r->data + pos, size);
		r->clut_addr = 0;
		return true;
	}

	if (!map_data(r, pos, size, &address))
		return false;
	if (address == 0)
	{
		ERROR_LOG(LOG_GeDebugger, "Unable to allocate for clut");
		return true;
	}
	queue_command(GE_CMD_CLUTADDRUPPER, (address >> 8) & 0x00FF0000);
	queue_command(GE_CMD_CLUTADDR, address & 0x00FFFFFF);
	return true;
}

static bool run_transfer_src(replay_t *r, u32 pos, u32 size)
{
	u32 address;

	if (!map_data(r, pos, size, &address))
		return false;
	if (address == 0)
	{
		ERROR_LOG(LOG_GeDebugger, "Unable to allocate for transfer");
		return true;
	}

	/* For gstate.transfersrcw to be what it is then */
	if (sync_stall(r, 1))
		return false;
	queue_command(gstate.transfersrcw >> 24, (gstate.transfersrcw & 0x0000FFFF) | ((address >> 8) & 0x00FF0000));
	queue_command(GE_CMD_TRANSFERSRC, address & 0x00FFFFFF);
	return true;
}

static bool run_memset(replay_t *r, const u8 *data)
{
	u32 fields[3];  /* address, value, size */

	memcpy(fields, data, sizeof(fields));
	if (!IsVRAMAddress(fields[0]))
		return true;
	if (sync_stall(r, 0))
		return false;
	/* The draws that the software renderer still has come first. It leaves the rest to the caller, as for
	 * sceKernelMemset. */
	gpu_flush();
	if (!gpu_memory_set(fields[0], (u8)fields[1], fields[2]))
		MemsetGuest(fields[0], (u8)fields[1], fields[2]);
	return true;
}

static bool run_memcpy(replay_t *r, const u8 *data, u32 size)
{
	if (!IsVRAMAddress(r->memcpy_dest))
		return true;
	if (sync_stall(r, 0))
		return false;
	gpu_flush();
	MemcpyToGuestUnchecked(r->memcpy_dest, data, size);
	gpu_write_color(r->memcpy_dest, size);
	return true;
}

static void set_texture(replay_t *r, int level, u32 address, u32 bufw)
{
	queue_command(GE_CMD_TEXBUFWIDTH0 + level, ((address >> 8) & 0x00FF0000) | bufw);
	queue_command(GE_CMD_TEXADDR0 + level, address & 0x00FFFFFF);
	r->last_tex[level]  = address;
	r->last_bufw[level] = (u16)bufw;
}

static bool run_texture(replay_t *r, int level, u32 pos, u32 size)
{
	u32 address;

	if (!map_data(r, pos, size, &address))
		return false;
	if (address == 0)
		ERROR_LOG(LOG_GeDebugger, "Unable to allocate for texture");
	else if (r->last_tex[level] != address)
		set_texture(r, level, address, r->last_bufw[level]);
	return true;
}

/* A texture that is, or may be, a framebuffer */
static bool run_framebuf(replay_t *r, int level, const u8 *data, u32 size)
{
	u32 fields[4];  /* address, bufw, flags, nothing */
	u32 address, vram_size;
	bool is_target, unchanged;

	memcpy(fields, data, sizeof(fields));
	address   = fields[0];
	vram_size = size - sizeof(fields);
	is_target = (fields[2] & 1) != 0;
	unchanged = r->version >= 6 && (fields[2] & 2) != 0;
	if (r->last_tex[level] != address || r->last_bufw[level] != fields[1])
		set_texture(r, level, address, fields[1]);

	/* And the data goes into VRAM, in case it wasn't really drawn.
	 * TODO: Could use drawnVRAM flag, but it can be wrong. */
	if (size < sizeof(fields) || !IsValidRange(address, vram_size) || unchanged || (is_target && g_Config.bSoftwareRendering))
		return true;
	if (sync_stall(r, 0))
		return false;
	gpu_flush();
	/* (it isn't uploaded here on purpose) */
	copy_around_drawn(address, data + sizeof(fields), vram_size);
	return true;
}

static bool run_display(replay_t *r, const u8 *data)
{
	u32 fields[3];  /* address, stride, format */

	if (sync_stall(r, 0))
		return false;
	memcpy(fields, data, sizeof(fields));
	__DisplaySetFramebuf(fields[0], (int)fields[1], (int)fields[2], 1);
	if (r->index == r->count - 1)
		__DisplaySetFramebuf(fields[0], (int)fields[1], (int)fields[2], 0);
	return true;
}

static bool run_edram_translation(replay_t *r, const u8 *data)
{
	u32 value;

	if (sync_stall(r, 0))
		return false;
	memcpy(&value, data, sizeof(value));
	gpu_set_address_translation(value);
	return true;
}

/* The end of the list, and of drawing it */
static bool finish_list(replay_t *r)
{
	if (r->list_pos == 0)
		return true;

	if (r->step == 0)
	{
		/* There's always space for the end, the same as for a jump. */
		WriteUnchecked_U32(GE_CMD_FINISH << 24, r->list_pos);
		WriteUnchecked_U32((u32)GE_CMD_END << 24, r->list_pos + 4);
		r->list_pos += 8;
		sync_stall(r, 0);
		return false;
	}
	if (r->step == 1)
	{
		r->step = 2;
		hleEatCycles(220);
		gpu_list_sync(r->list_id, 0);
		return false;
	}
	return true;
}

/* Of the frame, not of the file */
static void begin_frame(replay_t *r)
{
	memset(&r->running, 0, sizeof(*r) - offsetof(replay_t, running));
	r->running          = true;
	list_queue.count    = 0;
	drawn_targets.count = 0;
	drawn_rects.count   = 0;
	/* The default */
	gpu_set_address_translation(0x400);
}

static void end_frame(replay_t *r)
{
	int i;

	r->running = false;
	if (r->list_buf)
		block_free(&userMemory, r->list_buf);
	r->list_buf = 0;
	for (i = 0; i < SLAB_COUNT; i++)
		map_free(&r->slabs[i]);
	for (i = 0; i < EXTRA_COUNT; i++)
		map_free(&r->extra[i]);
}

/* Unless the file is damaged, size bytes with padding zeros after them */
static u8 *read_compressed(u32 fp, size_t size, size_t padding, u32 version)
{
	u32 compressed_size = 0;
	size_t real_size    = 0;
	u8 *compressed;
	u8 *out;

	if (size > (size_t)-1 - padding || pspfs_read(fp, &compressed_size, sizeof(compressed_size), NULL) != sizeof(compressed_size))
		return NULL;
	compressed = (u8 *)malloc(compressed_size);
	out        = (u8 *)malloc(size + padding);
	if (compressed && out && pspfs_read(fp, compressed, compressed_size, NULL) == compressed_size)
	{
		if (version < 5)
			real_size = snappy_decode(out, size, compressed, compressed_size);
		else if (rzstd_decode(out, size, compressed, compressed_size, &real_size) != RZSTD_PROCESS_END)
			real_size = 0;
	}
	free(compressed);
	if (out && real_size == size)
	{
		memset(out + size, 0, padding);
		return out;
	}
	free(out);
	return NULL;
}

static void read_command(const replay_t *r, u32 index, u32 *size, u32 *pos)
{
	const u8 *command = r->commands + (size_t)index * COMMAND_SIZE;

	memcpy(size, command + 1, sizeof(*size));
	memcpy(pos, command + 5, sizeof(*pos));
}

/* None may have more than there is. */
static bool check_commands(const replay_t *r)
{
	u32 i, size, pos;

	for (i = 0; i < r->count; i++)
	{
		read_command(r, i, &size, &pos);
		if (pos > r->data_size || size > r->data_size - pos)
			return false;
	}
	return true;
}

static bool load(replay_t *r, const char *path)
{
	const int fp = pspfs_open(path, FILEACCESS_READ);
	dump_header_t header;
	u32 sizes[2] = { 0, 0 };  /* commands, data */
	const char *end;
	size_t id_len;

	NOTICE_LOG(LOG_GeDebugger, "LoadReplay %s", path);
	memset(&header, 0, sizeof(header));
	if (fp >= 0)
		pspfs_read(fp, &header, sizeof(header), NULL);
	if (memcmp(header.magic, DUMP_MAGIC, sizeof(header.magic)) != 0 || header.version > DUMP_VERSION || header.version < DUMP_MIN_VERSION)
	{
		ERROR_LOG(LOG_GeDebugger, "Invalid GE dump or unsupported version");
		if (fp >= 0)
			pspfs_close(fp);
		return false;
	}
	if (header.version <= 3)
	{
		pspfs_seek(fp, 12, FILEMOVE_BEGIN);
		memset(header.game_id, 0, sizeof(header.game_id));
	}

	/* The ID picks the texture pack directory, among other things. */
	end    = (const char *)memchr(header.game_id, '\0', sizeof(header.game_id));
	id_len = end ? (size_t)(end - header.game_id) : sizeof(header.game_id);
	if (path_is_safe_name(header.game_id, id_len))
		sfo_set_text(&game_sfo, "DISC_ID", header.game_id, id_len, (int)sizeof(header.game_id));

	gpu_replay_unload();
	pspfs_read(fp, sizes, sizeof(sizes), NULL);
	r->count     = sizes[0];
	r->data_size = sizes[1];
	if (sizes[0] <= INT_MAX / COMMAND_SIZE)
		r->commands = read_compressed(fp, (size_t)r->count * COMMAND_SIZE, 0, header.version);
	if (r->commands)
		r->data     = read_compressed(fp, r->data_size, DATA_PADDING, header.version);
	pspfs_close(fp);

	if (!r->data || !check_commands(r) || strlcpy(r->path, path, sizeof(r->path)) >= sizeof(r->path))
	{
		ERROR_LOG(LOG_GeDebugger, "Truncated GE dump detected - can't replay");
		gpu_replay_unload();
		return false;
	}
	r->version = header.version;
	return true;
}

void gpu_replay_unload(void)
{
	/* It may be in the middle of a frame. */
	if (replay.running)
		end_frame(&replay);
	free(replay.commands);
	free(replay.data);
	memset(&replay, 0, sizeof(replay));
	array_free(&list_queue);
	array_free(&drawn_targets);
	array_free(&drawn_rects);
	array_free(&drawn_spans);
}

void gpu_replay_write_code(u32 address)
{
	u32 code[14];
	u32 i;

	/* Save the filename. */
	code[0]  = MIPS_MAKE_ORI(MIPS_REG_S0, MIPS_REG_A0, 0);
	code[1]  = MIPS_MAKE_ORI(MIPS_REG_S1, MIPS_REG_A1, 0);
	/* Call the actual render. Jump here to start over. */
	code[2]  = hle_syscall_op_by_name("FakeSysCalls", "__KernelGPUReplay");
	code[3]  = MIPS_MAKE_NOP();
	/* Again right away if that says so */
	code[4]  = MIPS_MAKE_BNEZ(address + 4 * 4, address + 8, MIPS_REG_V0);
	code[5]  = MIPS_MAKE_NOP();
	/* When done, make sure we don't get out of sync (is this needed?) */
	code[6]  = MIPS_MAKE_LUI(MIPS_REG_A0, 0);
	code[7]  = hle_syscall_op_by_name("sceGe_user", "sceGeDrawSync");
	code[8]  = MIPS_MAKE_NOP();
	/* Wait for the next vblank to render again, then (through the delay slot) jump right back up. */
	code[9]  = hle_syscall_op_by_name("sceDisplay", "sceDisplayWaitVblankStart");
	code[10] = MIPS_MAKE_NOP();
	code[11] = MIPS_MAKE_J(address + 8);
	code[12] = MIPS_MAKE_NOP();
	/* This never gets reached, just here to be "safe". */
	code[13] = MIPS_MAKE_BREAK(0);
	for (i = 0; i < ARRAY_SIZE(code); i++)
		WriteUnchecked_U32(code[i], address + i * 4);
}

/* False if it is to be run again */
static bool run_command(replay_t *r)
{
	const u8 type = r->commands[(size_t)r->index * COMMAND_SIZE];
	const u8 *data;
	u32 size, pos;

	read_command(r, r->index, &size, &pos);
	data = r->data + pos;
	switch (type)
	{
		case DUMP_INIT:
			return run_init(r, data);
		case DUMP_REGISTERS:
			return run_registers(r, data, size);
		case DUMP_VERTICES:
			r->verts_pos  = pos;
			r->verts_size = size;
			return run_address(r, GE_CMD_VADDR, pos, size);
		case DUMP_INDICES:
			return run_address(r, GE_CMD_IADDR, pos, size);
		case DUMP_CLUT:
			return run_clut(r, pos, size);
		case DUMP_CLUTADDR:
			memcpy(&r->clut_addr, data, sizeof(r->clut_addr));
			memcpy(&r->clut_flags, data + 4, sizeof(r->clut_flags));
			return true;
		case DUMP_TRANSFERSRC:
			return run_transfer_src(r, pos, size);
		case DUMP_MEMSET:
			return run_memset(r, data);
		case DUMP_MEMCPYDEST:
			memcpy(&r->memcpy_dest, data, sizeof(r->memcpy_dest));
			return true;
		case DUMP_MEMCPYDATA:
			return run_memcpy(r, data, size);
		case DUMP_DISPLAY:
			return run_display(r, data);
		case DUMP_EDRAMTRANS:
			return run_edram_translation(r, data);
		default:
			if (type >= DUMP_FRAMEBUF0 && type < DUMP_FRAMEBUF0 + 8)
				return run_framebuf(r, type - DUMP_FRAMEBUF0, data, size);
			if (type >= DUMP_TEXTURE0 && type < DUMP_TEXTURE0 + 8)
				return run_texture(r, type - DUMP_TEXTURE0, pos, size);
			/* The frame ends here. */
			ERROR_LOG(LOG_GeDebugger, "Unsupported GE dump command: %d", type);
			r->index    = r->count - 1;
			r->list_pos = 0;
			return true;
	}
}

int gpu_replay_run(const char *path)
{
	replay_t *r = &replay;

	if ((!r->version || strcmp(r->path, path) != 0) && !load(r, path))
		return GPU_REPLAY_ERROR;

	if (!r->running)
		begin_frame(r);
	else if (r->stalled)
		stall_done(r);

	while (r->index < r->count)
	{
		if (!run_command(r))
			return GPU_REPLAY_BREAK;
		r->index++;
		r->step = 0;
	}
	if (!finish_list(r))
		return GPU_REPLAY_BREAK;
	end_frame(r);
	return GPU_REPLAY_DONE;
}
