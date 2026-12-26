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

#include <compat/strl.h>

#include "Common/Data/Format/JsonRead.h"

void json_skip(rjson_t *json, enum rjson_type type)
{
	const unsigned depth = rjson_get_context_depth(json);

	if (type != RJSON_OBJECT && type != RJSON_ARRAY)
		return;
	do
		type = rjson_next(json);
	while (type != RJSON_ERROR && type != RJSON_DONE && rjson_get_context_depth(json) >= depth);
}

void json_text(rjson_t *json, char *out, size_t size)
{
	const enum rjson_type type = rjson_next(json);

	if (type == RJSON_STRING)
		strlcpy(out, rjson_get_string(json, NULL), size);
	else
		json_skip(json, type);
}
