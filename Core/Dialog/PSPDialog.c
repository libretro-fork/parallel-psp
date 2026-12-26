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

#include "Common/Data/Encoding/Utf8Char.h"
#include "Common/Data/Text/Translate.h"
#include "Common/LogC.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/Dialog/PSPDialog.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/HLE/sceKernelThread.h"
#include "Core/HLE/scePower.h"
#include "Core/HLE/SystemParam.h"
#include "Core/MemMapC.h"

/* In seconds. On a PSP, dialog animations advance by speed frames per update and take about this long. */
#define FADE_TIME 0.2

psp_dialog_t *const psp_dialogs[UTILITY_DIALOG_COUNT] =
{
	NULL,
	&save_dialog,
	&msg_dialog,
	&osk_dialog,
	&netconf_dialog,
	&screenshot_dialog,
	&game_sharing_dialog,
	&gamedata_install_dialog,
	&np_signin_dialog,
	&html_viewer_dialog
};

const char *dialog_type_name(utility_dialog_type_t type)
{
	static const char *const names[UTILITY_DIALOG_COUNT] =
	{
		"NONE", "SAVEDATA", "MSG", "OSK", "NET", "SCREENSHOT", "GAMESHARING", "GAMEDATAINSTALL", "NPSIGNIN", "HTMLVIEWER"
	};

	return (unsigned)type < UTILITY_DIALOG_COUNT ? names[type] : "(unknown)";
}

const char *dialog_status_name(dialog_status_t status)
{
	static const char *const names[] =
	{
		"STATUS_NONE", "STATUS_INITIALIZE", "STATUS_RUNNING", "STATUS_FINISHED", "STATUS_SHUTDOWN", "STATUS_SCREENSHOT_UNKNOWN"
	};

	return (unsigned)status < ARRAY_SIZE(names) ? names[status] : "(unknown)";
}

static bool has_auto_status(const psp_dialog_t *dialog)
{
	return dialog->ops->auto_status && dialog->ops->auto_status();
}

void dialog_reset(psp_dialog_t *dialog)
{
	const psp_dialog_ops_t *ops = dialog->ops;

	memset(dialog, 0, sizeof(*dialog));
	dialog->ops = ops;
	ops->reset();
}

int dialog_check_request(u32 address, const u32 *sizes, int num_sizes)
{
	u32 size;
	int i;

	if (!IsValidRange(address, sizeof(pspUtilityDialogCommon)))
		return SCE_ERROR_UTILITY_INVALID_ADDRESS;
	size = ReadUnchecked_U32(address);
	for (i = 0; i < num_sizes && sizes[i] != size; i++)
		;
	if (i == num_sizes)
		return SCE_ERROR_UTILITY_INVALID_PARAM_SIZE;
	return IsValidRange(address, size) ? 0 : SCE_ERROR_UTILITY_INVALID_ADDRESS;
}

bool dialog_read_request(u32 address, void *request, size_t size)
{
	const u32 their_size = ReadUnchecked_U32(address);

	if (!IsValid4AlignedRange(address, their_size))
		return false;
	memset(request, 0, size);
	MemcpyFromGuest(request, address, MIN(their_size, (u32)size));
	return true;
}

void dialog_init_common(psp_dialog_t *dialog)
{
	const pspUtilityDialogCommon *common = dialog->ops->common();

	dialog_update_common(dialog);
	if (!common)
		return;
	/* How these compare with the calling thread decides what the game sees from GetStatus right
	 * after InitStart/ShutdownStart. */
	DEBUG_LOG(LOG_sceUtility, "%s thread priorities: graphics=%d access=%d font=%d sound=%d (caller %d)",
		dialog_type_name(dialog->ops->type), common->graphicsThread, common->accessThread,
		common->fontThread, common->soundThread, KernelCurThreadPriority());
	if (common->language != GetPSPLanguage())
		WARN_LOG(LOG_sceUtility, "Game requested language %d, ignoring and using user language", common->language);
}

void dialog_update_common(psp_dialog_t *dialog)
{
	const pspUtilityDialogCommon *common = dialog->ops->common();
	const bool swapped                   = common && common->buttonSwap == 1;

	dialog->ok_button     = swapped ? CTRL_CROSS : CTRL_CIRCLE;
	dialog->cancel_button = swapped ? CTRL_CIRCLE : CTRL_CROSS;
}

/* What has to happen before the status changes. False if it can't yet. */
static bool before_status(psp_dialog_t *dialog, dialog_status_t status)
{
	if (status == SCE_UTILITY_STATUS_NONE && dialog->status == SCE_UTILITY_STATUS_SHUTDOWN)
		dialog_finish_volatile(dialog);
	else if (status == SCE_UTILITY_STATUS_RUNNING && dialog->status == SCE_UTILITY_STATUS_INITIALIZE)
	{
		if (!dialog->volatile_locked && !dialog->ops->no_volatile_lock)
		{
			dialog->volatile_locked = KernelVolatileMemLock(0, 0, 0) == 0;
			return dialog->volatile_locked;
		}
	}
	return true;
}

static void update_pending_status(psp_dialog_t *dialog)
{
	if (dialog->pending_ticks != 0 && coretiming_ticks() >= dialog->pending_ticks && before_status(dialog, dialog->pending_status))
	{
		dialog->status        = dialog->pending_status;
		dialog->pending_ticks = 0;
	}
}

dialog_status_t dialog_get_status(psp_dialog_t *dialog)
{
	dialog_status_t status;

	update_pending_status(dialog);
	status = dialog->status;
	if (has_auto_status(dialog))
	{
		if (status == SCE_UTILITY_STATUS_SHUTDOWN)
		{
			dialog_finish_volatile(dialog);
			dialog->status = SCE_UTILITY_STATUS_NONE;
		}
		if (status == SCE_UTILITY_STATUS_INITIALIZE)
			dialog->status = SCE_UTILITY_STATUS_RUNNING;
	}
	return status;
}

bool dialog_is_busy(psp_dialog_t *dialog)
{
	update_pending_status(dialog);
	if (dialog->status == SCE_UTILITY_STATUS_SHUTDOWN && has_auto_status(dialog))
		return false;
	return dialog->status != SCE_UTILITY_STATUS_NONE;
}

void dialog_finish_auto_shutdown(psp_dialog_t *dialog)
{
	if (dialog->status == SCE_UTILITY_STATUS_SHUTDOWN && has_auto_status(dialog))
	{
		dialog_finish_volatile(dialog);
		dialog->status = SCE_UTILITY_STATUS_NONE;
	}
}

void dialog_change_status(psp_dialog_t *dialog, dialog_status_t status, int delay_us)
{
	dialog->pending_status = status;
	if (delay_us > 0)
	{
		dialog->pending_ticks = coretiming_ticks() + US_TO_CYCLES(delay_us);
		return;
	}
	/* TODO: Should probably stay pending if it can't change yet? */
	before_status(dialog, status);
	dialog->status        = status;
	dialog->pending_ticks = 0;
}

void dialog_finish_volatile(psp_dialog_t *dialog)
{
	if (dialog->volatile_locked && KernelVolatileMemUnlock(0) == 0)
	{
		dialog->volatile_locked = false;
		/* Simulate modifications to volatile memory. */
		MemsetGuest(PSP_GetVolatileMemoryStart(), 0, PSP_GetVolatileMemoryEnd() - PSP_GetVolatileMemoryStart());
	}
}

int dialog_finish_init(psp_dialog_t *dialog)
{
	/* The thread has locked volatile memory. An auto status dialog may be past INITIALIZE already,
	 * and must still let go of it on shutdown. */
	if (dialog->status == SCE_UTILITY_STATUS_NONE)
	{
		KernelVolatileMemUnlock(0);
		return -1;
	}
	dialog->volatile_locked = true;
	if (dialog->status == SCE_UTILITY_STATUS_INITIALIZE)
		dialog_change_status(dialog, SCE_UTILITY_STATUS_RUNNING, 0);
	return 0;
}

int dialog_finish_shutdown(psp_dialog_t *dialog)
{
	if (dialog->status != SCE_UTILITY_STATUS_SHUTDOWN)
		return -1;
	dialog_change_status(dialog, SCE_UTILITY_STATUS_NONE, 0);
	return 0;
}

void dialog_start_init(psp_dialog_t *dialog, int delay_us)
{
	const pspUtilityDialogCommon *common;

	dialog_change_status(dialog, SCE_UTILITY_STATUS_INITIALIZE, 0);
	common = dialog->ops->common();
	if (common)
		utility_start_init_thread(dialog->ops->type, delay_us, common->accessThread, common->graphicsThread);
	else
		dialog_change_status(dialog, SCE_UTILITY_STATUS_RUNNING, delay_us);
}

void dialog_start_shutdown(psp_dialog_t *dialog, int delay_us)
{
	/* Without a start before it, there is no dialog thread. */
	const bool no_thread = dialog->status == SCE_UTILITY_STATUS_NONE && dialog->pending_status == SCE_UTILITY_STATUS_NONE;
	const pspUtilityDialogCommon *common;

	dialog_change_status(dialog, SCE_UTILITY_STATUS_SHUTDOWN, 0);
	common = dialog->ops->common();
	if (common && !no_thread)
		utility_start_shutdown_thread(dialog->ops->type, delay_us, common->accessThread, common->graphicsThread);
	else
		dialog_change_status(dialog, SCE_UTILITY_STATUS_NONE, delay_us);
}

void dialog_shut_down(psp_dialog_t *dialog, bool force)
{
	dialog_change_status(dialog, force ? SCE_UTILITY_STATUS_NONE : SCE_UTILITY_STATUS_SHUTDOWN, 0);
}

int dialog_finish(psp_dialog_t *dialog, bool force, int delay_us)
{
	if (dialog->status != SCE_UTILITY_STATUS_FINISHED && !force)
		return SCE_ERROR_UTILITY_INVALID_STATUS;

	dialog_shut_down(dialog, force);
	if (!force)
		dialog_start_shutdown(dialog, delay_us);
	return 0;
}

bool dialog_is_finished(const psp_dialog_t *dialog)
{
	return dialog->status == SCE_UTILITY_STATUS_FINISHED || dialog->pending_status == SCE_UTILITY_STATUS_FINISHED;
}

void dialog_start_fade(psp_dialog_t *dialog, bool in)
{
	dialog->fading     = true;
	dialog->fade_timer = 0.0f;
	dialog->fade_in    = in;
}

void dialog_update_fade(psp_dialog_t *dialog, int speed)
{
	if (!dialog->fading)
		return;
	/* At least a frame per update, or it would never finish. */
	dialog->fade_timer += MAX(speed, 1) / 60.0f;
	if (dialog->fade_timer < FADE_TIME)
	{
		dialog->fade_value = (u32)(dialog->fade_timer / FADE_TIME * 255);
		if (!dialog->fade_in)
			dialog->fade_value = 255 - dialog->fade_value;
		return;
	}
	dialog->fade_value = dialog->fade_in ? 255 : 0;
	dialog->fading     = false;
	if (!dialog->fade_in)
		dialog_change_status(dialog, SCE_UTILITY_STATUS_FINISHED, 0);
}

u32 dialog_color(const psp_dialog_t *dialog, u32 color)
{
	return (color & 0x00FFFFFF) | (((color >> 24) * dialog->fade_value / 255) << 24);
}

void dialog_text_style(const psp_dialog_t *dialog, ppge_style_t *style, int align, float scale)
{
	style->align        = align;
	style->scale        = scale;
	style->color        = dialog_color(dialog, 0xFFFFFFFF);
	style->has_shadow   = true;
	style->shadow_color = dialog_color(dialog, 0x80000000);
}

void dialog_do_state(PointerWrap *p, psp_dialog_t *dialog)
{
	int unused    = 0;
	const int ver = state_section(p, "PSPDialog", 1, 3);

	if (!ver)
		return;
	STATE_DO(p, dialog->status);
	STATE_DO(p, dialog->last_buttons);
	STATE_DO(p, dialog->buttons);
	STATE_DO(p, dialog->fade_timer);
	STATE_DO(p, dialog->fading);
	STATE_DO(p, dialog->fade_in);
	STATE_DO(p, dialog->fade_value);
	/* The images of the buttons */
	STATE_DO(p, unused);
	STATE_DO(p, unused);
	STATE_DO(p, dialog->ok_button);
	STATE_DO(p, dialog->cancel_button);
	if (ver >= 2)
	{
		STATE_DO(p, dialog->pending_status);
		STATE_DO(p, dialog->pending_ticks);
	}
	else
		dialog->pending_ticks = 0;
	if (ver >= 3)
		STATE_DO(p, dialog->volatile_locked);
	else
		dialog->volatile_locked = false;
	state_section_end(p, "PSPDialog");
}

void dialog_update_buttons(psp_dialog_t *dialog)
{
	dialog->last_buttons = __CtrlPeekButtons();
	dialog->buttons      = __CtrlReadLatch();
}

/* Input is fine while fading in, but not while fading out: the choice has already been made. */
static bool is_fading_out(const psp_dialog_t *dialog)
{
	return dialog->fading && !dialog->fade_in;
}

bool dialog_pressed(const psp_dialog_t *dialog, int button)
{
	return !is_fading_out(dialog) && (dialog->buttons & button);
}

bool dialog_held(const psp_dialog_t *dialog, int button, int *held, int threshold, int repeat)
{
	if (is_fading_out(dialog) || !(dialog->last_buttons & button) || !(__CtrlPeekButtons() & button))
	{
		*held = 0;
		return false;
	}
	++*held;
	return *held >= threshold && *held % repeat == 0;
}

/* The one that scrolls */
static bool pressed_or_held(const psp_dialog_t *dialog, int button, int *held)
{
	if (dialog_pressed(dialog, button))
	{
		*held = 0;
		return true;
	}
	return dialog_held(dialog, button, held, 1, 1);
}

int dialog_confirm_button(void)
{
	if (psp_compat_flags()->ForceCircleButtonConfirm)
		return CTRL_CIRCLE;
	return config_button_preference() == PSP_SYSTEMPARAM_BUTTON_CROSS ? CTRL_CROSS : CTRL_CIRCLE;
}

int dialog_cancel_button(void)
{
	return dialog_confirm_button() == CTRL_CROSS ? CTRL_CIRCLE : CTRL_CROSS;
}

void dialog_start_draw(psp_dialog_t *dialog)
{
	PPGeBegin();
	PPGeDrawRect(0, 0, 480, 272, dialog_color(dialog, 0x20000000));
}

void dialog_draw_banner(psp_dialog_t *dialog, const char *title)
{
	ppge_style_t style;

	PPGeDrawRect(0, 0, 480, 22, dialog_color(dialog, 0x65636358));
	/* TODO: Draw a hexagon icon */
	PPGeDrawImage(10, 5, 11.0f, 10.0f, 1, 10, 1, 10, 10, 10, dialog_color(dialog, 0xFFFFFFFF));
	dialog_text_style(dialog, &style, PPGE_ALIGN_VCENTER, 0.6f);
	style.has_shadow = false;
	PPGeDrawText(title, 31, 10, &style);
}

static void draw_button(const ppge_style_t *style, float x, int button, const char *text)
{
	PPGeDrawAtlasImage(button == CTRL_CROSS ? "I_CROSS" : "I_CIRCLE", x, 256, 11.5f, 11.5f, style);
	PPGeDrawText(text, x + 14.5f, 252, style);
}

void dialog_draw_buttons(psp_dialog_t *dialog, int flags, const char *caption)
{
	const pspUtilityDialogCommon *common = dialog->ops->common();
	ppge_style_t style;
	bool swapped;

	if (!common)
		return;
	if (caption && !caption[0])
		caption = NULL;
	swapped = common->buttonSwap == 1;
	dialog_text_style(dialog, &style, PPGE_ALIGN_LEFT, 0.55f);
	if (flags & DS_BUTTON_OK)
		draw_button(&style, swapped ? 183.5f : 261.5f, dialog->ok_button, caption ? caption : translate_dialog("Enter", NULL));
	if (flags & DS_BUTTON_CANCEL)
		draw_button(&style, swapped ? 261.5f : 183.5f, dialog->cancel_button, caption ? caption : translate_dialog("Back", NULL));
}

/* Whether a good part of the text isn't Latin, and so takes more room. */
static bool is_wide_text(const char *text, int size)
{
	int count = 0;
	int i     = 0;

	while (i < size)
	{
		if ((int)u8_nextchar(text, &i, size) > 127)
			count++;
	}
	return count >= size / 4;
}

/* The height of a line with a name and a value, 0 if there is neither. */
static float measure_line(const char *name, const char *value, float scale, float width)
{
	char line[256];
	float height;

	if (!name[0] && !value[0])
		return 0.0f;
	snprintf(line, sizeof(line), "%s  %s", name, value);
	PPGeMeasureText(NULL, &height, line, scale, PPGE_LINE_USE_ELLIPSIS, (int)width);
	return height;
}

static void draw_line(const psp_dialog_t *dialog, const ppge_style_t *center, const char *name, const char *value, float y, float scale, float width)
{
	ppge_style_t style;

	if (name[0] && !value[0])
		PPGeDrawTextWrapped(name, 240.0f, y, width, 0, center);
	else if (name[0])
	{
		dialog_text_style(dialog, &style, PPGE_ALIGN_RIGHT, scale);
		PPGeDrawTextWrapped(name, 240.0f - 5.0f, y, width, 0, &style);
	}
	if (value[0])
	{
		dialog_text_style(dialog, &style, PPGE_ALIGN_LEFT, scale);
		PPGeDrawTextWrapped(value, 240.0f + 5.0f, y, width, 0, &style);
	}
}

/* The box around a choice at the bottom */
#define CHOICE_WIDTH  15.0f
#define CHOICE_HEIGHT 8.0f

void dialog_draw_message(psp_dialog_t *dialog, const dialog_message_t *message)
{
	const char *text     = message->text;
	const char *name1    = message->name1 ? message->name1 : "";
	const char *value1   = message->value1 ? message->value1 : "";
	const char *name2    = message->name2 ? message->name2 : "";
	const char *value2   = message->value2 ? message->value2 : "";
	const int size       = (int)strlen(text);
	const float scale    = message->large ? 0.65f : 0.55f;
	/* The scroll bar takes what the wrapping leaves of these. */
	const float left     = message->large ? 40.0f : 60.0f;
	const float right    = 480.0f - left;
	float wrap_width     = message->large ? 340.0f : 300.0f;
	float center_y       = 135.0f;
	float margin         = 0.0f;
	float height1, height2, height3, height, visible, half, top, bottom, button_y;
	ppge_style_t button_style, style;
	int choice;  /* 0 is yes or no, 1 is OK */

	dialog_text_style(dialog, &button_style, PPGE_ALIGN_CENTER, scale);
	dialog_text_style(dialog, &style, PPGE_ALIGN_HCENTER, scale);
	if (is_wide_text(text, size))
	{
		wrap_width += 36.0f;
		if (size > 12)
			style.scale = 0.6f;
	}

	PPGeMeasureText(NULL, &height1, text, scale, PPGE_LINE_WRAP_WORD, (int)wrap_width);
	height2 = measure_line(name1, value1, scale, wrap_width);
	height3 = measure_line(name2, value2, scale, wrap_width);
	if (name1[0] || value1[0] || name2[0] || value2[0])
		margin = 11.0f;
	height  = height1 + height2 + height3 + margin;
	/* The PSP normally only shows about 8 lines at a time.
	 * For improved UX, we intentionally show part of the next line. */
	visible = MIN(height, 175.0f);
	half    = visible / 2.0f;

	top      = center_y - half - 15.0f;
	bottom   = center_y + half + 20.0f;
	button_y = center_y + half + 5.0f;
	for (choice = message->yes_no ? 0 : 1; choice < (message->ok ? 2 : 1); choice++)
	{
		const float x = choice == 1 ? 240.0f : dialog->yes_no_choice == 1 ? 204.0f : 273.0f;

		PPGeDrawRect(x - CHOICE_WIDTH, button_y - CHOICE_HEIGHT, x + CHOICE_WIDTH, button_y + CHOICE_HEIGHT, dialog_color(dialog, 0x6DCFCFCF));
		center_y -= CHOICE_HEIGHT + 5.0f;
		top      -= CHOICE_HEIGHT + 5.0f;
		bottom    = button_y + CHOICE_HEIGHT * 2.0f + 5.0f;
		if (choice == 1)
			PPGeDrawText(translate_dialog("OK", NULL), 239.0f, button_y - 1.0f, &button_style);
		else
		{
			PPGeDrawText(translate_dialog("Yes", NULL), 203.0f, button_y - 1.0f, &button_style);
			PPGeDrawText(translate_dialog("No", NULL), 272.0f, button_y - 1.0f, &button_style);
			if (dialog_pressed(dialog, CTRL_LEFT) && dialog->yes_no_choice == 0)
				dialog->yes_no_choice = 1;
			else if (dialog_pressed(dialog, CTRL_RIGHT) && dialog->yes_no_choice == 1)
				dialog->yes_no_choice = 0;
		}
		button_y += CHOICE_HEIGHT + 5.0f;
	}

	PPGeScissor(0, (int)(center_y - half - 2), 480, (int)(center_y + half + 2));
	PPGeDrawTextWrapped(text, 240.0f, center_y - half - dialog->scroll, wrap_width, 0, &style);
	draw_line(dialog, &style, name1, value1, center_y - half - dialog->scroll + height1 + margin, scale, wrap_width);
	draw_line(dialog, &style, name2, value2, center_y - half - dialog->scroll + height1 + height2 + margin, scale, wrap_width);
	PPGeScissorReset();

	if (visible < height)
	{
		const float scroll_speed = 5.0f;
		const float scroll_max   = height - visible;
		const float bar_height   = (visible / height) * visible;
		const float bar_y        = center_y - half + (dialog->scroll / scroll_max) * (visible - bar_height);

		PPGeDrawRect(right - 5.0f, bar_y, right, bar_y + bar_height, dialog_color(dialog, 0xFFCCCCCC));
		if (pressed_or_held(dialog, CTRL_DOWN, &dialog->down_held) && dialog->scroll < scroll_max)
			dialog->scroll = MIN(scroll_max, dialog->scroll + scroll_speed);
		if (pressed_or_held(dialog, CTRL_UP, &dialog->up_held) && dialog->scroll > 0.0f)
			dialog->scroll = MAX(0.0f, dialog->scroll - scroll_speed);
	}

	PPGeDrawRect(left, top, right, top + 1.0f, dialog_color(dialog, 0xFFFFFFFF));
	PPGeDrawRect(left, bottom, right, bottom + 1.0f, dialog_color(dialog, 0xFFFFFFFF));
}

void dialog_draw_text(psp_dialog_t *dialog, const char *text)
{
	dialog_message_t message;

	memset(&message, 0, sizeof(message));
	message.text = text;
	dialog_draw_message(dialog, &message);
}
