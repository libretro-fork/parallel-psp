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


#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <retro_atomic.h>
#include <string/stdstring.h>

#include "Common/CommonTypes.h"
#include "Common/Data/Format/IniRead.h"
#include "Common/Data/Text/Translate.h"
#include "Common/File/VFS/AssetC.h"
#include "Common/LogC.h"
#include "Common/System/OSD.h"

/* Those that the core uses, of the many in the files */
enum
{
	DIALOG,
	ERRORS,
	GRAPHICS,
	NETWORKING,
	SCREEN,
	SYSTEM,
	CATEGORIES
};

static const char *const category_names[CATEGORIES] = { "Dialog", "Error", "Graphics", "Networking", "Screen", "System" };

typedef struct
{
	const char *key;
	const char *text;
} entry_t;

/* One language: the entries are behind it, sorted, and their strings behind those. Any thread may read one while
 * another is loaded, so it never changes and is kept. */
typedef struct language
{
	struct language *before;
	char name[16];
	const entry_t *entries[CATEGORIES + 1];
} language_t;

static retro_atomic_ptr_t current; /* language_t, NULL at first */

static int find_category(const char *name)
{
	int i;

	for (i = 0; i < CATEGORIES; i++)
		if (string_is_equal(category_names[i], name))
			return i;
	return -1;
}

/* Those of the same key stay in the file's order: the strings are. */
static int compare(const void *a, const void *b)
{
	const entry_t *one   = (const entry_t *)a;
	const entry_t *other = (const entry_t *)b;
	const int order      = strcmp(one->key, other->key);

	return order ? order : (one->key > other->key) - (one->key < other->key);
}

/* With "\n" as a new line. The end of it. */
static char *copy_text(char *out, const char *text)
{
	for (; *text; text++)
	{
		if (text[0] == '\\' && text[1] == 'n')
		{
			*out++ = '\n';
			text++;
		}
		else
			*out++ = *text;
	}
	*out++ = '\0';
	return out;
}

static language_t *parse(const char *ini_text)
{
	ini_reader_t *ini = (ini_reader_t *)malloc(sizeof(*ini));
	int counts[CATEGORIES];
	entry_t *next[CATEGORIES];
	language_t *language = NULL;
	size_t strings       = 0;
	size_t total         = 0;
	entry_t *entries;
	char *out;
	int i;

	if (!ini)
		return NULL;
	memset(counts, 0, sizeof(counts));
	ini_start(ini, ini_text);
	while (ini_next(ini))
	{
		const int category = find_category(ini->section);

		if (category < 0)
			continue;
		counts[category]++;
		total++;
		strings += strlen(ini->key) + strlen(ini->value) + 2;
	}

	language = (language_t *)malloc(sizeof(*language) + total * sizeof(entry_t) + strings);
	if (language)
	{
		entries = (entry_t *)(language + 1);
		out     = (char *)(entries + total);
		for (i = 0; i < CATEGORIES; i++)
		{
			language->entries[i] = next[i] = entries;
			entries += counts[i];
		}
		language->entries[CATEGORIES] = entries;

		ini_start(ini, ini_text);
		while (ini_next(ini))
		{
			const int category = find_category(ini->section);

			if (category < 0)
				continue;
			next[category]->key = out;
			out += strlcpy(out, ini->key, sizeof(ini->key)) + 1;
			next[category]->text = out;
			out = copy_text(out, ini->value);
			next[category]++;
		}
		for (i = 0; i < CATEGORIES; i++)
			qsort((void *)language->entries[i], (size_t)counts[i], sizeof(entry_t), compare);
	}
	free(ini);
	return language;
}

void translate_load(const char *name)
{
	language_t *before = (language_t *)retro_atomic_load_acquire_ptr(&current);
	language_t *language;
	char path[64];
	size_t size;
	u8 *text;

	if (before && string_is_equal(before->name, name))
		return;
	snprintf(path, sizeof(path), "lang/%s.ini", name);
	text = asset_read(path, &size);
	if (!text)
		return;
	language = parse((const char *)text);
	asset_free(text);
	if (!language)
		return;
	strlcpy(language->name, name, sizeof(language->name));
	language->before = before;
	retro_atomic_store_release_ptr(&current, language);
}

void translate_unload(void)
{
	language_t *language = (language_t *)retro_atomic_load_acquire_ptr(&current);

	retro_atomic_store_release_ptr(&current, NULL);
	while (language)
	{
		language_t *before = language->before;

		free(language);
		language = before;
	}
}

static const char *translate(int category, const char *name, const char *text)
{
	const language_t *language = (const language_t *)retro_atomic_load_acquire_ptr(&current);

	if (language)
	{
		const entry_t *first = language->entries[category];
		size_t count         = (size_t)(language->entries[category + 1] - first);

		/* The first with that key */
		while (count)
		{
			const size_t half = count / 2;

			if (strcmp(first[half].key, name) < 0)
			{
				first += half + 1;
				count -= half + 1;
			}
			else
				count = half;
		}
		if (first < language->entries[category + 1] && string_is_equal(first->key, name))
			return first->text;
	}
	return text ? text : name;
}

const char *translate_error(const char *text)
{
	return translate(ERRORS, text, NULL);
}

const char *translate_error_named(const char *name, const char *text)
{
	return translate(ERRORS, name, text);
}

const char *translate_dialog(const char *name, const char *text)
{
	return translate(DIALOG, name, text);
}

const char *translate_system(const char *text)
{
	return translate(SYSTEM, text, NULL);
}

const char *translate_graphics(const char *name, const char *text)
{
	return translate(GRAPHICS, name, text);
}

const char *translate_screen(const char *name, const char *text)
{
	return translate(SCREEN, name, text);
}

void osd_message_translated(const char *text, const char *detail)
{
	osd_message(translate(NETWORKING, text, NULL), detail);
}
