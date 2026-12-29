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

#pragma once

#include <boolean.h>

#include "Common/Math/simd.h"
#include "GPU/Software/SoftVertex.h"

typedef struct light_t
{
	/* Normalized if directional */
	float pos[3];
	float att[3];
	float spotDir[3];
	float spotDirRsqrt;
	float spotCutoff;
	float spotExp;

	v4s ambientColorFactor;
	v4s diffuseColorFactor;
	v4s specularColorFactor;

	bool enabled;
	bool spot;
	bool directional;
	bool poweredDiffuse;
	bool ambient;
	bool diffuse;
	bool specular;
} light_t;

typedef struct lighting_t
{
	light_t lights[4];

	/* The material's */
	v4s ambientColorFactor;
	v4s diffuseColorFactor;
	v4s specularColorFactor;

	v4s baseAmbientColorFactor;
	float specularExp;
	float viewDir[3];

	bool colorForAmbient;
	bool colorForDiffuse;
	bool colorForSpecular;
	bool setColor1;
	bool addColor1;
	bool usesWorldPos;
	bool usesWorldNormal;
} lighting_t;

void lighting_compute(lighting_t *state, bool hasColor0);

/* worldnormal isn't normalized; normalRsqrt is its reciprocal length. */
void lighting_st(VertexData *vertex, const float *modelpos, const float *worldnormal, float normalRsqrt, const float *viewDir);
void lighting_process(VertexData *vertex, const float *modelpos, const float *worldnormal, float normalRsqrt, const lighting_t *state);
