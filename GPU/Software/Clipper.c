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

#include "GPU/GPUState.h"
#include "GPU/Software/BinManager.h"
#include "GPU/Software/Clipper.h"
#include "GPU/Software/GEMath.h"
#include "GPU/Software/RasterizerRectangle.h"
#include "GPU/Software/TransformUnit.h"

static bool cullXY = true;

void clip_set_cull_xy(bool cull)
{
	cullXY = cull;
}

/* Beyond the near plane: this checks `z / w` compared to -1, skipping the division. */
static INLINE bool beyond_near_plane(const ClipVertexData *v)
{
	return v->clippos[2] < -v->clippos[3];
}

/* With depth clip on, a vertex beyond the near plane is clipped away before the viewport, so its screen
 * position being out of range doesn't matter (the new vertices get checked after clipping). */
static INLINE bool outside_range_before_clip(const ClipVertexData *v, bool depthClip)
{
	return vertex_outside_range(v) && !(depthClip && beyond_near_plane(v));
}

/* The GE compares the (float24) clip coordinates directly, no division: outside a plane when |c| > w. A
 * primitive is culled when all its vertices are outside the same plane, x, y or z, for every primitive type
 * and with clipping and depth clamp on or off (gpu/probe exp176 for x and y: a vertex exactly on the plane is
 * inside, one a float24 step past it outside). */
static int outside_mask(const ClipVertexData *v)
{
	const float *p = v->clippos;
	int mask       = 0;

	if (cullXY)
	{
		if (p[0] > p[3])
			mask |= 1;
		if (-p[0] > p[3])
			mask |= 2;
		if (p[1] > p[3])
			mask |= 4;
		if (-p[1] > p[3])
			mask |= 8;
	}
	if (p[2] > p[3])
		mask |= 16;
	if (-p[2] > p[3])
		mask |= 32;
	return mask;
}

/* (a * (256 - t) + b * t) / 256 for each channel */
static u32 lerp_color(u32 a, u32 b, int t)
{
	const v4s sum = v4s_add(v4s_mul16(v4s_from_rgba(a), v4s_splat(256 - t)), v4s_mul16(v4s_from_rgba(b), v4s_splat(t)));
	return v4s_to_rgba(v4s_shr(sum, 8));
}

static void lerp_vertex(ClipVertexData *dest, float t, const ClipVertexData *a, const ClipVertexData *b)
{
	/* Colors and fog (already 8-bit per vertex) take t rounded to 1/256 (gpu/probe exp136). */
	const int t_int = (int)(t * 256.0f + 0.5f);
	ClipVertexData v;
	int i;

	for (i = 0; i < 4; i++)
		v.clippos[i] = a->clippos[i] * (1.0f - t) + b->clippos[i] * t;
	for (i = 0; i < 3; i++)
		v.v.tex[i] = a->v.tex[i] * (1.0f - t) + b->v.tex[i] * t;
	v.v.fogdepth  = (float)(((int)(a->v.fogdepth * 256.0f) * (256 - t_int) + (int)(b->v.fogdepth * 256.0f) * t_int) >> 8) * (1.0f / 256.0f);
	v.v.color0    = lerp_color(a->v.color0, b->v.color0, t_int);
	v.v.color1    = lerp_color(a->v.color1, b->v.color1, t_int) & 0xFFFFFF;
	v.v.clipw     = 0.0f;
	v.v.screenpos = a->v.screenpos;
	*dest         = v;
}

/* The screen position of a new vertex. If the clipped coordinate is outside range, then we throw it away.
 * This prevents a lot of inversions that shouldn't be drawn. */
static void place_vertex(ClipVertexData *v)
{
	bool outsideRange = false;

	v->v.screenpos = clip_to_screen(v->clippos, &outsideRange);
	v->v.clipw     = v->clippos[3];
	if (outsideRange)
		v->v.screenpos.x = SCREEN_OUTSIDE;
}

static void rotate_uv(const VertexData *tl, const VertexData *br, VertexData *tr, VertexData *bl)
{
	const int x1 = tl->screenpos.x;
	const int x2 = br->screenpos.x;
	const int y1 = tl->screenpos.y;
	const int y2 = br->screenpos.y;
	int i;

	if ((x1 < x2 && y1 > y2) || (x1 > x2 && y1 < y2))
	{
		for (i = 0; i < 3; i++)
		{
			const float swap = bl->tex[i];

			bl->tex[i] = tr->tex[i];
			tr->tex[i] = swap;
		}
	}
}

/* This is used for rectangle texture projection, which is very uncommon.
 * To avoid complicating the common rectangle path, this just uses triangles. */
static void add_triangle_rect(const VertexData *v0, const VertexData *v1, BinManager *binner)
{
	VertexData buf[4];
	const VertexData *topleft     = &buf[0];
	VertexData *topright          = &buf[1];
	VertexData *bottomleft        = &buf[2];
	const VertexData *bottomright = &buf[3];
	int i;

	for (i = 0; i < 4; i++)
		buf[i] = *v1;
	buf[0].screenpos.x = v0->screenpos.x;
	buf[0].screenpos.y = v0->screenpos.y;
	buf[0].tex[0]      = v0->tex[0];
	buf[0].tex[1]      = v0->tex[1];
	buf[0].tex[2]      = v0->tex[2];

	buf[1].screenpos.x = v0->screenpos.x;
	buf[1].tex[0]      = v0->tex[0];
	buf[1].tex[2]      = v0->tex[2];

	buf[2].screenpos.y = v0->screenpos.y;
	buf[2].tex[1]      = v0->tex[1];

	/* Triangles are always culled, so sort out the drawing order. */
	for (i = 0; i < 4; i++)
	{
		const ScreenCoords *pos = &buf[i].screenpos;

		if (pos->x < topleft->screenpos.x && pos->y < topleft->screenpos.y)
			topleft = &buf[i];
		if (pos->x > topright->screenpos.x && pos->y < topright->screenpos.y)
			topright = &buf[i];
		if (pos->x < bottomleft->screenpos.x && pos->y > bottomleft->screenpos.y)
			bottomleft = &buf[i];
		if (pos->x > bottomright->screenpos.x && pos->y > bottomright->screenpos.y)
			bottomright = &buf[i];
	}

	rotate_uv(v0, v1, topright, bottomleft);

	binner_add_triangle(binner, topleft, topright, bottomleft);
	binner_add_triangle(binner, bottomleft, topright, topleft);
	binner_add_triangle(binner, topright, bottomright, bottomleft);
	binner_add_triangle(binner, bottomleft, bottomright, topright);
}

static void add_rect(const VertexData *v0, const VertexData *v1, BinManager *binner)
{
	if (binner_state(binner)->textureProj)
		add_triangle_rect(v0, v1, binner);
	else
		binner_add_rect(binner, v0, v1);
}

void clip_rect(const ClipVertexData *c0, const ClipVertexData *c1, BinManager *binner)
{
	const VertexData *v0    = &c0->v;
	const VertexData *v1    = &c1->v;
	const float foghalfstep = 0.5f / 255.0f;
	VertexData half0, half1, rev1;

	if (binner_state(binner)->throughMode)
	{
		if (rectangle_fast_path(v0, v1, binner))
			return;
		if (gstate_is_mode_clear() && !gstate_is_dither_enabled())
			binner_add_clear_rect(binner, v0, v1);
		else
			binner_add_rect(binner, v0, v1);
		return;
	}

	/* If any verts were outside range, throw the entire prim away. */
	if (vertex_outside_range(c0) || vertex_outside_range(c1))
		return;
	if (outside_mask(c0) & outside_mask(c1))
		return;
	/* Rects aren't clipped: one with a vertex behind the camera is culled, with depth clip on or off. */
	if (!(c0->clippos[3] > 0.0f && c1->clippos[3] > 0.0f))
		return;

	/* If they match the same 1/255, we can consider the fog flat.  Seen in Resistance.
	 * More efficient if we can avoid splitting. */
	if (v0->fogdepth == v1->fogdepth || (v1->fogdepth - foghalfstep <= v0->fogdepth && v1->fogdepth + foghalfstep >= v0->fogdepth))
	{
		add_rect(v0, v1, binner);
		return;
	}

	/* Rectangles seem to always use nearest along X for fog depth, but reversed.
	 * TODO: Check exactness of middle. */
	half0             = *v1;
	half0.screenpos.x = v0->screenpos.x + (v1->screenpos.x - v0->screenpos.x) / 2;
	half0.tex[0]      = v0->tex[0] + (v1->tex[0] - v0->tex[0]) / 2;

	half1             = half0;
	half1.screenpos.y = v0->screenpos.y;
	half1.tex[1]      = v0->tex[1];

	rev1              = *v1;
	rev1.fogdepth     = v0->fogdepth;

	add_rect(v0, &half0, binner);
	add_rect(&half1, &rev1, binner);
}

void clip_point(const ClipVertexData *v0, BinManager *binner)
{
	/* If any verts were outside range, throw the entire prim away. */
	if (!binner_state(binner)->throughMode && (vertex_outside_range(v0) || outside_mask(v0)))
		return;

	/* Points need no clipping. Will be bounds checked in the rasterizer (which seems backwards?) */
	binner_add_point(binner, &v0->v);
}

void clip_line(const ClipVertexData *v0, const ClipVertexData *v1, BinManager *binner)
{
	const bool depthClip = gstate_is_depth_clip_enabled();
	bool outside0, outside1;
	ClipVertexData clipped;
	float d0, d1;

	if (binner_state(binner)->throughMode)
	{
		/* Actually, should clip this one too so we don't need to do bounds checks in the rasterizer. */
		binner_add_line(binner, &v0->v, &v1->v);
		return;
	}

	/* If any verts were outside range, throw the entire prim away. */
	if (outside_range_before_clip(v0, depthClip) || outside_range_before_clip(v1, depthClip))
		return;

	if (outside_mask(v0) & outside_mask(v1))
		return;

	/* See clip_triangle(). */
	if (!depthClip && !(v0->clippos[3] > 0.0f && v1->clippos[3] > 0.0f))
		return;

	/* Both beyond it were culled above. */
	outside0 = depthClip && beyond_near_plane(v0);
	outside1 = depthClip && beyond_near_plane(v1);
	if (outside0 || outside1)
	{
		d0 = v0->clippos[2] + v0->clippos[3];
		d1 = v1->clippos[2] + v1->clippos[3];
		if (outside0 ? d0 < 0 : d1 < 0)
		{
			lerp_vertex(&clipped, d1 / (d1 - d0), v1, v0);
			place_vertex(&clipped);
			if (outside0)
				v0 = &clipped;
			else
				v1 = &clipped;
		}
		if (vertex_outside_range(v0) || vertex_outside_range(v1))
			return;
	}
	binner_add_line(binner, &v0->v, &v1->v);
}

static void add_triangle(const ClipVertexData *v0, const ClipVertexData *v1, const ClipVertexData *v2, const ClipVertexData *provoking, BinManager *binner)
{
	if (gstate_shade_mode() == GE_SHADE_FLAT)
	{
		/* So that the order of clipping doesn't matter... */
		VertexData corrected2 = v2->v;

		corrected2.color0 = provoking->v.color0;
		corrected2.color1 = provoking->v.color1;
		binner_add_triangle(binner, &v0->v, &v1->v, &corrected2);
	}
	else
		binner_add_triangle(binner, &v0->v, &v1->v, &v2->v);
}

/* A new vertex between one inside the near plane and one outside, all in float24 math (gpu/probe exp43-46): from the
 * inside vertex, t = d_in / (d_in - d_out) with d = z + w, using the GE's reciprocal, and each coordinate is
 * in + t * (out - in). Texture coordinates go through the same arithmetic as the position (gpu/probe exp136). */
static float near_coord(float in, float out, float t)
{
	const float delta = TruncateToFloat24(GEAdd(out, -in));
	return TruncateToFloat24(GEAdd(ProductToFloat24((double)t * delta), in));
}

static void near_point(ClipVertexData *dest, const ClipVertexData *in, const ClipVertexData *out)
{
	const float dIn  = GEAdd(in->clippos[2], in->clippos[3]);
	const float dOut = GEAdd(out->clippos[2], out->clippos[3]);
	const float den  = TruncateToFloat24(GEAdd(dIn, -dOut));
	const float t    = ProductToFloat24((double)TruncateToFloat24(dIn) * GERecip(den));
	int i;

	lerp_vertex(dest, t, in, out);
	for (i = 0; i < 4; i++)
		dest->clippos[i] = near_coord(in->clippos[i], out->clippos[i], t);
	for (i = 0; i < 3; i++)
		dest->v.tex[i] = near_coord(in->v.tex[i], out->v.tex[i], t);
	place_vertex(dest);
}

static void add_clipped_triangle(const ClipVertexData *v0, const ClipVertexData *v1, const ClipVertexData *v2, const ClipVertexData *provoking, BinManager *binner)
{
	if (!vertex_outside_range(v0) && !vertex_outside_range(v1) && !vertex_outside_range(v2))
		add_triangle(v0, v1, v2, provoking, binner);
}

void clip_triangle(const ClipVertexData *v0, const ClipVertexData *v1, const ClipVertexData *v2, const ClipVertexData *provoking, BinManager *binner, bool reversed)
{
	const bool depthClip = gstate_is_depth_clip_enabled();
	const ClipVertexData *src[3];
	ClipVertexData made[2];
	bool outside[3] = { false, false, false };
	int numOutside = 0;
	int i;

	if (binner_state(binner)->throughMode)
	{
		add_triangle(v0, v1, v2, provoking, binner);
		return;
	}

	/* If any verts were outside range, throw the entire prim away. */
	if (outside_range_before_clip(v0, depthClip) || outside_range_before_clip(v1, depthClip) || outside_range_before_clip(v2, depthClip))
		return;
	/* If all verts have negative W, we also cull. */
	if (v0->clippos[3] < 0.0f && v1->clippos[3] < 0.0f && v2->clippos[3] < 0.0f)
		return;
	if (outside_mask(v0) & outside_mask(v1) & outside_mask(v2))
		return;

	src[0] = v0;
	src[1] = v1;
	src[2] = v2;
	if (!depthClip)
	{
		/* With depth clip off, the GE doesn't clip at the near plane: the part beyond it is drawn with
		 * extrapolated depth. A vertex behind the camera (w <= 0) culls the whole triangle instead. */
		if (!(v0->clippos[3] > 0.0f && v1->clippos[3] > 0.0f && v2->clippos[3] > 0.0f))
			return;
	}
	else
	{
		for (i = 0; i < 3; i++)
		{
			outside[i] = beyond_near_plane(src[i]);
			if (outside[i])
				numOutside++;
		}
	}

	/* Clip at the near plane like the GE (gpu/probe exp43, exp44): new vertices are interpolated from
	 * the inside vertex with the GE's math, and with one vertex outside (o), the quad is split from the
	 * vertex before it (p) in the submitted order: (p, a, b) and (p, b, n), a and b being the new
	 * vertices on p-o and o-n. reversed means we got the vertices in the opposite order. */
	if (numOutside == 0)
	{
		/* No clipping is common. */
		add_triangle(v0, v1, v2, provoking, binner);
	}
	else if (numOutside == 1)
	{
		const int o             = outside[0] ? 0 : (outside[1] ? 1 : 2);
		const ClipVertexData *p = src[reversed ? (o + 1) % 3 : (o + 2) % 3];
		const ClipVertexData *n = src[reversed ? (o + 2) % 3 : (o + 1) % 3];

		near_point(&made[0], p, src[o]);
		near_point(&made[1], n, src[o]);
		/* Keep the winding we were given. */
		if (reversed)
		{
			add_clipped_triangle(p, &made[1], &made[0], provoking, binner);
			add_clipped_triangle(p, n, &made[1], provoking, binner);
		}
		else
		{
			add_clipped_triangle(p, &made[0], &made[1], provoking, binner);
			add_clipped_triangle(p, &made[1], n, provoking, binner);
		}
	}
	else if (numOutside == 2)
	{
		i = !outside[0] ? 0 : (!outside[1] ? 1 : 2);
		near_point(&made[0], src[i], src[(i + 1) % 3]);
		near_point(&made[1], src[i], src[(i + 2) % 3]);
		add_clipped_triangle(src[i], &made[0], &made[1], provoking, binner);
	}
}
