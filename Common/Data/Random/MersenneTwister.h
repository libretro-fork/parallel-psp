/* MT19937 as the PSP keeps it: the index and the twister array and nothing else, so it works on
 * a context in the game's memory. See pspautotests hash/mt19937ctx, which records the whole 2500
 * byte context off a real PSP: the counter sits at offset 0 and the 624 word array at offset 4,
 * already twisted once by the time Init returns. */

#pragma once

#include "Common/CommonTypes.h"

#define MT_SIZE 624

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MersenneTwister {
	u32 index;
	u32 mt[MT_SIZE];
} MersenneTwister;

void mt_init(MersenneTwister *t, u32 seed);
u32 mt_next(MersenneTwister *t);

#ifdef __cplusplus
}
#endif
