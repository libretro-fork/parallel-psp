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
#include <retro_miscellaneous.h>

#include "Common/LogC.h"
#include "Core/Dialog/PSPDialog.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/MemMapC.h"

enum
{
	SCE_UTILITY_SCREENSHOT_TYPE_GUI  = 0,
	SCE_UTILITY_SCREENSHOT_TYPE_AUTO = 1,
	SCE_UTILITY_SCREENSHOT_TYPE_SAVE = 2,
	SCE_UTILITY_SCREENSHOT_TYPE_VIEW = 3,

	/* Names are just guesses based on status value behavior. */
	SCE_UTILITY_SCREENSHOT_TYPE_CONT_START  = 100,
	SCE_UTILITY_SCREENSHOT_TYPE_CONT_FINISH = 101,
	SCE_UTILITY_SCREENSHOT_TYPE_CONT_STOP   = 102
};

typedef struct
{
	pspUtilityDialogCommon common;
	s32 mode;
	/* TODO */
} screenshot_request_t;

static u32 request_ptr;
static int mode;

static pspUtilityDialogCommon *screenshot_common(void)
{
	screenshot_request_t *request = GUEST_PTR(screenshot_request_t, request_ptr);

	return request ? &request->common : NULL;
}

static void screenshot_reset(void)
{
	request_ptr = 0;
	mode        = 0;
}

static int screenshot_init(u32 address)
{
	static const u32 sizes[] = { 436, 928, 932 };
	psp_dialog_t *dialog     = &screenshot_dialog;
	int error;

	/* Already running */
	if (dialog->status != SCE_UTILITY_STATUS_NONE && dialog->status != SCE_UTILITY_STATUS_SHUTDOWN)
	{
		ERROR_LOG(LOG_HLE, "sceUtilityScreenshotInitStart(%08x): invalid status", address);
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	}

	error = dialog_check_request(address, sizes, ARRAY_SIZE(sizes));
	if (error < 0)
	{
		ERROR_LOG(LOG_HLE, "sceUtilityScreenshotInitStart(%08x): bad request: %08x", address, error);
		return error;
	}
	request_ptr = address;
	mode        = GUEST_PTR(screenshot_request_t, address)->mode;

	dialog_change_status(dialog, SCE_UTILITY_STATUS_INITIALIZE, 0);
	dialog_init_common(dialog);
	return 0;
}

static int screenshot_update(int speed)
{
	psp_dialog_t *dialog = &screenshot_dialog;

	(void)speed;
	if (dialog->status == SCE_UTILITY_STATUS_NONE)
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	dialog_update_common(dialog);
	switch (dialog->status)
	{
		case SCE_UTILITY_STATUS_INITIALIZE:
			dialog_change_status(dialog, SCE_UTILITY_STATUS_RUNNING, 0);
			break;
		case SCE_UTILITY_STATUS_RUNNING:
			if (mode == SCE_UTILITY_SCREENSHOT_TYPE_CONT_START)
				dialog_change_status(dialog, SCE_UTILITY_STATUS_SCREENSHOT_UNKNOWN, 0);
			else
				dialog_change_status(dialog, SCE_UTILITY_STATUS_FINISHED, 0);
			break;
		case SCE_UTILITY_STATUS_FINISHED:
			dialog_change_status(dialog, SCE_UTILITY_STATUS_SHUTDOWN, 0);
			break;
		default:
			break;
	}
	return 0;
}

static int screenshot_shutdown(bool force)
{
	/* TODO: Only from FINISHED, like the other dialogs? The update moves on to SHUTDOWN by itself here. */
	if (!force && screenshot_dialog.status == SCE_UTILITY_STATUS_NONE)
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	dialog_shut_down(&screenshot_dialog, force);
	return 0;
}

int screenshot_cont_start(void)
{
	/* Based on JPCSP http://code.google.com/p/jpcsp/source/detail?r=3381 */
	if (screenshot_dialog.status != SCE_UTILITY_STATUS_SCREENSHOT_UNKNOWN)
		return SCE_ERROR_UTILITY_INVALID_STATUS;

	/* Check with JPCSPTrace log of Dream Club Portable */
	dialog_change_status(&screenshot_dialog, SCE_UTILITY_STATUS_FINISHED, 0);
	return 0;
}

static void screenshot_do_state(PointerWrap *p)
{
	int ver;

	dialog_do_state(p, &screenshot_dialog);
	ver = state_section(p, "PSPScreenshotDialog", 0, 2);
	if (!ver)
		return;
	STATE_DO(p, mode);
	if (ver >= 2)
		STATE_DO(p, request_ptr);
	state_section_end(p, "PSPScreenshotDialog");
}

/* TODO: Manage status correctly. */
static bool screenshot_auto_status(void)
{
	return true;
}

static const psp_dialog_ops_t ops =
{
	UTILITY_DIALOG_SCREENSHOT,
	false,
	screenshot_reset,
	screenshot_init,
	screenshot_update,
	screenshot_shutdown,
	screenshot_do_state,
	screenshot_common,
	screenshot_auto_status
};

psp_dialog_t screenshot_dialog = { &ops };
