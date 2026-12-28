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

/* KTX2 files with textures of Basis Universal, which is C++. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"
#include "GPU/Common/ReplacedTexture.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ktx2 ktx2_t;

/* data has to stay until it is closed. NULL if it isn't one, or of a kind that isn't supported. */
ktx2_t *ktx2_open(const u8 *data, size_t size);
void ktx2_close(ktx2_t *ktx);
int ktx2_level_count(const ktx2_t *ktx);
/* ETC1S, not UASTC. That is taken to have no alpha. */
bool ktx2_is_etc1s(const ktx2_t *ktx);

/* What it takes in that format, 0 if there is no such level. */
size_t ktx2_level_size(ktx2_t *ktx, int level, replaced_format_t format, int *width, int *height);
bool ktx2_decode(ktx2_t *ktx, int level, replaced_format_t format, u8 *out, size_t size);

#ifdef __cplusplus
}
#endif
