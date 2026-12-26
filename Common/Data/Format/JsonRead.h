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

#pragma once

#include <stddef.h>

#include <formats/rjson.h>

/* Two things that every reader of libretro-common's rjson does. */

#ifdef __cplusplus
extern "C" {
#endif

/* What the value that rjson_next() just gave the type of has in it goes by. */
void json_skip(rjson_t *json, enum rjson_type type);
/* The next value, if it is a string. out stays as it is if not. */
void json_text(rjson_t *json, char *out, size_t size);

#ifdef __cplusplus
}
#endif
