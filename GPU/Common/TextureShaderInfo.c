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


#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#include <compat/strl.h>
#include <string/stdstring.h>

#include "Common/Data/Format/IniRead.h"
#include "Common/File/HostFile.h"
#include "Common/File/VFS/AssetC.h"
#include "Common/LogC.h"
#include "Core/Util/PathC.h"
#include "GPU/Common/TextureShaderInfo.h"

static bool read_shader(const char *text, const char *directory, const char *section, texture_shader_t *shader)
{
	static const char *const keys[TEXTURE_SHADER_PASSES] = { "Compute", "Compute2", "Compute3", "Compute4" };
	char value[256];
	int scale;
	int i;

	if (!ini_get(text, section, "Type", value, sizeof(value)) || !string_is_equal_noncase(value, "texture"))
		return false;
	scale = ini_get_int(text, section, "Scale");
	if (scale < 2 || scale > 7 || !ini_get(text, section, keys[0], value, sizeof(value)))
		return false;

	shader->scale      = scale;
	shader->pass_count = 0;
	for (i = 0; i < TEXTURE_SHADER_PASSES; i++)
		if (ini_get(text, section, keys[i], value, sizeof(value)))
			snprintf(shader->passes[shader->pass_count++], sizeof(shader->passes[0]), "%.700s/%s", directory, value);
	shader->constants[0] = '\0';
	if (ini_get(text, section, "ConstantBuffer", value, sizeof(value)))
		snprintf(shader->constants, sizeof(shader->constants), "%.700s/%s", directory, value);
	return true;
}

/* The last one counts, by the order of the files' names. */
static bool find_in(const char *directory, const char *section, texture_shader_t *shader)
{
	host_file_info_t info;
	host_dir_t dir;
	char path[2048];
	char best[256];
	bool found = false;

	best[0] = '\0';
	strlcpy(path, directory, sizeof(path));
	if (!host_dir_open(&dir, path, sizeof(path)))
		return false;
	while (host_dir_next(&dir, &info))
	{
		size_t size;
		u8 *text;

		if (info.is_directory || dir.name[0] == '.' || !string_ends_with(dir.name, ".ini") || strcmp(dir.name, best) <= 0)
			continue;
		text = asset_read(path, &size);
		if (text && read_shader((const char *)text, directory, section, shader))
		{
			strlcpy(best, dir.name, sizeof(best));
			found = true;
		}
		asset_free(text);
	}
	host_dir_close(&dir);
	return found;
}

bool texture_shader_find(const char *section, texture_shader_t *shader)
{
	char directory[2048];

	/* The player's go first. The directory was lower case once, which counts on some file systems. */
	if ((psp_directory("SHADERS", directory, sizeof(directory)) && find_in(directory, section, shader)) ||
			(psp_directory("shaders", directory, sizeof(directory)) && find_in(directory, section, shader)) ||
			(asset_path("shaders", directory, sizeof(directory)) && find_in(directory, section, shader)))
		return true;
	ERROR_LOG(LOG_G3D, "There is no texture shader %s", section);
	return false;
}
