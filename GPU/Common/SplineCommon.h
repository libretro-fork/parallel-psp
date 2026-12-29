/* Copyright (c) 2012- PPSSPP Project. */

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

#pragma once

/* Bezier and spline patches, as the vertices and indices of what they're drawn with */

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "GPU/Common/TransformCommon.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/ge_constants.h"

typedef struct curve_t
{
	/* Bezier if not */
	bool spline;
	/* Evaluate as the GE does, bit exact but slower (the software renderer). */
	bool ge_exact;
	bool patch_facing;
	GEPatchPrimType prim;
	int tess_u, tess_v;
	int num_points_u, num_points_v;
	int num_patches_u, num_patches_v;
	/* Of a spline: 1 if it's open at its start, 2 at its end */
	int type_u, type_v;
} curve_t;

typedef struct curve_output_t
{
	SimpleVertex *vertices;
	u16 *indices;
	/* Of indices */
	int count;
} curve_output_t;

typedef struct curve_cache_t curve_cache_t;

/* What curve_tessellate() takes of memory for as many control points */
#define CURVE_SCRATCH_SIZE(points) ((points) * 3 * 16)

#ifdef __cplusplus
extern "C" {
#endif

/* From the GE's state, and the BEZIER or SPLINE command */
void curve_init(curve_t *curve, u32 op, bool spline);
/* The division as it's set in the options, and less of it until there is room */
void curve_fit(curve_t *curve, int max_vertices);

/* scratch is aligned to 16 bytes. Without memory for the weights, there is no output. */
void curve_tessellate(curve_output_t *output, const curve_t *curve, u32 vertType, const SimpleVertex *const *points, void *scratch);

/* From control points in memory to output, which has room for max_vertices and comes from the cache if it's there:
 * then it's valid until the next call. cache is NULL for none, or where it's kept. Returns the vertex type of the output. */
u32 curve_build(curve_output_t *output, curve_t *curve, curve_cache_t **cache, u8 *scratch, size_t scratch_size, int max_vertices, const void *control_points, const void *indices, const VertexDecoder *dec, u32 vertType);

void curve_cache_free(curve_cache_t *cache);
/* What tessellating keeps between curves */
void curve_free_shared(void);

#ifdef __cplusplus
}
#endif
