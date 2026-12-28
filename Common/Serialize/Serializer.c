/* Copyright (C) 2003 Dolphin Project.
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
 * Official SVN repository and contact information can be found at
 * http://code.google.com/p/dolphin-emu/ */

#include <retro_posix_source.h>

#include <stdint.h>
#include <string.h>

#include "Common/LogC.h"
#include "Common/Serialize/Serializer.h"

#define SECTION_MARKER 0x42
#define TIME_MARKER    0x13376D74

void state_read(PointerWrap *p, const void *data, size_t size)
{
	memset(p, 0, sizeof(*p));
	p->at = p->start = (u8 *)data;
	p->end = p->start + size;
	p->mode = STATE_READ;
}

void state_write(PointerWrap *p, void *data, size_t size)
{
	state_read(p, data, size);
	p->mode = STATE_WRITE;
}

void state_measure(PointerWrap *p)
{
	memset(p, 0, sizeof(*p));
	p->mode = STATE_MEASURE;
}

size_t state_offset(const PointerWrap *p)
{
	return (size_t)((uintptr_t)p->at - (uintptr_t)p->start);
}

size_t state_remaining(const PointerWrap *p)
{
	return p->mode == STATE_MEASURE ? ~(size_t)0 : (size_t)(p->end - p->at);
}

void state_fail(PointerWrap *p)
{
	if (!p->failed)
		WARN_LOG(LOG_SaveState, "Savestate failure in section '%s'", p->section ? p->section : "(none)");
	p->failed = true;
}

bool state_failed(const PointerWrap *p)
{
	return p->failed;
}

bool state_loading(const PointerWrap *p)
{
	return p->mode == STATE_READ && !p->failed;
}

bool state_writing(const PointerWrap *p)
{
	return p->mode == STATE_WRITE && !p->failed;
}

/* Goes past the next size bytes. False if they aren't there. */
static bool advance(PointerWrap *p, size_t size)
{
	if (p->failed)
		return false;
	if (p->mode == STATE_MEASURE)
		p->at = (u8 *)((uintptr_t)p->at + size);
	else if (size > state_remaining(p))
	{
		state_fail(p);
		return false;
	}
	else
		p->at += size;
	return true;
}

void state_do(PointerWrap *p, void *data, size_t size)
{
	/* An empty list can have no memory. */
	if (size == 0 || !advance(p, size))
		return;
	if (p->mode == STATE_READ)
		memcpy(data, p->at - size, size);
	else if (p->mode == STATE_WRITE)
		memcpy(p->at - size, data, size);
}

void state_skip(PointerWrap *p, size_t size)
{
	advance(p, size);
}

u8 *state_lend(PointerWrap *p, size_t size)
{
	return advance(p, size) && p->mode != STATE_MEASURE ? p->at - size : NULL;
}

/* When it is read, whether it was there. It is only passed if it was. */
static bool expect(PointerWrap *p, const void *data, size_t size)
{
	if (p->mode == STATE_READ && !p->failed)
	{
		if (size > state_remaining(p))
		{
			state_fail(p);
			return false;
		}
		if (memcmp(p->at, data, size))
			return false;
		p->at += size;
		return true;
	}
	state_do(p, (void *)data, size);
	return true;
}

static void end_marker(PointerWrap *p, const char *title)
{
	u32 cookie = SECTION_MARKER;

	STATE_DO(p, cookie);
	if (!p->failed && cookie != SECTION_MARKER)
	{
		ERROR_LOG(LOG_SaveState, "After \"%s\", found %u (0x%X) instead of the marker. Aborting savestate load...", title, cookie, cookie);
		state_fail(p);
	}
}

int state_section(PointerWrap *p, const char *title, int min_ver, int ver)
{
	const int first = 1;
	char marker[16];
	size_t length = strlen(title);
	int found = ver;

	if (p->failed)
		return 0;
	p->section = title;
	/* Cut off, without a NUL then */
	if (length > sizeof(marker))
		length = sizeof(marker);
	memset(marker, 0, sizeof(marker));
	memcpy(marker, title, length);

	if (expect(p, marker, sizeof(marker)))
		STATE_DO(p, found);
	/* The first ones had no names. */
	else if (ver == 1 && expect(p, &first, sizeof(first)))
		end_marker(p, title);
	else
		found = 0;

	if (p->failed)
		return 0;
	if (found < min_ver || found > ver)
	{
		WARN_LOG(LOG_SaveState, "Savestate failure: wrong version %d found for section '%s'", found, title);
		state_fail(p);
		return 0;
	}
	return found > 0 ? found : 0;
}

void state_section_end(PointerWrap *p, const char *title)
{
	end_marker(p, title);
}

int state_count(PointerWrap *p, int count, size_t elem_size)
{
	STATE_DO(p, count);
	if (p->mode != STATE_READ)
		return count;
	if (p->failed || count < 0 || (size_t)count > state_remaining(p) / elem_size)
	{
		state_fail(p);
		return 0;
	}
	return count;
}

void state_string(PointerWrap *p, char *text, size_t size)
{
	/* What is in text is nothing yet when it's loaded. */
	const int length = state_count(p, p->mode == STATE_READ ? 0 : (int)strlen(text) + 1, 1);
	int kept;

	if (p->mode != STATE_READ)
	{
		state_do(p, text, length);
		return;
	}
	kept = length < (int)size ? length : (int)size;
	text[0] = 0;
	state_do(p, text, kept);
	state_skip(p, length - kept);
	text[size - 1] = 0;
}

void state_time(PointerWrap *p, struct tm *t)
{
	const int marker = TIME_MARKER;
	int parts[9];

	/* Old ones have the platform's own, which can have more in it than these. The first of it
	 * is a second then, which the marker can't be. */
	if (!expect(p, &marker, sizeof(marker)))
	{
		state_do(p, t, sizeof(*t));
		return;
	}
	parts[0] = t->tm_sec;
	parts[1] = t->tm_min;
	parts[2] = t->tm_hour;
	parts[3] = t->tm_mday;
	parts[4] = t->tm_mon;
	parts[5] = t->tm_year;
	parts[6] = t->tm_wday;
	parts[7] = t->tm_yday;
	parts[8] = t->tm_isdst;
	STATE_DO(p, parts);
	if (!state_loading(p))
		return;
	memset(t, 0, sizeof(*t));
	t->tm_sec = parts[0];
	t->tm_min = parts[1];
	t->tm_hour = parts[2];
	t->tm_mday = parts[3];
	t->tm_mon = parts[4];
	t->tm_year = parts[5];
	t->tm_wday = parts[6];
	t->tm_yday = parts[7];
	t->tm_isdst = parts[8];
}
