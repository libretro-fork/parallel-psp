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

/* KL4E / KL3E decompression. See docs/KL4E.md.
 * 
 * LZ77 tokens - "emit this literal" or "repeat N bytes from M back" - where every bit is coded
 * with an adaptive binary arithmetic coder rather than written directly. Structurally close to
 * LZMA. KL3E differs from KL4E in exactly one constant (kPowLimitLong).
 * 
 * Written from the format description, not ported from existing code. */

#include <string.h>

#include <retro_inline.h>

#include "Core/HLE/ErrorCodes.h"
#include "Core/Util/KL4E.h"

enum {
	/* Table sizes. Each is exactly large enough for the highest index its indexing scheme can
	 * produce - except dist_probs, see the bounds check in the distance decode. */
	LIT_PROBS_SIZE        = 2040,  /* 8 literal contexts * 255 */
	COUNT_BITS_PROBS_SIZE = 64,    /* 8 states * 8 unary steps */
	COUNT_PROBS_SIZE      = 256,
	DIST_BITS_PROBS_SIZE  = 304,
	DIST_PROBS_SIZE       = 144,

	/* The doubling walk that sizes a distance code stops once it reaches this. The single constant
	 * that separates the two formats. */
	POW_LIMIT_KL4E        = 256,
	POW_LIMIT_KL3E        = 128,
	/* Short matches use a tighter limit in both formats. */
	POW_LIMIT_SHORT       = 64
};

typedef struct
{
	const u8 *in;
	const u8 *in_end;
	u32 range;
	u32 code;
	bool overrun;
} arith_t;

static INLINE u8 next_byte(arith_t *d)
{
	if (d->in < d->in_end)
		return *d->in++;
	/* The format carries no length and relies on the stream terminating itself, so a
	 * truncated file would otherwise read forever. Feed zeroes and remember. */
	d->overrun = true;
	return 0;
}

/* One bit against an adaptive probability: the chance the next bit is a 1, out of 256. On a 0 it
 * just decays, on a 1 it decays and then gains the bonus back, so it climbs toward a ceiling of
 * roughly (bonus << decay). */
static INLINE int adaptive_bit(arith_t *d, u8 *prob, int decay, int bonus)
{
	const u32 p       = *prob;
	const u32 decayed = p - (p >> decay);
	u32 bound;

	if ((d->range >> 24) == 0)
	{
		/* Renormalize. The bound uses the range from *before* the shift. */
		d->code    = (d->code << 8) + next_byte(d);
		bound      = d->range * p;
		d->range <<= 8;
	}
	else
	{
		bound = (d->range >> 8) * p;
	}
	if (d->code >= bound)
	{
		d->code  -= bound;
		d->range -= bound;
		*prob     = (u8)decayed;
		return 0;
	}
	d->range = bound;
	*prob    = (u8)(decayed + bonus);
	return 1;
}

static INLINE int read_bit(arith_t *d, u8 *prob)
{
	return adaptive_bit(d, prob, 3, 31);
}

/* What a token is, and how long the length of a match. */
static INLINE int read_flag(arith_t *d, u8 *prob)
{
	return adaptive_bit(d, prob, 4, 15);
}

/* A bit without a probability, and without the refill check. Only valid straight after a read
 * that did refill, which is how runs of uniform bits are emitted. */
static INLINE int uniform_bit_no_refill(arith_t *d)
{
	d->range >>= 1;
	if (d->code >= d->range)
	{
		d->code -= d->range;
		return 0;
	}
	return 1;
}

/* A bit the encoder judged incompressible: no probability, no adaptation. */
static INLINE int uniform_bit(arith_t *d)
{
	if ((d->range >> 24) == 0)
	{
		d->code    = (d->code << 8) + next_byte(d);
		d->range <<= 8;
	}
	return uniform_bit_no_refill(d);
}

/* Eight bits into an accumulator that starts at 1, so the count is implicit. The context is
 * a mix of the previous byte and the output position's alignment; shift slides the window
 * between the two, the same choice LZMA's lc makes. */
static INLINE u8 read_literal(arith_t *d, u8 *lit_probs, int out_pos, u32 prev_byte, int shift)
{
	const u32 ctx = ((u32)(out_pos & 7) << 8) | prev_byte;
	u8 *probs     = lit_probs + ((ctx >> shift) & 7) * 255;
	u32 acc       = 1;

	while (acc < 0x100)
		acc = (acc << 1) | read_bit(d, &probs[acc - 1]);
	return (u8)acc;
}

bool kl4e_is_magic(const u8 *data, size_t size, bool *isKL3E)
{
	if (size < 4 || (memcmp(data, "KL4E", 4) && memcmp(data, "KL3E", 4)))
		return false;
	if (isKL3E)
		*isKL3E = data[2] == '3';
	return true;
}

int kl4e_decompress(u8 *out, int outSize, const u8 *in, size_t inSize, const u8 **end, bool isKL3E)
{
	const int pow_limit_long = isKL3E ? POW_LIMIT_KL3E : POW_LIMIT_KL4E;
	u8 lit_probs[LIT_PROBS_SIZE];
	u8 count_bits_probs[COUNT_BITS_PROBS_SIZE];
	u8 count_probs[COUNT_PROBS_SIZE];
	u8 dist_bits_probs[DIST_BITS_PROBS_SIZE];
	u8 dist_probs[DIST_PROBS_SIZE];
	arith_t dec;
	u32 header;
	u8 seed;
	int shift;

	/* out_pos indexes the byte being produced. The loop head advances it, which is why a match
	 * only advances it by count after writing count + 1 bytes. */
	int out_pos        = 0;
	u32 prev_byte;

	/* An index into count_bits_probs that persists across tokens - the "state". The unary walk
	 * below moves it in steps of 8 and does not put it back, so its low three bits are what the
	 * length code's context uses. */
	int count_bits_idx = 0;

	if (!out || !in || outSize <= 0 || inSize < 5)
		return SCE_KERNEL_ERROR_INVALID_FORMAT;

	/* The five-byte stream header. Big-endian, which almost nothing else on the PSP is. */
	header = ((u32)in[1] << 24) | ((u32)in[2] << 16) | ((u32)in[3] << 8) | in[4];
	if (in[0] & 0x80)
	{
		/* Stored, not compressed: the header word is a length and the bytes follow verbatim.
		 * A payload that exactly fills the output buffer is rejected, not accepted. */
		if (header >= (u32)outSize)
			return SCE_KERNEL_ERROR_INVALID_SIZE;
		if (header > inSize - 5)
			return SCE_KERNEL_ERROR_INVALID_FORMAT;
		memcpy(out, in + 5, header);
		if (end)
			*end = in + 5 + header;
		return (int)header;
	}

	/* bits 4-3 pick the starting probability, bits 2-0 the literal context selector. */
	seed  = (u8)(0x80 - (((in[0] >> 3) & 3) << 4));
	shift = in[0] & 7;
	memset(lit_probs, seed, sizeof(lit_probs));
	memset(count_bits_probs, seed, sizeof(count_bits_probs));
	memset(count_probs, seed, sizeof(count_probs));
	memset(dist_bits_probs, seed, sizeof(dist_bits_probs));
	memset(dist_probs, seed, sizeof(dist_probs));

	dec.in      = in + 5;
	dec.in_end  = in + inSize;
	dec.range   = 0xFFFFFFFF;
	dec.code    = header;
	dec.overrun = false;

	/* The first literal has no flag bit in front of it. */
	prev_byte = read_literal(&dec, lit_probs, 0, 0, shift);
	out[0]    = (u8)prev_byte;

	for (;;)
	{
		u32 count          = 1;
		int count_bits     = -1;
		int pow_limit      = POW_LIMIT_SHORT;
		u32 dist           = 0;
		bool dist_is_zero  = false;
		int cur_pow        = 8;
		int dist_bits      = 0;
		int dist_base, i;
		const u8 *src;

		out_pos++;
		if (dec.overrun)
			return SCE_KERNEL_ERROR_INVALID_FORMAT;

		if (read_flag(&dec, &count_bits_probs[count_bits_idx]) == 0)
		{
			/* Literal. */
			if (count_bits_idx > 0)
				count_bits_idx--;
			if (out_pos >= outSize)
				return SCE_KERNEL_ERROR_INVALID_SIZE;
			prev_byte    = read_literal(&dec, lit_probs, out_pos, prev_byte, shift);
			out[out_pos] = (u8)prev_byte;
			continue;
		}

		/* A match. First, how many bits the length code uses, as a unary run stepping the index
		 * by 8 so the low three bits stay put. */
		while (count_bits < 6)
		{
			count_bits_idx += 8;
			if (count_bits_idx >= COUNT_BITS_PROBS_SIZE)
				return SCE_KERNEL_ERROR_INVALID_FORMAT;
			if (!read_flag(&dec, &count_bits_probs[count_bits_idx]))
				break;
			count_bits++;
		}

		/* The length, and with it the distance code's parameters: the bit that lands in the
		 * length's low position also selects them, for short matches. */
		dist_base = count_bits;
		if (count_bits >= 0)
		{
			u8 *probs = &count_probs[(count_bits << 5) | (((out_pos & 3) << (count_bits + 3)) & 0x18) | (count_bits_idx & 7)];

			/* High bits: two adaptive, then uniform for anything longer. */
			if (count_bits >= 3)
			{
				count = 2 + read_bit(&dec, probs + 24);
				if (count_bits > 3)
				{
					count = (count << 1) | read_bit(&dec, probs + 24);
					if (count_bits > 4)
						count = (count << 1) | uniform_bit(&dec);
					for (i = 5; i < count_bits; i++)
						count = (count << 1) | uniform_bit_no_refill(&dec);
				}
			}

			count = (count << 1) | read_bit(&dec, probs);
			if (count_bits > 0 || (count & 1))
			{
				pow_limit = pow_limit_long;
				dist_base = 56 + count_bits;
			}
			if (count_bits > 0)
				count = (count << 1) | read_bit(&dec, probs + 8);
			if (count_bits > 1)
			{
				count = (count << 1) | read_bit(&dec, probs + 16);
				/* 0xFF ends the stream. There is no length in the header and no
				 * terminator byte; this is the only normal way out of the loop. */
				if (count == 0xFF)
				{
					if (end)
						*end = dec.in;
					return out_pos;
				}
			}
		}

		/* How many bits the distance code uses, by a doubling walk. cur_pow only picks up the
		 * extra 8 when the walk continues, which is what makes the deepest reachable index fit
		 * dist_bits_probs exactly. */
		for (;;)
		{
			const int idx = dist_base + cur_pow - 7;

			if (idx < 0 || idx >= DIST_BITS_PROBS_SIZE)
				return SCE_KERNEL_ERROR_INVALID_FORMAT;
			cur_pow <<= 1;
			dist_bits = cur_pow - pow_limit;
			if (read_bit(&dec, &dist_bits_probs[idx]))
			{
				cur_pow += 8;
				if (dist_bits >= 0)
					break;
			}
			else if (dist_bits >= 0)
			{
				/* No distance bits at all: a match against the byte just emitted, i.e. a run. */
				if (dist_bits == 0)
					dist_is_zero = true;
				dist_bits -= 8;
				break;
			}
		}

		if (!dist_is_zero)
		{
			/* The distance value. Same shape as the length: two adaptive high bits, uniform in
			 * the middle, then three adaptive low bits whose +1/-1 adjustments keep the code
			 * ranges contiguous across bit counts. */
			int bits = dist_bits / 8;
			u8 *probs;

			/* Only reachable from a stream encoding a distance far larger than any real
			 * module needs - the hardware routine reads past its own table here. */
			if (dist_bits < 0 || dist_bits + 3 >= DIST_PROBS_SIZE)
				return SCE_KERNEL_ERROR_INVALID_FORMAT;
			probs = &dist_probs[dist_bits];

			dist = 1;
			if (bits >= 3)
			{
				dist = 2 + read_bit(&dec, probs + 3);
				if (bits > 3)
					dist = (dist << 1) | read_bit(&dec, probs + 3);
				if (bits > 4)
					dist = (dist << 1) | uniform_bit(&dec);
				for (i = 5; i < bits; i++)
					dist = (dist << 1) | uniform_bit_no_refill(&dec);
			}

			/* The last bit that there is takes one off when it is 0, and adds none when it is 1. */
			for (i = 0; i < 3 && i <= bits; i++)
			{
				const int bit = read_bit(&dec, probs + i);

				dist <<= 1;
				if (i == 2 || i == bits)
					dist -= !bit;
				else
					dist += bit;
			}

			if (dist >= (u32)out_pos)
				return SCE_KERNEL_ERROR_INVALID_FORMAT;
		}

		/* The hardware routine bounds-checks only the literal path, so a crafted stream can
		 * write up to 255 bytes past the end of the output buffer here. Check it. */
		if ((int)count + 1 > outSize - out_pos)
			return SCE_KERNEL_ERROR_INVALID_SIZE;

		/* Forward, byte at a time - overlap is legal and is how runs are encoded. */
		src = out + out_pos - dist - 1;
		for (i = 0; i <= (int)count; i++)
			out[out_pos + i] = src[i];
		out_pos       += (int)count;
		prev_byte      = out[out_pos];
		count_bits_idx = 6 + (out_pos & 1);
	}
}
