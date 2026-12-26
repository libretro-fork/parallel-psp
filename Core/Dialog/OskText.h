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
/* The keys of the on-screen keyboard, and what typing one does to the text: they combine in Japanese and Korean. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"

/* These are in states. */
typedef enum
{
	OSK_KEYBOARD_LATIN_LOWERCASE,
	OSK_KEYBOARD_LATIN_UPPERCASE,
	OSK_KEYBOARD_HIRAGANA,
	OSK_KEYBOARD_KATAKANA,
	OSK_KEYBOARD_KOREAN,
	OSK_KEYBOARD_RUSSIAN_LOWERCASE,
	OSK_KEYBOARD_RUSSIAN_UPPERCASE,
	OSK_KEYBOARD_LATIN_FW_LOWERCASE,
	OSK_KEYBOARD_LATIN_FW_UPPERCASE,
	/* TODO: Something to do native? */
	OSK_KEYBOARD_COUNT
} osk_keyboard_t;

/* The Korean syllable at the end of the text, while more can be added to it */
typedef struct
{
	int level;      /* how many parts it has: an initial, a vowel and a final. 0 for no syllable. */
	int value[3];   /* these, by number */
} osk_syllable_t;

/* What a key does to the text */
typedef struct
{
	bool accepted;  /* false if there is no room, or nothing to combine it with */
	bool replaces;  /* the last character of the text */
	int count;      /* what is added after that */
	u16 text[2];
	osk_syllable_t syllable;
} osk_edit_t;

#ifdef __cplusplus
extern "C" {
#endif

int osk_columns(osk_keyboard_t keyboard);
int osk_rows(osk_keyboard_t keyboard);
/* In UCS-2, 0 where there is no key */
u16 osk_key(osk_keyboard_t keyboard, int row, int column);

/* The key is one of the keyboard's. last is the last of the length characters there are, of max. */
void osk_type(osk_edit_t *edit, osk_keyboard_t keyboard, u16 key, u16 last, size_t length, size_t max, const osk_syllable_t *syllable);
/* After the last character is removed: what is left of the syllable, which goes back to the end of the text, or 0. */
u16 osk_remove_part(osk_syllable_t *syllable);
/* One out of a state: none if it can't be. */
void osk_check_syllable(osk_syllable_t *syllable);

#ifdef __cplusplus
}
#endif
