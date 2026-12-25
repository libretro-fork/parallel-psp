/* Copyright (c) 2013- PPSSPP Project.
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

/* A ring of bytes, with the time stamps of the packets in it. */

#pragma once

#include "Common/Serialize/SerializeC.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
	u32 at;
	s64 pts;
} pts_mark_t;

/* All zeroes is one without a buffer. */
typedef struct
{
	u8 *data;
	/* end may be less than start: then the space between them is free. */
	int start;
	int end;
	int filled;
	int size;

	/* Where packets with a time stamp start, in the order they lie in the buffer. */
	pts_mark_t *marks;
	int mark_count;
	int mark_capacity;
} buffer_queue_t;

/* False without memory. */
bool buffer_queue_init(buffer_queue_t *q, int size);
void buffer_queue_free(buffer_queue_t *q);
void buffer_queue_clear(buffer_queue_t *q);
/* All of it, or if there isn't the space nothing and false. pts is 0 for none. */
bool buffer_queue_push(buffer_queue_t *q, const u8 *data, int size, s64 pts);
/* These give at most size bytes, and return how many. For pop, data can be NULL to drop them, and
 * pts, which can be NULL too, is set to the first time stamp in them, or 0. */
int buffer_queue_pop(buffer_queue_t *q, u8 *data, int size, s64 *pts);
int buffer_queue_peek(const buffer_queue_t *q, u8 *data, int size);
/* The same without a copy, unless they wrap around: then they are put in spare, of size bytes. Good
 * until the next push. */
const u8 *buffer_queue_front(const buffer_queue_t *q, u8 *spare, int size, int *got);
void buffer_queue_state(PointerWrap *p, buffer_queue_t *q);

#ifdef __cplusplus
}
#endif
