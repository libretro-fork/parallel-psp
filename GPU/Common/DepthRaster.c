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

#include <stdlib.h>
#include <string.h>
#include <retro_miscellaneous.h>

#include "Common/Math/simd.h"
#include "Common/MemoryUtil.h"
#include "Core/CompatFlags.h"
#include "Core/MemMapC.h"
#include "GPU/GPUState.h"
#include "GPU/Common/DepthRaster.h"
#include "GPU/Common/TransformCommon.h"

/* Every other row twice, where it has to be faster */
#if PPSSPP_PLATFORM(ANDROID) || PPSSPP_PLATFORM(IOS)
#define LOW_Q 1
#else
#define LOW_Q 0
#endif

#define MAX_VERTS 65536
#define MAX_INDICES (MAX_VERTS * 3)
/* Of each component */
#define MAX_SCREEN_VERTS 65536
#define TRANSFORMED_BYTES (MAX_VERTS * 4 * sizeof(float))
#define SCREEN_BYTES ((MAX_SCREEN_VERTS * sizeof(s32) + 384) * 3)
#define INDEX_BYTES (MAX_INDICES * sizeof(u16))

#define MIN_TWICE_TRI_AREA 10

/* We only need to support these three modes. */
typedef enum depth_compare_t
{
	DEPTH_GREATER, /* Most common */
	DEPTH_LESS,    /* Less common */
	DEPTH_ALWAYS   /* Mostly used for clears */
} depth_compare_t;

/* Inclusive, as the PSP's */
typedef struct depth_scissor_t
{
	int x1;
	int y1;
	int x2;
	int y2;
} depth_scissor_t;

typedef struct depth_draw_t
{
	u32 depthAddr;
	int depthStride;
	depth_scissor_t scissor;
	GEPrimitiveType prim;
	depth_compare_t compare;
	bool cullEnabled;
	u8 cullMode;
	/* Into what is queued */
	int firstVertex;
	int firstIndex;
	int count;
} depth_draw_t;

/* We process vertices for depth rendering in several stages:
 * First, we transform and collect vertices into transformed (4-vectors, xyzw).
 * Then, we group and cull the vertices into four-triangle groups, which are placed in
 * screen, with x, y and z separated into different part of the array.
 * (Alternatively, if drawing rectangles, they're just added linearly).
 * After that, we send these groups out for SIMD setup and rasterization. */
struct depth_raster_t
{
	float *transformed;
	s32 *screen;
	u16 *indices;
	int numVerts;
	int numIndices;

	depth_draw_t *draws;
	int numDraws;
	int maxDraws;

	/* The one begun */
	depth_draw_t draw;
	float matrix[16];
	int numAdded;
};

depth_raster_t *depth_raster_create(void)
{
	/* 32-bit ARM and hosts without SIMD are too slow for it. */
#if PPSSPP_ARCH(ARM64_NEON) || PPSSPP_ARCH(SSE2)
	depth_raster_t *raster;

	if (!psp_compat_flags()->SoftwareRasterDepth)
		return NULL;
	raster = (depth_raster_t *)calloc(1, sizeof(*raster));
	if (!raster)
		return NULL;
	raster->maxDraws    = 256;
	raster->draws       = (depth_draw_t *)malloc(raster->maxDraws * sizeof(*raster->draws));
	raster->transformed = (float *)AllocateMemoryPages(TRANSFORMED_BYTES, MEM_PROT_READ | MEM_PROT_WRITE);
	raster->screen      = (s32 *)AllocateMemoryPages(SCREEN_BYTES, MEM_PROT_READ | MEM_PROT_WRITE);
	raster->indices     = (u16 *)AllocateMemoryPages(INDEX_BYTES, MEM_PROT_READ | MEM_PROT_WRITE);
	if (raster->draws && raster->transformed && raster->screen && raster->indices)
		return raster;
	depth_raster_free(raster);
#endif
	return NULL;
}

void depth_raster_free(depth_raster_t *raster)
{
	if (!raster)
		return;
	if (raster->transformed)
		FreeMemoryPages(raster->transformed, TRANSFORMED_BYTES);
	if (raster->screen)
		FreeMemoryPages(raster->screen, SCREEN_BYTES);
	if (raster->indices)
		FreeMemoryPages(raster->indices, INDEX_BYTES);
	free(raster->draws);
	free(raster);
}

/* Four 16-bit depths */
#if PPSSPP_ARCH(SSE2)

typedef __m128i v4h;

#define v4h_load(src) _mm_loadl_epi64((const __m128i *)(src))
#define v4h_store(dst, v) _mm_storel_epi64((__m128i *)(dst), v)
#define v4h_or(a, b) _mm_or_si128(a, b)
#define v4h_and(a, b) _mm_and_si128(a, b)
/* Without the bits of mask */
#define v4h_andnot(v, mask) _mm_andnot_si128(mask, v)
#define v4h_min(a, b) _mm_min_epu16_SSE2(a, b)
#define v4h_max(a, b) _mm_max_epu16_SSE2(a, b)
#define v4h_from_v4f(v) _mm_packu_epi32_SSE2(_mm_cvtps_epi32(v))

/* All bits of what is negative */
static INLINE v4h v4h_from_signs(v4s v)
{
	v = _mm_srai_epi32(v, 31);
	return _mm_packs_epi32(v, v);
}

/* Of values within 16 bits, that both may be negative */
#define mul16(a, b) _mm_madd_epi16(a, _mm_and_si128(b, _mm_set1_epi32(0xFFFF)))
/* These leave the upper half to widen16(). */
#define min16(a, b) _mm_min_epi16(a, b)
#define max16(a, b) _mm_max_epi16(a, b)
#define widen16(v) _mm_srai_epi32(_mm_slli_epi32(v, 16), 16)

#else

#if PPSSPP_ARCH(ARM_NEON)

typedef uint16x4_t v4h;

#define v4h_load(src) vld1_u16(src)
#define v4h_store(dst, v) vst1_u16(dst, v)
#define v4h_or(a, b) vorr_u16(a, b)
#define v4h_and(a, b) vand_u16(a, b)
#define v4h_andnot(v, mask) vbic_u16(v, mask)
#define v4h_min(a, b) vmin_u16(a, b)
#define v4h_max(a, b) vmax_u16(a, b)
#define v4h_from_v4f(v) vmovn_u32(vreinterpretq_u32_s32(vcvtq_s32_f32(v)))
#define v4h_from_signs(v) vreinterpret_u16_s16(vmovn_s32(vshrq_n_s32(v, 31)))

#else

typedef v4s v4h;

static INLINE v4h v4h_load(const u16 *src) { return v4s_set(src[0], src[1], src[2], src[3]); }
static INLINE void v4h_store(u16 *dst, v4h v)
{
	s32 lanes[4];
	int i;

	v4s_store(lanes, v);
	for (i = 0; i < 4; i++)
		dst[i] = (u16)lanes[i];
}
#define v4h_or(a, b) v4s_or(a, b)
#define v4h_and(a, b) v4s_and(a, b)
#define v4h_andnot(v, mask) v4s_and(v, v4s_sub(v4s_splat(-1), mask))
#define v4h_min(a, b) v4s_min(a, b)
#define v4h_max(a, b) v4s_max(a, b)
#define v4h_from_v4f(v) v4s_min(v4s_max(v4s_from_v4f(v), v4s_splat(0)), v4s_splat(0xFFFF))
#define v4h_from_signs(v) v4s_and(v4s_shr(v, 31), v4s_splat(0xFFFF))

#endif

#define mul16(a, b) v4s_mul16(a, b)
#define min16(a, b) v4s_min(a, b)
#define max16(a, b) v4s_max(a, b)
#define widen16(v) (v)

#endif

static void draw_rect(u16 *depth, const depth_draw_t *draw, int x1, int y1, int x2, int y2, u16 z)
{
	int x, y;

	/* TODO: The other modes */
	if (draw->compare != DEPTH_ALWAYS)
		return;

	/* Swap coordinates if needed, we don't back-face-cull rects.
	 * We also ignore the UV rotation here. */
	if (x1 > x2)
	{
		x  = x1;
		x1 = x2;
		x2 = x;
	}
	if (y1 > y2)
	{
		y  = y1;
		y1 = y2;
		y2 = y;
	}

	x1 = MAX(x1, draw->scissor.x1);
	y1 = MAX(y1, draw->scissor.y1);
	if (x2 > draw->scissor.x2)
		x2 = draw->scissor.x2 + 1;
	if (y2 > draw->scissor.y2)
		y2 = draw->scissor.y2 + 1;

	for (y = y1; y < y2; y++)
	{
		u16 *row = depth + draw->depthStride * y;

		if (z == 0 && x1 < x2)
			memset(row + x1, 0, (x2 - x1) * sizeof(*row));
		else
		{
			for (x = x1; x < x2; x++)
				row[x] = z;
		}
	}
}

/* One edge of four triangles: its value at 0, 0 and what a pixel right or down adds */
typedef struct edge4_t
{
	s32 a[4];
	s32 b[4];
	s32 c[4];
} edge4_t;

static INLINE void setup_edge(edge4_t *edge, v4s *a, v4s *b, v4s x1, v4s y1, v4s x2, v4s y2)
{
	*a = v4s_sub(y1, y2);
	*b = v4s_sub(x2, x1);
	v4s_store(edge->a, *a);
	v4s_store(edge->b, *b);
	v4s_store(edge->c, v4s_sub(mul16(x1, y2), mul16(y1, x2)));
}

/* A mix of ideas from Intel's sample and ryg's rasterizer blog series.
 * We use 4x1 SIMD tiles for simplicity. 2x2 would be ideal but stores/loads get annoying. */
static FORCE_INLINE void draw_triangles4(u16 *depth, const depth_draw_t *draw, const s32 *tx, const s32 *ty, const float *tz, depth_compare_t compare)
{
	/* Triangle setup. This is done using SIMD, four triangles at a time. */
	const v4s even = v4s_splat(LOW_Q ? ~1 : ~0);
	const v4s x0   = v4s_load(tx);
	const v4s x1   = v4s_load(tx + 4);
	const v4s x2   = v4s_load(tx + 8);
	const v4s y0   = v4s_and(v4s_load(ty), even);
	const v4s y1   = v4s_and(v4s_load(ty + 4), even);
	const v4s y2   = v4s_and(v4s_load(ty + 8), even);
	const v4f z0   = v4f_load(tz);
	const int rows = LOW_Q ? 2 : 1;
	edge4_t e12, e20, e01;
	v4s a12, b12, a20, b20, a01, b01;
	s32 minX[4], maxX[4], minY[4], maxY[4], area[4];
	float zbase[4], z20[4], z01[4], zdx[4], zdy[4];
	v4s twiceArea;
	v4f recip, za, zb;
	int t, x, y;

	v4s_store(minX, widen16(max16(min16(min16(x0, x1), x2), v4s_splat(draw->scissor.x1))));
	v4s_store(maxX, widen16(min16(max16(max16(x0, x1), x2), v4s_splat(draw->scissor.x2))));
	v4s_store(minY, widen16(max16(min16(min16(y0, y1), y2), v4s_splat(draw->scissor.y1))));
	v4s_store(maxY, widen16(min16(max16(max16(y0, y1), y2), v4s_splat(draw->scissor.y2))));

	twiceArea = v4s_sub(mul16(v4s_sub(x1, x0), v4s_sub(y2, y0)), mul16(v4s_sub(x2, x0), v4s_sub(y1, y0)));
	v4s_store(area, twiceArea);
	setup_edge(&e12, &a12, &b12, x1, y1, x2, y2);
	setup_edge(&e20, &a20, &b20, x2, y2, x0, y0);
	setup_edge(&e01, &a01, &b01, x0, y0, x1, y1);

	/* Prepare to interpolate Z */
	recip = v4f_recip(v4f_from_v4s(twiceArea));
	za    = v4f_mul(v4f_sub(v4f_load(tz + 4), z0), recip);
	zb    = v4f_mul(v4f_sub(v4f_load(tz + 8), z0), recip);
	v4f_store(zbase, z0);
	v4f_store(z20, za);
	v4f_store(z01, zb);
	v4f_store(zdx, v4f_add(v4f_mul(za, v4f_from_v4s(v4s_shl(a20, 2))), v4f_mul(zb, v4f_from_v4s(v4s_shl(a01, 2)))));
	v4f_store(zdy, v4f_scale(v4f_add(v4f_mul(za, v4f_from_v4s(b20)), v4f_mul(zb, v4f_from_v4s(b01))), (float)rows));

	/* Shared setup is done, now loop per-triangle in the group of four. */
	for (t = 0; t < 4; t++)
	{
		const v4s step12x = v4s_splat(e12.a[t] * 4);
		const v4s step20x = v4s_splat(e20.a[t] * 4);
		const v4s step01x = v4s_splat(e01.a[t] * 4);
		const v4s step12y = v4s_splat(e12.b[t] * rows);
		const v4s step20y = v4s_splat(e20.b[t] * rows);
		const v4s step01y = v4s_splat(e01.b[t] * rows);
		const v4f zstepx  = v4f_splat(zdx[t]);
		const v4f zstepy  = v4f_splat(zdy[t]);
		const int left    = minX[t] & ~3;
		const int right   = maxX[t] & ~3;
		const v4s xs      = v4s_add(v4s_splat(left), v4s_set(0, 1, 2, 3));
		v4s row12, row20, row01;
		v4f zrow;

		/* No pixels, or outside screen.
		 * Most of these are now gone in the initial pass, but not all since we cull
		 * in 4-groups there. */
		if (maxX[t] <= minX[t] || maxY[t] <= minY[t])
		{
			gpuStats.perFrame.numDepthRasterNoPixels++;
			continue;
		}
		if (area[t] < MIN_TWICE_TRI_AREA)
		{
			gpuStats.perFrame.numDepthRasterTooSmall++;
			continue;
		}
		gpuStats.perFrame.numDepthRasterPrims++;

		row12 = v4s_add(mul16(v4s_splat(e12.a[t]), xs), v4s_splat(e12.b[t] * minY[t] + e12.c[t]));
		row20 = v4s_add(mul16(v4s_splat(e20.a[t]), xs), v4s_splat(e20.b[t] * minY[t] + e20.c[t]));
		row01 = v4s_add(mul16(v4s_splat(e01.a[t]), xs), v4s_splat(e01.b[t] * minY[t] + e01.c[t]));
		zrow  = v4f_add(v4f_add(v4f_splat(zbase[t]), v4f_scale(v4f_from_v4s(row20), z20[t])), v4f_scale(v4f_from_v4s(row01), z01[t]));

		for (y = minY[t]; y <= maxY[t]; y += rows)
		{
			/* Barycentric coordinates at start of row */
			v4s w12  = row12;
			v4s w20  = row20;
			v4s w01  = row01;
			v4f zs   = zrow;
			u16 *row = depth + draw->depthStride * y;

			for (x = left; x <= right; x += 4)
			{
				const v4s signs = v4s_or(v4s_or(w12, w20), w01);

				/* If p is on or inside all edges for any pixels, render those pixels.
				 * TODO: Check if this check is profitable. Maybe only for big triangles? */
				if (v4s_signs(signs) != 15)
				{
					const v4h old  = v4h_load(row + x);
					/* Where we should preserve the contents of the depth buffer */
					const v4h keep = v4h_from_signs(signs);
					v4h z          = v4h_from_v4f(zs);

					if (compare == DEPTH_GREATER)
						z = v4h_max(v4h_andnot(z, keep), old);
					else if (compare == DEPTH_LESS)
						z = v4h_min(v4h_or(z, keep), old);
					else
						z = v4h_or(v4h_and(old, keep), v4h_andnot(z, keep));
					v4h_store(row + x, z);
#if LOW_Q
					v4h_store(row + draw->depthStride + x, z);
#endif
				}
				w12 = v4s_add(w12, step12x);
				w20 = v4s_add(w20, step20x);
				w01 = v4s_add(w01, step01x);
				zs  = v4f_add(zs, zstepx);
			}
			row12 = v4s_add(row12, step12y);
			row20 = v4s_add(row20, step20y);
			row01 = v4s_add(row01, step01y);
			zrow  = v4f_add(zrow, zstepy);
		}
	}
}

static void draw_screen_verts(u16 *depth, const depth_draw_t *draw, const s32 *tx, const s32 *ty, const float *tz, int count)
{
	int i;

	if (draw->prim == GE_PRIM_RECTANGLES)
	{
		/* Depth from the second vertex */
		for (i = 0; i < count; i += 2)
			draw_rect(depth, draw, tx[i], ty[i], tx[i + 1], ty[i + 1], (u16)tz[i + 1]);
		gpuStats.perFrame.numDepthRasterPrims += count / 2;
		return;
	}
	/* Batches of 4 triangles, as output by project_triangles() */
	switch (draw->compare)
	{
	case DEPTH_GREATER:
		for (i = 0; i < count; i += 12)
			draw_triangles4(depth, draw, tx + i, ty + i, tz + i, DEPTH_GREATER);
		break;
	case DEPTH_LESS:
		for (i = 0; i < count; i += 12)
			draw_triangles4(depth, draw, tx + i, ty + i, tz + i, DEPTH_LESS);
		break;
	default:
		for (i = 0; i < count; i += 12)
			draw_triangles4(depth, draw, tx + i, ty + i, tz + i, DEPTH_ALWAYS);
		break;
	}
}

static int project_rectangles(s32 *tx, s32 *ty, float *tz, const float *transformed, const u16 *inds, int count)
{
	int out = 0;
	int i, j;

	for (i = 0; i < count; i += 2)
	{
		const float *verts[2];

		verts[0] = transformed + inds[i] * 4;
		verts[1] = transformed + inds[i + 1] * 4;
		/* Ditch a rectangle with any vertex behind the 0 plane. */
		if (verts[0][3] < 0.0f || verts[1][3] < 0.0f)
			continue;

		for (j = 0; j < 2; j++, out++)
		{
			const v4f v = v4f_load(verts[j]);
			const v4f p = v4f_mul(v, v4f_recip(v4f_splat_lane(v, 3)));
			const v4s s = v4s_from_v4f(p);

			tx[out] = v4s_lane(s, 0);
			ty[out] = v4s_lane(s, 1);
			tz[out] = v4f_lane(v4f_min(v4f_max(p, v4f_zero()), v4f_splat(65535.0f)), 2);
		}
	}
	return out;
}

/* Add cheap pre-projection pre-checks for bad triangle here. Not much we can do safely other than checking W. */
static INLINE bool valid_vertex(const float *v)
{
	return !(v[3] <= 0.0f || v[2] <= 0.0f);
}

/* Projects one vertex of four triangles, whose x, y, z and w are then in a vector each. */
static INLINE void project4(v4f *x, v4f *y, v4f *z, const float *a, const float *b, const float *c, const float *d)
{
	v4f w = v4f_load(d);

	*x = v4f_load(a);
	*y = v4f_load(b);
	*z = v4f_load(c);
	v4f_transpose(x, y, z, &w);
	w  = v4f_recip(w);
	*x = v4f_mul(*x, w);
	*y = v4f_mul(*y, w);
	*z = v4f_mul(*z, w);
}

static int project_triangles(s32 *tx, s32 *ty, float *tz, const float *transformed, const u16 *inds, const depth_draw_t *draw)
{
	static const float nothing[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	/* Not exactly the same guardband as on the real PSP, but good enough to prevent 16-bit overflow in raster.
	 * This is slightly off-center since we are already in screen space, but whatever. */
	const v4s guardLow  = v4s_splat(-4096);
	const v4s guardHigh = v4s_splat(4096);
	const v4s scissorX1 = v4s_splat(draw->scissor.x1);
	const v4s scissorY1 = v4s_splat(draw->scissor.y1);
	const v4s scissorX2 = v4s_splat(draw->scissor.x2);
	const v4s scissorY2 = v4s_splat(draw->scissor.y2);
	const int flip      = draw->cullEnabled && draw->cullMode == GE_CULL_CW ? 3 : 0;
	const float *verts[15]; /* four triangles at a time! */
	int collected = 0;
	int out       = 0;
	int i;

	for (i = 0; i < draw->count; i += 3)
	{
		const float *v0 = transformed + inds[i] * 4;
		const float *v1 = transformed + inds[i + (1 ^ flip)] * 4;
		const float *v2 = transformed + inds[i + (2 ^ flip)] * 4;
		v4f x0, x1, x2, y0, y1, y2, z0, z1, z2, area;
		v4s minX, minY, maxX, maxY, empty, inside;

		/* Don't collect triangle if any vertex is beyond the planes. */
		if (valid_vertex(v0) && valid_vertex(v1) && valid_vertex(v2))
		{
			verts[collected]     = v0;
			verts[collected + 1] = v1;
			verts[collected + 2] = v2;
			collected           += 3;
			if (!draw->cullEnabled)
			{
				/* Add the reverse triangle too. We could alternatively handle culling later in the pipeline, but mainly
				 * Syphon Filter needs this (issue #21498) and this simplifies things. */
				verts[collected]     = v0;
				verts[collected + 1] = v2;
				verts[collected + 2] = v1;
				collected           += 3;
			}
		}
		else
			gpuStats.perFrame.numDepthRasterZCulled++;

		/* Zero out any remaining triangles at the end. */
		if (i >= draw->count - 3)
		{
			while (collected < 12)
				verts[collected++] = nothing;
		}
		if (collected < 12)
			continue;
		collected = 0;

		/* With culling off we emit two triangles per input triangle, so this is reachable. */
		if (out + 12 > MAX_SCREEN_VERTS)
			break;

		project4(&x0, &y0, &z0, verts[0], verts[3], verts[6], verts[9]);
		project4(&x1, &y1, &z1, verts[1], verts[4], verts[7], verts[10]);
		project4(&x2, &y2, &z2, verts[2], verts[5], verts[8], verts[11]);

		/* Check bounding box size. Cast to integer for crude rounding (and to approximately match the rasterizer). */
		minX = v4s_from_v4f(v4f_min(x0, v4f_min(x1, x2)));
		minY = v4s_from_v4f(v4f_min(y0, v4f_min(y1, y2)));
		maxX = v4s_from_v4f(v4f_max(x0, v4f_max(x1, x2)));
		maxY = v4s_from_v4f(v4f_max(y0, v4f_max(y1, y2)));

		/* If all are equal in any dimension, all four triangles are tiny nonsense and can be skipped early.
		 * Otherwise we just proceed to triangle setup with all four for now. */
		empty = v4s_or(v4s_eq(minX, maxX), v4s_eq(minY, maxY));
		if (v4s_signs(empty) == 15)
		{
			gpuStats.perFrame.numDepthEarlyBoxCulled += 4;
			continue;
		}

		/* Kill coordinates of triangles that are empty, poke outside the guardband, or are off-screen (not perfectly accurate).
		 * It's enough to smash one coordinate to make future checks (like the tri area check) fail. */
		inside = v4s_eq(empty, v4s_splat(0));
		inside = v4s_and(inside, v4s_and(v4s_and(v4s_gt(minX, guardLow), v4s_gt(guardHigh, maxX)), v4s_and(v4s_gt(minY, guardLow), v4s_gt(guardHigh, maxY))));
		inside = v4s_and(inside, v4s_and(v4s_and(v4s_gt(maxX, scissorX1), v4s_gt(scissorX2, minX)), v4s_and(v4s_gt(maxY, scissorY1), v4s_gt(scissorY2, minY))));
		x0     = v4f_and(x0, inside);
		x1     = v4f_and(x1, inside);
		x2     = v4f_and(x2, inside);

		/* Floating point double triangle area. Can't be reused for the integer-snapped raster reliably (though may work...)
		 * Still good for backface culling early and pretty cheap to compute. */
		area = v4f_sub(v4f_mul(v4f_sub(x1, x0), v4f_sub(y2, y0)), v4f_mul(v4f_sub(x2, x0), v4f_sub(y1, y0)));
		if (v4f_signs(v4f_sub(area, v4f_splat((float)MIN_TWICE_TRI_AREA))) == 15)
		{
			gpuStats.perFrame.numDepthRasterEarlySize += 4;
			continue;
		}

		v4s_store(tx + out, v4s_from_v4f(x0));
		v4s_store(tx + out + 4, v4s_from_v4f(x1));
		v4s_store(tx + out + 8, v4s_from_v4f(x2));
		v4s_store(ty + out, v4s_from_v4f(y0));
		v4s_store(ty + out + 4, v4s_from_v4f(y1));
		v4s_store(ty + out + 8, v4s_from_v4f(y2));
		v4f_store(tz + out, z0);
		v4f_store(tz + out + 4, z1);
		v4f_store(tz + out + 8, z2);
		out += 12;
	}
	return out;
}

bool depth_raster_begin(depth_raster_t *raster, GEPrimitiveType prim, int count, int numVerts)
{
	depth_draw_t *draw = &raster->draw;

	if (prim < GE_PRIM_TRIANGLES || prim > GE_PRIM_RECTANGLES)
		return false;

	if (gstate_is_mode_clear())
	{
		if (!gstate_is_clear_mode_depth_mask())
			return false;
		draw->compare = DEPTH_ALWAYS;
	}
	else
	{
		if (!gstate_is_depth_test_enabled() || !gstate_is_depth_write_enabled())
			return false;
		draw->compare = DEPTH_ALWAYS;
	}
	switch (gstate_depth_test_function())
	{
	case GE_COMP_ALWAYS:
		break;
	case GE_COMP_LEQUAL:
	case GE_COMP_LESS:
		if (!gstate_is_mode_clear())
			draw->compare = DEPTH_LESS;
		break;
	case GE_COMP_GEQUAL:
	case GE_COMP_GREATER:
		if (!gstate_is_mode_clear())
			draw->compare = DEPTH_GREATER;
		break;
	default:
		/* NEVER and EQUAL will never have a useful effect in Z-only raster. NOTEQUAL is highly unusual, let's just ignore it. */
		return false;
	}

	/* Can't add more. We need to flush. */
	if (raster->numVerts + numVerts > MAX_VERTS || raster->numIndices + count > MAX_INDICES)
		return false;

	draw->depthAddr   = gstate_depth_buf_raw_address() | 0x04000000;
	draw->depthStride = gstate_depth_buf_stride();
	draw->firstVertex = raster->numVerts;
	draw->firstIndex  = raster->numIndices;
	draw->count       = count;
	draw->cullEnabled = gstate_is_cull_enabled();
	draw->cullMode    = (u8)gstate_cull_mode();
	draw->prim        = prim;
	draw->scissor.x1  = gstate_scissor_x1();
	draw->scissor.y1  = gstate_scissor_y1();
	draw->scissor.x2  = gstate_scissor_x2();
	draw->scissor.y2  = gstate_scissor_y2();

	screen_matrix(raster->matrix);
	raster->numAdded = 0;
	return true;
}

void depth_raster_transform(depth_raster_t *raster, const void *verts, int lowerBound, int upperBound, const VertexDecoder *dec)
{
	const int count  = upperBound - lowerBound + 1;
	const int stride = dec->size;
	const u8 *src    = (const u8 *)verts + lowerBound * stride + dec->posoff;
	float *dest      = raster->transformed + (raster->draw.firstVertex + raster->numAdded) * 4;
	int i;

	switch (dec->fmt_ & GE_VTYPE_POS_MASK)
	{
	case GE_VTYPE_POS_FLOAT:
		for (i = 0; i < count; i++, src += stride)
			v4f_store(dest + i * 4, v4f_transform_44(v4f_load((const float *)src), raster->matrix));
		break;
	case GE_VTYPE_POS_16BIT:
		for (i = 0; i < count; i++, src += stride)
			v4f_store(dest + i * 4, v4f_transform_44(v4f_scale(v4f_from_s16((const s16 *)src), 1.0f / 32768.0f), raster->matrix));
		break;
	case GE_VTYPE_POS_8BIT:
		for (i = 0; i < count; i++, src += stride)
			v4f_store(dest + i * 4, v4f_transform_44(v4f_scale(v4f_from_s8((const s8 *)src), 1.0f / 128.0f), raster->matrix));
		break;
	default:
		break;
	}
	raster->numAdded += count;
}

void depth_raster_end(depth_raster_t *raster, const u16 *inds)
{
	const depth_draw_t *draw = &raster->draw;

	if (raster->numDraws == raster->maxDraws)
	{
		depth_draw_t *draws = (depth_draw_t *)realloc(raster->draws, raster->maxDraws * 2 * sizeof(*draws));

		if (!draws)
			return;
		raster->draws     = draws;
		raster->maxDraws *= 2;
	}
	memcpy(raster->indices + draw->firstIndex, inds, draw->count * sizeof(*inds));
	raster->numIndices               += draw->count;
	raster->numVerts                 += raster->numAdded;
	raster->draws[raster->numDraws++] = *draw;
}

void depth_raster_decoded(depth_raster_t *raster, GEPrimitiveType prim, const u8 *decoded, int numVerts, const VertexDecoder *dec, const u16 *inds, int count)
{
	const int stride = dec->decFmt.stride;
	float *dest;
	int i;

	/* TODO: Ditch skinned and morphed prims for now since we don't have a fast way to skin without running the full decoder. */
	if (!dec->throughmode && (dec->fmt_ & (GE_VTYPE_WEIGHT_MASK | GE_VTYPE_MORPHCOUNT_MASK)))
		return;
	if (!depth_raster_begin(raster, prim, count, numVerts))
		return;

	/* Decoded position format is always float3. */
	dest     = raster->transformed + raster->draw.firstVertex * 4;
	decoded += dec->decFmt.posoff;
	for (i = 0; i < numVerts; i++, decoded += stride)
	{
		const v4f pos = v4f_load((const float *)decoded);

		/* In through mode, a W of one makes projection a no-op, without branching. */
		v4f_store(dest + i * 4, dec->throughmode ? v4f_with_lane3(pos, v4f_splat(1.0f)) : v4f_transform_44(pos, raster->matrix));
	}
	raster->numAdded = numVerts;
	depth_raster_end(raster, inds);
}

void depth_raster_flush(depth_raster_t *raster)
{
	s32 *tx   = raster->screen;
	s32 *ty   = raster->screen + MAX_SCREEN_VERTS;
	float *tz = (float *)(raster->screen + MAX_SCREEN_VERTS * 2);
	int i;

	for (i = 0; i < raster->numDraws; i++)
	{
		const depth_draw_t *draw = &raster->draws[i];
		const float *verts       = raster->transformed + draw->firstVertex * 4;
		const u16 *inds          = raster->indices + draw->firstIndex;
		int count;

		if (draw->prim == GE_PRIM_RECTANGLES)
			count = project_rectangles(tx, ty, tz, verts, inds, draw->count);
		else
			count = project_triangles(tx, ty, tz, verts, inds, draw);
		if (count > 0 && IsValid4AlignedAddress(draw->depthAddr))
			draw_screen_verts((u16 *)GetPointerWriteUnchecked(draw->depthAddr), draw, tx, ty, tz, count);
	}

	raster->numIndices = 0;
	raster->numVerts   = 0;
	raster->numDraws   = 0;
}
