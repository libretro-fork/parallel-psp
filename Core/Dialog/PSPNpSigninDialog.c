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
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/Data/Text/Translate.h"
#include "Common/LogOnce.h"
#include "Core/CoreTimingC.h"
#include "Core/Dialog/PSPDialog.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/sceNp.h"
#include "Core/MemMapC.h"

/* Needs testing. */
#define INIT_DELAY_US     200000
#define SHUTDOWN_DELAY_US 501000
/* A made up delay, to give the player a chance to read the text */
#define RUNNING_DELAY_US  1000000

typedef struct
{
	pspUtilityDialogCommon common;
	/* Initially all zero? Or is there a possibility for one of these unknown to be a buffer to a packet data if it wasn't null? */
	s32 status;       /* NP_SIGNIN_STATUS_* */
	s32 unknown1;
	s32 unknown2;
	s32 unknown3;
} np_signin_request_t;

static np_signin_request_t request;
static u32 request_ptr;
static u64 start_time;
static int step;

static pspUtilityDialogCommon *np_signin_common(void)
{
	return &request.common;
}

static void np_signin_reset(void)
{
	memset(&request, 0, sizeof(request));
	request_ptr = 0;
	start_time  = 0;
	step        = 0;
}

static int np_signin_init(u32 address)
{
	static const u32 sizes[] = { 0x40 };
	psp_dialog_t *dialog     = &np_signin_dialog;
	int error;

	/* Already running */
	if (dialog->status != SCE_UTILITY_STATUS_NONE)
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	error = dialog_check_request(address, sizes, ARRAY_SIZE(sizes));
	if (error < 0)
		return error;
	if (!dialog_read_request(address, &request, sizeof(request)))
		return SCE_KERNEL_ERROR_BAD_ARGUMENT;  /* untested, it's misaligned */
	request_ptr = address;
	WARN_LOG_ONCE(PSPNpSigninDialogInit, LOG_sceNet, "NpSignin Init Params: %08x, %08x, %08x, %08x", request.status, request.unknown1, request.unknown2, request.unknown3);
	/* An output. The update does nothing unless it's NONE, so a game that reuses its struct would hang. */
	request.status = NP_SIGNIN_STATUS_NONE;

	dialog_start_init(dialog, INIT_DELAY_US);

	/* Eat any keys pressed before the dialog inited. */
	dialog_update_buttons(dialog);
	dialog_init_common(dialog);

	start_time = coretiming_us();
	step       = 0;
	dialog_start_fade(dialog, true);
	return 0;
}

static void draw(void)
{
	psp_dialog_t *dialog = &np_signin_dialog;
	const u64 elapsed    = coretiming_us() - start_time;
	const u32 white      = dialog_color(dialog, 0xFFFFFFFF);

	dialog_start_draw(dialog);
	PPGeDrawRect(0, 0, 480, 272, dialog_color(dialog, 0xC0C8B2AC));
	dialog_draw_banner(dialog, translate_dialog("Sign In", NULL));
	/* TODO: Draw animated circle as processing indicator */
	PPGeDrawImage(456, 248, 20.0f, 20.0f, 1, 10, 1, 10, 10, 10, white);

	/* TODO: Not sure what should happen here.. may be something like this https://pastebin.com/1eW48zBb ? but we can
	 * do test on Open DNAS Server later https://dnas.hashsploit.net/us-gw/ */
	if (step >= 2 && elapsed > RUNNING_DELAY_US)
	{
		/* TODO: Draw OpenDNAS logo */
		PPGeDrawImage(416, 22, 64.0f, 64.0f, 1, 10, 1, 10, 64, 64, white);
		dialog_draw_text(dialog, translate_dialog("PleaseWait", "Please wait..."));
		step++;
	}
	else
	{
		/* Skipping the Select Connection screen since we only have 1 fake profile */
		dialog_draw_text(dialog, translate_dialog("SigninPleaseWait", "Signing in...\nPlease wait."));
	}
	dialog_draw_buttons(dialog, DS_BUTTON_CANCEL, translate_dialog("Cancel", NULL));

	if (step >= 2 && elapsed > RUNNING_DELAY_US * 2)
	{
		if (dialog->pending_status != SCE_UTILITY_STATUS_FINISHED)
		{
			dialog_start_fade(dialog, false);
			dialog_change_status(dialog, SCE_UTILITY_STATUS_FINISHED, SHUTDOWN_DELAY_US);
			step++;
		}
	}
	else if (step == 1 && elapsed > RUNNING_DELAY_US)
	{
		/* Switch to the next message (with DNAS logo) */
		dialog_start_fade(dialog, true);
		step++;
	}
	else if (step == 0)
		step++;

	if (dialog_pressed(dialog, dialog->cancel_button))
	{
		dialog_start_fade(dialog, false);
		dialog_change_status(dialog, SCE_UTILITY_STATUS_FINISHED, SHUTDOWN_DELAY_US);
		request.common.result = SCE_UTILITY_DIALOG_RESULT_ABORT;
		request.status        = NP_SIGNIN_STATUS_CANCELED;
	}

	PPGeEnd();
}

static int np_signin_update(int speed)
{
	psp_dialog_t *dialog = &np_signin_dialog;

	if (dialog->status != SCE_UTILITY_STATUS_RUNNING)
		return SCE_ERROR_UTILITY_INVALID_STATUS;

	dialog_update_buttons(dialog);
	dialog_update_common(dialog);
	if (request.status == NP_SIGNIN_STATUS_NONE)
	{
		dialog_update_fade(dialog, speed);
		draw();
	}

	if (dialog_is_finished(dialog) && request.status != NP_SIGNIN_STATUS_CANCELED)
	{
		npSigninState  = NP_SIGNIN_STATUS_SUCCESS;
		request.status = npSigninState;
	}
	return 0;
}

static int np_signin_shutdown(bool force)
{
	const int error = dialog_finish(&np_signin_dialog, force, SHUTDOWN_DELAY_US);

	if (error < 0)
		return error;
	/* FIXME: This should probably be done at the end of the shutdown, to prevent some games (ie. UNO) from progressing
	 * further while the dialog is still being faded out. */
	if (IsValidAddress(request_ptr))
		MemcpyToGuest(request_ptr, &request, MIN(request.common.size, (u32)sizeof(request)));
	return 0;
}

static void np_signin_do_state(PointerWrap *p)
{
	int ver;

	dialog_do_state(p, &np_signin_dialog);
	ver = state_section(p, "PSPNpSigninDialog", 1, 3);
	if (!ver)
		return;
	STATE_DO(p, request);
	STATE_DO(p, step);
	/* Older states keep this session's address: most likely the same one in the same game. */
	if (ver >= 2)
		STATE_DO(p, request_ptr);
	if (ver >= 3)
		STATE_DO(p, start_time);
	else if (state_loading(p))
		start_time = coretiming_us();
	state_section_end(p, "PSPNpSigninDialog");
}

static const psp_dialog_ops_t ops =
{
	UTILITY_DIALOG_NPSIGNIN,
	false,
	np_signin_reset,
	np_signin_init,
	np_signin_update,
	np_signin_shutdown,
	np_signin_do_state,
	np_signin_common,
	NULL
};

psp_dialog_t np_signin_dialog = { &ops };
