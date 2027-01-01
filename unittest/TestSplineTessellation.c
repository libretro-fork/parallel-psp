/* Copyright (c) 2012- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
/* Correctness and speed of the software Bezier/spline tessellation in GPU/Common/SplineCommon.c,
 * so that it can be optimized with a quick way to see that it still gets the right answer.
 *
 * The reference evaluates the surfaces the textbook way, in double precision: Bernstein polynomials
 * for Bezier patches, and Cox-de Boor for the cubic B-splines, with the knots clamped at an "open"
 * edge. Normals come from finite differences, taken a hair inside the patch so that they also come
 * out as the limit at a pole. It shares nothing with the tessellator on purpose. */
#include <math.h>
#include <stdlib.h>

#include "Common/CommonFuncs.h"
#include "Common/MemoryUtil.h"
#include "Core/Config.h"
#include "GPU/Common/SplineCommon.h"
#include "GPU/ge_constants.h"
#include "unittest/UnitTest.h"

#define MOST_KNOTS 16
#define MOST_POINTS 100

typedef struct vec
{
	double x, y, z;
} vec_t;

/* Everything a control point or a tessellated vertex carries, as doubles */
typedef struct ref_vertex
{
	vec_t pos;
	double uv[2];
	double color[4];  /* 0-255 */
} ref_vertex_t;

/* The four control points that affect a parameter along one axis, and their weights */
typedef struct weights
{
	int first;
	double w[4];
} weights_t;

/* A surface to evaluate: either one Bezier patch (4x4 control points), or a whole spline. */
typedef struct surface
{
	bool bezier;
	int num[2];  /* of points along u and v, u fastest */
	const SimpleVertex *points;
	int first[2];  /* Bezier: the patch's first control point */
	double knots[2][MOST_KNOTS];  /* Spline */
	double end[2];  /* The parameter range is [0, end]. */
} surface_t;

typedef struct test_case
{
	const char *name;
	bool bezier;
	int num[2], tess[2], type[2];  /* along u and v. Types are of splines. */
	u32 vtype;
	bool facing;
	int pole;  /* This edge is one point: 1 = first row (v = 0), 2 = first column (u = 0). */
	float noise;  /* ...but only nearly, the way animated control points come out. */
} test_case_t;

/* What the tessellator made */
typedef struct result
{
	SimpleVertex *vertices;
	u16 *indices;
	int num_vertices, num_indices;
	int tess[2], patches[2];
} result_t;

static vec_t vec(double x, double y, double z)
{
	vec_t v;

	v.x = x;
	v.y = y;
	v.z = z;
	return v;
}

/* a + b * s */
static vec_t mad(vec_t a, vec_t b, double s) { return vec(a.x + b.x * s, a.y + b.y * s, a.z + b.z * s); }
static double length(vec_t v) { return sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
static vec_t cross(vec_t a, vec_t b) { return vec(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }

static double bernstein(int i, double t)
{
	const double s = 1.0 - t;

	return i == 0 ? s * s * s : i == 1 ? 3.0 * t * s * s : i == 2 ? 3.0 * t * t * s : t * t * t;
}

/* The knots of a cubic B-spline with count control points: uniform integers, so that the curve runs
 * over [0, count - 3]. An open edge repeats its end knot four times, pulling the curve through the
 * end control point. type bit 0 opens the first edge, bit 1 the last. */
static void spline_knots(double *knots, int count, int type)
{
	int j;

	for (j = 0; j < count + 4; j++)
	{
		knots[j] = j - 3;
		if (j < 4 && (type & 1))
			knots[j] = 0.0;
		if (j >= count && (type & 2))
			knots[j] = count - 3;
	}
}

/* Cox-de Boor, for one basis function */
static double spline_basis(const double *knots, int i, int degree, double t)
{
	const double d1 = knots[i + degree] - knots[i], d2 = knots[i + degree + 1] - knots[i + 1];
	double result = 0.0;

	if (degree == 0)
		return knots[i] <= t && t < knots[i + 1] ? 1.0 : 0.0;
	if (d1 != 0.0)
		result += (t - knots[i]) / d1 * spline_basis(knots, i, degree - 1, t);
	if (d2 != 0.0)
		result += (knots[i + degree + 1] - t) / d2 * spline_basis(knots, i + 1, degree - 1, t);
	return result;
}

static weights_t weights_at(const surface_t *s, int axis, double t)
{
	const double *knots = s->knots[axis];
	weights_t out;
	int i, span = 3;

	if (s->bezier)
	{
		out.first = s->first[axis];
		for (i = 0; i < 4; i++)
			out.w[i] = bernstein(i, t);
		return out;
	}
	/* The basis is half-open, so step back from the very end of the range. */
	if (t > s->end[axis] - 1e-9)
		t = s->end[axis] - 1e-9;
	/* The span t is in: knots[span] <= t < knots[span + 1]. Basis functions span - 3 to span
	 * are the only ones that aren't zero there. */
	while (span + 1 < s->num[axis] && knots[span + 1] <= t)
		span++;
	out.first = span - 3;
	for (i = 0; i < 4; i++)
		out.w[i] = spline_basis(knots, out.first + i, 3, t);
	return out;
}

static ref_vertex_t evaluate(const surface_t *s, double u, double v)
{
	const weights_t wu = weights_at(s, 0, u), wv = weights_at(s, 1, v);
	ref_vertex_t out;
	int i, j, c;

	memset(&out, 0, sizeof(out));
	for (j = 0; j < 4; j++)
		for (i = 0; i < 4; i++)
		{
			const SimpleVertex *p = &s->points[(wv.first + j) * s->num[0] + wu.first + i];
			const double w = wu.w[i] * wv.w[j];

			out.pos = mad(out.pos, vec(p->pos[0], p->pos[1], p->pos[2]), w);
			for (c = 0; c < 2; c++)
				out.uv[c] += p->uv[c] * w;
			for (c = 0; c < 4; c++)
				out.color[c] += p->color[c] * w;
		}
	return out;
}

/* The surface normal, cross(dP/du, dP/dv), from central differences at a point moved a little
 * towards the middle - at a pole the derivatives vanish, and this gives the limit. */
static vec_t normal_at(const surface_t *s, double u, double v)
{
	const double inset = 1e-4, h = 1e-6;
	vec_t n;

	u += u < s->end[0] * 0.5 ? inset : -inset;
	v += v < s->end[1] * 0.5 ? inset : -inset;
	n = cross(mad(evaluate(s, u + h, v).pos, evaluate(s, u - h, v).pos, -1.0), mad(evaluate(s, u, v + h).pos, evaluate(s, u, v - h).pos, -1.0));
	return mad(vec(0.0, 0.0, 0.0), n, 1.0 / length(n));
}

static void set(float *v, double x, double y, double z)
{
	v[0] = (float)x;
	v[1] = (float)y;
	v[2] = (float)z;
}

/* A bumpy, uneven grid of control points with varying UVs and colors, so that a mixed-up weight or
 * attribute shows. */
static void make_points(const test_case_t *tc, SimpleVertex *points)
{
	const float *pole = points[0].pos;
	int i, j;

	memset(points, 0, MOST_POINTS * sizeof(*points));
	for (j = 0; j < tc->num[1]; j++)
		for (i = 0; i < tc->num[0]; i++)
		{
			SimpleVertex *p = &points[j * tc->num[0] + i];

			set(p->pos, i * 0.5 + 0.07 * j, 0.4 * sin(i * 0.7 + j * 0.3) + 0.1 * i, j * 0.45 - 0.05 * i);
			set(p->nrm, 0.0, 1.0, 0.0);
			p->uv[0] = i * 0.25f + 0.02f * j;
			p->uv[1] = j * 0.3f;
			p->color[0] = (u8)(40 + 13 * i);
			p->color[1] = (u8)(200 - 11 * j);
			p->color[2] = (u8)(90 + 7 * i + 5 * j);
			p->color[3] = (u8)(255 - 9 * i);
		}
	for (i = 1; i < tc->num[0] && tc->pole == 1; i++)
		set(points[i].pos, pole[0] + i * tc->noise, pole[1] - i * tc->noise, pole[2]);
	for (j = 1; j < tc->num[1] && tc->pole == 2; j++)
		set(points[j * tc->num[0]].pos, pole[0], pole[1] + j * tc->noise, pole[2] - j * tc->noise);
}

static void tessellate(const test_case_t *tc, const SimpleVertex *points, result_t *out)
{
	const SimpleVertex *pointers[MOST_POINTS];
	const int num_points = tc->num[0] * tc->num[1];
	curve_output_t output;
	curve_t curve;
	void *scratch;
	int div_u, div_v, i;

	memset(&curve, 0, sizeof(curve));
	curve.spline = !tc->bezier;
	curve.num_points_u = tc->num[0];
	curve.num_points_v = tc->num[1];
	curve.tess_u = tc->tess[0];
	curve.tess_v = tc->tess[1];
	curve.type_u = tc->type[0];
	curve.type_v = tc->type[1];
	curve.num_patches_u = tc->bezier ? (tc->num[0] - 1) / 3 : tc->num[0] - 3;
	curve.num_patches_v = tc->bezier ? (tc->num[1] - 1) / 3 : tc->num[1] - 3;
	curve.prim = GE_PATCHPRIM_TRIANGLES;
	curve.patch_facing = tc->facing;
	curve_fit(&curve, 65536);
	div_u = curve.num_patches_u * curve.tess_u;
	div_v = curve.num_patches_v * curve.tess_v;
	out->num_vertices = tc->bezier ? (div_u + curve.num_patches_u) * (div_v + curve.num_patches_v) : (div_u + 1) * (div_v + 1);
	out->vertices = (SimpleVertex *)test_alloc(out->num_vertices * sizeof(SimpleVertex));
	out->indices = (u16 *)test_alloc((size_t)div_u * div_v * 6 * sizeof(u16));

	for (i = 0; i < num_points; i++)
		pointers[i] = &points[i];
	scratch = AllocateAlignedMemory(CURVE_SCRATCH_SIZE(num_points), 16);
	output.vertices = out->vertices;
	output.indices = out->indices;
	output.count = 0;
	curve_tessellate(&output, &curve, tc->vtype, pointers, scratch);
	FreeAlignedMemory(scratch);
	out->num_indices = output.count;
	out->tess[0] = curve.tess_u;
	out->tess[1] = curve.tess_v;
	out->patches[0] = curve.num_patches_u;
	out->patches[1] = curve.num_patches_v;
}

static void free_result(result_t *r)
{
	free(r->vertices);
	free(r->indices);
}

/* The vertex is the surface's at (u, v). Without texture coordinates, it gets (gen_u, gen_v). */
static bool check_vertex(const test_case_t *tc, const surface_t *s, const SimpleVertex *got, double u, double v, double gen_u, double gen_v, int index)
{
	const ref_vertex_t want = evaluate(s, u, v);
	const vec_t pos = vec(got->pos[0], got->pos[1], got->pos[2]), n = vec(got->nrm[0], got->nrm[1], got->nrm[2]);
	const double want_u = (tc->vtype & GE_VTYPE_TC_MASK) ? want.uv[0] : gen_u, want_v = (tc->vtype & GE_VTYPE_TC_MASK) ? want.uv[1] : gen_v;
	vec_t want_n = vec(0.0, 0.0, 1.0);
	double len;
	int c;

	if (length(mad(pos, want.pos, -1.0)) > 1e-4)
	{
		printf("%s: vertex %d at (%.3f, %.3f): pos %f %f %f, want %f %f %f\n", tc->name, index, u, v,
			pos.x, pos.y, pos.z, want.pos.x, want.pos.y, want.pos.z);
		return false;
	}
	if (fabs(got->uv[0] - want_u) > 1e-4 || fabs(got->uv[1] - want_v) > 1e-4)
	{
		printf("%s: vertex %d at (%.3f, %.3f): uv %f %f, want %f %f\n", tc->name, index, u, v, got->uv[0], got->uv[1], want_u, want_v);
		return false;
	}
	for (c = 0; c < 4; c++)
	{
		const double want_c = (tc->vtype & GE_VTYPE_COL_MASK) ? want.color[c] : s->points[0].color[c];

		if (fabs(got->color[c] - want_c) > 1.001)
		{
			printf("%s: vertex %d at (%.3f, %.3f): color channel %d is %d, want %.2f\n", tc->name, index, u, v, c, got->color[c], want_c);
			return false;
		}
	}
	if (tc->vtype & GE_VTYPE_NRM_MASK)
		want_n = mad(vec(0.0, 0.0, 0.0), normal_at(s, u, v), tc->facing ? -1.0 : 1.0);
	/* The length only to rsqrt precision: x86 normalizes with a bare _mm_rsqrt_ps (relative error up to 3.7e-4). */
	len = length(n);
	if (!(fabs(len - 1.0) < 5e-4 && (n.x * want_n.x + n.y * want_n.y + n.z * want_n.z) / len > 0.9999))
	{
		printf("%s: vertex %d at (%.3f, %.3f): normal %f %f %f, want %f %f %f\n", tc->name, index, u, v,
			n.x, n.y, n.z, want_n.x, want_n.y, want_n.z);
		return false;
	}
	return true;
}

static bool check_result(const test_case_t *tc, const SimpleVertex *points, const result_t *out)
{
	const int per_patch = (out->tess[0] + 1) * (out->tess[1] + 1);
	const int triangles = out->patches[0] * out->tess[0] * out->patches[1] * out->tess[1] * 2;
	surface_t s;
	int pu, pv, tu, tv, i;

	memset(&s, 0, sizeof(s));
	s.bezier = tc->bezier;
	s.points = points;
	for (i = 0; i < 2; i++)
	{
		s.num[i] = tc->num[i];
		s.end[i] = tc->bezier ? 1.0 : tc->num[i] - 3;
		if (!tc->bezier)
			spline_knots(s.knots[i], tc->num[i], tc->type[i]);
	}
	if (tc->bezier)
	{
		for (pv = 0; pv < out->patches[1]; pv++)
			for (pu = 0; pu < out->patches[0]; pu++)
				for (tv = 0; tv <= out->tess[1]; tv++)
					for (tu = 0; tu <= out->tess[0]; tu++)
					{
						const int index = (pv * out->patches[0] + pu) * per_patch + tv * (out->tess[0] + 1) + tu;
						const double u = (double)tu / out->tess[0], v = (double)tv / out->tess[1];

						s.first[0] = pu * 3;
						s.first[1] = pv * 3;
						RET(check_vertex(tc, &s, &out->vertices[index], u, v, pu + u, pv + v, index));
					}
	}
	else
	{
		const int div_u = out->patches[0] * out->tess[0], div_v = out->patches[1] * out->tess[1];

		for (tv = 0; tv <= div_v; tv++)
			for (tu = 0; tu <= div_u; tu++)
			{
				const int index = tv * (div_u + 1) + tu;
				const double u = (double)tu / out->tess[0], v = (double)tv / out->tess[1];

				RET(check_vertex(tc, &s, &out->vertices[index], u, v, u, v, index));
			}
	}
	if (out->num_indices != triangles * 3)
	{
		printf("%s: %d indices, want %d\n", tc->name, out->num_indices, triangles * 3);
		return false;
	}
	for (i = 0; i < out->num_indices; i++)
		if (out->indices[i] >= out->num_vertices)
		{
			printf("%s: index %d is %d, past the %d vertices\n", tc->name, i, out->indices[i], out->num_vertices);
			return false;
		}
	return true;
}

typedef struct timed
{
	const test_case_t *tc;
	const SimpleVertex *points;
	int num_vertices;
} timed_t;

static void tessellate_timed(void *arg)
{
	timed_t *t = (timed_t *)arg;
	result_t out;

	tessellate(t->tc, t->points, &out);
	t->num_vertices = out.num_vertices;
	free_result(&out);
}

#define POS GE_VTYPE_POS_FLOAT
#define NRM (GE_VTYPE_POS_FLOAT | GE_VTYPE_NRM_FLOAT)
#define ALL (GE_VTYPE_POS_FLOAT | GE_VTYPE_NRM_FLOAT | GE_VTYPE_TC_FLOAT | GE_VTYPE_COL_8888)

bool TestSplineTessellation(void)
{
	static const test_case_t cases[] =
	{
		{ "bezier, one patch", true, { 4, 4 }, { 8, 8 }, { 0, 0 }, ALL, false, 0, 0.0f },
		{ "bezier, 2x3 patches, uneven tessellation", true, { 7, 10 }, { 5, 3 }, { 0, 0 }, ALL, false, 0, 0.0f },
		{ "bezier, no attributes", true, { 7, 4 }, { 4, 6 }, { 0, 0 }, POS, false, 0, 0.0f },
		{ "bezier, normals only", true, { 4, 7 }, { 6, 2 }, { 0, 0 }, NRM, false, 0, 0.0f },
		{ "bezier, patch facing", true, { 4, 4 }, { 5, 5 }, { 0, 0 }, NRM, true, 0, 0.0f },
		{ "bezier, pole at v = 0", true, { 4, 4 }, { 8, 8 }, { 0, 0 }, NRM, false, 1, 0.0f },
		{ "bezier, pole at u = 0", true, { 4, 4 }, { 8, 8 }, { 0, 0 }, NRM, false, 2, 0.0f },
		{ "spline, pole at v = 0, open", false, { 5, 6 }, { 4, 4 }, { 3, 3 }, NRM, false, 1, 0.0f },
		{ "bezier, pole at u = 0 with rounding noise", true, { 4, 4 }, { 8, 8 }, { 0, 0 }, NRM, false, 2, 1e-7f },
		{ "spline, pole at v = 0 with rounding noise", false, { 5, 6 }, { 4, 4 }, { 3, 3 }, NRM, false, 1, 1e-7f },
		/* Each edge type on each axis, one axis with three patches and the other with two. */
		{ "spline, closed/open", false, { 6, 5 }, { 4, 6 }, { 0, 3 }, ALL, false, 0, 0.0f },
		{ "spline, open first/open last", false, { 6, 5 }, { 4, 6 }, { 1, 2 }, ALL, false, 0, 0.0f },
		{ "spline, open last/open first", false, { 6, 5 }, { 4, 6 }, { 2, 1 }, ALL, false, 0, 0.0f },
		{ "spline, open/closed", false, { 6, 5 }, { 4, 6 }, { 3, 0 }, ALL, false, 0, 0.0f },
		/* A single patch, where both ends' knots meet in the same span. */
		{ "spline, one patch, closed", false, { 4, 4 }, { 3, 3 }, { 0, 0 }, ALL, false, 0, 0.0f },
		{ "spline, one patch, open first", false, { 4, 4 }, { 3, 3 }, { 1, 1 }, ALL, false, 0, 0.0f },
		{ "spline, one patch, open last", false, { 4, 4 }, { 3, 3 }, { 2, 2 }, ALL, false, 0, 0.0f },
		{ "spline, one patch, open", false, { 4, 4 }, { 3, 3 }, { 3, 3 }, ALL, false, 0, 0.0f },
		{ "spline, no attributes", false, { 7, 5 }, { 2, 5 }, { 1, 2 }, POS, false, 0, 0.0f },
		{ "spline, patch facing", false, { 5, 5 }, { 4, 4 }, { 0, 3 }, NRM, true, 0, 0.0f }
	};
	/* Speed, for whoever is optimizing this. A big spline and a batch of Bezier patches, the two
	 * shapes games send, with every attribute sampled. */
	static const test_case_t speeds[] =
	{
		{ "speed, spline", false, { 10, 10 }, { 8, 8 }, { 3, 3 }, ALL, false, 0, 0.0f },
		{ "speed, bezier", true, { 10, 10 }, { 8, 8 }, { 0, 0 }, ALL, false, 0, 0.0f }
	};
	static SimpleVertex points[MOST_POINTS];
	const int saved_quality = g_Config.iSplineBezierQuality;
	bool ok = true;
	int i;

	g_Config.iSplineBezierQuality = SPLINE_QUALITY_HIGH;
	for (i = 0; i < (int)ARRAY_SIZE(cases); i++)
	{
		result_t out;

		make_points(&cases[i], points);
		tessellate(&cases[i], points, &out);
		if (!check_result(&cases[i], points, &out))
			ok = false;
		free_result(&out);
	}
	for (i = 0; i < 2; i++)
	{
		double speed;
		timed_t t;

		make_points(&speeds[i], points);
		t.tc = &speeds[i];
		t.points = points;
		speed = calls_per_second(tessellate_timed, &t, 0.1, 1);
		printf("%s: %dx%d control points, %d vertices: %.2f Mverts/s\n", t.tc->name, t.tc->num[0], t.tc->num[1],
			t.num_vertices, speed * t.num_vertices / 1000000.0);
	}
	g_Config.iSplineBezierQuality = saved_quality;
	return ok;
}
