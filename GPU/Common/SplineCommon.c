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

#include <retro_posix_source.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <encodings/xxh3.h>
#include <retro_miscellaneous.h>

#include "Common/LogC.h"
#include "Common/Math/simd.h"
#include "Core/Config.h"
#include "GPU/GPUState.h"
#include "GPU/Common/SoftwareTransformCommon.h"
#include "GPU/Common/SplineCommon.h"
#include "GPU/Software/GEMath.h"

void curve_init(curve_t *curve, u32 op, bool spline)
{
	curve->spline       = spline;
	curve->ge_exact     = false;
	curve->patch_facing = gstate.patchfacing & 1;
	curve->prim         = gstate_patch_primitive_type();
	curve->tess_u       = gstate_patch_division_u();
	curve->tess_v       = gstate_patch_division_v();
	curve->num_points_u = op & 0xFF;
	curve->num_points_v = (op >> 8) & 0xFF;
	if (spline)
	{
		curve->num_patches_u = curve->num_points_u - 3;
		curve->num_patches_v = curve->num_points_v - 3;
		curve->type_u        = (op >> 16) & 3;
		curve->type_v        = (op >> 18) & 3;
	}
	else
	{
		curve->num_patches_u = (curve->num_points_u - 1) / 3;
		curve->num_patches_v = (curve->num_points_v - 1) / 3;
		curve->type_u        = 0;
		curve->type_v        = 0;
	}
}

/* How many vertices there are along one side: a spline's patches share theirs. */
static INLINE int side_vertices(bool spline, int patches, int tess)
{
	return spline ? patches * tess + 1 : patches * (tess + 1);
}

static int fit_tess(int tess)
{
	/* If specified as 0, uses 1. */
	if (tess < 1)
		tess = 1;
	switch (g_Config.iSplineBezierQuality)
	{
	case SPLINE_QUALITY_LOW:
		return 2;
	case SPLINE_QUALITY_MEDIUM:
		/* Don't cut below 2, though. */
		return tess > 2 ? (tess + 1) / 2 : tess;
	default:
		return tess;
	}
}

void curve_fit(curve_t *curve, int max_vertices)
{
	curve->tess_u = fit_tess(curve->tess_u);
	curve->tess_v = fit_tess(curve->tess_v);
	/* Downsample until it fits, in case crazy tessellation factors are sent. Only the larger factor, so a lopsided
	 * patch keeps at least one step along its short axis. */
	while (side_vertices(curve->spline, curve->num_patches_u, curve->tess_u) * side_vertices(curve->spline, curve->num_patches_v, curve->tess_v) > max_vertices
			&& (curve->tess_u > 1 || curve->tess_v > 1))
	{
		if (curve->tess_u >= curve->tess_v)
			curve->tess_u--;
		else
			curve->tess_v--;
	}
}

static u16 *write_grid(u16 *out, GEPatchPrimType prim, int num_u, int num_v, int first)
{
	int u, v;

	for (v = 0; v < num_v; v++)
	{
		for (u = 0; u < num_u; u++, out += 6)
		{
			const u16 tl = (u16)(first + v * (num_u + 1) + u);
			const u16 bl = (u16)(tl + num_u + 1);

			/* As lines, a zigzag per quad: left edge down, the diagonal up to the top right, right edge down (gpu/probe exp175,
			 * exact: line colors and lit start pixels show the directions, and overlapping pixels the order). */
			out[0] = tl;
			out[1] = bl;
			out[2] = prim == GE_PATCHPRIM_LINES ? bl : (u16)(tl + 1);
			out[3] = (u16)(tl + 1);
			out[4] = prim == GE_PATCHPRIM_LINES ? (u16)(tl + 1) : bl;
			out[5] = (u16)(bl + 1);
		}
	}
	return out;
}

static void write_indices(curve_output_t *output, const curve_t *curve)
{
	u16 *out = output->indices;
	int u, v;

	if (curve->spline)
		out = write_grid(out, curve->prim, curve->num_patches_u * curve->tess_u, curve->num_patches_v * curve->tess_v, 0);
	else
	{
		const int per_patch = (curve->tess_u + 1) * (curve->tess_v + 1);

		for (u = 0; u < curve->num_patches_u; u++)
			for (v = 0; v < curve->num_patches_v; v++)
				out = write_grid(out, curve->prim, curve->tess_u, curve->tess_v, (v * curve->num_patches_u + u) * per_patch);
	}
	output->count = (int)(out - output->indices);
}

/* Shade mapping uses the normal even with lighting off (gpu/probe exp143). */
static bool needs_normals(u32 vertType)
{
	return (vertType & GE_VTYPE_NRM_MASK) != 0 || gstate_is_lighting_enabled() || gstate_uv_gen_mode() == GE_TEXMAP_ENVIRONMENT_MAP;
}

/* Memory that is kept, and only grows: curves are tessellated on the GE thread alone. */
static void *shared_scratch;
static size_t shared_scratch_size;

static void *grow_scratch(size_t size)
{
	if (shared_scratch_size < size)
	{
		free(shared_scratch);
		shared_scratch      = malloc(size);
		shared_scratch_size = shared_scratch ? size : 0;
	}
	return shared_scratch;
}

/* The GE's evaluation
 *
 * Bezier patches as it does them (gpu/probe exp48-51, exp139-140, bit exact): the parameter is k/256,
 * rounded toward the middle of the patch, and columns (v) are evaluated before rows (u), by de Casteljau.
 * Positions and texture coordinates: each lerp in 16-bit fixed point at the larger operand's exponent, both
 * operands truncated toward zero to that grid, then a + floor((b - a) k / 256). At k = 0 or 256 a lerp passes
 * its operand through unchanged. Colors: the same lerp on (c << 7) | 0x7F per channel, result >> 7.
 * Normals (exp142-143): the cross product (as the matrix unit sums it) of two tangents, each the difference of
 * the de Casteljau's last two points: along u, the row's; along v, those of the columns evaluated along u.
 *
 * Splines (gpu/probe exp144-145, bit exact): de Boor at t = k/256 (k as for Bezier) with the same lerps.
 * Each blending factor (t - K[i]) / span comes from the nearer of its two knots, in 1/256: floor(d / span) from
 * the left one, 256 - floor(d / span) from the right. A segment's last point is the next one's first (k = 0). An
 * open end repeats its knot four times, a closed one keeps the unit spacing. With all six factors the same, k,
 * it's de Casteljau. */
typedef struct ge_param_t
{
	/* Of the four control points */
	int first;
	/* Three lerps of those, two of the results and the last one */
	int alpha[6];
	/* The texture coordinate, if it's generated (exp140) */
	float coord;
} ge_param_t;

/* One control column of a patch evaluated at some v */
typedef struct ge_column_t
{
	float pos[3];
	/* The last two points, for the normal */
	float ab[3];
	float bc[3];
	float tex[2];
	/* 15 bits */
	int col[4];
} ge_column_t;

static int ge_param256(int i, int n)
{
	return 2 * i <= n ? (256 * i) / n : 256 - (256 * (n - i)) / n;
}

static int spline_knot(int i, int patches, int type)
{
	if (i < 3 && (type & 1))
		return 0;
	if (i > patches + 3 && (type & 2))
		return patches;
	return i - 3;
}

static void ge_param(ge_param_t *param, bool spline, int index, int tess, int patches, int type)
{
	/* Level 1 for knots l-2, l-1, l, level 2 for l-1, l, level 3 for l, with l = segment + 3 */
	static const int knots[6]  = { 1, 2, 3, 2, 3, 3 };
	static const int levels[6] = { 1, 1, 1, 2, 2, 3 };
	int segment                = index / (spline ? tess : tess + 1);
	int k                      = ge_param256(index % (spline ? tess : tess + 1), tess);
	int n;

	if (segment == patches)
	{
		segment = patches - 1;
		k       = 256;
	}
	param->first = spline ? segment : segment * 3;
	param->coord = segment + k * (1.0f / 256.0f);
	for (n = 0; n < 6; n++)
	{
		if (spline)
		{
			const int i     = segment + knots[n];
			const int start = spline_knot(i, patches, type);
			const int span  = spline_knot(i + 4 - levels[n], patches, type) - start;
			const int left  = 256 * (segment - start) + k;
			const int right = 256 * span - left;

			param->alpha[n] = span == 0 ? 0 : (left <= right ? left / span : 256 - right / span);
		}
		else
			param->alpha[n] = k;
	}
}

/* A mantissa of 24 bits shifted to 16 at a larger exponent, truncated toward zero */
static INLINE int to_fixed16(u32 bits, int exponent, int largest)
{
	int m;

	if (exponent == 0 || largest - exponent >= 16)
		return 0;
	m = (int)(((bits & 0x7FFFFF) | 0x800000) >> (largest - exponent + 8));
	return (bits & 0x80000000) ? -m : m;
}

static float ge_lerp(float a, float b, int k)
{
	u32 ba, bb, bits;
	int ea, eb, e, fa, fb, r;
	float scale;

	if (k == 0)
		return a;
	if (k == 256)
		return b;
	memcpy(&ba, &a, sizeof(ba));
	memcpy(&bb, &b, sizeof(bb));
	ea = (ba >> 23) & 0xFF;
	eb = (bb >> 23) & 0xFF;
	e  = MAX(ea, eb);
	if (e == 0)
		return 0.0f;
	fa = to_fixed16(ba, ea, e);
	fb = to_fixed16(bb, eb, e);
	r  = fa + (((fb - fa) * k) >> 8);
	/* r * 2^(e - 127 - 15), exact */
	if (e <= 15)
		return ldexpf((float)r, e - 127 - 15);
	bits = (u32)(e - 15) << 23;
	memcpy(&scale, &bits, sizeof(scale));
	return (float)r * scale;
}

/* Also gives the last two points, which the normal's tangents come from. */
static float ge_eval(const float *p, const int *alpha, float *ab, float *bc)
{
	const float a = ge_lerp(p[0], p[1], alpha[0]);
	const float b = ge_lerp(p[1], p[2], alpha[1]);
	const float c = ge_lerp(p[2], p[3], alpha[2]);

	*ab = ge_lerp(a, b, alpha[3]);
	*bc = ge_lerp(b, c, alpha[4]);
	return ge_lerp(*ab, *bc, alpha[5]);
}

static INLINE int ge_lerp_color(int a, int b, int k)
{
	return a + (((b - a) * k) >> 8);
}

static int ge_eval_color(const int *p, const int *alpha)
{
	const int a = ge_lerp_color(p[0], p[1], alpha[0]);
	const int b = ge_lerp_color(p[1], p[2], alpha[1]);
	const int c = ge_lerp_color(p[2], p[3], alpha[2]);

	return ge_lerp_color(ge_lerp_color(a, b, alpha[3]), ge_lerp_color(b, c, alpha[4]), alpha[5]);
}

static void ge_eval_column(ge_column_t *column, const SimpleVertex *const *points, int stride, const ge_param_t *param, bool sampleTex, bool sampleCol)
{
	const SimpleVertex *v[4];
	float p[4], unused[2];
	int c[4];
	int i, j;

	for (i = 0; i < 4; i++)
		v[i] = points[(param->first + i) * stride];
	for (j = 0; j < 3; j++)
	{
		for (i = 0; i < 4; i++)
			p[i] = v[i]->pos[j];
		column->pos[j] = ge_eval(p, param->alpha, &column->ab[j], &column->bc[j]);
	}
	for (j = 0; sampleTex && j < 2; j++)
	{
		for (i = 0; i < 4; i++)
			p[i] = v[i]->uv[j];
		column->tex[j] = ge_eval(p, param->alpha, &unused[0], &unused[1]);
	}
	for (j = 0; sampleCol && j < 4; j++)
	{
		for (i = 0; i < 4; i++)
			c[i] = (v[i]->color[j] << 7) | 0x7F;
		column->col[j] = ge_eval_color(c, param->alpha);
	}
}

static void ge_eval_vertex(SimpleVertex *vert, const ge_column_t *cols, const ge_param_t *param, bool sampleNrm, bool sampleTex, bool sampleCol)
{
	float tangentU[3], tangentV[3], p[4], q[4], ab, bc, unused[2];
	int c[4];
	int i, j;

	for (j = 0; j < 3; j++)
	{
		for (i = 0; i < 4; i++)
			p[i] = cols[i].pos[j];
		vert->pos[j] = ge_eval(p, param->alpha, &ab, &bc);
		if (!sampleNrm)
			continue;
		tangentU[j] = GEAdd(bc, -ab);
		for (i = 0; i < 4; i++)
		{
			p[i] = cols[i].bc[j];
			q[i] = cols[i].ab[j];
		}
		tangentV[j] = GEAdd(ge_eval(p, param->alpha, &unused[0], &unused[1]), -ge_eval(q, param->alpha, &unused[0], &unused[1]));
	}

	if (sampleCol)
	{
		for (j = 0; j < 4; j++)
		{
			for (i = 0; i < 4; i++)
				c[i] = cols[i].col[j];
			vert->color[j] = (u8)(ge_eval_color(c, param->alpha) >> 7);
		}
	}
	for (j = 0; sampleTex && j < 2; j++)
	{
		for (i = 0; i < 4; i++)
			p[i] = cols[i].tex[j];
		vert->uv[j] = ge_eval(p, param->alpha, &unused[0], &unused[1]);
	}

	/* Unnormalized: lighting normalizes it. Vertex normals are unused (exp142). */
	for (j = 0; sampleNrm && j < 3; j++)
	{
		const int j1 = (j + 1) % 3;
		const int j2 = (j + 2) % 3;
		GERowTerm terms[2];

		terms[0]     = GEProduct(tangentU[j1], tangentV[j2]);
		terms[1]     = GEProduct(-tangentU[j2], tangentV[j1]);
		vert->nrm[j] = GERowSum(terms, 2);
	}
}

static bool tessellate_ge(const curve_output_t *output, const curve_t *curve, const SimpleVertex *const *points, bool sampleNrm, bool sampleTex, bool sampleCol)
{
	const int nu         = side_vertices(curve->spline, curve->num_patches_u, curve->tess_u);
	const int nv         = side_vertices(curve->spline, curve->num_patches_v, curve->tess_v);
	const int num_points = curve->num_points_u;
	ge_column_t *columns = (ge_column_t *)grow_scratch(num_points * sizeof(ge_column_t) + nu * sizeof(ge_param_t));
	ge_param_t *params   = (ge_param_t *)(columns + num_points);
	int u, v, c;

	if (!columns)
		return false;
	for (u = 0; u < nu; u++)
		ge_param(&params[u], curve->spline, u, curve->tess_u, curve->num_patches_u, curve->type_u);

	for (v = 0; v < nv; v++)
	{
		ge_param_t param;

		ge_param(&param, curve->spline, v, curve->tess_v, curve->num_patches_v, curve->type_v);
		for (c = 0; c < params[nu - 1].first + 4; c++)
			ge_eval_column(&columns[c], points + c, num_points, &param, sampleTex, sampleCol);

		for (u = 0; u < nu; u++)
		{
			SimpleVertex *vert;
			int index = v * nu + u;

			if (!curve->spline)
			{
				const int side_u = curve->tess_u + 1;
				const int side_v = curve->tess_v + 1;
				const int patch  = v / side_v * curve->num_patches_u + u / side_u;

				index = patch * side_u * side_v + v % side_v * side_u + u % side_u;
			}
			vert             = &output->vertices[index];
			vert->uv[0]      = params[u].coord;
			vert->uv[1]      = param.coord;
			vert->color_32   = points[0]->color_32;
			vert->nrm[0]     = 0.0f;
			vert->nrm[1]     = 0.0f;
			vert->nrm[2]     = 1.0f;
			ge_eval_vertex(vert, columns + params[u].first, &params[u], sampleNrm, sampleTex, sampleCol);
			if (sampleNrm && curve->patch_facing)
			{
				for (c = 0; c < 3; c++)
					vert->nrm[c] *= -1.0f;
			}
		}
	}
	return true;
}

/* The faster evaluation: weights of the four control points at every step, which are kept by what they depend on */
typedef struct weight_t
{
	float basis[4];
	float deriv[4];
} weight_t;

typedef struct weights_t
{
	struct weights_t *next;
	u32 key;
	weight_t at[1];
} weights_t;

#define WEIGHT_BUCKETS 64
static weights_t *shared_weights[WEIGHT_BUCKETS];

/* Bernstein's polynomials */
static void bezier_weights(weight_t *weight, float t)
{
	weight->basis[0] = (1 - t) * (1 - t) * (1 - t);
	weight->basis[1] = 3 * t * (1 - t) * (1 - t);
	weight->basis[2] = 3 * t * t * (1 - t);
	weight->basis[3] = t * t * t;

	weight->deriv[0] = -3 * (1 - t) * (1 - t);
	weight->deriv[1] = 9 * t * t - 12 * t + 3;
	weight->deriv[2] = 3 * (2 - 3 * t) * t;
	weight->deriv[3] = 3 * t * t;
}

/* One over the distances between knots, named after the two */
typedef struct knot_div_t
{
	float k3_0;
	float k4_1;
	float k5_2;
	float k3_1;
	float k4_2;
} knot_div_t;

static void spline_divisors(knot_div_t *div, int patch, int patches, int type)
{
	div->k3_0 = 1.0f / 3.0f;
	div->k4_1 = 1.0f / 3.0f;
	div->k5_2 = 1.0f / 3.0f;
	div->k3_1 = 1.0f / 2.0f;
	div->k4_2 = 1.0f / 2.0f;
	/* The first edge is open */
	if (type & 1)
	{
		if (patch == 0)
		{
			div->k3_0 = 1.0f;
			div->k4_1 = 1.0f / 2.0f;
			div->k3_1 = 1.0f;
		}
		else if (patch == 1)
			div->k3_0 = 1.0f / 2.0f;
	}
	/* The last edge is open */
	if (type & 2)
	{
		if (patch == patches - 1)
		{
			/* With a single patch whose first edge is open too, that knot interval is 1, not 2. */
			div->k4_1 = (patches == 1 && (type & 1)) ? 1.0f : 1.0f / 2.0f;
			div->k5_2 = 1.0f;
			div->k4_2 = 1.0f;
		}
		else if (patch == patches - 2)
			div->k5_2 = 1.0f / 2.0f;
	}
}

static void spline_weights(weight_t *weight, float t, int patch, const knot_div_t *div, bool open)
{
	/* The distance from three knots, of which an open edge has the first two at 0 */
	const float t0  = t - (open && patch < 2 ? 0.0f : (float)(patch - 2));
	const float t1  = t - (open && patch < 1 ? 0.0f : (float)(patch - 1));
	const float t2  = t - (float)patch;
	const float f30 = t0 * div->k3_0;
	const float f41 = t1 * div->k4_1;
	const float f52 = t2 * div->k5_2;
	const float f31 = t1 * div->k3_1;
	const float f42 = t2 * div->k4_2;
	const float f32 = t2;
	const float a   = (1 - f30) * (1 - f31);
	const float b   = f31 * f41;
	const float c   = (1 - f41) * (1 - f42);
	const float d   = f42 * f52;
	const float d30 = (1 - f31) * (1 - f32) * div->k3_0;
	const float d41 = (f31 * (1 - f32) + (1 - f42) * f32) * div->k4_1;
	const float d52 = f42 * f32 * div->k5_2;

	weight->basis[0] = a * (1 - f32);
	weight->basis[1] = 1 - a - b + ((a + b + c - 1) * f32);
	weight->basis[2] = b + ((1 - b - c - d) * f32);
	weight->basis[3] = d * f32;

	weight->deriv[0] = 3 * (0 - d30);
	weight->deriv[1] = 3 * (d30 - d41);
	weight->deriv[2] = 3 * (d41 - d52);
	weight->deriv[3] = 3 * (d52 - 0);
}

static const weight_t *find_weights(bool spline, int tess, int patches, int type)
{
	const u32 key      = spline ? tess | patches << 8 | type << 16 | 1u << 31 : (u32)tess;
	weights_t **bucket = &shared_weights[(key ^ (key >> 8) ^ (key >> 16)) % WEIGHT_BUCKETS];
	const int count    = spline ? tess * patches + 1 : tess + 1;
	const float scale  = 1.0f / (float)tess;
	weights_t *weights;
	int i, j;

	for (weights = *bucket; weights; weights = weights->next)
		if (weights->key == key)
			return weights->at;

	weights = (weights_t *)malloc(sizeof(*weights) + (count - 1) * sizeof(weight_t));
	if (!weights)
		return NULL;
	if (spline)
	{
		for (i = 0; i < patches; i++)
		{
			knot_div_t div;

			spline_divisors(&div, i, patches, type);
			for (j = i == 0 ? 0 : 1; j <= tess; j++)
				spline_weights(&weights->at[i * tess + j], (float)(i * tess + j) * scale, i, &div, (type & 1) != 0);
		}
	}
	else
	{
		for (i = 0; i < count; i++)
			bezier_weights(&weights->at[i], (float)i * scale);
	}
	weights->key  = key;
	weights->next = *bucket;
	*bucket       = weights;
	return weights->at;
}

static FORCE_INLINE v4f sample(const v4f *p, const float *weights)
{
	return v4f_add(v4f_add(v4f_add(v4f_scale(p[0], weights[0]), v4f_scale(p[1], weights[1])), v4f_scale(p[2], weights[2])), v4f_scale(p[3], weights[3]));
}

/* The four rows of control points at one u */
static FORCE_INLINE void sample_rows(v4f *rows, const v4f *points, int stride, const float *weights)
{
	rows[0] = sample(points, weights);
	rows[1] = sample(points + stride, weights);
	rows[2] = sample(points + stride * 2, weights);
	rows[3] = sample(points + stride * 3, weights);
}

static INLINE void cross(float *dest, const float *a, const float *b)
{
	dest[0] = a[1] * b[2] - a[2] * b[1];
	dest[1] = a[2] * b[0] - a[0] * b[2];
	dest[2] = a[0] * b[1] - a[1] * b[0];
}

/* The normal from the positions' and their derivatives' rows. start_u is whether it's nearer to the u edge at 0. */
static INLINE void sample_normal(float *nrm, const v4f *pos, const v4f *deriv, const weight_t *weight, bool start_u, bool start_v)
{
	float derivU[4], derivV[4], derivUV[4];
	bool negate = false;
	float lenU, lenV;
	int i;

	v4f_store(derivU, sample(deriv, weight->basis));
	v4f_store(derivV, sample(pos, weight->deriv));
	lenU = vec3_dot(derivU, derivU);
	lenV = vec3_dot(derivV, derivV);
	if (MIN(lenU, lenV) <= 1e-8f * MAX(lenU, lenV))
	{
		/* A pole: a patch edge whose control points all meet at one point, like the top
		 * of a dome. One derivative vanishes there, so the cross product is zero, or with
		 * animated control points just rounding noise, and the normal would be NaN or
		 * random (dark patches on Pac-Man Arrangement's ghosts, #12354). Use the limit
		 * instead: next to an edge where dP/dv = 0, dP/dv ~ (u - u_edge) * d2P/dudv. */
		v4f_store(derivUV, sample(deriv, weight->deriv));
		if (lenV <= lenU)
		{
			cross(nrm, derivU, derivUV);
			negate = !start_u;
		}
		else
		{
			cross(nrm, derivUV, derivV);
			negate = !start_v;
		}
	}
	else
		cross(nrm, derivU, derivV);
	for (i = 0; negate && i < 3; i++)
		nrm[i] = -nrm[i];
	vec3_normalize_or_001(nrm);
}

/* With constant flags, for a loop with little to decide */
static FORCE_INLINE void tessellate_with(const curve_output_t *output, const curve_t *curve, const v4f *pos, const v4f *tex, const v4f *col, u32 color, const weight_t *weights_u, const weight_t *weights_v, bool sampleNrm, bool sampleTex, bool sampleCol)
{
	const int tess_u   = curve->tess_u;
	const int tess_v   = curve->tess_v;
	const int stride   = curve->num_points_u;
	const float inv_u  = 1.0f / (float)tess_u;
	const float inv_v  = 1.0f / (float)tess_v;
	/* Vertices from one row to the next */
	const int row_size = curve->spline ? curve->num_patches_u * tess_u + 1 : tess_u + 1;
	int patch_u, patch_v, u, v, i;

	for (patch_u = 0; patch_u < curve->num_patches_u; patch_u++)
	{
		for (patch_v = 0; patch_v < curve->num_patches_v; patch_v++)
		{
			const weight_t *wu     = weights_u;
			const weight_t *wv     = weights_v;
			SimpleVertex *vertices = output->vertices;
			int point              = patch_v * 3 * stride + patch_u * 3;

			/* A spline's patches share an edge, which is drawn once. */
			if (curve->spline)
			{
				point     = patch_v * stride + patch_u;
				wu       += patch_u * tess_u;
				wv       += patch_v * tess_v;
				vertices += patch_v * tess_v * row_size + patch_u * tess_u;
			}
			else
				vertices += (patch_v * curve->num_patches_u + patch_u) * (tess_u + 1) * (tess_v + 1);

			for (u = curve->spline && patch_u ? 1 : 0; u <= tess_u; u++)
			{
				v4f pos_rows[4], deriv_rows[4], tex_rows[4], col_rows[4];

				sample_rows(pos_rows, pos + point, stride, wu[u].basis);
				if (sampleNrm)
					sample_rows(deriv_rows, pos + point, stride, wu[u].deriv);
				if (sampleTex)
					sample_rows(tex_rows, tex + point, stride, wu[u].basis);
				if (sampleCol)
					sample_rows(col_rows, col + point, stride, wu[u].basis);

				for (v = curve->spline && patch_v ? 1 : 0; v <= tess_v; v++)
				{
					SimpleVertex *vert = &vertices[v * row_size + u];

					v4f_store3(vert->pos, sample(pos_rows, wv[v].basis));
					vert->color_32 = sampleCol ? v4f_to_rgba(sample(col_rows, wv[v].basis)) : color;
					if (sampleTex)
					{
						const v4f uv = sample(tex_rows, wv[v].basis);

						vert->uv[0] = v4f_lane(uv, 0);
						vert->uv[1] = v4f_lane(uv, 1);
					}
					else
					{
						/* Generate texcoord */
						vert->uv[0] = patch_u + u * inv_u;
						vert->uv[1] = patch_v + v * inv_v;
					}
					if (sampleNrm)
					{
						sample_normal(vert->nrm, pos_rows, deriv_rows, &wv[v], u * 2 <= tess_u, v * 2 <= tess_v);
						if (curve->patch_facing)
						{
							for (i = 0; i < 3; i++)
								vert->nrm[i] *= -1.0f;
						}
					}
					else
					{
						vert->nrm[0] = 0.0f;
						vert->nrm[1] = 0.0f;
						vert->nrm[2] = 1.0f;
					}
				}
			}
		}
	}
}

void curve_tessellate(curve_output_t *output, const curve_t *curve, u32 vertType, const SimpleVertex *const *points, void *scratch)
{
	const int num_points = curve->num_points_u * curve->num_points_v;
	const u32 color      = points[0]->color_32;
	const bool sampleNrm = needs_normals(vertType);
	const bool sampleTex = (vertType & GE_VTYPE_TC_MASK) != 0;
	const bool sampleCol = (vertType & GE_VTYPE_COL_MASK) != 0;
	const weight_t *wu, *wv;
	v4f *pos = (v4f *)scratch;
	v4f *tex = pos + num_points;
	v4f *col = tex + num_points;
	int i;

	output->count = 0;
	if (curve->ge_exact)
	{
		if (tessellate_ge(output, curve, points, sampleNrm, sampleTex, sampleCol))
			write_indices(output, curve);
		return;
	}

	wu = find_weights(curve->spline, curve->tess_u, curve->num_patches_u, curve->type_u);
	wv = find_weights(curve->spline, curve->tess_v, curve->num_patches_v, curve->type_v);
	if (!wu || !wv)
		return;
	for (i = 0; i < num_points; i++)
	{
		const SimpleVertex *p = points[i];

		pos[i] = v4f_set(p->pos[0], p->pos[1], p->pos[2], 0.0f);
		tex[i] = v4f_set(p->uv[0], p->uv[1], 0.0f, 0.0f);
		col[i] = v4f_from_rgba(p->color_32);
	}

#define TESSELLATE(nrm, uv, rgba) tessellate_with(output, curve, pos, tex, col, color, wu, wv, nrm, uv, rgba); break
	switch ((sampleNrm ? 1 : 0) | (sampleTex ? 2 : 0) | (sampleCol ? 4 : 0))
	{
	case 0: TESSELLATE(false, false, false);
	case 1: TESSELLATE(true, false, false);
	case 2: TESSELLATE(false, true, false);
	case 3: TESSELLATE(true, true, false);
	case 4: TESSELLATE(false, false, true);
	case 5: TESSELLATE(true, false, true);
	case 6: TESSELLATE(false, true, true);
	case 7: TESSELLATE(true, true, true);
	}
#undef TESSELLATE
	write_indices(output, curve);
}

void curve_free_shared(void)
{
	int i;

	for (i = 0; i < WEIGHT_BUCKETS; i++)
	{
		while (shared_weights[i])
		{
			weights_t *weights = shared_weights[i];

			shared_weights[i] = weights->next;
			free(weights);
		}
	}
	free(shared_scratch);
	shared_scratch      = NULL;
	shared_scratch_size = 0;
}

/* Tessellated curves, by everything the tessellation reads: the control points as it sees them
 * and the surface. Games draw the same patches frame after frame - Pursuit Force a thousand a
 * frame - and tessellating them took about as long as the rest of drawing them together.
 * A curve is stored once it is drawn again in a later frame, so control points that change
 * every frame cost a hash and a lookup and nothing more - and when hardly anything is found for
 * a while, the cache stands aside for a few seconds before trying again. Entries not used for a
 * couple of seconds go, and the whole cache stays within a fixed size. */
#define AGE_FRAMES 120
#define MAX_BYTES (16 * 1024 * 1024)
#define SEEN_SLOTS 4096
#define CACHE_BUCKETS 4096
#define PROBE_FRAMES 16
#define BYPASS_FRAMES 240

/* No padding, as it's compared and hashed */
typedef struct cache_params_t
{
	u32 origVertType;
	u32 vertType;
	u32 spline;
	u32 tessU, tessV;
	u32 pointsU, pointsV;
	u32 typeU, typeV;
	u32 prim;
	u32 patchFacing;
	u32 normals;
} cache_params_t;

/* Followed by the control points, the vertices and the indices */
typedef struct cache_entry_t
{
	/* In the bucket */
	struct cache_entry_t *next;
	/* Of all, for the sweep */
	struct cache_entry_t *next_all;
	u64 hash;
	cache_params_t params;
	int numPoints;
	int numVerts;
	int count;
	int lastUsed;
	size_t bytes;
} cache_entry_t;

typedef struct seen_t
{
	u64 hash;
	int frame;
} seen_t;

struct curve_cache_t
{
	cache_entry_t *buckets[CACHE_BUCKETS];
	cache_entry_t *all;
	seen_t seen[SEEN_SLOTS];
	size_t bytes;
	int lastSweep;
	int windowStart;
	int lookups;
	int hits;
	bool bypass;
};

static INLINE SimpleVertex *entry_points(cache_entry_t *entry) { return (SimpleVertex *)(entry + 1); }
static INLINE SimpleVertex *entry_vertices(cache_entry_t *entry) { return entry_points(entry) + entry->numPoints; }
static INLINE u16 *entry_indices(cache_entry_t *entry) { return (u16 *)(entry_vertices(entry) + entry->numVerts); }

static INLINE cache_entry_t **cache_bucket(curve_cache_t *cache, u64 hash)
{
	return &cache->buckets[(hash ^ (hash >> 32)) % CACHE_BUCKETS];
}

void curve_cache_free(curve_cache_t *cache)
{
	if (!cache)
		return;
	while (cache->all)
	{
		cache_entry_t *entry = cache->all;

		cache->all = entry->next_all;
		free(entry);
	}
	free(cache);
}

/* Whether to look curves up at all this frame. A window of PROBE_FRAMES that finds less than
 * one in sixteen is followed by BYPASS_FRAMES without lookups. */
static bool cache_active(curve_cache_t *cache, int frame)
{
	if (frame < cache->windowStart || frame - cache->windowStart >= (cache->bypass ? BYPASS_FRAMES : PROBE_FRAMES))
	{
		cache->bypass      = !cache->bypass && cache->lookups >= 256 && cache->hits * 16 < cache->lookups;
		cache->windowStart = frame;
		cache->lookups     = 0;
		cache->hits        = 0;
	}
	return !cache->bypass;
}

/* Drops the entries not used in the last frames. */
static void cache_sweep(curve_cache_t *cache, int frame, int maxAge)
{
	cache_entry_t **link = &cache->all;

	cache->lastSweep = frame;
	while (*link)
	{
		cache_entry_t *entry = *link;
		cache_entry_t **in_bucket;

		/* The flip count starts again from zero with a new game. */
		if (frame - entry->lastUsed <= maxAge && frame >= entry->lastUsed)
		{
			link = &entry->next_all;
			continue;
		}
		for (in_bucket = cache_bucket(cache, entry->hash); *in_bucket != entry; in_bucket = &(*in_bucket)->next)
		{
		}
		*in_bucket    = entry->next;
		*link         = entry->next_all;
		cache->bytes -= entry->bytes;
		free(entry);
	}
}

static cache_entry_t *cache_find(curve_cache_t *cache, u64 hash, const cache_params_t *params, const SimpleVertex *points, int numPoints, int frame)
{
	cache_entry_t *entry;

	if (frame != cache->lastSweep)
		cache_sweep(cache, frame, AGE_FRAMES);
	cache->lookups++;
	for (entry = *cache_bucket(cache, hash); entry; entry = entry->next)
	{
		if (entry->hash == hash && entry->numPoints == numPoints && memcmp(&entry->params, params, sizeof(*params)) == 0
				&& memcmp(entry_points(entry), points, numPoints * sizeof(*points)) == 0)
		{
			entry->lastUsed = frame;
			cache->hits++;
			return entry;
		}
	}
	return NULL;
}

/* Whether the curve was drawn in an earlier frame too, and is worth keeping now. Remembers
 * hashes in a small table without chains: a slot taken by another curve just forgets one. */
static bool cache_seen_earlier(curve_cache_t *cache, u64 hash, int frame)
{
	seen_t *slot = &cache->seen[(hash ^ (hash >> 32)) % SEEN_SLOTS];

	if (slot->hash == hash)
		return slot->frame != frame;
	slot->hash  = hash;
	slot->frame = frame;
	return false;
}

static void cache_add(curve_cache_t *cache, u64 hash, const cache_params_t *params, const SimpleVertex *points, int numPoints, const curve_output_t *output, int numVerts, int frame)
{
	const size_t bytes     = sizeof(cache_entry_t) + (numPoints + numVerts) * sizeof(SimpleVertex) + output->count * sizeof(u16);
	cache_entry_t **bucket = cache_bucket(cache, hash);
	cache_entry_t *entry;

	if (bytes > MAX_BYTES / 16)
		return;
	/* Make room from what this frame and the last didn't draw. */
	if (cache->bytes + bytes > MAX_BYTES)
		cache_sweep(cache, frame, 1);
	if (cache->bytes + bytes > MAX_BYTES)
		return;
	entry = (cache_entry_t *)malloc(bytes);
	if (!entry)
		return;
	entry->hash      = hash;
	entry->params    = *params;
	entry->numPoints = numPoints;
	entry->numVerts  = numVerts;
	entry->count     = output->count;
	entry->lastUsed  = frame;
	entry->bytes     = bytes;
	memcpy(entry_points(entry), points, numPoints * sizeof(SimpleVertex));
	memcpy(entry_vertices(entry), output->vertices, numVerts * sizeof(SimpleVertex));
	memcpy(entry_indices(entry), output->indices, output->count * sizeof(u16));
	entry->next      = *bucket;
	*bucket          = entry;
	entry->next_all  = cache->all;
	cache->all       = entry;
	cache->bytes    += bytes;
}

/* What the scratch memory has left */
typedef struct arena_t
{
	u8 *pos;
	size_t left;
} arena_t;

static void *arena_take(arena_t *arena, size_t size)
{
	u8 *pos = arena->pos;

	size = (size + 15) & ~(size_t)15;
	if (size > arena->left)
		return NULL;
	arena->pos  += size;
	arena->left -= size;
	return pos;
}

u32 curve_build(curve_output_t *output, curve_t *curve, curve_cache_t **cache_at, u8 *scratch, size_t scratch_size, int max_vertices, const void *control_points, const void *indices, const VertexDecoder *dec, u32 vertType)
{
	const int num_points  = curve->num_points_u * curve->num_points_v;
	const int frame       = gpuStats.totals.numFlips;
	curve_cache_t *cache  = NULL;
	cache_entry_t *cached = NULL;
	SimpleVertex *key     = NULL;
	u16 lower             = 0;
	u16 upper             = (u16)(num_points - 1);
	const SimpleVertex **points;
	SimpleVertex *simplified;
	cache_params_t params;
	UVScale uvScale;
	arena_t arena;
	void *decoded, *values;
	u32 newType;
	u64 hash = 0;
	int i;

	output->count = 0;
	arena.pos     = scratch;
	arena.left    = scratch_size;
	if (indices)
		GetIndexBounds(indices, num_points, vertType, &lower, &upper);

	/* Simplify away bones and morph before proceeding */
	simplified = (SimpleVertex *)arena_take(&arena, (upper + 1) * sizeof(SimpleVertex));
	decoded    = arena_take(&arena, (size_t)(upper - lower + 1) * dec->decFmt.stride);
	/* Pointers to the control points, to get rid of indices */
	points     = (const SimpleVertex **)arena_take(&arena, num_points * sizeof(*points));
	if (!simplified || !decoded || !points)
	{
		ERROR_LOG(LOG_G3D, "Failed to allocate space for control points, skipping curve draw");
		return vertType;
	}
	/* Avoid rescaling UV here, it will happen anyway later, when the output is decoded. */
	uvScale.uScale = 1.0f;
	uvScale.vScale = 1.0f;
	uvScale.uOff   = 0.0f;
	uvScale.vOff   = 0.0f;
	newType        = normalize_vertices(simplified, (u8 *)decoded, (const u8 *)control_points, lower, upper, &uvScale, dec, vertType);
	for (i = 0; i < num_points; i++)
		points[i] = simplified + (indices ? vertex_index(indices, vertType, i) : (u32)i);

	curve_fit(curve, max_vertices);

	/* Cached curves are drawn straight from their entry, so only with each curve flushed before
	 * the next one can drop it. The software renderer's exact evaluation is not cached. */
	if (cache_at && !curve->ge_exact)
	{
		if (!*cache_at)
		{
			*cache_at = (curve_cache_t *)calloc(1, sizeof(**cache_at));
			if (*cache_at)
				(*cache_at)->lastSweep = -1;
		}
		cache = *cache_at;
		if (cache && cache_active(cache, frame))
			key = (SimpleVertex *)arena_take(&arena, num_points * sizeof(SimpleVertex));
	}
	if (key)
	{
		/* The control points as the tessellation reads them: normals it derives from the
		 * positions, and texture coordinates it generates when the vertices have none. */
		const bool tex = (vertType & GE_VTYPE_TC_MASK) != 0;

		for (i = 0; i < num_points; i++)
		{
			key[i]     = *points[i];
			key[i].nrm[0] = 0.0f;
			key[i].nrm[1] = 0.0f;
			key[i].nrm[2] = 0.0f;
			if (!tex)
			{
				key[i].uv[0] = 0.0f;
				key[i].uv[1] = 0.0f;
			}
		}
		params.origVertType = vertType;
		params.vertType     = newType;
		params.spline       = curve->spline;
		params.tessU        = curve->tess_u;
		params.tessV        = curve->tess_v;
		params.pointsU      = curve->num_points_u;
		params.pointsV      = curve->num_points_v;
		params.typeU        = curve->type_u;
		params.typeV        = curve->type_v;
		params.prim         = curve->prim;
		params.patchFacing  = curve->patch_facing;
		params.normals      = needs_normals(vertType);
		hash                = xxh3_64(key, num_points * sizeof(SimpleVertex), 0) ^ (xxh3_64(&params, sizeof(params), 0) * 0x9E3779B97F4A7C15ULL);
		cached              = cache_find(cache, hash, &params, key, num_points, frame);
	}

	if (cached)
	{
		/* The caller is done with the entry before anything can drop it. */
		output->vertices = entry_vertices(cached);
		output->indices  = entry_indices(cached);
		output->count    = cached->count;
		gpuStats.perFrame.numCachedCurves++;
	}
	else
	{
		values = arena_take(&arena, CURVE_SCRATCH_SIZE(num_points));
		if (!values)
		{
			ERROR_LOG(LOG_G3D, "Failed to allocate space for control point values, skipping curve draw");
			return vertType;
		}
		curve_tessellate(output, curve, vertType, points, values);
		if (output->count && key && cache_seen_earlier(cache, hash, frame))
		{
			GetIndexBounds(output->indices, output->count, GE_VTYPE_IDX_16BIT, &lower, &upper);
			cache_add(cache, hash, &params, key, num_points, output, upper + 1, frame);
		}
	}
	return (newType & ~GE_VTYPE_IDX_MASK) | GE_VTYPE_IDX_16BIT;
}
