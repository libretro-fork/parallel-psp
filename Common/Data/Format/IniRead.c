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

#include <stdlib.h>
#include <string.h>

#include <string/stdstring.h>

#include "Common/Data/Format/IniRead.h"

typedef struct
{
	const char *at;
	const char *end;
} part_t;

static bool is_space(char c)
{
	return c == ' ' || (c >= '\t' && c <= '\r');
}

static part_t strip(const char *at, const char *end)
{
	part_t part;

	while (at < end && is_space(*at))
		at++;
	while (end > at && is_space(end[-1]))
		end--;
	part.at  = at;
	part.end = end;
	return part;
}

/* Copies it with "\#" as "#", and returns its length. */
static size_t unescape(part_t from, char *out, size_t size)
{
	size_t length = 0;

	for (; from.at < from.end; from.at++)
	{
		if (*from.at == '\\' && from.at + 1 < from.end && from.at[1] == '#')
			from.at++;
		if (length + 1 < size)
			out[length++] = *from.at;
	}
	out[length] = '\0';
	return length;
}

/* The first of the two that is not escaped, or end. */
static const char *find(const char *at, const char *end, char a, char b)
{
	const char *start = at;

	for (; at < end; at++)
		if (*at == a || *at == b)
		{
			if (*at != '#' || at == start || at[-1] != '\\')
				return at;
		}
	return end;
}

bool ini_get(const char *text, const char *section, const char *key, char *out, size_t size)
{
	bool in_section = !*section;
	const char *next;

	*out = '\0';
	for (; *text; text = next)
	{
		const char *end = text + strcspn(text, "\n");
		const char *equals;
		part_t part;
		char name[128];

		next = *end ? end + 1 : end;
		/* The byte order mark */
		if (!strncmp(text, "\xEF\xBB\xBF", 3))
			text += 3;

		if (*text == '[' && (equals = (const char *)memchr(text, ']', end - text)))
		{
			if (in_section)
				return false;
			part.at  = text + 1;
			part.end = equals;
			unescape(part, name, sizeof(name));
			in_section = string_is_equal_noncase(name, section);
			continue;
		}
		if (!in_section)
			continue;

		part = strip(text, end);
		if (part.end - part.at < 2 || *part.at == ';' || *part.at == '#')
			continue;
		equals = find(part.at, part.end, '=', '#');
		if (equals == part.end || equals == part.at || *equals != '=')
			continue;
		unescape(strip(part.at, equals), name, sizeof(name));
		if (!string_is_equal_noncase(name, key))
			continue;

		/* There can be a comment, unless it's all in quotes. */
		part = strip(equals + 1, part.end);
		if (part.end - part.at < 2 || *part.at != '"' || part.end[-1] != '"')
			part = strip(part.at, find(part.at, part.end, '#', '#'));
		if (part.end - part.at >= 2 && *part.at == '"' && part.end[-1] == '"')
		{
			part.at++;
			part.end--;
		}
		unescape(part, out, size);
		return true;
	}
	return false;
}

int ini_get_int(const char *text, const char *section, const char *key)
{
	char value[32];

	return ini_get(text, section, key, value, sizeof(value)) ? (int)strtoul(value, NULL, 0) : 0;
}
