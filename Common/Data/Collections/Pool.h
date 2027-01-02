/* Copyright (c) 2027- PPSSPP Project.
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

/* Memory for what a game makes and drops as it runs (threads, open files, lists of who waits), and
 * that loading a state makes again. What is freed is kept for the next of its size, so that neither
 * takes from the heap once it has been through. For the emulation thread only. */

#pragma once

#include <stddef.h>

/* Zeroed. NULL without memory. */
void *pool_alloc(size_t size);
/* With whatever is in it, for what is filled at once. */
void *pool_get(size_t size);
/* As realloc, but what is new is zeroed. */
void *pool_resize(void *p, size_t size);
void pool_free(void *p);
/* Gives back what is kept, if all of it was freed. */
void pool_release(void);
