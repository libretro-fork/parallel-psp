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

/* The files of a texture pack: textures.zip in its directory, or what is in there itself. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct texture_pack texture_pack_t;

/* NULL without memory for it. That there is nothing in it isn't noticed here. */
texture_pack_t *texture_pack_open(const char *directory);
void texture_pack_close(texture_pack_t *pack);
bool texture_pack_is_zip(const texture_pack_t *pack);

/* A whole file, to be freed, with a NUL after it. NULL without one. From any thread. The case of
 * the name doesn't matter in a ZIP file. */
u8 *texture_pack_read(const texture_pack_t *pack, const char *name, size_t *size);

/* The names of the files that aren't in a directory, in no order. */
void texture_pack_list(const texture_pack_t *pack, void (*found)(void *arg, const char *name), void *arg);

#ifdef __cplusplus
}
#endif
