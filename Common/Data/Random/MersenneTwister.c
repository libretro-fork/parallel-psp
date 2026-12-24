#include "Common/Data/Random/MersenneTwister.h"

static void twist(u32 *mt, u32 i) {
	/* The low half has to come through the LOWER mask - masking both halves with
	 * 0x80000000 makes this something other than MT19937, which is what it used to do. */
	const u32 y = (mt[i] & 0x80000000) | (mt[(i + 1) % MT_SIZE] & 0x7FFFFFFF);
	mt[i] = mt[(i + 397) % MT_SIZE] ^ (y >> 1) ^ ((y & 1) ? 2567483615u : 0);
}

void mt_init(MersenneTwister *t, u32 seed) {
	u32 i;
	t->index = 0;
	t->mt[0] = seed;
	for (i = 1; i < MT_SIZE; i++)
		t->mt[i] = 1812433253u * (t->mt[i - 1] ^ (t->mt[i - 1] >> 30)) + i;
	/* The PSP twists during Init rather than lazily on the first draw, so a context that
	 * has been seeded but not yet used already holds the twisted array. */
	for (i = 0; i < MT_SIZE; i++)
		twist(t->mt, i);
}

u32 mt_next(MersenneTwister *t) {
	/* Read first, then regenerate that word in place - done in index order this is the
	 * same as twisting the whole array in one go, and it matches what hardware leaves
	 * behind in the context after each draw. */
	u32 y = t->mt[t->index];
	twist(t->mt, t->index);
	t->index = (t->index + 1) % MT_SIZE;
	y ^= y >> 11;
	y ^= (y << 7) & 2636928640u;
	y ^= (y << 15) & 4022730752u;
	y ^= y >> 18;
	return y;
}
