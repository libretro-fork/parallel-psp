/* Copyright (c) 2020- PPSSPP Project.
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
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "Common/Data/Format/IniRead.h"
#include "Common/File/HostFile.h"
#include "Common/LogC.h"
#include "Core/ConfigC.h"
#include "Core/HLE/Plugins.h"
#include "Core/MemMapC.h"

/* In megabytes. TODO: Why this specific limit? */
#define MAX_MEMORY 93

/* For a path of the host's */
#define PATH_SIZE 3072

static plugin_t *plugins;
static int plugin_count;
/* In states, but nothing uses it. */
static bool any_enabled;

/* The text of a file in a plugin's directory, to be freed, or NULL. root is that of all plugins, with
 * PATH_SIZE bytes, and left as it was. */
static char *read_ini(char *root, const char *dir, const char *file)
{
	const size_t length = strlen(root);
	void *text          = NULL;
	int64_t size;

	snprintf(root + length, PATH_SIZE - length, "/%s/%s", dir, file);
	if (!filestream_read_file(root, &text, &size))
	{
		ERROR_LOG(LOG_System, "Failed to load plugin ini: %s", root);
		text = NULL;
	}
	root[length] = '\0';
	return (char *)text;
}

static void add_plugin(const char *text, const char *dir)
{
	const u32 version = ini_get_int(text, "options", "version");
	u32 memory        = ini_get_int(text, "options", "memory");
	char type[16];
	char file[128];
	plugin_t *more;

	if (memory > MAX_MEMORY)
	{
		ERROR_LOG(LOG_System, "Plugin memory too high, using %d MB", MAX_MEMORY);
		memory = MAX_MEMORY;
	}
	if (!version)
	{
		ERROR_LOG(LOG_System, "Plugin without version ignored: %s", dir);
		return;
	}
	if (memory << 20 > g_MemorySize)
	{
		g_MemorySize = memory << 20;
		any_enabled  = true;
	}

	if (!ini_get(text, "options", "filename", file, sizeof(file)))
		return;
	if (!ini_get(text, "options", "type", type, sizeof(type)) || strcmp(type, "prx"))
	{
		ERROR_LOG(LOG_System, "Plugin without valid type: %s", dir);
		return;
	}
	if (!(more = (plugin_t *)realloc(plugins, (plugin_count + 1) * sizeof(*more))))
		return;
	plugins = more;
	more   += plugin_count++;
	if (!ini_get(text, "options", "name", more->name, sizeof(more->name)))
		strlcpy(more->name, file, sizeof(more->name));
	snprintf(more->path, sizeof(more->path), "ms0:/PSP/PLUGINS/%s/%s", dir, file);
	any_enabled = true;
}

/* Which file has the options for a game: the text says "true" if it's this one, or the name of another.
 * False without one. */
static bool get_ini_for(const char *text, const char *game, char *file, size_t size)
{
	ini_get(text, "games", game, file, size);
	if (string_is_equal_noncase(file, "true"))
		strlcpy(file, "plugin.ini", size);
	return *file != '\0';
}

static void read_plugin(char *root, const char *dir, const char *game, const char *language)
{
	char files[2][128];
	char others[2][128];
	int count = 0, other_count = 0;
	char *text = read_ini(root, dir, "plugin.ini");
	int i, j;

	if (!text)
		return;
	if (get_ini_for(text, game, files[0], sizeof(files[0])))
		count++;
	if (count && string_is_equal_noncase(files[0], "false"))
	{
		free(text);
		return;
	}
	if (get_ini_for(text, "ALL", files[count], sizeof(files[0])) && !(count && !strcmp(files[0], files[1])))
		count++;
	free(text);

	/* By name */
	if (count == 2 && strcmp(files[0], files[1]) > 0)
	{
		char swap[sizeof(files[0])];

		memcpy(swap, files[0], sizeof(swap));
		memcpy(files[0], files[1], sizeof(swap));
		memcpy(files[1], swap, sizeof(swap));
	}

	for (i = 0; i < count; i++)
	{
		if (!(text = read_ini(root, dir, files[i])))
			continue;
		add_plugin(text, dir);
		/* There can be one more, for the language. */
		if (ini_get(text, "lang", language, others[other_count], sizeof(others[0])) && *others[other_count])
		{
			bool known = other_count && !strcmp(others[0], others[1]);

			for (j = 0; j < count; j++)
				known = known || !strcmp(files[j], others[other_count]);
			if (!known)
				other_count++;
		}
		free(text);
	}
	for (i = 0; i < other_count; i++)
	{
		/* These are by name too. */
		const int at = other_count == 2 && strcmp(others[0], others[1]) > 0 ? 1 - i : i;

		if (!(text = read_ini(root, dir, others[at])))
			continue;
		add_plugin(text, dir);
		free(text);
	}
}

static int compare_names(const void *a, const void *b)
{
	return strcasecmp(*(const char *const *)a, *(const char *const *)b);
}

void plugins_init(void)
{
	char root[PATH_SIZE];
	char game[32];
	host_dir_t dir;
	host_file_info_t info;
	char **names = NULL;
	int count    = 0;
	int i;

	free(plugins);
	plugins      = NULL;
	plugin_count = 0;
	if (!config_load_plugins() || !config_plugins_dir(root, sizeof(root)))
		return;

	if (!host_dir_open(&dir, root, sizeof(root)))
		return;
	while (host_dir_next(&dir, &info))
	{
		const size_t length = strlen(root);
		bool has_ini;
		char **more;
		char *name;

		if (!info.is_directory || *dir.name == '.')
			continue;
		strlcpy(root + length, "/plugin.ini", sizeof(root) - length);
		has_ini      = host_file_info(root, &info);
		root[length] = '\0';
		if (!has_ini)
			continue;
		if (!(more = (char **)realloc(names, (count + 1) * sizeof(*more))))
			break;
		names = more;
		if (!(name = strdup(dir.name)))
			break;
		names[count++] = name;
	}
	host_dir_close(&dir);
	if (!count)
	{
		free(names);
		return;
	}
	qsort(names, count, sizeof(*names), compare_names);

	psp_disc_id(game, sizeof(game));
	for (i = 0; i < count; i++)
	{
		read_plugin(root, names[i], game, config_language_code());
		free(names[i]);
	}
	free(names);
}

void plugins_shutdown(void)
{
	free(plugins);
	plugins      = NULL;
	plugin_count = 0;
	any_enabled  = false;
}

void plugins_do_state(PointerWrap *p)
{
	/* 0 is an older one without it. */
	if (!state_section(p, "Plugins", 0, 1))
		return;
	STATE_DO(p, any_enabled);
	state_section_end(p, "Plugins");
}

const plugin_t *plugins_next(const plugin_t *plugin)
{
	const int i = plugin ? (int)(plugin - plugins) + 1 : 0;

	if (i >= plugin_count)
		return NULL;
	if (!config_enable_plugins())
	{
		WARN_LOG(LOG_System, "Plugins are disabled, ignoring %d of them", plugin_count);
		return NULL;
	}
	return &plugins[i];
}
