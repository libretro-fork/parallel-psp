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
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/Data/Text/Translate.h"
#include "Common/LogC.h"
#include "Core/Dialog/PSPDialog.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/MemMapC.h"

#define INSTALL_DIR "disc0:/PSP_GAME/INSDIR"

/* Guesses. */
#define INIT_DELAY_US    200000

/* TODO: Could adjust based on real-time into frame?  Or eat cycles?
 * If this is too high, some games (e.g. Senjou no Valkyria 3) will lag. */
#define READ_SIZE        32768
#define READS_PER_UPDATE 20

#define MODE_SHOW_PROGRESS 1

typedef struct
{
	pspUtilityDialogCommon common;
	s32 mode;
	char game_name[13];
	char ignore1[3];
	char data_name[20];
	PspUtilitySavedataSFOParam sfo;
	s32 progress;
	u32 unknown_result1;
	u32 unknown_result2;
	char ignore3[48];
} gamedata_request_t;

typedef char gamedata_request_size_check[sizeof(gamedata_request_t) == 1432 ? 1 : -1];

static gamedata_request_t request;
static u32 request_ptr;
static psp_dir_list_t files;
static int num_files;
static int num_read;
static u64 all_size;    /* of all files */
static u64 all_read;
static int progress;    /* in percent */

/* The file that is being copied: handles, 0 for none */
static int input;
static int output;
static u32 input_left;

/* The dialog doesn't use what the request has in common. */
static pspUtilityDialogCommon *gamedata_common(void)
{
	return NULL;
}

static void gamedata_reset(void)
{
	psp_dir_list_free(&files);
	memset(&files, 0, sizeof(files));
	memset(&request, 0, sizeof(request));
	request_ptr = 0;
	num_files   = 0;
	num_read    = 0;
	all_size    = 0;
	all_read    = 0;
	progress    = 0;
	input       = 0;
	output      = 0;
	input_left  = 0;
}

static int gamedata_init(u32 address)
{
	static const u32 sizes[] = { 1424, 1432 };
	psp_dialog_t *dialog     = &gamedata_install_dialog;
	int error, i;

	if (dialog_get_status(dialog) != SCE_UTILITY_STATUS_NONE)
	{
		ERROR_LOG(LOG_sceUtility, "A game install request is already running, not starting a new one");
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	}

	error = dialog_check_request(address, sizes, ARRAY_SIZE(sizes));
	if (error < 0)
	{
		ERROR_LOG(LOG_sceUtility, "sceGamedataInstallInitStart: bad request at %08x: %08x", address, error);
		return error;
	}

	gamedata_reset();
	request_ptr = address;
	pspfs_list(INSTALL_DIR, &files);
	num_files = files.count;
	for (i = 0; i < num_files; i++)
	{
		char path[512];
		PSPFileInfo info;

		snprintf(path, sizeof(path), INSTALL_DIR "/%s", files.entries[i].name);
		if (pspfs_info(path, &info))
			all_size += info.size;
	}
	if (all_size == 0)
	{
		ERROR_LOG(LOG_sceUtility, "Game install with no files / data");
		/* Getting a lot of reports of this from patched football games. Can probably ignore. https://report.ppsspp.org/logs/kind/793 */
		return -1;
	}

	MemcpyFromGuest(&request, address, ReadUnchecked_U32(address));
	dialog_init_common(dialog);
	dialog_start_init(dialog, INIT_DELAY_US);
	return 0;
}

/* Where the file goes. Makes the directory. */
static void output_path(char *path, size_t size, const char *name)
{
	snprintf(path, size, "ms0:/PSP/SAVEDATA/%.13s%.20s/", request.game_name, request.data_name);
	if (!pspfs_exists(path))
		pspfs_make_dir(path);
	snprintf(path, size, "ms0:/PSP/SAVEDATA/%.13s%.20s/%s", request.game_name, request.data_name, name);
}

static void open_next_file(void)
{
	const char *name = files.entries[num_read].name;
	char path[512];
	PSPFileInfo info;

	snprintf(path, sizeof(path), INSTALL_DIR "/%s", name);
	input = pspfs_open(path, FILEACCESS_READ);
	if (input < 0)
	{
		/* TODO: Generate an error code? */
		ERROR_LOG(LOG_sceUtility, "Unable to read from install file: %s", name);
		num_read++;
		input = 0;
		return;
	}
	input_left = pspfs_info(path, &info) ? (u32)info.size : 0;

	output_path(path, sizeof(path), name);
	output = pspfs_open(path, FILEACCESS_WRITE | FILEACCESS_CREATE | FILEACCESS_TRUNCATE);
	if (output < 0)
	{
		/* TODO: Generate an error code? */
		ERROR_LOG(LOG_sceUtility, "Unable to write to install file: %s", name);
		pspfs_close(input);
		input  = 0;
		output = 0;
		num_read++;
	}
}

static void copy_file(void)
{
	static u8 buffer[READ_SIZE];
	int i;

	for (i = 0; i < READS_PER_UPDATE && input_left > 0; i++)
	{
		const s64 size = pspfs_read(input, buffer, MIN(READ_SIZE, input_left), NULL);

		if (size <= 0)
		{
			/* Shorter than it said, or a read error. Move on rather than retry it forever. */
			ERROR_LOG(LOG_sceUtility, "Install file %s ended %d bytes early", files.entries[num_read].name, input_left);
			input_left = 0;
			break;
		}
		pspfs_write(output, buffer, size);
		input_left -= (u32)size;
		all_read   += size;
	}

	if (input_left == 0)
	{
		if (output >= 0)
			pspfs_close(output);
		if (input >= 0)
			pspfs_close(input);
		output = 0;
		input  = 0;
		num_read++;
	}
}

static void write_sfo(void)
{
	param_sfo_t sfo;
	char path[512];
	char directory[40];
	size_t size;
	u8 *data;

	memset(&sfo, 0, sizeof(sfo));
	output_path(path, sizeof(path), "PARAM.SFO");
	data = pspfs_read_file(path, &size, false);
	if (data)
		sfo_read(&sfo, data, size);
	free(data);

	sfo_set_text(&sfo, "TITLE", request.sfo.title, strnlen(request.sfo.title, sizeof(request.sfo.title)), 128);
	sfo_set_text(&sfo, "SAVEDATA_TITLE", request.sfo.savedataTitle, strnlen(request.sfo.savedataTitle, sizeof(request.sfo.savedataTitle)), 128);
	sfo_set_text(&sfo, "SAVEDATA_DETAIL", request.sfo.detail, strnlen(request.sfo.detail, sizeof(request.sfo.detail)), 1024);
	sfo_set_int(&sfo, "PARENTAL_LEVEL", request.sfo.parentalLevel, 4);
	/* TODO: Verify category. */
	sfo_set_text(&sfo, "CATEGORY", "MS", 2, 4);
	snprintf(directory, sizeof(directory), "%.13s%.20s", request.game_name, request.data_name);
	sfo_set_text(&sfo, "SAVEDATA_DIRECTORY", directory, strlen(directory), 64);
	/* TODO: Maybe there should be other things in the SFO file?  Needs testing. */

	data = sfo_write(&sfo, &size);
	if (data)
		pspfs_write_file(path, data, size);
	free(data);
	sfo_clear(&sfo);
}

static void draw_progress(void)
{
	const float width    = 380.0f;
	const float height   = 10.0f;
	const float x        = (480.0f - width) / 2.0f;
	const float y        = 272.0f / 2.0f - height / 2.0f;
	psp_dialog_t *dialog = &gamedata_install_dialog;
	ppge_style_t style;

	dialog_start_draw(dialog);
	PPGeDrawRect(x - 3, y - 3, x + width + 3, y + height + 3, 0x30000000);
	PPGeDrawRect(x, y, x + width, y + height, 0xFF707070);
	PPGeDrawRect(x, y, x + width * progress / 100, y + height, 0xFFE0E0E0);

	dialog->fade_value = 255;
	dialog_text_style(dialog, &style, PPGE_ALIGN_HCENTER, 0.6f);
	PPGeDrawText(translate_dialog("Installing...", NULL), 480 / 2, y + height + 10, &style);
	PPGeEnd();
}

static int gamedata_update(int speed)
{
	psp_dialog_t *dialog = &gamedata_install_dialog;
	gamedata_request_t *theirs;

	(void)speed;
	if (dialog_get_status(dialog) != SCE_UTILITY_STATUS_RUNNING)
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	theirs = GUEST_PTR(gamedata_request_t, request_ptr);
	/* Only after loading a state from before it was saved. */
	if (!theirs)
	{
		dialog_change_status(dialog, SCE_UTILITY_STATUS_FINISHED, 0);
		return 0;
	}
	if (theirs->mode >= 2)
	{
		theirs->common.result = SCE_ERROR_UTILITY_GAMEDATA_INVALID_MODE;
		dialog_change_status(dialog, SCE_UTILITY_STATUS_FINISHED, 0);
		WARN_LOG(LOG_sceUtility, "sceUtilityGamedataInstallUpdate: invalid mode %d", theirs->mode);
		return 0;
	}

	dialog_update_common(dialog);

	/* TODO: Mode 1 should show a prompt to confirm, then a progress bar.
	 * Any other mode (i.e. 0 or negative) should proceed and show no UI.
	 * TODO: This should return error codes in some cases, like write failure.
	 * request.common.result must be updated for errors as well. */
	if (num_read < num_files)
	{
		if (input != 0 && output != 0)
			copy_file();
		else
			open_next_file();

		progress = all_size != 0 ? (int)(all_read * 100 / all_size) : 100;
		if (theirs->mode == MODE_SHOW_PROGRESS)
			draw_progress();
		theirs->progress = progress;
	}
	else
	{
		write_sfo();
		/* TODO: What is this?  Should one of these update per file or anything? */
		theirs->unknown_result1 = num_read;
		theirs->unknown_result2 = num_read;
		dialog_change_status(dialog, SCE_UTILITY_STATUS_FINISHED, 0);
	}
	return 0;
}

int gamedata_install_abort(void)
{
	psp_dialog_t *dialog       = &gamedata_install_dialog;
	gamedata_request_t *theirs = GUEST_PTR(gamedata_request_t, request_ptr);

	if (dialog->status == SCE_UTILITY_STATUS_NONE || dialog->status == SCE_UTILITY_STATUS_SHUTDOWN)
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	if (theirs)
		theirs->common.result = 1;
	/* TODO: Delete the files or anything? */
	dialog_shut_down(dialog, false);
	return 0;
}

static int gamedata_shutdown(bool force)
{
	if (dialog_get_status(&gamedata_install_dialog) != SCE_UTILITY_STATUS_FINISHED && !force)
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	dialog_shut_down(&gamedata_install_dialog, force);
	/* It's only forced when the game ends. */
	if (force)
		gamedata_reset();
	return 0;
}

static void files_do_state(PointerWrap *p)
{
	const int count = state_count(p, files.count, 4);
	int i;

	if (state_loading(p))
	{
		psp_dir_list_free(&files);
		memset(&files, 0, sizeof(files));
	}
	for (i = 0; i < count && !state_failed(p); i++)
	{
		if (state_loading(p))
		{
			char name[256];

			name[0] = '\0';
			state_string(p, name, sizeof(name));
			if (!psp_dir_list_add(&files, name))
				state_fail(p);
		}
		else
			state_string(p, (char *)files.entries[i].name, strlen(files.entries[i].name) + 1);
	}
}

static void gamedata_do_state(PointerWrap *p)
{
	/* The common part is inside of this one. */
	const int ver = state_section(p, "PSPGamedataInstallDialog", 0, 4);

	if (!ver)
		return;
	dialog_do_state(p, &gamedata_install_dialog);
	STATE_DO(p, request);
	if (state_loading(p))
	{
		request_ptr = 0;
		input       = 0;
		output      = 0;
		input_left  = 0;
	}
	/* This was included in version 2 and higher, but for BC reasons we use 3+. */
	if (ver >= 3)
	{
		STATE_DO(p, request_ptr);
		files_do_state(p);
		STATE_DO(p, num_files);
		STATE_DO(p, num_read);
		STATE_DO(p, all_size);
		STATE_DO(p, all_read);
		STATE_DO(p, progress);
	}
	if (ver >= 4)
	{
		STATE_DO(p, input);
		STATE_DO(p, input_left);
		STATE_DO(p, output);
	}
	if (state_loading(p) && (num_files > files.count || num_read < 0))
		num_files = 0;
	state_section_end(p, "PSPGamedataInstallDialog");
}

/* TODO: Manage status correctly. */
static bool gamedata_auto_status(void)
{
	return true;
}

static const psp_dialog_ops_t ops =
{
	UTILITY_DIALOG_GAMEDATAINSTALL,
	false,
	gamedata_reset,
	gamedata_init,
	gamedata_update,
	gamedata_shutdown,
	gamedata_do_state,
	gamedata_common,
	gamedata_auto_status
};

psp_dialog_t gamedata_install_dialog = { &ops };
