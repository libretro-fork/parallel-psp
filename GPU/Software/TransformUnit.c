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
#include <stdlib.h>
#include <string.h>
#include <retro_miscellaneous.h>

#include "Common/Data/Convert/ColorConv.h"
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"
#include "GPU/GPUState.h"
#include "GPU/Software/BinManager.h"
#include "GPU/Software/Clipper.h"
#include "GPU/Software/GEMath.h"
#include "GPU/Software/Lighting.h"
#include "GPU/Software/RasterizerRectangle.h"
#include "GPU/Software/TransformUnit.h"

#define TRANSFORM_BUF_SIZE (65536 * 48)

/* Vertices to have room for at first */
#define CACHED_VERTICES 128

typedef enum cull_t
{
	CULL_CW = 0,
	CULL_CCW = 1,
	CULL_OFF = 2
} cull_t;

typedef struct transform_state_t
{
	lighting_t lighting;

	/* Model to clip space */
	float matrix[16];
	float posToFog[4];
	/* With finite fog parameters, the GE's own arithmetic (gpu/probe exp20): the view z as a row of the
	 * combined world-view matrix, then float24(GEAdd(z, end) * slope). */
	float viewZColumn[4];
	float fogEnd;
	float fogSlope;
	float screenScale[3];
	float screenAdd[3];
	/* The UV scale and offset, applied in read_vertex() with the GE's arithmetic (the vertex decoder leaves
	 * them out then, see uses_ge_uv_scale). */
	float uvScale[2];
	float uvOffset[2];

	bool fogGE;
	bool enableTransform;
	bool enableLighting;
	bool enableFog;
	bool depthClip;
	bool readUV;
	bool negateNormals;
	bool geUVScale;
	u8 uvGenMode;
} transform_state_t;

struct TransformUnit
{
	/* The current draw's */
	u8 *decoded;
	const DecVtxFormat *fmt;
	const void *indices;
	u32 vertex_type;
	u16 lower_bound;
	bool use_cache;

	/* Vertices that indices use more than once */
	ClipVertexData *cached;
	int max_cached;

	BinManager *binner;
	transform_state_t state;
	/* What vertices without them get */
	float last_tex[3];
	float last_normal[3];

	/* Normally max verts per prim is 3, but we temporarily need 4 to detect rectangles from strips. */
	ClipVertexData data[4];
	/* This is the index of the next vert in data (or higher, may need modulus.) */
	int data_index;
	GEPrimitiveType prev_prim;
	bool has_draws;
	bool imm_draw;
};

TransformUnit *transform_unit_create(void)
{
	TransformUnit *unit = (TransformUnit *)AllocateAlignedMemory(sizeof(*unit), 16);

	if (!unit)
		return NULL;
	memset(unit, 0, sizeof(*unit));
	unit->prev_prim = GE_PRIM_POINTS;
	unit->decoded   = (u8 *)AllocateAlignedMemory(TRANSFORM_BUF_SIZE, 16);
	unit->binner    = binner_create();
	if (!unit->decoded || !unit->binner)
	{
		transform_unit_free(unit);
		return NULL;
	}
	return unit;
}

void transform_unit_free(TransformUnit *unit)
{
	if (!unit)
		return;
	binner_free(unit->binner);
	free(unit->cached);
	if (unit->decoded)
		FreeAlignedMemory(unit->decoded);
	FreeAlignedMemory(unit);
}

/* Each component summed like a matrix row (gpu/probe exp61). */
static void model_to_world_normal(float *dest, const float *normal)
{
	const float *m = gstate.worldMatrix;
	int c;

	for (c = 0; c < 3; c++)
	{
		float column[3];

		column[0] = m[c];
		column[1] = m[3 + c];
		column[2] = m[6 + c];
		dest[c]   = GEDot(normal, column);
	}
}

/* A component of a position times a matrix, with columns that many entries apart (gpu/probe exp32, exp34, exp42 for clip
 * space, exp64 for the texture matrix). The position is a float24; the translation is a term of its own. */
static INLINE float transform_component(const float *pos, const float *m, int columns, int c)
{
	GERowTerm terms[4];

	terms[0] = GEProduct(TruncateToFloat24(pos[0]), m[c]);
	terms[1] = GEProduct(TruncateToFloat24(pos[1]), m[columns + c]);
	terms[2] = GEProduct(TruncateToFloat24(pos[2]), m[2 * columns + c]);
	terms[3] = GEProduct(1.0f, m[3 * columns + c]);
	return GERowSum(terms, 4);
}

/* Multiplies two matrices the way the GE combines world, view and projection (gpu/probe exp35, exp42):
 * in the order (world * view) * projection, each entry summed like a row in transform_component(). */
static void combine_matrices(float *out, const float *a, const float *b)
{
	int r, c, k;

	for (r = 0; r < 4; r++)
	{
		for (c = 0; c < 4; c++)
		{
			GERowTerm terms[4];

			for (k = 0; k < 4; k++)
				terms[k] = GEProduct(a[r * 4 + k], b[k * 4 + c]);
			out[r * 4 + c] = GERowSum(terms, 4);
		}
	}
}

static void expand_matrix(float *out, const float *m)
{
	int r;

	for (r = 0; r < 4; r++)
	{
		out[r * 4]     = m[r * 3];
		out[r * 4 + 1] = m[r * 3 + 1];
		out[r * 4 + 2] = m[r * 3 + 2];
		out[r * 4 + 3] = r == 3 ? 1.0f : 0.0f;
	}
}

/* A screen coordinate as the GE computes it (gpu/depth/transformprecision for Z, gpu/probe for X and Y):
 * the component divided by w is it times the reciprocal above, truncated to a float24, then scaled and
 * offset with GEAdd. Around a center of 2048, that lands X and Y on the 1/16 subpixel grid. */
static INLINE float viewport(float clipC, float clipW, float scale, float center)
{
	const float w = TruncateToFloat24(clipW);
	float ndc;

	if (!GEIsFinite(w) || !GEIsFinite(clipC) || fabsf(w) < FLT_MIN)
		return clipC * scale / clipW + center;
	ndc = ProductToFloat24((double)TruncateToFloat24(clipC) * GERecip(w));
	return GEAdd(ProductToFloat24((double)ndc * scale), center);
}

/* Account for rounding for X and Y.
 * TODO: Validate actual rounding range. */
#define SCREEN_BOUND (4095.0f + (15.5f / 16.0f))

static INLINE ScreenCoords round_to_screen(const float *clippos, const float *scale, const float *add, bool depthClip, bool alwaysCheckRange, bool *outside_range)
{
	const float x = viewport(clippos[0], clippos[3], scale[0], add[0]);
	const float y = viewport(clippos[1], clippos[3], scale[1], add[1]);
	/* Screen Z is floored. */
	float z       = floorf(viewport(clippos[2], clippos[3], scale[2], add[2]));
	ScreenCoords pos;

	/* This matches hardware tests - depth is clamped when this flag is on. */
	if (depthClip)
	{
		/* A vertex the near plane clips away (z < -w) doesn't set the flag, even for x and y. One exactly on
		 * the plane isn't clipped, so its range counts (gpu/clipping/guardband).
		 * Written as a test for inside, so a NaN coordinate is outside: converting it to an integer below differs
		 * by CPU, and on x86-64 its triangles became huge slivers. */
		if ((alwaysCheckRange || !(clippos[2] < -clippos[3])) && !(x < SCREEN_BOUND && y < SCREEN_BOUND && x >= 0 && y >= 0))
			*outside_range = true;

		if (z < 0.0f)
			z = 0.0f;
		else if (z > 65535.0f)
			z = 65535.0f;
	}
	else if (!(x <= SCREEN_BOUND && y < SCREEN_BOUND && x >= 0 && y >= 0 && z >= 0.0f && z < 65536.0f))
		*outside_range = true;

	/* 16 = 0xFFFF / 4095.9375. Far outside the range, these wrap as on x86. */
	pos.x = (int)((u32)GEToInt32(floorf(x * 16.0f)) - (u32)gstate_offset_x16());
	pos.y = (int)((u32)GEToInt32(floorf(y * 16.0f)) - (u32)gstate_offset_y16());
	/* Z outside 0..65535 (flagged above) keeps its low 16 bits, as on x86. */
	pos.z = (u16)GEToInt32(z);
	return pos;
}

/* Parameters here can seem invalid, but the PSP is fine with negative viewport widths etc.
 * The checking that OpenGL and D3D do is actually quite superflous as the calculations still "work"
 * with some pretty crazy inputs, which PSP games are happy to do at times. */
static void read_viewport(float *scale, float *add)
{
	scale[0] = gstate_viewport_x_scale();
	scale[1] = gstate_viewport_y_scale();
	scale[2] = gstate_viewport_z_scale();
	add[0]   = gstate_viewport_x_center();
	add[1]   = gstate_viewport_y_center();
	add[2]   = gstate_viewport_z_center();
}

ScreenCoords clip_to_screen(const float *clippos, bool *outside_range)
{
	float scale[3], add[3];

	read_viewport(scale, add);
	return round_to_screen(clippos, scale, add, gstate_is_depth_clip_enabled(), true, outside_range);
}

/* UV gen mode 0 in transform mode: u * scale + offset as the GE computes it (gpu/probe exp66). */
static bool uses_ge_uv_scale(u32 vertexType)
{
	return (vertexType & GE_VTYPE_THROUGH_MASK) == 0 && gstate_uv_gen_mode() == GE_TEXMAP_TEXTURE_COORDS;
}

static void compute_fog(transform_state_t *state, const float *worldview)
{
	const float fogEnd = getFloat24(gstate.fog1);
	float fogSlope     = getFloat24(gstate.fog2);
	int i;

	for (i = 0; i < 4; i++)
		state->viewZColumn[i] = worldview[2 + 4 * i];
	state->fogGE    = GEIsFinite(fogEnd) && GEIsFinite(fogSlope);
	state->fogEnd   = TruncateToFloat24(fogEnd);
	state->fogSlope = TruncateToFloat24(fogSlope);
	if (state->fogGE)
		return;

	/* If either are NAN/INF, we simplify so there's no inf + -inf muddying things.
	 * This is required for Outrun to render proper skies, for example.
	 * The PSP treats these exponents as if they were valid. */
	if (!GEIsFinite(fogEnd))
	{
		bool sign = GEIsNegative(fogEnd);

		/* The multiply would reverse it if it wasn't infinity (doesn't matter if it's infnan.) */
		if (GEIsNegative(fogSlope))
			sign = !sign;
		/* Also allow a multiply by zero (slope) to result in zero, regardless of sign.
		 * Act like it was negative and clamped to zero. */
		if (fogSlope == 0.0f)
			sign = true;

		/* Since this is constant for the entire draw, we don't even use infinity. */
		state->posToFog[0] = 0.0f;
		state->posToFog[1] = 0.0f;
		state->posToFog[2] = 0.0f;
		state->posToFog[3] = sign ? 0.0f : 1.0f;
		return;
	}

	/* We can't have signs differ with infinities, so we use a large value.
	 * Anything outside [0, 1] will clamp, so this essentially forces extremes. */
	fogSlope = GEIsNegative(fogSlope) ? -262144.0f : 262144.0f;
	/* We bake fog end and slope into the dot product. */
	for (i = 0; i < 3; i++)
		state->posToFog[i] = worldview[2 + 4 * i] * fogSlope;
	state->posToFog[3] = (worldview[14] + fogEnd) * fogSlope;
}

static void compute_transform_state(transform_state_t *state, const DecVtxFormat *fmt, u32 vertex_type)
{
	const bool through = (vertex_type & GE_VTYPE_THROUGH) != 0;
	float world[16], view[16], worldview[16];
	float *viewDir = state->lighting.viewDir;

	state->enableTransform = !through;
	state->enableLighting  = gstate_is_lighting_enabled();
	state->enableFog       = gstate_is_fog_enabled();
	state->depthClip       = gstate_is_depth_clip_enabled();
	state->readUV          = !gstate_is_mode_clear() && gstate_is_texture_map_enabled() && fmt->uvfmt != 0;
	state->geUVScale       = !through && gstate_uv_gen_mode() == GE_TEXMAP_TEXTURE_COORDS;
	state->uvScale[0]      = TruncateToFloat24(getFloat24(gstate.texscaleu));
	state->uvScale[1]      = TruncateToFloat24(getFloat24(gstate.texscalev));
	state->uvOffset[0]     = TruncateToFloat24(getFloat24(gstate.texoffsetu));
	state->uvOffset[1]     = TruncateToFloat24(getFloat24(gstate.texoffsetv));
	state->negateNormals   = gstate_are_normals_reversed();

	state->uvGenMode = (u8)gstate_uv_gen_mode();
	if (state->uvGenMode == GE_TEXMAP_UNKNOWN)
		state->uvGenMode = GE_TEXMAP_TEXTURE_COORDS;
	if (through)
		return;

	if (state->enableLighting)
		lighting_compute(&state->lighting, fmt->c0fmt != 0);
	else
		state->lighting.usesWorldNormal = state->uvGenMode == GE_TEXMAP_ENVIRONMENT_MAP;

	/* The viewer direction (see PSPViewDirection), normalized like the GE does. */
	viewDir[0] = gstate.viewMatrix[2];
	viewDir[1] = gstate.viewMatrix[5];
	viewDir[2] = gstate.viewMatrix[8];
	if (GENormalize(viewDir) == 0.0f)
	{
		viewDir[0] = 0.0f;
		viewDir[1] = 0.0f;
		viewDir[2] = 1.0f;
	}

	/* Clip coordinates always come from the model position and the matrices combined like the GE does
	 * it, in the order (world * view) * projection. The world position is only needed for lighting. */
	expand_matrix(view, gstate.viewMatrix);
	expand_matrix(world, gstate.worldMatrix);
	combine_matrices(worldview, world, view);
	combine_matrices(state->matrix, worldview, gstate.projMatrix);

	if (state->enableFog)
		compute_fog(state, worldview);
	read_viewport(state->screenScale, state->screenAdd);
}

static void read_normal(float *normal, const u8 *vertex, const DecVtxFormat *fmt)
{
	const u8 *src = vertex + fmt->nrmoff;
	int i;

	switch (fmt->nrmfmt)
	{
	case DEC_FLOAT_3:
		memcpy(normal, src, 3 * sizeof(float));
		break;
	case DEC_S16_3:
		for (i = 0; i < 3; i++)
			normal[i] = ((const s16 *)src)[i] * (1.0f / 32768.0f);
		break;
	case DEC_S8_3:
		for (i = 0; i < 3; i++)
			normal[i] = ((const s8 *)src)[i] * (1.0f / 128.0f);
		break;
	default:
		memset(normal, 0, 3 * sizeof(float));
		break;
	}
}

static void generate_tex(VertexData *v, const float *pos, const float *normal)
{
	float source[3];
	int c;

	switch (gstate_uv_proj_mode())
	{
	case GE_PROJMAP_POSITION:
		memcpy(source, pos, sizeof(source));
		break;
	case GE_PROJMAP_UV:
		source[0] = v->tex[0];
		source[1] = v->tex[1];
		source[2] = 0.0f;
		break;
	case GE_PROJMAP_NORMALIZED_NORMAL:
		/* This does not use 0, 0, 1 if length is zero. */
		memcpy(source, normal, sizeof(source));
		GENormalize(source);
		break;
	default:
		memcpy(source, normal, sizeof(source));
		break;
	}

	/* Note that UV scale/offset are not used in this mode. */
	for (c = 0; c < 3; c++)
		v->tex[c] = transform_component(source, gstate.tgenMatrix, 3, c);
}

static void read_vertex(TransformUnit *unit, ClipVertexData *vertex, int index)
{
	const transform_state_t *state = &unit->state;
	const DecVtxFormat *fmt        = unit->fmt;
	const u8 *src                  = unit->decoded + index * fmt->stride;
	const float *pos               = (const float *)(src + fmt->posoff);
	VertexData *v                  = &vertex->v;
	bool outside_range             = false;
	float normalRsqrt              = 1.0f;
	float normal[3], worldnormal[3];
	int i;

	if (state->readUV)
	{
		memcpy(v->tex, src + fmt->uvoff, 2 * sizeof(float));
		v->tex[2] = 0.0f;
		if (state->geUVScale)
		{
			/* The decoder only normalized them (8 and 16 bit UVs are unsigned). */
			for (i = 0; i < 2; i++)
			{
				const float scaled = ProductToFloat24((double)TruncateToFloat24(v->tex[i]) * state->uvScale[i]);
				v->tex[i]          = TruncateToFloat24(GEAdd(scaled, state->uvOffset[i]));
			}
		}
		memcpy(unit->last_tex, v->tex, sizeof(v->tex));
	}
	else
		memcpy(v->tex, unit->last_tex, sizeof(v->tex));

	if (fmt->nrmfmt)
		read_normal(unit->last_normal, src, fmt);

	if (fmt->c0fmt)
		memcpy(&v->color0, src + fmt->c0off, sizeof(v->color0));
	else
		v->color0 = gstate_material_ambient_rgba();
	v->color1 = 0;

	if (!state->enableTransform)
	{
		v->screenpos.x = (int)(pos[0] * SCREEN_SCALE_FACTOR);
		v->screenpos.y = (int)(pos[1] * SCREEN_SCALE_FACTOR);
		v->screenpos.z = (u16)pos[2];
		v->clipw       = 1.0f;
		v->fogdepth    = 1.0f;
		return;
	}

	/* Clip coordinates with the GE's precision; the Test Drive map depends on it together with the
	 * depth math below (#12786). */
	for (i = 0; i < 4; i++)
		vertex->clippos[i] = transform_component(pos, state->matrix, 4, i);
	v->clipw     = vertex->clippos[3];
	v->screenpos = round_to_screen(vertex->clippos, state->screenScale, state->screenAdd, state->depthClip, false, &outside_range);
	if (outside_range)
	{
		/* We use this, essentially, as the flag. */
		v->screenpos.x = SCREEN_OUTSIDE;
		v->fogdepth    = 1.0f;
		return;
	}

	if (!state->enableFog)
		v->fogdepth = 1.0f;
	else if (state->fogGE)
	{
		const float viewZ = transform_component(pos, state->viewZColumn, 1, 0);
		const float f     = ProductToFloat24((double)TruncateToFloat24(GEAdd(viewZ, state->fogEnd)) * state->fogSlope);

		v->fogdepth = GEFogFactor(f) * (1.0f / 256.0f);
	}
	else
	{
		const float *m = state->posToFog;

		v->fogdepth = GEFogFactor((m[0] * pos[0] + m[1] * pos[1]) + (m[2] * pos[2] + m[3])) * (1.0f / 256.0f);
	}

	for (i = 0; i < 3; i++)
	{
		normal[i]      = state->negateNormals ? -unit->last_normal[i] : unit->last_normal[i];
		worldnormal[i] = 0.0f;
	}
	/* The normal stays as the world matrix leaves it: lighting scales its dot products by the
	 * reciprocal length instead (gpu/probe exp3, world matrix cases). */
	if (state->lighting.usesWorldNormal)
	{
		float len2;

		model_to_world_normal(worldnormal, normal);
		len2 = GEDot(worldnormal, worldnormal);
		if (len2 > 0.0f && GEIsFinite(len2))
			normalRsqrt = GERsqrt(len2);
		else if (len2 != 0.0f)
		{
			worldnormal[0] = 0.0f;
			worldnormal[1] = 0.0f;
			worldnormal[2] = 1.0f;
		}
		/* A zero normal stays zero: no diffuse or specular from any light (gpu/probe exp173; SOCOM
		 * UCES01242 has meshes without normals but lit). */
	}

	/* Time to generate some texture coords.  Lighting will handle shade mapping. */
	if (state->uvGenMode == GE_TEXMAP_TEXTURE_MATRIX)
		generate_tex(v, pos, normal);
	else if (state->uvGenMode == GE_TEXMAP_ENVIRONMENT_MAP)
		lighting_st(v, pos, worldnormal, normalRsqrt, state->lighting.viewDir);

	if (state->enableLighting)
		lighting_process(v, pos, worldnormal, normalRsqrt, &state->lighting);
}

/* How a vertex component is stored: signed, unsigned (weights, and UVs here), or a color's channel */
typedef enum raw_kind_t
{
	RAW_SIGNED,
	RAW_UNSIGNED,
	RAW_COLOR
} raw_kind_t;

/* A vertex color channel (0 r, 1 g, 2 b, 3 a) expanded to 8 bits. */
static float read_raw_color(const u8 *p, int fmt, int c)
{
	u16 v16;
	u32 color;

	memcpy(&v16, p, 2);
	switch (fmt)
	{
	case GE_VTYPE_COL_565 >> GE_VTYPE_COL_SHIFT:
		color = RGB565ToRGBA8888(v16);
		break;
	case GE_VTYPE_COL_5551 >> GE_VTYPE_COL_SHIFT:
		color = RGBA5551ToRGBA8888(v16);
		break;
	case GE_VTYPE_COL_4444 >> GE_VTYPE_COL_SHIFT:
		color = RGBA4444ToRGBA8888(v16);
		break;
	case GE_VTYPE_COL_8888 >> GE_VTYPE_COL_SHIFT:
		return (float)p[c];
	default:
		return 0.0f;
	}
	return (float)((color >> (8 * c)) & 0xFF);
}

static float read_raw(raw_kind_t kind, const u8 *p, int fmt, int i)
{
	if (kind == RAW_COLOR)
		return read_raw_color(p, fmt, i);
	switch (fmt)
	{
	case 1:
		return (kind == RAW_SIGNED ? ((const s8 *)p)[i] : p[i]) * (1.0f / 128.0f);
	case 2:
	{
		u16 v;

		memcpy(&v, p + 2 * i, sizeof(v));
		return (kind == RAW_SIGNED ? (s16)v : v) * (1.0f / 32768.0f);
	}
	case 3:
	{
		float v;

		memcpy(&v, p + 4 * i, sizeof(v));
		return v;
	}
	default:
		return 0.0f;
	}
}

/* Components of a vertex, morphed as the GE computes it (gpu/probe exp67, exp107): each frame's value times its
 * weight as a float24, summed in frame order with the GE's adder. */
static void read_morphed(float *dest, const VertexDecoder *dec, const u8 *in, int off, raw_kind_t kind, int fmt, int count)
{
	int c, k;

	for (c = 0; c < count; c++)
	{
		float acc = 0.0f;

		if (dec->morphcount <= 1)
		{
			dest[c] = read_raw(kind, in + off, fmt, c);
			continue;
		}
		for (k = 0; k < dec->morphcount; k++)
		{
			const float v = TruncateToFloat24(read_raw(kind, in + k * dec->onesize_ + off, fmt, c));
			const float w = TruncateToFloat24(gstate_c.morphWeights[k]);

			if (v != 0.0f && w != 0.0f)
			{
				const float term = ProductToFloat24((double)v * w);

				if (term != 0.0f)
					acc = acc == 0.0f ? term : TruncateToFloat24(GEAdd(acc, term));
			}
		}
		dest[c] = acc;
	}
}

static INLINE float accumulate(float acc, float term)
{
	if (term == 0.0f)
		return acc;
	return TruncateToFloat24(acc == 0.0f ? term : GEAdd(acc, term));
}

static void skin(float *dest, const float *src, float (*bones)[12], int count, bool translate)
{
	int b, c, j;

	for (c = 0; c < 3; c++)
	{
		float acc = 0.0f;

		for (b = 0; b < count; b++)
		{
			if (translate)
				acc = accumulate(acc, bones[b][9 + c]);
			for (j = 0; j < 3; j++)
			{
				const GERowTerm term = GEProduct(TruncateToFloat24(src[j]), bones[b][j * 3 + c]);
				acc                  = accumulate(acc, ldexpf((float)term.mantissa, term.lsbExp));
			}
		}
		dest[c] = acc;
	}
}

/* Skinning as the GE does it (gpu/probe exp68, exp70, exp71, bit exact): each bone matrix is scaled by
 * its weight, every entry a float24 product, and one accumulator then runs through all the bones in
 * order, adding each bone's translation, then x, y and z times its column, with the GE's adder.
 * Normals the same without the translation. With morph targets, the morph comes first, weights included
 * (gpu/probe exp108). Overwrites what the vertex decoder skinned in float. */
static void apply_skinning(u8 *decoded, const VertexDecoder *dec, const u8 *raw, int count)
{
	const DecVtxFormat *fmt = &dec->decFmt;
	float bones[8][12];
	float weights[8];
	float v[3];
	int b, k;

	for (; count > 0; count--, raw += dec->size, decoded += fmt->stride)
	{
		read_morphed(weights, dec, raw, dec->weightoff, RAW_UNSIGNED, dec->weighttype, dec->nweights);
		for (b = 0; b < dec->nweights; b++)
		{
			const float w = TruncateToFloat24(weights[b]);

			for (k = 0; k < 12; k++)
			{
				const float m = gstate.boneMatrix[b * 12 + k];
				bones[b][k]   = m == 0.0f || w == 0.0f ? 0.0f : ProductToFloat24((double)TruncateToFloat24(m) * w);
			}
		}
		if (dec->pos)
		{
			read_morphed(v, dec, raw, dec->posoff, RAW_SIGNED, dec->pos, 3);
			skin((float *)(decoded + fmt->posoff), v, bones, dec->nweights, true);
		}
		if (dec->nrm && fmt->nrmfmt == DEC_FLOAT_3)
		{
			read_morphed(v, dec, raw, dec->nrmoff, RAW_SIGNED, dec->nrm, 3);
			skin((float *)(decoded + fmt->nrmoff), v, bones, dec->nweights, false);
		}
	}
}

/* Morphing as the GE does it: positions and normals as read; UVs too (8 and 16 bit ones unsigned); colors per
 * channel expanded to 8 bits, the sum floored. Overwrites the decoder's float result. */
static void apply_morph(u8 *decoded, const VertexDecoder *dec, const u8 *raw, int count)
{
	const DecVtxFormat *fmt = &dec->decFmt;
	int c;

	for (; count > 0; count--, raw += dec->size, decoded += fmt->stride)
	{
		if (dec->pos)
			read_morphed((float *)(decoded + fmt->posoff), dec, raw, dec->posoff, RAW_SIGNED, dec->pos, 3);
		if (dec->nrm && fmt->nrmfmt == DEC_FLOAT_3)
			read_morphed((float *)(decoded + fmt->nrmoff), dec, raw, dec->nrmoff, RAW_SIGNED, dec->nrm, 3);
		if (dec->tc && fmt->uvfmt == DEC_FLOAT_2)
			read_morphed((float *)(decoded + fmt->uvoff), dec, raw, dec->tcoff, RAW_UNSIGNED, dec->tc, 2);
		if (dec->col && fmt->c0fmt == DEC_U8_4)
		{
			float color[4];

			read_morphed(color, dec, raw, dec->coloff, RAW_COLOR, dec->col, 4);
			for (c = 0; c < 4; c++)
			{
				const int value         = (int)floorf(color[c]);
				decoded[fmt->c0off + c] = (u8)(value < 0 ? 0 : value > 255 ? 255 : value);
			}
		}
	}
}

/* Decodes a draw's vertices, and returns how many. */
static int decode_vertices(TransformUnit *unit, const VertexDecoder *dec, const void *vertices, const void *indices, int vertex_count, u32 vertex_type)
{
	int count;
	u16 lower = 0;
	u16 upper = (u16)(vertex_count == 0 ? 0 : vertex_count - 1);

	if (indices)
		GetIndexBounds(indices, vertex_count, vertex_type, &lower, &upper);
	count = upper - lower + 1;
	if (vertex_count != 0)
	{
		const u8 *raw = (const u8 *)vertices + dec->size * lower;
		UVScale uv;

		uv.uScale = 1.0f;
		uv.vScale = 1.0f;
		uv.uOff   = 0.0f;
		uv.vOff   = 0.0f;
		if (!uses_ge_uv_scale(vertex_type))
		{
			uv.uScale = getFloat24(gstate.texscaleu);
			uv.vScale = getFloat24(gstate.texscalev);
			uv.uOff   = getFloat24(gstate.texoffsetu);
			uv.vOff   = getFloat24(gstate.texoffsetv);
		}
		vertex_decoder_decode(dec, unit->decoded, raw, &uv, count);
		if (dec->morphcount > 1 && !dec->throughmode)
			apply_morph(unit->decoded, dec, raw, count);
		if (dec->weighttype != 0 && !dec->throughmode)
			apply_skinning(unit->decoded, dec, raw, count);
	}

	unit->fmt         = &dec->decFmt;
	unit->indices     = indices;
	unit->vertex_type = vertex_type;
	unit->lower_bound = lower;
	/* If we're only using a subset of verts, it's better to decode with random access (usually.)
	 * However, if we're reusing a lot of verts, we should read and cache them. */
	unit->use_cache   = indices && vertex_count > count;
	if (unit->use_cache && unit->max_cached < count)
	{
		const int room = MAX(CACHED_VERTICES, count);
		ClipVertexData *cached;

		cached = (ClipVertexData *)realloc(unit->cached, room * sizeof(*cached));
		if (cached)
		{
			unit->cached     = cached;
			unit->max_cached = room;
		}
		else
			unit->use_cache = false;
	}
	return count;
}

static void next_vertex(TransformUnit *unit, ClipVertexData *vertex, int vtx)
{
	int index = vtx;

	if (unit->indices)
	{
		index = (int)vertex_index(unit->indices, unit->vertex_type, vtx) - unit->lower_bound;
		if (unit->use_cache)
		{
			*vertex = unit->cached[index];
			return;
		}
	}
	read_vertex(unit, vertex, index);
}

/* reversed: verts are in the opposite order of how the GE takes the triangle (matters for clipping). */
static void send_triangle(TransformUnit *unit, cull_t cull, const ClipVertexData *verts, int provoking, bool reversed)
{
	if (cull != CULL_CW)
		clip_triangle(&verts[0], &verts[1], &verts[2], &verts[provoking], unit->binner, reversed);
	if (cull != CULL_CCW)
		clip_triangle(&verts[2], &verts[1], &verts[0], &verts[provoking], unit->binner, !reversed);
}

/* One of a strip or fan, whose last vertex was just read. Odd triangles reach us in the opposite order from the
 * GE's (gpu/probe exp45). */
static void send_strip_triangle(TransformUnit *unit, cull_t cull, int provoking)
{
	const int wind = (unit->data_index - 1) % 2;

	send_triangle(unit, cull == CULL_OFF ? cull : (cull_t)((int)cull ^ wind), unit->data, provoking, wind != 0);
}

/* Some games send rectangles as a series of regular triangles.
 * We look for this, but only in throughmode. */
static void submit_triangle_pairs(TransformUnit *unit, int vertex_count)
{
	ClipVertexData buf[6];
	int vtx, i;

	for (vtx = 0; vtx < vertex_count; vtx += 6)
	{
		const RasterizerState *state = binner_state(unit->binner);
		int tl                       = -1;
		int br                       = -1;

		for (i = 0; i < 6; i++)
			next_vertex(unit, &buf[i], vtx + i);
		if (rectangle_from_pair(state, buf, &tl, &br) && rectangle_matches_triangles(state, &buf[tl].v, &buf[br].v))
			clip_rect(&buf[tl], &buf[br], unit->binner);
		else
		{
			send_triangle(unit, CULL_OFF, &buf[0], 2, false);
			send_triangle(unit, CULL_OFF, &buf[3], 2, false);
		}
	}
}

/* data_index may be more than 0 with vertex_count 0, for immediate mode. */
static void submit_points(TransformUnit *unit, int vertex_count)
{
	int i;

	for (i = 0; i < unit->data_index; i++)
		clip_point(&unit->data[i], unit->binner);
	unit->data_index = 0;
	for (i = 0; i < vertex_count; i++)
	{
		next_vertex(unit, &unit->data[0], i);
		clip_point(&unit->data[0], unit->binner);
	}
}

static void submit_lines(TransformUnit *unit, int vertex_count)
{
	ClipVertexData *data = unit->data;
	int i;

	for (i = 0; i < unit->data_index - 1; i += 2)
		clip_line(&data[i], &data[i + 1], unit->binner);
	unit->data_index &= 1;
	for (i = 0; i < vertex_count; i++)
	{
		next_vertex(unit, &data[unit->data_index++], i);
		if (unit->data_index == 2)
		{
			clip_line(&data[0], &data[1], unit->binner);
			unit->data_index = 0;
		}
	}
}

static void submit_triangles(TransformUnit *unit, cull_t cull, int vertex_count)
{
	int i;

	for (i = 0; i < vertex_count; i++)
	{
		next_vertex(unit, &unit->data[unit->data_index++], i);
		/* An incomplete prim stays for GE_PRIM_KEEP_PREVIOUS. */
		if (unit->data_index < 3)
			continue;
		unit->data_index = 0;
		send_triangle(unit, cull, unit->data, 2, false);
	}
	/* In case vertex_count was 0. */
	if (unit->data_index >= 3)
	{
		send_triangle(unit, cull, unit->data, 2, false);
		unit->data_index = 0;
	}
}

static void submit_rectangles(TransformUnit *unit, cull_t cull, int vertex_count)
{
	const bool detect    = (unit->vertex_type & GE_VTYPE_THROUGH) && cull == CULL_OFF;
	ClipVertexData *data = unit->data;
	int i;

	for (i = 0; i < vertex_count; i++)
	{
		next_vertex(unit, &data[unit->data_index++], i);
		if (unit->data_index != 4)
			continue;
		if (detect && rectangle_from_slices(binner_state(unit->binner), data))
		{
			data[1]          = data[3];
			unit->data_index = 2;
			continue;
		}
		clip_rect(&data[0], &data[1], unit->binner);
		clip_rect(&data[2], &data[3], unit->binner);
		unit->data_index = 0;
	}

	if (unit->data_index >= 2)
	{
		clip_rect(&data[0], &data[1], unit->binner);
		unit->data_index -= 2;
	}
}

static void submit_line_strip(TransformUnit *unit, int vertex_count)
{
	ClipVertexData *data = unit->data;
	/* Don't draw a line when loading the first vertex.
	 * If data_index is 1 or 2, etc., it means we're continuing a line strip. */
	bool skip            = unit->data_index == 0;
	int i;

	for (i = 0; i < vertex_count; i++)
	{
		next_vertex(unit, &data[(unit->data_index++) & 1], i);
		/* We already incremented data_index, so data_index & 1 is previous one. */
		if (!skip)
			clip_line(&data[unit->data_index & 1], &data[(unit->data_index & 1) ^ 1], unit->binner);
		skip = false;
	}
	/* If this is from immediate-mode drawing, we always had one new vert (already in data.) */
	if (unit->imm_draw && unit->data_index >= 2)
		clip_line(&data[unit->data_index & 1], &data[(unit->data_index & 1) ^ 1], unit->binner);
}

static void submit_triangle_strip(TransformUnit *unit, cull_t cull, int vertex_count)
{
	ClipVertexData *data = unit->data;
	/* Don't draw a triangle when loading the first two vertices. */
	int skip             = unit->data_index >= 2 ? 0 : 2 - unit->data_index;
	int start            = 0;
	int base, vtx;

	/* If index count == 4, check if we can convert to a rectangle.
	 * This is for Darkstalkers (and should speed up many 2D games). */
	if (unit->data_index == 0 && vertex_count >= 4 && (vertex_count & 1) == 0 && cull == CULL_OFF)
	{
		for (base = 0; base < vertex_count - 2; base += 2)
		{
			const RasterizerState *state = binner_state(unit->binner);
			int tl                       = -1;
			int br                       = -1;

			for (vtx = base == 0 ? 0 : 2; vtx < 4; vtx++)
				next_vertex(unit, &data[vtx], base + vtx);

			/* If a strip is effectively a rectangle, draw it as such!
			 * Otherwise, go into triangle mode.  Unfortunately, we re-read the verts. */
			if (!rectangle_from_strip(state, data, &tl, &br) || !rectangle_matches_triangles(state, &data[tl].v, &data[br].v))
				break;
			clip_rect(&data[tl], &data[br], unit->binner);
			start += 2;
			skip   = 2;
			if (base + 4 >= vertex_count)
			{
				start = vertex_count;
				break;
			}

			/* Just copy the first two so we can detect easier.
			 * TODO: Maybe should give detection two halves? */
			data[0]          = data[2];
			data[1]          = data[3];
			unit->data_index = 2;
		}
	}

	for (vtx = start; vtx < vertex_count; vtx++)
	{
		const int provoking = (unit->data_index++) % 3;

		next_vertex(unit, &data[provoking], vtx);
		if (skip > 0)
			skip--;
		else
			send_strip_triangle(unit, cull, provoking);
	}

	/* If this is from immediate-mode drawing, we always had one new vert (already in data.) */
	if (unit->imm_draw && unit->data_index >= 3)
		send_strip_triangle(unit, cull, (unit->data_index - 1) % 3);
}

static void submit_triangle_fan(TransformUnit *unit, cull_t cull, int vertex_count)
{
	const RasterizerState *state = binner_state(unit->binner);
	ClipVertexData *data         = unit->data;
	/* Don't draw a triangle when loading the first two vertices.
	 * (this doesn't count the central one.) */
	int skip                     = unit->data_index <= 1 ? 1 : 0;
	int start                    = 0;
	int vtx;

	/* Only read the central vertex if we're not continuing. */
	if (unit->data_index == 0 && vertex_count > 0)
	{
		next_vertex(unit, &data[0], 0);
		unit->data_index++;
		start = 1;
	}

	if (unit->data_index == 1 && vertex_count == 4 && cull == CULL_OFF)
	{
		int tl = -1;
		int br = -1;

		for (vtx = start; vtx < vertex_count; vtx++)
			next_vertex(unit, &data[vtx], vtx);
		if (rectangle_from_fan(state, data, &tl, &br) && rectangle_matches_triangles(state, &data[tl].v, &data[br].v))
		{
			clip_rect(&data[tl], &data[br], unit->binner);
			return;
		}
	}

	for (vtx = start; vtx < vertex_count; vtx++)
	{
		const int provoking = 2 - ((unit->data_index++) % 2);

		next_vertex(unit, &data[provoking], vtx);
		if (skip > 0)
			skip--;
		else
			send_strip_triangle(unit, cull, provoking);
	}

	/* If this is from immediate-mode drawing, we always had one new vert (already in data.) */
	if (unit->imm_draw && unit->data_index >= 3)
		send_strip_triangle(unit, cull, 2 - (unit->data_index - 1) % 2);
}

void transform_unit_submit(TransformUnit *unit, const VertexDecoder *dec, const void *vertices, const void *indices, GEPrimitiveType prim_type, int vertex_count, u32 vertex_type, int *bytes_read)
{
	const SoftDirty dirty = SOFT_DIRTY_LIGHT_ALL | SOFT_DIRTY_TRANSFORM_ALL;
	int count, i;
	cull_t cull;

	if (bytes_read)
		*bytes_read = vertex_count * dec->size;

	/* Frame skipping. */
	if (gstate_c.skipDrawReason & SKIPDRAW_SKIPFRAME)
		return;
	/* Vertices without position are just entirely culled.
	 * Note: Throughmode does draw 8-bit primitives, but positions are always zero - handled in decode. */
	if ((vertex_type & GE_VTYPE_POS_MASK) == 0)
		return;

	count = decode_vertices(unit, dec, vertices, indices, vertex_count, vertex_type);

	if (prim_type != GE_PRIM_KEEP_PREVIOUS)
	{
		unit->data_index = 0;
		unit->prev_prim  = prim_type;
	}
	else
		prim_type = unit->prev_prim;

	binner_update_state(unit->binner);
	unit->has_draws = true;

	if (binner_get_dirty(unit->binner) & dirty)
	{
		compute_transform_state(&unit->state, unit->fmt, vertex_type);
		binner_clear_dirty(unit->binner, dirty);
	}
	if (unit->use_cache)
	{
		for (i = 0; i < count; i++)
			read_vertex(unit, &unit->cached[i], i);
	}

	if (!gstate_is_cull_enabled() || gstate_is_mode_clear())
		cull = CULL_OFF;
	else
		cull = gstate_cull_mode() ? CULL_CCW : CULL_CW;

	switch (prim_type)
	{
	case GE_PRIM_POINTS:
		submit_points(unit, vertex_count);
		break;
	case GE_PRIM_LINES:
		submit_lines(unit, vertex_count);
		break;
	case GE_PRIM_TRIANGLES:
		if ((vertex_type & GE_VTYPE_THROUGH) && cull == CULL_OFF && unit->data_index == 0 && vertex_count >= 6 && vertex_count % 6 == 0)
			submit_triangle_pairs(unit, vertex_count);
		else
			submit_triangles(unit, cull, vertex_count);
		break;
	case GE_PRIM_RECTANGLES:
		submit_rectangles(unit, cull, vertex_count);
		break;
	case GE_PRIM_LINE_STRIP:
		submit_line_strip(unit, vertex_count);
		break;
	case GE_PRIM_TRIANGLE_STRIP:
		submit_triangle_strip(unit, cull, vertex_count);
		break;
	case GE_PRIM_TRIANGLE_FAN:
		submit_triangle_fan(unit, cull, vertex_count);
		break;
	default:
		ERROR_LOG(LOG_G3D, "Unexpected prim type: %d", prim_type);
		break;
	}
}

void transform_unit_submit_imm(TransformUnit *unit, const VertexDecoder *dec, const ClipVertexData *vert, u32 vertex_type)
{
	/* Where we put it is different for STRIP/FAN types. */
	switch (unit->prev_prim)
	{
	case GE_PRIM_POINTS:
	case GE_PRIM_LINES:
	case GE_PRIM_TRIANGLES:
	case GE_PRIM_RECTANGLES:
		/* This is the easy one.  transform_unit_submit() resets data_index. */
		unit->data[unit->data_index++] = *vert;
		break;
	case GE_PRIM_LINE_STRIP:
		/* This one alternates, and data_index > 0 means it draws a segment. */
		unit->data[(unit->data_index++) & 1] = *vert;
		break;
	case GE_PRIM_TRIANGLE_STRIP:
		unit->data[(unit->data_index++) % 3] = *vert;
		break;
	case GE_PRIM_TRIANGLE_FAN:
		unit->data[unit->data_index == 0 ? 0 : 2 - unit->data_index % 2] = *vert;
		unit->data_index++;
		break;
	default:
		break;
	}

	/* This now processes the step with shared logic, given the existing data. */
	unit->imm_draw = true;
	clip_set_cull_xy(false);
	transform_unit_submit(unit, dec, NULL, NULL, GE_PRIM_KEEP_PREVIOUS, 0, vertex_type, NULL);
	clip_set_cull_xy(true);
	unit->imm_draw = false;
}

void transform_unit_flush(TransformUnit *unit)
{
	if (!unit->has_draws)
		return;

	binner_flush(unit->binner);
	unit->has_draws = false;
}

void transform_unit_flush_if_overlap(TransformUnit *unit, bool modifying, u32 addr, u32 stride, u32 w, u32 h)
{
	if (!unit->has_draws)
		return;

	if (binner_has_pending_write(unit->binner, addr, stride, w, h) || (modifying && binner_has_pending_read(unit->binner, addr, stride, w, h)))
		transform_unit_flush(unit);
}

void transform_unit_notify_clut(TransformUnit *unit, const void *src)
{
	binner_update_clut(unit->binner, src);
}

void transform_unit_notify_tex_flush(TransformUnit *unit)
{
	binner_notify_tex_flush(unit->binner);
}

void transform_unit_set_dirty(TransformUnit *unit, SoftDirty flags)
{
	binner_set_dirty(unit->binner, flags);
}

SoftDirty transform_unit_get_dirty(const TransformUnit *unit)
{
	return binner_get_dirty(unit->binner);
}
