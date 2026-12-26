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
#include "Common/File/HostFile.h"
#include "Common/LogC.h"
#include "Core/ConfigC.h"
#include "Core/Dialog/PSPDialog.h"
#include "Core/Dialog/SavedataParam.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/HLE/sceRtc.h"
#include "Core/HW/MemoryStick.h"
#include "Core/MemMapC.h"
#include "Core/Util/PPGeDraw.h"
#include "Core/Util/SafePath.h"

/* These are rough, it seems to take at least 100ms or so to init, and shutdown depends on threads.
 * Some games seem to required slightly longer delays to work, so we try 200ms as a compromise. */
#define INIT_DELAY_US     200000
#define SHUTDOWN_DELAY_US 2000

/* These are the only sizes which are allowed.
 * TODO: We should test what the different behavior is for each. */
static const u32 request_sizes[] = { 1480, 1500, 1536 };

static const char *const mode_names[] =
{
	"AUTOLOAD", "AUTOSAVE", "LOAD", "SAVE", "LISTLOAD", "LISTSAVE", "LISTDELETE", "LISTALLDELETE",
	"SIZES", "AUTODELETE", "DELETE", "LIST", "FILES", "MAKEDATASECURE", "MAKEDATA", "READDATASECURE",
	"READDATA", "WRITEDATASECURE", "WRITEDATA", "ERASESECURE", "ERASE", "DELETEDATA", "GETSIZE"
};

/* What it shows, and does. These are in save states. */
enum
{
	DS_NONE,               /* a request that isn't seen */

	DS_SAVE_LIST_CHOICE,
	DS_SAVE_CONFIRM,
	DS_SAVE_CONFIRM_OVERWRITE,
	DS_SAVE_SAVING,
	DS_SAVE_DONE,

	DS_LOAD_LIST_CHOICE,
	DS_LOAD_CONFIRM,
	DS_LOAD_LOADING,
	DS_LOAD_DONE,
	DS_LOAD_NODATA,

	DS_DELETE_LIST_CHOICE,
	DS_DELETE_CONFIRM,
	DS_DELETE_DELETING,
	DS_DELETE_DONE,
	DS_DELETE_NODATA,

	DS_SAVE_FAILED,
	DS_LOAD_FAILED,
	DS_DELETE_FAILED,

	DS_COUNT
};

enum
{
	SHOW_LIST     = 0x01,
	SHOW_ICON     = 0x02,  /* and what is known of the save */
	SHOW_NEW_ICON = 0x04,  /* as if it is there already */
	SHOW_NEW_INFO = 0x08,  /* of what is saved now */
	SHOW_YES_NO   = 0x10
};

typedef struct
{
	const char *title;
	int show;
	int buttons;
	const char *message;   /* the name of the text, or NULL */
	const char *text;      /* NULL if that's the name */
} screen_t;

#define OK_CANCEL (DS_BUTTON_OK | DS_BUTTON_CANCEL)
static const screen_t screens[DS_COUNT] =
{
	{ NULL, 0, 0, NULL, NULL },

	{ "Save", SHOW_LIST, OK_CANCEL, NULL, NULL },
	{ "Save", SHOW_ICON | SHOW_NEW_ICON | SHOW_NEW_INFO | SHOW_YES_NO, OK_CANCEL, "Confirm Save", "Do you want to save this data?" },
	{ "Save", SHOW_ICON | SHOW_YES_NO, OK_CANCEL, "Confirm Overwrite", "Do you want to overwrite the data?" },
	{ "Save", SHOW_ICON | SHOW_NEW_INFO, 0, "Saving", "Saving\nPlease Wait..." },
	{ "Save", SHOW_ICON, DS_BUTTON_CANCEL, "Save completed", NULL },

	{ "Load", SHOW_LIST, OK_CANCEL, NULL, NULL },
	{ "Load", SHOW_ICON | SHOW_YES_NO, OK_CANCEL, "ConfirmLoad", "Load this data?" },
	{ "Load", SHOW_ICON, 0, "Loading", "Loading\nPlease Wait..." },
	{ "Load", SHOW_ICON, DS_BUTTON_CANCEL, "Load completed", NULL },
	{ "Load", 0, DS_BUTTON_CANCEL, "There is no data", NULL },

	{ "Delete", SHOW_LIST, OK_CANCEL, NULL, NULL },
	{ "Delete", SHOW_ICON | SHOW_YES_NO, OK_CANCEL, "DeleteConfirm", "This save data will be deleted.\nAre you sure you want to continue?" },
	{ "Delete", 0, 0, "Deleting", "Deleting\nPlease Wait..." },
	{ "Delete", 0, DS_BUTTON_CANCEL, "Delete completed", NULL },
	{ "Delete", 0, DS_BUTTON_CANCEL, "There is no data", NULL },

	{ "Save", SHOW_ICON | SHOW_NEW_INFO, DS_BUTTON_CANCEL, "SavingFailed", "Unable to save data." },
	{ "Load", SHOW_ICON, DS_BUTTON_CANCEL, "LoadingFailed", "Load failed\nThe data is corrupted." },
	{ "Delete", 0, DS_BUTTON_CANCEL, "DeleteFailed", "Unable to delete data." }
};

/* The files are done with at once, but the game sees that on a later update. These are in save states. */
enum
{
	IO_NONE,
	IO_PENDING,
	IO_DONE,     /* and the results taken */
	IO_READY     /* and not yet */
};

static struct
{
	int display;    /* DS_* */
	u32 address;    /* of the request */
	SceUtilitySavedataParam request;
	/* What the game had there, to see when it changes that */
	SceUtilitySavedataParam original;
	int selected;

	int io_status;
	int io_action;
	int io_display; /* what comes next */
	/* The request at the start of the last action, and at its end */
	SceUtilitySavedataParam io_start;
	SceUtilitySavedataParam io_request;

	int up_held, down_held;
} dlg;

static bool is_visible(u32 mode)
{
	switch (mode)
	{
		case SCE_UTILITY_SAVEDATA_TYPE_AUTOLOAD:
		case SCE_UTILITY_SAVEDATA_TYPE_AUTOSAVE:
		case SCE_UTILITY_SAVEDATA_TYPE_SIZES:
		case SCE_UTILITY_SAVEDATA_TYPE_LIST:
		case SCE_UTILITY_SAVEDATA_TYPE_FILES:
		case SCE_UTILITY_SAVEDATA_TYPE_GETSIZE:
		case SCE_UTILITY_SAVEDATA_TYPE_MAKEDATASECURE:
		case SCE_UTILITY_SAVEDATA_TYPE_MAKEDATA:
		case SCE_UTILITY_SAVEDATA_TYPE_WRITEDATASECURE:
		case SCE_UTILITY_SAVEDATA_TYPE_WRITEDATA:
		case SCE_UTILITY_SAVEDATA_TYPE_READDATASECURE:
		case SCE_UTILITY_SAVEDATA_TYPE_READDATA:
		case SCE_UTILITY_SAVEDATA_TYPE_ERASESECURE:
		case SCE_UTILITY_SAVEDATA_TYPE_ERASE:
		case SCE_UTILITY_SAVEDATA_TYPE_DELETEDATA:
		case SCE_UTILITY_SAVEDATA_TYPE_AUTODELETE:
			return false;
		default:
			return true;
	}
}

static void read_request(u32 size)
{
	memset(&dlg.request, 0, sizeof(dlg.request));
	MemcpyFromGuest(&dlg.request, dlg.address, size);
	dlg.original = dlg.request;
}

/* The game's names become parts of paths on the host. */
static bool names_are_safe(const SceUtilitySavedataParam *request)
{
	return !path_has_separator(request->gameName, strnlen(request->gameName, sizeof(request->gameName)))
		&& !path_has_separator(request->saveName, strnlen(request->saveName, sizeof(request->saveName)))
		&& !path_has_separator(request->fileName, strnlen(request->fileName, sizeof(request->fileName)));
}

/* What the dialog starts with, or below 0 for a mode there isn't */
static int first_display(u32 mode)
{
	const save_info_t *save = savelist_get(0);

	if (mode >= ARRAY_SIZE(mode_names))
		return -1;
	if (!is_visible(mode))
		return DS_NONE;
	switch (mode)
	{
		case SCE_UTILITY_SAVEDATA_TYPE_LOAD:
			if (save->size == 0)
				return DS_LOAD_NODATA;
			if (!save->broken)
				return DS_LOAD_CONFIRM;
			dlg.request.common.result = SCE_UTILITY_SAVEDATA_ERROR_LOAD_DATA_BROKEN;
			return DS_LOAD_FAILED;
		case SCE_UTILITY_SAVEDATA_TYPE_LISTLOAD:
			return savelist_count() == 0 ? DS_LOAD_NODATA : DS_LOAD_LIST_CHOICE;
		case SCE_UTILITY_SAVEDATA_TYPE_SAVE:
			if (save->size == 0)
				return DS_SAVE_CONFIRM;
			save_dialog.yes_no_choice = 0;
			return DS_SAVE_CONFIRM_OVERWRITE;
		case SCE_UTILITY_SAVEDATA_TYPE_LISTSAVE:
			return DS_SAVE_LIST_CHOICE;
		case SCE_UTILITY_SAVEDATA_TYPE_DELETE:
			if (save->size == 0)
				return DS_DELETE_NODATA;
			save_dialog.yes_no_choice = 0;
			return DS_DELETE_CONFIRM;
		default:
			return savelist_count() == 0 ? DS_DELETE_NODATA : DS_DELETE_LIST_CHOICE;
	}
}

static int save_init(u32 address)
{
	char key[SAVE_KEY_SIZE];
	int check, result;
	u32 mode;

	/* Ignore if already running */
	if (dialog_get_status(&save_dialog) != SCE_UTILITY_STATUS_NONE)
	{
		ERROR_LOG(LOG_sceUtility, "A save request is already running, not starting a new one");
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	}

	dlg.io_status = IO_NONE;
	dlg.address   = 0;
	check         = dialog_check_request(address, request_sizes, ARRAY_SIZE(request_sizes));
	if (check < 0)
	{
		ERROR_LOG(LOG_sceUtility, "sceUtilitySavedataInitStart: bad request at %08x: %08x", address, check);
		return check;
	}
	if (!IsValid4AlignedAddress(address))
		return SCE_KERNEL_ERROR_BAD_ARGUMENT;  /* untested */
	dlg.address = address;
	read_request(ReadUnchecked_U32(address));

	if (!names_are_safe(&dlg.request))
	{
		ERROR_LOG(LOG_sceUtility, "sceUtilitySavedataInitStart: path separator in name fields");
		return SCE_ERROR_UTILITY_INVALID_PARAM_SIZE;
	}

	mode = dlg.request.mode;
	savelist_set_icons(is_visible(mode));
	savedata_forget_sfo();
	result = savelist_set_request(&dlg.request);

	INFO_LOG(LOG_sceUtility, "sceUtilitySavedataInitStart(%08x) - %s (%d)", address, mode < ARRAY_SIZE(mode_names) ? mode_names[mode] : "UNKNOWN", mode);
	savedata_key(key, &dlg.request);
	INFO_LOG(LOG_sceUtility, "sceUtilitySavedataInitStart(%08x) : Game key (hex): %s", address, key);
	DEBUG_LOG(LOG_sceUtility, "Title: %.13s Save: %.20s File: %.13s", dlg.request.gameName, dlg.request.saveName, dlg.request.fileName);

	save_dialog.yes_no_choice = 1;
	dlg.selected              = savelist_is_multiple(&dlg.request) ? savelist_focus() : 0;
	dlg.display               = first_display(mode);
	savedata_forget_sfo();
	if (dlg.display < 0)
	{
		/* Return 0 should allow the game to continue, but missing function must be implemented and
		 * returning the right value or the game can block. */
		ERROR_LOG(LOG_sceUtility, "Load/Save function %d not coded.", mode);
		dlg.request.common.result = 0;
		dlg.display               = DS_NONE;
		dialog_start_init(&save_dialog, INIT_DELAY_US);
		return 0;
	}

	if (result < 0)
		dialog_start_shutdown(&save_dialog, SHUTDOWN_DELAY_US);
	else
		dialog_start_init(&save_dialog, INIT_DELAY_US);

	dialog_init_common(&save_dialog);
	dialog_update_buttons(&save_dialog);
	dialog_start_fade(&save_dialog, true);

	INFO_LOG(LOG_sceUtility, "Return value: %d", result);
	return result;
}

/* Drawing */

static void draw_banner(const char *title)
{
	ppge_style_t style;

	PPGeDrawRect(0, 0, 480, 23, dialog_color(&save_dialog, 0x65636358));
	dialog_text_style(&save_dialog, &style, PPGE_ALIGN_VCENTER, 0.6f);
	style.has_shadow = false;
	/* TODO: Draw a hexagon icon */
	PPGeDrawImage(10, 6, 12.0f, 12.0f, 1, 10, 1, 10, 10, 10, dialog_color(&save_dialog, 0xFFFFFFFF));
	PPGeDrawText(translate_dialog(title, NULL), 30, 11, &style);
}

/* An icon in the middle of a place that is w wide, which gets how wide it is. How far it's from the left of that. */
static float set_icon(ppge_image_t *icon, float *w, float h)
{
	const float scale = h / (float)icon->height;
	const int width   = (int)(icon->width * scale);
	const float pad   = (*w - width) / 2;

	ppge_image_set_texture(icon);
	*w = (float)width;
	return pad;
}

/* The PSP draws save icons over black, so their transparent parts come out black (#22280). */
static void draw_icon(const ppge_image_t *icon, float x, float y, float w, float h, u32 color)
{
	PPGeDrawRect(x, y, x + w, y + h, dialog_color(&save_dialog, 0xFF000000));
	PPGeDrawImage(x, y, w, h, 0, 0, 1, 1, icon->width, icon->height, color);
}

static bool has_icon(const save_info_t *save)
{
	return save->texture && ppge_image_valid(save->texture);
}

static void draw_list(void)
{
	int i;

	for (i = 0; i < savelist_count(); i++)
	{
		const save_info_t *save = savelist_get(i);
		const bool selected     = i == dlg.selected;
		float x                 = selected ? 27.0f : 58.5f;
		float y                 = 97.0f;
		float w                 = selected ? 144.0f : 81.0f;
		const float h           = selected ? 80.0f : 45.0f;

		if (i < dlg.selected)
			y -= 13 + 45 * (dlg.selected - i);
		else if (i > dlg.selected)
			y += 48 + 45 * (i - dlg.selected);
		/* Skip if it's well outside the screen. */
		if (y > 472.0f || y < -200.0f)
			continue;

		if (has_icon(save))
		{
			x += (int)set_icon(save->texture, &w, h);
			draw_icon(save->texture, x, y, w, h, dialog_color(&save_dialog, save->size == 0 ? 0xFF777777 : 0xFFFFFFFF));
		}
		else
			PPGeDrawRect(x, y, x + w, y + h, 0x88666666);
		if (selected)
		{
			const float b   = 1.2f;
			const u32 color = dialog_color(&save_dialog, 0xD0FFFFFF);

			PPGeDrawRect(x - b, y - b, x + w + b, y, color);
			PPGeDrawRect(x - b, y, x, y + h, color);
			PPGeDrawRect(x - b, y + h, x + w + b, y + h + b, color);
			PPGeDrawRect(x + w, y, x + w + b, y + h, color);
		}
		PPGeSetDefaultTexture();
	}

	if ((dialog_pressed(&save_dialog, CTRL_UP) || dialog_held(&save_dialog, CTRL_UP, &dlg.up_held, 30, 10)) && dlg.selected > 0)
		dlg.selected--;
	else if ((dialog_pressed(&save_dialog, CTRL_DOWN) || dialog_held(&save_dialog, CTRL_DOWN, &dlg.down_held, 30, 10)) && dlg.selected < savelist_count() - 1)
		dlg.selected++;
}

static void draw_selected_icon(bool as_new)
{
	const save_info_t *save = savelist_get(dlg.selected);
	const u32 color         = dialog_color(&save_dialog, save->size == 0 && !as_new ? 0xFF777777 : 0xFFFFFFFF);
	float w                 = 144.0f;

	if (has_icon(save))
	{
		const float x = 27 + set_icon(save->texture, &w, 80.0f);

		draw_icon(save->texture, x, 97.0f, w, 80.0f, color);
	}
	else
	{
		PPGeDisableTexture();
		PPGeDrawImage(27, 97, w, 80, 0, 0, 1, 1, 256, 256, color);
	}
	PPGeSetDefaultTexture();
}

#define TIME_SIZE 40

static void format_time(char out[TIME_SIZE], const struct tm *t)
{
	if (config_time_format() == 1)
		snprintf(out, TIME_SIZE, "%02d:%02d %s", t->tm_hour % 12 == 0 ? 12 : t->tm_hour % 12, t->tm_min, t->tm_hour >= 12 ? "PM" : "AM");
	else
		snprintf(out, TIME_SIZE, "%02d:%02d", t->tm_hour, t->tm_min);
}

static void format_date(char out[TIME_SIZE], const struct tm *t)
{
	const int year  = t->tm_year + 1900;
	const int month = t->tm_mon + 1;

	switch (config_date_format())
	{
		case 1:
			snprintf(out, TIME_SIZE, "%02d/%02d/%04d", month, t->tm_mday, year);
			break;
		case 2:
			snprintf(out, TIME_SIZE, "%02d/%02d/%04d", t->tm_mday, month, year);
			break;
		default:
			snprintf(out, TIME_SIZE, "%04d/%02d/%02d", year, month, t->tm_mday);
			break;
	}
}

/* Next to the list */
static void draw_list_info(void)
{
	const save_info_t *save = savelist_get(dlg.selected);
	ppge_style_t style, title_style;

	dialog_text_style(&save_dialog, &title_style, PPGE_ALIGN_LEFT, 0.55f);
	if (save->broken || save->size == 0)
	{
		dialog_text_style(&save_dialog, &style, PPGE_ALIGN_VCENTER, 0.6f);
		PPGeDrawText(translate_dialog(save->broken ? "Corrupted Data" : "NEW DATA", NULL), 180, 136, &style);
		if (save->broken)
			PPGeDrawText(save->title, 175, 159, &title_style);
	}
	else
	{
		char time[TIME_SIZE], date[TIME_SIZE], text[128];

		format_time(time, &save->modif_time);
		format_date(date, &save->modif_time);
		snprintf(text, sizeof(text), "%s   %s  %lld KB", date, time, (long long)(save->size / 1024));

		PPGeDrawRect(180, 136, 480, 137, dialog_color(&save_dialog, 0xFFFFFFFF));
		dialog_text_style(&save_dialog, &style, PPGE_ALIGN_BOTTOM, 0.6f);
		style.color = dialog_color(&save_dialog, 0xFFC0C0C0);
		PPGeDrawText(save->title, 180, 136, &style);
		dialog_text_style(&save_dialog, &style, PPGE_ALIGN_LEFT, 0.5f);
		PPGeDrawText(text, 180, 137, &style);
		PPGeDrawText(save->saveTitle, 175, 159, &title_style);
		PPGeDrawTextWrapped(save->saveDetail, 175, 181, 480 - 175, 250 - 181, &style);
	}
}

/* Below the icon */
static void draw_selected_info(bool as_new)
{
	const save_info_t *save = savelist_get(dlg.selected);
	const char *title       = save->saveTitle;
	struct tm t             = save->modif_time;
	u32 size                = (u32)save->size;
	char time[TIME_SIZE], date[TIME_SIZE], text[256];
	ppge_style_t style;

	if (as_new || save->size == 0)
	{
		PSPTimeval now;

		__RtcTimeOfDay(&now);
		host_local_time(now.tv_sec, &t);
		title = dlg.request.sfoParam.savedataTitle;
		/* TODO: Account for icon, etc., etc. */
		size  = dlg.request.dataSize;
	}

	format_time(time, &t);
	format_date(date, &t);
	snprintf(text, sizeof(text), "%.*s\n%s  %s\n%u KB", PPGeTextLength(title, 128), title, date, time, size / 1024);
	dialog_text_style(&save_dialog, &style, PPGE_ALIGN_LEFT, 0.5f);
	PPGeDrawText(text, 8, 200, &style);
}

#define MESSAGE_SCALE 0.55f
#define MESSAGE_WIDTH 254

static void draw_message(const char *text, bool yes_no)
{
	ppge_style_t style;
	float y = 136.0f;
	float h, half;

	dialog_text_style(&save_dialog, &style, PPGE_ALIGN_CENTER, MESSAGE_SCALE);
	PPGeMeasureText(NULL, &h, text, MESSAGE_SCALE, PPGE_LINE_WRAP_WORD, MESSAGE_WIDTH);
	half = h / 2.0f;
	if (yes_no)
	{
		const char *yes   = translate_dialog("Yes", NULL);
		const char *no    = translate_dialog("No", NULL);
		const bool chosen = save_dialog.yes_no_choice == 1;
		const float x     = chosen ? 302.0f : 366.0f;
		float w, choice_y;

		PPGeMeasureText(&w, &h, chosen ? yes : no, MESSAGE_SCALE, PPGE_LINE_NONE, 0);
		w        = w / 2.0f + 5.5f;
		h       /= 2.0f;
		choice_y = y + half + 4.0f;
		half    += h + 4.0f;
		y        = 132.0f - h;
		PPGeDrawRect(x - w, choice_y - h, x + w, choice_y + h, dialog_color(&save_dialog, 0x40C0C0C0));
		PPGeDrawText(yes, 302.0f, choice_y, &style);
		PPGeDrawText(no, 366.0f, choice_y, &style);
		if (dialog_pressed(&save_dialog, CTRL_LEFT) && save_dialog.yes_no_choice == 0)
			save_dialog.yes_no_choice = 1;
		else if (dialog_pressed(&save_dialog, CTRL_RIGHT) && chosen)
			save_dialog.yes_no_choice = 0;
	}
	PPGeDrawTextWrapped(text, 334.0f, y, MESSAGE_WIDTH, 0, &style);
	PPGeDrawRect(202.0f, 122.0f - half, 466.0f, 123.0f - half, dialog_color(&save_dialog, 0xFFFFFFFF));
	PPGeDrawRect(202.0f, 150.0f + half, 466.0f, 151.0f + half, dialog_color(&save_dialog, 0xFFFFFFFF));
}

static void draw_screen(const screen_t *screen)
{
	dialog_start_draw(&save_dialog);
	if (screen->show & SHOW_LIST)
	{
		draw_list();
		draw_list_info();
	}
	if (screen->show & SHOW_ICON)
	{
		draw_selected_icon((screen->show & SHOW_NEW_ICON) != 0);
		draw_selected_info((screen->show & SHOW_NEW_INFO) != 0);
	}
	if (screen->message)
		draw_message(translate_dialog(screen->message, screen->text), (screen->show & SHOW_YES_NO) != 0);
	if (screen->buttons)
		dialog_draw_buttons(&save_dialog, screen->buttons, NULL);
	draw_banner(screen->title);
}

/* Files */

/* For a request that shows nothing. Its result */
static int run_mode(SceUtilitySavedataParam *request, const char *save, const char *delete_dir)
{
	char name[SAVE_NAME_SIZE];
	int result;

	switch (request->mode)
	{
		case SCE_UTILITY_SAVEDATA_TYPE_AUTOLOAD:
			return savedata_load(request, save, true);
		case SCE_UTILITY_SAVEDATA_TYPE_AUTOSAVE:
			return savedata_save(request, save, true);
		case SCE_UTILITY_SAVEDATA_TYPE_SIZES:
			return savedata_get_sizes(request);
		case SCE_UTILITY_SAVEDATA_TYPE_LIST:
			savedata_get_list(request);
			return 0;
		case SCE_UTILITY_SAVEDATA_TYPE_FILES:
			savelist_name(name, 0);
			return savedata_get_files(request, dlg.address, name);
		case SCE_UTILITY_SAVEDATA_TYPE_GETSIZE:
			result = savedata_get_size(request) ? 0 : (int)SCE_UTILITY_SAVEDATA_ERROR_RW_NO_DATA;
			/* TODO: According to JPCSP, should test/verify this part but seems edge casey. */
			return MemoryStick_State() == PSP_MEMORYSTICK_STATE_INSERTED ? result : (int)SCE_UTILITY_SAVEDATA_ERROR_RW_NO_MEMSTICK;
		case SCE_UTILITY_SAVEDATA_TYPE_DELETEDATA:
			return savedata_delete(request, delete_dir) ? 0 : (int)SCE_UTILITY_SAVEDATA_ERROR_RW_NO_DATA;
		case SCE_UTILITY_SAVEDATA_TYPE_AUTODELETE:
			return savedata_delete(request, delete_dir) ? 0 : (int)SCE_UTILITY_SAVEDATA_ERROR_DELETE_NO_DATA;
		/* TODO: Should reset the directory's other files. */
		case SCE_UTILITY_SAVEDATA_TYPE_MAKEDATA:
		case SCE_UTILITY_SAVEDATA_TYPE_MAKEDATASECURE:
			result = savedata_save(request, save, request->mode == SCE_UTILITY_SAVEDATA_TYPE_MAKEDATASECURE);
			return result == (int)SCE_UTILITY_SAVEDATA_ERROR_SAVE_MS_NOSPACE ? (int)SCE_UTILITY_SAVEDATA_ERROR_RW_MEMSTICK_FULL : result;
		case SCE_UTILITY_SAVEDATA_TYPE_WRITEDATA:
		case SCE_UTILITY_SAVEDATA_TYPE_WRITEDATASECURE:
			return savedata_save(request, save, request->mode == SCE_UTILITY_SAVEDATA_TYPE_WRITEDATASECURE);
		case SCE_UTILITY_SAVEDATA_TYPE_READDATA:
		case SCE_UTILITY_SAVEDATA_TYPE_READDATASECURE:
			result = savedata_load(request, save, request->mode == SCE_UTILITY_SAVEDATA_TYPE_READDATASECURE);
			if (result == (int)SCE_UTILITY_SAVEDATA_ERROR_LOAD_DATA_BROKEN)
				return SCE_UTILITY_SAVEDATA_ERROR_RW_DATA_BROKEN;
			if (result == (int)SCE_UTILITY_SAVEDATA_ERROR_LOAD_NO_DATA)
				return SCE_UTILITY_SAVEDATA_ERROR_RW_NO_DATA;
			return result;
		case SCE_UTILITY_SAVEDATA_TYPE_ERASE:
		case SCE_UTILITY_SAVEDATA_TYPE_ERASESECURE:
			return savedata_delete_file(request);
		default:
			return request->common.result;
	}
}

/* Does what the display says, on a copy of the request. */
static void start_io(void)
{
	SceUtilitySavedataParam *request = &dlg.io_request;
	char save[SAVE_NAME_SIZE];

	dlg.io_action  = dlg.display;
	dlg.io_display = dlg.display;
	dlg.io_start   = dlg.request;
	dlg.io_request = dlg.request;
	savelist_name(save, savelist_is_multiple(request) ? dlg.selected : -1);

	savedata_forget_sfo();
	switch (dlg.io_action)
	{
		case DS_LOAD_LOADING:
			request->common.result = savedata_load(request, save, true);
			dlg.io_display         = request->common.result == 0 ? DS_LOAD_DONE : DS_LOAD_FAILED;
			break;
		case DS_SAVE_SAVING:
			dlg.io_display = savedata_save(request, save, true) == 0 ? DS_SAVE_DONE : DS_SAVE_FAILED;
			break;
		case DS_DELETE_DELETING:
			/* What should the result be if it fails? */
			dlg.io_display = DS_DELETE_FAILED;
			if (savedata_delete(request, savelist_get(dlg.selected)->dir))
			{
				request->common.result = 0;
				dlg.io_display         = DS_DELETE_DONE;
			}
			break;
		default:
			request->common.result = run_mode(request, save, savelist_get(savelist_selected())->dir);
			break;
	}
	savedata_forget_sfo();
	dlg.io_status = IO_READY;
}

/* Takes the results of that, if there are any. */
static void finish_io(void)
{
	const u8 *before = (const u8 *)&dlg.io_start;
	const u8 *after  = (const u8 *)&dlg.io_request;
	u8 *live         = (u8 *)&dlg.request;
	size_t i;

	if (dlg.io_status != IO_READY)
		return;

	/* Only what changed: the game may have changed its request meanwhile. */
	for (i = 0; i < sizeof(dlg.request); i++)
		if (after[i] != before[i])
			live[i] = after[i];

	if (dlg.io_action != DS_NONE)
	{
		dlg.display = dlg.io_display;
		/* Show what was saved or deleted in the list. */
		if (dlg.display == DS_SAVE_DONE || dlg.display == DS_DELETE_DONE)
			savelist_set_request(savelist_request());
	}
	dlg.io_status = IO_DONE;
}

/* Input */

static void leave(void)
{
	dialog_start_fade(&save_dialog, false);
}

static void leave_with(int result)
{
	dlg.request.common.result = result;
	leave();
}

static void act(int display)
{
	dlg.display = display;
	start_io();
}

static void press_buttons(void)
{
	const bool ok     = dialog_pressed(&save_dialog, save_dialog.ok_button);
	const bool cancel = dialog_pressed(&save_dialog, save_dialog.cancel_button);
	const bool no     = cancel || (ok && save_dialog.yes_no_choice == 0);
	const u32 mode    = dlg.request.mode;
	const bool listed = mode == SCE_UTILITY_SAVEDATA_TYPE_LISTDELETE || mode == SCE_UTILITY_SAVEDATA_TYPE_LISTALLDELETE;

	switch (dlg.display)
	{
		case DS_SAVE_LIST_CHOICE:
			if (cancel)
				leave_with(SCE_UTILITY_DIALOG_RESULT_CANCEL);
			else if (ok && savelist_get(dlg.selected)->size > 0)
			{
				save_dialog.yes_no_choice = 0;
				dlg.display               = DS_SAVE_CONFIRM_OVERWRITE;
			}
			else if (ok)
				act(DS_SAVE_SAVING);
			break;
		case DS_SAVE_CONFIRM:
			if (no)
				leave_with(SCE_UTILITY_DIALOG_RESULT_CANCEL);
			else if (ok)
				act(DS_SAVE_SAVING);
			break;
		case DS_SAVE_CONFIRM_OVERWRITE:
			if (no && mode != SCE_UTILITY_SAVEDATA_TYPE_SAVE)
				dlg.display = DS_SAVE_LIST_CHOICE;
			else if (no)
				leave_with(SCE_UTILITY_DIALOG_RESULT_CANCEL);
			else if (ok)
				act(DS_SAVE_SAVING);
			break;
		case DS_SAVE_FAILED:
			/* Go back to the list so they can try again. */
			if (cancel && mode != SCE_UTILITY_SAVEDATA_TYPE_SAVE)
				dlg.display = DS_SAVE_LIST_CHOICE;
			else if (cancel)
				leave_with(SCE_UTILITY_DIALOG_RESULT_CANCEL);
			break;

		case DS_LOAD_LIST_CHOICE:
			if (cancel)
				leave_with(SCE_UTILITY_DIALOG_RESULT_CANCEL);
			else if (ok)
				act(DS_LOAD_LOADING);
			break;
		case DS_LOAD_CONFIRM:
			if (no)
				leave_with(SCE_UTILITY_DIALOG_RESULT_CANCEL);
			else if (ok)
				act(DS_LOAD_LOADING);
			break;
		case DS_LOAD_FAILED:
			/* Go back to the list so they can try again. */
			if (cancel && mode != SCE_UTILITY_SAVEDATA_TYPE_LOAD)
				dlg.display = DS_LOAD_LIST_CHOICE;
			else if (cancel)
				leave();
			break;
		case DS_LOAD_NODATA:
			if (cancel)
				leave_with(SCE_UTILITY_SAVEDATA_ERROR_LOAD_NO_DATA);
			break;

		case DS_SAVE_DONE:
		case DS_LOAD_DONE:
			/* The PSP only allows cancel, but that's generally not great UX. Allowing OK after a load
			 * makes it quicker for most users to get into the actual game. */
			if (cancel || (ok && dlg.display == DS_LOAD_DONE))
			{
				/* Set the save to use for autosave and autoload */
				savelist_select(savelist_get(dlg.selected)->idx);
				leave_with(SCE_UTILITY_DIALOG_RESULT_SUCCESS);
			}
			break;

		case DS_DELETE_LIST_CHOICE:
			if (cancel)
				leave_with(SCE_UTILITY_DIALOG_RESULT_CANCEL);
			else if (ok)
			{
				save_dialog.yes_no_choice = 0;
				dlg.display               = DS_DELETE_CONFIRM;
			}
			break;
		case DS_DELETE_CONFIRM:
			if (no && listed)
				dlg.display = DS_DELETE_LIST_CHOICE;
			else if (no)
				leave_with(SCE_UTILITY_DIALOG_RESULT_CANCEL);
			else if (ok)
				act(DS_DELETE_DELETING);
			break;
		case DS_DELETE_FAILED:
			if (cancel && listed)
				dlg.display = DS_DELETE_LIST_CHOICE;
			else if (cancel)
				leave();
			break;
		case DS_DELETE_DONE:
			if (!cancel)
				break;
			if (savelist_count() == 0)
				dlg.display = DS_DELETE_NODATA;
			else if (listed)
			{
				dlg.selected = MIN(dlg.selected, savelist_count() - 1);
				dlg.display  = DS_DELETE_LIST_CHOICE;
			}
			else
				leave_with(SCE_UTILITY_DIALOG_RESULT_SUCCESS);
			break;
		case DS_DELETE_NODATA:
			if (cancel)
				leave_with(SCE_UTILITY_SAVEDATA_ERROR_DELETE_NO_DATA);
			break;
		default:
			break;
	}
}

static int save_update(int speed)
{
	const u8 *live;
	u32 size;

	if (dialog_get_status(&save_dialog) != SCE_UTILITY_STATUS_RUNNING)
		return SCE_ERROR_UTILITY_INVALID_STATUS;

	if (!savelist_request())
	{
		dialog_start_shutdown(&save_dialog, SHUTDOWN_DELAY_US);
		return 0;
	}

	/* We're actually done, we're just waiting to tell the game that. */
	if (save_dialog.pending_status != SCE_UTILITY_STATUS_RUNNING)
		return 0;

	/* The game may have changed the struct.  This happens in "Where Is My Heart?"
	 * TODO: Cut down on preloading?  This rebuilds the list from scratch. */
	size = MIN(ReadUnchecked_U32(dlg.address), sizeof(dlg.original));
	live = GetPointerRangeOrException(dlg.address, size);
	if (live && memcmp(live, &dlg.original, size) != 0)
	{
		read_request(size);
		savelist_set_request(&dlg.request);
	}

	savedata_forget_sfo();
	dialog_update_buttons(&save_dialog);
	dialog_update_fade(&save_dialog, speed);
	dialog_update_common(&save_dialog);

	if (dlg.display > DS_NONE && dlg.display < DS_COUNT)
	{
		const screen_t *screen = &screens[dlg.display];

		/* The dialog keeps drawing this until the results are taken. */
		if (!screen->buttons)
			finish_io();
		draw_screen(screen);
		if (screen->buttons)
			press_buttons();
		PPGeEnd();
	}
	else if (dlg.display == DS_NONE && dlg.io_status == IO_NONE)
		start_io();
	else
	{
		if (dlg.display == DS_NONE)
			finish_io();
		dialog_change_status(&save_dialog, SCE_UTILITY_STATUS_FINISHED, 0);
	}

	if (dialog_is_finished(&save_dialog))
		MemcpyToGuest(dlg.address, &dlg.request, MIN(dlg.request.common.size, sizeof(dlg.request)));
	savedata_forget_sfo();
	return 0;
}

static int save_shutdown(bool force)
{
	if (dialog_get_status(&save_dialog) != SCE_UTILITY_STATUS_FINISHED && !force)
		return SCE_ERROR_UTILITY_INVALID_STATUS;

	dlg.io_status = IO_NONE;
	dialog_shut_down(&save_dialog, force);
	if (!force)
		dialog_start_shutdown(&save_dialog, SHUTDOWN_DELAY_US);
	savelist_set_request(NULL);
	savedata_forget_sfo();
	/* It's only forced when the game ends. */
	if (force)
		savelist_reset();
	return 0;
}

static void save_reset(void)
{
	memset(&dlg, 0, sizeof(dlg));
	savelist_reset();
	savedata_forget_sfo();
}

/* Version 4 of the dialog's state (never in a release) kept what was to be written to PSP memory until the
 * results were taken. Late is better than never. */
static void old_writes_do_state(PointerWrap *p)
{
	u32 count = 0;

	if (!state_section(p, "SavedataMemory", 1, 1))
		return;
	STATE_DO(p, count);
	for (; count > 0 && !state_failed(p); count--)
	{
		u32 address = 0;
		char tag[2];
		const u8 *data;
		int size;

		STATE_DO(p, address);
		state_string(p, tag, sizeof(tag));
		size = state_count(p, 0, 1);
		data = state_lend(p, size);
		if (data && state_loading(p) && IsValidRange(address, size))
			MemcpyToGuest(address, data, size);
	}
	state_section_end(p, "SavedataMemory");
}

static void save_do_state(PointerWrap *p)
{
	bool has_request = savelist_request() != NULL;
	int version;

	dialog_do_state(p, &save_dialog);

	/* Version 3 has the status of the files, or a state that was taken while they were in use would
	 * restart that. Version 4 keeps the results that haven't been taken yet. Version 6 keeps what the game had
	 * as its request, or the first update after a load would read it again and lose the results in it. */
	version = state_section(p, "PSPSaveDialog", 1, 6);
	if (!version)
		return;

	STATE_DO(p, dlg.display);
	savelist_do_state(p);
	STATE_DO(p, dlg.request);
	STATE_DO(p, has_request);
	if (has_request && state_loading(p))
		savelist_set_request(&dlg.request);
	STATE_DO(p, dlg.address);
	STATE_DO(p, dlg.selected);
	STATE_DO(p, save_dialog.yes_no_choice);
	if (version >= 3)
		STATE_DO(p, dlg.io_status);
	else
		dlg.io_status = IO_NONE;
	if (version >= 4)
	{
		STATE_DO(p, dlg.io_action);
		STATE_DO(p, dlg.io_display);
		STATE_DO(p, dlg.io_request);
		STATE_DO(p, dlg.io_start);
	}
	if (version == 4)
		old_writes_do_state(p);
	if (version >= 6)
		STATE_DO(p, dlg.original);
	else if (state_loading(p))
	{
		/* Best guess: what the game's request holds now, the way an update reads it. */
		memset(&dlg.original, 0, sizeof(dlg.original));
		if (IsValidRange(dlg.address, 4))
		{
			const u32 size = MIN(ReadUnchecked_U32(dlg.address), sizeof(dlg.original));

			if (IsValidRange(dlg.address, size))
				MemcpyFromGuest(&dlg.original, dlg.address, size);
		}
	}
	state_section_end(p, "PSPSaveDialog");
}

static pspUtilityDialogCommon *save_common(void)
{
	return savelist_request() ? &dlg.request.common : NULL;
}

static const psp_dialog_ops_t ops =
{
	UTILITY_DIALOG_SAVEDATA,
	false,
	save_reset,
	save_init,
	save_update,
	save_shutdown,
	save_do_state,
	save_common,
	NULL
};

psp_dialog_t save_dialog = { &ops };
