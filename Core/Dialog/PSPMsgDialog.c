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

#include <retro_miscellaneous.h>

#include "Common/Data/Text/Translate.h"
#include "Common/LogC.h"
#include "Core/CompatFlags.h"
#include "Core/Dialog/PSPDialog.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/MemMapC.h"

/* These are rough, it seems to take a long time to init, and probably depends on threads.
 * TODO: This takes like 700ms on a PSP but that's annoyingly long. */
#define INIT_DELAY_US     300000
#define SHUTDOWN_DELAY_US 26000

enum
{
	OPTION_ERRORSOUND = 0x00000000,
	OPTION_TEXTSOUND  = 0x00000001,
	OPTION_NOSOUND    = 0x00000002,
	OPTION_YESNO      = 0x00000010,
	OPTION_OK         = 0x00000020,
	OPTION_NOCANCEL   = 0x00000080,
	OPTION_DEFAULT_NO = 0x00000100,

	OPTIONS_SUPPORTED = 0x000001B3
};

/* The sizes of a request */
enum
{
	SIZE_V1 = 572,
	SIZE_V2 = 580,
	SIZE_V3 = 708
};

typedef struct
{
	pspUtilityDialogCommon common;
	s32 result;
	s32 type;             /* 0 for an error, 1 for text */
	u32 error_num;
	char string[512];
	/* End of request V1 */
	u32 options;
	u32 button_pressed;
	/* End of request V2 */
	char ok_caption[64];
	char cancel_caption[64];
	/* End of request V3 */
} msg_request_t;

/* These are in states. */
enum
{
	DS_MSG          = 0x1,
	DS_ERRORMSG     = 0x2,
	DS_YESNO        = 0x4,
	DS_DEFNO        = 0x8,
	DS_OK           = 0x10,
	DS_VALIDBUTTON  = 0x20,
	DS_CANCELBUTTON = 0x40,
	DS_NOSOUND      = 0x80,
	DS_ERROR        = 0x100,
	DS_ABORT        = 0x200
};

static msg_request_t request;
static u32 request_ptr;
static u32 flags;
static int frames_run;
static char msg_text[512];

static pspUtilityDialogCommon *msg_common(void)
{
	return &request.common;
}

static void msg_reset(void)
{
	memset(&request, 0, sizeof(request));
	request_ptr = 0;
	flags       = 0;
	frames_run  = 0;
	msg_text[0] = '\0';
}

static void format_error(u32 code)
{
	const char *text;

	switch (code)
	{
		case SCE_UTILITY_SAVEDATA_ERROR_LOAD_DATA_BROKEN:
			text = translate_dialog("MsgErrorSavedataDataBroken", "Save data was corrupt.");
			break;

		case SCE_UTILITY_SAVEDATA_ERROR_LOAD_NO_MS:
		case SCE_UTILITY_SAVEDATA_ERROR_RW_NO_MEMSTICK:
		case SCE_UTILITY_SAVEDATA_ERROR_SAVE_NO_MS:
		case SCE_UTILITY_SAVEDATA_ERROR_DELETE_NO_MS:
		case SCE_UTILITY_SAVEDATA_ERROR_SIZES_NO_MS:
			text = translate_dialog("MsgErrorSavedataNoMS", "Memory stick not inserted.");
			break;

		case SCE_UTILITY_SAVEDATA_ERROR_LOAD_NO_DATA:
		case SCE_UTILITY_SAVEDATA_ERROR_RW_NO_DATA:
		case SCE_UTILITY_SAVEDATA_ERROR_DELETE_NO_DATA:
		case SCE_UTILITY_SAVEDATA_ERROR_SIZES_NO_DATA:
			text = translate_dialog("MsgErrorSavedataNoData", "Warning: no save data was found.");
			break;

		case SCE_UTILITY_SAVEDATA_ERROR_RW_MEMSTICK_FULL:
		case SCE_UTILITY_SAVEDATA_ERROR_SAVE_MS_NOSPACE:
			text = translate_dialog("MsgErrorSavedataMSFull", "Memory stick full.  Check your storage space.");
			break;

		default:
			snprintf(msg_text, sizeof(msg_text), "%s %08x", translate_dialog("MsgErrorCode", "Error code:"), code);
			return;
	}
	snprintf(msg_text, sizeof(msg_text), "%s (%08x)", text, code);
}

/* An error if there is something wrong with the request. */
static int check_options(void)
{
	const u32 size    = request.common.size;
	const u32 options = request.options;

	if (request.type == 0 && !(request.error_num & 0x80000000))
		return SCE_ERROR_UTILITY_MSGDIALOG_ERRORCODEINVALID;
	if (size == SIZE_V2 && request.type == 1)
	{
		if (options & ~(OPTION_TEXTSOUND | OPTION_YESNO | OPTION_DEFAULT_NO))
			return SCE_ERROR_UTILITY_MSGDIALOG_BADOPTION;
	}
	else if (size == SIZE_V3)
	{
		if ((options & OPTION_DEFAULT_NO) && !(options & OPTION_YESNO))
			return SCE_ERROR_UTILITY_MSGDIALOG_BADOPTION;
		if (options & ~OPTIONS_SUPPORTED)
			return SCE_ERROR_UTILITY_MSGDIALOG_BADOPTION;
	}
	return 0;
}

static int msg_init(u32 address)
{
	static const u32 sizes[] = { SIZE_V1, SIZE_V2, SIZE_V3 };
	psp_dialog_t *dialog     = &msg_dialog;
	bool v3;
	int error;

	/* Ignore if already running */
	if (dialog_get_status(dialog) != SCE_UTILITY_STATUS_NONE)
	{
		ERROR_LOG(LOG_sceUtility, "sceUtilityMsgDialogInitStart: invalid status");
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	}

	error = dialog_check_request(address, sizes, ARRAY_SIZE(sizes));
	if (error < 0)
		return error;
	if (!dialog_read_request(address, &request, sizeof(request)))
		return SCE_KERNEL_ERROR_BAD_ARGUMENT;  /* untested */
	request_ptr = address;
	v3          = request.common.size == SIZE_V3;

	if (request.options & ~OPTIONS_SUPPORTED)
		ERROR_LOG(LOG_sceUtility, "Message dialog options not coded : 0x%08x", request.options & ~OPTIONS_SUPPORTED);

	flags             = 0;
	frames_run        = 0;
	dialog->scroll    = 0.0f;
	dialog->up_held   = 0;
	dialog->down_held = 0;

	error = check_options();
	if (error < 0)
	{
		flags          = DS_ERROR;
		request.result = error;
	}
	else
	{
		dialog->yes_no_choice = 1;
		if (request.type == 1)
			flags |= DS_MSG;
		if (request.type == 0)
			flags |= DS_ERRORMSG;
		if ((request.options & OPTION_YESNO) && (v3 || (request.common.size == SIZE_V2 && request.type == 1)))
			flags |= DS_YESNO;
		if (request.options & OPTION_DEFAULT_NO)
		{
			dialog->yes_no_choice = 0;
			flags |= DS_DEFNO;
		}
		if ((request.options & OPTION_OK) && v3)
		{
			dialog->yes_no_choice = 1;
			flags |= DS_OK;
		}
		if (flags & (DS_YESNO | DS_OK))
			flags |= DS_VALIDBUTTON;
		if (!((request.options & OPTION_NOCANCEL) && v3))
			flags |= DS_CANCELBUTTON;
		if (request.options & OPTION_NOSOUND)
			flags |= DS_NOSOUND;
	}

	if (flags & DS_ERRORMSG)
		format_error(request.error_num);
	else
	{
		memcpy(msg_text, request.string, sizeof(msg_text));
		msg_text[sizeof(msg_text) - 1] = '\0';
	}

	dialog_start_init(dialog, INIT_DELAY_US);

	dialog_update_buttons(dialog);
	dialog_init_common(dialog);
	dialog_start_fade(dialog, true);
	return 0;
}

static void draw_buttons(int button, const char *caption)
{
	char text[65];

	/* It may have no NUL. */
	text[0] = '\0';
	if (request.common.size == SIZE_V3)
		memcpy(text, caption, 64);
	text[64] = '\0';
	dialog_draw_buttons(&msg_dialog, button, text);
}

static void draw(void)
{
	psp_dialog_t *dialog = &msg_dialog;

	dialog_start_draw(dialog);
	/* white -> RGB(168,173,189), black -> RGB(129,134,150)
	 * (255 - a) + (x * a / 255) = 173,  x * a / 255 = 134
	 * a = 255 - w + b = 158, x = b * 255 / a = ?
	 * but is not drawn using x * a + y * (255 - a) here?
	 * That would be 0x9EF2D8D0. */
	PPGeDrawRect(0, 0, 480, 272, dialog_color(dialog, 0xC0C8B2AC));

	if (flags & (DS_MSG | DS_ERRORMSG))
	{
		dialog_message_t message;

		memset(&message, 0, sizeof(message));
		message.text   = msg_text;
		message.yes_no = (flags & DS_YESNO) != 0;
		message.ok     = (flags & DS_OK) != 0;
		message.large  = true;
		dialog_draw_message(dialog, &message);
	}
	if (flags & (DS_OK | DS_VALIDBUTTON))
		draw_buttons(DS_BUTTON_OK, request.ok_caption);
	if (flags & DS_CANCELBUTTON)
		draw_buttons(DS_BUTTON_CANCEL, request.cancel_caption);

	if (dialog_pressed(dialog, dialog->cancel_button) && (flags & DS_CANCELBUTTON))
	{
		if (request.common.size == SIZE_V3 || (request.common.size == SIZE_V2 && (flags & DS_YESNO)))
			request.button_pressed = 3;
		else
			request.button_pressed = 0;
		dialog_start_fade(dialog, false);
	}
	else if (dialog_pressed(dialog, dialog->ok_button) && (flags & DS_VALIDBUTTON))
	{
		request.button_pressed = dialog->yes_no_choice == 0 ? 2 : 1;
		dialog_start_fade(dialog, false);
	}

	PPGeEnd();
}

static int msg_update(int speed)
{
	psp_dialog_t *dialog = &msg_dialog;

	if (dialog_get_status(dialog) != SCE_UTILITY_STATUS_RUNNING)
		return SCE_ERROR_UTILITY_INVALID_STATUS;

	/* On a PSP, an abort only takes effect from the 8th update, whatever the speed is
	 * (utility/dialog/abort). With an update only every other vblank it took 6, so it isn't purely a
	 * count, but this is right for the usual one per vblank. */
	frames_run++;
	if ((flags & DS_ERROR) || ((flags & DS_ABORT) && frames_run >= 8))
		dialog_change_status(dialog, SCE_UTILITY_STATUS_FINISHED, 0);
	else
	{
		dialog_update_buttons(dialog);
		dialog_update_common(dialog);
		dialog_update_fade(dialog, speed);
		draw();
		request.result = 0;
	}

	MemcpyToGuest(request_ptr, &request, MIN(request.common.size, (u32)sizeof(request)));
	return 0;
}

int msg_dialog_abort(void)
{
	/* Katekyoushi Hitman Reborn! Battle Arena expects this to fail when not running. */
	if (dialog_get_status(&msg_dialog) != SCE_UTILITY_STATUS_RUNNING)
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	/* Status is not actually changed until the update. */
	flags |= DS_ABORT;
	return 0;
}

static int msg_shutdown(bool force)
{
	dialog_get_status(&msg_dialog);
	return dialog_finish(&msg_dialog, force, SHUTDOWN_DELAY_US);
}

static void msg_do_state(PointerWrap *p)
{
	psp_dialog_t *dialog = &msg_dialog;
	int ver;

	dialog_do_state(p, dialog);
	ver = state_section(p, "PSPMsgDialog", 1, 2);
	if (!ver)
		return;
	STATE_DO(p, flags);
	if (ver >= 2)
		STATE_DO(p, frames_run);
	else
		frames_run = 8;
	STATE_DO(p, request);
	STATE_DO(p, request_ptr);
	STATE_DO(p, msg_text);
	STATE_DO(p, dialog->yes_no_choice);

	/* This isn't in the state, you'll just have to scroll down again. */
	if (state_loading(p))
	{
		msg_text[sizeof(msg_text) - 1] = '\0';
		dialog->scroll                 = 0.0f;
		dialog->up_held                = 0;
		dialog->down_held              = 0;
	}
	state_section_end(p, "PSPMsgDialog");
}

static bool msg_auto_status(void)
{
	return psp_compat_flags()->MsgDialogAutoStatus;
}

static const psp_dialog_ops_t ops =
{
	UTILITY_DIALOG_MSG,
	false,
	msg_reset,
	msg_init,
	msg_update,
	msg_shutdown,
	msg_do_state,
	msg_common,
	msg_auto_status
};

psp_dialog_t msg_dialog = { &ops };
