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
/* Stands in for a utility dialog we don't implement (GameSharing). It goes through the real
 * lifecycle - INIT, RUNNING, FINISHED, SHUTDOWN, NONE - and on the first frame reports that
 * the user backed out, so a game takes its "cancelled" path instead of waiting forever. */

#include <retro_miscellaneous.h>

#include "Core/Dialog/PSPDialog.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/MemMapC.h"

/* Rough guesses, like the other dialogs'. */
#define INIT_DELAY_US     200000
#define SHUTDOWN_DELAY_US 2000

static u32 request_ptr;

static pspUtilityDialogCommon *placeholder_common(void)
{
	return GUEST_PTR(pspUtilityDialogCommon, request_ptr);
}

static void placeholder_reset(void)
{
	request_ptr = 0;
}

static int placeholder_init(u32 address)
{
	static const u32 sizes[] = { 0x50, 0x54, 0x64 };
	psp_dialog_t *dialog     = &game_sharing_dialog;
	int error;

	if (dialog->status != SCE_UTILITY_STATUS_NONE)
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	error = dialog_check_request(address, sizes, ARRAY_SIZE(sizes));
	if (error < 0)
		return error;
	request_ptr = address;

	dialog_start_init(dialog, INIT_DELAY_US);
	dialog_init_common(dialog);
	return 0;
}

static int placeholder_update(int speed)
{
	psp_dialog_t *dialog           = &game_sharing_dialog;
	pspUtilityDialogCommon *common = placeholder_common();

	(void)speed;
	if (dialog->status != SCE_UTILITY_STATUS_RUNNING)
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	if (common)
		common->result = SCE_UTILITY_DIALOG_RESULT_CANCEL;
	dialog_change_status(dialog, SCE_UTILITY_STATUS_FINISHED, 0);
	return 0;
}

static int placeholder_shutdown(bool force)
{
	return dialog_finish(&game_sharing_dialog, force, SHUTDOWN_DELAY_US);
}

static void placeholder_do_state(PointerWrap *p)
{
	dialog_do_state(p, &game_sharing_dialog);
	if (!state_section(p, "PSPPlaceholderDialog", 1, 1))
		return;
	STATE_DO(p, request_ptr);
	state_section_end(p, "PSPPlaceholderDialog");
}

static const psp_dialog_ops_t ops =
{
	UTILITY_DIALOG_GAMESHARING,
	false,
	placeholder_reset,
	placeholder_init,
	placeholder_update,
	placeholder_shutdown,
	placeholder_do_state,
	placeholder_common,
	NULL
};

psp_dialog_t game_sharing_dialog = { &ops };
