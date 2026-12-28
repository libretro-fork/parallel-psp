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

#include <string.h>

#include <compat/strl.h>
#include <string/stdstring.h>

#include "Core/Config.h"
#include "Core/Util/PathC.h"

void memstick_set_directory(const char *path)
{
	char *dir = g_Config.memStickDirectory;
	size_t length;

	strlcpy(dir, path, sizeof(g_Config.memStickDirectory));
#ifdef _WIN32
	string_replace_all_chars(dir, '\\', '/');
#endif
	length = strlen(dir);
	if (length > 1 && dir[length - 1] == '/')
		dir[length - 1] = '\0';
}

static bool join(const char *dir, const char *name, char *path, size_t size)
{
	size_t length = strlcpy(path, dir, size);

	if (*name)
	{
		if (!length || dir[length - 1] != '/')
			length = strlcat(path, "/", size);
		length = strlcat(path, name, size);
	}
	return length < size;
}

bool memstick_directory(const char *name, char *path, size_t size)
{
	return join(g_Config.memStickDirectory, name, path, size);
}

bool psp_directory(const char *name, char *path, size_t size)
{
	const char *last = strrchr(g_Config.memStickDirectory, '/');

	/* The player can have chosen the PSP directory itself. */
	last = last ? last + 1 : g_Config.memStickDirectory;
	if (string_is_equal_noncase(last, "PSP"))
		return memstick_directory(name, path, size);
	return memstick_directory("PSP", path, size) && (!*name || (strlcat(path, "/", size) < size && strlcat(path, name, size) < size));
}
