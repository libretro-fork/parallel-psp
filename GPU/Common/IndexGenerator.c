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

#include <string.h>

#include "ppsspp_config.h"

#include "Common/Math/SIMDHeaders.h"
#include "GPU/Common/IndexGenerator.h"

/* The draw's own index, or the position without any. With a constant type, this is only the load. */
static FORCE_INLINE u16 fetch_index(const void *indices, u32 index_type, int i)
{
	switch (index_type)
	{
	case GE_VTYPE_IDX_8BIT:
		return ((const u8 *)indices)[i];
	case GE_VTYPE_IDX_16BIT:
		return ((const u16 *)indices)[i];
	case GE_VTYPE_IDX_32BIT:
		/* The PSP ignores the upper 16 bits of these. */
		return (u16)((const u32 *)indices)[i];
	default:
		return (u16)i;
	}
}

/* The triangles written since start, each turned round until the PSP's last vertex of it is
 * its last index: the winding stays. */
static void keep_last_vertex_last(index_gen_t *gen, int prim, u16 *start, const void *indices, u32 index_type, int offset)
{
	const int triangles = (int)(gen->pos - start) / 3;
	int t;

	if (prim != GE_PRIM_TRIANGLES && prim != GE_PRIM_TRIANGLE_STRIP && prim != GE_PRIM_TRIANGLE_FAN)
		return;
	for (t = 0; t < triangles; t++)
	{
		const u16 last = (u16)(offset + fetch_index(indices, index_type, prim == GE_PRIM_TRIANGLES ? t * 3 + 2 : t + 2));
		u16 *tri       = start + t * 3;
		const u16 a    = tri[0];
		const u16 b    = tri[1];
		const u16 c    = tri[2];

		if (c == last)
			continue;
		if (b == last)
		{
			tri[0] = c;
			tri[1] = a;
			tri[2] = b;
		}
		else if (a == last)
		{
			tri[0] = b;
			tri[1] = c;
			tri[2] = a;
		}
	}
}

static FORCE_INLINE u16 *write_prims(u16 *out, int prim, int count, const void *indices, u32 index_type, int offset, bool clockwise)
{
	const int v1 = clockwise ? 1 : 2;
	const int v2 = clockwise ? 2 : 1;
	int wind     = v1;
	int i;

#define INDEX(i) (u16)(offset + fetch_index(indices, index_type, i))
	switch (prim)
	{
	case GE_PRIM_POINTS:
		for (i = 0; i < count; i++)
			*out++ = INDEX(i);
		break;
	case GE_PRIM_LINES:
	case GE_PRIM_RECTANGLES:
		/* These always need 2 vertices, disregard the last one if there's an odd number. */
		count &= ~1;
		for (i = 0; i < count; i++)
			*out++ = INDEX(i);
		break;
	case GE_PRIM_LINE_STRIP:
		for (i = 0; i < count - 1; i++)
		{
			*out++ = INDEX(i);
			*out++ = INDEX(i + 1);
		}
		break;
	case GE_PRIM_TRIANGLES:
		for (i = 0; i < count - 2; i += 3)
		{
			*out++ = INDEX(i);
			*out++ = INDEX(i + v1);
			*out++ = INDEX(i + v2);
		}
		break;
	case GE_PRIM_TRIANGLE_STRIP:
		for (i = 0; i < count - 2; i++)
		{
			*out++ = INDEX(i);
			*out++ = INDEX(i + wind);
			wind  ^= 3; /* Toggle between 1 and 2 */
			*out++ = INDEX(i + wind);
		}
		break;
	case GE_PRIM_TRIANGLE_FAN:
		/* God of War uses this for text. Otherwise rare, not much reason to optimize. */
		for (i = 0; i < count - 2; i++)
		{
			*out++ = INDEX(0);
			*out++ = INDEX(i + v1);
			*out++ = INDEX(i + v2);
		}
		break;
	default:
		break;
	}
#undef INDEX
	return out;
}

#if PPSSPP_ARCH(SSE2) || PPSSPP_ARCH(ARM_NEON)

/* Eight triangles of a strip */
static const u16 strip_clockwise[24] = {
	0, 1, 2, 2, 1, 3, 2, 3, 4, 4, 3, 5, 4, 5, 6, 6, 5, 7, 6, 7, 8, 8, 7, 9
};

static const u16 strip_counter_clockwise[24] = {
	0, 2, 1, 1, 2, 3, 2, 4, 3, 3, 4, 5, 4, 6, 5, 5, 6, 7, 6, 8, 7, 7, 8, 9
};

#if PPSSPP_ARCH(SSE2)
typedef __m128i v8u;
#define v8u_splat(x) _mm_set1_epi16((s16)(x))
#define v8u_load(src) _mm_loadu_si128((const __m128i *)(src))
#define v8u_store(dst, v) _mm_storeu_si128((__m128i *)(dst), v)
#define v8u_add(a, b) _mm_add_epi16(a, b)
#else
typedef uint16x8_t v8u;
#define v8u_splat(x) vdupq_n_u16((u16)(x))
#define v8u_load(src) vld1q_u16(src)
#define v8u_store(dst, v) vst1q_u16(dst, v)
#define v8u_add(a, b) vaddq_u16(a, b)
#endif

/* Eight indices fit in a register, and 24 are the first multiple of 3 that is one of 8: eight triangles at a time.
 * Some extra ones are written to avoid a loop for the rest. That's alright as we're appending
 * to a buffer - they will get overwritten anyway. */
static u16 *write_strip(u16 *out, int count, int offset, bool clockwise)
{
	const u16 *pattern  = clockwise ? strip_clockwise : strip_counter_clockwise;
	const v8u base      = v8u_splat(offset);
	const int triangles = count - 2;
	u16 *dst            = out;
	v8u a, b, c;

	if (triangles <= 0)
		return out;
	/* A single store is always enough for two triangles, which is a very common case. */
	a = v8u_add(base, v8u_load(pattern));
	v8u_store(dst, a);
	if (triangles > 2)
	{
		b = v8u_add(base, v8u_load(pattern + 8));
		v8u_store(dst + 8, b);
		if (triangles > 5)
		{
			const v8u step = v8u_splat(8);
			int chunks;

			c = v8u_add(base, v8u_load(pattern + 16));
			v8u_store(dst + 16, c);
			for (chunks = (triangles + 7) >> 3; chunks > 1; chunks--)
			{
				dst += 24;
				a    = v8u_add(a, step);
				b    = v8u_add(b, step);
				c    = v8u_add(c, step);
				v8u_store(dst, a);
				v8u_store(dst + 8, b);
				v8u_store(dst + 16, c);
			}
		}
	}
	return out + triangles * 3;
}

#else

static u16 *write_strip(u16 *out, int count, int offset, bool clockwise)
{
	return write_prims(out, GE_PRIM_TRIANGLE_STRIP, count, NULL, GE_VTYPE_IDX_NONE, offset, clockwise);
}

#endif

void index_gen_add(index_gen_t *gen, int prim, int count, int offset, bool clockwise)
{
	u16 *start = gen->pos;

	if (prim == GE_PRIM_TRIANGLE_STRIP)
		gen->pos = write_strip(start, count, offset, clockwise);
	else
		gen->pos = write_prims(start, prim, count, NULL, GE_VTYPE_IDX_NONE, offset, clockwise);
	if (gen->flat_shaded)
		keep_last_vertex_last(gen, prim, start, NULL, GE_VTYPE_IDX_NONE, offset);
}

void index_gen_translate(index_gen_t *gen, int prim, int count, const void *indices, u32 index_type, int offset, bool clockwise)
{
	u16 *start = gen->pos;

	switch (index_type)
	{
	case GE_VTYPE_IDX_8BIT:
		gen->pos = write_prims(start, prim, count, indices, GE_VTYPE_IDX_8BIT, offset, clockwise);
		break;
	case GE_VTYPE_IDX_16BIT:
		/* By far the most common one */
		if (prim == GE_PRIM_TRIANGLES && offset == 0 && clockwise)
		{
			memcpy(start, indices, count * sizeof(u16));
			gen->pos = start + count;
		}
		else
			gen->pos = write_prims(start, prim, count, indices, GE_VTYPE_IDX_16BIT, offset, clockwise);
		break;
	case GE_VTYPE_IDX_32BIT:
		gen->pos = write_prims(start, prim, count, indices, GE_VTYPE_IDX_32BIT, offset, clockwise);
		break;
	default:
		break;
	}
	if (gen->flat_shaded)
		keep_last_vertex_last(gen, prim, start, indices, index_type, offset);
}
