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
#include <retro_inline.h>
#include <retro_miscellaneous.h>

#include "GPU/Common/BasisEtc1s.h"

typedef struct
{
	u8 low;
	u8 high;
	u16 err;
} bc1_fit_t;

#include "GPU/Common/BasisEtc1sTables.h"

enum
{
	LOOKUP_BITS = 10,
	LOOKUP_SIZE = 1 << LOOKUP_BITS,
	MAX_CODE_BITS = 16,
	/* A length each, and runs */
	LENGTH_SYMBOLS = 21,
	MAX_SYMBOLS = 1 << 14,
	/* Tables with few symbols have room for this many. */
	FEW_SYMBOLS = 512,
	MAX_HISTORY = 1 << 13
};

/* 0 or more is the length << 16 | the symbol. Below, ~ is where in the tree it goes on. */
typedef struct
{
	s32 *lookup;
	s16 *tree;
	unsigned room;    /* Symbols */
	bool used;
} huffman_t;

typedef struct
{
	const u8 *at;
	const u8 *end;
	u64 bits;
	unsigned count;
} bit_reader_t;

/* The colors of a block are this one, lighter or darker by one of four steps. */
typedef struct
{
	u8 rgb5[3];
	u8 steps;
} ends_t;

typedef struct
{
	u8 rows[4];       /* Two bits a pixel: which step */
	u8 etc1[4];
	u8 low;
	u8 high;
	u8 two;           /* Uses no others than low and high */
} pattern_t;

typedef struct
{
	u16 ends;
	u8 ahead;         /* How the two blocks below get theirs */
} column_t;

enum
{
	TABLE_ENDS_FROM = 0,
	TABLE_RUNS,
	TABLE_ENDS,
	TABLE_PATTERNS,
	TABLE_LENGTHS,
	TABLE_COUNT
};

struct etc1s
{
	huffman_t tables[TABLE_COUNT];
	ends_t *ends;
	pattern_t *patterns;
	column_t *columns[2];
	unsigned ends_count;
	unsigned patterns_count;
	unsigned history_count;
	bool video;
	u16 history[MAX_HISTORY];
	u8 lengths[MAX_SYMBOLS];
	s32 lookups[TABLE_COUNT][LOOKUP_SIZE];
	s16 few_trees[2][FEW_SYMBOLS * 2];
	s16 trees[2][MAX_SYMBOLS * 2];
	s16 lengths_tree[LENGTH_SYMBOLS * 2];
};

static void reader_init(bit_reader_t *r, const etc1s_part_t *part)
{
	r->at = part->data;
	r->end = part->data + part->size;
	r->bits = 0;
	r->count = 0;
}

/* At least 56 bits. Past the end they are 0. */
static INLINE void fill(bit_reader_t *r)
{
	if (r->end - r->at >= 8)
	{
		r->bits |= retro_get_unaligned_64le(r->at) << r->count;
		r->at += (63 - r->count) >> 3;
		r->count |= 56;
		return;
	}
	for (; r->count <= 56; r->count += 8)
	{
		if (r->at < r->end)
			r->bits |= (u64)*r->at++ << r->count;
	}
}

static INLINE unsigned read_bits(bit_reader_t *r, unsigned n)
{
	unsigned v;

	if (r->count < n)
		fill(r);
	v = (unsigned)r->bits & ((1u << n) - 1);
	r->bits >>= n;
	r->count -= n;
	return v;
}

/* In pieces of n bits, each with one that tells that there are more. */
static u32 read_number(bit_reader_t *r, unsigned n)
{
	u32 v = 0;
	unsigned at;

	for (at = 0; at < 32; at += n)
	{
		const unsigned piece = read_bits(r, n + 1);

		v |= (u32)(piece & ((1u << n) - 1)) << at;
		if (!(piece >> n))
			break;
	}
	return v;
}

static INLINE unsigned read_symbol(bit_reader_t *r, const huffman_t *h)
{
	unsigned length = LOOKUP_BITS;
	int symbol;

	if (r->count < MAX_CODE_BITS)
		fill(r);
	symbol = h->lookup[(unsigned)r->bits & (LOOKUP_SIZE - 1)];
	if (symbol >= 0)
	{
		length = symbol >> 16;
		symbol &= 0xFFFF;
	}
	else
	{
		do
			symbol = h->tree[~symbol + ((unsigned)(r->bits >> length++) & 1)];
		while (symbol < 0);
	}
	r->bits >>= length;
	r->count -= length;
	return symbol;
}

/* False if the lengths don't make a code. */
static bool huffman_init(huffman_t *h, const u8 *lengths, unsigned count)
{
	unsigned counts[MAX_CODE_BITS + 1];
	unsigned next[MAX_CODE_BITS + 2];
	unsigned i, total = 0, symbols = 0;
	int tree_next = -1;

	memset(counts, 0, sizeof(counts));
	for (i = 0; i < count; i++)
		counts[lengths[i]]++;
	next[1] = 0;
	for (i = 1; i <= MAX_CODE_BITS; i++)
	{
		symbols += counts[i];
		total = (total + counts[i]) << 1;
		next[i + 1] = total;
	}
	/* Either the codes fill it exactly, which makes a tree of no more nodes than symbols, or there is but one. */
	if (total != 2u << MAX_CODE_BITS && symbols != 1)
		return false;

	memset(h->lookup, 0, LOOKUP_SIZE * sizeof(*h->lookup));
	memset(h->tree, 0, MAX(count, (unsigned)MAX_CODE_BITS) * 2 * sizeof(*h->tree));
	for (i = 0; i < count; i++)
	{
		const unsigned length = lengths[i];
		unsigned code = 0;
		unsigned left, v, k;
		int node;

		if (!length)
			continue;
		v = next[length]++;
		for (k = 0; k < length; k++, v >>= 1)
			code = code << 1 | (v & 1);
		if (length <= LOOKUP_BITS)
		{
			for (k = code; k < LOOKUP_SIZE; k += 1u << length)
				h->lookup[k] = (s32)(length << 16 | i);
			continue;
		}
		node = h->lookup[code & (LOOKUP_SIZE - 1)];
		if (!node)
		{
			node = tree_next;
			h->lookup[code & (LOOKUP_SIZE - 1)] = node;
			tree_next -= 2;
		}
		code >>= LOOKUP_BITS;
		for (left = length - LOOKUP_BITS; left > 1; left--, code >>= 1)
		{
			s16 *to = &h->tree[~node + (code & 1)];

			if (!*to)
			{
				*to = (s16)tree_next;
				tree_next -= 2;
			}
			node = *to;
		}
		h->tree[~node + (code & 1)] = (s16)i;
	}
	h->used = true;
	return true;
}

/* A table of no symbols is fine as such, used tells it. */
static bool read_huffman(etc1s_t *e, bit_reader_t *r, huffman_t *h)
{
	static const u8 order[LENGTH_SYMBOLS] = { 17, 18, 19, 20, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15, 16 };
	const unsigned count = read_bits(r, 14);
	u8 code_lengths[LENGTH_SYMBOLS];
	unsigned i, n;

	h->used = false;
	if (!count)
		return true;
	if (count > h->room)
		return false;
	memset(code_lengths, 0, sizeof(code_lengths));
	n = read_bits(r, 5);
	if (n < 1 || n > ARRAY_SIZE(order))
		return false;
	for (i = 0; i < n; i++)
		code_lengths[order[i]] = (u8)read_bits(r, 3);
	if (!huffman_init(&e->tables[TABLE_LENGTHS], code_lengths, ARRAY_SIZE(code_lengths)))
		return false;

	for (i = 0; i < count;)
	{
		const unsigned symbol = read_symbol(r, &e->tables[TABLE_LENGTHS]);
		unsigned value = 0;

		switch (symbol)
		{
			case 17: n = read_bits(r, 3) + 3; break;
			case 18: n = read_bits(r, 7) + 11; break;
			case 19: n = read_bits(r, 2) + 3; break;
			case 20: n = read_bits(r, 7) + 7; break;
			default: n = 1; value = symbol; break;
		}
		if (symbol >= 19)
		{
			if (!i || !e->lengths[i - 1])
				return false;
			value = e->lengths[i - 1];
		}
		if (n > count - i)
			return false;
		memset(e->lengths + i, value, n);
		i += n;
	}
	return huffman_init(h, e->lengths, count);
}

static bool read_ends(etc1s_t *e, const etc1s_part_t *part)
{
	/* Places that are for other tables later: three for the colors, by how bright the one before is, and one for the steps. */
	const huffman_t *t = e->tables;
	unsigned last[3] = { 16, 16, 16 };
	unsigned last_steps = 0;
	unsigned i, c, comps;
	bit_reader_t r;

	reader_init(&r, part);
	for (i = 0; i < 4; i++)
	{
		if (!read_huffman(e, &r, &e->tables[i]) || !e->tables[i].used)
			return false;
	}
	comps = read_bits(&r, 1) ? 1 : 3;
	for (i = 0; i < e->ends_count; i++)
	{
		ends_t *to = &e->ends[i];

		last_steps = (last_steps + read_symbol(&r, &t[3])) & 7;
		to->steps = (u8)last_steps;
		for (c = 0; c < comps; c++)
		{
			last[c] = (last[c] + read_symbol(&r, &t[last[c] <= 9 ? 0 : last[c] <= 21 ? 1 : 2])) & 31;
			to->rgb5[c] = (u8)last[c];
		}
		for (; c < 3; c++)
			to->rgb5[c] = to->rgb5[0];
	}
	return true;
}

/* All but the rows come from them. */
static void finish_pattern(pattern_t *p)
{
	/* ETC1 has its own numbers for the steps. */
	static const u8 to_etc1[4] = { 3, 2, 0, 1 };
	unsigned bits = 0;
	unsigned used = 0;
	unsigned x, y;

	for (y = 0; y < 4; y++)
	{
		for (x = 0; x < 4; x++)
		{
			const unsigned step = (p->rows[y] >> (x * 2)) & 3;
			const unsigned v = to_etc1[step];

			used |= 1 << step;
			bits |= ((v & 1) | (v >> 1) << 16) << (x * 4 + y);
		}
	}
	retro_set_unaligned_32be(p->etc1, bits);
	for (p->low = 0; !(used >> p->low & 1); p->low++)
		;
	for (p->high = 3; !(used >> p->high & 1); p->high--)
		;
	p->two = (used & (used - 1)) && used == (1u << p->low | 1u << p->high);
}

static bool read_patterns(etc1s_t *e, const etc1s_part_t *part)
{
	/* The place is for another one later. */
	huffman_t *deltas = &e->tables[TABLE_PATTERNS];
	u8 last[4] = { 0, 0, 0, 0 };
	bit_reader_t r;
	unsigned i, y;
	bool raw;

	reader_init(&r, part);
	/* Two kinds of palettes that were never in use. */
	if (read_bits(&r, 2))
		return false;
	raw = read_bits(&r, 1) != 0;
	if (!raw && (!read_huffman(e, &r, deltas) || (!deltas->used && e->patterns_count > 1)))
		return false;
	for (i = 0; i < e->patterns_count; i++)
	{
		for (y = 0; y < 4; y++)
		{
			if (raw || i == 0)
				last[y] = (u8)read_bits(&r, 8);
			else
				last[y] ^= (u8)read_symbol(&r, deltas);
		}
		memcpy(e->patterns[i].rows, last, 4);
		finish_pattern(&e->patterns[i]);
	}
	return true;
}

size_t etc1s_size(unsigned ends, unsigned patterns, unsigned blocks_x)
{
	return sizeof(etc1s_t) + blocks_x * 2 * sizeof(column_t) + ends * sizeof(ends_t) + patterns * sizeof(pattern_t);
}

bool etc1s_init(etc1s_t *e, unsigned ends, const etc1s_part_t *ends_data, unsigned patterns, const etc1s_part_t *patterns_data,
	const etc1s_part_t *tables, unsigned blocks_x, bool video)
{
	unsigned i;
	bit_reader_t r;

	e->columns[0] = (column_t *)(e + 1);
	e->columns[1] = e->columns[0] + blocks_x;
	e->ends = (ends_t *)(e->columns[1] + blocks_x);
	e->patterns = (pattern_t *)(e->ends + ends);
	e->ends_count = ends;
	e->patterns_count = patterns;
	e->video = video;
	for (i = 0; i < TABLE_COUNT; i++)
	{
		e->tables[i].lookup = e->lookups[i];
		e->tables[i].used = false;
		if (i < 2)
		{
			e->tables[i].tree = e->few_trees[i];
			e->tables[i].room = FEW_SYMBOLS;
		}
		else if (i < 4)
		{
			e->tables[i].tree = e->trees[i - 2];
			e->tables[i].room = MAX_SYMBOLS;
		}
	}
	e->tables[TABLE_LENGTHS].tree = e->lengths_tree;
	e->tables[TABLE_LENGTHS].room = LENGTH_SYMBOLS;

	if (!read_ends(e, ends_data) || !read_patterns(e, patterns_data))
		return false;

	reader_init(&r, tables);
	if (!read_huffman(e, &r, &e->tables[TABLE_ENDS_FROM]) || !e->tables[TABLE_ENDS_FROM].used ||
		!read_huffman(e, &r, &e->tables[TABLE_ENDS]) || !e->tables[TABLE_ENDS].used ||
		!read_huffman(e, &r, &e->tables[TABLE_PATTERNS]) || !e->tables[TABLE_PATTERNS].used ||
		!read_huffman(e, &r, &e->tables[TABLE_RUNS]) || !e->tables[TABLE_RUNS].used)
		return false;
	e->history_count = read_bits(&r, 13);
	return e->history_count != 0;
}

static INLINE int clamp_u8(int v)
{
	return v < 0 ? 0 : v > 255 ? 255 : v;
}

static const s16 steps_of[8][4] =
{
	{ -8, -2, 2, 8 },
	{ -17, -5, 5, 17 },
	{ -29, -9, 9, 29 },
	{ -42, -13, 13, 42 },
	{ -60, -18, 18, 60 },
	{ -80, -24, 24, 80 },
	{ -106, -33, 33, 106 },
	{ -183, -47, 47, 183 }
};

static INLINE int component(const ends_t *ends, unsigned c, unsigned step)
{
	const int v = ends->rgb5[c];

	return clamp_u8((v << 3 | v >> 2) + steps_of[ends->steps][step]);
}

static void store_bc1(u8 *out, unsigned first, unsigned second, u32 indices)
{
	retro_set_unaligned_32le(out, first | second << 16);
	retro_set_unaligned_32le(out + 4, indices);
}

static void to_bc1(const ends_t *ends, const pattern_t *pattern, u8 *out)
{
	/* The range of steps, by low and high */
	static const u8 ranges[4][4] = { { 0, 5, 2, 0 }, { 0, 0, 3, 1 }, { 0, 0, 0, 4 }, { 0, 0, 0, 0 } };
	/* The four steps as indices, by the fit */
	static const u8 indices_of[10][4] =
	{
		{ 0, 0, 2, 2 },
		{ 0, 0, 2, 3 },
		{ 0, 0, 2, 1 },
		{ 0, 0, 3, 1 },
		{ 0, 2, 2, 2 },
		{ 0, 2, 3, 3 },
		{ 0, 2, 3, 1 },
		{ 0, 3, 1, 1 },
		{ 2, 3, 3, 3 },
		{ 2, 3, 1, 1 }
	};
	const bc1_fit_t *r, *g, *b;
	unsigned first, second, best, least, at, i;
	u32 indices, flip = 0;

	if (pattern->low == pattern->high)
	{
		const u8 *cr = bc1_solid_5[component(ends, 0, pattern->low)];
		const u8 *cg = bc1_solid_6[component(ends, 1, pattern->low)];
		const u8 *cb = bc1_solid_5[component(ends, 2, pattern->low)];

		first = cr[0] << 11 | cg[0] << 5 | cb[0];
		second = cr[1] << 11 | cg[1] << 5 | cb[1];
		if (first < second)
			store_bc1(out, second, first, 0xFFFFFFFF);
		else
			store_bc1(out, first, second, 0xAAAAAAAA);
		return;
	}
	if (ends->steps == 7 && pattern->two && pattern->low == 0 && pattern->high == 3)
	{
		/* Black and white, or close to it */
		unsigned dark = 0, light = 1;

		first = bc1_near_5[component(ends, 0, 0)] << 11 | bc1_near_6[component(ends, 1, 0)] << 5 | bc1_near_5[component(ends, 2, 0)];
		second = bc1_near_5[component(ends, 0, 3)] << 11 | bc1_near_6[component(ends, 1, 3)] << 5 | bc1_near_5[component(ends, 2, 3)];
		if (first == second)
		{
			/* The first has to be the higher one. */
			light = second ? 0 : 1;
			dark = light;
			if (second)
				second--;
			else
				first = 1;
		}
		if (first < second)
		{
			const unsigned t = first;

			first = second;
			second = t;
			dark = 1;
			light = 0;
		}
		/* Only 0 and 3 are in there. */
		indices = retro_get_unaligned_32le(pattern->rows) & 0x55555555;
		indices = (light ? indices : 0) | (dark ? indices ^ 0x55555555 : 0);
		store_bc1(out, first, second, indices);
		return;
	}

	at = ranges[pattern->low][pattern->high] * 10;
	r = &bc1_fit_5[(ends->steps * 32 + ends->rgb5[0]) * 60 + at];
	g = &bc1_fit_6[(ends->steps * 32 + ends->rgb5[1]) * 60 + at];
	b = &bc1_fit_5[(ends->steps * 32 + ends->rgb5[2]) * 60 + at];
	best = 0;
	least = ~0u;
	for (i = 0; i < 10; i++)
	{
		const unsigned err = r[i].err + g[i].err + b[i].err;

		if (err < least)
		{
			least = err;
			best = i;
		}
	}
	first = r[best].low << 11 | g[best].low << 5 | b[best].low;
	second = r[best].high << 11 | g[best].high << 5 | b[best].high;
	if (first == second)
	{
		store_bc1(out, first, second, 0);
		return;
	}
	if (first < second)
	{
		const unsigned t = first;

		first = second;
		second = t;
		flip = 0x55555555;
	}
	indices = 0;
	{
		const u32 rows = retro_get_unaligned_32le(pattern->rows);
		const u32 low = rows & 0x55555555;
		const u32 high = rows >> 1 & 0x55555555;
		const u8 *to = indices_of[best];

		/* Each pair of bits is 0 or 1 in one of these, and all at once are multiplied. */
		indices = (~low & ~high & 0x55555555) * to[0] + (low & ~high) * to[1] + (~low & high) * to[2] + (low & high) * to[3];
	}
	store_bc1(out, first, second, indices ^ flip);
}

static void to_etc1(const ends_t *ends, const pattern_t *pattern, u8 *out)
{
	out[0] = (u8)(ends->rgb5[0] << 3);
	out[1] = (u8)(ends->rgb5[1] << 3);
	out[2] = (u8)(ends->rgb5[2] << 3);
	/* Both halves have the same. 2: The second color is a difference. */
	out[3] = (u8)(ends->steps << 5 | ends->steps << 2 | 2);
	memcpy(out + 4, pattern->etc1, 4);
}

static void to_rgba(const ends_t *ends, const pattern_t *pattern, u8 *out, unsigned stride, unsigned width, unsigned height)
{
	u8 colors[4][4];
	unsigned x, y, i;

	for (i = 0; i < 4; i++)
	{
		colors[i][0] = (u8)component(ends, 0, i);
		colors[i][1] = (u8)component(ends, 1, i);
		colors[i][2] = (u8)component(ends, 2, i);
		colors[i][3] = 255;
	}
	for (y = 0; y < height; y++, out += stride)
	{
		for (x = 0; x < width; x++)
			memcpy(out + x * 4, colors[(pattern->rows[y] >> (x * 2)) & 3], 4);
	}
}

static void to_alpha(const ends_t *ends, const pattern_t *pattern, u8 *out, unsigned stride, unsigned width, unsigned height)
{
	u8 alphas[4];
	unsigned x, y, i;

	for (i = 0; i < 4; i++)
		alphas[i] = (u8)component(ends, 1, i);
	for (y = 0; y < height; y++, out += stride)
	{
		for (x = 0; x < width; x++)
			out[x * 4 + 3] = alphas[(pattern->rows[y] >> (x * 2)) & 3];
	}
}

enum
{
	FROM_LEFT = 0,
	FROM_ABOVE = 1,
	FROM_ABOVE_LEFT = 2,   /* In a video: nothing has changed. */
	FROM_DELTA = 3,
	/* A symbol is where four blocks have theirs from, and this one is the last symbol again. */
	FROM_AGAIN = 256
};

bool etc1s_decode(etc1s_t *e, const etc1s_part_t *image, unsigned width, unsigned height, etc1s_target_t target, u8 *out)
{
	const unsigned blocks_x = (width + 3) >> 2;
	const unsigned blocks_y = (height + 3) >> 2;
	const unsigned history_half = e->history_count / 2;
	unsigned history_next = history_half;
	unsigned from = 0, last_from = 0;
	u32 from_again = 0;
	u32 run = 0;
	unsigned ends = 0;
	unsigned x, y;
	bit_reader_t r;

	reader_init(&r, image);
	memset(e->history, 0, e->history_count * sizeof(*e->history));
	for (y = 0; y < blocks_y; y++)
	{
		column_t *row = e->columns[y & 1];
		column_t *other = e->columns[~y & 1];

		for (x = 0; x < blocks_x; x++)
		{
			unsigned pattern = 0;
			unsigned how;

			if (!(x & 1))
			{
				if (y & 1)
					from = row[x].ahead;
				else
				{
					if (from_again)
					{
						from_again--;
						from = last_from;
					}
					else
					{
						from = read_symbol(&r, &e->tables[TABLE_ENDS_FROM]);
						if (from == FROM_AGAIN)
						{
							from_again = read_number(&r, 4) + 2;
							from = last_from;
						}
						else
							last_from = from;
					}
					other[x].ahead = (u8)(from >> 4);
				}
			}
			how = from & 3;
			from >>= 2;
			switch (how)
			{
				case FROM_LEFT:
					if (!x)
						return false;
					break;
				case FROM_ABOVE:
					if (!y)
						return false;
					ends = other[x].ends;
					break;
				case FROM_ABOVE_LEFT:
					/* There is no image before this one. */
					if (e->video)
						ends = 0;
					else if (!x || !y)
						return false;
					else
						ends = other[x - 1].ends;
					break;
				default:
					ends += read_symbol(&r, &e->tables[TABLE_ENDS]);
					if (ends >= e->ends_count)
						ends -= e->ends_count;
					break;
			}
			if (ends >= e->ends_count)
				return false;
			row[x].ends = (u16)ends;

			if (!e->video || how != FROM_ABOVE_LEFT)
			{
				/* From the end of the patterns on, it is one of those that were there before. */
				if (run)
				{
					run--;
					pattern = e->history[0];
				}
				else
				{
					pattern = read_symbol(&r, &e->tables[TABLE_PATTERNS]);
					if (pattern == e->patterns_count + e->history_count)
					{
						run = read_symbol(&r, &e->tables[TABLE_RUNS]);
						run = (run == 63 ? read_number(&r, 7) : run) + 3;
						if (run > blocks_x * blocks_y)
							return false;
						run--;
						pattern = e->history[0];
					}
					else if (pattern >= e->patterns_count)
					{
						const unsigned i = pattern - e->patterns_count;

						if (i >= e->history_count)
							return false;
						/* What is in use moves to the front. */
						pattern = e->history[i];
						e->history[i] = e->history[i / 2];
						e->history[i / 2] = (u16)pattern;
					}
					else
					{
						e->history[history_next++] = (u16)pattern;
						if (history_next == e->history_count)
							history_next = history_half;
					}
				}
			}

			switch (target)
			{
				case ETC1S_TO_BC1:
					to_bc1(&e->ends[ends], &e->patterns[pattern], out + ((size_t)y * blocks_x + x) * 8);
					break;
				case ETC1S_TO_ETC1:
					to_etc1(&e->ends[ends], &e->patterns[pattern], out + ((size_t)y * blocks_x + x) * 8);
					break;
				case ETC1S_TO_RGBA:
					to_rgba(&e->ends[ends], &e->patterns[pattern], out + ((size_t)y * width + x) * 16, width * 4, MIN(4u, width - x * 4), MIN(4u, height - y * 4));
					break;
				default:
					to_alpha(&e->ends[ends], &e->patterns[pattern], out + ((size_t)y * width + x) * 16, width * 4, MIN(4u, width - x * 4), MIN(4u, height - y * 4));
					break;
			}
		}
	}
	return !from_again;
}
