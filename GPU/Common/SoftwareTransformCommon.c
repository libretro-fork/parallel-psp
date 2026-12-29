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
#include <string.h>
#include <retro_miscellaneous.h>

#include "Common/Data/Color/RGBAUtil.h"
#include "Common/Math/simd.h"
#include "Core/CompatFlags.h"
#include "Core/Config.h"
#include "GPU/GPUState.h"
#include "GPU/Common/SoftwareTransformCommon.h"

/* This is the software transform pipeline, which is necessary for supporting RECT
 * primitives correctly without geometry shaders, and may be easier to use for
 * debugging than the hardware transform pipeline.
 *
 * Additionally, it performs some culling, clipping and clamping which it can do more accurately than the normal
 * hardware pipeline can.
 *
 * There's code here that simply expands transformed RECTANGLES into plain triangles, additionally LINEs and POINTs get expanded
 * to produce more PSP-like behavior.
 *
 * We're gonna have to keep software transforming RECTANGLES, unless we use a geom shader which we can't on OpenGL ES 2.0.
 *
 * The verts are in the order:  BR BL TL TR
 * 2   3       3   2        0   3          2   1
 *        to           to            or
 * 1   0       0   1        1   2          3   0
 *
 * Note: 0 is BR and 2 is TL.
 *
 * The PSP has a funky mechanism where the UV direction of screen-space rectangles is decided by the relative positioning
 * of the two corners defining the rectangle. This all boils down to a simple swap of the UVs of the two middle vertices,
 * after a check. */
static void rotate_uv(TransformedVertex *v)
{
	const float x1 = v[2].x;
	const float x2 = v[0].x;
	const float y1 = v[2].y;
	const float y2 = v[0].y;

	if ((x1 < x2 && y1 > y2) || (x1 > x2 && y1 < y2))
	{
		const float tempu = v[1].u;
		const float tempv = v[1].v;

		v[1].u = v[3].u;
		v[1].v = v[3].v;
		v[3].u = tempu;
		v[3].v = tempv;
	}
}

static bool sprite_border_fix_applies(void)
{
	return gstate_is_magnify_filtering_enabled() && gstate_is_alpha_blend_enabled() && gstate_blend_func_a() != GE_SRCBLEND_FIXA && gstate_is_texture_alpha_used();
}

/* Clears on the PSP are best done by drawing a series of vertical strips
 * in clear mode. This tries to detect that. */
static bool is_really_a_clear(const TransformedVertex *transformed, int numVerts, float x2, float y2)
{
	const float originY = transformed[0].y;
	/* Color and Z are decided by the second vertex, so only need to check those for matching color. */
	const u32 matchcolor = transformed[1].color0_32;
	const float matchz   = transformed[1].z;
	int i;

	if (transformed[0].x < 0.0f || originY < 0.0f || transformed[0].x > 0.5f || originY > 0.5f)
		return false;

	for (i = 1; i < numVerts; i++)
	{
		const TransformedVertex *v = &transformed[i];

		if ((i & 1) == 0)
		{
			/* Top left of a rectangle. Should probably do some smarter check. */
			if (v->y != originY || fabsf(v->x - v[-1].x) > 0.0625f)
				return false;
		}
		else
		{
			/* Bottom right */
			if (v->color0_32 != matchcolor || v->z != matchz || v->y < y2 || v->x <= v[-1].x)
				return false;
		}
	}

	/* The last vertical strip often extends outside the drawing area so we don't want an equality check.
	 * But make sure it at least fully covers it. */
	return !(transformed[numVerts - 1].x < x2);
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

static u32 read_color(const u8 *vertex, const DecVtxFormat *fmt)
{
	u32 color;

	memcpy(&color, vertex + fmt->c0off, sizeof(color));
	return color;
}

/* Does not touch the coordinates or the colors. No lighting. */
static void transform_through(TransformedVertex *transformed, const u8 *decoded, const DecVtxFormat *fmt, int count, int prim)
{
	const u32 materialAmbient = gstate_material_ambient_rgba();
	/* For through rectangles, we do this scaling in expand_rectangles(). */
	const float uscale        = prim != GE_PRIM_RECTANGLES ? 1.0f / gstate_c.curTextureWidth : 1.0f;
	const float vscale        = prim != GE_PRIM_RECTANGLES ? 1.0f / gstate_c.curTextureHeight : 1.0f;

	for (; count > 0; count--, decoded += fmt->stride, transformed++)
	{
		memcpy(transformed->pos, decoded + fmt->posoff, 3 * sizeof(float));
		transformed->pos_w     = 1.0f;
		transformed->color0_32 = fmt->c0fmt ? read_color(decoded, fmt) : materialAmbient;
		if (fmt->uvfmt)
		{
			const float *uv = (const float *)(decoded + fmt->uvoff);

			transformed->u = uv[0] * uscale;
			transformed->v = uv[1] * vscale;
		}
		else
		{
			transformed->u = 0.0f;
			transformed->v = 0.0f;
		}
		transformed->uv_w = 1.0f;

		/* Ignore color1 and fog, never used in throughmode anyway.
		 * The w of uv is also never used (hardcoded to 1.0.) */
	}
}

/* Here's the best opportunity to try to detect rectangles used to clear the screen, and
 * replace them with real clears. This can provide a speedup on certain mobile chips.
 *
 * An alternative option is to simply ditch all the verts except the first and last to create a single
 * rectangle out of many. Quite a small optimization though.
 * TODO: This bleeds outside the play area in non-buffered mode. Big deal? Probably not.
 * TODO: Allow creating a depth clear and a color draw. */
static bool try_clear(const SoftwareTransformParams *params, int numVerts, SoftwareTransformResult *result)
{
	const TransformedVertex *transformed = params->transformed;
	/* If alpha is not allowed to be separate, it must match for both depth/stencil and color.  Vulkan requires this. */
	const bool alphaMatchesColor         = gstate_is_clear_mode_color_mask() == gstate_is_clear_mode_alpha_mask();
	const bool depthMatchesStencil       = gstate_is_clear_mode_alpha_mask() == gstate_is_clear_mode_depth_mask();
	float depth;

	if (!params->allowClear || !is_really_a_clear(transformed, numVerts, (float)(gstate_scissor_x2() + 1), (float)(gstate_scissor_y2() + 1)))
		return false;
	if (!params->allowSeparateAlphaClear && !(alphaMatchesColor && depthMatchesStencil))
		return false;
	if (gstate_is_clear_mode_alpha_mask() && gstate_stencil_write_mask() != 0x00)
		return false;

	depth = transformed[1].z;
	depth = (depth < 0.0f ? 0.0f : depth > 65535.0f ? 65535.0f : depth) / 65535.0f;
	/* Non-zero depth clears are unusual, but some drivers don't match drawn depth values to cleared values.
	 * Games sometimes expect exact matches (see #12626, for example) for equal comparisons. */
	if (params->everUsedEqualDepth && gstate_is_clear_mode_depth_mask() && depth > 0.0f && depth < 1.0f)
		return false;

	result->color = transformed[1].color0_32;
	result->depth = depth;
	gpuStats.perFrame.numClears++;
	return true;
}

static void project_tex(float *uv, const float *pos, const float *normal)
{
	float source[4];

	switch (gstate_uv_proj_mode())
	{
	case GE_PROJMAP_POSITION: /* Use model space XYZ as source */
		memcpy(source, pos, 3 * sizeof(float));
		break;
	case GE_PROJMAP_UV: /* Use unscaled UV as source */
		source[0] = uv[0];
		source[1] = uv[1];
		source[2] = 0.0f;
		break;
	case GE_PROJMAP_NORMALIZED_NORMAL:
		/* A zero one stays zero. */
		memcpy(source, normal, 3 * sizeof(float));
		if (vec3_dot(source, source) != 0.0f)
			vec3_normalize_or_001(source);
		break;
	default: /* The normal as it is */
		memcpy(source, normal, 3 * sizeof(float));
		break;
	}
	source[3] = 0.0f;
	v4f_store3(uv, v4f_transform_43(v4f_load(source), gstate.tgenMatrix));
}

/* To clip space. Projection happens later in project_clip_and_expand(). */
static void transform_vertices(TransformedVertex *transformed, const u8 *decoded, const DecVtxFormat *fmt, u32 vertType, int count)
{
	const bool lit              = gstate_is_lighting_enabled();
	const bool lmode            = lit && gstate_is_using_secondary_color();
	const bool negateNormals    = gstate_are_normals_reversed();
	const float widthFactor     = (float)gstate_texture_width(0) / (float)gstate_c.curTextureWidth;
	const float heightFactor    = (float)gstate_texture_height(0) / (float)gstate_c.curTextureHeight;
	const int uvGenMode         = gstate_uv_gen_mode();
	const u32 materialAmbient   = gstate_material_ambient_rgba();
	lighter_t lighter;
	float fog[2];
	float viewDir[3];
	int i;

	lighter_init(&lighter, vertType);
	read_fog_coef(fog);
	PSPViewDirection(viewDir, gstate.viewMatrix);

	for (; count > 0; count--, decoded += fmt->stride, transformed++)
	{
		const float *pos     = (const float *)(decoded + fmt->posoff);
		const u32 color      = fmt->c0fmt ? read_color(decoded, fmt) : materialAmbient;
		const v4f world      = v4f_transform_43(v4f_set(pos[0], pos[1], pos[2], 1.0f), gstate.worldMatrix);
		const v4f view       = v4f_transform_43(world, gstate.viewMatrix);
		float *uv            = transformed->uv;
		float normal[4]      = { 0.0f, 0.0f, 1.0f, 0.0f };
		float worldnormal[3] = { 0.0f, 0.0f, 1.0f };
		float worldpos[4];

		v4f_store(worldpos, world);
		if (fmt->uvfmt)
			memcpy(uv, decoded + fmt->uvoff, 2 * sizeof(float));
		else
		{
			uv[0] = 0.0f;
			uv[1] = 0.0f;
		}
		uv[2] = 1.0f;

		if (fmt->nrmfmt)
		{
			read_normal(normal, decoded, fmt);
			if (negateNormals)
			{
				for (i = 0; i < 3; i++)
					normal[i] = -normal[i];
			}
			v4f_store3(worldnormal, v4f_transform_33(v4f_load(normal), gstate.worldMatrix));
			vec3_normalize_or_001(worldnormal);
		}

		/* The colors are clamped as they're stored. */
		if (lit)
		{
			float unlit[4], color0[4], color1[4];

			v4f_store(unlit, v4f_from_rgba(color));
			lighter_light(&lighter, color0, color1, unlit, worldpos, worldnormal);
			if (lmode)
			{
				transformed->color0_32 = v4f_to_rgba(v4f_load(color0));
				transformed->color1_32 = v4f_to_rgba(v4f_load(color1));
			}
			else
			{
				transformed->color0_32 = v4f_to_rgba(v4f_add(v4f_load(color0), v4f_load(color1)));
				transformed->color1_32 = 0;
			}
		}
		else
		{
			transformed->color0_32 = color;
			transformed->color1_32 = 0;
		}

		/* Perform texture coordinate generation after the transform and lighting - one style of UV depends on lights.
		 * Plain UVs were already scaled by the vertex decoder. */
		if (uvGenMode == GE_TEXMAP_TEXTURE_MATRIX)
			project_tex(uv, pos, normal);
		else if (uvGenMode == GE_TEXMAP_ENVIRONMENT_MAP)
		{
			/* Shade mapping - use two light sources to generate U and V.
			 * Might not have lighting enabled, so don't use lighter. */
			uv[0] = PSPShadeMapCoord(gstate_uvls0(), worldpos, worldnormal, viewDir);
			uv[1] = PSPShadeMapCoord(gstate_uvls1(), worldpos, worldnormal, viewDir);
		}
		uv[0] *= widthFactor;
		uv[1] *= heightFactor;

		transformed->fog = (v4f_lane(view, 2) + fog[0]) * fog[1];
		v4f_store(transformed->pos, v4f_transform_44(view, gstate.projMatrix));

		/* Vertex depth rounding is done in the shader if enabled, to simulate the 16-bit depth buffer. */
	}
}

/* Modifies the vertices in-place. Applies viewport and projection. */
static void project_vertices(TransformedVertex *transformed, int count)
{
	const v4f offset = v4f_from_f24(&gstate.viewportxcenter);
	const v4f scale  = v4f_from_f24(&gstate.viewportxscale);
	int i;

	for (i = 0; i < count; i++)
	{
		const v4f pos       = v4f_load(transformed[i].pos);
		const v4f projected = v4f_add(v4f_scale(v4f_mul(pos, scale), 1.0f / transformed[i].pos_w), offset);

		/* We'll still need w later. */
		v4f_store(transformed[i].pos, v4f_with_lane3(projected, pos));
	}
}

static INLINE float lerp(float a, float b, float t)
{
	return a + (b - a) * t;
}

/* Where an edge crosses the near plane */
static void near_plane_vertex(TransformedVertex *dest, const TransformedVertex *a, const TransformedVertex *b)
{
	/* z = a.z + t * (b.z - a.z) and w = a.w + t * (b.w - a.w), so z = -w at: */
	const float denominator = (b->z - a->z) + (b->pos_w - a->pos_w);
	float t                 = 0.0f;

	if (fabsf(denominator) > 0.000001f)
		t = (-a->z - a->pos_w) / denominator;
	/* Clamp safely due to float precision */
	if (t < 0.0f)
		t = 0.0f;
	if (t > 1.0f)
		t = 1.0f;

	dest->x     = lerp(a->x, b->x, t);
	dest->y     = lerp(a->y, b->y, t);
	dest->pos_w = lerp(a->pos_w, b->pos_w, t);
	/* Exactly on it, whatever the precision */
	dest->z     = -dest->pos_w;
	dest->u     = lerp(a->u, b->u, t);
	dest->v     = lerp(a->v, b->v, t);
	dest->uv_w  = lerp(a->uv_w, b->uv_w, t);
	dest->fog   = lerp(a->fog, b->fog, t);

	/* note: colorBlend is backwards. */
	dest->color0_32 = colorBlend(b->color0_32, a->color0_32, t);
	dest->color1_32 = colorBlend(b->color1_32, a->color1_32, t);
}

/* Culls triangles, and clips them at the near plane, with new vertices after the others. Returns how many indices are left.
 * TODO: Should this somehow match the cull plane, which is at -3F8000FF (-1.0 minus an epsilon seemingly derived from a 15-bit mantissa). */
static int clip_triangles(TransformedVertex *transformed, int *transformedCount, const u16 *inds, int numInds, u16 *indsOut)
{
	const u16 *start = indsOut;
	int i, j;

	for (i = 0; i < numInds; i += 3)
	{
		const u16 *tri  = inds + i;
		int insideCount = 0;
		bool allBeyond  = true;
		bool inside[3];
		u16 poly[4];
		int length = 0;

		for (j = 0; j < 3; j++)
		{
			const TransformedVertex *v = &transformed[tri[j]];

			inside[j]    = v->z >= -v->pos_w;
			insideCount += inside[j];
			if (v->z <= v->pos_w)
				allBeyond = false;
		}

		if (insideCount == 3)
		{
			memcpy(indsOut, tri, 3 * sizeof(*tri));
			indsOut += 3;
			continue;
		}
		/* All before the near plane, or beyond the far one */
		if (insideCount == 0 || allBeyond)
			continue;

		for (j = 0; j < 3; j++)
		{
			const int next = j == 2 ? 0 : j + 1;

			/* What's inside stays a part of the polygon. */
			if (inside[j])
				poly[length++] = tri[j];
			if (inside[j] != inside[next])
			{
				near_plane_vertex(&transformed[*transformedCount], &transformed[tri[j]], &transformed[tri[next]]);
				poly[length++] = (u16)(*transformedCount)++;
			}
		}

		indsOut[0] = poly[0];
		indsOut[1] = poly[1];
		indsOut[2] = poly[2];
		indsOut   += 3;
		if (length == 4)
		{
			indsOut[0] = poly[0];
			indsOut[1] = poly[2];
			indsOut[2] = poly[3];
			indsOut   += 3;
		}
	}

	gpuStats.perFrame.numSoftClippedTriangles++;
	return (int)(indsOut - start);
}

/* Drops triangles with even one vertex outside in z, still in clip space. See the comment in VertexShader for the
 * epsilons. Returns how many indices are left. */
static int cull_triangles(const TransformedVertex *transformed, const u16 *inds, int numInds, u16 *indsOut)
{
	const u16 *start = indsOut;
	int i, j;

	for (i = 0; i < numInds - 2; i += 3)
	{
		bool outside = false;

		for (j = 0; j < 3; j++)
		{
			const float z     = transformed[inds[i + j]].z;
			const float w     = transformed[inds[i + j]].pos_w;
			const float delta = 0.0000304f / w;

			if (z > w + delta || z < -(w + delta))
				outside = true;
		}
		if (outside)
			continue;
		memcpy(indsOut, inds + i, 3 * sizeof(*inds));
		indsOut += 3;
	}
	return (int)(indsOut - start);
}

/* Moves the UVs of a sprite made of two triangles inward, so that on upscaled resolutions we can avoid unexpected filtering
 * artifacts. The vertex order can really be anything: we just need to find the shared edge, and then check the opposite vertices.
 *
 *  a ---------------- cornerA
 *  |   \                   |
 *  |       \               |
 *  |           \           |
 *  |               \       |
 *  |                   \   |
 *  cornerB ---------------- b */
static void fix_sprite_border(TransformedVertex *transformed, const u16 *quad, float uScale, float vScale, float borderFix)
{
	TransformedVertex *a, *b, *cornerA, *cornerB;
	const bool topleft = borderFix < 0.0f;
	int shared[2]      = { -1, -1 };
	int corner[2]      = { -1, -1 };
	float du, dv;
	int i, j;

	for (i = 0; i < 3; i++)
	{
		for (j = 0; j < 3; j++)
		{
			if (quad[i] != quad[3 + j])
				continue;
			if (shared[0] == -1)
				shared[0] = quad[i];
			else if (quad[i] != shared[0])
				shared[1] = quad[i];
		}
	}
	/* We'll miss sprites made from pure triangle lists, but let's look into that later. */
	if (shared[1] == -1)
		return;

	for (i = 0; i < 6; i++)
	{
		if (quad[i] == shared[0] || quad[i] == shared[1])
			continue;
		if (corner[0] != -1)
		{
			corner[1] = quad[i];
			break;
		}
		corner[0] = quad[i];
	}
	if (corner[1] == -1 || corner[0] == corner[1])
		return;

	a       = &transformed[shared[0]];
	b       = &transformed[shared[1]];
	cornerA = &transformed[corner[0]];
	cornerB = &transformed[corner[1]];

	/* The corners share y with one shared vertex, and x with the other. TODO: The other way round */
	if (a->y != cornerA->y || b->y != cornerB->y || a->x != cornerB->x || b->x != cornerA->x)
		return;
	if (a->u != cornerB->u || b->u != cornerA->u || a->v != cornerA->v || b->v != cornerB->v)
		return;

	borderFix = fabsf(borderFix);
	/* Avoid messing with full screen sprites. */
	du        = b->u - a->u;
	dv        = b->v - a->v;
	if (du != 0.0f && fabsf(b->x - a->x) != 480.0f)
	{
		const float amount = borderFix * (1.0f / uScale) * (du > 0.0f ? 1.0f : -1.0f);

		if (topleft)
		{
			a->u       += amount;
			cornerB->u += amount;
		}
		cornerA->u -= amount;
		b->u       -= amount;
	}
	if (dv != 0.0f && fabsf(b->y - a->y) != 272.0f)
	{
		const float amount = borderFix * (1.0f / vScale) * (dv > 0.0f ? 1.0f : -1.0f);

		if (topleft)
		{
			a->v       += amount;
			cornerA->v += amount;
		}
		cornerB->v -= amount;
		b->v       -= amount;
	}
}

/* Whether every triangle's UVs move as its positions do, in texels.
 * TODO: We should probably take uv scale into account? */
static bool triangles_are_pixel_mapped(const TransformedVertex *transformed, const u16 *inds, int numInds)
{
	const float uScale = gstate_c.curTextureWidth;
	const float vScale = gstate_c.curTextureHeight;
	int i, j;

	for (i = 0; i < numInds; i += 3)
	{
		for (j = 0; j < 3; j++)
		{
			const TransformedVertex *a = &transformed[inds[i + j]];
			const TransformedVertex *b = &transformed[inds[i + (j == 2 ? 0 : j + 1)]];

			/* Unfortunately we need to reverse the previous UV scaling operation. Fortunately these are powers of two
			 * so the operations are exact. */
			if (fabsf((a->u - b->u) * uScale) != fabsf(a->x - b->x) || fabsf((a->v - b->v) * vScale) != fabsf(a->y - b->y))
				return false;
		}
	}
	return true;
}

/* Two triangles: BR-TR-TL and BL-BR-TL */
static INLINE void write_quad(u16 *inds, int first)
{
	inds[0] = (u16)first;
	inds[1] = (u16)(first + 1);
	inds[2] = (u16)(first + 2);
	inds[3] = (u16)(first + 3);
	inds[4] = (u16)first;
	inds[5] = (u16)(first + 2);
}

/* Whether as many quads fit: their indices are written after those that came in. */
static bool quads_fit(int quads, int vertexCount, int vertsSize, int indsSize)
{
	return vertexCount + quads * 6 <= indsSize && quads * 4 <= vertsSize;
}

/* NOTE: We will accept it as pixel mapped if only one dimension is stretched. This fixes dialog frames in FFI.
 * Though, there could be false positives in other games due to this. Let's see if it is a problem... */
static bool rectangles_are_pixel_mapped(const TransformedVertex *transformed, const u16 *inds, int vertexCount)
{
	int i;

	for (i = 0; i < vertexCount; i += 2)
	{
		const TransformedVertex *tl = &transformed[inds[i]];
		const TransformedVertex *br = &transformed[inds[i + 1]];
		const float dx              = br->x - tl->x;
		const float dy              = br->y - tl->y;

		if (dx <= 0 || dy <= 0 || (dx != br->u - tl->u && dy != br->v - tl->v))
			return false;
	}
	return true;
}

static int expand_rectangles(const TransformedVertex *transformed, TransformedVertex *trans, const u16 *inds, u16 *indsOut, int vertexCount, bool throughmode, bool *pixelMapped)
{
	const float borderFix = psp_compat_flags()->SpriteBorderFix;
	const float uScale    = throughmode ? 1.0f / gstate_c.curTextureWidth : 1.0f;
	const float vScale    = throughmode ? 1.0f / gstate_c.curTextureHeight : 1.0f;
	float fixTL[2]        = { 0.0f, 0.0f };
	float fixBR[2]        = { 0.0f, 0.0f };
	int i, c;

	*pixelMapped = g_Config.bSmart2DTexFiltering && !gstate_c.textureIsVideo && rectangles_are_pixel_mapped(transformed, inds, vertexCount);
	if (!*pixelMapped && borderFix != 0.0f && sprite_border_fix_applies())
	{
		fixBR[0] = (fabsf(borderFix) / uScale) / gstate_c.curTextureWidth;
		fixBR[1] = (fabsf(borderFix) / vScale) / gstate_c.curTextureHeight;
		if (borderFix < 0.0f)
		{
			fixTL[0] = fixBR[0];
			fixTL[1] = fixBR[1];
		}
	}

	for (i = 0; i < vertexCount; i += 2, trans += 4, indsOut += 6)
	{
		const TransformedVertex *tl = &transformed[inds[i]];
		const TransformedVertex *br = &transformed[inds[i + 1]];
		float z                     = br->z;

		/* Apply Z clamping. It appears clipping/culling does not affect rectangles, see #12058.
		 * TODO: We might want to make this 65536.999. Since those will pass, and if a game mixes through and non-through... */
		if (z > 65535.0f)
			z = 65535.0f;
		else if (z < 0.0f)
			z = 0.0f;

		for (c = 0; c < 4; c++)
		{
			trans[c]   = *br;
			trans[c].z = z;
		}
		/* bottom right, top right, top left, bottom left */
		trans[0].u = (br->u - fixBR[0]) * uScale;
		trans[0].v = (br->v - fixBR[1]) * vScale;
		trans[2].x = tl->x;
		trans[2].y = tl->y;
		trans[2].u = (tl->u + fixTL[0]) * uScale;
		trans[2].v = (tl->v + fixTL[1]) * vScale;
		trans[1].y = tl->y;
		trans[1].u = trans[0].u;
		trans[1].v = trans[2].v;
		trans[3].x = tl->x;
		trans[3].u = trans[2].u;
		trans[3].v = trans[0].v;

		/* TODO: Should we apply the sprite border fix before or after rotation? Likely after, right? */
		rotate_uv(trans);
		write_quad(indsOut, i * 2);
	}
	return vertexCount * 3;
}

static void offset_copy(TransformedVertex *dest, const TransformedVertex *src, float x, float y)
{
	*dest    = *src;
	dest->x += x;
	dest->y += y;
}

static int expand_lines(const TransformedVertex *transformed, TransformedVertex *trans, const u16 *inds, u16 *indsOut, int vertexCount)
{
	const bool centered = psp_compat_flags()->CenteredLines;
	int i;

	for (i = 0; i < vertexCount; i += 2, trans += 4, indsOut += 6)
	{
		const TransformedVertex *a = &transformed[inds[i]];
		const TransformedVertex *b = &transformed[inds[i + 1]];
		float x, y, length;

		if (!centered)
		{
			/* Lines meant to be as closely compatible with upscaled 2D drawing as possible.
			 * Sort the points so our perpendicular will bias the right direction. */
			const TransformedVertex *top    = a->y <= b->y ? a : b;
			const TransformedVertex *bottom = a->y <= b->y ? b : a;
			const bool sorted               = top->y != bottom->y || top->x > bottom->x;

			b = sorted ? top : bottom;
			a = sorted ? bottom : top;
		}

		/* Okay, let's calculate the perpendicular. */
		x      = -(b->y - a->y);
		y      = b->x - a->x;
		length = sqrtf(x * x + y * y);
		x     /= length;
		y     /= length;

		if (centered)
		{
			/* Lines meant to be pretty in 3D like in Echochrome.
			 * We expand them in both directions for symmetry, so we need to halve the expansion. */
			x *= 0.5f;
			y *= 0.5f;
			offset_copy(&trans[0], b, x, y);
			offset_copy(&trans[1], a, x, y);
			offset_copy(&trans[2], a, -x, -y);
			offset_copy(&trans[3], b, -x, -y);
		}
		else
		{
			offset_copy(&trans[0], a, x, y);
			trans[0].u += x * trans[0].uv_w;
			trans[0].v += y * trans[0].uv_w;
			offset_copy(&trans[1], b, x, y);
			trans[1].u += x * trans[1].uv_w;
			trans[1].v += y * trans[1].uv_w;
			trans[2]    = *b;
			trans[3]    = *a;
		}
		write_quad(indsOut, i * 2);
	}
	return vertexCount * 3;
}

static int expand_points(const TransformedVertex *transformed, TransformedVertex *trans, const u16 *inds, u16 *indsOut, int vertexCount)
{
	const float du = 1.0f / gstate_c.curTextureWidth;
	const float dv = 1.0f / gstate_c.curTextureHeight;
	int i;

	for (i = 0; i < vertexCount; i++, trans += 4, indsOut += 6)
	{
		const TransformedVertex *tl = &transformed[inds[i]];

		/* bottom right, top right, top left, bottom left */
		trans[0]    = *tl;
		trans[0].x += 1.0f;
		trans[0].y += 1.0f;
		trans[0].u += du * tl->uv_w;
		trans[0].v += dv * tl->uv_w;
		trans[1]    = trans[0];
		trans[1].y  = tl->y;
		trans[1].v  = tl->v;
		trans[2]    = *tl;
		trans[3]    = trans[0];
		trans[3].x  = tl->x;
		trans[3].u  = tl->u;
		write_quad(indsOut, i * 4);
	}
	return vertexCount * 6;
}

static SoftwareTransformAction project_clip_and_expand(const SoftwareTransformParams *params, int prim, bool throughmode, int numVerts, int vertsSize, int vertexCount, u16 **inds, int indsSize, SoftwareTransformResult *result)
{
	TransformedVertex *transformed = params->transformed;
	TransformedVertex *expanded    = params->transformedExpanded;
	const u16 *indsIn              = *inds;
	u16 *indsOut;
	int quads;

	result->pixelMapped = false;
	if (prim == GE_PRIM_TRIANGLES)
	{
		/* We can simply draw the unexpanded buffer, although we do also take the opportunity to perform culling. */
		const bool flat = (params->clipInfoFlags & (CLIP_INFO_VALID | CLIP_INFO_FLAT_Z)) == (CLIP_INFO_VALID | CLIP_INFO_FLAT_Z);

		result->drawBuffer      = transformed;
		result->drawVertexCount = numVerts;
		result->drawIndexCount  = vertexCount;

		if (flat)
		{
			const float borderFix = sprite_border_fix_applies() ? psp_compat_flags()->SpriteBorderFix : 0.0f;
			int i;

			if (gstate_is_magnify_filtering_enabled() && g_Config.bSmart2DTexFiltering && !gstate_c.textureIsVideo)
				result->pixelMapped = triangles_are_pixel_mapped(transformed, indsIn, vertexCount);
			if (borderFix != 0.0f)
			{
				/* This assumes that we have a list of two-triangle sprites. If not the position checks will fail anyway. */
				for (i = 0; i < vertexCount - 5; i += 6)
					fix_sprite_border(transformed, indsIn + i, gstate_c.curTextureWidth, gstate_c.curTextureHeight, borderFix);
			}
		}

		if (!throughmode)
		{
			/* Culling and clipping needs to be done here, it doesn't happen in the shader in the case of software transform.
			 * However, fast culling should already have taken care of the Z<-W and Z>W culling, but we check for it on a per-triangle
			 * basis here anyway. For each triangle, throw away the indices if:
			 *  - Depth clip/clamp on, and ALL verts are outside *in the same direction*.
			 *  - Depth clip/clamp off, and ANY vert is outside. */
			*inds = *inds + vertexCount;
			if (gstate_is_depth_clip_enabled())
			{
				result->drawIndexCount = clip_triangles(transformed, &numVerts, indsIn, vertexCount, *inds);
				result->drawVertexCount = numVerts;
			}
			else
				result->drawIndexCount = cull_triangles(transformed, indsIn, vertexCount, *inds);
			project_vertices(transformed, numVerts);
		}
	}
	else
	{
		/* Rectangles and lines always need 2 vertices, disregard the last one if there's an odd number.
		 * TODO: We should cull these outside -W<Z<W here if *both* points are outside in the same direction,
		 * like we do with triangles. */
		quads                   = prim == GE_PRIM_POINTS ? vertexCount : vertexCount / 2;
		result->drawVertexCount = 0;
		result->drawIndexCount  = 0;
		result->drawBuffer      = NULL;
		if (!throughmode)
			project_vertices(transformed, numVerts);
		/* Kill the draw if it doesn't fit. */
		if (!quads_fit(quads, vertexCount, vertsSize, indsSize))
			return SW_CULLED;

		if (prim != GE_PRIM_POINTS)
			vertexCount &= ~1;
		indsOut = *inds + vertexCount;
		if (prim == GE_PRIM_RECTANGLES)
			result->drawIndexCount = expand_rectangles(transformed, expanded, indsIn, indsOut, vertexCount, throughmode, &result->pixelMapped);
		else if (prim == GE_PRIM_LINES)
			result->drawIndexCount = expand_lines(transformed, expanded, indsIn, indsOut, vertexCount);
		else
			result->drawIndexCount = expand_points(transformed, expanded, indsIn, indsOut, vertexCount);
		result->drawVertexCount = quads * 4;
		result->drawBuffer      = expanded;
		*inds                   = indsOut;

		/* We don't know the color until here, so we have to do it now, instead of in StateMapping.
		 * Might want to reconsider the order of things later... */
		if (prim == GE_PRIM_RECTANGLES && gstate_is_mode_clear() && gstate_is_clear_mode_alpha_mask())
		{
			/* Take the bottom right alpha value of the first rect as the stencil value.
			 * Technically, each rect could individually fill its stencil, but most of the
			 * time they use the same one. */
			result->setStencil   = true;
			result->stencilValue = (u8)(vertexCount > 1 ? transformed[indsOut[1]].color0_32 >> 24 : 0);
		}
	}

	if (gstate_is_mode_clear())
		gpuStats.perFrame.numClears++;
	return SW_DRAW_INDEXED;
}

SoftwareTransformAction software_transform(const SoftwareTransformParams *params, int prim, u32 vertType, const DecVtxFormat *fmt, int numDecodedVerts, int vertsSize, int vertexCount, u16 **inds, int indsSize, SoftwareTransformResult *result)
{
	const bool throughmode = (vertType & GE_VTYPE_THROUGH_MASK) != 0;

	if (throughmode)
	{
		transform_through(params->transformed, params->decoded, fmt, numDecodedVerts, prim);
		if (numDecodedVerts > 1 && prim == GE_PRIM_RECTANGLES && gstate_is_mode_clear() && try_clear(params, numDecodedVerts, result))
			return SW_CLEAR;
	}
	else
		transform_vertices(params->transformed, params->decoded, fmt, vertType, numDecodedVerts);

	return project_clip_and_expand(params, prim, throughmode, numDecodedVerts, vertsSize, vertexCount, inds, indsSize, result);
}

void index_provoking_last_to_first(int prim, u16 *inds, int indsSize)
{
	int i;

	switch (prim)
	{
	case GE_PRIM_LINES:
		/* Swap every two indices. */
		for (i = 0; i < indsSize - 1; i += 2)
		{
			const u16 temp = inds[i];

			inds[i]     = inds[i + 1];
			inds[i + 1] = temp;
		}
		break;
	case GE_PRIM_TRIANGLES:
		/* Rotate the triangle so the last becomes the first, without changing the winding order.
		 * This could be done with a series of pshufb, although with some "interesting"
		 * boundary conditions since 16 is not divisible by 3. */
		for (i = 0; i < indsSize - 2; i += 3)
		{
			const u16 temp = inds[i + 2];

			inds[i + 2] = inds[i + 1];
			inds[i + 1] = inds[i];
			inds[i]     = temp;
		}
		break;
	default:
		/* Nothing to do for points, and rectangles are already using the 2nd vertex. */
		break;
	}
}

/* Up to four weights */
static void read_weights(float *weights, const u8 *src, int format)
{
	int i;

	if (format >= DEC_FLOAT_1 && format <= DEC_FLOAT_4)
		memcpy(weights, src, (format - DEC_FLOAT_1 + 1) * sizeof(float));
	else if (format >= DEC_U8_1 && format <= DEC_U8_4)
	{
		for (i = 0; i <= format - DEC_U8_1; i++)
			weights[i] = src[i] * (1.0f / 128.0f);
	}
	else if (format >= DEC_U16_1 && format <= DEC_U16_4)
	{
		for (i = 0; i <= format - DEC_U16_1; i++)
			weights[i] = ((const u16 *)src)[i] * (1.0f / 32768.0f);
	}
}

static void skin_vertex(SimpleVertex *sv, const u8 *vertex, const DecVtxFormat *fmt, int numBoneWeights)
{
	const v4f pos    = v4f_set(sv->pos[0], sv->pos[1], sv->pos[2], 1.0f);
	const v4f nrm    = v4f_set(sv->nrm[0], sv->nrm[1], sv->nrm[2], 0.0f);
	v4f psum         = v4f_zero();
	v4f nsum         = v4f_zero();
	float weights[8] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	int w;

	read_weights(weights, vertex + fmt->w0off, fmt->w0fmt);
	read_weights(weights + 4, vertex + fmt->w1off, fmt->w1fmt);
	for (w = 0; w < numBoneWeights; w++)
	{
		const float *bone = gstate.boneMatrix + w * 12;

		if (weights[w] == 0.0f)
			continue;
		psum = v4f_add(psum, v4f_scale(v4f_transform_43(pos, bone), weights[w]));
		nsum = v4f_add(nsum, v4f_scale(v4f_transform_33(nrm, bone), weights[w]));
	}
	v4f_store3(sv->pos, psum);
	v4f_store3(sv->nrm, nsum);
}

u32 normalize_vertices(SimpleVertex *sverts, u8 *buf, const u8 *src, int lowerBound, int upperBound, const UVScale *uvScale, const VertexDecoder *dec, u32 vertType)
{
	const DecVtxFormat *fmt = &dec->decFmt;
	const bool skinning     = !dec->skinInDecode && (vertType & GE_VTYPE_WEIGHT_MASK) != GE_VTYPE_WEIGHT_NONE;
	const u32 defaultColor  = gstate_material_ambient_rgba();
	int i;

	/* First, decode the vertices into a GPU compatible format. This step can be eliminated but will need a separate
	 * implementation of the vertex decoder. Morphing is gone after it, but bones may still remain to be taken care of. */
	vertex_decoder_decode(dec, buf, src + lowerBound * dec->size, uvScale, upperBound + 1 - lowerBound);

	for (i = lowerBound; i <= upperBound; i++, buf += fmt->stride)
	{
		SimpleVertex *sv = &sverts[i];

		if (vertType & GE_VTYPE_TC_MASK)
			memcpy(sv->uv, buf + fmt->uvoff, sizeof(sv->uv));
		else
		{
			/* This will get filled in during tessellation */
			sv->uv[0] = 0.0f;
			sv->uv[1] = 0.0f;
		}
		sv->color_32 = (vertType & GE_VTYPE_COL_MASK) ? read_color(buf, fmt) : defaultColor;
		if (vertType & GE_VTYPE_NRM_MASK)
		{
			/* Normals are generated during tessellation anyway, not sure if any need to supply */
			read_normal(sv->nrm, buf, fmt);
		}
		else
		{
			sv->nrm[0] = 0.0f;
			sv->nrm[1] = 0.0f;
			sv->nrm[2] = 1.0f;
		}
		memcpy(sv->pos, buf + fmt->posoff, sizeof(sv->pos));
		if (skinning)
			skin_vertex(sv, buf, fmt, vertTypeGetNumBoneWeights(vertType));
	}

	/* Okay, there we are! Return the new type (but keep the index bits) */
	return GE_VTYPE_TC_FLOAT | GE_VTYPE_COL_8888 | GE_VTYPE_NRM_FLOAT | GE_VTYPE_POS_FLOAT | (vertType & (GE_VTYPE_IDX_MASK | GE_VTYPE_THROUGH));
}
