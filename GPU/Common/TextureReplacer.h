/* Copyright (c) 2016- PPSSPP Project.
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

/* Finds the textures of a texture pack for those of a game: PSP/TEXTURES/<game>, with a
 * textures.ini that says which file goes where. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"
#include "GPU/Common/ReplacedTexture.h"

typedef struct texture_replacer texture_replacer_t;

#ifdef __cplusplus
extern "C" {
#endif

/* With the REPLACED_HAS_* of the GPU */
texture_replacer_t *texture_replacer_new(unsigned gpu_formats);
void texture_replacer_free(texture_replacer_t *r);

/* Loads the pack of the running game, or lets go of it, as the options say. */
void texture_replacer_config_changed(texture_replacer_t *r);
/* The pack in a directory. False, with an error, if it can't be used. */
bool texture_replacer_load(texture_replacer_t *r, const char *directory, const char *game, char *error, size_t error_size);
bool texture_replacer_enabled(const texture_replacer_t *r);

/* What the pack calls the texture. seen_height is how much of it the game has used, 0 if that isn't
 * known. */
u32 texture_replacer_hash(const texture_replacer_t *r, u32 address, int stride, int width, int height, int format, int seen_height);
/* NULL if there is none. key has the address in its upper half, and the hash of the CLUT in the
 * lower one. The texture stays until the replacer goes. */
replaced_texture_t *texture_replacer_find(texture_replacer_t *r, u64 key, u32 hash, int width, int height);
/* How many textures it has been asked for */
int texture_replacer_tracked(const texture_replacer_t *r);

/* Frames are what the age of the textures is counted in. */
void texture_replacer_new_frame(texture_replacer_t *r);
u32 texture_replacer_frame(const texture_replacer_t *r);
/* pressure is that the GPU has too little memory. */
void texture_replacer_decimate(texture_replacer_t *r, bool pressure);

#ifdef __cplusplus
}
#endif
