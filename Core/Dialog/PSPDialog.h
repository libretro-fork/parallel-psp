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
/* The dialogs a game opens with sceUtility. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"
#include "Core/Util/PPGeDraw.h"

#define SCE_UTILITY_DIALOG_RESULT_SUCCESS      0
#define SCE_UTILITY_DIALOG_RESULT_CANCEL       1
#define SCE_UTILITY_DIALOG_RESULT_ABORT        2

typedef enum
{
	UTILITY_DIALOG_NONE,
	UTILITY_DIALOG_SAVEDATA,
	UTILITY_DIALOG_MSG,
	UTILITY_DIALOG_OSK,
	UTILITY_DIALOG_NET,
	UTILITY_DIALOG_SCREENSHOT,
	UTILITY_DIALOG_GAMESHARING,
	UTILITY_DIALOG_GAMEDATAINSTALL,
	UTILITY_DIALOG_NPSIGNIN,
	UTILITY_DIALOG_HTMLVIEWER,
	UTILITY_DIALOG_COUNT
} utility_dialog_type_t;

typedef enum
{
	SCE_UTILITY_STATUS_NONE       = 0,
	SCE_UTILITY_STATUS_INITIALIZE = 1,
	SCE_UTILITY_STATUS_RUNNING    = 2,
	SCE_UTILITY_STATUS_FINISHED   = 3,
	SCE_UTILITY_STATUS_SHUTDOWN   = 4,
	SCE_UTILITY_STATUS_SCREENSHOT_UNKNOWN = 5
} dialog_status_t;

/* What every request starts with. */
typedef struct pspUtilityDialogCommon
{
	u32 size;               /* of the structure */
	s32 language;
	s32 buttonSwap;         /* 1 for X as OK */
	s32 graphicsThread;     /* priorities */
	s32 accessThread;       /* of access/fileio (SceJobThread) */
	s32 fontThread;         /* (ScePafThread) */
	s32 soundThread;
	s32 result;
	s32 reserved[4];        /* 0 */
} pspUtilityDialogCommon;

typedef struct PspUtilitySavedataSFOParam
{
	char title[0x80];
	char savedataTitle[0x80];
	char detail[0x400];
	unsigned char parentalLevel;
	unsigned char unknown[3];
} PspUtilitySavedataSFOParam;

typedef struct psp_dialog psp_dialog_t;

typedef struct
{
	utility_dialog_type_t type;
	/* Whether the dialog leaves volatile memory alone while it runs. */
	bool no_volatile_lock;

	/* Back to how it is before the first request. */
	void (*reset)(void);
	/* A request of the game's. An error, or 0. */
	int (*init)(u32 address);
	/* Speed is in frames for one of these. */
	int (*update)(int speed);
	int (*shutdown)(bool force);
	void (*do_state)(PointerWrap *p);
	/* NULL without a request. */
	pspUtilityDialogCommon *(*common)(void);
	/* Whether the status moves on by itself once the game has seen it. NULL if not.
	 * TODO: Remove this once all dialogs are updated. */
	bool (*auto_status)(void);
} psp_dialog_ops_t;

/* Its ops first, the rest starts as zeroes. */
struct psp_dialog
{
	const psp_dialog_ops_t *ops;

	dialog_status_t status;
	dialog_status_t pending_status;
	u64 pending_ticks;               /* when it changes to that, 0 for never */
	bool volatile_locked;

	u32 last_buttons;
	u32 buttons;
	int ok_button;                   /* CTRL_* */
	int cancel_button;

	float fade_timer;
	bool fading;
	bool fade_in;
	u32 fade_value;                  /* 255 when it's all there */

	/* For dialog_show_message() */
	int yes_no_choice;               /* 1 for yes */
	float scroll;
	int up_held;
	int down_held;
};

#ifdef __cplusplus
extern "C" {
#endif

/* All of them, NULL for UTILITY_DIALOG_NONE */
extern psp_dialog_t *const psp_dialogs[UTILITY_DIALOG_COUNT];
extern psp_dialog_t save_dialog;
extern psp_dialog_t msg_dialog;
extern psp_dialog_t osk_dialog;
extern psp_dialog_t netconf_dialog;
extern psp_dialog_t screenshot_dialog;
extern psp_dialog_t game_sharing_dialog;
extern psp_dialog_t gamedata_install_dialog;
extern psp_dialog_t np_signin_dialog;
extern psp_dialog_t html_viewer_dialog;

int msg_dialog_abort(void);
int gamedata_install_abort(void);
int screenshot_cont_start(void);
/* Until one has, all the HtmlViewer calls return WRONG_TYPE. */
bool html_viewer_has_started(void);

/* For sceUtility */

const char *dialog_type_name(utility_dialog_type_t type);
const char *dialog_status_name(dialog_status_t status);

/* Also when a state that is loaded doesn't have the dialog: without anything a shutdown does on the way (writing
 * results, releasing volatile memory), which would hit the loaded state. */
void dialog_reset(psp_dialog_t *dialog);
dialog_status_t dialog_get_status(psp_dialog_t *dialog);
/* Whether it keeps another dialog from starting. Applies a status change that's due, but unlike
 * dialog_get_status() doesn't use up the one-time reports of auto status dialogs. */
bool dialog_is_busy(psp_dialog_t *dialog);
/* An auto status dialog in SHUTDOWN only waits for the game to see that, which it no longer can
 * once another dialog starts: done. */
void dialog_finish_auto_shutdown(psp_dialog_t *dialog);
void dialog_finish_volatile(psp_dialog_t *dialog);
/* The dialog's thread is at the end of these. */
int dialog_finish_init(psp_dialog_t *dialog);
int dialog_finish_shutdown(psp_dialog_t *dialog);

/* Start that thread, in sceUtility. */
void utility_start_init_thread(utility_dialog_type_t type, int delay_us, int access_priority, int graphics_priority);
void utility_start_shutdown_thread(utility_dialog_type_t type, int delay_us, int access_priority, int graphics_priority);

/* For the dialogs */

/* What every InitStart checks first in sceUtility_Driver: the address, then the size against
 * the ones that type accepts (utility/dialog/sizes), then the rest of the range. */
int dialog_check_request(u32 address, const u32 *sizes, int num_sizes);
/* Copies a request, which may be of an older and smaller version. False if it's misaligned. */
bool dialog_read_request(u32 address, void *request, size_t size);

void dialog_do_state(PointerWrap *p, psp_dialog_t *dialog);
/* After ->init has the request */
void dialog_init_common(psp_dialog_t *dialog);
/* The buttons, as the request has them */
void dialog_update_common(psp_dialog_t *dialog);

/* A delay of 0 is at once. */
void dialog_change_status(psp_dialog_t *dialog, dialog_status_t status, int delay_us);
void dialog_start_init(psp_dialog_t *dialog, int delay_us);
void dialog_start_shutdown(psp_dialog_t *dialog, int delay_us);
/* The status alone: NONE if it's forced, SHUTDOWN if it isn't */
void dialog_shut_down(psp_dialog_t *dialog, bool force);
/* What most of them do in ->shutdown, with an error unless it's FINISHED */
int dialog_finish(psp_dialog_t *dialog, bool force, int delay_us);
/* FINISHED, or about to be */
bool dialog_is_finished(const psp_dialog_t *dialog);

void dialog_start_fade(psp_dialog_t *dialog, bool in);
/* Fading out ends as FINISHED. */
void dialog_update_fade(psp_dialog_t *dialog, int speed);
u32 dialog_color(const psp_dialog_t *dialog, u32 color);
/* White with a shadow. align is PPGE_ALIGN_*. */
void dialog_text_style(const psp_dialog_t *dialog, ppge_style_t *style, int align, float scale);

void dialog_update_buttons(psp_dialog_t *dialog);
bool dialog_pressed(const psp_dialog_t *dialog, int button);
/* True every repeat frames, once it's held for threshold. held counts them. */
bool dialog_held(const psp_dialog_t *dialog, int button, int *held, int threshold, int repeat);
/* What the player has as confirm and cancel, for dialogs that don't have it in the request */
int dialog_confirm_button(void);
int dialog_cancel_button(void);

void dialog_start_draw(psp_dialog_t *dialog);
/* The bar at the top, with an icon */
void dialog_draw_banner(psp_dialog_t *dialog, const char *title);

enum
{
	DS_BUTTON_OK     = 0x01,
	DS_BUTTON_CANCEL = 0x02
};
/* The caption may be NULL. */
void dialog_draw_buttons(psp_dialog_t *dialog, int flags, const char *caption);

/* A message with up to two lines of a name and a value below it, that scrolls if it's long */
typedef struct
{
	const char *text;
	const char *name1;    /* these may be NULL */
	const char *value1;
	const char *name2;
	const char *value2;
	bool yes_no;
	bool ok;
	bool large;           /* the size of sceUtilityMsgDialog's */
} dialog_message_t;
void dialog_draw_message(psp_dialog_t *dialog, const dialog_message_t *message);
/* Only text */
void dialog_draw_text(psp_dialog_t *dialog, const char *text);

#ifdef __cplusplus
}
#endif
