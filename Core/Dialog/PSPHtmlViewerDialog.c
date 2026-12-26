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
/* Stands in for the PSP's web browser: shows the URL the game wants to open.
 *
 * On a PSP the HtmlViewer has its own state, apart from the other dialogs: it doesn't wait for them,
 * and they don't wait for it (utility/dialog/htmlviewer). */

#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#include <compat/strl.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>

#include "Common/Data/Text/Translate.h"
#include "Core/Dialog/PSPDialog.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/MemMapC.h"

/* Guesses. The real browser takes much longer to come up. */
#define INIT_DELAY_US     200000
#define SHUTDOWN_DELAY_US 40000

typedef struct
{
	pspUtilityDialogCommon common;
	u32 mem_addr;
	u32 mem_size;
	s32 unknown1;
	s32 unknown2;
	u32 initial_url;
	u32 num_tabs;
	u32 interface_mode;
	u32 options;
	u32 dl_dir_name;
	u32 dl_file_name;
	u32 ul_dir_name;
	u32 ul_file_name;
	u32 cookie_mode;
	u32 unknown3;
	u32 home_url;
	u32 text_size;
	/* The smallest request (0x70) ends here. */
} html_viewer_request_t;

static u32 request_ptr;
static u32 work_memory;
static bool started;
static char url[2048];

static pspUtilityDialogCommon *html_viewer_common(void)
{
	return GUEST_PTR(pspUtilityDialogCommon, request_ptr);
}

static void html_viewer_reset(void)
{
	/* The memory isn't given back: it belonged to a session that is gone. */
	request_ptr = 0;
	work_memory = 0;
	started     = false;
	url[0]      = '\0';
}

bool html_viewer_has_started(void)
{
	return started;
}

static void read_url(u32 address)
{
	strlcpy(url, IsValidNullTerminatedString(address) ? GetCharPointerUnchecked(address) : "", sizeof(url));
}

static bool is_web_url(void)
{
	const char *c;

	if (!string_starts_with_case_insensitive(url, "http://") && !string_starts_with_case_insensitive(url, "https://"))
		return false;
	for (c = url; *c; c++)
	{
		if ((u8)*c <= 0x20 || (u8)*c >= 0x7F)
			return false;
	}
	return true;
}

static int html_viewer_init(u32 address)
{
	/* From sceUtility_Driver's InitStart for the HtmlViewer, firmware 6.61: the request size says which
	 * firmware's layout it is: 0x70, 0x78 and 0x80 are 2.00 to 2.60, 0x98, 0xA4 and 0xA8 2.70 to 3.00.
	 * The working memory it allocates for the browser depends on that and on bit 0x400 of options. */
	static const u32 sizes[] = { 0x70, 0x78, 0x80, 0x98, 0xA4, 0xA8 };
	psp_dialog_t *dialog     = &html_viewer_dialog;
	const html_viewer_request_t *request;
	u32 size, memory;
	int error;

	if (dialog_get_status(dialog) != SCE_UTILITY_STATUS_NONE)
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	error = dialog_check_request(address, sizes, ARRAY_SIZE(sizes));
	if (error < 0)
		return error;

	request = (const html_viewer_request_t *)GetPointerUnchecked(address);
	size    = request->common.size >= 0x98 && (request->options & 0x400) ? 0x480000 : 0x380000;
	memory  = block_alloc(&userMemory, &size, false, "HtmlViewer");
	if (memory == (u32)-1)
		return SCE_KERNEL_ERROR_MEMBLOCK_ALLOC_FAILED;
	work_memory = memory;
	request_ptr = address;

	read_url(request->initial_url);
	if (!url[0])
		read_url(request->home_url);
	started           = true;
	dialog->scroll    = 0.0f;
	dialog->up_held   = 0;
	dialog->down_held = 0;

	dialog_change_status(dialog, SCE_UTILITY_STATUS_INITIALIZE, 0);
	dialog_change_status(dialog, SCE_UTILITY_STATUS_RUNNING, INIT_DELAY_US);
	dialog_init_common(dialog);
	/* Presses from before (like the one that opened this) mustn't count. */
	dialog_update_buttons(dialog);
	dialog_start_fade(dialog, true);
	return 0;
}

static int html_viewer_update(int speed)
{
	psp_dialog_t *dialog = &html_viewer_dialog;
	ppge_style_t style;

	if (dialog_get_status(dialog) != SCE_UTILITY_STATUS_RUNNING)
		return SCE_ERROR_UTILITY_INVALID_STATUS;

	dialog_update_buttons(dialog);
	dialog_update_common(dialog);
	dialog_update_fade(dialog, speed);

	dialog_start_draw(dialog);
	PPGeDrawRect(0, 0, 480, 272, dialog_color(dialog, 0xC0C8B2AC));
	if (is_web_url())
	{
		char text[sizeof(url) + 256];

		snprintf(text, sizeof(text), "%.250s\n\n%s", translate_dialog("The game wants to open a web page:", NULL), url);
		dialog_draw_text(dialog, text);
	}
	else
		dialog_draw_text(dialog, translate_dialog("The game wants to open a web page, but gave no address.", NULL));

	/* A fixed button, whatever the game's confirm button is: O backs out. */
	dialog_text_style(dialog, &style, PPGE_ALIGN_LEFT, 0.55f);
	PPGeDrawAtlasImage("I_CIRCLE", 321.5f, 256, 11.5f, 11.5f, &style);
	PPGeDrawText(translate_dialog("Back", NULL), 321.5f + 14.5f, 252, &style);

	if (dialog_pressed(dialog, CTRL_CIRCLE))
	{
		pspUtilityDialogCommon *common = html_viewer_common();

		/* As if the player had browsed and then left the browser. */
		if (common)
			common->result = 0;
		dialog_start_fade(dialog, false);
	}

	PPGeEnd();
	return 0;
}

static int html_viewer_shutdown(bool force)
{
	psp_dialog_t *dialog = &html_viewer_dialog;

	if (dialog->status != SCE_UTILITY_STATUS_FINISHED && !force)
		return SCE_ERROR_UTILITY_INVALID_STATUS;

	/* It's only forced when the game ends, and user memory goes with it. */
	if (!force && work_memory != 0)
		block_free(&userMemory, work_memory);
	work_memory = 0;
	dialog_shut_down(dialog, force);
	if (!force)
		dialog_change_status(dialog, SCE_UTILITY_STATUS_NONE, SHUTDOWN_DELAY_US);
	return 0;
}

static void html_viewer_do_state(PointerWrap *p)
{
	dialog_do_state(p, &html_viewer_dialog);
	if (!state_section(p, "PSPHtmlViewerDialog", 1, 1))
		return;
	STATE_DO(p, request_ptr);
	state_string(p, url, sizeof(url));
	STATE_DO(p, work_memory);
	STATE_DO(p, started);
	state_section_end(p, "PSPHtmlViewerDialog");
}

static const psp_dialog_ops_t ops =
{
	UTILITY_DIALOG_HTMLVIEWER,
	true,
	html_viewer_reset,
	html_viewer_init,
	html_viewer_update,
	html_viewer_shutdown,
	html_viewer_do_state,
	html_viewer_common,
	NULL
};

psp_dialog_t html_viewer_dialog = { &ops };
