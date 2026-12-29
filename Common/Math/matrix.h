/* Copyright (c) 2026- PPSSPP Project.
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

/* Matrices as the GE has them: rows of 4x3 or 4x4 floats, which a position is a row vector for. a * b does a first. */

#include "Common/Math/simd.h"

/* The 4x3 ones as 4x4. Reads one float past it. */
static INLINE void matrix_43_to_44(float *out, const float *m)
{
	int i;

	for (i = 0; i < 4; i++)
		v4f_store(out + i * 4, v4f_with_lane3(v4f_load(m + i * 3), v4f_splat(i == 3 ? 1.0f : 0.0f)));
}

/* Transposed, as three rows of four for shaders. Reads one float past it. */
static INLINE void matrix_43_to_34_transposed(float *out, const float *m)
{
	v4f a = v4f_load(m);
	v4f b = v4f_load(m + 3);
	v4f c = v4f_load(m + 6);
	v4f d = v4f_load(m + 9);

	v4f_transpose(&a, &b, &c, &d);
	v4f_store(out, a);
	v4f_store(out + 4, b);
	v4f_store(out + 8, c);
}

/* out isn't b. */
static INLINE void matrix_mul_44(float *out, const float *a, const float *b)
{
	const v4f b0 = v4f_load(b);
	const v4f b1 = v4f_load(b + 4);
	const v4f b2 = v4f_load(b + 8);
	const v4f b3 = v4f_load(b + 12);
	int i;

	for (i = 0; i < 16; i += 4)
	{
		const v4f row = v4f_load(a + i);
		v4f sum       = v4f_add(v4f_mul_lane(b0, row, 0), v4f_mul_lane(b1, row, 1));

		sum = v4f_add(sum, v4f_mul_lane(b2, row, 2));
		v4f_store(out + i, v4f_add(sum, v4f_mul(b3, v4f_splat_lane(row, 3))));
	}
}

/* A 4x3 one by a 4x4 one. Reads one float past the first. */
static INLINE void matrix_mul_43_44(float *out, const float *a, const float *b)
{
	int i;

	for (i = 0; i < 4; i++)
	{
		const v4f row = v4f_load(a + i * 3);
		v4f sum       = v4f_add(v4f_mul_lane(v4f_load(b), row, 0), v4f_mul_lane(v4f_load(b + 4), row, 1));

		sum = v4f_add(sum, v4f_mul_lane(v4f_load(b + 8), row, 2));
		if (i == 3)
			sum = v4f_add(sum, v4f_load(b + 12));
		v4f_store(out + i * 4, sum);
	}
}
