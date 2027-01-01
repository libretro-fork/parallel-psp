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

#include <retro_posix_source.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/LogC.h"
#include "Common/LogOnce.h"
#include "Common/Math/matrix.h"
#include "Common/Serialize/Serializer.h"
#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/sceGe.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelMemory.h"
#include "Core/HLE/scePower.h"
#include "Core/HW/VideoMemory.h"
#include "Core/MemMapC.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/GPUC.h"
#include "GPU/GPUCommon.h"
#include "GPU/GPUCommonHW.h"

/* Before there was the padding */
#define DISPLAY_LIST_V3_SIZE 452

gpu_common_t *gpu;

static void reset_matrices(gpu_common_t *g);
static void reapply_state(gpu_common_t *g);
static void complete_failed_list(gpu_common_t *g, DisplayList *list);
static void call_list(gpu_common_t *g, u32 target);
static u32 draw_sync(gpu_common_t *g, int mode);

static void reinitialize(gpu_common_t *g)
{
	int i;

	memset(g->dls, 0, sizeof(g->dls));
	for (i = 0; i < GPU_DISPLAY_LISTS; ++i)
	{
		g->dls[i].state = PSP_GE_DL_STATE_NONE;
		g->dls[i].waitUntilTicks = 0;
	}
	/* This is what sceKernelLoadExec gets, and whatever the old executable still had queued goes with
	 * it.  Left behind, those ids would now be lists with no state and a pc of 0, waiting their turn
	 * behind the first list of the new executable.  Crazy Taxi: Fare Wars starts its games this way, #19894. */
	RBUF_CLEAR(g->dlQueue);

	/* The GE driver starts over as well, and the first thing it does is run a list that sets every
	 * register to zero, and all the matrices.  So a program started this way finds the GE exactly as
	 * one booted directly does, not as the previous one left it. */
	gstate_reset();
	gstate_c.offsetAddr = 0;
	gstate_c.vertexAddr = 0;
	gstate_c.indexAddr = 0;
	reset_matrices(g);
	gstate_c_dirty(DIRTY_ALL);

	g->nextListID = 0;
	g->currentList = NULL;
	g->interruptRunning = false;
	g->isbreak = false;
	g->drawCompleteTicks = 0;
	g->busyTicks = 0;
	g->interruptsEnabled = true;
	RBUF_CLEAR(g->videos);

	if (g->textureCache)
		texture_cache_clear(g->textureCache, true);
	if (g->framebuffers)
		fbm_destroy_all(g->framebuffers);
}

/* This is important for save state compatibility, and GCC for x86-32 got it wrong before there was the padding at the end. */
typedef char display_list_size[sizeof(DisplayList) == 456 ? 1 : -1];

void gpu_common_init(gpu_common_t *g, const gpu_ops_t *ops, DrawContext *draw)
{
	memset(g, 0, sizeof(*g));
	g->ops = ops;
	g->draw = draw;
	g->flushOnParams = true;
	g->lastPrim = GE_PRIM_INVALID;
	g->immPrim = GE_PRIM_INVALID;
	g->edramTranslation = 0x400;
	RBUF_FIT(g->dlQueue, GPU_DISPLAY_LISTS + 1);
	reinitialize(g);
	gstate_reset();
	gstate_c_reset();
	memset(&gpuStats.perFrame, 0, sizeof(gpuStats.perFrame));
	reset_matrices(g);
}

void gpu_common_free(gpu_common_t *g)
{
	RBUF_FREE(g->dlQueue);
	RBUF_FREE(g->videos);
	RBUF_FREE(g->drawn);
}

void gpu_commands_init(gpu_command_t *commands, const gpu_command_entry_t *table, size_t count)
{
	bool seen[256];
	size_t i;

	memset(commands, 0, 256 * sizeof(*commands));
	memset(seen, 0, sizeof(seen));
	for (i = 0; i < count; i++)
	{
		const gpu_command_entry_t *entry = &table[i];

		if (seen[entry->cmd])
			ERROR_LOG(LOG_G3D, "Command table Dupe: %02x (%i)", entry->cmd, entry->cmd);
		seen[entry->cmd] = true;
		commands[entry->cmd].flags = entry->flags | (entry->dirty << 8);
		commands[entry->cmd].func = entry->func;
		if ((entry->flags & (FLAG_EXECUTE | FLAG_EXECUTEONCHANGE)) && !entry->func)
			ERROR_LOG(LOG_G3D, "Command %02x is flagged to execute and has no function", entry->cmd);
	}
	for (i = 0; i < 0xEF; i++)
		if (!seen[i])
			ERROR_LOG(LOG_G3D, "Command missing from table: %02x", (unsigned)i);
}

void gpu_begin_host_frame(void)
{
	reapply_state(gpu);
	/* The settings may have changed. */
	gstate_c_dirty(DIRTY_ALL);
	gpu->ops->begin_frame(gpu);
}

void gpu_end_host_frame(void)
{
	gpu->ops->end_frame(gpu);
}

void gpu_continue_host_frame(void)
{
	if (gpu->ops->continue_frame)
		gpu->ops->continue_frame(gpu);
}

void gpu_prepare_display(void)
{
	gpu->ops->prepare_display(gpu);
}

void gpu_show_display(void)
{
	gpu->ops->show_display(gpu);
}

void gpu_device_lost(void)
{
	gpu->ops->device_lost(gpu);
}

void gpu_device_restore(DrawContext *draw)
{
	gpu->ops->device_restore(gpu, draw);
}

void gpu_notify_config_changed(void)
{
	gpu->configChanged = true;
}

void gpu_notify_display_resized(void)
{
	gpu->displayResized = true;
}

void gpu_notify_render_resized(void)
{
	if (gpu->ops->render_resized)
		gpu->ops->render_resized(gpu);
	else
		gpu->renderResized = true;
}

int gpu_vertex_cost(void)
{
	/* TODO: This is transform cost, also account for rasterization cost somehow... although it probably
	 * runs in parallel with transform. */

	/* Also, this is all pure guesswork. If we can find a way to do measurements, that would be great. */

	/* GTA wants a low value to run smooth, GoW wants a high value (otherwise it thinks things
	 * went too fast and starts doing all the work over again). */

	int cost = 20;
	int morphCount;

	if (gstate_is_lighting_enabled())
	{
		int i;

		cost += 10;

		for (i = 0; i < 4; i++)
			if (gstate_is_light_chan_enabled(i))
				cost += 7;
	}

	if (gstate_uv_gen_mode() != GE_TEXMAP_TEXTURE_COORDS)
		cost += 20;
	morphCount = gstate_num_morph_weights();
	if (morphCount > 1)
		cost += 5 * morphCount;
	return cost;
}

static bool is_video(const gpu_common_t *g, u32 addr)
{
	size_t i;

	addr &= 0x3FFFFFFF;
	for (i = 0; i < RBUF_LEN(g->videos); i++)
		if (addr - g->videos[i].addr < g->videos[i].size)
			return true;
	return false;
}

/* The blit rates were measured with nothing else running. In a game, other threads waking up and
 * SAS mixing on the Media Engine compete with the GE for main RAM, making RAM texture fetches
 * 10-20% slower: Star Wars: Lethal Alliance's movie blit takes 8.65ms alone and 10.3ms in the game
 * (pspautotests gpu/timing/blittiming, video/mpeg/playertiming). We don't model that load, so
 * assume a typical one. Clears and VRAM texture fetches don't touch main RAM and aren't affected. */
#define RAM_TEXTURE_CONTENTION 1.17f

/* Clears aren't charged yet. They could slow down games that spin hard on an empty screen - flip
 * this to try. */
#define CHARGE_CLEAR_TIME false

typedef struct Rate
{
	float narrow;
	float wide;
} Rate;

int gpu_fill_cycles(const gpu_common_t *g, GEPrimitiveType prim, const void *verts, const void *inds, int count, const VertexDecoder *dec, u32 vertType)
{
	Rate rate;
	int stride;
	int posOffset;
	int left;
	int top;
	int right;
	int bottom;
	float ns;
	int i;

	if (prim != GE_PRIM_RECTANGLES || !gstate_is_mode_through() || (vertType & GE_VTYPE_POS_MASK) != GE_VTYPE_POS_16BIT)
		return 0;

	/* All measured on a PSP (pspautotests gpu/timing/blittiming), in nanoseconds per pixel at
	 * 222/111MHz. At 333/166 every case takes 2/3 as long. */
	if (gstate_is_mode_clear())
	{
		bool is32Bit;
		float ns;

		if (!CHARGE_CLEAR_TIME)
			return 0;
		/* A full-screen clear takes 0.49ms on a 16-bit framebuffer whatever it clears, 0.69ms on
		 * 8888, and 1.02ms on 8888 if depth is cleared too. Stencil is free. */
		is32Bit = gstate_frame_buf_format() == GE_FORMAT_8888;
		ns = is32Bit ? (gstate_is_clear_mode_depth_mask() ? 7.82f : 5.28f) : 3.77f;
		rate.narrow = ns;
		rate.wide = ns;
	}
	else
	{
		static const Rate ramRates[2] = { { 34.9f, 253.0f }, { 66.3f, 503.5f } };
		static const Rate vramRates[2] = { { 8.3f, 38.3f }, { 13.0f, 76.1f } };
		u32 texAddr;
		bool is32Bit;

		/* A draw without texture coordinates doesn't sample the texture even if texturing is still
		 * enabled from an earlier draw. */
		if (!gstate_is_texture_map_enabled() || (vertType & GE_VTYPE_TC_MASK) == 0)
			return 0;
		texAddr = gstate_texture_address(0) & 0x3FFFFFFF;
		if (!is_video(g, texAddr))
			return 0;
		/* An unswizzled texture drawn 1:1. The texture fetch sets the rate - the framebuffer's format,
		 * filtering and blending make no difference. The texture cache copes with rectangles up to
		 * 128 texels wide and thrashes from 160 (a full-width sprite costs ~7.5x as much as 32-pixel
		 * strips). */
		switch (gstate_texture_format())
		{
		case GE_TFMT_8888:
			is32Bit = true;
			break;
		case GE_TFMT_5650:
		case GE_TFMT_5551:
		case GE_TFMT_4444:
			is32Bit = false;
			break;
		default:
			return 0;
		}
		if (IsVRAMAddress(texAddr))
		{
			rate = vramRates[is32Bit ? 1 : 0];
		}
		else
		{
			rate = ramRates[is32Bit ? 1 : 0];
			rate.narrow *= RAM_TEXTURE_CONTENTION;
			rate.wide *= RAM_TEXTURE_CONTENTION;
		}
	}

	stride = dec->size;
	posOffset = dec->posoff;
	left = gstate_scissor_x1();
	top = gstate_scissor_y1();
	right = gstate_scissor_x2() + 1;
	bottom = gstate_scissor_y2() + 1;

	ns = 0.0f;
	for (i = 0; i + 1 < count; i += 2)
	{
		const s16 *p0 = (const s16 *)((const u8 *)verts + stride * vertex_index(inds, vertType, i) + posOffset);
		const s16 *p1 = (const s16 *)((const u8 *)verts + stride * vertex_index(inds, vertType, i + 1) + posOffset);
		const int width = abs(p1[0] - p0[0]);
		const int x0 = MAX(left, (int)MIN(p0[0], p1[0]));
		const int x1 = MIN(right, (int)MAX(p0[0], p1[0]));
		const int y0 = MAX(top, (int)MIN(p0[1], p1[1]));
		const int y1 = MIN(bottom, (int)MAX(p0[1], p1[1]));

		if (x1 > x0 && y1 > y0)
		{
			/* Measured 144 texels wide falls halfway, so interpolate between 128 and 160. */
			const float wide = MIN(MAX((width - 128) / 32.0f, 0.0f), 1.0f);

			ns += (float)((x1 - x0) * (y1 - y0)) * (rate.narrow + wide * (rate.wide - rate.narrow));
		}
	}
	/* Measured at the default clocks; the GE speeds up with the rest of the system. */
	return (int)((float)US_TO_CYCLES(PowerScaleFromDefaultClock(1000)) * ns / 1000000.0f);
}

/* How many flips a video range stays known after the last frame written to it. */
#define VIDEO_DECIMATE_AGE 4

static void note_video(gpu_common_t *g, u32 addr, u32 size)
{
	VideoInfo info;
	size_t i;

	addr &= 0x3FFFFFFF;
	info.addr = addr;
	info.size = size;
	info.flips = gpuStats.totals.numFlips;
	/* A game blits its video frame every displayed frame while waiting for the next one, so the
	 * same few buffers arrive over and over. Refresh the one we already have rather than stacking
	 * a duplicate per frame - is_video() scans this linearly. */
	for (i = 0; i < RBUF_LEN(g->videos); i++)
	{
		if (g->videos[i].addr == addr)
		{
			g->videos[i] = info;
			return;
		}
	}
	RBUF_PUSH(g->videos, info);
}

/* So the list doesn't grow unboundedly, and a buffer reused for something else once the movie is
 * over stops being treated as video. */
static void decimate_videos(gpu_common_t *g)
{
	size_t i = 0;

	while (i < RBUF_LEN(g->videos))
		if (g->videos[i].flips + VIDEO_DECIMATE_AGE < gpuStats.totals.numFlips)
			RBUF_REMOVE(g->videos, i);
		else
			i++;
}

static void queue_insert(gpu_common_t *g, size_t at, int id)
{
	RBUF_PUSH(g->dlQueue, id);
	memmove(g->dlQueue + at + 1, g->dlQueue + at, (RBUF_LEN(g->dlQueue) - 1 - at) * sizeof(int));
	g->dlQueue[at] = id;
}

static void queue_remove(gpu_common_t *g, int id)
{
	size_t i = 0;

	while (i < RBUF_LEN(g->dlQueue))
		if (g->dlQueue[i] == id)
			RBUF_REMOVE(g->dlQueue, i);
		else
			i++;
}

static void pop_list(gpu_common_t *g)
{
	bool running;

	if (!RBUF_LEN(g->dlQueue))
		return;
	RBUF_REMOVE(g->dlQueue, 0);
	if (!RBUF_LEN(g->dlQueue))
	{
		g->currentList = NULL;
		return;
	}
	running = g->currentList->state == PSP_GE_DL_STATE_RUNNING;
	g->currentList = &g->dls[g->dlQueue[0]];
	if (running)
		g->currentList->state = PSP_GE_DL_STATE_RUNNING;
}

static bool busy_drawing(gpu_common_t *g)
{
	u32 state;
	/* This is about whether the GE is executing right now, not whether lists are queued.  It's
	 * stopped for the duration of a finish callback, and of a signal callback unless that's a
	 * CONTINUE one, which the GE doesn't wait for.  sceGeSaveContext works fine from those. */
	if (g->interruptRunning)
	{
		const bool continueSignal = g->gpuState == GPUSTATE_INTERRUPT && g->currentList && g->currentList->signal == PSP_GE_SIGNAL_HANDLER_CONTINUE;

		if (!continueSignal)
			return false;
	}

	state = draw_sync(g, 1);
	if (state == PSP_GE_LIST_DRAWING || state == PSP_GE_LIST_STALLING)
	{
		if (g->currentList && g->currentList->state != PSP_GE_DL_STATE_PAUSED)
			return true;
	}
	return false;
}

static u32 draw_sync(gpu_common_t *g, int mode)
{
	DisplayList *top;
	size_t i;

	g->ops->sync(g);
	gpuStats.perFrame.numDrawSyncs++;

	if (mode < 0 || mode > 1)
		return SCE_KERNEL_ERROR_INVALID_MODE;

	if (mode == 0)
	{
		if (!__KernelIsDispatchEnabled())
			return SCE_KERNEL_ERROR_CAN_NOT_WAIT;
		if (__IsInInterrupt())
			return SCE_KERNEL_ERROR_ILLEGAL_CONTEXT;

		if (g->drawCompleteTicks > coretiming_ticks())
		{
			__GeWaitCurrentThread(GPU_SYNC_DRAW, 1, "GeDrawSync");
		}
		else
		{
			int i;

			for (i = 0; i < GPU_DISPLAY_LISTS; ++i)
				if (g->dls[i].state == PSP_GE_DL_STATE_COMPLETED)
					g->dls[i].state = PSP_GE_DL_STATE_NONE;
		}
		return 0;
	}

	/* If there's no current list, it must be complete. */
	top = NULL;
	for (i = 0; i < RBUF_LEN(g->dlQueue); i++)
	{
		if (g->dls[g->dlQueue[i]].state != PSP_GE_DL_STATE_COMPLETED)
		{
			top = &g->dls[g->dlQueue[i]];
			break;
		}
	}
	if (!top || top->state == PSP_GE_DL_STATE_COMPLETED)
		return PSP_GE_LIST_COMPLETED;

	/* The firmware compares the stall address against the hardware's pc, which a list that's still
	 * waiting behind a completed one (so, we're in its finish callback) hasn't touched yet. */
	if (top->state != PSP_GE_DL_STATE_QUEUED && top->pc == top->stall)
		return PSP_GE_LIST_STALLING;

	return PSP_GE_LIST_DRAWING;
}

static int list_sync(gpu_common_t *g, int listid, int mode)
{
	DisplayList *dl;

	g->ops->sync(g);
	gpuStats.perFrame.numListSyncs++;

	if (listid < 0 || listid >= GPU_DISPLAY_LISTS)
		return SCE_KERNEL_ERROR_INVALID_ID;

	if (mode < 0 || mode > 1)
		return SCE_KERNEL_ERROR_INVALID_MODE;

	dl = &g->dls[listid];
	if (mode == 1)
	{
		switch (dl->state)
		{
		case PSP_GE_DL_STATE_QUEUED:
			if (dl->interrupted)
				return PSP_GE_LIST_PAUSED;
			return PSP_GE_LIST_QUEUED;

		case PSP_GE_DL_STATE_RUNNING:
			if (dl->pc == dl->stall)
				return PSP_GE_LIST_STALLING;
			return PSP_GE_LIST_DRAWING;

		case PSP_GE_DL_STATE_COMPLETED:
			return PSP_GE_LIST_COMPLETED;

		case PSP_GE_DL_STATE_PAUSED:
			return PSP_GE_LIST_PAUSED;

		default:
			return SCE_KERNEL_ERROR_INVALID_ID;
		}
	}

	if (!__KernelIsDispatchEnabled())
		return SCE_KERNEL_ERROR_CAN_NOT_WAIT;
	if (__IsInInterrupt())
		return SCE_KERNEL_ERROR_ILLEGAL_CONTEXT;

	if (dl->waitUntilTicks > coretiming_ticks())
		__GeWaitCurrentThread(GPU_SYNC_LIST, listid, "GeListSync");

	return PSP_GE_LIST_COMPLETED;
}

static int get_stack(gpu_common_t *g, int index, u32 stackPtr)
{
	if (!g->currentList)
	{
		/* Seems like it doesn't return an error code? */
		return 0;
	}

	if (g->currentList->stackptr <= index)
		return SCE_KERNEL_ERROR_INVALID_INDEX;

	if (index >= 0)
	{
		/* Eight words, but not all of them are written. */
		u32 *stack = (u32 *)GuestStruct(stackPtr, 8 * sizeof(u32));

		if (stack)
		{
			const DisplayListStackEntry entry = g->currentList->stack[index];
			/* Not really sure what most of these values are. */
			stack[0] = 0;
			stack[1] = entry.pc + 4;
			stack[2] = entry.offsetAddr;
			stack[7] = entry.baseAddr;
		}
	}

	return g->currentList->stackptr;
}

static bool get_matrix(gpu_common_t *g, int type, u32 *result, u32 cmdbits)
{
	const float *matrix;
	const u32 *visible;
	int count = 12, i;

	switch (type)
	{
	case GE_MTX_BONE0:
	case GE_MTX_BONE1:
	case GE_MTX_BONE2:
	case GE_MTX_BONE3:
	case GE_MTX_BONE4:
	case GE_MTX_BONE5:
	case GE_MTX_BONE6:
	case GE_MTX_BONE7:
		matrix = gstate.boneMatrix + (type - GE_MTX_BONE0) * 12;
		visible = g->matrixVisible.m.bone + (type - GE_MTX_BONE0) * 12;
		break;
	case GE_MTX_TEXGEN:
		matrix = gstate.tgenMatrix;
		visible = g->matrixVisible.m.tgen;
		break;
	case GE_MTX_WORLD:
		matrix = gstate.worldMatrix;
		visible = g->matrixVisible.m.world;
		break;
	case GE_MTX_VIEW:
		matrix = gstate.viewMatrix;
		visible = g->matrixVisible.m.view;
		break;
	case GE_MTX_PROJECTION:
		matrix = gstate.projMatrix;
		visible = g->matrixVisible.m.proj;
		count = 16;
		break;
	default:
		return false;
	}
	for (i = 0; i < count; i++)
		result[i] = (g->matricesVisible ? visible[i] : toFloat24(matrix[i])) | cmdbits;
	return true;
}

static void reset_matrices(gpu_common_t *g)
{
	size_t i;
	/* This means we restored a context, so update the visible matrix data. */
	for (i = 0; i < ARRAY_SIZE(gstate.boneMatrix); ++i)
		g->matrixVisible.m.bone[i] = toFloat24(gstate.boneMatrix[i]);
	for (i = 0; i < ARRAY_SIZE(gstate.worldMatrix); ++i)
		g->matrixVisible.m.world[i] = toFloat24(gstate.worldMatrix[i]);
	for (i = 0; i < ARRAY_SIZE(gstate.viewMatrix); ++i)
		g->matrixVisible.m.view[i] = toFloat24(gstate.viewMatrix[i]);
	for (i = 0; i < ARRAY_SIZE(gstate.projMatrix); ++i)
		g->matrixVisible.m.proj[i] = toFloat24(gstate.projMatrix[i]);
	for (i = 0; i < ARRAY_SIZE(gstate.tgenMatrix); ++i)
		g->matrixVisible.m.tgen[i] = toFloat24(gstate.tgenMatrix[i]);

	/* Assume all the matrices changed, so dirty things related to them. */
	gstate_c_dirty(DIRTY_WORLDMATRIX | DIRTY_VIEWMATRIX | DIRTY_PROJMATRIX | DIRTY_TEXMATRIX | DIRTY_FRAGMENTSHADER_STATE);
	if (g->ops->matrices_changed)
		g->ops->matrices_changed(g);
}

static u32 enqueue_list(gpu_common_t *g, u32 listpc, u32 stall, int subIntrBase, const struct PspGeListArgs *args, bool head, bool *runList)
{
	int id;
	u64 currentTicks;
	u32 stackAddr;
	int i;
	DisplayList *dl;

	*runList = false;

	/* TODO Check the stack values in missing arg and ajust the stack depth */

	/* Check alignment
	 * TODO Check the context and stack alignement too */
	if (((listpc | stall) & 3) != 0 || !IsValidAddress(listpc))
	{
		ERROR_LOG(LOG_G3D, "sceGeListEnqueue: invalid address %08x", listpc);
		return SCE_KERNEL_ERROR_INVALID_POINTER;
	}

	/* If args->size is below 16, it's the old struct without stack info. */
	if (args && args->size >= 16 && args->numStacks >= 256)
	{
		ERROR_LOG(LOG_G3D, "invalid stack depth %d", args->numStacks);
		return SCE_KERNEL_ERROR_INVALID_SIZE;
	}

	id = -1;
	currentTicks = coretiming_ticks();
	stackAddr = args && args->size >= 16 ? (u32)args->stackAddr : 0;
	/* The firmware walks the queue looking for the same list or the same stack, but only minds for newer SDKs.
	 * See docs/sceGe.md. */
	if (sceKernelGetCompiledSdkVersion() > 0x01FFFFFF)
	{
		size_t i;

		for (i = 0; i < RBUF_LEN(g->dlQueue); i++)
		{
			const DisplayList *other = &g->dls[g->dlQueue[i]];
			/* On hardware the FINISH interrupt is immediate, so a list that's only waiting for us to deliver
			 * it is already off the queue. Exit enqueues the same list right after one ends.
			 * Once the finish callback is running the list is COMPLETED, and does count - it's still linked.
			 * Nothing else runs while an interrupt is pending, so gpuState tells a FINISH from a SIGNAL. */
			if (other->pendingInterrupt && other->state != PSP_GE_DL_STATE_COMPLETED && g->gpuState == GPUSTATE_DONE)
				continue;
			/* This is the address it was enqueued at (or stopped at by sceGeBreak), not where it has got to since. */
			if (other->startpc == (listpc & 0x0FFFFFFF))
			{
				ERROR_LOG(LOG_G3D, "sceGeListEnqueue: can't enqueue, list address %08X already used", listpc);
				return 0x80000021;
			}
			/* Lists that haven't started executing yet are free to share a stack. */
			if (stackAddr != 0 && other->stackAddr == stackAddr && other->started)
			{
				ERROR_LOG(LOG_G3D, "sceGeListEnqueue: can't enqueue, stack address %08X already used", stackAddr);
				return 0x80000021;
			}
		}
	}

	for (i = 0; i < GPU_DISPLAY_LISTS; ++i)
	{
		int possibleID = (i + g->nextListID) % GPU_DISPLAY_LISTS;
		const DisplayList *possibleList = &g->dls[possibleID];

		if (possibleList->pendingInterrupt)
			continue;

		if (possibleList->state == PSP_GE_DL_STATE_NONE)
		{
			id = possibleID;
			break;
		}
		if (possibleList->state == PSP_GE_DL_STATE_COMPLETED && possibleList->waitUntilTicks < currentTicks)
			id = possibleID;
	}
	if (id < 0)
	{
		size_t i;

		ERROR_LOG(LOG_G3D, "No DL ID available to enqueue");
		for (i = 0; i < RBUF_LEN(g->dlQueue); i++)
		{
			DisplayList *dl = &g->dls[g->dlQueue[i]];

			DEBUG_LOG(LOG_G3D, "DisplayList %d status %d pc %08x stall %08x", g->dlQueue[i], dl->state, dl->pc, dl->stall);
		}
		return SCE_KERNEL_ERROR_OUT_OF_MEMORY;
	}
	g->nextListID = id + 1;

	dl = &g->dls[id];
	dl->id = id;
	dl->startpc = listpc & 0x0FFFFFFF;
	dl->pc = listpc & 0x0FFFFFFF;
	dl->stall = stall & 0x0FFFFFFF;
	dl->subIntrBase = MAX(subIntrBase, -1);
	dl->stackptr = 0;
	dl->signal = PSP_GE_SIGNAL_NONE;
	dl->interrupted = false;
	dl->waitUntilTicks = (u64)-1;
	dl->interruptsEnabled = g->interruptsEnabled;
	dl->started = false;
	dl->offsetAddr = 0;
	dl->bboxResult = false;
	dl->stackAddr = stackAddr;

	if (args && IsValidRange(args->context, 512 * sizeof(u32)))
		dl->context = args->context;
	else
		dl->context = 0;

	if (head)
	{
		if (g->currentList)
		{
			if (g->currentList->state != PSP_GE_DL_STATE_PAUSED)
				return SCE_KERNEL_ERROR_INVALID_VALUE;
			g->currentList->state = PSP_GE_DL_STATE_QUEUED;
			/* Make sure we clear the signal so we don't try to pause it again. */
			g->currentList->signal = PSP_GE_SIGNAL_NONE;
		}

		dl->state = PSP_GE_DL_STATE_PAUSED;

		g->currentList = dl;
		queue_insert(g, 0, id);
	}
	else if (g->currentList)
	{
		dl->state = PSP_GE_DL_STATE_QUEUED;
		RBUF_PUSH(g->dlQueue, id);
		/* This can come from the finish callback of what was the last list, so we're not done after all. */
		g->drawCompleteTicks = (u64)-1;
	}
	else
	{
		dl->state = PSP_GE_DL_STATE_RUNNING;
		g->currentList = dl;
		queue_insert(g, 0, id);

		g->drawCompleteTicks = (u64)-1;

		/* TODO save context when starting the list if param is set
		 * LATER: Wait, what? Please explain. */
		*runList = true;
	}

	gpuStats.perFrame.numEnqueue++;

	return id;
}

static u32 dequeue_list(gpu_common_t *g, int listid)
{
	DisplayList *dl;

	if (listid < 0 || listid >= GPU_DISPLAY_LISTS || g->dls[listid].state == PSP_GE_DL_STATE_NONE)
		return SCE_KERNEL_ERROR_INVALID_ID;

	dl = &g->dls[listid];
	/* Anything that has started executing is off limits, which includes completed lists until sceGeDrawSync
	 * recycles them.  We clear started when restoring the context, so check the state too. */
	if (dl->started || dl->state == PSP_GE_DL_STATE_COMPLETED)
		return SCE_KERNEL_ERROR_BUSY;

	dl->state = PSP_GE_DL_STATE_NONE;

	if (RBUF_LEN(g->dlQueue) && listid == g->dlQueue[0])
		pop_list(g);
	else
		queue_remove(g, listid);

	dl->waitUntilTicks = 0;
	__GeTriggerWait(GPU_SYNC_LIST, listid);

	/* Completed lists stay completed, even if this empties the queue.  Only sceGeDrawSync recycles them. */
	return 0;
}

static u32 update_stall(gpu_common_t *g, int listid, u32 newstall, bool *runList)
{
	DisplayList *dl;

	*runList = false;
	if (listid < 0 || listid >= GPU_DISPLAY_LISTS || g->dls[listid].state == PSP_GE_DL_STATE_NONE)
		return SCE_KERNEL_ERROR_INVALID_ID;
	dl = &g->dls[listid];
	if (dl->state == PSP_GE_DL_STATE_COMPLETED)
		return SCE_KERNEL_ERROR_ALREADY;

	dl->stall = newstall & 0x0FFFFFFF;

	gpuStats.perFrame.numUpdateStall++;

	*runList = true;
	return 0;
}

static u32 continue_list(gpu_common_t *g, bool *runList)
{
	*runList = false;
	if (!g->currentList)
		return 0;

	if (g->currentList->state == PSP_GE_DL_STATE_PAUSED)
	{
		if (!g->isbreak)
		{
			/* The PAUSE signal has been seen, but the FINISH that delivers it hasn't.  There's no getting out
			 * of this on hardware if the list is stalled in between, short of sceGeBreak(1). */
			if (g->currentList->signal == PSP_GE_SIGNAL_HANDLER_PAUSE)
				return SCE_KERNEL_ERROR_BUSY;

			g->currentList->state = PSP_GE_DL_STATE_RUNNING;
			g->currentList->signal = PSP_GE_SIGNAL_NONE;

			/* TODO Restore context of DL is necessary
			 * TODO Restore BASE */

			/* We have a list now, so it's not complete. */
			g->drawCompleteTicks = (u64)-1;
		}
		else
		{
			g->currentList->state = PSP_GE_DL_STATE_QUEUED;
			g->currentList->signal = PSP_GE_SIGNAL_NONE;
		}
	}
	else if (g->currentList->state == PSP_GE_DL_STATE_RUNNING)
	{
		if (sceKernelGetCompiledSdkVersion() >= 0x02000000)
			return 0x80000020;
		return -1;
	}
	else
	{
		if (sceKernelGetCompiledSdkVersion() >= 0x02000000)
			return 0x80000004; /* matches SCE_KERNEL_ERROR_BAD_ARGUMENT but doesn't really seem like it. Maybe that error code is more general. */
		return -1;
	}

	*runList = true;
	return 0;
}

static u32 break_lists(gpu_common_t *g, int mode)
{
	if (mode < 0 || mode > 1)
		return SCE_KERNEL_ERROR_INVALID_MODE;

	if (!g->currentList)
		return SCE_KERNEL_ERROR_ALREADY;

	if (mode == 1)
	{
		int i;
		/* Clear the queue */
		RBUF_CLEAR(g->dlQueue);
		for (i = 0; i < GPU_DISPLAY_LISTS; ++i)
		{
			g->dls[i].state = PSP_GE_DL_STATE_NONE;
			g->dls[i].signal = PSP_GE_SIGNAL_NONE;
		}
		/* This resets the GE, and an interrupt that was raised but couldn't be taken yet goes with it:
		 * no callback for a list that reached its FINISH with interrupts off.  One that we just haven't
		 * got around to raising is another matter, the game would have had that callback long ago. */
		__GeCancelRaisedInterrupts(g->interruptRunning);

		g->nextListID = 0;
		g->currentList = NULL;
		return 0;
	}

	if (g->currentList->state == PSP_GE_DL_STATE_NONE || g->currentList->state == PSP_GE_DL_STATE_COMPLETED)
	{
		if (sceKernelGetCompiledSdkVersion() >= 0x02000000)
			return 0x80000004;
		return -1;
	}

	if (g->currentList->state == PSP_GE_DL_STATE_PAUSED)
	{
		if (sceKernelGetCompiledSdkVersion() > 0x02000010)
		{
			if (g->currentList->signal == PSP_GE_SIGNAL_HANDLER_PAUSE)
				ERROR_LOG(LOG_G3D, "sceGeBreak: can't break signal-pausing list");
			else
				return SCE_KERNEL_ERROR_ALREADY;
		}
		return SCE_KERNEL_ERROR_BUSY;
	}

	if (g->currentList->state == PSP_GE_DL_STATE_QUEUED)
	{
		g->currentList->state = PSP_GE_DL_STATE_PAUSED;
		return g->currentList->id;
	}

	/* TODO Save BASE
	 * TODO Adjust pc to be just before SIGNAL/END */

	/* TODO: Is this right? */
	if (g->currentList->signal == PSP_GE_SIGNAL_SYNC)
		g->currentList->pc += 8;

	/* The firmware keeps the pc to resume at where the list's address was, so that's now what a new list
	 * is compared against in sceGeListEnQueue. */
	g->currentList->startpc = g->currentList->pc;
	g->currentList->interrupted = true;
	g->currentList->state = PSP_GE_DL_STATE_PAUSED;
	g->currentList->signal = PSP_GE_SIGNAL_HANDLER_SUSPEND;
	/* On hardware, the break sets off a finish interrupt of its own, and until that has been taken,
	 * sceGeContinue only marks the list to be started by it.  From a thread that's immediate, so this
	 * is only ever seen from a callback, or with interrupts off.  interrupt_end() is where it ends. */
	g->isbreak = __IsInInterrupt() || !__InterruptsEnabled();

	return g->currentList->id;
}

static void psp_frame(gpu_common_t *g)
{
	g->immCount = 0;
	decimate_videos(g);
}

static void reapply_state(gpu_common_t *g)
{
	int i;

	if (g->ops->reapply)
		g->ops->reapply(g);
	/* The commands are embedded in the command memory so we can just reexecute the words. Convenient.
	 * To be safe we pass 0xFFFFFFFF as the diff. */

	/* TODO: Consider whether any of this should really be done. We might be able to get all the way
	 * by simplying dirtying the appropriate gstate_c dirty flags. */

	for (i = GE_CMD_VERTEXTYPE; i < GE_CMD_BONEMATRIXNUMBER; i++)
		if (i != GE_CMD_ORIGIN && i != GE_CMD_OFFSETADDR)
			g->ops->execute(g, gstate.cmdmem[i], 0xFFFFFFFF);

	/* Can't write to bonematrixnumber here */

	for (i = GE_CMD_MORPHWEIGHT0; i <= GE_CMD_PATCHFACING; i++)
		g->ops->execute(g, gstate.cmdmem[i], 0xFFFFFFFF);

	/* There are a few here in the middle that we shouldn't execute... */

	/* 0x42 to 0xEA */
	for (i = GE_CMD_VIEWPORTXSCALE; i < GE_CMD_TRANSFERSTART; i++)
	{
		switch (i)
		{
		case GE_CMD_TEXSYNC:
		case GE_CMD_TEXFLUSH:
			break;
		default:
			g->ops->execute(g, gstate.cmdmem[i], 0xFFFFFFFF);
			break;
		}
	}

	/* Let's just skip the transfer size stuff, it's just values. */
}

static void update_state(gpu_common_t *g, GPURunState state)
{
	g->gpuState = state;
	if (state != GPUSTATE_RUNNING)
		g->downcount = 0;
}

/* This is now called when CORE_STATE() == CORE_RUNNING_GE, in addition to from the various sceGe commands. */
static void process_lists(gpu_common_t *g)
{
	g->startingTicks = coretiming_ticks();
	g->cyclesExecuted = 0;

	/* Still busy with earlier work (e.g. the part of a list before its stall address): run the
	 * list now, but account for its time from when the GE gets free. */
	if (g->startingTicks < g->busyTicks)
	{
		DEBUG_LOG(LOG_G3D, "Starting a list while still busy for %lld ticks", g->busyTicks - g->startingTicks);
		g->cyclesExecuted = (int)(g->busyTicks - g->startingTicks);
	}

	while (RBUF_LEN(g->dlQueue))
	{
		const int listIndex = g->dlQueue[0];
		DisplayList *list = &g->dls[listIndex];

		if (list->state == PSP_GE_DL_STATE_PAUSED)
			return;

		/* A SIGNAL or FINISH stops the hardware, and it's the interrupt handler that gets it going again:
		 * on the same list after a signal, or on the next one after running the finish callback.
		 * So until we've delivered that interrupt, nothing runs, whoever asks.  See docs/sceGe.md. */
		if (list->pendingInterrupt)
			return;

		DEBUG_LOG(LOG_G3D, "%s DL execution at %08x - stall = %08x (startingTicks=%lld)",
			list->pc == list->startpc ? "Starting" : "Resuming", list->pc, list->stall, g->startingTicks);

		/* TODO: Need to be careful when *resuming* a list (when it wasn't from a stall...) */
		g->currentList = list;

		if (!list->started && IsValidRange(list->context, 512 * sizeof(u32)))
			gstate_save((u32 *)GetPointerWriteUnchecked(list->context));
		list->started = true;

		gstate_c.offsetAddr = list->offsetAddr;

		if (!IsValidAddress(list->pc))
		{
			/* Nothing to execute here, and leaving it at the head of the queue would block everything
			 * behind it for good.  Treat it like a list that ran into an error. */
			ERROR_LOG(LOG_G3D, "Display list %d has a bad pc %08x (state %d), dropping it", listIndex, list->pc, (int)list->state);
			complete_failed_list(g, list);
			queue_remove(g, listIndex);
			continue;
		}

		g->cycleLastPC = list->pc;
		g->cyclesExecuted += 60;
		g->downcount = list->stall == 0 ? 0x0FFFFFFF : (list->stall - list->pc) / 4;
		list->state = PSP_GE_DL_STATE_RUNNING;
		list->interrupted = false;

		g->gpuState = list->pc == list->stall ? GPUSTATE_STALL : GPUSTATE_RUNNING;

		while (g->gpuState == GPUSTATE_RUNNING)
		{
			if (list->pc == list->stall)
			{
				g->gpuState = GPUSTATE_STALL;
				g->downcount = 0;
			}

			g->ops->run(g, list);

			g->downcount = list->stall == 0 ? 0x0FFFFFFF : (list->stall - list->pc) / 4;
			if (g->gpuState == GPUSTATE_STALL && list->pc != list->stall)
			{
				/* Unstalled (Can this happen?) */
				g->gpuState = GPUSTATE_RUNNING;
			}
		}

		g->ops->finish_deferred(g);

		/* We haven't run the op at list->pc, so it shouldn't count. */
		if (g->cycleLastPC != list->pc)
			gpu_update_pc(g, list->pc - 4, list->pc);

		list->offsetAddr = gstate_c.offsetAddr;

		switch (g->gpuState)
		{
		case GPUSTATE_DONE:
			if (list->pendingInterrupt)
			{
				/* The list stays at the head of the queue until its finish callback has run, and the next
				 * list isn't started before that.  interrupt_end() takes it off the queue. */
				if (RBUF_LEN(g->dlQueue) == 1)
				{
					/* That was all the drawing there is though, and this is when it was done.  A sceGeDrawSync
					 * that comes after this, but before we get to deliver the interrupt, shouldn't wait. */
					g->drawCompleteTicks = g->startingTicks + g->cyclesExecuted;
					g->busyTicks = MAX(g->busyTicks, g->drawCompleteTicks);
					__GeTriggerSync(GPU_SYNC_DRAW, 1, g->drawCompleteTicks);
				}
				return;
			}
			break;
		case GPUSTATE_ERROR:
			/* The list can't continue. It's removed from the queue below. */
			complete_failed_list(g, list);
			break;
		case GPUSTATE_STALL:
			/* Resume work on this same display list later. The GE is still busy with what it has
			 * done so far, so the next run starts after that, not when the stall is lifted. */
			g->busyTicks = MAX(g->busyTicks, g->startingTicks + g->cyclesExecuted);
			return;
		default:
			return;
		}

		/* Some other list could've taken the spot while we dilly-dallied around, so we need the check.
		 * Yes, this does happen. */
		if (list->state != PSP_GE_DL_STATE_QUEUED)
		{
			/* At the end, we can remove it from the queue and continue. */
			queue_remove(g, listIndex);
		}
	}

	g->currentList = NULL;

	g->drawCompleteTicks = g->startingTicks + g->cyclesExecuted;
	g->busyTicks = MAX(g->busyTicks, g->drawCompleteTicks);

	__GeTriggerSync(GPU_SYNC_DRAW, 1, g->drawCompleteTicks);
	/* Since the event is in CoreTiming, we're in sync.  Just set 0 now. */
}

void gpu_exec_offset_addr(gpu_common_t *g, u32 op, u32 diff)
{
	gstate_c.offsetAddr = op << 8;
}

void gpu_exec_vaddr(gpu_common_t *g, u32 op, u32 diff)
{
	gstate_c.vertexAddr = gstate_c_relative_address(op & 0x00FFFFFF);
}

void gpu_exec_iaddr(gpu_common_t *g, u32 op, u32 diff)
{
	gstate_c.indexAddr = gstate_c_relative_address(op & 0x00FFFFFF);
}

void gpu_exec_origin(gpu_common_t *g, u32 op, u32 diff)
{
	if (g->currentList)
		gstate_c.offsetAddr = g->currentList->pc;
}

void gpu_exec_jump(gpu_common_t *g, u32 op, u32 diff)
{
	const u32 target = gstate_c_relative_address(op & 0x00FFFFFC);

	if (!IsValidAddress(target))
	{
		ERROR_LOG(LOG_G3D, "JUMP to illegal address %08x - ignoring! data=%06x", target, op & 0x00FFFFFF);
		update_state(g, GPUSTATE_ERROR);
		return;
	}
	gpu_update_pc(g, g->currentList->pc, target - 4);
	g->currentList->pc = target - 4; /* pc will be increased after we return, counteract that */
}

void gpu_exec_bjump(gpu_common_t *g, u32 op, u32 diff)
{
	if (!g->currentList->bboxResult)
	{
		/* bounding box jump. */
		const u32 target = gstate_c_relative_address(op & 0x00FFFFFC);

		gpuStats.perFrame.numBBOXJumps++;
		if (IsValidAddress(target))
		{
			gpu_update_pc(g, g->currentList->pc, target - 4);
			g->currentList->pc = target - 4; /* pc will be increased after we return, counteract that */
		}
		else
		{
			ERROR_LOG(LOG_G3D, "BJUMP to illegal address %08x - ignoring! data=%06x", target, op & 0x00FFFFFF);
			update_state(g, GPUSTATE_ERROR);
		}
	}
}

void gpu_exec_call(gpu_common_t *g, u32 op, u32 diff)
{
	const u32 target = gstate_c_relative_address(op & 0x00FFFFFC);

	if (!IsValidAddress(target))
	{
		ERROR_LOG(LOG_G3D, "CALL to illegal address %08x - ignoring! data=%06x", target, op & 0x00FFFFFF);
		if (g_Config.bIgnoreBadMemAccess)
			return;
		update_state(g, GPUSTATE_ERROR);
		return;
	}
	call_list(g, target);
}

static void call_list(gpu_common_t *g, u32 target)
{
	DisplayList *list = g->currentList;

	/* Bone matrix optimization - many games will CALL a bone matrix (!). */
	if (IsValidRange(target, 13 * 4) && (ReadUnchecked_U32(target) >> 24) == GE_CMD_BONEMATRIXDATA)
	{
		/* Check for the end */
		if ((ReadUnchecked_U32(target + 11 * 4) >> 24) == GE_CMD_BONEMATRIXDATA &&
			(ReadUnchecked_U32(target + 12 * 4) >> 24) == GE_CMD_RET &&
			(gstate.boneMatrixNumber & 0x00FFFFFF) <= 96 - 12)
		{
			/* Yep, pretty sure this is a bone matrix call.  Double check stall first. */
			if (target > list->stall || target + 12 * 4 < list->stall)
			{
				gpu_load_bone_matrix(g, target);
				return;
			}
		}
	}

	if (list->stackptr == ARRAY_SIZE(list->stack))
	{
		ERROR_LOG(LOG_G3D, "CALL: Stack full!");
	}
	else
	{
		DisplayListStackEntry *stackEntry = &list->stack[list->stackptr++];

		stackEntry->pc = list->pc + 4;
		stackEntry->offsetAddr = gstate_c.offsetAddr;
		/* The base address is NOT saved/restored for a regular call. */
		gpu_update_pc(g, list->pc, target - 4);
		list->pc = target - 4; /* pc will be increased after we return, counteract that */
	}
}

void gpu_exec_ret(gpu_common_t *g, u32 op, u32 diff)
{
	DisplayList *list = g->currentList;

	if (list->stackptr == 0)
	{
		DEBUG_LOG(LOG_G3D, "RET: Stack empty!");
	}
	else
	{
		DisplayListStackEntry *stackEntry = &list->stack[--list->stackptr];
		u32 target;

		gstate_c.offsetAddr = stackEntry->offsetAddr;
		/* We always clear the top (uncached/etc.) bits */
		target = stackEntry->pc & 0x0FFFFFFF;
		gpu_update_pc(g, list->pc, target - 4);
		list->pc = target - 4;
#ifdef _DEBUG
		if (!IsValidAddress(list->pc))
		{
			ERROR_LOG(LOG_G3D, "Invalid DL PC %08x on return", list->pc);
			update_state(g, GPUSTATE_ERROR);
		}
#endif
	}
}

void gpu_exec_end(gpu_common_t *g, u32 op, u32 diff)
{
	u32 prev;

	if (g->flushOnParams)
	{
		draw_engine_flush_depth(g->drawEngine);
		draw_engine_flush(g->drawEngine);
	}

	prev = ReadUnchecked_U32(g->currentList->pc - 4);
	gpu_update_pc(g, g->currentList->pc, g->currentList->pc);
	/* Count in a few extra cycles on END. */
	g->cyclesExecuted += 60;

	switch (prev >> 24)
	{
	case GE_CMD_SIGNAL:
	{
		int signal;
		int enddata;
		bool trigger;
		/* TODO: see http://code.google.com/p/jpcsp/source/detail?r=2935# */
		const enum SignalBehavior behaviour = (enum SignalBehavior)((prev >> 16) & 0xFF);
		signal = prev & 0xFFFF;
		enddata = op & 0xFFFF;
		trigger = true;
		g->currentList->subIntrToken = signal;

		switch (behaviour)
		{
		case PSP_GE_SIGNAL_HANDLER_SUSPEND:
			/* Suspend the list, and call the signal handler.  When it's done, resume.
			 * Before sdkver 0x02000010, listsync should return paused. */
			if (sceKernelGetCompiledSdkVersion() <= 0x02000010)
				g->currentList->state = PSP_GE_DL_STATE_PAUSED;
			g->currentList->signal = behaviour;
			DEBUG_LOG(LOG_G3D, "Signal with wait. signal/end: %04x %04x", signal, enddata);
			break;
		case PSP_GE_SIGNAL_HANDLER_CONTINUE:
			/* Resume the list right away, then call the handler. */
			g->currentList->signal = behaviour;
			DEBUG_LOG(LOG_G3D, "Signal without wait. signal/end: %04x %04x", signal, enddata);
			break;
		case PSP_GE_SIGNAL_HANDLER_PAUSE:
			/* Pause the list instead of ending at the next FINISH.
			 * Call the handler with the PAUSE signal value at that FINISH.
			 * Technically, this ought to trigger an interrupt, but it won't do anything.
			 * But right now, signal is always reset by interrupts, so that causes pause to not work. */
			trigger = false;
			g->currentList->signal = behaviour;
			/* The list reads as paused from here on, though it keeps executing until that FINISH.
			 * If it stalls before it, it's stuck: only a running list's stall address is updated. */
			g->currentList->state = PSP_GE_DL_STATE_PAUSED;
			DEBUG_LOG(LOG_G3D, "Signal with Pause. signal/end: %04x %04x", signal, enddata);
			break;
		case PSP_GE_SIGNAL_SYNC:
			/* Acts as a memory barrier, never calls any user code.
			 * Technically, this ought to trigger an interrupt, but it won't do anything.
			 * Triggering here can cause incorrect rescheduling, which breaks 3rd Birthday.
			 * However, this is likely a bug in how GE signal interrupts are handled. */
			trigger = false;
			g->currentList->signal = behaviour;
			DEBUG_LOG(LOG_G3D, "Signal with Sync. signal/end: %04x %04x", signal, enddata);
			break;
		case PSP_GE_SIGNAL_JUMP:
		case PSP_GE_SIGNAL_RJUMP:
		case PSP_GE_SIGNAL_OJUMP:
		{
			u32 target;
			const char *targetType;

			trigger = false;
			g->currentList->signal = behaviour;
			/* pc will be increased after we return, counteract that. */
			target = (((signal << 16) | enddata) & 0xFFFFFFFC) - 4;
			targetType = "absolute";
			if (behaviour == PSP_GE_SIGNAL_RJUMP)
			{
				target += g->currentList->pc - 4;
				targetType = "relative";
			}
			else if (behaviour == PSP_GE_SIGNAL_OJUMP)
			{
				target = gstate_c_relative_address(target);
				targetType = "origin";
			}

			if (!IsValidAddress(target))
			{
				ERROR_LOG(LOG_G3D, "Signal with Jump (%s): bad address. signal/end: %04x %04x", targetType, signal, enddata);
				update_state(g, GPUSTATE_ERROR);
			}
			else
			{
				gpu_update_pc(g, g->currentList->pc, target);
				g->currentList->pc = target;
				DEBUG_LOG(LOG_G3D, "Signal with Jump (%s). signal/end: %04x %04x", targetType, signal, enddata);
			}
		}
		break;
		case PSP_GE_SIGNAL_CALL:
		case PSP_GE_SIGNAL_RCALL:
		case PSP_GE_SIGNAL_OCALL:
		{
			u32 target;
			const char *targetType;

			trigger = false;
			g->currentList->signal = behaviour;
			/* pc will be increased after we return, counteract that. */
			target = (((signal << 16) | enddata) & 0xFFFFFFFC) - 4;
			targetType = "absolute";
			if (behaviour == PSP_GE_SIGNAL_RCALL)
			{
				target += g->currentList->pc - 4;
				targetType = "relative";
			}
			else if (behaviour == PSP_GE_SIGNAL_OCALL)
			{
				target = gstate_c_relative_address(target);
				targetType = "origin";
			}

			if (g->currentList->stackptr == ARRAY_SIZE(g->currentList->stack))
			{
				ERROR_LOG(LOG_G3D, "Signal with Call (%s): stack full. signal/end: %04x %04x", targetType, signal, enddata);
			}
			else if (!IsValidAddress(target))
			{
				ERROR_LOG(LOG_G3D, "Signal with Call (%s): bad address. signal/end: %04x %04x", targetType, signal, enddata);
				update_state(g, GPUSTATE_ERROR);
			}
			else
			{
				/* TODO: This might save/restore other state... */
				DisplayListStackEntry *stackEntry = &g->currentList->stack[g->currentList->stackptr++];

				stackEntry->pc = g->currentList->pc;
				stackEntry->offsetAddr = gstate_c.offsetAddr;
				stackEntry->baseAddr = gstate.base;
				gpu_update_pc(g, g->currentList->pc, target);
				g->currentList->pc = target;
				DEBUG_LOG(LOG_G3D, "Signal with Call (%s). signal/end: %04x %04x", targetType, signal, enddata);
			}
		}
		break;
		case PSP_GE_SIGNAL_RET:
		{
			trigger = false;
			g->currentList->signal = behaviour;
			if (g->currentList->stackptr == 0)
			{
				ERROR_LOG(LOG_G3D, "Signal with Return: stack empty. signal/end: %04x %04x", signal, enddata);
			}
			else
			{
				/* TODO: This might save/restore other state... */
				DisplayListStackEntry *stackEntry = &g->currentList->stack[--g->currentList->stackptr];

				gstate_c.offsetAddr = stackEntry->offsetAddr;
				gstate.base = stackEntry->baseAddr;
				gpu_update_pc(g, g->currentList->pc, stackEntry->pc);
				g->currentList->pc = stackEntry->pc;
				DEBUG_LOG(LOG_G3D, "Signal with Return. signal/end: %04x %04x", signal, enddata);
			}
		}
		break;
		default:
			ERROR_LOG(LOG_G3D, "UNKNOWN Signal UNIMPLEMENTED %i ! signal/end: %04x %04x", behaviour, signal, enddata);
			break;
		}
		/* TODO: Technically, jump/call/ret should generate an interrupt, but before the pc change maybe? */
		if (g->currentList->interruptsEnabled && trigger)
		{
			__GeTriggerInterrupt(g->currentList->id, g->currentList->pc, g->startingTicks + g->cyclesExecuted);
			g->currentList->pendingInterrupt = true;
			update_state(g, GPUSTATE_INTERRUPT);
		}
	}
	break;
	case GE_CMD_FINISH:
		switch (g->currentList->signal)
		{
		case PSP_GE_SIGNAL_HANDLER_PAUSE:
			g->currentList->state = PSP_GE_DL_STATE_PAUSED;
			if (g->currentList->interruptsEnabled)
			{
				__GeTriggerInterrupt(g->currentList->id, g->currentList->pc, g->startingTicks + g->cyclesExecuted);
				g->currentList->pendingInterrupt = true;
				update_state(g, GPUSTATE_INTERRUPT);
			}
			break;

		case PSP_GE_SIGNAL_SYNC:
			g->currentList->signal = PSP_GE_SIGNAL_NONE;
			/* TODO: Technically this should still cause an interrupt.  Probably for memory sync. */
			break;

		default:
			gpu_flush_imm(g);
			g->currentList->subIntrToken = prev & 0xFFFF;
			update_state(g, GPUSTATE_DONE);

			if (g->currentList->interruptsEnabled)
			{
				__GeTriggerInterrupt(g->currentList->id, g->currentList->pc, g->startingTicks + g->cyclesExecuted);
				/* The context is restored once the finish callback has run, which gets to see the state
				 * the list left behind.  Nothing else runs before then, see interrupt_end(). */
				g->currentList->pendingInterrupt = true;
			}
			else
			{
				/* No interrupt to wait for, so this is it. */
				if (g->currentList->started && IsValidRange(g->currentList->context, 512 * sizeof(u32)))
				{
					gstate_restore((u32 *)GetPointerWriteUnchecked(g->currentList->context));
					reapply_state(g);
					/* Don't restore the context again. */
					g->currentList->started = false;
				}
				g->currentList->state = PSP_GE_DL_STATE_COMPLETED;
				g->currentList->waitUntilTicks = g->startingTicks + g->cyclesExecuted;
				g->busyTicks = MAX(g->busyTicks, g->currentList->waitUntilTicks);
				__GeTriggerSync(GPU_SYNC_LIST, g->currentList->id, g->currentList->waitUntilTicks);
			}
			break;
		}
		break;
	default:
		DEBUG_LOG(LOG_G3D, "END: Not finished: %06x", prev & 0xFFFFFF);
		break;
	}
}

/* A list dropped on an error still has to complete like a finished one, or its ID is never freed and
 * sceGeListSync on it never returns. */
static void complete_failed_list(gpu_common_t *g, DisplayList *list)
{
	if (list->started && IsValidRange(list->context, 512 * sizeof(u32)))
	{
		gstate_restore((u32 *)GetPointerWriteUnchecked(list->context));
		reapply_state(g);
		list->started = false;
	}
	list->state = PSP_GE_DL_STATE_COMPLETED;
	list->waitUntilTicks = g->startingTicks + g->cyclesExecuted;
	g->busyTicks = MAX(g->busyTicks, list->waitUntilTicks);
	__GeTriggerSync(GPU_SYNC_LIST, list->id, list->waitUntilTicks);
}

void gpu_exec_bounding_box(gpu_common_t *g, u32 op, u32 diff)
{
	/* Just resetting, nothing to check bounds for. */
	const u32 count = op & 0xFFFF;
	u32 vertType;
	bool useInds;
	const VertexDecoder *dec;
	int bytesRead;
	const void *control_points;
	const void *inds;

	if (count == 0)
	{
		g->currentList->bboxResult = false;
		return;
	}

	/* Approximate based on timings of several counts on a PSP. */
	g->cyclesExecuted += count * 22;

	vertType = gstate.vertType;

	useInds = (vertType & GE_VTYPE_IDX_MASK) != 0;
	dec = draw_engine_decoder(g->drawEngine, vertType);
	bytesRead = (useInds ? 1 : dec->size) * count;

	if (!IsValidRange(gstate_c.vertexAddr, bytesRead))
	{
		ERROR_LOG_ONCE(boundingbox, LOG_G3D, "Bad bounding box data: %06x", count);
		/* Data seems invalid. Let's assume the box test passed. */
		g->currentList->bboxResult = true;
		return;
	}
	control_points = GetPointerUnchecked(gstate_c.vertexAddr); /* we checked the range above. */

	inds = NULL;
	if (useInds)
	{
		const int indexSizeShift = ((vertType & GE_VTYPE_IDX_MASK) >> GE_VTYPE_IDX_SHIFT) - 1;

		if (!IsValidRange(gstate_c.indexAddr, count << indexSizeShift))
		{
			ERROR_LOG_ONCE(boundingboxInds, LOG_G3D, "Invalid inds in bounding box check");
			g->currentList->bboxResult = true;
			return;
		}
		inds = GetPointerUnchecked(gstate_c.indexAddr);
	}

	gpu_update_matrix_products();

	/* Test if the bounding box is within the drawing region.
	 * The PSP only seems to vary the result based on a single range of 0x100. */
	if (count > 0x200)
	{
		/* The second to last set of 0x100 is checked (even for odd counts.) */
		size_t skipSize = (count - 0x200) * dec->size;

		g->currentList->bboxResult = bbox_visible(g->drawEngine->bboxScratch, (const uint8_t *)control_points + skipSize, inds, 0x100, dec, vertType);
	}
	else if (count > 0x100)
	{
		int checkSize = count - 0x100;

		g->currentList->bboxResult = bbox_visible(g->drawEngine->bboxScratch, control_points, inds, checkSize, dec, vertType);
	}
	else
	{
		/* This is the normal case that pretty much always happens, the others are esoteric. */
		g->currentList->bboxResult = bbox_visible(g->drawEngine->bboxScratch, control_points, inds, count, dec, vertType);
	}
	gstate_c_advance_verts(vertType, count, bytesRead);
}

void gpu_exec_morph_weight(gpu_common_t *g, u32 op, u32 diff)
{
	gstate_c.morphWeights[(op >> 24) - GE_CMD_MORPHWEIGHT0] = getFloat24(op);
}

void gpu_exec_imm_vertex(gpu_common_t *g, u32 op, u32 diff)
{
	int prim;
	TransformedVertex *v;
	/* Safety check. */
	if (g->immCount >= GPU_IMM_VERTICES)
	{
		/* Only print once for each overrun. */
		if (g->immCount == GPU_IMM_VERTICES)
			ERROR_LOG_ONCE(exceed_imm_buffer, LOG_G3D, "Exceeded immediate draw buffer size. gstate.imm_ap=%06x , prim=%d", gstate.imm_ap & 0xFFFFFF, (int)g->immPrim);
		if (g->immCount < 0x7fffffff) /* Paranoia :) */
			g->immCount++;
		return;
	}

	prim = (op >> 8) & 0x7;
	if (prim != GE_PRIM_KEEP_PREVIOUS)
	{
		/* Flush before changing the prim type.  Only continue can be used to continue a prim. */
		gpu_flush_imm(g);
	}

	v = &g->immBuffer[g->immCount++];

	/* ThrillVille does a clear with this, additional parameters found via tests.
	 * The current vtype affects how the coordinate is processed. */
	if (gstate_is_mode_through())
	{
		v->x = ((int)(gstate.imm_vscx & 0xFFFF) - 0x8000) / 16.0f;
		v->y = ((int)(gstate.imm_vscy & 0xFFFF) - 0x8000) / 16.0f;
	}
	else
	{
		int offsetX = gstate_offset_x16();
		int offsetY = gstate_offset_y16();

		v->x = ((int)(gstate.imm_vscx & 0xFFFF) - offsetX) / 16.0f;
		v->y = ((int)(gstate.imm_vscy & 0xFFFF) - offsetY) / 16.0f;
	}
	v->z = gstate.imm_vscz & 0xFFFF;
	v->pos_w = 1.0f;
	v->u = getFloat24(gstate.imm_vtcs);
	v->v = getFloat24(gstate.imm_vtct);
	v->uv_w = getFloat24(gstate.imm_vtcq);
	v->color0_32 = (gstate.imm_cv & 0xFFFFFF) | (gstate.imm_ap << 24);
	/* TODO: When !gstate_is_mode_through(), direct fog coefficient (0 = entirely fog), ignore fog flag (also GE_IMM_FOG.) */
	v->fog = (gstate.imm_fc & 0xFF) / 255.0f;
	/* TODO: Apply if gstate_is_using_secondary_color() && !gstate_is_mode_through(), ignore lighting flag. */
	v->color1_32 = gstate.imm_scv & 0xFFFFFF;
	if (prim != GE_PRIM_KEEP_PREVIOUS)
	{
		g->immPrim = (GEPrimitiveType)prim;
		/* Flags seem to only be respected from the first prim. */
		g->immFlags = op & 0x00FFF800;
		g->immFirstSent = false;
	}
	else if (prim == GE_PRIM_KEEP_PREVIOUS && g->immPrim != GE_PRIM_INVALID)
	{
		static const int flushPrimCount[] = { 1, 2, 0, 3, 0, 0, 2, 0 };
		/* Instead of finding a proper point to flush, we just emit prims when we can. */
		if (g->immCount == flushPrimCount[g->immPrim & 7])
			gpu_flush_imm(g);
	}
	else
	{
		ERROR_LOG_ONCE(imm_draw_prim, LOG_G3D, "Immediate draw: Unexpected primitive %d at count %d", prim, g->immCount);
	}
}

void gpu_set_draw_type(gpu_common_t *g, DrawType type, GEPrimitiveType prim)
{
	if (type != g->lastDraw)
	{
		/* We always flush when drawing splines/beziers so no need to do so here */
		gstate_c_dirty(DIRTY_UVSCALEOFFSET | DIRTY_VERTEXSHADER_STATE);
		g->lastDraw = type;
	}
	/* Prim == RECTANGLES can cause draw_engine_can_transform() to flip, so we need to dirty.
	 * Also, culling may be affected so dirty the raster state. */
	if (IsTrianglePrim(prim) != IsTrianglePrim(g->lastPrim))
	{
		draw_engine_flush(g->drawEngine);
		gstate_c_dirty(DIRTY_RASTER_STATE | DIRTY_VERTEXSHADER_STATE);
		g->lastPrim = prim;
	}
}

void gpu_flush_imm(gpu_common_t *g)
{
	VirtualFramebuffer *vfb;
	bool antialias;
	bool prevAntialias;
	bool shading;
	bool prevShading;
	bool cullEnable;
	bool prevCullEnable;
	int cullMode;
	bool texturing;
	bool prevTexturing;
	bool fog;
	bool prevFog;
	bool dither;
	bool prevDither;
	bool changed;

	if (g->immCount == 0 || g->immPrim == GE_PRIM_INVALID)
		return;

	if (gstate_c.skipDrawReason & (SKIPDRAW_SKIPFRAME | SKIPDRAW_NON_DISPLAYED_FB))
	{
		/* No idea how many cycles to skip, heh. */
		g->immCount = 0;
		return;
	}

	/* Ignore immediate point primitives with a X/Y of 0.
	 * These are accidentally created when games clear the graphics state. */
	if (g->immCount == 1 && g->immPrim == GE_PRIM_POINTS && g->immBuffer[0].x == 0 && g->immBuffer[0].y == 0 && g->immBuffer[0].z == 0 && g->immBuffer[0].color0_32 == 0)
	{
		g->immCount = 0;
		return;
	}

	gpu_set_draw_type(g, DRAW_PRIM, g->immPrim);

	vfb = NULL;
	if (g->framebuffers)
	{
		bool changed;

		vfb = fbm_set_render_target(g->framebuffers, gstate_c_is_dirty(DIRTY_FRAMEBUF), gstate_c.skipDrawReason, &changed);
	}
	if (vfb)
		gpu_hw_check_depth_usage(g, vfb);

	antialias = (g->immFlags & GE_IMM_ANTIALIAS) != 0;
	prevAntialias = gstate_is_anti_alias_enabled();
	shading = (g->immFlags & GE_IMM_SHADING) != 0;
	prevShading = gstate_shade_mode() == GE_SHADE_GOURAUD;
	cullEnable = (g->immFlags & GE_IMM_CULLENABLE) != 0;
	prevCullEnable = gstate_is_cull_enabled();
	cullMode = (g->immFlags & GE_IMM_CULLFACE) != 0 ? 1 : 0;
	texturing = (g->immFlags & GE_IMM_TEXTURE) != 0;
	prevTexturing = gstate_is_texture_map_enabled();
	fog = (g->immFlags & GE_IMM_FOG) != 0;
	prevFog = gstate_is_fog_enabled();
	dither = (g->immFlags & GE_IMM_DITHER) != 0;
	prevDither = gstate_is_dither_enabled();

	if ((g->immFlags & GE_IMM_CLIPMASK) != 0)
		WARN_LOG_ONCE(geimmclipvalue, LOG_G3D, "Imm vertex used clip value, flags=%06x", g->immFlags);

	changed = texturing != prevTexturing || cullEnable != prevCullEnable || dither != prevDither;
	changed = changed || prevShading != shading || prevFog != fog;
	/* Always flush, even if the flags match: draw_engine_submit_imm() switches to through mode and a different
	 * vertex decoder, which would otherwise apply to the draws already queued. */
	draw_engine_flush(g->drawEngine);
	if (changed)
	{
		gstate.antiAliasEnable = (GE_CMD_ANTIALIASENABLE << 24) | (int)antialias;
		gstate.shademodel = (GE_CMD_SHADEMODE << 24) | (int)shading;
		gstate.cullfaceEnable = (GE_CMD_CULLFACEENABLE << 24) | (int)cullEnable;
		gstate.textureMapEnable = (GE_CMD_TEXTUREMAPENABLE << 24) | (int)texturing;
		gstate.fogEnable = (GE_CMD_FOGENABLE << 24) | (int)fog;
		gstate.ditherEnable = (GE_CMD_DITHERENABLE << 24) | (int)dither;
		gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_UVSCALEOFFSET);
	}

	draw_engine_submit_imm(g->drawEngine, g->immPrim, g->immBuffer, g->immCount, cullMode, g->immFirstSent);
	g->immCount = 0;
	g->immFirstSent = true;

	if (changed)
	{
		draw_engine_flush(g->drawEngine);
		gstate.antiAliasEnable = (GE_CMD_ANTIALIASENABLE << 24) | (int)prevAntialias;
		gstate.shademodel = (GE_CMD_SHADEMODE << 24) | (int)prevShading;
		gstate.cullfaceEnable = (GE_CMD_CULLFACEENABLE << 24) | (int)prevCullEnable;
		gstate.textureMapEnable = (GE_CMD_TEXTUREMAPENABLE << 24) | (int)prevTexturing;
		gstate.fogEnable = (GE_CMD_FOGENABLE << 24) | (int)prevFog;
		gstate.ditherEnable = (GE_CMD_DITHERENABLE << 24) | (int)prevDither;
		gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_UVSCALEOFFSET);
	}
}

void gpu_exec_unknown(gpu_common_t *g, u32 op, u32 diff)
{
	/* Do nothing. We are confident that we have them all. */
}

void gpu_load_bone_matrix(gpu_common_t *g, u32 target)
{
	gstate_fast_load_bone_matrix(target);

	g->cyclesExecuted += 2 * 14; /* one to reset the counter, 12 to load the matrix, and a return. */
}

/* Older states have these. */
typedef struct DisplayList_v1
{
	int id;
	u32 startpc;
	u32 pc;
	u32 stall;
	enum DisplayListState state;
	enum SignalBehavior signal;
	int subIntrBase;
	u16 subIntrToken;
	DisplayListStackEntry stack[32];
	int stackptr;
	bool interrupted;
	u64 waitUntilTicks;
	bool interruptsEnabled;
	bool pendingInterrupt;
	bool started;
	size_t contextPtr;
	u32 offsetAddr;
	bool bboxResult;
} DisplayList_v1;

typedef struct DisplayList_v2
{
	int id;
	u32 startpc;
	u32 pc;
	u32 stall;
	enum DisplayListState state;
	enum SignalBehavior signal;
	int subIntrBase;
	u16 subIntrToken;
	DisplayListStackEntry stack[32];
	int stackptr;
	bool interrupted;
	u64 waitUntilTicks;
	bool interruptsEnabled;
	bool pendingInterrupt;
	bool started;
	u32 context;
	u32 offsetAddr;
	bool bboxResult;
} DisplayList_v2;

/* What a state calls the framebuffers that are there, and those that a load lost */
static void list_drawn(gpu_common_t *g)
{
	const framebuffer_manager_t *m = g->framebuffers;
	size_t there, i, j;

	RBUF_CLEAR(g->drawn);
	if (!m)
		return;
	there = RBUF_LEN(m->vfbs);
	RBUF_FIT(g->drawn, there + RBUF_LEN(m->lost));
	for (i = 0; i < there; i++)
	{
		const VirtualFramebuffer *vfb = m->vfbs[i];
		DrawnFramebuffer fb;

		fb.addr = vfb->fb_address;
		fb.stride = vfb->fb_stride;
		fb.format = vfb->fb_format;
		fb.displayed = (vfb->usageFlags & FB_USAGE_DISPLAYED_FRAMEBUFFER) != 0;
		fb.age = 0;
		RBUF_PUSH(g->drawn, fb);
	}
	for (j = 0; j < RBUF_LEN(m->lost); j++)
	{
		const LostFramebuffer *lost = &m->lost[j];
		DrawnFramebuffer fb;
		bool again = false;

		for (i = 0; i < there; i++)
		{
			if (g->drawn[i].addr == lost->addr)
			{
				g->drawn[i].displayed |= (s32)lost->displayed;
				again = true;
			}
		}
		if (again)
			continue;
		fb.addr = lost->addr;
		fb.stride = lost->stride;
		fb.format = lost->format;
		fb.displayed = lost->displayed;
		fb.age = lost->age;
		RBUF_PUSH(g->drawn, fb);
	}
}

static void lose_drawn(gpu_common_t *g)
{
	LostFramebuffer *lost = NULL;
	size_t i;

	if (!g->framebuffers)
		return;
	for (i = 0; i < RBUF_LEN(g->drawn); i++)
	{
		LostFramebuffer fb;

		fb.addr = g->drawn[i].addr;
		fb.stride = g->drawn[i].stride;
		fb.format = (GEBufferFormat)g->drawn[i].format;
		fb.displayed = g->drawn[i].displayed != 0;
		fb.age = g->drawn[i].age;
		RBUF_PUSH(lost, fb);
	}
	fbm_set_lost(g->framebuffers, lost, RBUF_LEN(lost));
	RBUF_FREE(lost);
}

static void do_state(gpu_common_t *g, PointerWrap *p)
{
	const int s = state_section(p, "GPUCommon", 1, 10);
	int currentID;
	u32 count, i;

	if (!s)
		return;

	count = state_count(p, (int)RBUF_LEN(g->dlQueue), sizeof(int));
	RBUF_RESIZE(g->dlQueue, count);
	for (i = 0; i < count; i++)
		STATE_DO(p, g->dlQueue[i]);
	if (s >= 4)
	{
		STATE_DO(p, g->dls);
	}
	else if (s >= 3)
	{
		const u32 *savedPtr32;
		bool hasPadding;
		/* This may have been saved with or without padding, depending on platform.
		 * We need to upconvert it to our consistently-padded struct. */

		state_do(p, &g->dls[0], DISPLAY_LIST_V3_SIZE);
		g->dls[0].padding = 0;

		if (state_failed(p) || state_remaining(p) < 8)
			return;
		savedPtr32 = (const u32 *)p->at;
		/* Here's the trick: the first member (id) is always the same as the index.
		 * The second member (startpc) is always an address, or 0, never 1.  So we can see the padding. */
		hasPadding = savedPtr32[1] == 1;
		if (hasPadding)
		{
			u32 padding;

			STATE_DO(p, padding);
		}

		for (i = 1; i < GPU_DISPLAY_LISTS; i++)
		{
			state_do(p, &g->dls[i], DISPLAY_LIST_V3_SIZE);
			g->dls[i].padding = 0;
			if (hasPadding)
			{
				u32 padding;

				STATE_DO(p, padding);
			}
		}
	}
	else if (s >= 2)
	{
		for (i = 0; i < GPU_DISPLAY_LISTS; i++)
		{
			DisplayList_v2 oldDL;

			STATE_DO(p, oldDL);
			/* Copy over everything except the last, new member (stackAddr.) */
			memcpy(&g->dls[i], &oldDL, sizeof(DisplayList_v2));
			g->dls[i].stackAddr = 0;
		}
	}
	else
	{
		/* Can only be in read mode here. */
		for (i = 0; i < GPU_DISPLAY_LISTS; i++)
		{
			DisplayList_v1 oldDL;

			STATE_DO(p, oldDL);
			/* On 32-bit, they're the same, on 64-bit oldDL is bigger. */
			memcpy(&g->dls[i], &oldDL, sizeof(DisplayList_v1));
			/* Fix the other fields.  Let's hope context wasn't important, it was a pointer. */
			g->dls[i].context = 0;
			g->dls[i].offsetAddr = oldDL.offsetAddr;
			g->dls[i].bboxResult = oldDL.bboxResult;
			g->dls[i].stackAddr = 0;
		}
	}
	if (s < 7 && state_loading(p))
	{
		/* We didn't use to mark a PAUSE signal as delivered, which sceGeContinue now goes by.
		 * Back then, a list was only PAUSED with that signal set once it had reached its FINISH,
		 * and if the interrupt for that is still to come, it'll take care of this. */
		for (i = 0; i < GPU_DISPLAY_LISTS; i++)
		{
			DisplayList *dl = &g->dls[i];

			if (dl->state == PSP_GE_DL_STATE_PAUSED && dl->signal == PSP_GE_SIGNAL_HANDLER_PAUSE && !dl->pendingInterrupt)
				dl->signal = PSP_GE_SIGNAL_HANDLER_SUSPEND;
		}
	}

	currentID = g->currentList ? (int)(g->currentList - g->dls) : 0;
	STATE_DO(p, currentID);
	if (s >= 9)
	{
		/* The game gets to see it: the id of the next list it enqueues. */
		STATE_DO(p, g->nextListID);
	}
	if (state_loading(p))
	{
		bool valid = currentID >= 0 && currentID < GPU_DISPLAY_LISTS;

		for (i = 0; i < RBUF_LEN(g->dlQueue); i++)
			valid = valid && g->dlQueue[i] >= 0 && g->dlQueue[i] < GPU_DISPLAY_LISTS;
		valid = valid && g->nextListID >= 0 && g->nextListID <= GPU_DISPLAY_LISTS;
		if (!valid)
		{
			ERROR_LOG(LOG_G3D, "Savestate has an invalid display list id");
			state_fail(p);
			return;
		}
		/* Before version 8 the video ranges weren't saved, and the ones before the load are no
		 * longer in memory. */
		RBUF_CLEAR(g->videos);
	}
	/* List 0 looks the same as no list here, but no list means an empty queue. */
	if (currentID == 0 && (!RBUF_LEN(g->dlQueue) || g->dlQueue[0] != 0))
		g->currentList = NULL;
	else
		g->currentList = &g->dls[currentID];
	STATE_DO(p, g->interruptRunning);
	STATE_DO(p, g->gpuState);
	STATE_DO(p, g->isbreak);
	STATE_DO(p, g->drawCompleteTicks);
	STATE_DO(p, g->busyTicks);

	if (s >= 5)
		STATE_DO(p, g->matrixVisible.all);
	if (s >= 6)
		STATE_DO(p, g->edramTranslation);
	/* Where video frames are: drawing from there costs GE time (gpu_fill_cycles()), so the
	 * display lists after a load take as long as they would have. Ages, not flip numbers, which
	 * count from the host session. */
	if (s >= 8)
	{
		count = (u32)RBUF_LEN(g->videos);
		STATE_DO(p, count);
		if (state_loading(p) && (count > 256 || (size_t)count * 12 > state_remaining(p)))
		{
			state_fail(p);
			return;
		}
		if (state_loading(p))
			RBUF_RESIZE(g->videos, count);
		for (i = 0; i < count; i++)
		{
			VideoInfo *info = &g->videos[i];
			s32 age = gpuStats.totals.numFlips - info->flips;

			STATE_DO(p, info->addr);
			STATE_DO(p, info->size);
			STATE_DO(p, age);
			info->flips = gpuStats.totals.numFlips - age;
		}
	}
	RBUF_CLEAR(g->drawn);
	if (s >= 10)
	{
		if (!state_loading(p))
			list_drawn(g);
		count = (u32)RBUF_LEN(g->drawn);
		STATE_DO(p, count);
		if (state_loading(p))
		{
			if (count > 256 || (size_t)count * sizeof(DrawnFramebuffer) > state_remaining(p))
			{
				state_fail(p);
				return;
			}
			RBUF_RESIZE(g->drawn, count);
		}
		if (count)
			state_do(p, g->drawn, count * sizeof(DrawnFramebuffer));
	}
	if (state_loading(p))
		lose_drawn(g);
	state_section_end(p, "GPUCommon");

	if (state_loading(p) && g->framebuffers)
	{
		texture_cache_clear(g->textureCache, true);
		gstate_c_dirty(DIRTY_TEXTURE_IMAGE);
		fbm_destroy_all(g->framebuffers);
	}
}

static void sync_end(gpu_common_t *g, int waitType, bool wokeThreads)
{
	if (waitType == GPU_SYNC_DRAW && wokeThreads)
	{
		int i;

		for (i = 0; i < GPU_DISPLAY_LISTS; ++i)
			if (g->dls[i].state == PSP_GE_DL_STATE_COMPLETED)
				g->dls[i].state = PSP_GE_DL_STATE_NONE;
	}
}

static void interrupt_end(gpu_common_t *g, int listid)
{
	DisplayList *dl;

	g->interruptRunning = false;
	g->isbreak = false;

	dl = &g->dls[listid];
	dl->pendingInterrupt = false;
	/* TODO: Unless the signal handler could change it? */
	if (dl->state == PSP_GE_DL_STATE_COMPLETED || dl->state == PSP_GE_DL_STATE_NONE)
	{
		if (dl->started && IsValidRange(dl->context, 512 * sizeof(u32)))
		{
			gstate_restore((u32 *)GetPointerWriteUnchecked(dl->context));
			reapply_state(g);
		}
		/* Make sure the list isn't still queued since it's now completed. */
		if (RBUF_LEN(g->dlQueue) && listid == g->dlQueue[0])
			pop_list(g);
		else
			queue_remove(g, listid);

		/* If that was the last list, threads in sceGeDrawSync are woken before the ones waiting for this list.
		 * Not for a list sceGeBreak(1) has reset though, that doesn't wake anyone. */
		if (!RBUF_LEN(g->dlQueue) && dl->state == PSP_GE_DL_STATE_COMPLETED)
		{
			bool wokeThreads = __GeTriggerWait(GPU_SYNC_DRAW, 1);

			sync_end(g, GPU_SYNC_DRAW, wokeThreads);
		}

		dl->waitUntilTicks = 0;
		__GeTriggerWait(GPU_SYNC_LIST, listid);
	}
}

static void memmove_at(u32 dest, u32 src, u32 size)
{
	memmove(GetPointerWriteOrException(dest), GetPointerOrException(src), size);
}

void gpu_block_transfer(gpu_common_t *g, u32 skipDrawReason)
{
	u32 srcBasePtr = gstate_transfer_src_address();
	u32 srcStride = gstate_transfer_src_stride();

	u32 dstBasePtr = gstate_transfer_dst_address();
	u32 dstStride = gstate_transfer_dst_stride();

	int srcX = gstate_transfer_src_x();
	int srcY = gstate_transfer_src_y();

	int dstX = gstate_transfer_dst_x();
	int dstY = gstate_transfer_dst_y();

	int width = gstate_transfer_width();
	int height = gstate_transfer_height();

	int bpp = gstate_transfer_bpp();
	uint32_t src;
	uint32_t dst;
	uint32_t srcSize;
	uint32_t dstSize;
	bool srcDstOverlap;
	bool srcValid;
	bool dstValid;
	bool srcWraps;
	bool dstWraps;

	DEBUG_LOG(LOG_G3D, "Block transfer: %08x/%x -> %08x/%x, %ix%ix%i (%i,%i)->(%i,%i)", srcBasePtr, srcStride, dstBasePtr, dstStride, width, height, bpp, srcX, srcY, dstX, dstY);
	gpuStats.perFrame.numBlockTransfers++;

	/* For VRAM, we wrap around when outside valid memory (mirrors still work.) */
	if ((srcBasePtr & 0x04800000) == 0x04800000)
		srcBasePtr &= ~0x00800000;
	if ((dstBasePtr & 0x04800000) == 0x04800000)
		dstBasePtr &= ~0x00800000;

	/* Use height less one to account for width, which can be greater or less than stride, and then add it on for the last line.
	 * NOTE: The sizes are only used for validity checks and memory info tracking. */
	src = srcBasePtr + (srcY * srcStride + srcX) * bpp;
	dst = dstBasePtr + (dstY * dstStride + dstX) * bpp;
	srcSize = ((height - 1) * srcStride) + width * bpp;
	dstSize = ((height - 1) * dstStride) + width * bpp;

	srcDstOverlap = src + srcSize > dst && dst + dstSize > src;
	srcValid = IsValidRange(src, srcSize);
	dstValid = IsValidRange(dst, dstSize);
	srcWraps = IsVRAMAddress(srcBasePtr) && !srcValid;
	dstWraps = IsVRAMAddress(dstBasePtr) && !dstValid;

	/* Tell the framebuffer manager to take action if possible. If it does the entire thing, let's just return. */
	if (!g->framebuffers || !fbm_block_transfer_before(g->framebuffers, dstBasePtr, dstStride, dstX, dstY, srcBasePtr, srcStride, srcX, srcY, width, height, bpp, skipDrawReason))
	{
		/* Do the copy! (Hm, if we detect a drawn video frame (see below) then we could maybe skip this?)
		 * Can use GetPointerUnchecked because we checked the addresses above. We could also avoid them
		 * entirely by walking a couple of pointers... */

		/* Simple case: just a straight copy, no overlap or wrapping. */
		if (srcStride == dstStride && (u32)width == srcStride && !srcDstOverlap && srcValid && dstValid)
		{
			u32 srcLineStartAddr = srcBasePtr + (srcY * srcStride + srcX) * bpp;
			u32 dstLineStartAddr = dstBasePtr + (dstY * dstStride + dstX) * bpp;
			u32 bytesToCopy = width * height * bpp;

			const u8 *srcp = GetPointerOrException(srcLineStartAddr);
			u8 *dstp = GetPointerWriteOrException(dstLineStartAddr);

			memcpy(dstp, srcp, bytesToCopy);
		}
		else if ((srcDstOverlap || srcWraps || dstWraps) && (srcValid || srcWraps) && (dstValid || dstWraps))
		{
			/* This path means we have either src/dst overlap, OR one or both of src and dst wrap.
			 * This should be uncommon so it's the slowest path. */
			u32 bytesToCopy = width * bpp;
			int y;

			for (y = 0; y < height; y++)
			{
				u32 srcLineStartAddr = srcBasePtr + ((y + srcY) * srcStride + srcX) * bpp;
				u32 dstLineStartAddr = dstBasePtr + ((y + dstY) * dstStride + dstX) * bpp;
				bool srcLineWrap;
				bool dstLineWrap;
				/* If we already passed a wrap, we can use the quicker path. */
				if ((srcLineStartAddr & 0x04800000) == 0x04800000)
					srcLineStartAddr &= ~0x00800000;
				if ((dstLineStartAddr & 0x04800000) == 0x04800000)
					dstLineStartAddr &= ~0x00800000;
				/* These flags mean there's a wrap inside this line. */
				srcLineWrap = !IsValidRange(srcLineStartAddr, bytesToCopy);
				dstLineWrap = !IsValidRange(dstLineStartAddr, bytesToCopy);

				if (!srcLineWrap && !dstLineWrap)
				{
					const u8 *srcp = GetPointerOrException(srcLineStartAddr);
					u8 *dstp = GetPointerWriteOrException(dstLineStartAddr);
					u32 i;

					for (i = 0; i < bytesToCopy; i += 64)
					{
						u32 chunk = i + 64 > bytesToCopy ? bytesToCopy - i : 64;

						memmove(dstp + i, srcp + i, chunk);
					}
				}
				else
				{
					/* We can wrap at any point, so along with overlap this gets a bit complicated.
					 * We're just going to do this the slow and easy way. */
					u32 srcLinePos = srcLineStartAddr;
					u32 dstLinePos = dstLineStartAddr;
					u32 i;

					for (i = 0; i < bytesToCopy; i += 64)
					{
						u32 chunk = i + 64 > bytesToCopy ? bytesToCopy - i : 64;
						u32 srcValid = ClampValidSizeAt(srcLinePos, chunk);
						u32 dstValid = ClampValidSizeAt(dstLinePos, chunk);

						/* First chunk, for which both are valid. */
						u32 bothSize = MIN(srcValid, dstValid);
						u32 exclusiveSize;
						u32 wrappedSize;

						if (bothSize != 0)
							memmove_at(dstLinePos, srcLinePos, bothSize);

						/* Now, whichever side has more valid (or the rest, if only one side must wrap.) */
						exclusiveSize = MAX(srcValid, dstValid) - bothSize;
						if (exclusiveSize != 0 && srcValid >= dstValid)
							memmove_at(PSP_GetVidMemBase(), srcLineStartAddr + bothSize, exclusiveSize);
						else if (exclusiveSize != 0 && srcValid < dstValid)
							memmove_at(dstLineStartAddr + bothSize, PSP_GetVidMemBase(), exclusiveSize);

						/* Finally, if both src and dst wrapped, that portion. */
						wrappedSize = chunk - bothSize - exclusiveSize;
						if (wrappedSize != 0 && srcValid >= dstValid)
							memmove_at(PSP_GetVidMemBase() + exclusiveSize, PSP_GetVidMemBase(), wrappedSize);
						else if (wrappedSize != 0 && srcValid < dstValid)
							memmove_at(PSP_GetVidMemBase(), PSP_GetVidMemBase() + exclusiveSize, wrappedSize);

						srcLinePos += chunk;
						dstLinePos += chunk;
						if ((srcLinePos & 0x04800000) == 0x04800000)
							srcLinePos &= ~0x00800000;
						if ((dstLinePos & 0x04800000) == 0x04800000)
							dstLinePos &= ~0x00800000;
					}
				}
			}
		}
		else if (srcValid && dstValid)
		{
			u32 bytesToCopy = width * bpp;
			int y;

			for (y = 0; y < height; y++)
			{
				u32 srcLineStartAddr = srcBasePtr + ((y + srcY) * srcStride + srcX) * bpp;
				u32 dstLineStartAddr = dstBasePtr + ((y + dstY) * dstStride + dstX) * bpp;

				const u8 *srcp = GetPointerOrException(srcLineStartAddr);
				u8 *dstp = GetPointerWriteOrException(dstLineStartAddr);

				memcpy(dstp, srcp, bytesToCopy);
			}
		}
		else
		{
			/* This seems to cause the GE to require a break/reset on a PSP.
			 * TODO: Handle that and figure out which bytes are still copied? */
			ERROR_LOG_ONCE(invalidtransfer, LOG_G3D, "Block transfer invalid: %08x/%x -> %08x/%x, %ix%ix%i (%i,%i)->(%i,%i)", srcBasePtr, srcStride, dstBasePtr, dstStride, width, height, bpp, srcX, srcY, dstX, dstY);
		}

		if (g->framebuffers)
		{
			/* Fixes Gran Turismo's funky text issue, since it overwrites the current texture. */
			texture_cache_invalidate(g->textureCache, dstBasePtr + (dstY * dstStride + dstX) * bpp, height * dstStride * bpp, GPU_INVALIDATE_HINT);
			fbm_block_transfer_after(g->framebuffers, dstBasePtr, dstStride, dstX, dstY, srcBasePtr, srcStride, srcX, srcY, width, height, bpp, skipDrawReason);
		}
	}

	/* TODO: Correct timing appears to be 1.9, but erring a bit low since some of our other timing is inaccurate. */
	g->cyclesExecuted += ((height * width * bpp) * 16) / 10;
}

/* A block copy of a video frame is still a video frame, and games do move them around: Dragon Ball
 * Z - Shin Budokai: Another Road colour-converts into RAM, sceDmacMemcpy's the result into VRAM and
 * textures from there, never sampling the converted buffer itself. Without carrying the status
 * across the copy, what we actually sample looks like an ordinary texture that happens to have new
 * contents every frame, so we hash it, miss, and rebuild it - forever. */
static void notify_video_copy(gpu_common_t *g, u32 dest, u32 src, int size)
{
	if (size > 0 && is_video(g, src))
		note_video(g, dest, (u32)size);
}

static void invalidate(gpu_common_t *g, u32 address, int size, GPUInvalidationType type)
{
	if (g->ops->invalidate)
		g->ops->invalidate(g, address, size, type);
}

static bool write_video(gpu_common_t *g, u32 address, int stride, int width, int height, DrawTexture *texture)
{
	static bool reported = false;

	if (!g->framebuffers || !fbm_write_video(g->framebuffers, address, stride, width, height, texture))
		return false;
	if (!reported)
	{
		INFO_LOG(LOG_ME, "GPU-backed video buffer active (%dx%d, stride %d)", width, height, stride);
		reported = true;
	}
	note_video(g, address, (u32)stride * height * 4);
	invalidate(g, address, stride * height * 4, GPU_INVALIDATE_HINT);
	return true;
}

static void wrote_pixels(gpu_common_t *g, u32 addr, int size, int frameWidth, GEBufferFormat format)
{
	note_video(g, addr, (u32)size);
	if (g->framebuffers && IsVRAMAddress(addr))
		fbm_wrote_pixels(g->framebuffers, addr, size, frameWidth, format);
	invalidate(g, addr, size, GPU_INVALIDATE_SAFE);
}

void gpu_update_matrix_products(void)
{
	/* We clean the dirty flags at the end. */

	/* Compute any dirty product matrices. */
	if (gstate_c_is_dirty(DIRTY_VIEW_PROJ_MATRIX))
		matrix_mul_43_44(gstate_c.viewproj, gstate.viewMatrix, gstate.projMatrix);

	if (gstate_c_is_dirty(DIRTY_WORLD_VIEW_PROJ_MATRIX))
		matrix_mul_43_44(gstate_c.worldviewproj, gstate.worldMatrix, gstate_c.viewproj);

	if (gstate_c_is_dirty(DIRTY_CULL_MATRIX))
	{
		/* Modify the transform matrix to take the viewport into account before culling. This is not necessary
		 * for most games, but there are games that rely on outside-viewport draws (such as Dante's Inferno)'s post
		 * processing effects, and we don't want to cull those.
		 * Potentially we should cache this transform matrix too, but hopefully this is not a bottleneck.
		 * I guess we could also do this directly when computing worldviewproj... */

		const float vpXCenter = gstate_viewport_x_center();
		const float vpYCenter = gstate_viewport_y_center();
		const float vpXScale = gstate_viewport_x_scale();
		const float vpYScale = gstate_viewport_y_scale();
		const int scissorX2 = gstate_scissor_x2();
		const int scissorY2 = gstate_scissor_y2();
		float absZScale;
		float zCenter;
		float zMin;
		float frontPlane;

		/* Check for weird scaling that can make graphics extend beyond the viewport.
		 * NOTE: These checks are not bullet proof. */
		if (vpXCenter != 2048.0f || vpYCenter != 2048.0f || vpXScale < ((scissorX2 + 1) >> 1) || fabsf(vpYScale) < ((scissorY2 + 1) >> 1))
		{
			/* Note that the PSP does not clip against the viewport.
			 * Region1 (rate) is used as an X1/Y1 here, matching PSP behavior. ??? */
			const float minX = gstate_offset_x() + MAX(gstate_region_x1(), gstate_scissor_x1());
			const float minY = gstate_offset_y() + MAX(gstate_region_y1(), gstate_scissor_y1());
			const float maxX = gstate_offset_x() + MIN(gstate_region_x2(), gstate_scissor_x2());
			const float maxY = gstate_offset_y() + MIN(gstate_region_y2(), gstate_scissor_y2());

			/* Now let's apply the viewport to our scissor/region + offset range. */
			const float inverseX = 1.0f / vpXScale;
			const float inverseY = 1.0f / vpYScale;
			const float left = (minX - vpXCenter) * inverseX;
			const float top = (minY - vpYCenter) * inverseY;
			const float right = (maxX - vpXCenter) * inverseX;
			const float bottom = (maxY - vpYCenter) * inverseY;
			const float invWidth = 1.0f / (right - left);
			const float invHeight = 1.0f / (bottom - top);

			/* Scale to the viewport's size, and offset to its center. */
			float applyViewport[16];

			memset(applyViewport, 0, sizeof(applyViewport));
			applyViewport[0] = 2.0f * invWidth;
			applyViewport[5] = 2.0f * invHeight;
			applyViewport[10] = 1.0f;
			applyViewport[12] = -(right + left) * invWidth;
			applyViewport[13] = -(bottom + top) * invHeight;
			applyViewport[15] = 1.0f;

			/* TODO: Optimize. It's possible to scale/offset a matrix in a quicker way. */
			matrix_mul_44(gstate_c.cullMatrix, gstate_c.worldviewproj, applyViewport);
		}
		else
		{
			/* No funny business, just use worldviewproj for culling. */
			memcpy(gstate_c.cullMatrix, gstate_c.worldviewproj, sizeof(float) * 16);
		}

		/* Now, check the Z range. If the viewport matches the limits of Z, we can avoid the need to do near clipping in many cases
		 * since the host hardware will take care of it automatically. */
		absZScale = fabsf(gstate_viewport_z_scale());
		zCenter = gstate_viewport_z_center();
		zMin = gstate_depth_range_min();
		frontPlane = zCenter - absZScale;
		if (frontPlane == zMin || frontPlane == zMin + 1.0f)
			gstate_c.viewportNearPlaneMatchesOutput = true;
	}
	/* It's just a bit operation, cheaper to clean all three together. */
	gstate_c_clean(DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_VIEW_PROJ_MATRIX | DIRTY_CULL_MATRIX);
}

bool gpu_memory_copy(u32 dest, u32 src, int size)
{
	return gpu->ops->memory_copy(gpu, dest, src, size, GPU_COPY_NONE);
}

bool gpu_memory_set(u32 dest, u8 value, int size)
{
	return gpu->ops->memory_set(gpu, dest, value, size);
}

void gpu_read_back(u32 address, int size)
{
	gpu->ops->read_back(gpu, address, size);
}

void gpu_copy_onto_itself(u32 address, int size, bool depth)
{
	gpu->ops->memory_copy(gpu, address, address, size, GPU_COPY_FORCE_DST_MATCH_MEM | (depth ? GPU_COPY_DEPTH_REQUESTED : GPU_COPY_DISALLOW_CREATE_VFB));
}

void gpu_write_color(u32 address, int size)
{
	gpu->ops->write_color(gpu, address, size);
}

void gpu_write_stencil(u32 address, int size)
{
	if (gpu->framebuffers && fbm_may_intersect(gpu->framebuffers, address))
		fbm_write_stencil(gpu->framebuffers, address, WRITE_STENCIL_IGNORE_ALPHA);
}

void gpu_flush(void)
{
	draw_engine_flush(gpu->drawEngine);
}

void gpu_flush_pending(void)
{
	if (gpu && gpu->ops->flush_pending)
		gpu->ops->flush_pending(gpu);
}

void gpu_memory_written(u32 address, int size)
{
	invalidate(gpu, address, size, GPU_INVALIDATE_SAFE);
}

void gpu_texture_rewritten(u32 address, int size)
{
	invalidate(gpu, address, size, GPU_INVALIDATE_FORCE);
}

void gpu_notify_video_copy(u32 dest, u32 src, int size)
{
	notify_video_copy(gpu, dest, src, size);
}

void gpu_wrote_pixels(u32 dest, int size, int stride, int format)
{
	wrote_pixels(gpu, dest, size, stride, (GEBufferFormat)format);
}

void gpu_memory_changed(u32 address, int size)
{
	invalidate(gpu, address, size, GPU_INVALIDATE_HINT);
}

void gpu_all_memory_changed(void)
{
	invalidate(gpu, 0, -1, GPU_INVALIDATE_ALL);
}

void gpu_reinitialize(void)
{
	if (gpu)
		reinitialize(gpu);
}

void gpu_run_own_list(u32 list, u32 end, u32 args)
{
	gpu->interruptsEnabled = false;
	hle_push_call("sceGe_user", "sceGeListEnQueue");
	sceGeListEnQueue(list, end, -1, args);
	gpu->interruptsEnabled = true;
}

u32 gpu_replay_enqueue(u32 list, u32 stall, bool *run)
{
	u32 id;

	gpu->interruptsEnabled = false;
	id = enqueue_list(gpu, list, stall, -1, NULL, false, run);
	gpu->interruptsEnabled = true;
	return id;
}

void gpu_replay_update_stall(u32 list, u32 stall, bool *run)
{
	update_stall(gpu, (int)list, stall, run);
}

s64 gpu_list_ticks(u32 list)
{
	return list < GPU_DISPLAY_LISTS ? (s64)gpu->dls[list].waitUntilTicks : -1;
}

DisplayList *gpu_list(int list)
{
	return &gpu->dls[list];
}

u32 gpu_list_enqueue(u32 list, u32 stall, int sub_intr_base, const struct PspGeListArgs *args, bool head)
{
	bool run;
	const u32 id = enqueue_list(gpu, list, stall, sub_intr_base, args, head, &run);

	if (run)
		process_lists(gpu);
	return id;
}

u32 gpu_list_dequeue(int list)
{
	return dequeue_list(gpu, list);
}

u32 gpu_list_update_stall(int list, u32 stall)
{
	bool run;
	const u32 result = update_stall(gpu, list, stall, &run);

	if (run)
		process_lists(gpu);
	return result;
}

int gpu_list_sync(int list, int mode)
{
	return list_sync(gpu, list, mode);
}

u32 gpu_draw_sync(int mode)
{
	return draw_sync(gpu, mode);
}

void gpu_synced(void)
{
	gstate_c.textureSyncTimeDomain++;
}

u32 gpu_continue(void)
{
	bool run;
	const u32 result = continue_list(gpu, &run);

	if (run)
		process_lists(gpu);
	return result;
}

u32 gpu_break(int mode)
{
	return break_lists(gpu, mode);
}

void gpu_interrupt_start(int list)
{
	gpu->interruptRunning = true;
}

void gpu_interrupt_end(int list)
{
	interrupt_end(gpu, list);
}

void gpu_sync_end(int type, int list, bool woke_threads)
{
	sync_end(gpu, type, woke_threads);
}

void gpu_waiters_done(void)
{
	gpu_synced();
	gpuStats.perFrame.numGEInterrupts++;
}

bool gpu_busy(void)
{
	return busy_drawing(gpu);
}

void gpu_save_context(u32 *context)
{
	gstate_save(context);
}

void gpu_restore_context(const u32 *context)
{
	if (context)
		gstate_restore(context);
	reapply_state(gpu);
}

bool gpu_get_matrix(int type, u32 *matrix)
{
	return get_matrix(gpu, type, matrix, 0);
}

bool gpu_get_matrix_commands(int type, u32 *matrix, u32 command)
{
	return gpu && get_matrix(gpu, type, matrix, command);
}

void gpu_reset_matrices(void)
{
	if (gpu)
		reset_matrices(gpu);
}

u32 gpu_get_command(int cmd)
{
	return gstate.cmdmem[cmd];
}

int gpu_get_stack(int index, u32 stack)
{
	return get_stack(gpu, index, stack);
}

u32 gpu_set_address_translation(u32 value)
{
	const u32 before = gpu->edramTranslation;

	gpu->edramTranslation = value;
	return before;
}

void gpu_show_framebuffer(u32 address, int stride, int format)
{
	gpu->ops->set_display(gpu, address, stride, (GEBufferFormat)format);
}

bool gpu_framebuffer_dirty(void)
{
	return gpu->ops->framebuffer_dirty(gpu, false);
}

bool gpu_framebuffer_really_dirty(void)
{
	return gpu->ops->framebuffer_dirty(gpu, true);
}

void gpu_finish_drawing(void)
{
	if (gpu->ops->finish_deferred)
		gpu->ops->finish_deferred(gpu);
}

bool gpu_draws_to_output(void)
{
	return gpu->framebuffers && !gpu->framebuffers->useBufferedRendering;
}

bool gpu_picture_done(void)
{
	return gpu->curFramebufferDirty;
}

void gpu_set_framebuffer_dirty(bool dirty)
{
	gpu->curFramebufferDirty = dirty;
}

void gpu_count_flip(void)
{
	gpuStats.totals.numFlips++;
}

void gpu_skip_frame(bool skip)
{
	framebuffer_manager_t *framebuffers;

	if (skip)
	{
		gstate_c.skipDrawReason |= SKIPDRAW_SKIPFRAME;
		return;
	}
	gstate_c.skipDrawReason &= ~SKIPDRAW_SKIPFRAME;

	/* NOTE!! It can happen that if we just toggled frameskip (especially auto), we are still in a state
	 * where we don't have a framebuffer bound, from the last frame. But framebuffermanager still might think
	 * that we're in non-buffered mode. */
	framebuffers = gpu->framebuffers;
	if (framebuffers && !framebuffers->useBufferedRendering && !g_Config.bSkipBufferEffects)
	{
		framebuffers->useBufferedRendering = true;
		gstate_c.skipDrawReason &= ~SKIPDRAW_NON_DISPLAYED_FB;
	}
}

void gpu_psp_frame(void)
{
	psp_frame(gpu);
}

void gpu_state_do_state(PointerWrap *p)
{
	STATE_DO(p, gstate);
	gstate_c_do_state(p);
}

void gpu_do_state(PointerWrap *p)
{
	do_state(gpu, p);
}

int gpu_flip_count(void)
{
	return gpuStats.totals.numFlips;
}

bool gpu_is_video(u32 address)
{
	return gpu && is_video(gpu, address);
}

int gpu_video_count(void)
{
	return gpu ? (int)RBUF_LEN(gpu->videos) : 0;
}

/* The draw context decoded video may stay on as a texture: a hardware renderer's only. The
 * software renderer reads every texel from RAM, on its worker threads too, where a page left
 * to the GPU can't be filled. */
static DrawContext *video_draw(const gpu_common_t *g)
{
	return g->framebuffers ? g->draw : NULL;
}

bool gpu_video_supported(void)
{
	DrawContext *draw = gpu ? video_draw(gpu) : NULL;

	return draw && draw_video_import_supported(draw);
}

gpu_video_t *gpu_video_import(const struct video_hw_frame *frame)
{
	return (gpu_video_t *)draw_video_import_frame(video_draw(gpu), frame);
}

void gpu_video_add_ref(gpu_video_t *video)
{
	draw_addref((DrawTexture *)video);
}

void gpu_video_release(gpu_video_t *video)
{
	draw_release((DrawTexture *)video);
}

bool gpu_video_read(gpu_video_t *video, u8 *pixels, int stride)
{
	DrawContext *draw = gpu ? gpu->draw : NULL;

	return draw && draw_video_read(draw, (DrawTexture *)video, pixels, stride);
}

bool gpu_video_read_planes(gpu_video_t *video, u8 *pixels, int stride)
{
	DrawContext *draw = gpu ? gpu->draw : NULL;
	bool temporaryFrame;
	bool copied;

	if (!draw)
		return false;
	temporaryFrame = draw_video_begin_access(draw);
	copied = draw_video_read_planes(draw, (DrawTexture *)video, pixels, stride);
	draw_invalidate(draw);
	fbm_rebind(gpu->framebuffers, "Tiled video CPU access");
	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
	draw_video_end_access(draw, temporaryFrame);
	if (copied)
		++gpuStats.perFrame.numVideoReadbacks;
	return copied;
}

bool gpu_video_write(gpu_video_t *video, u32 address, int stride, int width, int height)
{
	return gpu && write_video(gpu, address, stride, width, height, (DrawTexture *)video);
}

bool gpu_video_close_decoder(void (*close)(void *), void *decoder)
{
	DrawContext *draw = gpu ? gpu->draw : NULL;

	return draw && draw_video_defer_close(draw, close, decoder);
}

void gpu_process_lists(void)
{
	process_lists(gpu);
}
