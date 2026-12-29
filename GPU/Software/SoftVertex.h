/* Copyright (c) 2012- PPSSPP Project.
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

/* Vertices as the software renderer draws them */

#include <boolean.h>

#include "Common/CommonTypes.h"

/* Of a pixel, in screen coordinates */
#define SCREEN_SCALE_FACTOR 16

/* The x of a vertex that is out of range */
#define SCREEN_OUTSIDE 0x7FFFFFFF

typedef struct ScreenCoords
{
	int x;
	int y;
	u16 z;
} ScreenCoords;

typedef struct DrawingCoords
{
	s16 x;
	s16 y;
} DrawingCoords;

typedef struct VertexData
{
	/* s, t and q */
	float tex[3];
	float clipw;
	u32 color0;
	u32 color1;
	ScreenCoords screenpos;
	float fogdepth;
} VertexData;

typedef struct ClipVertexData
{
	/* -w <= x, y, z <= w */
	float clippos[4];
	VertexData v;
} ClipVertexData;

static INLINE bool vertex_outside_range(const ClipVertexData *vertex)
{
	return vertex->v.screenpos.x == SCREEN_OUTSIDE;
}

/* When offset > coord, this is negative and force-scissors. */
static INLINE DrawingCoords screen_to_drawing(int x, int y)
{
	DrawingCoords ret;

	ret.x = (s16)(x / SCREEN_SCALE_FACTOR);
	ret.y = (s16)(y / SCREEN_SCALE_FACTOR);
	return ret;
}
