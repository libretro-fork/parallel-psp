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

/* Save states. The same code reads, writes and measures one, in sections that have a version:
 *
 *	void __ExampleDoState(PointerWrap *p) {
 *		int ver = state_section(p, "sceExample", 1, 2);
 *		if (!ver)
 *			return;
 *		STATE_DO(p, counter);
 *		if (ver >= 2)
 *			STATE_DO(p, table);
 *		state_section_end(p, "sceExample");
 *	}
 */

#pragma once

#include <stddef.h>
#include <time.h>
#include <boolean.h>

#include "Common/CommonTypes.h"

typedef enum state_mode
{
	STATE_READ,
	STATE_WRITE,
	STATE_MEASURE
} state_mode_t;

typedef struct PointerWrap
{
	/* Where it is now. NULL and up while it is only measured */
	u8 *at;
	u8 *start;
	u8 *end;
	state_mode_t mode;
	/* It can't be used: nothing is read or written from there on. */
	bool failed;
	const char *section;  /* the last one that was begun, which is where it failed */
} PointerWrap;

#ifdef __cplusplus
extern "C" {
#endif

/* These begin one. Writing more than size bytes makes it fail. */
void state_read(PointerWrap *p, const void *data, size_t size);
void state_write(PointerWrap *p, void *data, size_t size);
void state_measure(PointerWrap *p);
/* How much there is of it so far */
size_t state_offset(const PointerWrap *p);

/* The version of the section, or 0 if it isn't there or older than min_ver. */
int state_section(PointerWrap *p, const char *title, int min_ver, int ver);
void state_section_end(PointerWrap *p, const char *title);

/* Reads, writes or measures size bytes as they are. */
void state_do(PointerWrap *p, void *data, size_t size);
#define STATE_DO(p, var) state_do(p, &(var), sizeof(var))

/* The number of elements that follow, of at least elem_size bytes each: reads, writes or measures
 * it. 0, and the state is refused, if the rest of it is too short for them. */
int state_count(PointerWrap *p, int count, size_t elem_size);
/* Text, with its length in front. What does not fit is dropped when it is read. */
void state_string(PointerWrap *p, char *text, size_t size);
/* The parts of it that every platform has. */
void state_time(PointerWrap *p, struct tm *t);
/* Leaves out what is in a state that is loaded, and nothing uses anymore. */
void state_skip(PointerWrap *p, size_t size);
/* The next size bytes of the state itself, to read or to write them there. NULL if it is only measured,
 * or can't be used. */
u8 *state_lend(PointerWrap *p, size_t size);
/* How much is left of the one being loaded. */
size_t state_remaining(const PointerWrap *p);
/* The state can't be used. */
void state_fail(PointerWrap *p);
bool state_failed(const PointerWrap *p);

/* True while a state is being loaded. */
bool state_loading(const PointerWrap *p);
/* True while one is written, and not when it is only measured. */
bool state_writing(const PointerWrap *p);

#ifdef __cplusplus
}
#endif
