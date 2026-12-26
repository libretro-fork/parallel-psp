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

#include <compat/strl.h>
#include <retro_miscellaneous.h>

#include "Common/Data/Text/Translate.h"
#include "Common/LogC.h"
#include "Common/LogOnce.h"
#include "Common/System/OSD.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/Dialog/PSPDialog.h"
#include "Core/Dialog/SavedataParam.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLEHelperThread.h"
#include "Core/HLE/proAdhoc.h"
#include "Core/HLE/sceAtrac.h"
#include "Core/HLE/sceJpeg.h"
#include "Core/HLE/sceNet.h"
#include "Core/HLE/scePower.h"
#include "Core/HLE/sceUtility.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemMapC.h"

/* The languages a frontend can ask for: what a PSP has for it, and what it calls itself, in UTF-8 */
static const struct
{
	char code[6];
	u8 language;      /* PSP_SYSTEMPARAM_LANGUAGE_* */
	const char *name;
} languages[] =
{
	{ "ja_JP", PSP_SYSTEMPARAM_LANGUAGE_JAPANESE, "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E" },
	{ "en_US", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "English" },
	{ "fi_FI", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Suomi" },
	{ "fr_FR", PSP_SYSTEMPARAM_LANGUAGE_FRENCH, "Fran\xC3\xA7" "ais" },
	{ "es_ES", PSP_SYSTEMPARAM_LANGUAGE_SPANISH, "Castellano (Espa\xC3\xB1" "a)" },
	{ "es_LA", PSP_SYSTEMPARAM_LANGUAGE_SPANISH, "Espa\xC3\xB1ol (Am\xC3\xA9rica Latina)" },
	{ "de_DE", PSP_SYSTEMPARAM_LANGUAGE_GERMAN, "Deutsch" },
	{ "it_IT", PSP_SYSTEMPARAM_LANGUAGE_ITALIAN, "Italiano" },
	{ "nl_NL", PSP_SYSTEMPARAM_LANGUAGE_DUTCH, "Nederlands" },
	{ "pt_PT", PSP_SYSTEMPARAM_LANGUAGE_PORTUGUESE, "Portugu\xC3\xAAs" },
	{ "pt_BR", PSP_SYSTEMPARAM_LANGUAGE_PORTUGUESE, "Portugu\xC3\xAAs Brasileiro" },
	{ "ru_RU", PSP_SYSTEMPARAM_LANGUAGE_RUSSIAN, "\xD0\xA0\xD1\x83\xD1\x81\xD1\x81\xD0\xBA\xD0\xB8\xD0\xB9" },
	{ "ko_KR", PSP_SYSTEMPARAM_LANGUAGE_KOREAN, "\xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4" },
	{ "ku_SO", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "\xDA\xA9\xD9\x88\xD8\xB1\xD8\xAF\xDB\x8C \xD9\x86\xD8\xA7\xD9\x88\xDB\x95\xD9\x86\xD8\xAF\xDB\x8C" },
	{ "zh_TW", PSP_SYSTEMPARAM_LANGUAGE_CHINESE_TRADITIONAL, "\xE7\xB9\x81\xE9\xAB\x94\xE4\xB8\xAD\xE6\x96\x87" },
	{ "zh_CN", PSP_SYSTEMPARAM_LANGUAGE_CHINESE_SIMPLIFIED, "\xE7\xAE\x80\xE4\xBD\x93\xE4\xB8\xAD\xE6\x96\x87" },
	{ "ar_AE", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "\xD8\xA7\xD9\x84\xD8\xB9\xD8\xB1\xD8\xA8\xD9\x8A\xD8\xA9" },
	{ "az_AZ", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Az\xC9\x99rbaycanca" },
	{ "ca_ES", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Catal\xC3\xA0" },
	{ "gl_ES", PSP_SYSTEMPARAM_LANGUAGE_SPANISH, "Galego" },
	{ "gr_EL", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "\xCE\x95\xCE\xBB\xCE\xBB\xCE\xB7\xCE\xBD\xCE\xB9\xCE\xBA\xCE\xAC" },
	{ "he_IL", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "\xD7\xA2\xD7\x91\xD7\xA8\xD7\x99\xD7\xAA" },
	{ "hu_HU", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Magyar" },
	{ "id_ID", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Indonesia" },
	{ "pl_PL", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Polski" },
	{ "ro_RO", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Rom\xC3\xA2n" },
	{ "sv_SE", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Svenska" },
	{ "tr_TR", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "T\xC3\xBCrk" },
	{ "uk_UA", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "\xD0\xA3\xD0\xBA\xD1\x80\xD0\xB0\xD1\x97\xD0\xBD\xD1\x81\xD1\x8C\xD0\xBA\xD0\xB0" },
	{ "vi_VN", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Ti\xE1\xBA\xBFng Vi\xE1\xBB\x87t" },
	{ "cz_CZ", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "\xC4\x8C" "esky" },
	{ "tg_PH", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Tagalog" },
	{ "th_TH", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "\xE0\xB9\x84\xE0\xB8\x97\xE0\xB8\xA2" },
	{ "dr_ID", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Duri" },
	{ "fa_IR", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "\xD9\x81\xD8\xA7\xD8\xB1\xD8\xB3\xDB\x8C" },
	{ "ms_MY", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Melayu" },
	{ "da_DK", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Dansk" },
	{ "no_NO", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Norsk" },
	{ "nn_NO", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Norsk (nynorsk)" },
	{ "bg_BG", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "\xD0\x91\xD1\x8A\xD0\xBB\xD0\xB3\xD0\xB0\xD1\x80\xD1\x81\xD0\xBA\xD0\xB8" },
	{ "lt-LT", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Lithuanian" },
	{ "jv_ID", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Jawa" },
	{ "lo_LA", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "\xE0\xBA\xA5\xE0\xBA\xB2\xE0\xBA\xA7" },
	{ "hr_HR", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "Hrvatski" },
	{ "be_BY", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "\xD0\x91\xD0\xB5\xD0\xBB\xD0\xB0\xD1\x80\xD1\x83\xD1\x81\xD0\xBA\xD0\xB0\xD1\x8F" },
	{ "km_KH", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "\xE1\x9E\x81\xE1\x9F\x92\xE1\x9E\x98\xE1\x9F\x82\xE1\x9E\x9A" }
};

/* What sceUtility can load for a game. Not sure if these have official names, or if there's a mapping
 * exactly to HLE modules. */
typedef struct
{
	int id;
	u32 size;             /* what it takes of the user's memory */
	const char *name;
	const u16 *needs;     /* up to a 0, or NULL */
	/* loaded: address and size are its memory, or 0 */
	void (*notify)(bool loaded, u32 address, u32 size);
	int library;          /* HLE_LIB_* */
} utility_module_t;

static void avcodec_notify(bool loaded, u32 address, u32 size);
static void atrac_notify(bool loaded, u32 address, u32 size);
static void mpeg_notify(bool loaded, u32 address, u32 size);
static void mp3_notify(bool loaded, u32 address, u32 size);
static void mp4_notify(bool loaded, u32 address, u32 size);

static const u16 needs_http[]    = { 0x102, 0x103, 0x104, 0 };
static const u16 needs_ssl[]     = { 0x102, 0 };
static const u16 needs_storage[] = { 0x100, 0x102, 0x103, 0x104, 0x105, 0 };
static const u16 needs_avcodec[] = { 0x300, 0 };

/* By id, which is the order they have in a save state. */
static const utility_module_t modules[] =
{
	{ 0x100, 0x00014000, "net_common",     NULL,          NULL,           0 },
	{ 0x101, 0x00020000, "net_adhoc",      NULL,          NULL,           0 },
	{ 0x102, 0x00058000, "net_inet",       NULL,          NULL,           0 },
	{ 0x103, 0x00006000, "net_parse_uri",  NULL,          NULL,           0 },
	{ 0x104, 0x00002000, "net_parse_http", NULL,          NULL,           0 },
	{ 0x105, 0x00028000, "net_http",       needs_http,    NULL,           0 },
	{ 0x106, 0x00044000, "net_ssl",        needs_ssl,     NULL,           0 },
	{ 0x107, 0x00010000, "unk_0x107",      NULL,          NULL,           0 },
	{ 0x108, 0x00008000, "usb_pspcm",      needs_storage, NULL,           0 },
	{ 0x200, 0x00000000, "usb_mic",        NULL,          NULL,           0 },
	{ 0x201, 0x00000000, "usb_cam",        NULL,          NULL,           0 },
	{ 0x202, 0x00000000, "usb_gps",        NULL,          NULL,           0 },
	{ 0x203, 0x00000000, "usb_unk_0x203",  NULL,          NULL,           0 },
	{ 0x2ff, 0x00000000, "unk_0x2ff",      NULL,          NULL,           0 },
	{ 0x300, 0x00000000, "av_avcodec",     NULL,          avcodec_notify, 0 },  /* AudioCodec */
	{ 0x301, 0x00000000, "av_sascore",     NULL,          NULL,           0 },
	/* The size varies a bit per version, from about 0x3C00 to 0x4500 bytes. We could make a lookup table...
	 * Changing this breaks some bad cheats though.. */
	{ 0x302, 0x00008000, "av_atrac3plus",  needs_avcodec, atrac_notify,   HLE_LIB_ATRAC },
	{ 0x303, 0x0000c000, "av_mpegbase",    needs_avcodec, mpeg_notify,    HLE_LIB_MPEG },
	{ 0x304, 0x00004000, "av_mp3",         NULL,          mp3_notify,     HLE_LIB_MP3 },
	{ 0x305, 0x0000a300, "av_vaudio",      NULL,          NULL,           0 },
	{ 0x306, 0x00004000, "av_aac",         NULL,          NULL,           0 },
	{ 0x307, 0x00000000, "av_g729",        NULL,          NULL,           0 },
	{ 0x308, 0x0003c000, "av_mp4",         needs_avcodec, mp4_notify,     HLE_LIB_MP4 },
	{ 0x3fe, 0x00000000, "me_stuff",       NULL,          NULL,           0 },
	{ 0x3ff, 0x00000000, "me_core",        NULL,          NULL,           0 },  /* ME Core? */
	{ 0x400, 0x0000c000, "np_common",      NULL,          NULL,           0 },
	{ 0x401, 0x00018000, "np_service",     NULL,          NULL,           0 },
	{ 0x402, 0x00048000, "np_matching2",   NULL,          NULL,           0 },
	{ 0x403, 0x0000e000, "np_unk_0x403",   NULL,          NULL,           0 },
	{ 0x500, 0x00000000, "np_drm",         NULL,          NULL,           0 },
	{ 0x600, 0x00000000, "irda",           NULL,          NULL,           0 },
	{ 0x601, 0x00000000, "unk_0x601",      NULL,          NULL,           0 }
};

static struct
{
	bool loaded;
	u32 address;     /* 0 if it's without memory */
} module_states[ARRAY_SIZE(modules)];

/* The firmware's modules that we loaded for a library whose HLE is disabled. An unload has to take
 * out what we put in and nothing else: a game that has its own copy loads that itself. By id. */
#define MAX_SWAPPED 2
static struct
{
	int id;
	int count;
	SceUID uids[MAX_SWAPPED];
} swapped[] =
{
	{ 0x302, 0, { 0, 0 } },
	{ 0x303, 0, { 0, 0 } },
	{ 0x304, 0, { 0, 0 } },
	{ 0x308, 0, { 0, 0 } }
};

typedef struct
{
	const char *path;    /* in the firmware */
	const char *name;    /* what it calls itself */
} firmware_module_t;

/* Only one dialog is allowed at a time. */
static int current_type;
bool currentDialogActive;

/* A lot of state seems to be shared between the various dialog types. */
static int old_status = -1;
static int volatile_unlock_event = -1;
static helper_thread_t access_thread;
static bool access_thread_finished = true;
static bool access_thread_initializing;

static int find_swapped(int id)
{
	int i;

	for (i = 0; i < (int)ARRAY_SIZE(swapped); i++)
		if (swapped[i].id == id)
			return i;
	return -1;
}

static void forget_swapped(void)
{
	int i;

	for (i = 0; i < (int)ARRAY_SIZE(swapped); i++)
		swapped[i].count = 0;
}

/* Loads the firmware's modules for a library we've been told not to HLE.
 *
 * This is the path for a game that brings no copy of its own. One that does loads it directly and
 * never comes here: a third of the checked games ship an AV library, and of the twelve seen doing
 * both, not one asked sceUtility for a library it had already loaded. Toca Race Driver ships
 * LIBMP3.PRX and asks for 0x300 to 0x303. So whether it's loaded already is only checked in case. */
static void load_firmware_modules(int id, const char *library, const firmware_module_t *files, int count)
{
	const int slot = find_swapped(id);
	int i;

	for (i = 0; i < count; i++)
	{
		int uid;

		if (kernel_module_is_loaded(files[i].name))
		{
			DEBUG_LOG(LOG_sceUtility, "%s is already loaded - not loading %s on top of it", files[i].name, files[i].path);
			continue;
		}
		if (!pspfs_exists(files[i].path))
		{
			/* Nothing to fall back to: the game's imports were resolved against the real module
			 * when it loaded, so putting our HLE back now is not an option. */
			const char *text  = translate_system("%1 needs a firmware installed to run without HLE. Install one, or re-enable HLE for it.");
			const char *place = strstr(text, "%1");
			char message[512];

			ERROR_LOG(LOG_sceUtility, "%s HLE is disabled, but %s isn't in the firmware and the "
				"game didn't bring its own - it will get unresolved imports", library, files[i].path);
			if (place)
				snprintf(message, sizeof(message), "%.*s%s%s", (int)(place - text), text, library, place + 2);
			else
				strlcpy(message, text, sizeof(message));
			osd_message(message, "");
			return;
		}
		uid = kernel_run_module(files[i].path);
		if (uid < 0)
			return;
		if (swapped[slot].count < MAX_SWAPPED)
			swapped[slot].uids[swapped[slot].count++] = uid;
		INFO_LOG(LOG_sceUtility, "Loaded the real %s", files[i].path);
	}
}

/* Gives the memory back when the game says it is done with the library. The last one first, since it
 * may import from an earlier one. */
static void unload_firmware_modules(int id)
{
	const int slot = find_swapped(id);

	while (swapped[slot].count > 0)
	{
		const SceUID uid = swapped[slot].uids[--swapped[slot].count];

		if (kernel_unload_module(uid))
			INFO_LOG(LOG_sceUtility, "Unloaded the real module %d we had swapped in", uid);
	}
}

/* mpeg.prx needs sceVideocodec, sceMpegbase and sceAudiocodec from us, all of which we implement,
 * so the module itself is the only thing that has to come from somewhere real. */
static void mpeg_notify(bool loaded, u32 address, u32 size)
{
	static const firmware_module_t files[] =
	{
		{ "flash0:/kd/mpeg.prx", "sceMpeg_library" }
	};

	if (!loaded)
		unload_firmware_modules(0x303);
	else if (hle_library_disabled(HLE_LIB_MPEG))
		load_firmware_modules(0x303, "sceMpeg", files, ARRAY_SIZE(files));
}

/* libmp3.prx imports nothing but the kernel and sceAudiocodec, which we have. */
static void mp3_notify(bool loaded, u32 address, u32 size)
{
	static const firmware_module_t files[] =
	{
		{ "flash0:/kd/libmp3.prx", "sceMp3_Library" }
	};

	if (!loaded)
		unload_firmware_modules(0x304);
	else if (hle_library_disabled(HLE_LIB_MP3))
		load_firmware_modules(0x304, "sceMp3", files, ARRAY_SIZE(files));
}

static void avcodec_notify(bool loaded, u32 address, u32 size)
{
	JpegNotifyLoadStatus(loaded ? 1 : -1);
}

/* The MP4 libraries are a good candidate for running the real thing: libmp4.prx needs only two
 * functions from sceAudiocodec (Init and Decode) plus ordinary kernel calls, and mp4msv.prx - the
 * 41 functions libmp4 leans on - imports nothing at all. */
static void mp4_notify(bool loaded, u32 address, u32 size)
{
	/* mp4msv first - libmp4 imports from it, and an import can only resolve to a module that is
	 * already loaded. */
	static const firmware_module_t files[] =
	{
		{ "flash0:/kd/mp4msv.prx", "mp4msv_module" },
		{ "flash0:/kd/libmp4.prx", "sceMp4_library" }
	};

	if (!loaded)
		unload_firmware_modules(0x308);
	else if (hle_library_disabled(HLE_LIB_MP4))
		load_firmware_modules(0x308, "sceMp4", files, ARRAY_SIZE(files));
	/* Our HLE is nearly all stubs, so whatever just asked for MP4 is not going to work, and this is the
	 * one moment where saying so is neither noise nor too late. */
	else if (!pspfs_exists(files[1].path) || !pspfs_exists(files[0].path))
		osd_message(translate_system("MP4 playback needs PSP firmware 6.00 or later to be installed"), "");
}

static void atrac_notify(bool loaded, u32 address, u32 size)
{
	/* libatrac3plus.prx imports only Kernel_Library and sceAudiocodec, both of which we have, so the
	 * real module runs against our HLE the same way libmp3.prx does. */
	static const firmware_module_t files[] =
	{
		{ "flash0:/kd/libatrac3plus.prx", "sceATRAC3plus_Library" }
	};

	if (!loaded)
	{
		unload_firmware_modules(0x302);
		/* Harmless when the firmware's module took over: there was no load to undo. */
		__AtracNotifyUnloadModule();
	}
	/* The atrac contexts live in that module's own bss then, and the game's calls go to it. */
	else if (hle_library_disabled(HLE_LIB_ATRAC))
		load_firmware_modules(0x302, "sceAtrac", files, ARRAY_SIZE(files));
	/* We try to imitate a recent version of the prx, 0x105 is the latest. Let's just give it a piece of
	 * the space, unless it was loaded without its memory, which leaves an old Atrac. */
	else
		__AtracNotifyLoadModule(0x105, 0, address, 0x67C);
}

static void destroy_access_thread(void)
{
	helper_thread_destroy(&access_thread);
	access_thread_initializing = false;
}

static void cleanup_threads(bool force)
{
	if (!access_thread.entry)
		return;
	if (!helper_thread_is_running(&access_thread) || access_thread_finished)
		destroy_access_thread();
	else if (force)
	{
		const bool initializing = access_thread_initializing;

		ERROR_LOG(LOG_sceUtility, "Utility access thread still running, %s, dialog=%d/%d",
			initializing ? "initializing" : "shutting down", current_type, currentDialogActive);

		/* Try to force shutdown anyway. */
		helper_thread_terminate(&access_thread);
		destroy_access_thread();
		/* An init thread may hold the lock before its dialog is told. A dialog whose shutdown thread
		 * this was already let go of it (or will), and the lock may be someone else's by now. */
		if (initializing)
			KernelVolatileMemUnlock(0);
	}
}

static void deactivate_dialog(void)
{
	cleanup_threads(false);
	currentDialogActive = false;
}

static psp_dialog_t *find_dialog(int type)
{
	return type > UTILITY_DIALOG_NONE && type < UTILITY_DIALOG_COUNT ? psp_dialogs[type] : NULL;
}

static bool dialog_busy(void)
{
	psp_dialog_t *current = find_dialog(current_type);

	return current && dialog_is_busy(current);
}

/* A PSP runs one dialog at a time whatever its type. Until the last one started is back at NONE,
 * every InitStart fails with INVALID_STATUS, before its params are looked at. An InitStart that
 * fails leaves the current type alone (utility/dialog/status). */
static int init_start(utility_dialog_type_t type, u32 address)
{
	psp_dialog_t *dialog  = psp_dialogs[type];
	psp_dialog_t *current = find_dialog(current_type);
	bool was_busy;
	int result;

	if (dialog_busy())
		return SCE_ERROR_UTILITY_INVALID_STATUS;
	/* One that's only waiting for its SHUTDOWN to be seen gives volatile memory up for the new one
	 * either way, but keeps that report unless the new one does start. */
	if (current)
		dialog_finish_volatile(current);
	/* This one can only start again from NONE. */
	dialog_finish_auto_shutdown(dialog);
	was_busy = dialog_is_busy(dialog);
	result   = dialog->ops->init(address);
	/* Some of ours fail after starting to shut down, and the game may still poll that one's status. */
	if (result >= 0 || (!was_busy && dialog_is_busy(dialog)))
	{
		if (current && current != dialog)
			dialog_finish_auto_shutdown(current);
		cleanup_threads(false);
		current_type        = type;
		currentDialogActive = true;
		/* So that we log the next one. */
		old_status          = -1;
	}
	return result;
}

static void volatile_unlock(u64 userdata, int cycles_late)
{
	psp_dialog_t *dialog = find_dialog(current_type);

	if (dialog)
		dialog_finish_volatile(dialog);
}

static int find_language(const char *code)
{
	int i;

	for (i = 0; i < (int)ARRAY_SIZE(languages); i++)
		if (!strcmp(languages[i].code, code))
			return i;
	return -1;
}

const char *language_name(const char *code)
{
	const int i = find_language(code);

	return i < 0 ? "" : languages[i].name;
}

int GetPSPLanguage(void)
{
	const int language = config_language();
	int i;

	if (language != -1)
		return language;
	i = find_language(config_language_code());
	return i < 0 ? PSP_SYSTEMPARAM_LANGUAGE_ENGLISH : languages[i].language;
}

void __UtilityInit(void)
{
	int i;

	for (i = 0; i < UTILITY_DIALOG_COUNT; i++)
		if (psp_dialogs[i])
			dialog_reset(psp_dialogs[i]);

	current_type = UTILITY_DIALOG_NONE;
	deactivate_dialog();
	savedata_init();
	memset(module_states, 0, sizeof(module_states));
	forget_swapped();
	volatile_unlock_event = coretiming_register("UtilityVolatileUnlock", volatile_unlock);
}

static int find_module(int id)
{
	int i;

	for (i = 0; i < (int)ARRAY_SIZE(modules); i++)
		if (modules[i].id == id)
			return i;
	return -1;
}

/* How many there are, and then the id and the address of each, or in the first version only the id */
static void loaded_modules_do_state(PointerWrap *p, bool addresses)
{
	int count = 0;
	int i;

	for (i = 0; i < (int)ARRAY_SIZE(modules); i++)
		count += module_states[i].loaded;
	count = state_count(p, count, addresses ? 8 : 4);

	if (!state_loading(p))
	{
		for (i = 0; i < (int)ARRAY_SIZE(modules); i++)
		{
			int id = modules[i].id;

			if (!module_states[i].loaded)
				continue;
			STATE_DO(p, id);
			STATE_DO(p, module_states[i].address);
		}
		return;
	}

	memset(module_states, 0, sizeof(module_states));
	for (; count > 0; count--)
	{
		int id      = 0;
		u32 address = 0;

		STATE_DO(p, id);
		if (addresses)
			STATE_DO(p, address);
		i = find_module(id);
		if (i >= 0)
		{
			module_states[i].loaded  = true;
			module_states[i].address = address;
		}
	}
}

static void swapped_modules_do_state(PointerWrap *p)
{
	int count = 0;
	int i;

	for (i = 0; i < (int)ARRAY_SIZE(swapped); i++)
		count += swapped[i].count > 0;
	count = state_count(p, count, 8);

	if (!state_loading(p))
	{
		for (i = 0; i < (int)ARRAY_SIZE(swapped); i++)
		{
			if (swapped[i].count == 0)
				continue;
			STATE_DO(p, swapped[i].id);
			state_count(p, swapped[i].count, sizeof(SceUID));
			state_do(p, swapped[i].uids, swapped[i].count * sizeof(SceUID));
		}
		return;
	}

	forget_swapped();
	for (; count > 0; count--)
	{
		int id = 0;
		int uids;

		STATE_DO(p, id);
		uids = state_count(p, 0, sizeof(SceUID));
		i    = find_swapped(id);
		if (i >= 0 && uids <= MAX_SWAPPED)
		{
			swapped[i].count = uids;
			state_do(p, swapped[i].uids, uids * sizeof(SceUID));
		}
		else
			state_skip(p, uids * sizeof(SceUID));
	}
}

void __UtilityDoState(PointerWrap *p)
{
	const int version = state_section(p, "sceUtility", 1, 9);
	bool has_thread;

	if (!version)
		return;

	STATE_DO(p, current_type);
	STATE_DO(p, currentDialogActive);
	save_dialog.ops->do_state(p);
	msg_dialog.ops->do_state(p);
	osk_dialog.ops->do_state(p);
	netconf_dialog.ops->do_state(p);
	screenshot_dialog.ops->do_state(p);
	gamedata_install_dialog.ops->do_state(p);

	loaded_modules_do_state(p, version >= 2);

	if (version >= 7)
		swapped_modules_do_state(p);
	/* An older state has no record of what we swapped in, so an unload will leave those modules loaded
	 * rather than risk freeing something the game owns. */
	else if (state_loading(p))
		forget_swapped();

	if (version >= 3)
		STATE_DO(p, volatile_unlock_event);
	else
		volatile_unlock_event = -1;
	coretiming_restore(volatile_unlock_event, "UtilityVolatileUnlock", volatile_unlock);

	has_thread = access_thread.entry != 0;
	if (version >= 4)
	{
		STATE_DO(p, has_thread);
		if (has_thread)
		{
			helper_thread_do_state(p, &access_thread);
			if (state_loading(p))
				access_thread_initializing = false;
		}
	}
	else
		has_thread = false;

	if (version >= 5)
		STATE_DO(p, access_thread_finished);

	/* Dialogs an older state doesn't have mustn't keep this session's state. */
	if (version >= 6)
		np_signin_dialog.ops->do_state(p);
	else if (state_loading(p))
		dialog_reset(&np_signin_dialog);
	if (version >= 8)
		game_sharing_dialog.ops->do_state(p);
	else if (state_loading(p))
		dialog_reset(&game_sharing_dialog);
	if (version >= 9)
		html_viewer_dialog.ops->do_state(p);
	else if (state_loading(p))
		dialog_reset(&html_viewer_dialog);

	if (!has_thread && access_thread.entry)
	{
		helper_thread_forget(&access_thread);
		access_thread_initializing = false;
	}

	state_section_end(p, "sceUtility");
}

void __UtilityShutdown(void)
{
	int i;

	for (i = 0; i < UTILITY_DIALOG_COUNT; i++)
		if (psp_dialogs[i])
			psp_dialogs[i]->ops->shutdown(true);

	/* Don't need to free it during shutdown, may have already been freed. */
	if (access_thread.entry)
		helper_thread_forget(&access_thread);
	access_thread_finished     = true;
	access_thread_initializing = false;
}

/* On a PSP, dialog init and shutdown happen partly at the accessThread priority and partly at the
 * graphicsThread priority, one phase after the other. One helper thread that switches priority per
 * phase reproduces who gets to run when - e.g. a game thread with worse priority than both doesn't
 * run again until the dialog has finished starting up or shutting down. */
static int phase_priority(int priority, int fallback)
{
	return priority >= 0x08 && priority <= 0x77 ? priority : fallback;
}

/* It ends up in an ORI immediate and as the helper's priority, so it has to at least be one. */
static int helper_priority(int priority)
{
	return priority >= 0 && priority <= 0x7F ? priority : 0x20;
}

/* What such a thread does. s0 has how long a part of it takes. */
static u32 *emit_syscall(u32 *code, const char *module, const char *func)
{
	*code++ = hle_syscall_op_by_name(module, func);
	return code;
}

static u32 *emit_work(u32 *code)
{
	*code++ = MIPS_MAKE_ORI(MIPS_REG_A0, MIPS_REG_S0, 0);
	return emit_syscall(code, "sceUtility", "__UtilityWorkUs");
}

static u32 *emit_priority(u32 *code, int priority)
{
	*code++ = MIPS_MAKE_ORI(MIPS_REG_A0, MIPS_REG_ZERO, 0);
	*code++ = MIPS_MAKE_ORI(MIPS_REG_A1, MIPS_REG_ZERO, priority);
	return emit_syscall(code, "ThreadManForUser", "sceKernelChangeThreadPriority");
}

static u32 *emit_end(u32 *code, utility_dialog_type_t type, const char *func)
{
	*code++ = MIPS_MAKE_ORI(MIPS_REG_A0, MIPS_REG_ZERO, (int)type);
	*code++ = MIPS_MAKE_JR_RA();
	return emit_syscall(code, "sceUtility", func);
}

static void start_access_thread(const u32 *code, int count, int priority, int part_delay)
{
	cleanup_threads(true);
	helper_thread_create(&access_thread, "ScePafJob", code, count, priority, 0x200);
	helper_thread_start(&access_thread, part_delay, 0);
	access_thread_finished = false;
}

void utility_start_init_thread(utility_dialog_type_t type, int delay_us, int access_priority, int graphics_priority)
{
	u32 insts[32];
	u32 *code = insts;

	access_priority   = helper_priority(access_priority);
	graphics_priority = phase_priority(graphics_priority, access_priority);

	/* Make sure we don't discard/deadbeef a0. */
	*code++ = MIPS_MAKE_ORI(MIPS_REG_S0, MIPS_REG_A0, 0);
	*code++ = MIPS_MAKE_ORI(MIPS_REG_A0, MIPS_REG_ZERO, 0);
	*code++ = MIPS_MAKE_ORI(MIPS_REG_A1, MIPS_REG_ZERO, 0);
	*code++ = MIPS_MAKE_ORI(MIPS_REG_A2, MIPS_REG_ZERO, 0);
	code    = emit_syscall(code, "sceSuspendForUser", "sceKernelVolatileMemLock");
	/* Loading */
	code    = emit_work(code);
	code    = emit_work(code);
	code    = emit_work(code);
	/* Setting up the dialog, then the status goes to RUNNING. */
	code    = emit_priority(code, graphics_priority);
	code    = emit_work(code);
	code    = emit_end(code, type, "__UtilityInitDialog");

	start_access_thread(insts, (int)(code - insts), access_priority, delay_us / 4);
	access_thread_initializing = true;
}

void utility_start_shutdown_thread(utility_dialog_type_t type, int delay_us, int access_priority, int graphics_priority)
{
	u32 insts[32];
	u32 *code = insts;

	access_priority   = helper_priority(access_priority);
	graphics_priority = phase_priority(graphics_priority, access_priority);

	/* Make sure we don't discard/deadbeef 'em. */
	*code++ = MIPS_MAKE_ORI(MIPS_REG_S0, MIPS_REG_A0, 0);
	/* Tearing down the dialog. It's in parts so that better-priority rescheduling happens. The windows
	 * aren't this regular, but close. */
	code    = emit_priority(code, graphics_priority);
	code    = emit_work(code);
	code    = emit_work(code);
	/* Cleaning up */
	code    = emit_priority(code, access_priority);
	code    = emit_work(code);
	code    = emit_work(code);
	/* Then the status goes to NONE. For savedata that's at priority 0x20, whatever the dialog's thread
	 * priorities: a caller at 0x20 gets the CPU back first and sees SHUTDOWN, one at 0x21 or worse only
	 * NONE (pspautotests utility/savedata/shutdownstatus). Freak Out calls ShutdownStart from 0x20 and
	 * waits for SHUTDOWN; NFL Street 3 calls it from 111 and then InitStart straight away. */
	code    = emit_priority(code, type == UTILITY_DIALOG_SAVEDATA ? 0x20 : access_priority);
	code    = emit_end(code, type, "__UtilityFinishDialog");

	/* Starting the thread reschedules normally, so a caller with worse priority than every phase
	 * only runs again once the status is NONE. */
	start_access_thread(insts, (int)(code - insts), access_priority, delay_us / 4);
	access_thread_initializing = false;
}

/* The system calls of that thread */

static int UtilityWorkUs(int us)
{
	/* This blocks, but other better priority threads can get time.
	 * Simulate this by allowing a reschedule. */
	if (us > 1000)
	{
		hleEatMicro(1000);
		return hleDelayResult(hleNoLog(0), "utility work", us - 1000);
	}
	hleEatMicro(us);
	hleReSchedule("utility work");
	return hleNoLog(0);
}

static int UtilityInitDialog(int type)
{
	psp_dialog_t *dialog = find_dialog(type);

	access_thread_finished     = true;
	access_thread_initializing = false;
	if (dialog)
		return hleLogDebug(LOG_sceUtility, dialog_finish_init(dialog));
	return hleLogError(LOG_sceUtility, 0, "invalid dialog type?");
}

static int UtilityFinishDialog(int type)
{
	psp_dialog_t *dialog = find_dialog(type);

	access_thread_finished = true;
	if (dialog)
		return hleLogDebug(LOG_sceUtility, dialog_finish_shutdown(dialog));
	return hleLogError(LOG_sceUtility, 0, "invalid dialog type?");
}

/* What the calls of most dialogs do. level is for the log. */

#define LOG_AT(level, ...) hle_log(LOG_sceUtility, level, __FILE__, __LINE__, __VA_ARGS__, NULL)

static int wrong_type(int level)
{
	return LOG_AT(level, SCE_ERROR_UTILITY_WRONG_TYPE, "wrong dialog type");
}

static int shutdown_start(int type, int level, int wrong_level)
{
	if (current_type != type)
		return wrong_type(wrong_level);

	deactivate_dialog();
	return LOG_AT(level, psp_dialogs[type]->ops->shutdown(false));
}

static int update(int type, int speed, int level, int wrong_level)
{
	if (current_type != type)
		return wrong_type(wrong_level);
	return LOG_AT(level, psp_dialogs[type]->ops->update(speed));
}

static int log_status(dialog_status_t status, int level)
{
	cleanup_threads(false);
	if (old_status != (int)status)
	{
		old_status = status;
		return LOG_AT(level, status, "status changed: %s", dialog_status_name(status));
	}
	return hleLogVerbose(LOG_sceUtility, status, "status: %s", dialog_status_name(status));
}

static int get_status(int type, int level)
{
	/* Spam in Danball Senki BOOST. */
	if (current_type != type)
		return wrong_type(DEBUG_LEVEL);
	return log_status(dialog_get_status(psp_dialogs[type]), level);
}

static int sceUtilitySavedataInitStart(u32 address)
{
	if (dialog_busy() && current_type != UTILITY_DIALOG_SAVEDATA && psp_compat_flags()->YugiohSaveFix)
	{
		psp_dialog_t *other = find_dialog(current_type);

		WARN_LOG(LOG_sceUtility, "Yugioh Savedata Correction");
		/* Its own lock first, so the unlock below only takes one its thread held. */
		dialog_finish_volatile(other);
		if (access_thread.entry)
		{
			helper_thread_terminate(&access_thread);
			destroy_access_thread();
			access_thread_finished = true;
			/* Try to unlock in case other dialog was shutting down. */
			KernelVolatileMemUnlock(0);
		}
		other->ops->shutdown(true);
	}

	return hleLogDebug(LOG_sceUtility, init_start(UTILITY_DIALOG_SAVEDATA, address));
}

static int sceUtilitySavedataShutdownStart(void)
{
	int result;

	if (current_type != UTILITY_DIALOG_SAVEDATA)
		return wrong_type(WARNING_LEVEL);

	deactivate_dialog();
	result = save_dialog.ops->shutdown(false);
	hleEatCycles(30000);
	return hleLogDebug(LOG_sceUtility, result);
}

static int sceUtilitySavedataGetStatus(void)
{
	dialog_status_t status;

	if (current_type != UTILITY_DIALOG_SAVEDATA)
	{
		hleEatCycles(200);
		return wrong_type(DEBUG_LEVEL);
	}

	status = dialog_get_status(&save_dialog);
	hleEatCycles(200);
	return log_status(status, DEBUG_LEVEL);
}

static int sceUtilitySavedataUpdate(int speed)
{
	int result;

	if (current_type != UTILITY_DIALOG_SAVEDATA)
		return wrong_type(WARNING_LEVEL);

	result = hleLogDebug(LOG_sceUtility, save_dialog.ops->update(speed));
	if (result >= 0)
		return hleDelayResult(result, "savedata update", 300);
	return result;
}

static int load_module(u32 id, bool av)
{
	const int i = find_module(id);
	const utility_module_t *module;
	const u16 *need;
	u32 address = 0;
	u32 size;

	if (i < 0)
		return av ? SCE_ERROR_AV_MODULE_BAD_ID : SCE_ERROR_MODULE_BAD_ID;
	if (module_states[i].loaded)
		return av ? SCE_ERROR_AV_MODULE_ALREADY_LOADED : SCE_ERROR_MODULE_ALREADY_LOADED;

	/* Some games, like Kamen Rider Climax Heroes OOO, require an error if dependencies aren't loaded yet. */
	module = &modules[i];
	for (need = module->needs; need && *need; need++)
		if (!module_states[find_module(*need)].loaded)
			return SCE_KERNEL_ERROR_LIBRARY_NOTFOUND;

	/* The firmware's own brings its memory. */
	size = module->library && hle_library_disabled(module->library) ? 0 : module->size;
	if (size != 0)
	{
		char name[128];

		snprintf(name, sizeof(name), "UtilityModule/%3x_%s", id, module->name);
		address = block_alloc(&userMemory, &size, false, name);
		if (address == (u32)-1)
		{
			/* Our sizes are rough, so the real module may well have fit. HLE doesn't need the block. */
			WARN_LOG(LOG_sceUtility, "No room for utility module %03x (%08x bytes), loading it without its memory", id, size);
			address = 0;
			size    = 0;
		}
	}
	module_states[i].loaded  = true;
	module_states[i].address = address;
	if (module->notify)
		module->notify(true, address, size);
	return 0;
}

static int unload_module(u32 id, bool av)
{
	const int i = find_module(id);

	if (i < 0)
		return av ? SCE_ERROR_AV_MODULE_BAD_ID : SCE_ERROR_MODULE_BAD_ID;
	if (!module_states[i].loaded)
		return av ? SCE_ERROR_AV_MODULE_NOT_LOADED : SCE_ERROR_MODULE_NOT_LOADED;
	if (module_states[i].address != 0)
		block_free(&userMemory, module_states[i].address);
	module_states[i].loaded = false;

	if (modules[i].notify)
		modules[i].notify(false, 0, 0);
	return 0;
}

/* Loading a module that is already loaded is a normal answer, not a fault: a game asks for the
 * libraries it wants without tracking whether something else already brought them in, and just
 * ignores this (Tekken 6 loads av_avcodec three times and never unloads it). Everything else that
 * comes back from here is worth an error. */
static int log_module_load(int result)
{
	if (result == (int)SCE_ERROR_MODULE_ALREADY_LOADED || result == (int)SCE_ERROR_AV_MODULE_ALREADY_LOADED)
		return hleLogDebug(LOG_sceUtility, result, "already loaded");
	return hleLogDebugOrError(LOG_sceUtility, result);
}

/* Same as sceUtilityLoadModule, just limited in categories.
 * It seems this just loads module 0x300 + module & 0xFF.. */
static u32 sceUtilityLoadAvModule(u32 module)
{
	if (module > 7)
		return hleLogError(LOG_sceUtility, SCE_ERROR_AV_MODULE_BAD_ID, "invalid module id");
	return hleDelayResult(log_module_load(load_module(0x300 | module, true)), "utility av module loaded", 25000);
}

static u32 sceUtilityUnloadAvModule(u32 module)
{
	if (module > 7)
		return hleLogError(LOG_sceUtility, SCE_ERROR_AV_MODULE_BAD_ID, "invalid module id");
	return hleDelayResult(hleLogDebugOrError(LOG_sceUtility, unload_module(0x300 | module, true)), "utility av module unloaded", 800);
}

/* TODO: Each module has its own timing, technically, but these are a low-end. */
static u32 sceUtilityLoadModule(u32 module)
{
	return hleDelayResult(log_module_load(load_module(module, false)), "utility module loaded", module == 0x3FF ? 130 : 25000);
}

static u32 sceUtilityUnloadModule(u32 module)
{
	return hleDelayResult(hleLogDebugOrError(LOG_sceUtility, unload_module(module, false)), "utility module unloaded", module == 0x3FF ? 110 : 400);
}

static int sceUtilityMsgDialogInitStart(u32 address)
{
	return hleLogInfo(LOG_sceUtility, init_start(UTILITY_DIALOG_MSG, address));
}

static int sceUtilityMsgDialogShutdownStart(void)
{
	return shutdown_start(UTILITY_DIALOG_MSG, DEBUG_LEVEL, WARNING_LEVEL);
}

static int sceUtilityMsgDialogUpdate(int speed)
{
	int result;

	if (current_type != UTILITY_DIALOG_MSG)
		return wrong_type(WARNING_LEVEL);

	result = hleLogDebug(LOG_sceUtility, msg_dialog.ops->update(speed));
	if (result >= 0)
		return hleDelayResult(result, "msgdialog update", 800);
	return result;
}

static int sceUtilityMsgDialogGetStatus(void)
{
	return get_status(UTILITY_DIALOG_MSG, DEBUG_LEVEL);
}

static int sceUtilityMsgDialogAbort(void)
{
	if (current_type != UTILITY_DIALOG_MSG)
		return wrong_type(WARNING_LEVEL);
	return hleLogDebug(LOG_sceUtility, msg_dialog_abort());
}

/* On screen keyboard */
static int sceUtilityOskInitStart(u32 address)
{
	return hleLogInfo(LOG_sceUtility, init_start(UTILITY_DIALOG_OSK, address));
}

static int sceUtilityOskShutdownStart(void)
{
	return shutdown_start(UTILITY_DIALOG_OSK, DEBUG_LEVEL, WARNING_LEVEL);
}

static int sceUtilityOskUpdate(int speed)
{
	/* This is the vblank period, plus a little slack. Needed to fix timing bug in Ghost Recon: Predator.
	 * See issue #12044. */
	if (current_type == UTILITY_DIALOG_OSK)
		hleEatCycles((int)(CPU_HZ * (0.7315 + 0.1) * 0.001));
	return update(UTILITY_DIALOG_OSK, speed, DEBUG_LEVEL, WARNING_LEVEL);
}

static int sceUtilityOskGetStatus(void)
{
	return get_status(UTILITY_DIALOG_OSK, DEBUG_LEVEL);
}

static int sceUtilityNetconfInitStart(u32 address)
{
	return hleLogInfo(LOG_sceUtility, init_start(UTILITY_DIALOG_NET, address));
}

static int sceUtilityNetconfShutdownStart(void)
{
	return shutdown_start(UTILITY_DIALOG_NET, DEBUG_LEVEL, WARNING_LEVEL);
}

static int sceUtilityNetconfUpdate(int speed)
{
	return update(UTILITY_DIALOG_NET, speed, DEBUG_LEVEL, WARNING_LEVEL);
}

static int sceUtilityNetconfGetStatus(void)
{
	return get_status(UTILITY_DIALOG_NET, DEBUG_LEVEL);
}

/* Whether there is a net configuration of that number, 1 to n: 0 if there is. Some homebrew may only
 * support 10. We only have 1 faked one. */
static int sceUtilityCheckNetParam(int id)
{
	const bool available = id >= 0 && id <= PSP_NETPARAM_MAX_NUMBER_DUMMY_ENTRIES;

	return hleLogDebugOrError(LOG_sceUtility, available ? 0 : SCE_ERROR_NETPARAM_BAD_NETCONF);
}

/* What the last one of the network configurations was, not how many there are */
static const u32 latest_net_param = 1;

/* One of the values of net configuration id, 1 to n. 0 is valid, but seems to be a copy of the last one
 * requested. Let's figure out what games use this. */
static int sceUtilityGetNetParam(int id, int param, u32 address)
{
	char text[256];              /* FIXME: 8021X and proxy names max length = 255 chars? */
	const void *data = text;     /* a string, */
	u32 size         = 0;
	u32 value        = 0;        /* or a number if there is no size */
	bool half        = false;    /* of 16 bits */

	if (id < 0 || id > 24)
		return hleLogWarning(LOG_sceUtility, SCE_ERROR_NETPARAM_BAD_NETCONF, "invalid id=%d", id);
	/* Is this allowed? */
	if (!g_netApctlInited)
		WARN_LOG_ONCE(getnetparam_early, LOG_sceNet, "sceUtilityGetNetParam called before initializing netApctl!");

	/* TODO: Replace the temporary netApctlInfo with netConfInfo, since some of netApctlInfo contents supposed to be
	 * taken from netConfInfo during ApctlInit, while sceUtilityGetNetParam can be used before Apctl Initialized */
	memset(text, 0, sizeof(text));
	switch (param)
	{
		case PSP_NETPARAM_NAME:
			snprintf(text, sizeof(text), "%s%d", NET_CONFIG_NAME, id == 0 ? (int)latest_net_param : id);
			size = APCTL_PROFILENAME_MAXLEN;
			break;
		case PSP_NETPARAM_SSID:
			data = netApctlInfo.ssid;
			size = APCTL_SSID_MAXLEN;
			break;
		case PSP_NETPARAM_SECURE:
			/* 0 is no security, 1 is WEP (64-bit), 2 is WEP (128-bit), 3 is WPA (256-bit ?). */
			value = 1;
			break;
		case PSP_NETPARAM_WEPKEY:
			/* WEP 64-bit = 10 hex digits key or 5-digit ASCII equivalent
			 * WEP 128-bit = 26 hex digits key or 13-digit ASCII equivalent
			 * WEP 256-bit = 58 hex digits key or 29-digit ASCII equivalent
			 * WPA 256-bit = 64 hex digits key or 8 to 63-chars ASCII passphrases? */
			data = "XXXXX";
			size = 5;
			break;
		case PSP_NETPARAM_IS_STATIC_IP:
			/* 0 is DHCP, 1 is static, 2 is PPPOE. */
			value = 1;
			break;
		case PSP_NETPARAM_IP:
			data = netApctlInfo.ip;
			size = APCTL_IPADDR_MAXLEN;
			break;
		case PSP_NETPARAM_NETMASK:
			data = netApctlInfo.subNetMask;
			size = APCTL_IPADDR_MAXLEN;
			break;
		case PSP_NETPARAM_ROUTE:
			data = netApctlInfo.gateway;
			size = APCTL_IPADDR_MAXLEN;
			break;
		case PSP_NETPARAM_MANUAL_DNS:
			/* 0 is auto, 1 is manual. We always use manual. */
			value = 1;
			break;
		case PSP_NETPARAM_PRIMARYDNS:
			data = netApctlInfo.primaryDns;
			size = APCTL_IPADDR_MAXLEN;
			break;
		case PSP_NETPARAM_SECONDARYDNS:
			data = netApctlInfo.secondaryDns;
			size = APCTL_IPADDR_MAXLEN;
			break;
		case PSP_NETPARAM_PROXY_USER:
		case PSP_NETPARAM_PROXY_PASS:
		case PSP_NETPARAM_8021X_USER:
		case PSP_NETPARAM_8021X_PASS:
			strlcpy(text, "PPSSPP", sizeof(text));
			size = 255;
			break;
		case PSP_NETPARAM_USE_PROXY:
			value = netApctlInfo.useProxy;
			break;
		case PSP_NETPARAM_PROXY_SERVER:
			data = netApctlInfo.proxyUrl;
			size = APCTL_URL_MAXLEN;
			break;
		case PSP_NETPARAM_PROXY_PORT:
			value = netApctlInfo.proxyPort;
			half  = true;
			break;
		case PSP_NETPARAM_VERSION:
			/* 0 is not used, 1 is old version, 2 is new version. */
			value = 2;
			break;
		case PSP_NETPARAM_UNKNOWN:
			/* reserved? */
			DEBUG_LOG(LOG_sceUtility, "sceUtilityGetNetParam - Unknown Param(%d)", param);
			break;
		case PSP_NETPARAM_8021X_AUTH_TYPE:
			/* 0 is none, 1 is EAP (MD5). */
			value = netApctlInfo.eapType;
			break;
		case PSP_NETPARAM_WPA_TYPE:
			/* 0 is key in hexadecimal format, 1 is key in ASCII format. */
			value = 1;
			break;
		case PSP_NETPARAM_WPA_KEY:
			/* FIXME: WPA 256-bit = 64 hex digits key or 8 to 63-chars ASCII passphrases? */
			strlcpy(text, "XXXXXXXX", sizeof(text));
			size = 63;
			break;
		case PSP_NETPARAM_BROWSER:
			/* 0 is to not start the native browser, 1 is to start it. */
			value = netApctlInfo.startBrowser;
			break;
		case PSP_NETPARAM_WIFI_CONFIG:
			/* 0 is no config, 1 is unknown (WISP ?), 2 is Playstation Spot, 3 is unknown.
			 * netApctlInfo.wifisp ? */
			break;
		default:
			return hleLogWarning(LOG_sceUtility, SCE_ERROR_NETPARAM_BAD_PARAM, "invalid param=%d", param);
	}

	if (!IsValidRange(address, size ? size : half ? 2 : 4))
		return hleLogError(LOG_sceNet, -1, "invalid arg");
	if (size)
		MemcpyToGuestUnchecked(address, data, size);
	else if (half)
		WriteUnchecked_U16((u16)value, address);
	else
		WriteUnchecked_U32(value, address);
	return hleLogDebug(LOG_sceUtility, 0);
}

static int sceUtilityGetNetParamLatestID(u32 address)
{
	WriteOrException_U32(latest_net_param, address);
	return hleLogDebug(LOG_sceUtility, 0);
}

/* TODO: Implement all sceUtilityScreenshot* for real, it doesn't seem to be complex
 * but it requires more investigation */
static int sceUtilityScreenshotInitStart(u32 address)
{
	return hleLogWarning(LOG_sceUtility, init_start(UTILITY_DIALOG_SCREENSHOT, address));
}

static int sceUtilityScreenshotShutdownStart(void)
{
	return shutdown_start(UTILITY_DIALOG_SCREENSHOT, WARNING_LEVEL, WARNING_LEVEL);
}

static int sceUtilityScreenshotUpdate(int speed)
{
	return update(UTILITY_DIALOG_SCREENSHOT, speed, WARNING_LEVEL, WARNING_LEVEL);
}

static int sceUtilityScreenshotGetStatus(void)
{
	return get_status(UTILITY_DIALOG_SCREENSHOT, WARNING_LEVEL);
}

static int sceUtilityScreenshotContStart(u32 address)
{
	if (current_type != UTILITY_DIALOG_SCREENSHOT)
		return wrong_type(WARNING_LEVEL);
	return hleLogWarning(LOG_sceUtility, screenshot_cont_start());
}

static int sceUtilityGamedataInstallInitStart(u32 address)
{
	return hleLogInfo(LOG_sceUtility, init_start(UTILITY_DIALOG_GAMEDATAINSTALL, address));
}

static int sceUtilityGamedataInstallShutdownStart(void)
{
	return shutdown_start(UTILITY_DIALOG_GAMEDATAINSTALL, DEBUG_LEVEL, WARNING_LEVEL);
}

static int sceUtilityGamedataInstallUpdate(int speed)
{
	return update(UTILITY_DIALOG_GAMEDATAINSTALL, speed, DEBUG_LEVEL, WARNING_LEVEL);
}

static int sceUtilityGamedataInstallGetStatus(void)
{
	dialog_status_t status;

	/* This is called incorrectly all the time by some games. So let's not bother warning. */
	if (current_type != UTILITY_DIALOG_GAMEDATAINSTALL)
	{
		hleEatCycles(200);
		return wrong_type(DEBUG_LEVEL);
	}

	status = dialog_get_status(&gamedata_install_dialog);
	cleanup_threads(false);
	return hleLogDebug(LOG_sceUtility, status, "status: %s", dialog_status_name(status));
}

static int sceUtilityGamedataInstallAbort(void)
{
	if (current_type != UTILITY_DIALOG_GAMEDATAINSTALL)
		return wrong_type(WARNING_LEVEL);

	deactivate_dialog();
	return hleLogDebug(LOG_sceUtility, gamedata_install_abort());
}

static const char *system_param_name(int param)
{
	switch (param)
	{
		case PSP_SYSTEMPARAM_ID_STRING_NICKNAME:
			return "STRING_NICKNAME";
		case PSP_SYSTEMPARAM_ID_INT_ADHOC_CHANNEL:
			return "INT_ADHOC_CHANNEL";
		case PSP_SYSTEMPARAM_ID_INT_WLAN_POWERSAVE:
			return "INT_WLAN_POWERSAVE";
		case PSP_SYSTEMPARAM_ID_INT_DATE_FORMAT:
			return "INT_DATE_FORMAT";
		case PSP_SYSTEMPARAM_ID_INT_TIME_FORMAT:
			return "INT_TIME_FORMAT";
		case PSP_SYSTEMPARAM_ID_INT_TIMEZONE:
			return "INT_TIMEZONE";
		case PSP_SYSTEMPARAM_ID_INT_DAYLIGHTSAVINGS:
			return "INT_DAYLIGHTSAVINGS";
		case PSP_SYSTEMPARAM_ID_INT_LANGUAGE:
			return "INT_LANGUAGE";
		case PSP_SYSTEMPARAM_ID_INT_BUTTON_PREFERENCE:
			return "INT_BUTTON_PREFERENCE";
		case PSP_SYSTEMPARAM_ID_INT_LOCK_PARENTAL_LEVEL:
			return "INT_LOCK_PARENTAL_LEVEL";
		default:
			return "N/A";
	}
}

/* TODO: should save to config file */
static u32 sceUtilitySetSystemParamString(u32 id, u32 address)
{
	return hleLogWarning(LOG_sceUtility, 0, "UNIMPL (%s)", system_param_name(id));
}

static u32 sceUtilityGetSystemParamString(u32 id, u32 address, int size)
{
	const char *name;

	/* A size that isn't positive can't hold the string, and that's what the PSP reports - not a
	 * bad-buffer error. Range checking it first would turn a negative size into a huge range.
	 * TODO: What error code? */
	if (size > 0 && !IsValidRange(address, size))
		return hleLogError(LOG_sceUtility, -1);
	if (id != PSP_SYSTEMPARAM_ID_STRING_NICKNAME)
		return hleLogError(LOG_sceUtility, SCE_ERROR_UTILITY_INVALID_SYSTEM_PARAM_ID);

	/* If there's not enough space for the string and null terminator, fail. */
	name = config_nickname();
	if (size <= (int)strlen(name))
		return hleNoLog(SCE_ERROR_UTILITY_STRING_TOO_LONG);
	/* TODO: should we zero-pad the output as strncpy does? */
	strncpy((char *)GetPointerWriteUnchecked(address), name, size);
	return hleLogDebug(LOG_sceUtility, 0, "(%s)", system_param_name(id));
}

static u32 sceUtilitySetSystemParamInt(u32 id, u32 value)
{
	switch (id)
	{
		case PSP_SYSTEMPARAM_ID_INT_ADHOC_CHANNEL:
			if (value != 0 && value != 1 && value != 6 && value != 11)
				return hleLogError(LOG_sceUtility, SCE_ERROR_UTILITY_INVALID_ADHOC_CHANNEL);
			/* Save the setting? We don't really care about this one. */
			break;
		case PSP_SYSTEMPARAM_ID_INT_WLAN_POWERSAVE:
			break;
		default:
			/* PSP can only set above int parameters */
			return hleLogError(LOG_sceUtility, SCE_ERROR_UTILITY_INVALID_SYSTEM_PARAM_ID);
	}
	return hleLogDebug(LOG_sceUtility, 0, "(%s)", system_param_name(id));
}

static u32 sceUtilityGetSystemParamInt(u32 id, u32 address)
{
	u32 param = 0;

	switch (id)
	{
		case PSP_SYSTEMPARAM_ID_INT_ADHOC_CHANNEL:
			param = config_adhoc_channel();
			/* Only once adhocctl is up. The FIXME below wondered whether this error depends on that,
			 * and it does - utility/systemparam gets a plain 0 out of the hardware before any adhoc
			 * module is initialized, which is the state nearly every game asks this in. */
			if (param == PSP_SYSTEMPARAM_ADHOC_CHANNEL_AUTOMATIC && netAdhocctlInited)
			{
				/* FIXME: Actually.. it's always returning 0x800ADF4 regardless using Auto channel or Not, and
				 *        regardless the connection state either.
				 * FIXME: Outputted channel (might be unchanged?) either 0 when not connected to a group yet
				 *        (ie. adhocctlState == ADHOCCTL_STATE_DISCONNECTED), or -1 (0xFFFFFFFF) when a scan is in
				 *        progress (ie. adhocctlState == ADHOCCTL_STATE_SCANNING), or 0x60 early when in connected
				 *        state (ie. adhocctlState == ADHOCCTL_STATE_CONNECTED) right after Creating a group,
				 *        regardless the channel settings. */
				WriteOrException_U32(param, address);
				return hleNoLog(0x800ADF4);
			}
			break;
		case PSP_SYSTEMPARAM_ID_INT_WLAN_POWERSAVE:
			param = config_wlan_power_save() ? PSP_SYSTEMPARAM_WLAN_POWERSAVE_ON : PSP_SYSTEMPARAM_WLAN_POWERSAVE_OFF;
			break;
		case PSP_SYSTEMPARAM_ID_INT_DATE_FORMAT:
			param = config_date_format();
			break;
		case PSP_SYSTEMPARAM_ID_INT_TIME_FORMAT:
			param = config_time_format() == PSP_SYSTEMPARAM_TIME_FORMAT_12HR ? PSP_SYSTEMPARAM_TIME_FORMAT_12HR : PSP_SYSTEMPARAM_TIME_FORMAT_24HR;
			break;
		case PSP_SYSTEMPARAM_ID_INT_TIMEZONE:
			param = config_time_zone();
			break;
		case PSP_SYSTEMPARAM_ID_INT_DAYLIGHTSAVINGS:
			param = config_daylight_savings() ? PSP_SYSTEMPARAM_DAYLIGHTSAVINGS_SAVING : PSP_SYSTEMPARAM_DAYLIGHTSAVINGS_STD;
			break;
		case PSP_SYSTEMPARAM_ID_INT_LANGUAGE:
			param = GetPSPLanguage();
			if (psp_compat_flags()->EnglishOrJapaneseOnly && param != PSP_SYSTEMPARAM_LANGUAGE_JAPANESE)
				param = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
			break;
		case PSP_SYSTEMPARAM_ID_INT_BUTTON_PREFERENCE:
			param = psp_compat_flags()->ForceCircleButtonConfirm ? PSP_SYSTEMPARAM_BUTTON_CIRCLE : config_button_preference();
			break;
		case PSP_SYSTEMPARAM_ID_INT_LOCK_PARENTAL_LEVEL:
			param = config_parental_level();
			break;
		default:
			return hleLogError(LOG_sceUtility, SCE_ERROR_UTILITY_INVALID_SYSTEM_PARAM_ID);
	}

	WriteOrException_U32(param, address);
	return hleLogInfo(LOG_sceUtility, 0, "(%s): %08x", system_param_name(id), param);
}

/* Driver 76 actually checks using sceKernelGetModuleIdList, so we load the HLE module here for checking */
static u32 sceUtilityLoadNetModule(u32 module)
{
	/* PSP_NET_MODULE_COMMON on pspsdk */
	static const char *const common[] = { "flash0:/kd/ifhandle.prx", "flash0:/kd/pspnet.prx" };
	/* PSP_NET_MODULE_ADHOC on pspsdk */
	static const char *const adhoc[] =
	{
		"flash0:/kd/pspnet_adhoc.prx",
		"flash0:/kd/pspnet_adhocctl.prx",
		"flash0:/kd/pspnet_adhoc_matching.prx",
		"flash0:/kd/pspnet_adhoc_download.prx",
		"flash0:/kd/pspnet_adhoc_discover.prx"
	};
	const char *const *paths = module == 1 ? common : adhoc;
	const int count          = module == 1 ? (int)ARRAY_SIZE(common) : module == 2 ? (int)ARRAY_SIZE(adhoc) : 0;
	int i;

	for (i = 0; i < count; i++)
	{
		int uid;

		hle_push_call("ModuleMgrForUser", "sceKernelLoadModule");
		uid = (int)sceKernelLoadModule(paths[i], 0, 0);
		if (uid >= 0)
		{
			hle_push_call("ModuleMgrForUser", "sceKernelStartModule");
			sceKernelStartModule(uid, 0, 0, 0, 0);
		}
	}
	return hleLogInfo(LOG_sceUtility, 0, "FAKE");
}

static u32 sceUtilityUnloadNetModule(u32 module)
{
	return hleLogInfo(LOG_sceUtility, 0, "FAKE");
}

static int sceUtilityNpSigninInitStart(u32 address)
{
	return hleLogInfo(LOG_sceUtility, init_start(UTILITY_DIALOG_NPSIGNIN, address));
}

static int sceUtilityNpSigninShutdownStart(void)
{
	return shutdown_start(UTILITY_DIALOG_NPSIGNIN, DEBUG_LEVEL, WARNING_LEVEL);
}

static int sceUtilityNpSigninUpdate(int speed)
{
	return update(UTILITY_DIALOG_NPSIGNIN, speed, DEBUG_LEVEL, WARNING_LEVEL);
}

static int sceUtilityNpSigninGetStatus(void)
{
	return get_status(UTILITY_DIALOG_NPSIGNIN, DEBUG_LEVEL);
}

static void sceUtilityInstallInitStart(u32 unknown)
{
	WARN_LOG(LOG_sceUtility, "UNIMPL sceUtilityInstallInitStart()");
	hleNoLogVoid();
}

static int sceUtilityStoreCheckoutShutdownStart(void)
{
	return hleLogError(LOG_sceUtility, 0, "UNIMPL");
}

static int sceUtilityStoreCheckoutInitStart(u32 address)
{
	return hleLogError(LOG_sceUtility, 0, "UNIMPL");
}

static int sceUtilityStoreCheckoutUpdate(int speed)
{
	return hleLogError(LOG_sceUtility, 0, "UNIMPL");
}

static int sceUtilityStoreCheckoutGetStatus(void)
{
	return hleLogError(LOG_sceUtility, 0, "UNIMPL");
}

/* We don't implement game sharing: a placeholder dialog runs the normal lifecycle and reports that
 * the user cancelled. Outside it, WRONG_TYPE is the normal answer (a PSP gives it for any type
 * other than the last one started), and games like Sega Rally poll GetStatus every frame. */
static int sceUtilityGameSharingInitStart(u32 address)
{
	return hleLogWarning(LOG_sceUtility, init_start(UTILITY_DIALOG_GAMESHARING, address), "not implemented, will report cancelled");
}

static int sceUtilityGameSharingShutdownStart(void)
{
	return shutdown_start(UTILITY_DIALOG_GAMESHARING, DEBUG_LEVEL, DEBUG_LEVEL);
}

static int sceUtilityGameSharingUpdate(int speed)
{
	return update(UTILITY_DIALOG_GAMESHARING, speed, DEBUG_LEVEL, DEBUG_LEVEL);
}

static int sceUtilityGameSharingGetStatus(void)
{
	return get_status(UTILITY_DIALOG_GAMESHARING, DEBUG_LEVEL);
}

/* The HtmlViewer keeps its own state on a PSP: other dialogs don't make it busy or change its type,
 * and until one has been started its calls return WRONG_TYPE (utility/dialog/htmlviewer). */
static int sceUtilityHtmlViewerInitStart(u32 address)
{
	return hleLogInfo(LOG_sceUtility, html_viewer_dialog.ops->init(address));
}

static int sceUtilityHtmlViewerShutdownStart(void)
{
	if (!html_viewer_has_started())
		return wrong_type(DEBUG_LEVEL);
	return hleLogDebug(LOG_sceUtility, html_viewer_dialog.ops->shutdown(false));
}

static int sceUtilityHtmlViewerUpdate(int speed)
{
	if (!html_viewer_has_started())
		return wrong_type(DEBUG_LEVEL);
	return hleLogDebug(LOG_sceUtility, html_viewer_dialog.ops->update(speed));
}

static int sceUtilityHtmlViewerGetStatus(void)
{
	if (!html_viewer_has_started())
		return wrong_type(DEBUG_LEVEL);
	return hleLogVerbose(LOG_sceUtility, dialog_get_status(&html_viewer_dialog));
}

/* 1 is PSPCM, 2 ACC, and 3 MIC, 4 CAM and 5 GPS, which need ACC first */
static u32 sceUtilityLoadUsbModule(u32 module)
{
	if (module < 1 || module > 5)
		return hleLogError(LOG_sceUtility, 0, "invalid module id");
	return hleLogWarning(LOG_sceUtility, 0, "UNIMPL");
}

static u32 sceUtilityUnloadUsbModule(u32 module)
{
	if (module < 1 || module > 5)
		return hleLogError(LOG_sceUtility, 0, "invalid module id");
	return hleLogWarning(LOG_sceUtility, 0, "UNIMPL");
}

HLE_WRAP1(HLE_RET, sceUtilityLoadNetModule, N)
HLE_WRAP1(HLE_RET, sceUtilityUnloadNetModule, N)
HLE_WRAP0(HLE_RET, sceUtilityNetconfShutdownStart)
HLE_WRAP1(HLE_RET, sceUtilityNetconfInitStart, N)
HLE_WRAP1(HLE_RET, sceUtilityNetconfUpdate, N)
HLE_WRAP0(HLE_RET, sceUtilityNetconfGetStatus)
HLE_WRAP1(HLE_RET, sceUtilityCheckNetParam, N)
HLE_WRAP3(HLE_RET, sceUtilityGetNetParam, N, N, N)
HLE_WRAP1(HLE_RET, sceUtilityGetNetParamLatestID, N)
HLE_WRAP0(HLE_RET, sceUtilityMsgDialogShutdownStart)
HLE_WRAP1(HLE_RET, sceUtilityMsgDialogInitStart, N)
HLE_WRAP1(HLE_RET, sceUtilityMsgDialogUpdate, N)
HLE_WRAP0(HLE_RET, sceUtilityMsgDialogGetStatus)
HLE_WRAP0(HLE_RET, sceUtilityMsgDialogAbort)
HLE_WRAP0(HLE_RET, sceUtilitySavedataShutdownStart)
HLE_WRAP1(HLE_RET, sceUtilitySavedataInitStart, N)
HLE_WRAP1(HLE_RET, sceUtilitySavedataUpdate, N)
HLE_WRAP0(HLE_RET, sceUtilitySavedataGetStatus)
HLE_WRAP0(HLE_RET, sceUtilityOskShutdownStart)
HLE_WRAP1(HLE_RET, sceUtilityOskInitStart, N)
HLE_WRAP1(HLE_RET, sceUtilityOskUpdate, N)
HLE_WRAP0(HLE_RET, sceUtilityOskGetStatus)
HLE_WRAP2(HLE_RET, sceUtilitySetSystemParamString, N, N)
HLE_WRAP2(HLE_RET, sceUtilitySetSystemParamInt, N, N)
HLE_WRAP3(HLE_RET, sceUtilityGetSystemParamString, N, N, N)
HLE_WRAP2(HLE_RET, sceUtilityGetSystemParamInt, N, N)
HLE_WRAP1(HLE_RET, sceUtilityGameSharingInitStart, N)
HLE_WRAP0(HLE_RET, sceUtilityGameSharingShutdownStart)
HLE_WRAP1(HLE_RET, sceUtilityGameSharingUpdate, N)
HLE_WRAP0(HLE_RET, sceUtilityGameSharingGetStatus)
HLE_WRAP0(HLE_RET, sceUtilityHtmlViewerGetStatus)
HLE_WRAP1(HLE_RET, sceUtilityHtmlViewerInitStart, N)
HLE_WRAP0(HLE_RET, sceUtilityHtmlViewerShutdownStart)
HLE_WRAP1(HLE_RET, sceUtilityHtmlViewerUpdate, N)
HLE_WRAP1(HLE_RET, sceUtilityLoadAvModule, N)
HLE_WRAP1(HLE_RET, sceUtilityUnloadAvModule, N)
HLE_WRAP1(HLE_RET, sceUtilityLoadModule, N)
HLE_WRAP1(HLE_RET, sceUtilityUnloadModule, N)
HLE_WRAP1(HLE_RET, sceUtilityScreenshotInitStart, N)
HLE_WRAP0(HLE_RET, sceUtilityScreenshotShutdownStart)
HLE_WRAP1(HLE_RET, sceUtilityScreenshotUpdate, N)
HLE_WRAP0(HLE_RET, sceUtilityScreenshotGetStatus)
HLE_WRAP1(HLE_RET, sceUtilityScreenshotContStart, N)
HLE_WRAP1(HLE_RET, sceUtilityLoadUsbModule, N)
HLE_WRAP1(HLE_RET, sceUtilityUnloadUsbModule, N)
HLE_WRAP1(HLE_RET, sceUtilityGamedataInstallInitStart, N)
HLE_WRAP0(HLE_RET, sceUtilityGamedataInstallShutdownStart)
HLE_WRAP1(HLE_RET, sceUtilityGamedataInstallUpdate, N)
HLE_WRAP0(HLE_RET, sceUtilityGamedataInstallGetStatus)
HLE_WRAP0(HLE_RET, sceUtilityGamedataInstallAbort)
HLE_WRAP1(HLE_RET, sceUtilityNpSigninInitStart, N)
HLE_WRAP0(HLE_RET, sceUtilityNpSigninShutdownStart)
HLE_WRAP1(HLE_RET, sceUtilityNpSigninUpdate, N)
HLE_WRAP0(HLE_RET, sceUtilityNpSigninGetStatus)
HLE_WRAP1(HLE_VOID, sceUtilityInstallInitStart, N)
HLE_WRAP0(HLE_RET, sceUtilityStoreCheckoutShutdownStart)
HLE_WRAP1(HLE_RET, sceUtilityStoreCheckoutInitStart, N)
HLE_WRAP1(HLE_RET, sceUtilityStoreCheckoutUpdate, N)
HLE_WRAP0(HLE_RET, sceUtilityStoreCheckoutGetStatus)
HLE_WRAP1(HLE_RET, UtilityFinishDialog, N)
HLE_WRAP1(HLE_RET, UtilityWorkUs, N)
HLE_WRAP1(HLE_RET, UtilityInitDialog, N)

static const HLEFunction sceUtility[] =
{
	{ 0x1579A159, &Wrap_sceUtilityLoadNetModule, "sceUtilityLoadNetModule", 'x', "x" },
	{ 0x64D50C56, &Wrap_sceUtilityUnloadNetModule, "sceUtilityUnloadNetModule", 'x', "x" },

	{ 0xF88155F6, &Wrap_sceUtilityNetconfShutdownStart, "sceUtilityNetconfShutdownStart", 'i', "" },
	{ 0x4DB1E739, &Wrap_sceUtilityNetconfInitStart, "sceUtilityNetconfInitStart", 'i', "x" },
	{ 0x91E70E35, &Wrap_sceUtilityNetconfUpdate, "sceUtilityNetconfUpdate", 'i', "i" },
	{ 0x6332AA39, &Wrap_sceUtilityNetconfGetStatus, "sceUtilityNetconfGetStatus", 'i', "" },
	{ 0x5EEE6548, &Wrap_sceUtilityCheckNetParam, "sceUtilityCheckNetParam", 'i', "i" },
	{ 0x434D4B3A, &Wrap_sceUtilityGetNetParam, "sceUtilityGetNetParam", 'i', "iix" },
	{ 0x4FED24D8, &Wrap_sceUtilityGetNetParamLatestID, "sceUtilityGetNetParamLatestID", 'i', "x" },

	{ 0x67AF3428, &Wrap_sceUtilityMsgDialogShutdownStart, "sceUtilityMsgDialogShutdownStart", 'i', "" },
	{ 0x2AD8E239, &Wrap_sceUtilityMsgDialogInitStart, "sceUtilityMsgDialogInitStart", 'i', "x" },
	{ 0x95FC253B, &Wrap_sceUtilityMsgDialogUpdate, "sceUtilityMsgDialogUpdate", 'i', "i" },
	{ 0x9A1C91D7, &Wrap_sceUtilityMsgDialogGetStatus, "sceUtilityMsgDialogGetStatus", 'i', "" },
	{ 0x4928BD96, &Wrap_sceUtilityMsgDialogAbort, "sceUtilityMsgDialogAbort", 'i', "" },

	{ 0x9790B33C, &Wrap_sceUtilitySavedataShutdownStart, "sceUtilitySavedataShutdownStart", 'i', "" },
	{ 0x50C4CD57, &Wrap_sceUtilitySavedataInitStart, "sceUtilitySavedataInitStart", 'i', "x" },
	{ 0xD4B95FFB, &Wrap_sceUtilitySavedataUpdate, "sceUtilitySavedataUpdate", 'i', "i" },
	{ 0x8874DBE0, &Wrap_sceUtilitySavedataGetStatus, "sceUtilitySavedataGetStatus", 'i', "" },

	{ 0x3DFAEBA9, &Wrap_sceUtilityOskShutdownStart, "sceUtilityOskShutdownStart", 'i', "" },
	{ 0xF6269B82, &Wrap_sceUtilityOskInitStart, "sceUtilityOskInitStart", 'i', "x" },
	{ 0x4B85C861, &Wrap_sceUtilityOskUpdate, "sceUtilityOskUpdate", 'i', "i" },
	{ 0xF3F76017, &Wrap_sceUtilityOskGetStatus, "sceUtilityOskGetStatus", 'i', "" },

	{ 0x41E30674, &Wrap_sceUtilitySetSystemParamString, "sceUtilitySetSystemParamString", 'x', "xx" },
	{ 0x45C18506, &Wrap_sceUtilitySetSystemParamInt, "sceUtilitySetSystemParamInt", 'x', "xx" },
	{ 0x34B78343, &Wrap_sceUtilityGetSystemParamString, "sceUtilityGetSystemParamString", 'x', "xxi" },
	{ 0xA5DA2406, &Wrap_sceUtilityGetSystemParamInt, "sceUtilityGetSystemParamInt", 'x', "xx" },

	{ 0xC492F751, &Wrap_sceUtilityGameSharingInitStart, "sceUtilityGameSharingInitStart", 'i', "x" },
	{ 0xEFC6F80F, &Wrap_sceUtilityGameSharingShutdownStart, "sceUtilityGameSharingShutdownStart", 'i', "" },
	{ 0x7853182D, &Wrap_sceUtilityGameSharingUpdate, "sceUtilityGameSharingUpdate", 'i', "i" },
	{ 0x946963F3, &Wrap_sceUtilityGameSharingGetStatus, "sceUtilityGameSharingGetStatus", 'i', "" },

	{ 0x2995D020, NULL, "sceUtilitySavedataErrInitStart", '?', "" },
	{ 0xB62A4061, NULL, "sceUtilitySavedataErrShutdownStart", '?', "" },
	{ 0xED0FAD38, NULL, "sceUtilitySavedataErrUpdate", '?', "" },
	{ 0x88BC7406, NULL, "sceUtilitySavedataErrGetStatus", '?', "" },

	{ 0xBDA7D894, &Wrap_sceUtilityHtmlViewerGetStatus, "sceUtilityHtmlViewerGetStatus", 'i', "" },
	{ 0xCDC3AA41, &Wrap_sceUtilityHtmlViewerInitStart, "sceUtilityHtmlViewerInitStart", 'i', "x" },
	{ 0xF5CE1134, &Wrap_sceUtilityHtmlViewerShutdownStart, "sceUtilityHtmlViewerShutdownStart", 'i', "" },
	{ 0x05AFB9E4, &Wrap_sceUtilityHtmlViewerUpdate, "sceUtilityHtmlViewerUpdate", 'i', "i" },

	{ 0x16A1A8D8, NULL, "sceUtilityAuthDialogGetStatus", '?', "" },
	{ 0x943CBA46, NULL, "sceUtilityAuthDialogInitStart", '?', "" },
	{ 0x0F3EEAAC, NULL, "sceUtilityAuthDialogShutdownStart", '?', "" },
	{ 0x147F7C85, NULL, "sceUtilityAuthDialogUpdate", '?', "" },

	{ 0xC629AF26, &Wrap_sceUtilityLoadAvModule, "sceUtilityLoadAvModule", 'x', "x" },
	{ 0xF7D8D092, &Wrap_sceUtilityUnloadAvModule, "sceUtilityUnloadAvModule", 'x', "x" },

	{ 0x2A2B3DE0, &Wrap_sceUtilityLoadModule, "sceUtilityLoadModule", 'x', "x" },
	{ 0xE49BFE92, &Wrap_sceUtilityUnloadModule, "sceUtilityUnloadModule", 'x', "x" },

	{ 0x0251B134, &Wrap_sceUtilityScreenshotInitStart, "sceUtilityScreenshotInitStart", 'i', "x" },
	{ 0xF9E0008C, &Wrap_sceUtilityScreenshotShutdownStart, "sceUtilityScreenshotShutdownStart", 'i', "" },
	{ 0xAB083EA9, &Wrap_sceUtilityScreenshotUpdate, "sceUtilityScreenshotUpdate", 'i', "i" },
	{ 0xD81957B7, &Wrap_sceUtilityScreenshotGetStatus, "sceUtilityScreenshotGetStatus", 'i', "" },
	{ 0x86A03A27, &Wrap_sceUtilityScreenshotContStart, "sceUtilityScreenshotContStart", 'i', "x" },

	{ 0x0D5BC6D2, &Wrap_sceUtilityLoadUsbModule, "sceUtilityLoadUsbModule", 'x', "x" },
	{ 0xF64910F0, &Wrap_sceUtilityUnloadUsbModule, "sceUtilityUnloadUsbModule", 'x', "x" },

	{ 0x24AC31EB, &Wrap_sceUtilityGamedataInstallInitStart, "sceUtilityGamedataInstallInitStart", 'i', "x" },
	{ 0x32E32DCB, &Wrap_sceUtilityGamedataInstallShutdownStart, "sceUtilityGamedataInstallShutdownStart", 'i', "" },
	{ 0x4AECD179, &Wrap_sceUtilityGamedataInstallUpdate, "sceUtilityGamedataInstallUpdate", 'i', "i" },
	{ 0xB57E95D9, &Wrap_sceUtilityGamedataInstallGetStatus, "sceUtilityGamedataInstallGetStatus", 'i', "" },
	{ 0x180F7B62, &Wrap_sceUtilityGamedataInstallAbort, "sceUtilityGamedataInstallAbort", 'i', "" },

	{ 0x16D02AF0, &Wrap_sceUtilityNpSigninInitStart, "sceUtilityNpSigninInitStart", 'i', "x" },
	{ 0xE19C97D6, &Wrap_sceUtilityNpSigninShutdownStart, "sceUtilityNpSigninShutdownStart", 'i', "" },
	{ 0xF3FBC572, &Wrap_sceUtilityNpSigninUpdate, "sceUtilityNpSigninUpdate", 'i', "i" },
	{ 0x86ABDB1B, &Wrap_sceUtilityNpSigninGetStatus, "sceUtilityNpSigninGetStatus", 'i', "" },

	{ 0x1281DA8E, &Wrap_sceUtilityInstallInitStart, "sceUtilityInstallInitStart", 'v', "x" },
	{ 0x5EF1C24A, NULL, "sceUtilityInstallShutdownStart", '?', "" },
	{ 0xA03D29BA, NULL, "sceUtilityInstallUpdate", '?', "" },
	{ 0xC4700FA3, NULL, "sceUtilityInstallGetStatus", '?', "" },

	{ 0x54A5C62F, &Wrap_sceUtilityStoreCheckoutShutdownStart, "sceUtilityStoreCheckoutShutdownStart", 'i', "" },
	{ 0xDA97F1AA, &Wrap_sceUtilityStoreCheckoutInitStart, "sceUtilityStoreCheckoutInitStart", 'i', "x" },
	{ 0xB8592D5F, &Wrap_sceUtilityStoreCheckoutUpdate, "sceUtilityStoreCheckoutUpdate", 'i', "i" },
	{ 0x3AAD51DC, &Wrap_sceUtilityStoreCheckoutGetStatus, "sceUtilityStoreCheckoutGetStatus", 'i', "" },

	{ 0xD17A0573, NULL, "sceUtilityPS3ScanShutdownStart", '?', "" },
	{ 0x42071A83, NULL, "sceUtilityPS3ScanInitStart", '?', "" },
	{ 0xD852CDCE, NULL, "sceUtilityPS3ScanUpdate", '?', "" },
	{ 0x89317C8F, NULL, "sceUtilityPS3ScanGetStatus", '?', "" },

	{ 0xE1BC175E, NULL, "sceUtility_E1BC175E", '?', "" },
	{ 0x43E521B7, NULL, "sceUtility_43E521B7", '?', "" },
	{ 0xDB4149EE, NULL, "sceUtility_DB4149EE", '?', "" },
	{ 0xCFE7C460, NULL, "sceUtility_CFE7C460", '?', "" },

	{ 0xC130D441, NULL, "sceUtilityPsnShutdownStart", '?', "" },
	{ 0xA7BB7C67, NULL, "sceUtilityPsnInitStart", '?', "" },
	{ 0x0940A1B9, NULL, "sceUtilityPsnUpdate", '?', "" },
	{ 0x094198B8, NULL, "sceUtilityPsnGetStatus", '?', "" },

	{ 0x9F313D14, NULL, "sceUtilityAutoConnectShutdownStart", '?', "" },
	{ 0x3A15CD0A, NULL, "sceUtilityAutoConnectInitStart", '?', "" },
	{ 0xD23665F4, NULL, "sceUtilityAutoConnectUpdate", '?', "" },
	{ 0xD4C2BD73, NULL, "sceUtilityAutoConnectGetStatus", '?', "" },
	{ 0x0E0C27AF, NULL, "sceUtilityAutoConnectAbort", '?', "" },

	{ 0x06A48659, NULL, "sceUtilityRssSubscriberShutdownStart", '?', "" },
	{ 0x4B0A8FE5, NULL, "sceUtilityRssSubscriberInitStart", '?', "" },
	{ 0xA084E056, NULL, "sceUtilityRssSubscriberUpdate", '?', "" },
	{ 0x2B96173B, NULL, "sceUtilityRssSubscriberGetStatus", '?', "" },

	{ 0x149A7895, NULL, "sceUtilityDNASShutdownStart", '?', "" },
	{ 0xDDE5389D, NULL, "sceUtilityDNASInitStart", '?', "" },
	{ 0x4A833BA4, NULL, "sceUtilityDNASUpdate", '?', "" },
	{ 0xA50E5B30, NULL, "sceUtilityDNASGetStatus", '?', "" },

	{ 0xE7B778D8, NULL, "sceUtilityRssReaderShutdownStart", '?', "" },
	{ 0x81C44706, NULL, "sceUtilityRssReaderInitStart", '?', "" },
	{ 0x6F56F9CF, NULL, "sceUtilityRssReaderUpdate", '?', "" },
	{ 0x8326AB05, NULL, "sceUtilityRssReaderGetStatus", '?', "" },
	{ 0xB0FB7FF5, NULL, "sceUtilityRssReaderContStart", '?', "" },

	{ 0xBC6B6296, NULL, "sceNetplayDialogShutdownStart", '?', "" },
	{ 0x3AD50AE7, NULL, "sceNetplayDialogInitStart", '?', "" },
	{ 0x417BED54, NULL, "sceNetplayDialogUpdate", '?', "" },
	{ 0xB6CEE597, NULL, "sceNetplayDialogGetStatus", '?', "" },

	{ 0x28D35634, NULL, "sceUtility_28D35634", '?', "" }, /* jpcsp: getAuthName(char *authNameOut64) */
	{ 0x70267ADF, NULL, "sceUtility_70267ADF", '?', "" }, /* jpcsp: setAuthKey(const char *authKey64) */
	{ 0xECE1D3E5, NULL, "sceUtility_ECE1D3E5", '?', "" }, /* jpcsp: setAuthName(const char *authName64) */
	{ 0xEF3582B2, NULL, "sceUtility_EF3582B2", '?', "" }, /* jpcsp: getAuthKey(char *authKeyOut64) */

	{ 0x05E242A1, NULL, "sceUtility_05e242a1", '?', "" },
	{ 0x644B513B, NULL, "sceUtility_644b513b", '?', "" },
	{ 0x043EBE3E, NULL, "sceUtility_043ebe3e", '?', "" },

	/* Fake functions for PPSSPP's use. */
	{ 0xC0DE0001, &Wrap_UtilityFinishDialog, "__UtilityFinishDialog", 'i', "i" },
	{ 0xC0DE0002, &Wrap_UtilityWorkUs, "__UtilityWorkUs", 'i', "i" },
	{ 0xC0DE0003, &Wrap_UtilityInitDialog, "__UtilityInitDialog", 'i', "i" }
};

void Register_sceUtility(void)
{
	RegisterHLEModule("sceUtility", ARRAY_SIZE(sceUtility), sceUtility);
}
