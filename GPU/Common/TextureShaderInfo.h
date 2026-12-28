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


/* The texture scaling shaders: sections of the INI files in the assets' shaders directory, and in the player's. */

#pragma once

#include <boolean.h>

#define TEXTURE_SHADER_PASSES 4

typedef struct
{
	/* How many times larger it makes a texture: 2 to 7 */
	int scale;
	int pass_count;
	/* For asset_read() */
	char passes[TEXTURE_SHADER_PASSES][1024];
	/* What it needs in a buffer, "" for nothing. It's up to the shader to interpret it. */
	char constants[1024];
} texture_shader_t;

#ifdef __cplusplus
extern "C" {
#endif

/* False if there is none with that section. */
bool texture_shader_find(const char *section, texture_shader_t *shader);

#ifdef __cplusplus
}
#endif
