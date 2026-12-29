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

#include <retro_posix_source.h>

#include "GPU/GPUState.h"
#include "GPU/Software/GEMath.h"
#include "GPU/Software/Lighting.h"

static void get_light_vec(float *dst, const u32 *lparams, int light)
{
	int i;

	for (i = 0; i < 3; i++)
		dst[i] = getFloat24(lparams[3 * light + i]);
}

/* 2c + 1 for each channel. Lighting blending rounds using the half offset method (like alpha blend.) */
static INLINE v4s light_color_factor(u32 color)
{
	return v4s_add(v4s_shl(v4s_from_rgba(color), 1), v4s_splat(1));
}

void lighting_compute(lighting_t *state, bool hasColor0)
{
	const int materialupdate = gstate.materialupdate & (hasColor0 ? 7 : 0);
	bool anyAmbient          = false;
	bool anyDiffuse          = false;
	bool anySpecular         = false;
	bool anyNonDirectional   = false;
	int light, i;

	for (light = 0; light < 4; light++)
	{
		light_t *l = &state->lights[light];
		u32 color;

		l->enabled = gstate_is_light_chan_enabled(light);
		if (!l->enabled)
			continue;

		l->poweredDiffuse     = gstate_is_using_powered_diffuse_light(light);
		l->specular           = gstate_is_using_specular_light(light);

		color                 = gstate_light_ambient_color(light);
		l->ambientColorFactor = light_color_factor(color);
		l->ambient            = color != 0;
		anyAmbient            = anyAmbient || l->ambient;

		color                 = gstate_diffuse_color(light);
		l->diffuseColorFactor = light_color_factor(color);
		l->diffuse            = color != 0;
		anyDiffuse            = anyDiffuse || l->diffuse;

		if (l->specular)
		{
			color                  = gstate_specular_color(light);
			l->specularColorFactor = light_color_factor(color);
			l->specular            = color != 0;
			anySpecular            = anySpecular || l->specular;
		}

		/* Doesn't actually need to be on if nothing will affect it. */
		if (!l->specular && !l->ambient && !l->diffuse)
		{
			l->enabled = false;
			continue;
		}

		get_light_vec(l->pos, gstate.lpos, light);
		l->directional = gstate_is_directional_light(light);
		if (l->directional)
		{
			/* A zero direction stays zero: no diffuse, and the half vector is just the eye's (gpu/probe exp164). */
			GENormalize(l->pos);
		}
		else
		{
			get_light_vec(l->att, gstate.latt, light);
			anyNonDirectional = true;
		}

		l->spot = gstate_is_spot_light(light);
		if (l->spot)
		{
			float dirLen2;

			/* The direction isn't normalized: the dot with L is scaled by its rsqrt (gpu/probe exp100). */
			get_light_vec(l->spotDir, gstate.ldir, light);
			/* A component with exponent 255 (inf or NaN) acts as the largest value of its sign, so after the
			 * scaling below the finite ones vanish next to it (gpu/commands/light: -NAN and -INFINITY light
			 * like (-1, -1, -1), NAN and INFINITY like (1, 1, 1)). */
			if (!GEIsFinite(l->spotDir[0]) || !GEIsFinite(l->spotDir[1]) || !GEIsFinite(l->spotDir[2]))
			{
				for (i = 0; i < 3; i++)
					l->spotDir[i] = GEIsFinite(l->spotDir[i]) ? 0.0f : (GEIsNegative(l->spotDir[i]) ? -1.0f : 1.0f);
			}
			dirLen2         = GEDot(l->spotDir, l->spotDir);
			l->spotDirRsqrt = dirLen2 > 0.0f && GEIsFinite(dirLen2) ? GERsqrt(dirLen2) : 0.0f;
			l->spotCutoff   = getFloat24(gstate.lcutoff[light]);
			if (l->spotCutoff != l->spotCutoff && GEIsNegative(l->spotCutoff))
				l->spotCutoff = 0.0f;

			l->spotExp = PSPLightExponent(getFloat24(gstate.lconv[light]));
			if (l->spotExp <= 0.0f)
				l->spotExp = 0.0f;
		}
	}

	state->colorForAmbient  = (materialupdate & 1) != 0;
	state->colorForDiffuse  = (materialupdate & 2) != 0;
	state->colorForSpecular = (materialupdate & 4) != 0;

	if (!state->colorForAmbient)
	{
		state->ambientColorFactor = light_color_factor(gstate_material_ambient_rgba());
		if (gstate_material_ambient_rgba() == 0 && anyAmbient)
		{
			for (i = 0; i < 4; i++)
				state->lights[i].ambient = false;
		}
	}

	if (anyDiffuse && !state->colorForDiffuse)
	{
		state->diffuseColorFactor = light_color_factor(gstate_material_diffuse());
		if (gstate_material_diffuse() == 0)
		{
			anyDiffuse = false;
			for (i = 0; i < 4; i++)
				state->lights[i].diffuse = false;
		}
	}

	if (anySpecular && !state->colorForSpecular)
	{
		state->specularColorFactor = light_color_factor(gstate_material_specular());
		if (gstate_material_specular() == 0)
		{
			anySpecular = false;
			for (i = 0; i < 4; i++)
				state->lights[i].specular = false;
		}
	}

	if (anyDiffuse || anySpecular)
	{
		state->specularExp = PSPLightExponent(gstate_material_specular_coef());
		if (state->specularExp <= 0.0f)
			state->specularExp = 0.0f;
	}

	state->baseAmbientColorFactor = light_color_factor(gstate_ambient_rgba());
	state->setColor1              = gstate_is_using_secondary_color() && anySpecular;
	state->addColor1              = !gstate_is_using_secondary_color() && anySpecular;
	state->usesWorldPos           = anyNonDirectional;
	state->usesWorldNormal        = gstate_uv_gen_mode() == GE_TEXMAP_ENVIRONMENT_MAP || anyDiffuse || anySpecular;
}

/* v . N for the unnormalized normal N, scaled by its reciprocal length (the spot direction works the same). */
static INLINE float normal_dot(const float *v, const float *n, float nRsqrt)
{
	return ProductToFloat24((double)GEDot(v, n) * nRsqrt);
}

/* The vector from a vertex to a point light as the GE computes it (gpu/probe exp153-158): the light position
 * minus the world translation (with the GE's adder), minus the model position times the world matrix, summed
 * like a matrix row. No world space position is formed; lighting with one in float24 loses the products' low
 * bits to a large translation (Syphon Filter #13568). */
static void light_vector(float *L, const float *lpos, const float *modelpos)
{
	const float *m = gstate.worldMatrix;
	GERowTerm terms[4];
	int i, j;

	for (i = 0; i < 3; i++)
	{
		terms[0] = GEProduct(1.0f, GEAddFloat24(lpos[i], -TruncateToFloat24(m[9 + i])));
		for (j = 0; j < 3; j++)
			terms[1 + j] = GEProduct(TruncateToFloat24(modelpos[j]), -m[3 * j + i]);
		L[i] = GERowSum(terms, 4);
	}
}

/* The half vector */
static float half_vector(float *H, const float *L, const float *viewDir)
{
	int i;

	for (i = 0; i < 3; i++)
		H[i] = GEAddFloat24(L[i], viewDir[i]);
	return GENormalize(H);
}

/* PSPShadeMapCoord in the GE's arithmetic, with L as lighting computes it. */
static float shade_map_coord(int l, const float *modelpos, const float *worldnormal, float normalRsqrt, const float *viewDir)
{
	float pos[3], L[3];

	get_light_vec(pos, gstate.lpos, l);
	if (gstate_light_type(l) != GE_LIGHTTYPE_DIRECTIONAL)
		light_vector(L, pos, modelpos);
	else
		memcpy(L, pos, sizeof(L));
	GENormalize(L);
	if (gstate_is_using_specular_light(l))
		half_vector(L, L, viewDir);
	return GEAddFloat24(normal_dot(L, worldnormal, normalRsqrt), 1.0f) * 0.5f;
}

void lighting_st(VertexData *vertex, const float *modelpos, const float *worldnormal, float normalRsqrt, const float *viewDir)
{
	/* Always calculate texture coords from lighting results if environment mapping is active
	 * This should be done even if lighting is disabled altogether. */
	vertex->tex[0] = shade_map_coord(gstate_uvls0(), modelpos, worldnormal, normalRsqrt, viewDir);
	vertex->tex[1] = shade_map_coord(gstate_uvls1(), modelpos, worldnormal, normalRsqrt, viewDir);
}

/* Attenuation and spot each scale the light's colors as their own 8-bit factor (gpu/probe exp100). */
static INLINE v4s scale_att_spot(v4s color, float att, float spot)
{
	if (att < 1.0f)
		color = GELightColorScale(color, att);
	if (spot < 1.0f)
		color = GELightColorScale(color, spot);
	return color;
}

void lighting_process(VertexData *vertex, const float *modelpos, const float *worldnormal, float normalRsqrt, const lighting_t *state)
{
	const v4s colorFactor = light_color_factor(vertex->color0);
	const v4s mac         = state->colorForAmbient ? colorFactor : state->ambientColorFactor;
	v4s final_color       = v4s_add(v4s_from_rgba(gstate_material_emissive()), GELightColorProduct(mac, state->baseAmbientColorFactor));
	v4s specular_color    = v4s_splat(0);
	int light;

	for (light = 0; light < 4; light++)
	{
		const light_t *l     = &state->lights[light];
		float att            = 1.0f;
		float spot           = 1.0f;
		float diffuse_factor = 0.0f;
		/* The vector from vertex to light source */
		float L[3];

		if (!l->enabled)
			continue;

		if (l->directional)
			memcpy(L, l->pos, sizeof(L));
		else
		{
			float den, d2;
			float distance[3];

			light_vector(L, l->pos, modelpos);
			/* TODO: Should this normalize (0, 0, 0) to (0, 0, 1)?
			 * The quadratic term takes the squared length from the normalization, not d * d (gpu/probe exp63). */
			d2          = GEDot(L, L);
			distance[0] = 1.0f;
			distance[1] = GENormalize(L);
			distance[2] = d2;
			if (distance[1] == 0.0f)
			{
				L[0] = 0.0f;
				L[1] = 0.0f;
				L[2] = 1.0f;
			}

			den = GEDot(l->att, distance);
			att = den > 0.0f ? GERecip(den) : 0.0f;
			if (!(att > 0.0f))
				att = 0.0f;
			else if (att > 1.0f)
				att = 1.0f;
		}

		if (l->spot)
		{
			float rawSpot = ProductToFloat24((double)GEDot(l->spotDir, L) * l->spotDirRsqrt);

			if (rawSpot != rawSpot)
				rawSpot = GEIsNegative(rawSpot) ? 0.0f : 1.0f;

			if (rawSpot >= l->spotCutoff)
			{
				spot = GELightPow(rawSpot, l->spotExp);
				if (spot != spot)
					spot = 0.0f;
			}
			else
				spot = 0.0f;
		}

		if (l->ambient)
			final_color = v4s_add(final_color, scale_att_spot(GELightColorProduct(l->ambientColorFactor, mac), att, spot));

		if (l->diffuse || l->specular)
		{
			diffuse_factor = normal_dot(L, worldnormal, normalRsqrt);
			if (l->poweredDiffuse)
				diffuse_factor = GELightPow(diffuse_factor, state->specularExp);
		}

		if (l->diffuse && diffuse_factor > 0.0f)
		{
			const v4s mdc = state->colorForDiffuse ? colorFactor : state->diffuseColorFactor;
			const v4s c   = GELightColorScale(GELightColorProduct(l->diffuseColorFactor, mdc), diffuse_factor);

			final_color = v4s_add(final_color, scale_att_spot(c, att, spot));
		}

		if (l->specular && diffuse_factor >= 0.0f)
		{
			float specular_factor;
			float H[3];

			if (half_vector(H, L, state->viewDir) == 0.0f)
			{
				H[0] = 0.0f;
				H[1] = 0.0f;
				H[2] = 1.0f;
			}

			specular_factor = GELightPow(normal_dot(H, worldnormal, normalRsqrt), state->specularExp);
			if (specular_factor > 0.0f)
			{
				const v4s msc = state->colorForSpecular ? colorFactor : state->specularColorFactor;
				const v4s c   = GELightColorScale(GELightColorProduct(l->specularColorFactor, msc), specular_factor);

				specular_color = v4s_add(specular_color, scale_att_spot(c, att, spot));
			}
		}
	}

	/* Note: these are all naturally clamped by v4s_to_rgba(). */
	if (state->setColor1)
		vertex->color1 = v4s_to_rgba(specular_color) & 0xFFFFFF;
	else if (state->addColor1)
		final_color = v4s_add(final_color, specular_color);
	vertex->color0 = v4s_to_rgba(final_color);
}
