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

/* Reads INI files. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The value of a key in a section, "" for what comes before the first one. text ends in a NUL. False, and
 * out is empty, if it isn't there. The case doesn't matter. */
bool ini_get(const char *text, const char *section, const char *key, char *out, size_t size);
/* 0 if it isn't there or no number. */
int ini_get_int(const char *text, const char *section, const char *key);

/* All the keys of all sections, in one go. The strings are those of the last line, and good until the next one.
 *
 *	ini_start(&ini, text);
 *	while (ini_next(&ini))
 *		use(ini.section, ini.key, ini.value);
 *
 * What is longer than there is room for is cut off. */
typedef struct
{
	const char *at;
	char section[128];
	char key[256];
	char value[2048];
} ini_reader_t;

void ini_start(ini_reader_t *ini, const char *text);
bool ini_next(ini_reader_t *ini);

#ifdef __cplusplus
}
#endif
