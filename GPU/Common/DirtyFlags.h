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

/* Shared between the backends. Not all are necessarily used by each backend, but this lets us share
 * more code than before. TODO: Can probably cut the number of these down without too much slowdown. */
#define DIRTY_PROJMATRIX (1ULL << 0)
#define DIRTY_FRAMEBUFFER_DIM (1ULL << 1)
#define DIRTY_FOGCOLOR (1ULL << 2)
#define DIRTY_FOGCOEF (1ULL << 3)
#define DIRTY_TEXENV (1ULL << 4)
#define DIRTY_ALPHACOLORREF (1ULL << 5)

#define DIRTY_STENCILREPLACEVALUE (1ULL << 6)

#define DIRTY_ALPHACOLORMASK (1ULL << 7)
#define DIRTY_LIGHT0 (1ULL << 8)
#define DIRTY_LIGHT1 (1ULL << 9)
#define DIRTY_LIGHT2 (1ULL << 10)
#define DIRTY_LIGHT3 (1ULL << 11)

#define DIRTY_MATDIFFUSE (1ULL << 12)
#define DIRTY_MATSPECULAR (1ULL << 13)
#define DIRTY_MATEMISSIVE (1ULL << 14)
#define DIRTY_AMBIENT (1ULL << 15)
#define DIRTY_MATAMBIENTALPHA (1ULL << 16)

#define DIRTY_SHADERBLEND (1ULL << 17)  /* Used only for in-shader blending. */

#define DIRTY_UVSCALEOFFSET (1ULL << 18)
/* Free uniform bit 19! */

#define DIRTY_VIEWPORT_UNIFORMS (1ULL << 20)
/* Free uniform bit 20! */

#define DIRTY_WORLDMATRIX (1ULL << 21)
#define DIRTY_VIEWMATRIX (1ULL << 22)
#define DIRTY_TEXMATRIX (1ULL << 23)

/* Free uniform bits 24-31! */

/* Free uniform bit 32!, */
#define DIRTY_TEXCLAMP (1ULL << 33)
/* Free uniform  bit 34! */

#define DIRTY_DEPAL (1ULL << 35)
#define DIRTY_COLORWRITEMASK (1ULL << 36)

#define DIRTY_MIPBIAS (1ULL << 37)
#define DIRTY_LIGHT_CONTROL (1ULL << 38)
#define DIRTY_TEX_ALPHA_MUL (1ULL << 39)

#define DIRTY_RASTER_OFFSET (1ULL << 40)  /* Also includes minZmaxZ. */

/* Bits 41-42 are free for new uniforms (although the mask below needs updating). Then we're really out and need to start merging.
 * Don't forget to update DIRTY_ALL_UNIFORMS when you start using them. */

#define DIRTY_ALL_UNIFORMS 0x1FFFFFFFFFFULL

/* Other dirty elements that aren't uniforms */
#define DIRTY_VIEW_PROJ_MATRIX (1ULL << 42)
#define DIRTY_WORLD_VIEW_PROJ_MATRIX (1ULL << 43)
#define DIRTY_CULL_MATRIX (1ULL << 44)  /* This could also compute parameters to decide if we need hardware clipping, etc. */
#define DIRTY_FRAMEBUF (1ULL << 45)
#define DIRTY_TEXTURE_IMAGE (1ULL << 46)  /* Means that the definition of the texture image has changed (address, stride etc), and we need to look up again. */
#define DIRTY_TEXTURE_PARAMS (1ULL << 47)

/* Render State */
#define DIRTY_DEPTHSTENCIL_STATE (1ULL << 48)
#define DIRTY_RASTER_STATE (1ULL << 49)
#define DIRTY_VIEWPORTSCISSOR_STATE (1ULL << 50)
#define DIRTY_VERTEXSHADER_STATE (1ULL << 51)
#define DIRTY_FRAGMENTSHADER_STATE (1ULL << 52)
#define DIRTY_BLEND_STATE (1ULL << 53)

/* Note that the top 8 bits (54-63) cannot be dirtied through the commonCommandTable due to packing of other flags. */

/* Everything that's not uniforms. Use this after using thin3d.
 * TODO: Should we also add DIRTY_FRAMEBUF here? It kinda generally takes care of itself. */
#define DIRTY_ALL_RENDER_STATE (DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS)

#define DIRTY_ALL 0xFFFFFFFFFFFFFFFFULL
