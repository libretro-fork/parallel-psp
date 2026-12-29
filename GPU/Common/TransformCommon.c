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

#include <math.h>
#include <string.h>

#include "Common/Math/matrix.h"
#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"
#include "GPU/Common/TransformCommon.h"
#include "GPU/Software/GEMath.h"

void vec3_normalize_or_001(float *v)
{
#if PPSSPP_ARCH(SSE2)
	const __m128 vec    = _mm_setr_ps(v[0], v[1], v[2], 0.0f);
	const __m128 result = _mm_mul_ps(_mm_set1_ps(_mm_cvtss_f32(_mm_rsqrt_ss(_mm_set_ss(vec3_dot(v, v))))), vec);
	const __m128 mask   = _mm_cmpunord_ps(result, vec);

	v4f_store3(v, _mm_or_ps(_mm_andnot_ps(mask, result), _mm_and_ps(mask, _mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f))));
#else
	const float len2 = vec3_dot(v, v);
	float scale;
	int i;

	if (len2 == 0.0f)
	{
		v[0] = 0.0f;
		v[1] = 0.0f;
		v[2] = 1.0f;
		return;
	}
	scale = 1.0f / sqrtf(len2);
	for (i = 0; i < 3; i++)
		v[i] *= scale;
#endif
}

float PSPLightPow(float x, float e)
{
	s32 bits;
	float t, y;

	if (!(x > 0.0f))
		return e > 0.0f ? 0.0f : 1.0f;
	memcpy(&bits, &x, sizeof(bits));
	t = (e > 0.0f ? e : 0.0f) * (float)(bits - 0x3F800000) + 1065353216.0f;
	/* Also turns NaN into 0, and stays below infinity's bits. */
	t = t >= 0.0f ? (t < 2139095039.0f ? t : 2139095039.0f) : 0.0f;
	bits = (s32)t;
	memcpy(&y, &bits, sizeof(y));
	return y;
}

void PSPViewDirection(float *dir, const float *viewMatrix)
{
	dir[0] = viewMatrix[2];
	dir[1] = viewMatrix[5];
	dir[2] = viewMatrix[8];
	vec3_normalize_or_001(dir);
}

static void normalize_or_000(float *v)
{
	const float len2  = vec3_dot(v, v);
	const float scale = len2 > 0.0f ? 1.0f / sqrtf(len2) : 0.0f;
	int i;

	for (i = 0; i < 3; i++)
		v[i] = len2 > 0.0f ? v[i] * scale : 0.0f;
}

static void read_vec3(float *dest, const u32 *src)
{
	dest[0] = getFloat24(src[0]);
	dest[1] = getFloat24(src[1]);
	dest[2] = getFloat24(src[2]);
}

float PSPShadeMapCoord(int l, const float *worldpos, const float *worldnormal, const float *viewDir)
{
	float dir[3];
	int i;

	read_vec3(dir, &gstate.lpos[l * 3]);
	if (gstate_light_type(l) != GE_LIGHTTYPE_DIRECTIONAL)
	{
		for (i = 0; i < 3; i++)
			dir[i] -= worldpos[i];
	}
	normalize_or_000(dir);
	if (gstate_is_using_specular_light(l))
	{
		for (i = 0; i < 3; i++)
			dir[i] += viewDir[i];
		normalize_or_000(dir);
	}
	return (vec3_dot(dir, worldnormal) + 1.0f) * 0.5f;
}

static void read_color(float *dest, u32 rgb)
{
	dest[0] = (rgb & 0xFF) * (1.0f / 255.0f);
	dest[1] = ((rgb >> 8) & 0xFF) * (1.0f / 255.0f);
	dest[2] = ((rgb >> 16) & 0xFF) * (1.0f / 255.0f);
}

void lighter_init(lighter_t *lighter, u32 vertType)
{
	int l, t;

	if (!gstate_is_lighting_enabled())
		return;

	read_color(lighter->globalAmbient, gstate.ambientcolor);
	read_color(lighter->materialEmissive, gstate.materialemissive);
	read_color(lighter->materialAmbient, gstate.materialambient);
	read_color(lighter->materialDiffuse, gstate.materialdiffuse);
	read_color(lighter->materialSpecular, gstate.materialspecular);
	lighter->globalAmbient[3]    = (gstate.ambientalpha & 0xFF) * (1.0f / 255.0f);
	lighter->materialEmissive[3] = 0.0f;
	lighter->materialAmbient[3]  = (gstate.materialalpha & 0xFF) * (1.0f / 255.0f);
	lighter->materialDiffuse[3]  = 1.0f;
	lighter->materialSpecular[3] = 1.0f;
	lighter->specCoef            = PSPLightExponent(getFloat24(gstate.materialspecularcoef));
	lighter->materialUpdate      = (vertType & GE_VTYPE_COL_MASK) != 0 ? (gstate.materialupdate & 7) : 0;
	PSPViewDirection(lighter->viewDir, gstate.viewMatrix);

	for (l = 0; l < 4; l++)
	{
		if (!gstate_is_light_chan_enabled(l))
			continue;
		lighter->cutoff[l] = getFloat24(gstate.lcutoff[l]);
		lighter->conv[l]   = PSPLightExponent(getFloat24(gstate.lconv[l]));
		read_vec3(lighter->pos[l], &gstate.lpos[l * 3]);
		read_vec3(lighter->dir[l], &gstate.ldir[l * 3]);
		read_vec3(lighter->att[l], &gstate.latt[l * 3]);
		/* The spot's direction is only used as one of length 1. */
		vec3_normalize_or_001(lighter->dir[l]);
		for (t = 0; t < 3; t++)
			read_color(lighter->color[t][l], gstate.lcolor[l * 3 + t]);
	}
}

static float attenuate(const float *att, float distance)
{
	const float scale = 1.0f / (att[0] + att[1] * distance + att[2] * distance * distance);
	return scale > 1.0f ? 1.0f : (scale < 0.0f ? 0.0f : scale);
}

void lighter_light(const lighter_t *lighter, float *colorOut0, float *colorOut1, const float *colorIn, const float *pos, const float *normal)
{
	const float *ambient  = (lighter->materialUpdate & 1) ? colorIn : lighter->materialAmbient;
	const float *diffuse  = (lighter->materialUpdate & 2) ? colorIn : lighter->materialDiffuse;
	const float *specular = (lighter->materialUpdate & 4) ? colorIn : lighter->materialSpecular;
	int l, i;

	for (i = 0; i < 4; i++)
	{
		colorOut0[i] = lighter->globalAmbient[i] * ambient[i] + lighter->materialEmissive[i];
		colorOut1[i] = 0.0f;
	}

	for (l = 0; l < 4; l++)
	{
		GELightType type;
		float toLight[3];
		float distance, dot, scale;
		bool facing;

		if (!gstate_is_light_chan_enabled(l))
			continue;

		type = gstate_light_type(l);
		for (i = 0; i < 3; i++)
			toLight[i] = type == GE_LIGHTTYPE_DIRECTIONAL ? lighter->pos[l][i] : lighter->pos[l][i] - pos[i];

		distance = sqrtf(vec3_dot(toLight, toLight));
		dot      = 0.0f;
		scale    = 0.0f;
		if (distance > 0.0f)
		{
			for (i = 0; i < 3; i++)
				toLight[i] /= distance;
			dot = vec3_dot(toLight, normal);
		}
		/* Specular only applies when the light is in front of the surface. */
		facing = dot >= 0.0f;
		if (dot < 0.0f)
			dot = 0.0f;
		if (gstate_is_using_powered_diffuse_light(l))
			dot = PSPLightPow(dot, lighter->specCoef);

		switch (type)
		{
		case GE_LIGHTTYPE_DIRECTIONAL:
			scale = 1.0f;
			break;
		case GE_LIGHTTYPE_POINT:
			scale = attenuate(lighter->att[l], distance);
			break;
		case GE_LIGHTTYPE_SPOT:
		case GE_LIGHTTYPE_UNKNOWN:
		{
			float dir[3];
			float angle;

			memcpy(dir, toLight, sizeof(dir));
			vec3_normalize_or_001(dir);
			angle = vec3_dot(dir, lighter->dir[l]);
			if (angle >= lighter->cutoff[l])
				scale = attenuate(lighter->att[l], distance) * PSPLightPow(angle, lighter->conv[l]);
			break;
		}
		default:
			break;
		}

		for (i = 0; i < 3; i++)
			colorOut0[i] += (lighter->color[0][l][i] * ambient[i] + lighter->color[1][l][i] * diffuse[i] * dot) * scale;

		if (facing && gstate_is_using_specular_light(l))
		{
			float half[3];

			for (i = 0; i < 3; i++)
				half[i] = toLight[i] + lighter->viewDir[i];
			vec3_normalize_or_001(half);
			dot = vec3_dot(half, normal);
			if (dot > 0.0f)
			{
				const float power = PSPLightPow(dot, lighter->specCoef) * scale;

				for (i = 0; i < 3; i++)
					colorOut1[i] += lighter->color[2][l][i] * specular[i] * power;
			}
		}
	}
}

void read_fog_coef(float *coef)
{
	int i;

	coef[0] = getFloat24(gstate.fog1);
	coef[1] = getFloat24(gstate.fog2);
	/* The PSP just ignores infnan here (ignoring IEEE), so take it down to a valid float.
	 * Workaround for https://github.com/hrydgard/ppsspp/issues/5384#issuecomment-38365988
	 * Not really sure what a sensible value might be, but let's try 64k. */
	for (i = 0; i < 2; i++)
		if (!GEIsFinite(coef[i]))
			coef[i] = GEIsNegative(coef[i]) ? -65535.0f : 65535.0f;
}

void screen_matrix(float *out)
{
	/* w stays as it is. */
	const v4f scale     = v4f_with_lane3(v4f_from_f24(&gstate.viewportxscale), v4f_splat(1.0f));
	const v4f translate = v4f_set(gstate_viewport_x_center() - gstate_offset_x(), gstate_viewport_y_center() - gstate_offset_y(), gstate_viewport_z_center(), 0.0f);
	float view[16], worldview[16];
	int i;

	matrix_43_to_44(view, gstate.viewMatrix);
	matrix_mul_43_44(worldview, gstate.worldMatrix, view);
	matrix_mul_44(out, worldview, gstate.projMatrix);
	/* Translating works before the division, since w is also affected. */
	for (i = 0; i < 16; i += 4)
	{
		const v4f row = v4f_load(out + i);
		v4f_store(out + i, v4f_add(v4f_mul(row, scale), v4f_mul(translate, v4f_splat_lane(row, 3))));
	}
}
