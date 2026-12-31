/* Copyright (c) 2015- PPSSPP Project.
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

#include <string.h>
#include <boolean.h>
#include <retro_inline.h>

#include "GPU/ge_constants.h"

#ifdef __cplusplus
extern "C" {
#endif

/* PSP rasterization has two outputs, color and depth. Stencil is packed
 * into the alpha channel of color (if exists), so possibly RASTER_COLOR
 * should be named RASTER_COLOR_STENCIL but it gets kinda hard to read. */
GE_ENUM(RasterChannel, uint8_t) {
	RASTER_COLOR = 0,
	RASTER_DEPTH = 1
};

enum SkipDrawReasonFlags {
	SKIPDRAW_SKIPFRAME = 1,
	SKIPDRAW_NON_DISPLAYED_FB = 2, /* Skip drawing to FBO:s that have not been displayed. */
	SKIPDRAW_BAD_FB_TEXTURE = 4,
	SKIPDRAW_WINDOW_MINIMIZED = 8 /* Don't draw when the host window is minimized. */
};

typedef enum ShaderDepalMode {
	SHADER_DEPAL_OFF = 0,
	SHADER_DEPAL_NORMAL = 1,
	SHADER_DEPAL_SMOOTHED = 2,
	SHADER_DEPAL_CLUT8_8888 = 3 /* Read 8888 framebuffer as 8-bit CLUT. */
} ShaderDepalMode;

/* Global GPU-related utility functions.
 * Nothing directly Ge-related in here. */

/* PSP uses a curious 24-bit float - it's the top 24 bits of a regular IEEE754 32-bit float.
 * This is used for light positions, transform matrices, you name it. */
static INLINE float getFloat24(unsigned int data)
{
	float f;

	data <<= 8;
	memcpy(&f, &data, 4);
	return f;
}

/* in case we ever want to generate PSP display lists... */
static INLINE unsigned int toFloat24(float f)
{
	unsigned int i;
	memcpy(&i, &f, 4);
	return i >> 8;
}

/* TODO: Possibly use macros to disable expensive parts of stats tracking in release builds. */
typedef struct GPUStatsPerFrame {
	int numEnqueue;
	int numUpdateStall;
	int numDrawSyncs;
	int numListSyncs;
	int numGEInterrupts;
	int numDrawCalls;
	int numVertexDecodes;
	int numCulledDraws;
	int numFlushes;
	int numSoftTransformedDraws;
	int numSoftClippedTriangles;
	int numBBOXJumps;
	int numVertsSubmitted;
	int numVertsDecoded;
	int numVertsDrawn;
	int numTextureInvalidations;
	int numTexturesChanged;
	int numTextureInvalidationsByFramebuffer;
	int numTexturesHashed;
	int numTextureDataBytesHashed;
	int numCachedCurves;
	int numTexturesDecoded;
	int numVideoTextures;
	int numVideoSurfaceWrites;
	int numVideoReadbacks;
	int numVideoCpuUpdates;
	int numFramebufferEvaluations;
	int numFBOsCreated;
	int numBlockingReadbacks;
	int numReadbacks;
	int numUploads;
	int numCachedUploads;
	int numDepal;
	int numClears;
	int numDepthCopies;
	int numReinterpretCopies;
	int numColorCopies;
	int numCopiesForShaderBlend;
	int numCopiesForSelfTex;
	int numBlockTransfers;
	int numReplacerTrackedTex;
	int numCachedReplacedTextures;
	int numClutTextures;
	int vertexGPUCycles;
	int otherGPUCycles;
	int numDepthRasterPrims;
	int numDepthRasterEarlySize;
	int numDepthRasterNoPixels;
	int numDepthRasterTooSmall;
	int numDepthRasterZCulled;
	int numDepthEarlyBoxCulled;
} GPUStatsPerFrame;

typedef struct GPUStatsTotals {
	/* Flip count. Doesn't really belong here. */
	int numFlips;
} GPUStatsTotals;

typedef struct GPUStatistics {
	GPUStatsPerFrame perFrame;
	GPUStatsTotals totals;
} GPUStatistics;

typedef enum GPUInvalidationType {
	GPU_INVALIDATE_ALL,     /* all memory. Not considered highly */
	GPU_INVALIDATE_HINT,    /* Some may have changed. */
	GPU_INVALIDATE_SAFE,    /* It has. */
	GPU_INVALIDATE_FORCE    /* It has, but a hash may not show it. */
} GPUInvalidationType;

/* Of fbm_write_stencil() */
enum {
	WRITE_STENCIL_IS_ZERO = 1,
	WRITE_STENCIL_IGNORE_ALPHA = 2
};

/* Of copies in memory that may concern framebuffers */
enum {
	GPU_COPY_NONE = 0,
	GPU_COPY_FORCE_SRC_MATCH_MEM = 1,
	GPU_COPY_FORCE_DST_MATCH_MEM = 2,
	GPU_COPY_MEMSET = 4,             /* The source is the destination, and GPU_COPY_FORCE_SRC_MATCH_MEM is implied. */
	GPU_COPY_DEPTH_REQUESTED = 8,
	GPU_COPY_DISALLOW_CREATE_VFB = 16
};

extern GPUStatistics gpuStats;
const char *RasterChannelToString(RasterChannel channel);

#ifdef __cplusplus
}

class GPUCommon;
class GraphicsContext;

extern GPUCommon *gpu;
/* The frontend's, that gpu_start() makes it for. */
extern GraphicsContext *gpu_context;
#endif
