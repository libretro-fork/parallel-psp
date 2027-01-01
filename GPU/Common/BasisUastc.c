/* Copyright (c) 2026- PPSSPP Project, after basisu_transcoder.cpp,
 * Copyright (C) 2017-2021 Binomial LLC. All Rights Reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *    http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License. */

#include "ppsspp_config.h"

#include <string.h>
#include <retro_endianness.h>
#include <retro_miscellaneous.h>

#include "GPU/Common/BasisUastc.h"

/* Two bits of a pattern are the subset of a pixel. */
typedef struct
{
	u32 astc_pattern;
	u32 bc7_pattern;
	u16 anchors;      /* Pixels with a weight that is a bit short */
	u16 astc;
	u8 bc7;
	u8 bc7_anchors[3];
	u8 astc_subset[3]; /* Of each BC7 subset */
} partition_t;

#include "GPU/Common/BasisUastcTables.h"

static const partition_t one_subset = { 0, 0, 1, 0, 0, { 0, 0, 0 }, { 0, 0, 0 } };
/* BC7 mode 3 has two subsets in any case. Both are the same then. */
static const partition_t one_subset_twice = { 0, 0x50505050, 1, 0, 0, { 0, 15, 0 }, { 0, 0, 0 } };

enum
{
	PLAIN = 0,
	TRITS = 3,
	QUINTS = 5
};

enum
{
	MODE_SOLID = 8,
	MODE_COUNT = 19
};

typedef struct
{
	u8 head_bits;     /* The mode itself, and hints for other formats */
	u8 comps;
	u8 subsets;
	u8 planes;
	u8 weight_bits;
	u8 end_bits;
	u8 end_kind;
	u8 bc7_mode;
	u16 astc_mode;
	const u8 *unquant;
} uastc_mode_t;

static const uastc_mode_t uastc_modes[MODE_COUNT] =
{
	{ 4 + 15, 3, 1, 1, 4, 6, TRITS,  6, 0x242, unquant_192 },
	{ 6 + 15, 3, 1, 1, 2, 8, PLAIN,  3, 0x042, unquant_256 },
	{ 5 + 15, 3, 2, 1, 3, 4, PLAIN,  1, 0x053, unquant_16 },
	{ 5 + 15, 3, 3, 1, 2, 2, TRITS,  2, 0x042, unquant_12 },
	{ 5 + 15, 3, 2, 1, 2, 3, QUINTS, 3, 0x042, unquant_40 },
	{ 5 + 15, 3, 1, 1, 3, 8, PLAIN,  6, 0x053, unquant_256 },
	{ 5 + 15, 3, 1, 2, 2, 5, QUINTS, 5, 0x442, unquant_160 },
	{ 5 + 15, 3, 2, 1, 2, 3, QUINTS, 2, 0x042, unquant_40 },
	{ 5,      4, 1, 1, 0, 8, PLAIN,  5, 0,     NULL },
	{ 5 + 23, 4, 2, 1, 2, 4, PLAIN,  7, 0x042, unquant_16 },
	{ 3 + 17, 4, 1, 1, 4, 4, TRITS,  6, 0x242, unquant_48 },
	{ 2 + 17, 4, 1, 2, 2, 4, TRITS,  5, 0x442, unquant_48 },
	{ 3 + 17, 4, 1, 1, 3, 6, TRITS,  6, 0x053, unquant_192 },
	{ 5 + 23, 4, 1, 2, 1, 8, PLAIN,  5, 0x441, unquant_256 },
	{ 5 + 23, 4, 1, 1, 2, 8, PLAIN,  6, 0x042, unquant_256 },
	{ 7 + 23, 2, 1, 1, 4, 8, PLAIN,  6, 0x242, unquant_256 },
	{ 6 + 23, 2, 2, 1, 2, 8, PLAIN,  7, 0x042, unquant_256 },
	{ 6 + 23, 2, 1, 2, 2, 8, PLAIN,  5, 0x442, unquant_256 },
	{ 4 + 15, 3, 1, 1, 5, 5, PLAIN,  6, 0x253, unquant_32 }
};

/* By the low 7 bits of a block. 19 isn't used. */
static const u8 mode_codes[128] =
{
	11, 0, 10, 3, 11, 15, 12, 7, 11, 18, 10, 5, 11, 14, 12, 9, 11, 0, 10, 4, 11, 16, 12, 8, 11, 18, 10, 6, 11, 2, 12, 13,
	11, 0, 10, 3, 11, 17, 12, 7, 11, 18, 10, 5, 11, 14, 12, 9, 11, 0, 10, 4, 11, 1, 12, 8, 11, 18, 10, 6, 11, 2, 12, 13,
	11, 0, 10, 3, 11, 19, 12, 7, 11, 18, 10, 5, 11, 14, 12, 9, 11, 0, 10, 4, 11, 16, 12, 8, 11, 18, 10, 6, 11, 2, 12, 13,
	11, 0, 10, 3, 11, 17, 12, 7, 11, 18, 10, 5, 11, 14, 12, 9, 11, 0, 10, 4, 11, 1, 12, 8, 11, 18, 10, 6, 11, 2, 12, 13
};

typedef struct
{
	const uastc_mode_t *mode;
	const partition_t *partition;
	unsigned plane2;  /* The component of the second plane */
	u8 solid[4];
	u8 ends[18];      /* As they are stored. Low and high, by component, by subset. */
	u8 weights[32];   /* Those of two planes alternate. */
} uastc_block_t;

/* n up to 32 */
static INLINE u32 get_bits(const u64 *q, unsigned *pos, unsigned n)
{
	const unsigned at = *pos;
	u64 v = at < 64 ? q[0] >> at : q[1] >> (at - 64);

	if (at < 64 && at + n > 64)
		v |= q[1] << (64 - at);
	*pos = at + n;
	return (u32)(v & (((u64)1 << n) - 1));
}

static INLINE void put_bits(u64 *q, unsigned *pos, u64 v, unsigned n)
{
	const unsigned at = *pos;

	if (at < 64)
	{
		q[0] |= v << at;
		if (at + n > 64)
			q[1] |= v >> (64 - at);
	}
	else
		q[1] |= v << (at - 64);
	*pos = at + n;
}

static void store_block(u8 *out, const u64 *q)
{
	retro_set_unaligned_64le(out, q[0]);
	retro_set_unaligned_64le(out + 8, q[1]);
}

static INLINE unsigned subset_of(u32 pattern, unsigned pixel)
{
	return (pattern >> (pixel * 2)) & 3;
}

static void unpack_ends(uastc_block_t *b, const u64 *q, unsigned *pos)
{
	static const u8 trit_bits[5] = { 8, 2, 4, 5, 7 };
	static const u8 quint_bits[3] = { 7, 3, 5 };
	const uastc_mode_t *m = b->mode;
	const unsigned count = m->comps * 2 * m->subsets;
	const unsigned group = m->end_kind == TRITS ? 5 : 3;
	unsigned i, k;

	if (m->end_kind != PLAIN)
	{
		u32 packed[6];

		for (i = 0; i < count; i += group)
		{
			const unsigned left = count - i < group ? count - i : 0;

			packed[i / group] = get_bits(q, pos, m->end_kind == TRITS ? trit_bits[left] : quint_bits[left]);
		}
		for (i = 0; i < count; i += group)
		{
			u32 v = packed[i / group];

			for (k = i; k < i + group && k < count; k++, v /= m->end_kind)
				b->ends[k] = (u8)(get_bits(q, pos, m->end_bits) | (v % m->end_kind) << m->end_bits);
		}
	}
	else
	{
		for (i = 0; i < count; i++)
			b->ends[i] = (u8)get_bits(q, pos, m->end_bits);
	}
}

static bool unpack(uastc_block_t *b, const u8 *in)
{
	const unsigned mode = mode_codes[in[0] & 127];
	const uastc_mode_t *m;
	unsigned pos, i, n;
	u64 q[2];

	if (mode >= MODE_COUNT)
		return false;
	m = &uastc_modes[mode];
	q[0] = retro_get_unaligned_64le(in);
	q[1] = retro_get_unaligned_64le(in + 8);
	pos = m->head_bits;
	b->mode = m;
	b->partition = &one_subset;
	b->plane2 = 4;
	if (mode == MODE_SOLID)
	{
		retro_set_unaligned_32le(b->solid, get_bits(q, &pos, 32));
		return true;
	}

	if (m->subsets == 3)
	{
		n = get_bits(q, &pos, 4);
		if (n >= ARRAY_SIZE(partitions_3))
			return false;
		b->partition = &partitions_3[n];
	}
	else if (m->subsets == 2)
	{
		n = get_bits(q, &pos, 5);
		/* BC7 mode 2 has three, two of which are the same then. */
		if (n >= (m->bc7_mode == 2 ? ARRAY_SIZE(partitions_2_of_3) : ARRAY_SIZE(partitions_2)))
			return false;
		b->partition = m->bc7_mode == 2 ? &partitions_2_of_3[n] : &partitions_2[n];
	}
	else if (m->bc7_mode == 3)
		b->partition = &one_subset_twice;
	if (m->planes == 2)
		b->plane2 = m->comps == 2 ? 3 : get_bits(q, &pos, 2);

	unpack_ends(b, q, &pos);

	n = m->weight_bits;
	if (n == 5)
	{
		for (i = 0; i < 16; i++)
			b->weights[i] = (u8)get_bits(q, &pos, i ? 5 : 4);
	}
	else
	{
		/* 64 bits at most */
		const unsigned mask = (1 << n) - 1;
		u64 v = pos < 64 ? q[0] >> pos | q[1] << (64 - pos) : q[1] >> (pos - 64);

		if (m->planes == 2)
		{
			b->weights[0] = (u8)(v & (mask >> 1));
			v >>= n - 1;
			b->weights[1] = (u8)(v & (mask >> 1));
			v >>= n - 1;
			for (i = 2; i < 32; i++, v >>= n)
				b->weights[i] = (u8)(v & mask);
		}
		else
		{
			const unsigned anchors = b->partition->anchors;

			for (i = 0; i < 16; i++)
			{
				const unsigned anchor = (anchors >> i) & 1;

				b->weights[i] = (u8)(v & (mask >> anchor));
				v >>= n - anchor;
			}
		}
	}
	return true;
}

/* RGBA of a low (0) or high (1) end */
static void get_end(const uastc_block_t *b, unsigned subset, unsigned high, u8 *rgba)
{
	const u8 *unquant = b->mode->unquant;
	const u8 *e = b->ends + subset * b->mode->comps * 2 + high;

	rgba[0] = unquant[e[0]];
	if (b->mode->comps == 2)
	{
		rgba[1] = rgba[0];
		rgba[2] = rgba[0];
		rgba[3] = unquant[e[2]];
		return;
	}
	rgba[1] = unquant[e[2]];
	rgba[2] = unquant[e[4]];
	rgba[3] = b->mode->comps == 4 ? unquant[e[6]] : 255;
}

/* Two components a lane, as 16-bit ones */
static INLINE u64 two_lanes(unsigned a, unsigned b)
{
	return (u64)(a * 257) | (u64)(b * 257) << 32;
}

static INLINE u32 blend(const u64 *low, const u64 *high, unsigned w)
{
	static const u64 half = (u64)32 << 32 | 32;
	static const u64 mask = (u64)255 << 32 | 255;
	const u64 rb = ((low[0] * (64 - w) + high[0] * w + half) >> 14) & mask;
	const u64 ga = ((low[1] * (64 - w) + high[1] * w + half) >> 14) & mask;

	return (u32)(rb | rb >> 16) | (u32)(ga | ga >> 16) << 8;
}

bool uastc_to_rgba(const u8 *in, u32 *pixels)
{
	/* By the bits of a weight */
	static const u8 weights_1[2] = { 0, 64 };
	static const u8 weights_2[4] = { 0, 21, 43, 64 };
	static const u8 weights_3[8] = { 0, 9, 18, 27, 37, 46, 55, 64 };
	static const u8 weights_4[16] = { 0, 4, 8, 12, 17, 21, 25, 29, 35, 39, 43, 47, 52, 56, 60, 64 };
	static const u8 weights_5[32] =
	{
		0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30, 34, 36, 38, 40, 42, 44, 46, 48, 50, 52, 54, 56, 58, 60, 62, 64
	};
	static const u8 *const weights[6] = { NULL, weights_1, weights_2, weights_3, weights_4, weights_5 };
	uastc_block_t b;
	const u8 *w;
	u64 low[3][2], high[3][2];
	unsigned i;

	if (!unpack(&b, in))
		return false;
	if (!b.mode->unquant)
	{
		for (i = 0; i < 16; i++)
			pixels[i] = retro_get_unaligned_32le(b.solid);
		return true;
	}
	for (i = 0; i < b.mode->subsets; i++)
	{
		u8 c[4];

		get_end(&b, i, 0, c);
		low[i][0] = two_lanes(c[0], c[2]);
		low[i][1] = two_lanes(c[1], c[3]);
		get_end(&b, i, 1, c);
		high[i][0] = two_lanes(c[0], c[2]);
		high[i][1] = two_lanes(c[1], c[3]);
	}
	w = weights[b.mode->weight_bits];
	if (b.mode->planes == 2)
	{
		const u32 mask = (u32)255 << (b.plane2 * 8);

		for (i = 0; i < 16; i++)
			pixels[i] = (blend(low[0], high[0], w[b.weights[i * 2]]) & ~mask) | (blend(low[0], high[0], w[b.weights[i * 2 + 1]]) & mask);
	}
	else
	{
		for (i = 0; i < 16; i++)
		{
			const unsigned s = subset_of(b.partition->astc_pattern, i);

			pixels[i] = blend(low[s], high[s], w[b.weights[i]]);
		}
	}
	return true;
}

static u64 reverse_bits(u64 v)
{
	static const u64 bits1 = (u64)0x55555555 << 32 | 0x55555555;
	static const u64 bits2 = (u64)0x33333333 << 32 | 0x33333333;
	static const u64 bits4 = (u64)0x0F0F0F0F << 32 | 0x0F0F0F0F;

	v = ((v >> 1) & bits1) | (v & bits1) << 1;
	v = ((v >> 2) & bits2) | (v & bits2) << 2;
	v = ((v >> 4) & bits4) | (v & bits4) << 4;
	return SWAP64(v);
}

/* If high is darker than low, ASTC would take blue for a contraction. They have to change places. */
static void avoid_blue_contraction(uastc_block_t *b)
{
	const uastc_mode_t *m = b->mode;
	const unsigned most = (1 << m->weight_bits) - 1;
	unsigned s, c, i;

	for (s = 0; s < m->subsets; s++)
	{
		u8 *e = b->ends + s * m->comps * 2;

		if (m->unquant[e[1]] + m->unquant[e[3]] + m->unquant[e[5]] >= m->unquant[e[0]] + m->unquant[e[2]] + m->unquant[e[4]])
			continue;
		for (c = 0; c < m->comps; c++)
		{
			const u8 low = e[c * 2];

			e[c * 2] = e[c * 2 + 1];
			e[c * 2 + 1] = low;
		}
		for (i = 0; i < 16u * m->planes; i++)
		{
			if (subset_of(b->partition->astc_pattern, i / m->planes) == s)
				b->weights[i] = (u8)(most - b->weights[i]);
		}
	}
}

/* ASTC's integer sequences: the digits of 5 trits or 3 quints, packed, go between the bits. */
static void put_ends(const uastc_block_t *b, u64 *q, unsigned *pos)
{
	const uastc_mode_t *m = b->mode;
	const unsigned count = m->comps * 2 * m->subsets;
	const unsigned n = m->end_bits;
	const unsigned mask = (1 << n) - 1;
	const unsigned group = m->end_kind == TRITS ? 5 : 3;
	unsigned i, k;

	if (m->end_kind == PLAIN)
	{
		for (i = 0; i < count; i++)
			put_bits(q, pos, b->ends[i], n);
		return;
	}
	for (i = 0; i < count; i += group)
	{
		unsigned digits = 0, t;
		u64 v[5] = { 0, 0, 0, 0, 0 };

		for (k = group; k-- > 0;)
		{
			const unsigned e = i + k < count ? b->ends[i + k] : 0;

			digits = digits * m->end_kind + (e >> n);
			v[k] = e & mask;
		}
		if (m->end_kind == TRITS)
		{
			t = trits_encode[digits];
			put_bits(q, pos, v[0] | (t & 3) << n | v[1] << (n + 2) | (t >> 2 & 3) << (2 * n + 2) | v[2] << (2 * n + 4) |
				(t >> 4 & 1) << (3 * n + 4) | v[3] << (3 * n + 5) | (u64)(t >> 5 & 3) << (4 * n + 5) | v[4] << (4 * n + 7) |
				(u64)(t >> 7) << (5 * n + 7), 5 * n + 8);
		}
		else
		{
			t = quints_encode[digits];
			put_bits(q, pos, v[0] | (t & 7) << n | v[1] << (n + 3) | (t >> 3 & 3) << (2 * n + 3) | v[2] << (2 * n + 5) |
				(t >> 5) << (3 * n + 5), 3 * n + 7);
		}
	}
}

bool uastc_to_astc(const u8 *in, u8 *out)
{
	uastc_block_t b;
	const uastc_mode_t *m;
	u64 q[2] = { 0, 0 };
	u64 w[2] = { 0, 0 };
	unsigned pos = 11;
	unsigned at = 0;
	unsigned count, i;

	if (!unpack(&b, in))
		return false;
	m = b.mode;
	if (!m->unquant)
	{
		q[0] = ~(u64)0x0203;
		for (i = 4; i-- > 0;)
			q[1] = q[1] << 16 | b.solid[i] * 257;
		store_block(out, q);
		return true;
	}
	if (m->comps >= 3)
		avoid_blue_contraction(&b);

	q[0] = m->astc_mode;
	put_bits(q, &pos, m->subsets - 1, 2);
	if (m->subsets > 1)
	{
		put_bits(q, &pos, b.partition->astc, 10);
		/* All subsets are of the same kind. */
		put_bits(q, &pos, 0, 2);
	}
	put_bits(q, &pos, (m->comps - 1) * 4, 4);

	/* The weights go backwards from the end. */
	count = 16 * m->planes;
	if (m->planes == 2)
	{
		unsigned plane_pos = 128 - count * m->weight_bits - 2;

		put_bits(q, &plane_pos, b.plane2, 2);
	}
	put_ends(&b, q, &pos);
	if (m->weight_bits == 5)
	{
		for (i = 0; i < count; i++)
			put_bits(w, &at, b.weights[i], 5);
	}
	else
	{
		for (i = count; i-- > 0;)
			w[0] = w[0] << m->weight_bits | b.weights[i];
	}
	q[0] |= reverse_bits(w[1]);
	q[1] |= reverse_bits(w[0]);
	store_block(out, q);
	return true;
}

static INLINE unsigned expand(unsigned v, unsigned bits)
{
	v = (v << (8 - bits)) & 255;
	return v | v >> bits;
}

/* The nearest with bits bits for each component, and one more for all. */
static unsigned fit_ends(u8 (*ends)[4], unsigned count, unsigned comps, unsigned bits)
{
	const int most = (2 << bits) - 1;
	int err[2] = { 0, 0 };
	u8 fit[2][2][4];
	unsigned best, e, c;
	int p;

	for (p = 0; p < 2; p++)
	{
		for (e = 0; e < count; e++)
		{
			for (c = 0; c < comps; c++)
			{
				const int v = ends[e][c];
				const int q = (2 * v * most - 510 * p + 510) / 1020 * 2 + p;
				const int d = (int)expand(MIN(q, most - 1 + p), bits + 1) - v;

				fit[p][e][c] = (u8)MIN(q, most - 1 + p);
				err[p] += d * d;
			}
		}
	}
	best = err[1] < err[0];
	for (e = 0; e < count; e++)
	{
		for (c = 0; c < comps; c++)
			ends[e][c] = fit[best][e][c] >> 1;
	}
	return best;
}

typedef struct
{
	u8 subsets;
	u8 rgb_bits;
	u8 alpha_bits;
	u8 index_bits;
} bc7_mode_t;

static const bc7_mode_t bc7_modes[8] =
{
	{ 0, 0, 0, 0 },
	{ 2, 6, 0, 3 },
	{ 3, 5, 0, 2 },
	{ 2, 7, 0, 2 },
	{ 0, 0, 0, 0 },
	{ 1, 7, 8, 2 },
	{ 1, 7, 7, 4 },
	{ 2, 5, 5, 2 }
};

static void swap_bytes(u8 *a, u8 *b, unsigned count)
{
	while (count-- > 0)
	{
		const u8 t = a[count];

		a[count] = b[count];
		b[count] = t;
	}
}

/* The first index of a subset has no top bit. If it is set, low and high change places. */
static bool flip_indices(u8 *indices, u32 pattern, unsigned subset, unsigned anchor, unsigned bits)
{
	const unsigned most = (1 << bits) - 1;
	unsigned i;

	if (indices[anchor] <= most >> 1)
		return false;
	for (i = 0; i < 16; i++)
	{
		if (subset_of(pattern, i) == subset)
			indices[i] = (u8)(most - indices[i]);
	}
	return true;
}

static void put_indices(u64 *q, unsigned *pos, const u8 *indices, unsigned anchors, unsigned bits)
{
	u64 v = 0;
	unsigned at = 0;
	unsigned i;

	for (i = 0; i < 16; i++)
	{
		v |= (u64)indices[i] << at;
		at += bits - ((anchors >> i) & 1);
	}
	put_bits(q, pos, v, at);
}

/* ends are as they will be stored, p the last bits of low and high. */
static void pack_bc7(u8 *out, unsigned mode, const partition_t *part, unsigned rotation, u8 (*ends)[2][4], u8 (*p)[2], u8 (*indices)[16])
{
	const bc7_mode_t *m = &bc7_modes[mode];
	unsigned pos = mode + 1;
	unsigned anchors = 0;
	unsigned s, c;
	u64 q[2] = { 0, 0 };

	q[0] = (u64)1 << mode;
	if (mode == 5)
		put_bits(q, &pos, rotation, 2);
	if (m->subsets > 1)
		put_bits(q, &pos, part->bc7, 6);
	for (s = 0; s < m->subsets; s++)
	{
		const unsigned anchor = part->bc7_anchors[s];

		anchors |= 1 << anchor;
		if (flip_indices(indices[0], part->bc7_pattern, s, anchor, m->index_bits))
		{
			swap_bytes(ends[s][0], ends[s][1], mode == 5 ? 3 : 4);
			/* Mode 1 has one for both. */
			swap_bytes(&p[s][0], &p[s][1], mode == 1 ? 0 : 1);
		}
		if (mode == 5 && flip_indices(indices[1], part->bc7_pattern, s, anchor, m->index_bits))
			swap_bytes(ends[s][0] + 3, ends[s][1] + 3, 1);
	}
	for (c = 0; c < (m->alpha_bits ? 4u : 3u); c++)
	{
		const unsigned bits = c == 3 ? m->alpha_bits : m->rgb_bits;

		for (s = 0; s < m->subsets; s++)
			put_bits(q, &pos, ends[s][0][c] | ends[s][1][c] << bits, bits * 2);
	}
	if (mode != 2 && mode != 5)
	{
		for (s = 0; s < m->subsets; s++)
			put_bits(q, &pos, mode == 1 ? p[s][0] : p[s][0] | p[s][1] << 1, mode == 1 ? 1 : 2);
	}
	put_indices(q, &pos, indices[0], anchors, m->index_bits);
	if (mode == 5)
		put_indices(q, &pos, indices[1], anchors, m->index_bits);
	store_block(out, q);
}

static void solid_to_bc7(const u8 *rgba, u8 *out)
{
	u8 ends[1][2][4];
	u8 p[1][2] = { { 0, 0 } };
	u8 indices[2][16];
	unsigned mode = 6;
	unsigned c;
	const u8 (*solid)[2] = bc7_solid_6_0;

	memset(indices[1], 0, sizeof(indices[1]));
	/* The top bit tells that it isn't exact. */
	if ((solid[rgba[0]][0] | solid[rgba[1]][0] | solid[rgba[2]][0] | solid[rgba[3]][0]) & 128)
	{
		solid = bc7_solid_6_1;
		p[0][0] = 1;
		p[0][1] = 1;
		if ((solid[rgba[0]][0] | solid[rgba[1]][0] | solid[rgba[2]][0] | solid[rgba[3]][0]) & 128)
		{
			solid = bc7_solid_5;
			mode = 5;
		}
	}
	for (c = 0; c < 4; c++)
	{
		ends[0][0][c] = solid[rgba[c]][0];
		ends[0][1][c] = solid[rgba[c]][1];
	}
	if (mode == 5)
	{
		ends[0][0][3] = rgba[3];
		ends[0][1][3] = rgba[3];
	}
	memset(indices[0], mode == 5 ? 1 : 5, sizeof(indices[0]));
	pack_bc7(out, mode, &one_subset, 0, ends, p, indices);
}

bool uastc_to_bc7(const u8 *in, u8 *out)
{
	/* From the weights to indices of more bits */
	static const u8 from_1[2] = { 0, 3 };
	static const u8 from_2[4] = { 0, 5, 10, 15 };
	static const u8 from_3[8] = { 0, 2, 4, 6, 9, 11, 13, 15 };
	static const u8 from_5[32] =
	{
		0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 6, 7, 8, 9, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15
	};
	static const u8 *const from[6] = { NULL, from_1, from_2, from_3, NULL, from_5 };
	uastc_block_t b;
	u8 ends[3][2][4];
	u8 p[3][2];
	u8 indices[2][16];
	const u8 *map = NULL;
	unsigned mode, s, e, c, i;
	unsigned rotation = 0;

	if (!unpack(&b, in))
		return false;
	if (!b.mode->unquant)
	{
		solid_to_bc7(b.solid, out);
		return true;
	}
	mode = b.mode->bc7_mode;
	for (s = 0; s < bc7_modes[mode].subsets; s++)
	{
		for (e = 0; e < 2; e++)
		{
			u8 *v = ends[s][e];

			get_end(&b, b.partition->astc_subset[s], e, v);
			switch (mode)
			{
				case 2:
					for (c = 0; c < 3; c++)
						v[c] = (u8)((v[c] * 31 + 127) / 255);
					break;
				case 3:
					p[s][e] = (u8)fit_ends(&ends[s][e], 1, 3, 7);
					break;
				case 5:
					/* Here the second plane is alpha's, which then changes places with a color. */
					swap_bytes(v + b.plane2, v + 3, b.plane2 < 3);
					for (c = 0; c < 3; c++)
						v[c] = (u8)((v[c] * 127 + 127) / 255);
					break;
				case 6:
					p[s][e] = (u8)fit_ends(&ends[s][e], 1, b.mode->comps == 3 ? 3 : 4, 7);
					if (b.mode->comps == 3)
						v[3] = 127;
					break;
				case 7:
					p[s][e] = (u8)fit_ends(&ends[s][e], 1, 4, 5);
					break;
				default:
					break;
			}
		}
		if (mode == 1)
			p[s][0] = (u8)fit_ends(ends[s], 2, 3, 6);
	}

	if (b.mode->weight_bits != bc7_modes[mode].index_bits)
		map = from[b.mode->weight_bits];
	if (mode == 5)
	{
		rotation = (b.plane2 + 1) & 3;
		for (i = 0; i < 16; i++)
		{
			indices[0][i] = map ? map[b.weights[i * 2]] : b.weights[i * 2];
			indices[1][i] = map ? map[b.weights[i * 2 + 1]] : b.weights[i * 2 + 1];
		}
	}
	else
	{
		for (i = 0; i < 16; i++)
			indices[0][i] = map ? map[b.weights[i]] : b.weights[i];
	}
	pack_bc7(out, mode, b.partition, rotation, ends, p, indices);
	return true;
}
