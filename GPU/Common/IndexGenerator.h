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

/* Turns the GE's primitives into plain lists of triangles, lines and points, with 16-bit indices */

#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "GPU/ge_constants.h"

typedef struct index_gen_t
{
	u16 *base;
	/* Where the next one goes */
	u16 *pos;
	/* Flat shading takes a triangle's colour from the PSP's last vertex of it: while this is
	 * on, that one is every triangle's last index. Otherwise the order within a triangle
	 * stays as it always was, which draws of several passes over one mesh depend on. */
	bool flat_shaded;
} index_gen_t;

#ifdef __cplusplus
extern "C" {
#endif

static INLINE void index_gen_setup(index_gen_t *gen, u16 *indices)
{
	gen->base = indices;
	gen->pos  = indices;
}

/* This is really the number of generated indices, or 3x the number of triangles. */
static INLINE int index_gen_count(const index_gen_t *gen)
{
	return (int)(gen->pos - gen->base);
}

/* What it's a list of, once generated */
static INLINE GEPrimitiveType index_gen_prim(GEPrimitiveType prim)
{
	switch (prim)
	{
	case GE_PRIM_LINE_STRIP:
		return GE_PRIM_LINES;
	case GE_PRIM_TRIANGLE_STRIP:
	case GE_PRIM_TRIANGLE_FAN:
		return GE_PRIM_TRIANGLES;
	default:
		return prim;
	}
}

/* Whether both can go in one list */
static INLINE bool index_gen_compatible(GEPrimitiveType prim1, GEPrimitiveType prim2)
{
	return prim1 == GE_PRIM_INVALID || prim2 == GE_PRIM_KEEP_PREVIOUS || index_gen_prim(prim1) == index_gen_prim(prim2);
}

/* Without indices of its own. May write up to 31 past the last one. */
void index_gen_add(index_gen_t *gen, int prim, int count, int offset, bool clockwise);
/* With: index_type is that of the vertex type, GE_VTYPE_IDX_8BIT and so on. */
void index_gen_translate(index_gen_t *gen, int prim, int count, const void *indices, u32 index_type, int offset, bool clockwise);

#ifdef __cplusplus
}
#endif
