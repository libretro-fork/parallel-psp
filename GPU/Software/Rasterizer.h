/* Copyright (c) 2013- PPSSPP Project.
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

#include "GPU/Software/DrawPixel.h"
#include "GPU/Software/FuncId.h"
#include "GPU/Software/Sampler.h"
#include "GPU/Software/SoftVertex.h"

#ifdef __cplusplus
extern "C" {
#endif

/* RasterizerState's flags: what the vertices and the palette have, and what it was optimized for */
#define RAST_VERTEX_NON_FULL_WHITE 0x1
#define RAST_VERTEX_ALPHA_NON_ZERO 0x2
#define RAST_VERTEX_ALPHA_NON_FULL 0x4
#define RAST_VERTEX_HAS_FOG 0x8

#define RAST_CLUT_ALPHA_CHECKED 0x10
#define RAST_CLUT_ALPHA_NON_FULL 0x20
#define RAST_CLUT_ALPHA_NON_ZERO 0x40

#define RAST_VERTEX_FLAT_RESET (RAST_VERTEX_NON_FULL_WHITE | RAST_VERTEX_ALPHA_NON_FULL | RAST_VERTEX_ALPHA_NON_ZERO | RAST_VERTEX_HAS_FOG)

#define RAST_OPTIMIZED 0x10000
#define RAST_OPTIMIZED_BLEND_SRC 0x20000
#define RAST_OPTIMIZED_BLEND_DST 0x40000
#define RAST_OPTIMIZED_BLEND_OFF 0x80000
#define RAST_OPTIMIZED_TEXREPLACE 0x100000
#define RAST_OPTIMIZED_FOG_OFF 0x200000
#define RAST_OPTIMIZED_ALPHATEST_OFF_NE 0x400000
#define RAST_OPTIMIZED_ALPHATEST_OFF_GT 0x800000
#define RAST_OPTIMIZED_ALPHATEST_ON 0x1000000

/* Anything that changes the actual pixel or sampler func. */
#define RAST_OPTIMIZED_PIXELID (RAST_OPTIMIZED_BLEND_SRC | RAST_OPTIMIZED_BLEND_DST | RAST_OPTIMIZED_BLEND_OFF | RAST_OPTIMIZED_FOG_OFF \
		| RAST_OPTIMIZED_ALPHATEST_OFF_NE | RAST_OPTIMIZED_ALPHATEST_OFF_GT | RAST_OPTIMIZED_ALPHATEST_ON)
#define RAST_OPTIMIZED_SAMPLERID RAST_OPTIMIZED_TEXREPLACE

#define RAST_INVALID 0x7FFFFFFF

typedef struct RasterizerState
{
	PixelFuncID pixelID;
	SamplerID samplerID;
	pixel_func_t drawPixel;
	sample_func_t linear;
	sample_func_t nearest;
	u32 texaddr[8];
	u16 texbufw[8];
	const u8 *texptr[8];
	float textureLodSlope;
	u32 flags;
	u32 lastFlags;

	int texLevelOffset;
	u8 maxTexLevel;
	/* GETexLevelMode */
	u8 texLevelMode;
	bool enableTextures;
	bool shadeGouraud;
	bool throughMode;
	bool mipFilt;
	bool minFilt;
	bool magFilt;
	bool antialiasLines;
	bool textureProj;
} RasterizerState;

/* In screen coordinates, inclusive */
typedef struct BinCoords
{
	int x1;
	int y1;
	int x2;
	int y2;
} BinCoords;

void compute_rasterizer_state(RasterizerState *state, void *binner);
/* What a primitive's vertices add to the flags of the state it is drawn with. Writes nothing: the
 * drawing threads may be reading the state. */
u32 vertex_flags_point(const VertexData *v0);
u32 vertex_flags_line(const RasterizerState *state, const VertexData *v0, const VertexData *v1);
u32 vertex_flags_rect(const VertexData *v0, const VertexData *v1);
u32 vertex_flags_triangle(const RasterizerState *state, const VertexData *v0, const VertexData *v1, const VertexData *v2);
void optimize_raster_state(RasterizerState *state);

/* Draws a triangle if its vertices are specified in counter-clockwise order */
void draw_triangle(const VertexData *v0, const VertexData *v1, const VertexData *v2, const BinCoords *range, const RasterizerState *state);
void draw_rectangle(const VertexData *v0, const VertexData *v1, const BinCoords *range, const RasterizerState *state);
void draw_point(const VertexData *v0, const RasterizerState *state);
void draw_line(const VertexData *v0, const VertexData *v1, const BinCoords *range, const RasterizerState *state);
void clear_rectangle(const VertexData *v0, const VertexData *v1, const BinCoords *range, const RasterizerState *state);

#ifdef __cplusplus
}
#endif
