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


/* What all renderers have in common: display lists, the state they set, and what the rest of the core asks of the GPU
 * (GPUC.h). There is one GPU at a time, gpu. */

#pragma once

#include <array/rbuf.h>
#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Common/GPU/thin3d.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/TransformedVertex.h"
#include "GPU/DisplayList.h"
#include "GPU/GPU.h"
#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"

#ifdef __cplusplus
extern "C" {
#endif

struct texture_cache;

enum {
	GPU_DISPLAY_LISTS = 64,
	/* No idea how big this buffer needs to be. */
	GPU_IMM_VERTICES = 32
};

typedef enum GPURunState {
	GPUSTATE_RUNNING = 0,
	GPUSTATE_DONE = 1,
	GPUSTATE_STALL = 2,
	GPUSTATE_INTERRUPT = 3,
	GPUSTATE_ERROR = 4
} GPURunState;

typedef enum DrawType {
	DRAW_UNKNOWN,
	DRAW_PRIM,
	DRAW_SPLINE,
	DRAW_BEZIER
} DrawType;

/* What a command does, besides what it makes dirty. Those that go by the pc or change it say so. */
enum {
	FLAG_FLUSHBEFOREONCHANGE = 2,
	FLAG_EXECUTE = 4,
	FLAG_EXECUTEONCHANGE = 8,
	FLAG_READS_PC = 16,
	FLAG_WRITES_PC = 32
};

struct gpu_common;
typedef void (*gpu_command_func_t)(struct gpu_common *g, u32 op, u32 diff);

typedef struct gpu_command_entry {
	u8 cmd;
	u8 flags;       /* FLAG_* */
	u64 dirty;
	gpu_command_func_t func;
} gpu_command_entry_t;

/* The same by number, which the display lists are run with */
typedef struct gpu_command {
	u64 flags;      /* and what gets dirty, from bit 8 */
	gpu_command_func_t func;
} gpu_command_t;

/* What a renderer does. Those that may be NULL say so. */
typedef struct gpu_ops {
	void (*destroy)(struct gpu_common *g);
	/* May be NULL: on the thread that goes on to draw */
	void (*finish_init)(struct gpu_common *g);
	void (*device_lost)(struct gpu_common *g);
	void (*device_restore)(struct gpu_common *g, DrawContext *draw);
	/* GPU_USE_*. NULL if there are none */
	u32 (*features)(struct gpu_common *g);

	void (*begin_frame)(struct gpu_common *g);
	void (*end_frame)(struct gpu_common *g);
	/* May be NULL: the frame stays open for another run, and what is bound is bound again. */
	void (*continue_frame)(struct gpu_common *g);

	/* A command whose value is in gstate already, and those of a list up to where it stalls */
	void (*execute)(struct gpu_common *g, u32 op, u32 diff);
	void (*run)(struct gpu_common *g, DisplayList *list);
	/* A list stops. What it drew has to be as good as drawn. */
	void (*finish_deferred)(struct gpu_common *g);
	/* The game waits for lists, or asks about them. */
	void (*sync)(struct gpu_common *g);
	/* May be NULL: what is drawn in the background goes to memory. */
	void (*flush_pending)(struct gpu_common *g);
	/* May be NULL: all of the state is about to be given again. */
	void (*reapply)(struct gpu_common *g);
	/* May be NULL: all matrices are other ones. */
	void (*matrices_changed)(struct gpu_common *g);
	/* May be NULL: instead of it being seen to at the next frame */
	void (*render_resized)(struct gpu_common *g);

	void (*set_display)(struct gpu_common *g, u32 address, u32 stride, GEBufferFormat format);
	void (*prepare_display)(struct gpu_common *g);
	void (*show_display)(struct gpu_common *g);
	bool (*presented)(const struct gpu_common *g);
	/* Whether anything was drawn to what is shown; really: and not in a frame that is skipped */
	bool (*framebuffer_dirty)(struct gpu_common *g, bool really);

	/* May be NULL */
	void (*invalidate)(struct gpu_common *g, u32 address, int size, GPUInvalidationType type);
	/* True if the GPU did all of it. flags are GPU_COPY_*. */
	bool (*memory_copy)(struct gpu_common *g, u32 dest, u32 src, int size, int flags);
	bool (*memory_set)(struct gpu_common *g, u32 dest, u8 value, int size);
	void (*read_back)(struct gpu_common *g, u32 address, int size);
	void (*write_color)(struct gpu_common *g, u32 address, int size);
} gpu_ops_t;

/* Memory that a video decoder wrote a frame to recently, or a copy of one is in */
typedef struct VideoInfo {
	u32 addr;
	u32 size;
	int flips;      /* when that was */
} VideoInfo;

/* A framebuffer whose picture is with the host's GPU, which a state can only name */
typedef struct DrawnFramebuffer {
	u32 addr;
	u32 stride;
	s32 format;
	s32 displayed;
	s32 age;        /* pictures shown since a load lost it, 0 while it is there */
} DrawnFramebuffer;

typedef struct gpu_common {
	const gpu_ops_t *ops;
	DrawContext *draw;      /* NULL while the device is lost */
	draw_engine_t *drawEngine;
	/* Only if there is hardware */
	framebuffer_manager_t *framebuffers;
	struct texture_cache *textureCache;

	/* Any change of a parameter flushes, except in the software renderer. */
	bool flushOnParams;
	/* matrixVisible is kept up to date. */
	bool matricesVisible;

	/* The lists, and the numbers of those that are to run, of array/rbuf.h */
	DisplayList dls[GPU_DISPLAY_LISTS];
	int *dlQueue;
	int nextListID;
	DisplayList *currentList;

	bool interruptRunning;
	bool interruptsEnabled;
	bool isbreak;           /* sceGeBreak()'s interrupt is still to come. */
	bool displayResized;
	bool renderResized;
	bool configChanged;

	GPURunState gpuState;
	u64 drawCompleteTicks;
	u64 busyTicks;
	u64 startingTicks;
	int downcount;          /* commands left to the stall */
	u32 cycleLastPC;
	int cyclesExecuted;

	VideoInfo *videos;      /* of array/rbuf.h */
	DrawnFramebuffer *drawn;/* The same, for a state. It is kept as states can be saved every frame. */

	DrawType lastDraw;
	GEPrimitiveType lastPrim;
	int vertexCost;

	/* Vertices that a list has transformed itself */
	TransformedVertex immBuffer[GPU_IMM_VERTICES];
	int immCount;
	GEPrimitiveType immPrim;
	u32 immFlags;
	bool immFirstSent;

	u32 edramTranslation;

	/* When matrix data overflows, the values that the CPU sees wrap, and bleed between matrices. But this doesn't
	 * change what is drawn with. They do affect the GPU when a list's context is restored. */
	union {
		struct {
			u32 bone[12 * 8];
			u32 world[12];
			u32 view[12];
			u32 proj[16];
			u32 tgen[12];
		} m;
		u32 all[12 * 8 + 12 + 12 + 16 + 12];
	} matrixVisible;

	/* Of the hardware renderers */
	framebuffer_manager_t framebufferManager;
	int msaaLevel;
	bool curFramebufferDirty;
} gpu_common_t;

extern gpu_common_t *gpu;

/* From anything */
void gpu_common_init(gpu_common_t *g, const gpu_ops_t *ops, DrawContext *draw);
void gpu_common_free(gpu_common_t *g);
void gpu_commands_init(gpu_command_t *commands, const gpu_command_entry_t *table, size_t count);

/* The renderers. NULL if the device isn't good for it. Those that aren't built in aren't there. */
gpu_common_t *gpu_soft_create(DrawContext *draw);
gpu_common_t *gpu_gles_create(DrawContext *draw);
gpu_common_t *gpu_vulkan_create(DrawContext *draw);
gpu_common_t *gpu_d3d9_create(DrawContext *draw);
gpu_common_t *gpu_d3d11_create(DrawContext *draw);
gpu_common_t *gpu_d3d12_create(DrawContext *draw);

/* For the renderers' commands */
int gpu_vertex_cost(void);
/* Fill time for a through-mode rectangle draw textured from a decoded video frame, or (when
 * enabled) a clear. Zero for anything else. We don't model fill rate in general, but a movie
 * player can be paced by it. */
int gpu_fill_cycles(const gpu_common_t *g, GEPrimitiveType prim, const void *verts, const void *inds, int count, const VertexDecoder *dec, u32 vertType);
void gpu_set_draw_type(gpu_common_t *g, DrawType type, GEPrimitiveType prim);
void gpu_flush_imm(gpu_common_t *g);
void gpu_load_bone_matrix(gpu_common_t *g, u32 target);
void gpu_block_transfer(gpu_common_t *g, u32 skipDrawReason);
/* The products of matrices that are dirty */
void gpu_update_matrix_products(void);

void gpu_exec_offset_addr(gpu_common_t *g, u32 op, u32 diff);
void gpu_exec_vaddr(gpu_common_t *g, u32 op, u32 diff);
void gpu_exec_iaddr(gpu_common_t *g, u32 op, u32 diff);
void gpu_exec_origin(gpu_common_t *g, u32 op, u32 diff);
void gpu_exec_jump(gpu_common_t *g, u32 op, u32 diff);
void gpu_exec_bjump(gpu_common_t *g, u32 op, u32 diff);
void gpu_exec_call(gpu_common_t *g, u32 op, u32 diff);
void gpu_exec_ret(gpu_common_t *g, u32 op, u32 diff);
void gpu_exec_end(gpu_common_t *g, u32 op, u32 diff);
void gpu_exec_bounding_box(gpu_common_t *g, u32 op, u32 diff);
void gpu_exec_morph_weight(gpu_common_t *g, u32 op, u32 diff);
void gpu_exec_imm_vertex(gpu_common_t *g, u32 op, u32 diff);
void gpu_exec_unknown(gpu_common_t *g, u32 op, u32 diff);

/* The newPC parameter is used for jumps, we don't count cycles between. */
static INLINE void gpu_update_pc(gpu_common_t *g, u32 currentPC, u32 newPC)
{
	/* Rough estimate, 2 CPU ticks (it's double the clock rate) per GPU instruction. */
	g->cyclesExecuted += 2 * ((currentPC - g->cycleLastPC) / 4);
	g->cycleLastPC = newPC;

	/* Exit the runloop and recalculate things.  This happens a lot in some games. */
	if (g->currentList)
		g->downcount = g->currentList->stall == 0 ? 0x0FFFFFFF : (g->currentList->stall - newPC) / 4;
	else
		g->downcount = 0;
}

#ifdef __cplusplus
}
#endif
