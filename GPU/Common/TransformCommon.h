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

/* Lighting on the CPU, for what the hardware backends transform in software */

#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"

/* PSP compatible format so we can use the end of the pipeline in beziers etc
 * 8 + 4 + 12 + 12 = 36 bytes */
typedef struct SimpleVertex
{
	float uv[2];
	GE_UNNAMED union
	{
		u8 color[4];
		u32 color_32;
	};
	float nrm[3];
	float pos[3];
} SimpleVertex;

/* What's the same for all the vertices of a draw */
typedef struct lighter_t
{
	float globalAmbient[4];
	float materialEmissive[4];
	float materialAmbient[4];
	float materialDiffuse[4];
	float materialSpecular[4];
	float specCoef;
	float viewDir[3];
	int materialUpdate;

	float pos[4][3];
	float dir[4][3];
	float att[4][3];
	float cutoff[4];
	float conv[4];
	/* Ambient, diffuse, specular */
	float color[3][4][3];
} lighter_t;

#ifdef __cplusplus
extern "C" {
#endif

static INLINE float vec3_dot(const float *a, const float *b)
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* About one long (x86 estimates it), and a zero one becomes 0, 0, 1. */
void vec3_normalize_or_001(float *v);

/* The GE's pow() for specular, powered diffuse and the spot exponent: 1 for e <= 0, else 0 for
 * x <= 0. Otherwise exp2(e * log2(x)) with log2 and exp2 each a straight line between powers of two
 * (Mitchell's approximation), which is what reading a float's bits as an integer gives: exponent
 * plus mantissa, scaled by 2^23. Matches hardware within one step of 255 (gpu/lighting/specular). */
float PSPLightPow(float x, float e);

/* The viewer is at infinity along view space +z, so in world space it's the view matrix's third column. */
void PSPViewDirection(float *dir, const float *viewMatrix);

/* Shade mapping (environment map UV gen) coordinate from light l: (N.L + 1) / 2, with L the light's
 * direction as lighting sees it (a zero vector stays zero), or the half vector if the light does
 * specular. Lighting and light enables don't matter (gpu/lighting/shademap). */
float PSPShadeMapCoord(int l, const float *worldpos, const float *worldnormal, const float *viewDir);

/* The colors aren't clamped, that is left to the caller. */
void lighter_init(lighter_t *lighter, u32 vertType);
void lighter_light(const lighter_t *lighter, float *colorOut0, float *colorOut1, const float *colorIn, const float *pos, const float *normal);

/* Fog's end and slope, finite */
void read_fog_coef(float *coef);

/* A position to the PSP's screen, the drawing offset taken off, as 16 floats */
void screen_matrix(float *out);

#ifdef __cplusplus
}
#endif
