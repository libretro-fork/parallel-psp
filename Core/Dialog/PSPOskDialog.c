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
#include <math.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/Data/Encoding/Utf8Char.h"
#include "Common/Data/Text/Translate.h"
#include "Common/LogOnce.h"
#include "Core/Dialog/OskText.h"
#include "Core/Dialog/PSPDialog.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/HW/Display.h"
#include "Core/MemMapC.h"

/* These are rough, it seems to take a long time to init, and probably depends on threads.
 * TODO: This takes like 700ms on a PSP but that's annoyingly long. */
#define INIT_DELAY_US     300000
#define SHUTDOWN_DELAY_US 40000

/* Input types (these are limited by initial choice of language) */
enum
{
	INPUT_LATIN_DIGIT            = 0x00000001,
	INPUT_LATIN_SYMBOL           = 0x00000002,
	INPUT_LATIN_LOWERCASE        = 0x00000004,
	INPUT_LATIN_UPPERCASE        = 0x00000008,
	INPUT_JAPANESE_DIGIT         = 0x00000100,
	INPUT_JAPANESE_SYMBOL        = 0x00000200,
	INPUT_JAPANESE_LOWERCASE     = 0x00000400,
	INPUT_JAPANESE_UPPERCASE     = 0x00000800,
	INPUT_JAPANESE_HIRAGANA      = 0x00001000,
	INPUT_JAPANESE_HALF_KATAKANA = 0x00002000,
	INPUT_JAPANESE_KATAKANA      = 0x00004000,
	INPUT_JAPANESE_KANJI         = 0x00008000,
	INPUT_RUSSIAN_LOWERCASE      = 0x00010000,
	INPUT_RUSSIAN_UPPERCASE      = 0x00020000,
	INPUT_KOREAN                 = 0x00040000,
	INPUT_URL                    = 0x00080000
};

/* The result of a field */
enum
{
	RESULT_UNCHANGED = 0,
	RESULT_CANCELLED = 1,
	RESULT_CHANGED   = 2
};

/* What there is to fill in. Strings are UCS-2. */
typedef struct
{
	s32 unk_00;       /* 0 */
	s32 unk_04;       /* 0 */
	s32 language;     /* 0 for the default, 1 to 10 for Japanese, English, French, Spanish, German, Italian, Dutch, Portuguese,
	                   * Russian and Korean */
	s32 unk_12;       /* 0 */
	s32 input_type;   /* INPUT_*: these are selectable by pressing SELECT */
	s32 lines;
	s32 unk_24;       /* 0 */
	u32 desc;         /* Description text */
	u32 in_text;      /* Initial text */
	u32 out_length;   /* of the output text, including the terminator */
	u32 out_text;
	s32 result;       /* RESULT_* */
	u32 out_limit;    /* Number of characters to allow, not including terminator (if less than out_length - 1.) */
} osk_field_t;

typedef struct
{
	pspUtilityDialogCommon common;
	s32 field_count;
	u32 fields;       /* osk_field_t, as many of them */
	s32 state;
	s32 unk_60;       /* Maybe just padding? */
} osk_request_t;

/* These are in states. */
typedef enum
{
	OSK_LANGUAGE_ENGLISH,     /* half-width */
	OSK_LANGUAGE_JAPANESE,
	OSK_LANGUAGE_KOREAN,
	OSK_LANGUAGE_RUSSIAN,
	OSK_LANGUAGE_ENGLISH_FW,  /* full-width (mostly used in Japanese games) */
	OSK_LANGUAGE_COUNT
} osk_language_t;

static const char *const language_codes[OSK_LANGUAGE_COUNT] = { "en_US", "ja_JP", "ko_KR", "ru_RU", NULL };

/* Lower case, and what the shift gives. Korean only has one case. */
static const osk_keyboard_t keyboards[OSK_LANGUAGE_COUNT][2] =
{
	{ OSK_KEYBOARD_LATIN_LOWERCASE,    OSK_KEYBOARD_LATIN_UPPERCASE },
	{ OSK_KEYBOARD_HIRAGANA,           OSK_KEYBOARD_KATAKANA },
	{ OSK_KEYBOARD_KOREAN,             OSK_KEYBOARD_KOREAN },
	{ OSK_KEYBOARD_RUSSIAN_LOWERCASE,  OSK_KEYBOARD_RUSSIAN_UPPERCASE },
	{ OSK_KEYBOARD_LATIN_FW_LOWERCASE, OSK_KEYBOARD_LATIN_FW_UPPERCASE }
};

/* This isn't a complete representation of these flags, it just helps ensure we show the right keyboards. */
static const u32 allowed_inputs[OSK_KEYBOARD_COUNT] =
{
	INPUT_LATIN_LOWERCASE | INPUT_LATIN_UPPERCASE | INPUT_LATIN_SYMBOL | INPUT_LATIN_DIGIT,
	INPUT_LATIN_LOWERCASE | INPUT_LATIN_UPPERCASE | INPUT_LATIN_SYMBOL,
	INPUT_JAPANESE_HIRAGANA,
	INPUT_JAPANESE_KATAKANA | INPUT_JAPANESE_HALF_KATAKANA,
	INPUT_KOREAN,
	INPUT_RUSSIAN_LOWERCASE | INPUT_RUSSIAN_UPPERCASE,
	INPUT_RUSSIAN_LOWERCASE | INPUT_RUSSIAN_UPPERCASE,
	INPUT_JAPANESE_LOWERCASE | INPUT_JAPANESE_UPPERCASE | INPUT_JAPANESE_SYMBOL | INPUT_JAPANESE_DIGIT,
	INPUT_JAPANESE_LOWERCASE | INPUT_JAPANESE_UPPERCASE | INPUT_JAPANESE_SYMBOL
};
static const u32 default_inputs[OSK_KEYBOARD_COUNT] =
{
	INPUT_LATIN_LOWERCASE | INPUT_LATIN_SYMBOL | INPUT_LATIN_DIGIT,
	INPUT_LATIN_UPPERCASE | INPUT_LATIN_SYMBOL,
	INPUT_JAPANESE_HIRAGANA,
	INPUT_JAPANESE_KATAKANA | INPUT_JAPANESE_HALF_KATAKANA,
	INPUT_KOREAN,
	INPUT_RUSSIAN_LOWERCASE,
	INPUT_RUSSIAN_UPPERCASE,
	INPUT_JAPANESE_LOWERCASE | INPUT_JAPANESE_SYMBOL | INPUT_JAPANESE_DIGIT,
	INPUT_JAPANESE_UPPERCASE | INPUT_JAPANESE_SYMBOL
};

/* With the terminator */
#define MAX_TEXT 2048

static u32 request_ptr;
static u32 input_type;       /* of the field, as of this update */
static u32 max_length;       /* that it allows */
static char desc[MAX_TEXT];  /* in UTF-8 */
static u16 text[MAX_TEXT];
static u32 length;
static osk_syllable_t syllable;

static osk_keyboard_t keyboard;
static osk_language_t language;
static int selected;         /* the key */

/* How long they are held: confirm, cancel, up, down, left and right */
static int held[6];

static osk_request_t *get_request(void)
{
	return GUEST_PTR(osk_request_t, request_ptr);
}

static osk_field_t *get_field(void)
{
	const osk_request_t *request = get_request();

	return request ? GUEST_PTR(osk_field_t, request->fields) : NULL;
}

static pspUtilityDialogCommon *osk_common(void)
{
	osk_request_t *request = get_request();

	return request ? &request->common : NULL;
}

static void osk_reset(void)
{
	request_ptr = 0;
	desc[0]     = '\0';
	text[0]     = 0;
	length      = 0;
	keyboard    = OSK_KEYBOARD_LATIN_LOWERCASE;
	language    = OSK_LANGUAGE_ENGLISH;
	selected    = 0;
	memset(&syllable, 0, sizeof(syllable));
	memset(held, 0, sizeof(held));
}

/* Starts at the one there is, and moves on to the first that the field allows. 0 as the direction is for the first
 * keyboard. */
static void find_keyboard(int direction, osk_language_t *lang, osk_keyboard_t *board)
{
	const osk_language_t first_lang  = *lang;
	const osk_keyboard_t first_board = *board;
	const u32 *inputs                = direction == 0 ? default_inputs : allowed_inputs;
	int tries                        = OSK_LANGUAGE_COUNT * 2;

	if (input_type == 0)
		return;
	if (direction == 0)
		direction = 1;

	/* TODO: Limit by allowed keyboards properly... this is just an approximation. */
	while (!(input_type & inputs[*board]) && tries > 0)
	{
		if ((--tries % 2) == 0)
		{
			*lang  = (osk_language_t)((OSK_LANGUAGE_COUNT + (int)*lang + direction) % OSK_LANGUAGE_COUNT);
			*board = keyboards[*lang][0];
		}
		else
			*board = keyboards[*lang][1];
	}

	if (tries == 0)
	{
		/* In case of error, let's just fall back to allowing all. */
		*lang  = first_lang;
		*board = first_board;
	}
}

/* The one before or after the language that is selected */
static osk_language_t next_language(int direction, osk_keyboard_t *board)
{
	osk_language_t lang = (osk_language_t)((OSK_LANGUAGE_COUNT + (int)language + direction) % OSK_LANGUAGE_COUNT);

	*board = keyboards[lang][0];
	find_keyboard(direction, &lang, board);
	return lang;
}

static osk_keyboard_t shifted_keyboard(void)
{
	return keyboards[language][keyboard == keyboards[language][1] ? 0 : 1];
}

static bool can_shift(void)
{
	return input_type == 0 || (input_type & allowed_inputs[shifted_keyboard()]) != 0;
}

/* Keeps the selection where it is, if there is a key. */
static void set_keyboard(osk_keyboard_t board)
{
	const int row    = selected / osk_columns(keyboard);
	const int column = selected % osk_columns(keyboard);

	keyboard = board;
	selected = MIN(row, osk_rows(board) - 1) * osk_columns(board) + MIN(column, osk_columns(board) - 1);
}

static void read_field(const osk_field_t *field)
{
	input_type = field->input_type;
	max_length = 0;
	if (field->out_length != 0)
	{
		max_length = field->out_length - 1;
		if (field->out_limit != 0 && field->out_limit < max_length)
			max_length = field->out_limit;
		max_length = MIN(max_length, MAX_TEXT - 1);
	}
}

/* Returns the length of what there is. */
static u32 read_text(u32 address, u16 *out)
{
	u32 i = 0;

	for (; i < MAX_TEXT - 1 && IsValidRange(address + i * 2, 2); i++)
	{
		out[i] = ReadUnchecked_U16(address + i * 2);
		if (out[i] == 0)
			break;
	}
	out[i] = 0;
	return i;
}

/* What doesn't fit is left out. */
static void read_desc(u32 address)
{
	size_t used = 0;

	for (; IsValidRange(address, 2); address += 2)
	{
		char utf8[4];
		const u16 ch   = ReadUnchecked_U16(address);
		const int size = u8_wc_toutf8(utf8, ch);

		if (ch == 0 || used + size >= sizeof(desc))
			break;
		memcpy(desc + used, utf8, size);
		used += size;
	}
	desc[used] = '\0';
}

static int osk_init(u32 address)
{
	static const u32 sizes[] = { 0x40, 0x44 };
	psp_dialog_t *dialog     = &osk_dialog;
	const osk_request_t *request;
	const osk_field_t *field;
	int error;

	/* Ignore if already running */
	if (dialog_get_status(dialog) != SCE_UTILITY_STATUS_NONE)
	{
		ERROR_LOG(LOG_sceUtility, "sceUtilityOskInitStart: invalid status");
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	}
	error = dialog_check_request(address, sizes, ARRAY_SIZE(sizes));
	if (error < 0)
	{
		ERROR_LOG(LOG_sceUtility, "sceUtilityOskInitStart: bad request at %08x: %08x", address, error);
		return error;
	}

	request_ptr = address;
	request     = get_request();
	field       = get_field();
	/* Seems to crash. */
	if (!field)
	{
		ERROR_LOG(LOG_sceUtility, "sceUtilityOskInitStart: invalid field data (%08x)", request ? request->fields : 0);
		return -1;
	}
	if (request->unk_60 != 0)
		WARN_LOG(LOG_sceUtility, "sceUtilityOskInitStart: unknown param is non-zero (%08x)", request->unk_60);
	if (request->field_count != 1)
		WARN_LOG(LOG_sceUtility, "sceUtilityOskInitStart: unsupported field count %d", request->field_count);

	dialog_start_init(dialog, INIT_DELAY_US);
	read_field(field);
	selected = 0;
	language = OSK_LANGUAGE_ENGLISH;
	keyboard = OSK_KEYBOARD_LATIN_LOWERCASE;
	find_keyboard(0, &language, &keyboard);

	read_desc(field->desc);
	length         = read_text(field->in_text, text);
	syllable.level = 0;

	/* Eat any keys pressed before the dialog inited. */
	dialog_update_buttons(dialog);
	dialog_init_common(dialog);

	dialog_start_fade(dialog, true);
	return 0;
}

static u16 selected_key(void)
{
	return osk_key(keyboard, selected / osk_columns(keyboard), selected % osk_columns(keyboard));
}

static void press_key(osk_edit_t *edit)
{
	osk_type(edit, keyboard, selected_key(), length > 0 ? text[length - 1] : 0, length, max_length, &syllable);
}

/* Only writes the text and its terminator, not the rest of the buffer. */
static void write_output(void)
{
	pspUtilityDialogCommon *common = osk_common();
	osk_field_t *field             = get_field();
	u32 size;

	if (!field)
		return;
	size = MIN(field->out_length, length + 1);
	if (size != 0 && !IsValidRange(field->out_text, size * 2))
		ERROR_LOG_ONCE(oskBadOutput, LOG_sceUtility, "OSK output %08x (%d chars) isn't in memory", field->out_text, size);
	else if (size != 0)
	{
		u8 *out         = GetPointerWriteUnchecked(field->out_text);
		const u32 count = MIN(size, MIN(length, max_length));

		memcpy(out, text, count * 2);
		memset(out + count * 2, 0, (size - count) * 2);
	}

	common->result = 0;
	field->result  = RESULT_CHANGED;
}

static void draw_char(u16 ch, float x, float y, const ppge_style_t *style)
{
	char utf8[5];

	utf8[u8_wc_toutf8(utf8, ch)] = '\0';
	PPGeDrawText(utf8, x, y, style);
}

#define CHAR_WIDTH 12.0f

/* The end of the text, with what the selected key would do to it */
static void draw_text(void)
{
	const psp_dialog_t *dialog = &osk_dialog;
	const u32 limit            = MIN(16, max_length);
	const float left           = (480.0f - (CHAR_WIDTH * limit)) / 2.0f;
	ppge_style_t style;
	osk_edit_t edit;
	u32 kept, total, index, i;

	dialog_text_style(dialog, &style, PPGE_ALIGN_CENTER, 0.5f);
	PPGeDrawText(desc, (480.0f - (0.5f * limit)) / 2.0f, 20, &style);

	press_key(&edit);
	kept  = edit.replaces ? length - 1 : length;
	total = kept + edit.count;
	index = total > limit ? total - limit : 0;
	/* Without the character that comes in and out of view */
	if (total == max_length + 1 && index > 0)
		index--;

	dialog_text_style(dialog, &style, PPGE_ALIGN_HCENTER, 0.5f);
	for (i = 0; i < limit; i++, index++)
	{
		const float x = left + (i * CHAR_WIDTH);
		const u16 ch  = index >= total ? '_' : index < kept ? text[index] : edit.text[index - kept];

		if (index + 1 == total && edit.accepted)
		{
			/* Fade in and out the next character so they know it's not part of the string yet. */
			const float step        = (float)(__DisplayGetNumVblanks() % 40) / 20.0f;
			const u32 alpha         = (u32)((0.5f - ((float)cos((float)(step * 3.14159265358979323846)) / 2.0f)) * 128 + 127);
			ppge_style_t next_style = style;

			next_style.color = dialog_color(dialog, (alpha << 24) | 0x00FFFFFF);
			draw_char(ch, x, 40.0f, &next_style);
			/* Also draw the underline for the same reason. */
			draw_char('_', x, 40.0f, &style);
		}
		else
			draw_char(ch, x, 40.0f, &style);
	}
}

static void draw_keys(void)
{
	const psp_dialog_t *dialog = &osk_dialog;
	const int columns          = osk_columns(keyboard);
	const int rows             = osk_rows(keyboard);
	const float left           = (480.0f - (24.0f * columns)) / 2.0f;
	ppge_style_t style, selected_style;
	int i;

	dialog_text_style(dialog, &style, PPGE_ALIGN_HCENTER, 0.6f);
	selected_style       = style;
	selected_style.color = dialog_color(dialog, 0xFF3060FF);
	for (i = 0; i < rows * columns; i++)
	{
		const float x = left + (25.0f * (i % columns)) + CHAR_WIDTH / 2.0f;
		const float y = 70.0f + (25.0f * (i / columns));

		draw_char(osk_key(keyboard, i / columns, i % columns), x, y, i == selected ? &selected_style : &style);
		if (i == selected)
			draw_char('_', x, y, &style);
	}
}

/* What the other buttons do */
static void draw_guide(void)
{
	const psp_dialog_t *dialog = &osk_dialog;
	const bool circle          = dialog_confirm_button() == CTRL_CIRCLE;
	ppge_style_t action, guide;
	int i;

	dialog_text_style(dialog, &action, PPGE_ALIGN_LEFT, 0.5f);
	dialog_text_style(dialog, &guide, PPGE_ALIGN_LEFT, 0.6f);

	PPGeDrawAtlasImage("I_SQUARE", 365, 222, 16, 16, &guide);
	PPGeDrawText(translate_dialog("Space", NULL), 390, 222, &action);

	PPGeDrawAtlasImage(circle ? "I_CIRCLE" : "I_CROSS", 45, 222, 16, 16, &guide);
	PPGeDrawAtlasImage(circle ? "I_CROSS" : "I_CIRCLE", 45, 247, 16, 16, &guide);
	PPGeDrawText(translate_dialog("Select", NULL), 75, 222, &action);
	PPGeDrawText(translate_dialog("Delete", NULL), 75, 247, &action);

	PPGeDrawText("Start", 135, 220, &guide);
	PPGeDrawText(translate_dialog("Finish", NULL), 185, 222, &action);

	if (language != OSK_LANGUAGE_KOREAN && can_shift())
	{
		PPGeDrawText("Select", 135, 245, &guide);
		PPGeDrawText(translate_dialog("Shift", NULL), 185, 247, &action);
	}

	for (i = 0; i < 2; i++)
	{
		osk_keyboard_t board;
		const osk_language_t lang = next_language(i == 0 ? -1 : 1, &board);
		const char *code          = language_codes[lang];

		if (lang == language)
			continue;
		PPGeDrawText(i == 0 ? "L" : "R", 235, i == 0 ? 220.0f : 245.0f, &guide);
		PPGeDrawText(code ? language_name(code) : "English Full-width", 255, i == 0 ? 222.0f : 247.0f, &action);
	}
}

static bool pressed(int button, int *frames)
{
	return dialog_pressed(&osk_dialog, button) || dialog_held(&osk_dialog, button, frames, 10, 5);
}

static void move_selection(void)
{
	const int columns = osk_columns(keyboard);
	const int rows    = osk_rows(keyboard);
	int row           = selected / columns;
	int column        = selected % columns;

	if (pressed(CTRL_UP, &held[2]))
		row = (row + rows - 1) % rows;
	else if (pressed(CTRL_DOWN, &held[3]))
		row = (row + 1) % rows;
	else if (pressed(CTRL_LEFT, &held[4]))
		column = (column + columns - 1) % columns;
	else if (pressed(CTRL_RIGHT, &held[5]))
		column = (column + 1) % columns;
	selected = row * columns + column;
}

static void edit_text(void)
{
	psp_dialog_t *dialog = &osk_dialog;

	if (pressed(dialog_confirm_button(), &held[0]))
	{
		osk_edit_t edit;
		int i;

		press_key(&edit);
		if (edit.replaces)
			length--;
		for (i = 0; i < edit.count && length < MAX_TEXT - 1; i++)
			text[length++] = edit.text[i];
		syllable = edit.syllable;
	}
	else if (dialog_pressed(dialog, CTRL_SELECT))
	{
		if (can_shift())
			set_keyboard(shifted_keyboard());
	}
	else if (dialog_pressed(dialog, CTRL_RTRIGGER) || dialog_pressed(dialog, CTRL_LTRIGGER))
	{
		osk_keyboard_t board;

		language = next_language(dialog_pressed(dialog, CTRL_RTRIGGER) ? 1 : -1, &board);
		set_keyboard(board);
	}
	else if (pressed(dialog_cancel_button(), &held[1]))
	{
		if (length > 0)
		{
			const u16 left = osk_remove_part(&syllable);

			if (left)
				text[length - 1] = left;
			else
				length--;
		}
	}
	else if (dialog_pressed(dialog, CTRL_START))
		dialog_start_fade(dialog, false);
	else if (dialog_pressed(dialog, CTRL_SQUARE) && length < max_length)
	{
		/* An ideographic one for keyboards that have wide characters */
		text[length++] = language == OSK_LANGUAGE_JAPANESE || language == OSK_LANGUAGE_ENGLISH_FW ? 0x3000 : ' ';
		syllable.level = 0;
	}
	text[length] = 0;
}

static int osk_update(int speed)
{
	psp_dialog_t *dialog = &osk_dialog;
	const osk_field_t *field;

	if (dialog_get_status(dialog) != SCE_UTILITY_STATUS_RUNNING)
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	field = get_field();
	if (field)
		read_field(field);

	dialog_update_buttons(dialog);
	dialog_update_common(dialog);
	dialog_update_fade(dialog, speed);

	dialog_start_draw(dialog);
	PPGeDrawRect(0, 0, 480, 272, dialog_color(dialog, 0x63636363));
	draw_text();
	draw_keys();
	draw_guide();
	PPGeEnd();

	move_selection();
	edit_text();
	write_output();
	return 0;
}

static int osk_shutdown(bool force)
{
	dialog_get_status(&osk_dialog);
	return dialog_finish(&osk_dialog, force, SHUTDOWN_DELAY_US);
}

/* The size of it is in bytes, and it has a terminator. */
static void text_do_state(PointerWrap *p, bool wide)
{
	int size = state_count(p, (int)(length + 1) * 2, 1);

	if (!state_loading(p))
	{
		state_do(p, text, size);
		return;
	}
	length = 0;
	/* The first version had characters of the host's, and nothing that says how large they are. */
	if (!wide && !(size & 1))
	{
		const int kept = MIN(size, (int)sizeof(text));

		state_do(p, text, kept);
		size  -= kept;
		length = kept >= 2 && !state_failed(p) ? kept / 2 - 1 : 0;
	}
	state_skip(p, size);
	text[length] = 0;
}

static void osk_do_state(PointerWrap *p)
{
	psp_dialog_t *dialog = &osk_dialog;
	char unused[1];
	int ver;

	dialog_do_state(p, dialog);
	ver = state_section(p, "PSPOskDialog", 1, 3);
	if (!ver)
		return;
	STATE_DO(p, request_ptr);
	state_string(p, desc, sizeof(desc));
	/* The input and output text of the field when it started */
	unused[0] = '\0';
	state_string(p, unused, sizeof(unused));
	unused[0] = '\0';
	state_string(p, unused, sizeof(unused));
	STATE_DO(p, selected);
	text_do_state(p, ver < 2);
	if (ver >= 3)
	{
		STATE_DO(p, keyboard);
		STATE_DO(p, language);
		STATE_DO(p, syllable.level);
		STATE_DO(p, syllable.value);
	}
	else if (state_loading(p))
	{
		const osk_field_t *field = get_field();

		/* Pick a keyboard the field allows, as for a new request. */
		language       = OSK_LANGUAGE_ENGLISH;
		keyboard       = OSK_KEYBOARD_LATIN_LOWERCASE;
		syllable.level = 0;
		if (field)
		{
			read_field(field);
			find_keyboard(0, &language, &keyboard);
		}
	}
	if (state_loading(p))
	{
		if ((unsigned)keyboard >= OSK_KEYBOARD_COUNT || (unsigned)language >= OSK_LANGUAGE_COUNT)
		{
			language = OSK_LANGUAGE_ENGLISH;
			keyboard = OSK_KEYBOARD_LATIN_LOWERCASE;
		}
		selected = MAX(0, MIN(selected, osk_columns(keyboard) * osk_rows(keyboard) - 1));
		osk_check_syllable(&syllable);
	}
	state_section_end(p, "PSPOskDialog");
}

static const psp_dialog_ops_t ops =
{
	UTILITY_DIALOG_OSK,
	false,
	osk_reset,
	osk_init,
	osk_update,
	osk_shutdown,
	osk_do_state,
	osk_common,
	NULL
};

psp_dialog_t osk_dialog = { &ops };
