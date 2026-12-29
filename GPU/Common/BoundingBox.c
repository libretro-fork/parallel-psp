/* Copyright (c) 2013- PPSSPP Project. */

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

#include <float.h>
#include <math.h>
#include <string.h>
#include <retro_miscellaneous.h>

#include "Common/Math/simd.h"
#include "Core/CompatFlags.h"
#include "GPU/GPUState.h"
#include "GPU/Common/BoundingBox.h"
#include "GPU/Common/SoftwareTransformCommon.h"

/* The scratch memory: corners (SimpleVertex), then positions, then decoded vertices */
#define SCRATCH_VERTS (64 * 1024)
#define SCRATCH_DECODED (128 * 1024)

static INLINE void read_position(float *dest, const u8 *src, u32 posFmt)
{
	int i;

	switch (posFmt)
	{
	case GE_VTYPE_POS_8BIT:
		for (i = 0; i < 3; i++)
			dest[i] = ((const s8 *)src)[i] * (1.0f / 128.0f);
		break;
	case GE_VTYPE_POS_16BIT:
		for (i = 0; i < 3; i++)
			dest[i] = ((const s16 *)src)[i] * (1.0f / 32768.0f);
		break;
	default:
		memcpy(dest, src, 3 * sizeof(float));
		break;
	}
}

/* BBOX games:
 * - Outrun 2006
 * - Tekken 6  (FLOAT only)
 * - Smash Court Tennis 3 (All formats)
 * - Need for Speed Carbon */
bool bbox_visible(u8 *scratch, const void *vdata, const void *inds, int count, const VertexDecoder *dec, u32 vertType)
{
	const u32 posFmt   = vertType & GE_VTYPE_POS_MASK;
	float *verts       = (float *)(scratch + SCRATCH_VERTS);
	const float *pos   = verts;
	/* Unclear why the top/left is off by a pixel. */
	const int left     = (int)(gstate_offset_x() + MAX(gstate_region_x1(), gstate_scissor_x1()) - 1);
	const int top      = (int)(gstate_offset_y() + MAX(gstate_region_y1(), gstate_scissor_y1()) - 1);
	const int right    = (int)(gstate_offset_x() + MIN(gstate_region_x2(), gstate_scissor_x2()) + 1);
	const int bottom   = (int)(gstate_offset_y() + MIN(gstate_region_y2(), gstate_scissor_y2()) + 1);
	const float xScale = gstate_viewport_x_scale();
	const float yScale = gstate_viewport_y_scale();
	const float xOff   = gstate_viewport_x_center();
	const float yOff   = gstate_viewport_y_center();
	const int planes   = gstate_is_depth_clip_enabled() ? 6 : 4;
	int inside[6]      = { 0, 0, 0, 0, 0, 0 };
	int i;

	/* The scratch buffer is sized for 1024 vertices. */
	if (count > 1024)
		return true;

	if (inds || (vertType & (GE_VTYPE_WEIGHT_MASK | GE_VTYPE_MORPHCOUNT_MASK)))
	{
		/* Simplify away indices, bones, and morph before proceeding.
		 * Need for Speed Carbon ends up on this path! With a single bone weight.
		 * TODO: Avoid normalization if just plain skinning. */
		SimpleVertex *corners = (SimpleVertex *)scratch;
		u16 lower             = 0;
		u16 upper             = (u16)(count - 1);
		UVScale uvScale;

		if (count > 0 && inds)
		{
			GetIndexBounds(inds, count, vertType, &lower, &upper);
			/* normalize_vertices() writes the whole range into corners, which only has room until the verts region
			 * above it. The index values are the game's, so the cap on the count doesn't bound them. A bbox test
			 * over this many verts is counter-productive anyway - say it's visible. */
			if (upper > 1024)
				return true;
		}
		/* We don't care about UV. */
		memset(&uvScale, 0, sizeof(uvScale));
		normalize_vertices(corners, scratch + SCRATCH_DECODED, (const u8 *)vdata, lower, upper, &uvScale, dec, vertType);
		for (i = 0; i < count; i++)
			memcpy(verts + i * 3, corners[vertex_index(inds, vertType, i)].pos, 3 * sizeof(float));
	}
	else if ((vertType & 0xFFFFFF) == GE_VTYPE_POS_FLOAT)
	{
		/* Most games that use bbox use floating point bboxes (Outrun, Tekken 6, Smash Court Tennis 3, Need for Speed Carbon etc). */
		pos = (const float *)vdata;
	}
	else
	{
		for (i = 0; i < count; i++)
			read_position(verts + i * 3, (const u8 *)vdata + i * dec->size + dec->posoff, posFmt);
	}

	/* This is strange, it seems if the draw box is at all outside the 4096x4096 coordinate space, all checks pass.
	 * It seems very odd that the hardware would have checks for this. */
	if (right >= 4096 || bottom >= 4096 || left < 1 || top < 1)
		return true;

	/* TODO: How accurate should we be? */
	for (i = 0; i < count; i++, pos += 3)
	{
		float clip[4];
		float x, y, w;

		/* Complete the transform to see if the vertex should be ignored. Not sure if we need to go to these lengths... */
		v4f_store(clip, v4f_transform_44(v4f_set(pos[0], pos[1], pos[2], 1.0f), gstate_c.worldviewproj));
		w = clip[3];
		x = clip[0] * xScale + xOff * w;
		y = clip[1] * yScale + yOff * w;

		inside[0] += x >= left * w;
		inside[1] += x <= right * w;
		inside[2] += y >= top * w;
		inside[3] += y <= bottom * w;
		inside[4] += clip[2] >= -w;
		inside[5] += clip[2] <= w;
	}

	/* All verts were outside one side. */
	for (i = 0; i < planes; i++)
		if (inside[i] == 0)
			return false;
	return true;
}

typedef struct bounds_t
{
	/* Lanes: right, left, bottom, top, and far, near, far, near */
	v4s insideXY;
	v4s insideZ;
	v4s outsideZ;
	/* Projected, before the viewport's center */
	float minZ;
	float maxZ;
} bounds_t;

/* With constant formats, for a loop with nothing to decide */
static FORCE_INLINE void find_bounds(bounds_t *bounds, const float *cullMatrix, const u8 *vdata, const void *inds, int count, const VertexDecoder *dec, u32 posFmt, u32 idxFmt)
{
	const v4f signs   = v4f_set(1.0f, -1.0f, 1.0f, -1.0f);
	const v4f zero    = v4f_zero();
	const float scale = gstate_viewport_z_scale();
	const int stride  = dec->size;
	v4s insideXY      = v4s_splat(0);
	v4s insideZ       = v4s_splat(0);
	v4s outsideZ      = v4s_splat(0);
	float minZ        = FLT_MAX;
	float maxZ        = -FLT_MAX;
	int i;

	vdata += dec->posoff;
	for (i = 0; i < count; i++)
	{
		const u8 *src = vdata + vertex_index(inds, idxFmt, i) * stride;
		v4f pos, clip, w, distance;
		float z;

		switch (posFmt)
		{
		case GE_VTYPE_POS_8BIT:
			pos = v4f_scale(v4f_from_s8((const s8 *)src), 1.0f / 128.0f);
			break;
		case GE_VTYPE_POS_16BIT:
			pos = v4f_scale(v4f_from_s16((const s16 *)src), 1.0f / 32768.0f);
			break;
		default:
			pos = v4f_load((const float *)src);
			break;
		}

		clip     = v4f_transform_44(pos, cullMatrix);
		w        = v4f_splat_lane(clip, 3);
		distance = v4f_add(v4f_mul(v4f_xxyy(clip), signs), w);
		insideXY = v4s_or(insideXY, v4f_ge(distance, zero));
		/* We need to add the same culling epsilons as when setting up the cull distances in the vertex shader,
		 * so we don't over-cull here. We could also cull looser, but I can't figure out how to do so accurately. */
		distance = v4f_add(v4f_add(v4f_mul(v4f_splat_lane(clip, 2), signs), w), v4f_scale(v4f_recip_approx(w), 0.0000304f));
		outsideZ = v4s_or(outsideZ, v4f_lt(distance, zero));
		insideZ  = v4s_or(insideZ, v4f_ge(distance, zero));
		z        = scale * v4f_lane(clip, 2) / v4f_lane3(clip);
		if (z < minZ)
			minZ = z;
		if (z > maxZ)
			maxZ = z;
	}

	bounds->insideXY = insideXY;
	bounds->insideZ  = insideZ;
	bounds->outsideZ = outsideZ;
	bounds->minZ     = minZ;
	bounds->maxZ     = maxZ;
}

static FORCE_INLINE void find_bounds_in(bounds_t *bounds, const float *cullMatrix, const u8 *vdata, const void *inds, int count, const VertexDecoder *dec, u32 posFmt, u32 idxFmt)
{
	switch (posFmt)
	{
	case GE_VTYPE_POS_8BIT:
		find_bounds(bounds, cullMatrix, vdata, inds, count, dec, GE_VTYPE_POS_8BIT, idxFmt);
		break;
	case GE_VTYPE_POS_16BIT:
		find_bounds(bounds, cullMatrix, vdata, inds, count, dec, GE_VTYPE_POS_16BIT, idxFmt);
		break;
	default:
		find_bounds(bounds, cullMatrix, vdata, inds, count, dec, GE_VTYPE_POS_FLOAT, idxFmt);
		break;
	}
}

bool bbox_visible_fast(const float *cullMatrix, const void *vdata, const void *inds, int count, const VertexDecoder *dec, u32 vertType, ClipInfoFlags *flags)
{
	const u32 posFmt = vertType & GE_VTYPE_POS_MASK;
	bounds_t bounds;

	if (count == 0)
		return false;
	if (posFmt == 0)
		return true;

	switch (vertType & GE_VTYPE_IDX_MASK)
	{
	case GE_VTYPE_IDX_8BIT:
		find_bounds_in(&bounds, cullMatrix, (const u8 *)vdata, inds, count, dec, posFmt, GE_VTYPE_IDX_8BIT);
		break;
	case GE_VTYPE_IDX_16BIT:
		find_bounds_in(&bounds, cullMatrix, (const u8 *)vdata, inds, count, dec, posFmt, GE_VTYPE_IDX_16BIT);
		break;
	case GE_VTYPE_IDX_32BIT:
		find_bounds_in(&bounds, cullMatrix, (const u8 *)vdata, inds, count, dec, posFmt, GE_VTYPE_IDX_32BIT);
		break;
	default:
		find_bounds_in(&bounds, cullMatrix, (const u8 *)vdata, NULL, count, dec, posFmt, GE_VTYPE_IDX_NONE);
		break;
	}

	/* All vertices were outside one side of the clipping cube. We can skip the draw entirely. */
	if (v4s_signs(bounds.insideXY) != 15 || v4s_signs(bounds.insideZ) != 15)
		return false;

	bounds.minZ += gstate_viewport_z_center();
	bounds.maxZ += gstate_viewport_z_center();
	*flags       = CLIP_INFO_VALID;

	/* If the W=-Z plane was intersected, here we can go through the vertices again, and check for X/Y bounds for range culling.
	 * However! We need to find a valid way to do so by "backprojecting" the range culling into clip space, which may be a little tricky.
	 *
	 * If nothing is outside the box, the "inversion" cases (vertices hit the boundary after clipping like Flatout, Sengoku Cannon)
	 * cannot happen, and soft clipping is only needed if the viewport is smaller than the valid Z range.
	 *
	 * Alternatively, we just do a compat flag for the affected games until we can solve this. */

	/* Without clip distances, min/max go in the fragment shader. */
	if (gstate_needs_min_max_z() && (bounds.minZ < gstate_depth_range_min() || bounds.maxZ > gstate_depth_range_max()))
		*flags |= gstate_c_use(GPU_USE_CLIP_DISTANCE) ? CLIP_INFO_MIN_MAX_Z_CLIP : CLIP_INFO_MIN_MAX_Z_DISCARD;

	/* Some vertices were outside the Z clipping planes. Clip againt Z=-W in software (and do culling, too).
	 * TODO: With a compat flag for Flatout/Sengoku, we'll be able to avoid this in many cases, unless
	 * GPU_USE_CULL_DISTANCE is missing, in which case we need it for culling. */
	if (v4s_signs(bounds.outsideZ) && (!gstate_c.viewportNearPlaneMatchesOutput || psp_compat_flags()->CorrectCullAfterClip))
		*flags |= CLIP_INFO_SOFT_CLIP_CULL;

	/* Probably a 2D draw. Send it through software transform! */
	if (bounds.minZ == bounds.maxZ)
		*flags |= CLIP_INFO_FLAT_Z | CLIP_INFO_SOFT_CLIP_CULL;

	if (gstate_needs_depth_clamp() && (bounds.minZ < 0 || bounds.maxZ > 65535))
		*flags |= gstate_c_use(GPU_USE_DEPTH_CLAMP) ? CLIP_INFO_DEPTH_CLAMP : CLIP_INFO_DEPTH_CLAMP_FRAGMENT;
	return true;
}

bool bbox_visible_through(GEPrimitiveType prim, const void *vdata, const void *inds, int count, const VertexDecoder *dec, u32 vertType, int *bytesRead, ClipInfoFlags *flags)
{
	const float left      = (float)gstate_scissor_x1();
	const float top       = (float)gstate_scissor_y1();
	const float right     = (float)(gstate_scissor_x2() + 1);
	const float bottom    = (float)(gstate_scissor_y2() + 1);
	bool allOutsideLeft   = true;
	bool allOutsideTop    = true;
	bool allOutsideRight  = true;
	bool allOutsideBottom = true;
	float minZ            = FLT_MAX;
	float maxZ            = -FLT_MAX;
	int i;

	/* For through mode, we only check FLAT_Z. */
	*flags    |= CLIP_INFO_VALID;
	*bytesRead = dec->size * count;

	/* TODO: This can be SIMD'd, with some trickery. */
	for (i = 0; i < count; i++)
	{
		const u8 *src = (const u8 *)vdata + dec->size * vertex_index(inds, vertType, i) + dec->posoff;
		float x, y, z;

		switch (vertType & GE_VTYPE_POS_MASK)
		{
		case GE_VTYPE_POS_FLOAT:
			x = ((const float *)src)[0];
			y = ((const float *)src)[1];
			z = ((const float *)src)[2];
			break;
		case GE_VTYPE_POS_8BIT:
			/* Through mode doesn't really support 8-bit though. */
			x = src[0];
			y = src[1];
			z = src[2];
			break;
		case GE_VTYPE_POS_16BIT:
			x = ((const s16 *)src)[0];
			y = ((const s16 *)src)[1];
			z = ((const u16 *)src)[2];
			break;
		default:
			return false;
		}
		if (x >= left)
			allOutsideLeft = false;
		if (x <= right)
			allOutsideRight = false;
		if (y >= top)
			allOutsideTop = false;
		if (y <= bottom)
			allOutsideBottom = false;

		/* The Z of a whole rect is taken from its 2nd vertex. */
		if (prim != GE_PRIM_RECTANGLES || (i & 1) == 1)
		{
			if (z < minZ)
				minZ = z;
			if (z > maxZ)
				maxZ = z;
		}
	}

	if (allOutsideLeft || allOutsideTop || allOutsideRight || allOutsideBottom)
		return false;
	if (minZ == maxZ)
		*flags |= CLIP_INFO_FLAT_Z;
	return true;
}

static int reach_within(float reach, int limit)
{
	const int size = (int)ceilf(reach);
	return size < 0 ? 0 : MIN(size, limit);
}

bool bbox_through_size(GEPrimitiveType prim, const void *vdata, const void *inds, int count, const VertexDecoder *dec, u32 vertType, int *width, int *height)
{
	const int scissorX2 = gstate_scissor_x2() + 1;
	const int scissorY2 = gstate_scissor_y2() + 1;
	float minX          = FLT_MAX;
	float minY          = FLT_MAX;
	float maxX          = -FLT_MAX;
	float maxY          = -FLT_MAX;
	int i;

	if (prim != GE_PRIM_RECTANGLES && prim != GE_PRIM_TRIANGLES)
		return false;
	if ((vertType & GE_VTYPE_THROUGH_MASK) == 0 || (vertType & (GE_VTYPE_WEIGHT_MASK | GE_VTYPE_MORPHCOUNT_MASK)) != 0)
		return false;

	for (i = 0; i < count; i++)
	{
		const u8 *src = (const u8 *)vdata + vertex_index(inds, vertType, i) * dec->size + dec->posoff;
		float x, y;

		switch (vertType & GE_VTYPE_POS_MASK)
		{
		case GE_VTYPE_POS_8BIT:
			x = 0.0f;
			y = 0.0f;
			break;
		case GE_VTYPE_POS_16BIT:
			x = ((const s16 *)src)[0];
			y = ((const s16 *)src)[1];
			break;
		case GE_VTYPE_POS_FLOAT:
			x = ((const float *)src)[0];
			y = ((const float *)src)[1];
			break;
		default:
			return false;
		}
		minX = MIN(x, minX);
		minY = MIN(y, minY);
		maxX = MAX(x, maxX);
		maxY = MAX(y, maxY);
	}

	if (maxX <= gstate_scissor_x1() || maxY <= gstate_scissor_y1() || minX >= scissorX2 || minY >= scissorY2)
		return false;

	*width  = reach_within(maxX, scissorX2);
	*height = reach_within(maxY, scissorY2);
	return *width > 0 && *height > 0;
}
