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

/* A vertex as software transform hands it to the backends, and what is known of a draw's clipping */

#include "Common/CommonTypes.h"

typedef u32 ClipInfoFlags;

#define CLIP_INFO_VALID 1
#define CLIP_INFO_SOFT_CLIP_CULL 2
#define CLIP_INFO_FLAT_Z 4
#define CLIP_INFO_DEPTH_CLAMP 8
#define CLIP_INFO_DEPTH_CLAMP_FRAGMENT 16
#define CLIP_INFO_MIN_MAX_Z_CLIP 32
#define CLIP_INFO_MIN_MAX_Z_DISCARD 64

typedef struct TransformedVertex
{
	GE_UNNAMED union
	{
		GE_UNNAMED struct
		{
			float x, y, z, pos_w; /* in case of morph, preblend during decode */
		};
		float pos[4];
	};
	GE_UNNAMED union
	{
		GE_UNNAMED struct
		{
			float u, v, uv_w; /* scaled by uscale, vscale, if there */
		};
		float uv[3];
	};
	float fog;
	/* These are RGBA values, 4x u8. */
	u32 color0_32;
	u32 color1_32;
} TransformedVertex;
