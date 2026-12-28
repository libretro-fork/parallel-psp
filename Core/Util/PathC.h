/* Copyright (c) 2012- PPSSPP Project.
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

/* The directories of the memory stick, on the host. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Where the memory stick is. In the host's own form. */
void memstick_set_directory(const char *path);

/* The path of something in it, whether it is there or not. False if it doesn't fit. */
bool memstick_directory(const char *name, char *path, size_t size);
/* The same in its PSP directory, or that one for "" */
bool psp_directory(const char *name, char *path, size_t size);

/* The PSP's own memory, which has flash0: and the like */
#define NAND_DIRECTORY  "NAND"
/* What the core makes itself */
#define CACHE_DIRECTORY "SYSTEM/CACHE"

#ifdef __cplusplus
}
#endif
