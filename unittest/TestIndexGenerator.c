/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later
 * The index generator (GPU/Common/IndexGenerator.h): every triangle it writes for a list, a
 * strip or a fan has the PSP's vertices and winds the way asked. For a flat shaded draw the
 * PSP's last vertex is its last index, the one the colour is taken from; for any other the
 * order within a triangle is the one it always was, which passes drawn over one mesh with an
 * equal depth test depend on (Monster Hunter Portable 3rd's ground). */

#include "Common/CommonTypes.h"
#include "GPU/Common/IndexGenerator.h"
#include "GPU/ge_constants.h"
#include "unittest/UnitTest.h"

#define MOST_INDICES 64

/* The PSP's triangle `tri` of a primitive, in the order the PSP winds it. */
static void PspTriangle(int prim, int tri, int out[3])
{
	switch (prim)
	{
	case GE_PRIM_TRIANGLES:
		out[0] = tri * 3;
		out[1] = tri * 3 + 1;
		out[2] = tri * 3 + 2;
		break;
	case GE_PRIM_TRIANGLE_STRIP:
		/* Every other triangle of a strip winds the other way. */
		out[0] = tri + (tri & 1);
		out[1] = tri + 1 - (tri & 1);
		out[2] = tri + 2;
		break;
	default:
		out[0] = 0;
		out[1] = tri + 1;
		out[2] = tri + 2;
		break;
	}
}

static int TriangleCount(int prim, int count)
{
	return prim == GE_PRIM_TRIANGLES ? count / 3 : (count >= 3 ? count - 2 : 0);
}

/* Whether got is an even permutation of want (-1 when it is not one of it at all). */
static int EvenPermutation(const int got[3], const int want[3])
{
	int r;

	for (r = 0; r < 3; r++)
	{
		if (got[0] == want[r] && got[1] == want[(r + 1) % 3] && got[2] == want[(r + 2) % 3])
			return 1;
		if (got[0] == want[r] && got[1] == want[(r + 2) % 3] && got[2] == want[(r + 1) % 3])
			return 0;
	}
	return -1;
}

/* kind: 0 not indexed, 1/2/4 the bytes of an index. */
static bool Check(int prim, int count, bool clockwise, int kind, int offset, bool flat)
{
	/* The indices of an indexed draw: each vertex's number by 3 and 7 more, to tell them apart. */
	static u8 inds8[MOST_INDICES];
	static u16 inds16[MOST_INDICES];
	static u32 inds32[MOST_INDICES];
	static u16 out[MOST_INDICES * 3 + 64];
	index_gen_t gen;
	int i, tris, t;

	for (i = 0; i < count; i++)
	{
		inds8[i] = (u8)(i * 3 + 7);
		inds16[i] = (u16)(i * 3 + 7);
		inds32[i] = (u32)(i * 3 + 7);
	}
	/* (the strip writes whole vectors, past its count) */
	memset(out, 0xFF, sizeof(out));
	memset(&gen, 0, sizeof(gen));
	index_gen_setup(&gen, out);
	gen.flat_shaded = flat;
	switch (kind)
	{
	case 0:
		index_gen_add(&gen, prim, count, offset, clockwise);
		break;
	case 1:
		index_gen_translate(&gen, prim, count, inds8, GE_VTYPE_IDX_8BIT, offset, clockwise);
		break;
	case 2:
		index_gen_translate(&gen, prim, count, inds16, GE_VTYPE_IDX_16BIT, offset, clockwise);
		break;
	default:
		index_gen_translate(&gen, prim, count, inds32, GE_VTYPE_IDX_32BIT, offset, clockwise);
		break;
	}
	tris = TriangleCount(prim, count);
	if (index_gen_count(&gen) != tris * 3)
	{
		printf("prim %d count %d kind %d: %d indices, not %d\n", prim, count, kind, index_gen_count(&gen), tris * 3);
		return false;
	}
	for (t = 0; t < tris; t++)
	{
		int want[3], got[3];
		int k, even;

		PspTriangle(prim, t, want);
		for (k = 0; k < 3; k++)
		{
			want[k] = (kind ? want[k] * 3 + 7 : want[k]) + offset;
			got[k] = out[(size_t)t * 3 + k];
		}
		even = EvenPermutation(got, want);
		if (even < 0 || (even == 1) != clockwise || (flat && got[2] != want[2]))
		{
			printf("prim %d count %d kind %d clockwise %d flat %d triangle %d: %d %d %d, the PSP's %d %d %d\n",
				prim, count, kind, (int)clockwise, (int)flat, t, got[0], got[1], got[2], want[0], want[1], want[2]);
			return false;
		}
	}
	return true;
}

bool TestIndexGenerator(void)
{
	static const int prims[3] = { GE_PRIM_TRIANGLES, GE_PRIM_TRIANGLE_STRIP, GE_PRIM_TRIANGLE_FAN };
	static const int kinds[4] = { 0, 1, 2, 4 };
	int p;

	for (p = 0; p < 3; p++)
	{
		const int prim = prims[p];
		int k;

		for (k = 0; k < 4; k++)
		{
			const int kind = kinds[k];
			int count;

			/* (past the 8, 16 and 24 triangles the strip's vectors hold; an index byte holds 255) */
			for (count = 3; count <= 60; count++)
			{
				int clockwise;

				/* (a list is cut to whole triangles before it gets here) */
				if (prim == GE_PRIM_TRIANGLES && count % 3)
					continue;
				for (clockwise = 0; clockwise < 2; clockwise++)
				{
					int flat;

					for (flat = 0; flat < 2; flat++)
					{
						EXPECT_TRUE(Check(prim, count, clockwise != 0, kind, 0, flat != 0));
						EXPECT_TRUE(Check(prim, count, clockwise != 0, kind, 100, flat != 0));
					}
				}
			}
		}
	}
	/* Not flat shaded, the order is pinned: an indexed strip's second triangle, and a list
	 * wound the other way. */
	{
		const u16 strip[4] = { 7, 10, 13, 16 };
		u16 out[64];
		index_gen_t gen;
		memset(&gen, 0, sizeof(gen));
		index_gen_setup(&gen, out);
		index_gen_translate(&gen, GE_PRIM_TRIANGLE_STRIP, 4, strip, GE_VTYPE_IDX_16BIT, 0, true);
		EXPECT_TRUE(out[3] == 10 && out[4] == 16 && out[5] == 13);
		index_gen_setup(&gen, out);
		index_gen_add(&gen, GE_PRIM_TRIANGLES, 3, 0, false);
		EXPECT_TRUE(out[0] == 0 && out[1] == 2 && out[2] == 1);
		index_gen_setup(&gen, out);
		gen.flat_shaded = true;
		index_gen_translate(&gen, GE_PRIM_TRIANGLE_STRIP, 4, strip, GE_VTYPE_IDX_16BIT, 0, true);
		EXPECT_TRUE(out[3] == 13 && out[4] == 10 && out[5] == 16);
	}
	return true;
}
