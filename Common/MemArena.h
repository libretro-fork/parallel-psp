#pragma once

#include <stddef.h>

#include <boolean.h>

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The guest's memory and the window of addresses that it is seen in, at several places of it. There is one.
 * MemArenaDarwin.c and MemArenaHorizon.c have their own. */

/* Where sizes and offsets have to be multiples of more than a page */
size_t mem_arena_round(size_t size);

/* Makes size bytes of memory and finds a window. */
bool mem_arena_open(size_t size);
/* NULL if one has to be found by trying to map everything. */
u8 *mem_arena_base(void);
bool mem_arena_map(size_t offset, size_t size, u8 *at);
void mem_arena_unmap(size_t offset, size_t size, u8 *at);
/* After everything is unmapped. */
void mem_arena_close(void);

#ifdef __cplusplus
}
#endif
