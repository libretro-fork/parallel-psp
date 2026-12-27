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
#include <math.h>

#include <compat/posix_string.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>

#include "Common/File/VFS/AssetC.h"
#include "Core/CoreC.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/FileSystems/FileSystem.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/Font/PGF.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/UidList.h"
#include "Core/HLE/sceFont.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemMapC.h"
#include "Core/PSPLoaders.h"
#include "Core/Util/UpdaterC.h"

#define MAX_FONT_REFS     4
/* That a font library can have open. */
#define MAX_LIBRARY_FONTS 9
#define POINT_DPI         72.f

/* In the native library, each font takes this much of its one allocation, and a cache. */
#define NATIVE_FONT_SIZE  0x4C
#define NATIVE_CACHE_SIZE 0x230

typedef struct
{
	int size; /* 26.6 fixed point, both ways */
	u16 family;
	u16 style;
	u16 language;
	u16 country;
	const char *file;
	const char *name;
	u32 file_size;
	u32 stingy_size; /* for the FONT_OPEN_INTERNAL_STINGY mode, from pspautotests. */
	bool optional;
	/* The earliest firmware known to ship this font, as major * 100 + minor, or 0 if every
	 * firmware has it. A game can't want a font that didn't exist when it was made, so this is
	 * what keeps us from forever chasing a file its own disc could never provide. */
	int min_firmware;
} registry_entry_t;

/* The min_firmware values come from unpacking flash0:/font out of the updater on every disc in a
 * large library, covering firmware 1.50 through 6.60. jpn0 and ltn0..ltn15 are in all of them;
 * kr0.pgf is the only one that ever appeared later, absent in 1.50 and present from 1.52 on.
 * (The updaters carry more than we register: shadow.pgf in 2.00-2.60, gb3s1518.bwfon from 2.60,
 * arib.pgf and imagefont.bin from 3.71.)
 * The first was added for Chinese translations and is not normally loaded on a PSP. */
static const registry_entry_t registry[] = {
	{ 0x288, FONT_FAMILY_SANS_SERIF, FONT_STYLE_DB, FONT_LANGUAGE_CHINESE, 1, "zh_gb.pgf", "FTT-NewRodin Pro DB", 1581700, 145844, true, 0 },
	{ 0x288, FONT_FAMILY_SANS_SERIF, FONT_STYLE_DB, FONT_LANGUAGE_JAPANESE, 1, "jpn0.pgf", "FTT-NewRodin Pro DB", 1581700, 145844, false, 0 },
	{ 0x288, FONT_FAMILY_SANS_SERIF, FONT_STYLE_REGULAR, FONT_LANGUAGE_LATIN, 1, "ltn0.pgf", "FTT-NewRodin Pro Latin", 69108, 16680, false, 0 },
	{ 0x288, FONT_FAMILY_SERIF, FONT_STYLE_REGULAR, FONT_LANGUAGE_LATIN, 1, "ltn1.pgf", "FTT-Matisse Pro Latin", 65124, 16920, false, 0 },
	{ 0x288, FONT_FAMILY_SANS_SERIF, FONT_STYLE_ITALIC, FONT_LANGUAGE_LATIN, 1, "ltn2.pgf", "FTT-NewRodin Pro Latin", 72948, 16872, false, 0 },
	{ 0x288, FONT_FAMILY_SERIF, FONT_STYLE_ITALIC, FONT_LANGUAGE_LATIN, 1, "ltn3.pgf", "FTT-Matisse Pro Latin", 67700, 17112, false, 0 },
	{ 0x288, FONT_FAMILY_SANS_SERIF, FONT_STYLE_BOLD, FONT_LANGUAGE_LATIN, 1, "ltn4.pgf", "FTT-NewRodin Pro Latin", 72828, 16648, false, 0 },
	{ 0x288, FONT_FAMILY_SERIF, FONT_STYLE_BOLD, FONT_LANGUAGE_LATIN, 1, "ltn5.pgf", "FTT-Matisse Pro Latin", 68220, 16928, false, 0 },
	{ 0x288, FONT_FAMILY_SANS_SERIF, FONT_STYLE_BOLD_ITALIC, FONT_LANGUAGE_LATIN, 1, "ltn6.pgf", "FTT-NewRodin Pro Latin", 77032, 16792, false, 0 },
	{ 0x288, FONT_FAMILY_SERIF, FONT_STYLE_BOLD_ITALIC, FONT_LANGUAGE_LATIN, 1, "ltn7.pgf", "FTT-Matisse Pro Latin", 71144, 17160, false, 0 },
	{ 0x1c0, FONT_FAMILY_SANS_SERIF, FONT_STYLE_REGULAR, FONT_LANGUAGE_LATIN, 1, "ltn8.pgf", "FTT-NewRodin Pro Latin", 41000, 16192, false, 0 },
	{ 0x1c0, FONT_FAMILY_SERIF, FONT_STYLE_REGULAR, FONT_LANGUAGE_LATIN, 1, "ltn9.pgf", "FTT-Matisse Pro Latin", 40164, 16476, false, 0 },
	{ 0x1c0, FONT_FAMILY_SANS_SERIF, FONT_STYLE_ITALIC, FONT_LANGUAGE_LATIN, 1, "ltn10.pgf", "FTT-NewRodin Pro Latin", 42692, 16300, false, 0 },
	{ 0x1c0, FONT_FAMILY_SERIF, FONT_STYLE_ITALIC, FONT_LANGUAGE_LATIN, 1, "ltn11.pgf", "FTT-Matisse Pro Latin", 41488, 16656, false, 0 },
	{ 0x1c0, FONT_FAMILY_SANS_SERIF, FONT_STYLE_BOLD, FONT_LANGUAGE_LATIN, 1, "ltn12.pgf", "FTT-NewRodin Pro Latin", 43136, 16176, false, 0 },
	{ 0x1c0, FONT_FAMILY_SERIF, FONT_STYLE_BOLD, FONT_LANGUAGE_LATIN, 1, "ltn13.pgf", "FTT-Matisse Pro Latin", 41772, 16436, false, 0 },
	{ 0x1c0, FONT_FAMILY_SANS_SERIF, FONT_STYLE_BOLD_ITALIC, FONT_LANGUAGE_LATIN, 1, "ltn14.pgf", "FTT-NewRodin Pro Latin", 45184, 16272, false, 0 },
	{ 0x1c0, FONT_FAMILY_SERIF, FONT_STYLE_BOLD_ITALIC, FONT_LANGUAGE_LATIN, 1, "ltn15.pgf", "FTT-Matisse Pro Latin", 43044, 16704, false, 0 },
	{ 0x288, FONT_FAMILY_SANS_SERIF, FONT_STYLE_REGULAR, FONT_LANGUAGE_KOREAN, 3, "kr0.pgf", "AsiaNHH(512Johab)", 394192, 51856, false, 152 }
};

/* No firmware ships it: a translation puts it on the disc, with this. */
#define CHINESE_FONT   "disc0:/PSP_GAME/USRDIR/zh_gb.pgf"
#define CHINESE_LOADER "disc0:/PSP_GAME/USRDIR/oldfont.prx"

/* The real PSP fonts live in flash0, which we only have if the user installed a firmware. */
#define NAND_FONT_PATH     "flash0:/font/"
#define GAME_FONT_PATH     "disc0:/PSP_GAME/USRDIR/"
#define OVERRIDE_FONT_PATH "ms0:/PSP/flash0/font/"

enum
{
	MATCH_UNKNOWN,
	MATCH_NONE,
	MATCH_GOOD
};

enum
{
	FONT_OPEN_INTERNAL_STINGY   = 0,
	FONT_OPEN_INTERNAL_FULL     = 1,
	/* Calls open/seek/read/close handlers to read the file partially. */
	FONT_OPEN_USERFILE_HANDLERS = 2,
	/* Reads directly from filesystem. */
	FONT_OPEN_USERFILE_FULL     = 3,
	FONT_OPEN_USERBUFFER        = 4
};

typedef struct
{
	pgf_t pgf;
	PGFFontStyle style;
	bool valid;
	u32 size;
	u32 stingy_size;
} font_t;

/* A font that was opened in a library. */
typedef struct
{
	int library;
	font_t *font;
	u32 handle;
	int mode;
	/* We keep the rest around after that, as some queries are allowed
	 * on closed fonts (which is rather strange). */
	bool open;
} loaded_font_t;

typedef struct
{
	u32 user_data;
	u32 font_count;
	u32 cache_data;

	/* Driver callbacks. */
	u32 alloc_func;
	u32 free_func;
	u32 open_func;
	u32 close_func;
	u32 read_func;
	u32 seek_func;
	u32 error_func;
	u32 io_finish_func;
} library_params_t;

/* The game's. */
typedef struct
{
	library_params_t params;
	/* TODO (what?) */
	u32 fontInfo1;
	u32 fontInfo2;
	u16 unk1;
	u16 unk2;
	float hRes;
	float vRes;
	u32 internalFontCount;
	u32 internalFontInfo;
	u16 altCharCode;
	u16 unk5;
} native_library_t;

/* A container of loaded fonts, "internal" ones or custom ones. */
typedef struct
{
	/* 0 until the game's memory for it is there. */
	int count;
	u32 fonts[MAX_LIBRARY_FONTS];
	u32 refs[MAX_LIBRARY_FONTS];
	u32 addresses[MAX_LIBRARY_FONTS];

	library_params_t params;
	float h_res;
	float v_res;
	int file_handle;
	int handle;
	int alt_char;
	u32 char_info_address;
	u32 native;
} library_t;

typedef struct
{
	s16 width;
	s16 height;
} image_rect_t;

/* These should not need to be state saved. */
static font_t internal_fonts[ARRAY_SIZE(registry)];
static int internal_count;

/* By handle. */
static loaded_font_t *loaded;
static int loaded_count;
static int loaded_capacity;

/* Libraries are known by where they are in this one, also before the game's memory for them is there. */
static library_t *libraries;
static int library_count;
static int library_capacity;
/* Pairs. Key is a handle, value where the library is. */
static uid_list_t library_handles;

/* Not after loading an old save state. */
static bool use_alloc_callbacks = true;

static int postAllocAction;
static int postOpenAction;
static int postOpenAllocAction;
static int postCharInfoAllocAction;
static int postCharInfoFreeAction;

static void write_error(u32 address, int error)
{
	WriteUnchecked_U32(error, address);
}

static bool good_pointer(u32 address, u32 size)
{
	return IsValidRange(address, size);
}

/* Calls one of the game's memory functions, with what the action needs after the library's number. */
static void call_game(const library_t *library, u32 func, u32 arg, int action, u32 data1, u32 data2)
{
	u32 args[2];
	u32 data[MIPS_ACTION_DATA] = { 0 };

	args[0] = library->params.user_data;
	args[1] = arg;
	data[0] = (u32)(library - libraries);
	data[1] = data1;
	data[2] = data2;
	hleEnqueueCall(func, 2, args, action, data);
}

/* TODO: The return value of this is leaking. */
static void free_in_game(const library_t *library, u32 address)
{
	if (CORE_STATE() != CORE_POWERDOWN)
		call_game(library, library->params.free_func, address, MIPS_ACTION_NONE, 0, 0);
}

static library_t *find_library(u32 handle)
{
	const int i = uid_pairs_find(&library_handles, handle);

	return uid_pairs_is(&library_handles, i, handle) ? &libraries[library_handles.ids[i + 1]] : NULL;
}

/* Where the font with that handle is, or would go. */
static int loaded_position(u32 handle)
{
	int i;

	for (i = 0; i < loaded_count && loaded[i].handle < handle; i++) {}
	return i;
}

static loaded_font_t *find_loaded(u32 handle)
{
	const int i = loaded_position(handle);

	return i < loaded_count && loaded[i].handle == handle ? &loaded[i] : NULL;
}

/* The game's font: NULL, and an error is logged, if there is none. */
static loaded_font_t *open_font(u32 handle)
{
	loaded_font_t *font = find_loaded(handle);

	if (!font)
		ERROR_LOG(LOG_sceFont, "No font with handle %08x", handle);
	return font;
}

static int internal_index(const font_t *font)
{
	const int count = (int)ARRAY_SIZE(internal_fonts);

	return font >= internal_fonts && font < internal_fonts + count ? (int)(font - internal_fonts) : -1;
}

static void free_font(font_t *font)
{
	/* We keep the internal ones. */
	if (!font || internal_index(font) >= 0)
		return;
	pgf_close(&font->pgf);
	free(font);
}

static void unload(int i)
{
	free_font(loaded[i].font);
	loaded_count--;
	memmove(&loaded[i], &loaded[i + 1], (loaded_count - i) * sizeof(*loaded));
}

static void unload_all(void)
{
	while (loaded_count)
		unload(loaded_count - 1);
}

/* Room for one more. */
static bool more_loaded(void)
{
	if (loaded_count == loaded_capacity)
	{
		const int capacity  = loaded_capacity ? loaded_capacity * 2 : 16;
		loaded_font_t *more = (loaded_font_t *)realloc(loaded, capacity * sizeof(*loaded));

		if (!more)
			return false;
		loaded          = more;
		loaded_capacity = capacity;
	}
	return true;
}

static library_t *add_library(void)
{
	library_t *library;

	if (library_count == library_capacity)
	{
		const int capacity = library_capacity ? library_capacity * 2 : 4;
		library_t *more    = (library_t *)realloc(libraries, capacity * sizeof(*libraries));

		if (!more)
			return NULL;
		libraries        = more;
		library_capacity = capacity;
	}
	library = &libraries[library_count++];
	memset(library, 0, sizeof(*library));
	library->h_res       = 128.0f;
	library->v_res       = 128.0f;
	library->file_handle = -1;
	library->handle      = -1;
	library->alt_char    = 0x5F;
	return library;
}

/* If a field is given and is another one, the style doesn't match. If none is given, it isn't known. */
static bool match_number(u16 wanted, u16 has, int *match)
{
	if (wanted)
		*match = wanted == has ? MATCH_GOOD : MATCH_NONE;
	return *match != MATCH_NONE;
}

static bool match_text(const char *wanted, const char *has, int *match)
{
	if (wanted[0])
		*match = !strncmp(wanted, has, 64) ? MATCH_GOOD : MATCH_NONE;
	return *match != MATCH_NONE;
}

static int match_style(const PGFFontStyle *wanted, const PGFFontStyle *style)
{
	int match = MATCH_UNKNOWN;

	if (match_number(wanted->fontFamily, style->fontFamily, &match) &&
			match_number(wanted->fontStyle, style->fontStyle, &match) &&
			match_number(wanted->fontLanguage, style->fontLanguage, &match) &&
			match_number(wanted->fontCountry, style->fontCountry, &match) &&
			match_text(wanted->fontName, style->fontName, &match))
		match_text(wanted->fontFileName, style->fontFileName, &match);
	return match;
}

/* The file goes with the font, whether it can be used or not. NULL if there is no memory. */
static font_t *user_font(u8 *file, size_t size, void (*release)(u8 *file))
{
	font_t *font = (font_t *)calloc(1, sizeof(*font));

	if (!font)
	{
		release(file);
		return NULL;
	}
	font->valid          = pgf_open(&font->pgf, file, size, release);
	font->style.fontH    = (float)font->pgf.header.hSize / 64.0f;
	font->style.fontV    = (float)font->pgf.header.vSize / 64.0f;
	font->style.fontHRes = (float)font->pgf.header.hResolution / 64.0f;
	font->style.fontVRes = (float)font->pgf.header.vResolution / 64.0f;
	font->size           = (u32)size;
	return font;
}

static void add_internal_font(const registry_entry_t *entry, u8 *file, size_t size, void (*release)(u8 *file))
{
	font_t *font        = &internal_fonts[internal_count++];
	PGFFontStyle *style = &font->style;

	memset(font, 0, sizeof(*font));
	font->valid         = pgf_open(&font->pgf, file, size, release);
	style->fontH        = entry->size / 64.f;
	style->fontV        = entry->size / 64.f;
	style->fontHRes     = 0x2000 / 64.f;
	style->fontVRes     = 0x2000 / 64.f;
	style->fontFamily   = entry->family;
	style->fontStyle    = entry->style;
	style->fontLanguage = entry->language;
	style->fontCountry  = entry->country;
	strlcpy(style->fontName, entry->name, sizeof(style->fontName));
	strlcpy(style->fontFileName, entry->file, sizeof(style->fontFileName));
	font->size          = entry->file_size;
	font->stingy_size   = entry->stingy_size;
}

static void free_file(u8 *file)
{
	free(file);
}

static bool load_internal_font(const registry_entry_t *entry, const char *dir, bool quiet)
{
	char path[128];
	size_t size;
	u8 *file;

	snprintf(path, sizeof(path), "%s%s", dir, entry->file);
	file = pspfs_read_file(path, &size, quiet);
	if (!file)
		return false;
	DEBUG_LOG(LOG_sceFont, "Loading internal font %s (%i bytes)", path, (int)size);
	add_internal_font(entry, file, size, free_file);
	return true;
}

/* The firmware this game was built against, which bounds the fonts it can ask for. Practically
 * all discs declare it in PARAM.SFO, and the version of the updater they carry stands in for the
 * rest. Zero when we can't tell, which asks for nothing beyond the fonts every firmware has. */
static int game_firmware(void)
{
	const int version = sfo_version_number(sfo_text(&game_sfo, "PSP_SYSTEM_VER"));

	return version ? version : disc_updater_version();
}

/* Not every font we know of - an older game's firmware never had the later ones, so requiring
 * those could never be satisfied and we'd unpack the same updater on every launch.
 *
 * One directory listing rather than a stat per font, since on Android's scoped storage the
 * individual checks are slow. */
bool NandFontsComplete(void)
{
	const int firmware = game_firmware();
	psp_dir_list_t listing;
	bool complete      = pspfs_list(NAND_FONT_PATH, &listing);
	size_t i;

	for (i = 0; complete && i < ARRAY_SIZE(registry); i++)
	{
		const registry_entry_t *entry = &registry[i];
		int k;

		/* No firmware has it, or none did yet when this game was made. */
		if (entry->optional || entry->min_firmware > firmware)
			continue;
		for (k = 0; k < listing.count && strcasecmp(listing.entries[k].name, entry->file); k++) {}
		if (k == listing.count)
		{
			DEBUG_LOG(LOG_sceFont, "%s missing from NAND (game wants firmware %d)", entry->file, firmware);
			complete = false;
		}
	}
	psp_dir_list_free(&listing);
	return complete;
}

static void load_internal_fonts(void)
{
	bool overrides;
	size_t i;

	if (internal_count)
		return;

	overrides = pspfs_exists(OVERRIDE_FONT_PATH);
	if (overrides)
		WARN_LOG(LOG_sceFont, "Classic font overrides active, ignoring NAND: %s", OVERRIDE_FONT_PATH);
	/* Most UMDs carry a firmware updater, so if we're missing real fonts we can pull them out of
	 * whatever game is running rather than making the user find an updater themselves. Our bundled
	 * substitutes are a good deal worse - some homebrew even trips over them. */
	else if (!NandFontsComplete())
		disc_updater_install(NAND_FONT_PATH);

	if (pspfs_exists(CHINESE_FONT) && pspfs_exists(CHINESE_LOADER))
		for (i = 0; i < ARRAY_SIZE(registry); i++)
			if (load_internal_font(&registry[i], GAME_FONT_PATH, false))
				return;

	for (i = 0; i < ARRAY_SIZE(registry); i++)
	{
		const registry_entry_t *entry = &registry[i];
		char path[128];
		size_t size;
		u8 *file;

		/* The game's, then the classic override path (NOTE: This is not recommended - use flash0.) or
		 * the real ones, from a firmware the user installed or that we took off a disc. */
		if (load_internal_font(entry, GAME_FONT_PATH, true) ||
				load_internal_font(entry, overrides ? OVERRIDE_FONT_PATH : NAND_FONT_PATH, true))
			continue;

		/* Ours. */
		snprintf(path, sizeof(path), "flash0/font/%s", entry->file);
		file = asset_read(path, &size);
		if (file)
		{
			DEBUG_LOG(LOG_sceFont, "Loading internal font %s (%i bytes)", path, (int)size);
			add_internal_font(entry, file, size, asset_free);
		}
		else if (!entry->optional)
			WARN_LOG(LOG_sceFont, "Font file not found: %s", path);
	}
}

/* What the calls to the game's memory functions are followed by. The first of the data is always
 * the index of the font library: NULL, having said so, if a savestate or the game got rid of it. */
static library_t *library_of(const u32 *data)
{
	if (data[0] < (u32)library_count)
		return &libraries[data[0]];
	ERROR_LOG(LOG_sceFont, "No font library %d for a call that returned", (int)data[0]);
	return NULL;
}

static void alloc_done(library_t *library, u32 address)
{
	const u32 fonts = library->params.font_count;
	const int at    = uid_pairs_find(&library_handles, address);
	native_library_t native;
	u32 i;

	library->handle = address;
	library->count  = fonts;
	for (i = 0; i < fonts; i++)
	{
		library->fonts[i]     = address + NATIVE_FONT_SIZE + i * NATIVE_FONT_SIZE;
		library->refs[i]      = 0;
		library->addresses[i] = 0;
	}
	if (uid_pairs_is(&library_handles, at, address))
		uid_pairs_remove_at(&library_handles, at);
	uid_pairs_add(&library_handles, address, (SceUID)(library - libraries));

	/* Let's write out the native struct to make tests easier.
	 * It's possible games may depend on this staying in ram, e.g. copying it, we may move to that. */
	library->native          = address;
	native.params            = library->params;
	native.fontInfo1         = address + NATIVE_FONT_SIZE;
	native.fontInfo2         = native.fontInfo1 + fonts * NATIVE_FONT_SIZE;
	native.unk1              = 0;
	native.unk2              = 0;
	native.hRes              = library->h_res;
	native.vRes              = library->v_res;
	native.internalFontCount = internal_count;
	native.internalFontInfo  = native.fontInfo2 + fonts * NATIVE_CACHE_SIZE;
	native.altCharCode       = (u16)library->alt_char;
	if (good_pointer(address, sizeof(native)))
		memcpy(GetPointerWriteUnchecked(address), &native, offsetof(native_library_t, unk5));
}

static void postAllocRun(const u32 *data, mips_result_t *result)
{
	const u32 address = currentMIPS->r[MIPS_REG_V0];
	library_t *library;

	if (!address)
	{
		/* TODO: Who deletes the library? */
		if (data[1])
			WriteOrException_U32(SCE_FONT_ERROR_OUT_OF_MEMORY, data[1]);
		result->v0 = 0;
	}
	else if ((library = library_of(data)))
	{
		alloc_done(library, address);
		result->v0 = address;
	}
}

static void postOpenRun(const u32 *data, mips_result_t *result)
{
	library_t *library = library_of(data);

	(void)result;
	if (library)
		library->file_handle = currentMIPS->r[MIPS_REG_V0];
}

static void postOpenAllocRun(const u32 *data, mips_result_t *result)
{
	library_t *library = library_of(data);

	(void)result;
	if (library && data[2] < (u32)library->count)
		library->addresses[data[2]] = currentMIPS->r[MIPS_REG_V0];
}

static void postCharInfoAllocRun(const u32 *data, mips_result_t *result)
{
	const u32 address = currentMIPS->r[MIPS_REG_V0];
	library_t *library;

	if (!address)
		result->v0 = SCE_FONT_ERROR_OUT_OF_MEMORY; /* From JPCSP, if alloc size is 0, still this error value? */
	else if ((library = library_of(data)))
		library->char_info_address = address;
}

static void postCharInfoFreeRun(const u32 *data, mips_result_t *result)
{
	library_t *library = library_of(data);

	(void)result;
	if (!library || !good_pointer(data[1], sizeof(PGFCharInfo)))
		return;
	library->char_info_address = 0;
	/* As large as the character: that is bitmapWidth and bitmapHeight. */
	call_game(library, library->params.alloc_func, ReadUnchecked_U32(data[1]) * ReadUnchecked_U32(data[1] + 4),
			postCharInfoAllocAction, data[1], 0);
}

static void postAllocState(PointerWrap *p, u32 *data)
{
	const int ver = state_section(p, "PostAllocCallback", 1, 2);

	if (!ver)
		return;
	STATE_DO(p, data[0]);
	if (ver >= 2)
		STATE_DO(p, data[1]);
	state_section_end(p, "PostAllocCallback");
}

/* The others have no versions. */
static void action_state(PointerWrap *p, const char *title, u32 *data, int count)
{
	if (!state_section(p, title, 1, 1))
		return;
	state_do(p, data, count * sizeof(*data));
	state_section_end(p, title);
}

static void postOpenState(PointerWrap *p, u32 *data)          { action_state(p, "PostOpenCallback", data, 1); }
static void postOpenAllocState(PointerWrap *p, u32 *data)     { action_state(p, "PostOpenAllocCallback", data, 3); }
static void postCharInfoAllocState(PointerWrap *p, u32 *data) { action_state(p, "PostCharInfoAllocCallback", data, 1); }
static void postCharInfoFreeState(PointerWrap *p, u32 *data)  { action_state(p, "PostCharInfoFreeCallback", data, 2); }

static const mips_action_type_t postAllocType         = { postAllocRun, postAllocState };
static const mips_action_type_t postOpenType          = { postOpenRun, postOpenState };
static const mips_action_type_t postOpenAllocType     = { postOpenAllocRun, postOpenAllocState };
static const mips_action_type_t postCharInfoAllocType = { postCharInfoAllocRun, postCharInfoAllocState };
static const mips_action_type_t postCharInfoFreeType  = { postCharInfoFreeRun, postCharInfoFreeState };

/* Where a font that is loaded in the library is among its fonts, or -1.
 * TODO: Should this also match for memory fonts, or only internal fonts? */
static int existing_index(const library_t *library, const font_t *font)
{
	int i, k;

	for (i = 0; i < loaded_count; i++)
		if (loaded[i].font == font && loaded[i].library == (int)(library - libraries))
			for (k = 0; k < library->count; k++)
				if (library->fonts[k] == loaded[i].handle)
					return k;
	return -1;
}

/* A handle, or 0 with the error at the address. Another font than an internal one is the library's then.
 * TODO: Do something with mode, possibly save it where the PSP does in the struct.
 * Maybe needed in the font, though?  Handlers seem... difficult to emulate. */
static u32 library_open(library_t *library, font_t *font, int mode, u32 error)
{
	/* First, check if the font is already open.  We need to refcount, see font/open test. */
	int index      = existing_index(library, font);
	u32 alloc_size = 12;
	u32 handle;

	if (index < 0)
		for (index = 0; index < library->count && library->refs[index]; index++) {}
	if (index >= library->count || library->refs[index] >= MAX_FONT_REFS)
	{
		write_error(error, SCE_FONT_ERROR_TOO_MANY_OPEN_FONTS);
		ERROR_LOG(LOG_sceFont, "OpenFont: Too many fonts opened in FontLib");
		return 0;
	}
	if (!font->valid)
	{
		write_error(error, SCE_FONT_ERROR_INVALID_FONT_DATA);
		ERROR_LOG(LOG_sceFont, "OpenFont: Invalid font data");
		return 0;
	}

	handle = library->fonts[index];
	if (!library->refs[index])
	{
		loaded_font_t *entry = find_loaded(handle);

		/* What was closed there is forgotten now. */
		if (entry)
		{
			if (entry->font != font)
				free_font(entry->font);
		}
		else
		{
			const int at = loaded_position(handle);

			if (!more_loaded())
			{
				write_error(error, SCE_FONT_ERROR_OUT_OF_MEMORY);
				return 0;
			}
			entry = &loaded[at];
			memmove(entry + 1, entry, (loaded_count - at) * sizeof(*entry));
			loaded_count++;
		}
		entry->library = (int)(library - libraries);
		entry->font    = font;
		entry->handle  = handle;
		entry->mode    = mode;
		entry->open    = true;
	}
	library->refs[index]++;
	write_error(error, 0);

	/* Only need to allocate the first time. */
	if (use_alloc_callbacks && library->refs[index] == 1)
	{
		if (mode == FONT_OPEN_INTERNAL_STINGY)
			alloc_size = font->stingy_size;
		else if (mode == FONT_OPEN_INTERNAL_FULL)
			alloc_size += font->size;
		call_game(library, library->params.alloc_func, alloc_size, postOpenAllocAction, handle, index);
	}
	return handle;
}

static void library_flush(library_t *library)
{
	if (library->char_info_address && CORE_STATE() != CORE_POWERDOWN)
	{
		free_in_game(library, library->char_info_address);
		library->char_info_address = 0;
	}
}

static void library_close(library_t *library, loaded_font_t *font, bool all)
{
	bool closes = true;
	int i;

	for (i = 0; i < library->count; i++)
		if (library->fonts[i] == font->handle && library->refs[i] > 0)
		{
			library->refs[i] = all ? 0 : library->refs[i] - 1;
			closes           = library->refs[i] == 0;
			if (closes && library->addresses[i] && CORE_STATE() != CORE_POWERDOWN)
			{
				free_in_game(library, library->addresses[i]);
				library->addresses[i] = 0;
			}
			break;
		}
	library_flush(library);
	if (closes)
		font->open = false;
}

static void library_done(library_t *library)
{
	int i;

	for (i = 0; i < library->count; i++)
		if (library->refs[i] > 0)
		{
			loaded_font_t *font = find_loaded(library->fonts[i]);

			if (font)
			{
				library_close(library, font, true);
				unload((int)(font - loaded));
			}
		}
	/* Avoid calling free-callback on double-free */
	if (library->handle)
		free_in_game(library, library->handle);
	library->handle = 0;
	library->count  = 0;
}

void __FontInit(void)
{
	use_alloc_callbacks     = true;
	postAllocAction         = mips_action_register(&postAllocType);
	postOpenAction          = mips_action_register(&postOpenType);
	postOpenAllocAction     = mips_action_register(&postOpenAllocType);
	postCharInfoAllocAction = mips_action_register(&postCharInfoAllocType);
	postCharInfoFreeAction  = mips_action_register(&postCharInfoFreeType);
}

void __FontShutdown(void)
{
	unload_all();
	free(loaded);
	loaded          = NULL;
	loaded_capacity = 0;
	free(libraries);
	libraries        = NULL;
	library_count    = 0;
	library_capacity = 0;
	uid_list_free(&library_handles);
	while (internal_count)
		pgf_close(&internal_fonts[--internal_count].pgf);
}

/* An array of a library's, of which there are at most as many as it can have fonts. */
static int state_fonts(PointerWrap *p, u32 *values, int count)
{
	count = state_count(p, count, sizeof(*values));
	if (count > MAX_LIBRARY_FONTS)
	{
		state_fail(p);
		return 0;
	}
	state_do(p, values, count * sizeof(*values));
	return count;
}

static void library_do_state(PointerWrap *p, library_t *library)
{
	const int ver = state_section(p, "FontLib", 1, 3);

	if (!ver)
		return;

	library->count = state_fonts(p, library->fonts, library->count);
	if (state_fonts(p, library->refs, library->count) != library->count)
		state_fail(p);
	STATE_DO(p, library->params);
	if (library->params.font_count > MAX_LIBRARY_FONTS)
		state_fail(p);
	STATE_DO(p, library->h_res);
	STATE_DO(p, library->v_res);
	STATE_DO(p, library->file_handle);
	STATE_DO(p, library->handle);
	STATE_DO(p, library->alt_char);
	if (ver >= 2)
		STATE_DO(p, library->native);
	if (ver >= 3)
	{
		state_fonts(p, library->addresses, library->count);
		STATE_DO(p, library->char_info_address);
	}

	state_section_end(p, "FontLib");
}

static void font_do_state(PointerWrap *p, font_t *font)
{
	const int ver = state_section(p, "Font", 1, 2);

	if (!ver)
		return;

	pgf_do_state(p, &font->pgf);
	STATE_DO(p, font->style);
	if (ver >= 2)
		STATE_DO(p, font->valid);
	else
		font->valid = true;

	state_section_end(p, "Font");
}

static void loaded_do_state(PointerWrap *p, loaded_font_t *font)
{
	const int ver = state_section(p, "LoadedFont", 1, 3);
	int internals = internal_count;
	int internal  = internal_index(font->font);

	if (!ver)
		return;

	/* It's okay if it was zero and we've now loaded them. */
	STATE_DO(p, internals);
	if (internals != internal_count && internals != 0)
	{
		ERROR_LOG(LOG_sceFont, "Unable to load state: different internal font count (%d in save, %d in memory)", internals, internal_count);
		state_fail(p);
		return;
	}

	STATE_DO(p, font->library);
	STATE_DO(p, internal);
	if (state_loading(p) && (font->library < 0 || font->library >= library_count || internal < -1 || internal >= internal_count))
	{
		ERROR_LOG(LOG_sceFont, "Unable to load state: unexpected font index.");
		state_fail(p);
		return;
	}
	if (internal == -1)
	{
		if (state_loading(p))
			font->font = (font_t *)calloc(1, sizeof(*font->font));
		if (!font->font)
		{
			state_fail(p);
			return;
		}
		font_do_state(p, font->font);
	}
	else if (state_loading(p))
		font->font = &internal_fonts[internal];
	STATE_DO(p, font->handle);
	if (ver >= 2)
		STATE_DO(p, font->open);
	else
		font->open = true;
	if (ver >= 3)
		STATE_DO(p, font->mode);
	else
		font->mode = internal == -1 ? FONT_OPEN_USERBUFFER : FONT_OPEN_INTERNAL_FULL;

	state_section_end(p, "LoadedFont");
}

static void fonts_do_state(PointerWrap *p)
{
	const int count = state_count(p, loaded_count, sizeof(u32));
	int i;

	if (state_loading(p))
		unload_all();
	for (i = 0; i < count && !state_failed(p); i++)
	{
		loaded_font_t *font;
		u32 handle = 0;

		if (state_loading(p))
		{
			if (!more_loaded())
			{
				state_fail(p);
				return;
			}
			memset(&loaded[loaded_count++], 0, sizeof(*loaded));
		}
		font = &loaded[i];
		if (!state_loading(p))
			handle = font->handle;
		STATE_DO(p, handle);
		loaded_do_state(p, font);
		/* They are found by it. */
		if (font->handle != handle || (i && loaded[i - 1].handle >= handle))
			state_fail(p);
	}
	/* Nothing may find one that is only half there. */
	if (state_loading(p) && state_failed(p))
		unload_all();
}

static void libraries_do_state(PointerWrap *p)
{
	const int count = state_count(p, library_count, 1);
	int i;

	if (state_loading(p))
		library_count = 0;
	for (i = 0; i < count && !state_failed(p); i++)
	{
		if (state_loading(p) && !add_library())
		{
			state_fail(p);
			return;
		}
		library_do_state(p, &libraries[i]);
	}
}

static void handles_do_state(PointerWrap *p)
{
	const int count = state_count(p, library_handles.count / 2, 2 * sizeof(SceUID));
	int i;

	if (state_loading(p) && !uid_list_resize(&library_handles, count * 2))
	{
		state_fail(p);
		return;
	}
	state_do(p, library_handles.ids, count * 2 * sizeof(SceUID));
	if (!state_loading(p))
		return;
	for (i = 1; i < library_handles.count; i += 2)
		if (library_handles.ids[i] < 0 || library_handles.ids[i] >= library_count)
		{
			library_handles.count = 0;
			state_fail(p);
			return;
		}
}

void __FontDoState(PointerWrap *p)
{
	const int ver       = state_section(p, "sceFont", 1, 3);
	bool needs_internal = true;

	if (!ver)
		return;

	if (ver >= 3)
	{
		/* If we loaded internal fonts, we need to load them when loading the state. */
		needs_internal = internal_count > 0;
		STATE_DO(p, needs_internal);
	}
	if (needs_internal && state_loading(p))
		load_internal_fonts();

	libraries_do_state(p);
	handles_do_state(p);
	fonts_do_state(p);

	STATE_DO(p, postAllocAction);
	mips_action_restore(postAllocAction, &postAllocType);
	STATE_DO(p, postOpenAction);
	mips_action_restore(postOpenAction, &postOpenType);
	use_alloc_callbacks = ver >= 2;
	if (ver >= 2)
	{
		STATE_DO(p, postOpenAllocAction);
		mips_action_restore(postOpenAllocAction, &postOpenAllocType);
		STATE_DO(p, postCharInfoAllocAction);
		mips_action_restore(postCharInfoAllocAction, &postCharInfoAllocType);
		STATE_DO(p, postCharInfoFreeAction);
		mips_action_restore(postCharInfoFreeAction, &postCharInfoFreeType);
	}
	else
	{
		/* The state numbered the action types without these, so the slots they got at boot may now
		 * belong to other types. Give them new ones. */
		postOpenAllocAction     = mips_action_register(&postOpenAllocType);
		postCharInfoAllocAction = mips_action_register(&postCharInfoAllocType);
		postCharInfoFreeAction  = mips_action_register(&postCharInfoFreeType);
	}

	state_section_end(p, "sceFont");
}

static u32 sceFontNewLib(u32 paramPtr, u32 errorCodePtr)
{
	library_t *library;
	library_params_t params;

	/* Lazy load internal fonts, only when font library first inited. */
	load_internal_fonts();

	/* The PSP would crash in this situation, not a real error code. */
	if (!good_pointer(paramPtr, sizeof(params)) || !good_pointer(errorCodePtr, 4))
		return hleLogError(LOG_sceFont, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "invalid addresses");

	memcpy(&params, GetPointerUnchecked(paramPtr), sizeof(params));
	if (!IsValidAddress(params.alloc_func) || !IsValidAddress(params.free_func))
	{
		write_error(errorCodePtr, SCE_FONT_ERROR_INVALID_PARAMETER);
		return hleLogError(LOG_sceFont, 0, "missing alloc func");
	}
	library = add_library();
	if (!library)
	{
		write_error(errorCodePtr, SCE_FONT_ERROR_OUT_OF_MEMORY);
		return hleLogError(LOG_sceFont, 0, "out of memory");
	}

	write_error(errorCodePtr, 0);
	params.font_count = MIN(params.font_count, MAX_LIBRARY_FONTS);
	library->params   = params;
	/* Technically, this should be four separate allocations. */
	call_game(library, params.alloc_func,
			0x4C + params.font_count * (NATIVE_FONT_SIZE + NATIVE_CACHE_SIZE) + internal_count * sizeof(PGFFontStyle),
			postAllocAction, errorCodePtr, 0);

	/* The game should never see this value, the return value is replaced
	 * by the action. */
	return hleDelayResult(hleLogInfo(LOG_sceFont, library->handle), "new fontlib", 30000);
}

static int sceFontDoneLib(u32 fontLibHandle)
{
	library_t *library = find_library(fontLibHandle);

	if (!library)
		return hleLogWarning(LOG_sceFont, 0, "invalid font lib");
	library_done(library);
	return hleLogInfo(LOG_sceFont, 0);
}

/* Open internal font into a FontLib */
static u32 sceFontOpen(u32 libHandle, u32 index, u32 mode, u32 errorCodePtr)
{
	library_t *library;
	u32 handle;
	int at;

	/* Would crash on the PSP. */
	if (!good_pointer(errorCodePtr, 4))
		return hleLogError(LOG_sceFont, -1, "invalid error address");
	library = find_library(libHandle);
	if (!library)
	{
		write_error(errorCodePtr, SCE_FONT_ERROR_INVALID_LIBID);
		return hleLogWarning(LOG_sceFont, 0, "invalid font lib");
	}
	if (index >= (u32)internal_count)
	{
		write_error(errorCodePtr, SCE_FONT_ERROR_INVALID_PARAMETER);
		return hleLogWarning(LOG_sceFont, 0, "invalid font index");
	}

	handle = library_open(library, &internal_fonts[index], mode != 1 ? FONT_OPEN_INTERNAL_STINGY : FONT_OPEN_INTERNAL_FULL, errorCodePtr);
	if (!handle)
		return hleNoLog(0);
	/* Delay only on the first open. */
	at = existing_index(library, &internal_fonts[index]);
	if (at >= 0 && library->refs[at] == 1)
		return hleDelayResult(hleLogDebug(LOG_sceFont, handle), "font open", 10000);
	return hleLogDebug(LOG_sceFont, handle);
}

/* Open a user font in RAM into a FontLib */
static u32 sceFontOpenUserMemory(u32 libHandle, u32 memoryFontPtr, u32 memoryFontLength, u32 errorCodePtr)
{
	library_t *library;
	font_t *font;
	u32 handle;
	u8 *copy;

	if (!good_pointer(errorCodePtr, 4))
		return hleLogError(LOG_sceFont, -1, "invalid error address");
	if (!IsValidAddress(memoryFontPtr))
	{
		write_error(errorCodePtr, SCE_FONT_ERROR_INVALID_PARAMETER);
		return hleLogError(LOG_sceFont, 0, "invalid address");
	}
	library = find_library(libHandle);
	if (!library)
	{
		write_error(errorCodePtr, SCE_FONT_ERROR_INVALID_LIBID);
		return hleLogError(LOG_sceFont, 0, "invalid font lib");
	}
	if (memoryFontLength == 0)
	{
		write_error(errorCodePtr, SCE_FONT_ERROR_INVALID_PARAMETER);
		return hleLogError(LOG_sceFont, 0, "invalid size");
	}

	/* Games are able to overstate the size of a font.
	 * TODO: The memory is the game's to keep as it is, but there is no telling if it does. */
	memoryFontLength = ClampValidSizeAt(memoryFontPtr, MIN(memoryFontLength, 0x03FFFFFF));
	copy             = (u8 *)malloc(memoryFontLength);
	font             = NULL;
	if (copy)
	{
		memcpy(copy, GetPointerUnchecked(memoryFontPtr), memoryFontLength);
		font = user_font(copy, memoryFontLength, free_file);
	}
	if (!font)
	{
		write_error(errorCodePtr, SCE_FONT_ERROR_OUT_OF_MEMORY);
		return hleLogError(LOG_sceFont, 0, "out of memory");
	}

	handle = library_open(library, font, FONT_OPEN_USERBUFFER, errorCodePtr);
	if (handle)
		return hleLogDebug(LOG_sceFont, handle);
	free_font(font);
	return hleNoLog(0);
}

/* Open a user font in a file into a FontLib */
static u32 sceFontOpenUserFile(u32 libHandle, const char *fileName, u32 mode, u32 errorCodePtr)
{
	library_t *library;
	font_t *font;
	size_t size;
	u32 handle;
	u8 *file;

	if (!good_pointer(errorCodePtr, 4))
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "invalid error address");
	if (!fileName)
	{
		write_error(errorCodePtr, SCE_FONT_ERROR_INVALID_PARAMETER);
		return hleLogError(LOG_sceFont, 0, "invalid filename");
	}
	library = find_library(libHandle);
	if (!library)
	{
		write_error(errorCodePtr, SCE_FONT_ERROR_INVALID_LIBID);
		return hleLogError(LOG_sceFont, 0, "invalid font lib");
	}

	/* TODO: Technically, we only do this if mode = 1.  Mode 0 uses the handlers. */
	if (mode != 1)
		WARN_LOG(LOG_sceFont, "Loading file directly instead of using handlers: %s", fileName);

	file = pspfs_read_file(fileName, &size, false);
	if (!file)
	{
		write_error(errorCodePtr, SCE_FONT_ERROR_HANDLER_OPEN_FAILED);
		return hleLogError(LOG_sceFont, 0, "file does not exist");
	}
	font = user_font(file, size, free_file);
	if (!font)
	{
		write_error(errorCodePtr, SCE_FONT_ERROR_OUT_OF_MEMORY);
		return hleLogError(LOG_sceFont, 0, "out of memory");
	}

	handle = library_open(library, font, mode == 0 ? FONT_OPEN_USERFILE_HANDLERS : FONT_OPEN_USERFILE_FULL, errorCodePtr);
	if (handle)
		return hleLogInfo(LOG_sceFont, handle);
	free_font(font);
	return hleNoLog(0);
}

static int sceFontClose(u32 fontHandle)
{
	loaded_font_t *font = open_font(fontHandle);

	if (!font || !font->open)
		return hleLogError(LOG_sceFont, 0, "font not open?");
	library_close(&libraries[font->library], font, false);
	return hleLogDebug(LOG_sceFont, 0);
}

/* For the two that look for one. NULL, with the error at the address, if the arguments aren't good. */
static const library_t *find_arguments(u32 libHandle, u32 fontStylePtr, u32 errorCodePtr, int style_error, PGFFontStyle *style)
{
	const library_t *library = find_library(libHandle);

	if (!library)
	{
		write_error(errorCodePtr, SCE_FONT_ERROR_INVALID_LIBID);
		return NULL;
	}
	if (!good_pointer(fontStylePtr, sizeof(*style)))
	{
		write_error(errorCodePtr, style_error);
		return NULL;
	}
	write_error(errorCodePtr, 0);
	memcpy(style, GetPointerUnchecked(fontStylePtr), sizeof(*style));
	DEBUG_LOG(LOG_sceFont, "Wanted: family %i, style %i.%i, language %i, region %i, country %i, name %.64s, file %.64s, size %f x %f, resolution %f x %f, weight %f",
			style->fontFamily, style->fontStyle, style->fontStyleSub, style->fontLanguage, style->fontRegion, style->fontCountry,
			style->fontName, style->fontFileName, style->fontH, style->fontV, style->fontHRes, style->fontVRes, style->fontWeight);
	return library;
}

static float distance(float resolution, float size, float wanted_resolution, float wanted_size)
{
	const float difference = resolution * size - wanted_resolution * wanted_size;

	return (float)fabs(difference);
}

static int sceFontFindOptimumFont(u32 libHandle, u32 fontStylePtr, u32 errorCodePtr)
{
	const library_t *library;
	float nearest_distance = (float)HUGE_VAL;
	int optimum            = 0;
	int nearest            = -1;
	PGFFontStyle wanted;
	float h_res, v_res;
	int i;

	if (!good_pointer(errorCodePtr, 4))
		return hleLogError(LOG_sceFont, SCE_KERNEL_ERROR_INVALID_ARGUMENT, "invalid error address");
	/* Yes, actually.  Must've been a typo in the library. */
	library = find_arguments(libHandle, fontStylePtr, errorCodePtr, SCE_FONT_ERROR_INVALID_LIBID, &wanted);
	if (!library)
		return hleLogError(LOG_sceFont, 0, "invalid font lib or style address");

	/* Find the first nearest match for H/V, OR the last exact match for others. */
	h_res = wanted.fontHRes > 0.0f ? wanted.fontHRes : library->h_res;
	v_res = wanted.fontVRes > 0.0f ? wanted.fontVRes : library->v_res;
	for (i = 0; i < internal_count; i++)
	{
		const PGFFontStyle *style = &internal_fonts[i].style;
		const int match           = match_style(&wanted, style);
		float d;

		if (match == MATCH_NONE)
			continue;
		if (wanted.fontH > 0.0f && (d = distance(style->fontHRes, style->fontH, h_res, wanted.fontH)) < nearest_distance)
		{
			nearest_distance = d;
			nearest          = i;
		}
		/* Appears to be a bug?  It seems to match H instead of V. */
		if (wanted.fontV > 0.0f && (d = distance(style->fontVRes, style->fontV, v_res, wanted.fontH)) < nearest_distance)
		{
			nearest_distance = d;
			nearest          = i;
		}
		if (match == MATCH_GOOD)
			optimum = i;
	}
	return hleLogInfo(LOG_sceFont, nearest >= 0 ? nearest : optimum);
}

/* Returns the font index, not handle */
static int sceFontFindFont(u32 libHandle, u32 fontStylePtr, u32 errorCodePtr)
{
	const library_t *library;
	PGFFontStyle wanted;
	float h_res;
	int i;

	if (!good_pointer(errorCodePtr, 4))
		return hleLogError(LOG_sceFont, SCE_KERNEL_ERROR_INVALID_ARGUMENT, "invalid error address");
	library = find_arguments(libHandle, fontStylePtr, errorCodePtr, SCE_FONT_ERROR_INVALID_PARAMETER, &wanted);
	if (!library)
		return hleLogError(LOG_sceFont, 0, "invalid font lib or style address");

	/* Find the closest exact match for the fields specified. */
	h_res = wanted.fontHRes > 0.0f ? wanted.fontHRes : library->h_res;
	for (i = 0; i < internal_count; i++)
	{
		const PGFFontStyle *style = &internal_fonts[i].style;

		if (match_style(&wanted, style) == MATCH_NONE)
			continue;
		if (wanted.fontH > 0.0f)
		{
			if (distance(style->fontHRes, style->fontH, h_res, wanted.fontH) > 0.001f)
				continue;
		}
		/* V seems to be ignored, unless H isn't specified.
		 * If V is specified alone, the match always fails. */
		else if (wanted.fontV > 0.0f)
			continue;
		return hleLogDebug(LOG_sceFont, i);
	}
	return hleLogWarning(LOG_sceFont, -1);
}

static int sceFontGetFontInfo(u32 fontHandle, u32 fontInfoPtr)
{
	const loaded_font_t *font;
	PGFFontInfo info;

	if (!good_pointer(fontInfoPtr, sizeof(info)))
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "bad fontInfo pointer");
	font = open_font(fontHandle);
	if (!font)
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "bad font");

	pgf_font_info(&font->font->pgf, &info);
	info.fontStyle = font->font->style;
	memcpy(GetPointerWriteUnchecked(fontInfoPtr), &info, offsetof(PGFFontInfo, pad));
	return hleLogDebug(LOG_sceFont, 0);
}

static void write_style(u32 address, const font_t *font)
{
	memcpy(GetPointerWriteUnchecked(address), &font->style, sizeof(font->style));
}

/* It says FontInfo but it means Style - this is like sceFontGetFontList(). */
static int sceFontGetFontInfoByIndexNumber(u32 libHandle, u32 fontInfoPtr, u32 index)
{
	const library_t *library = find_library(libHandle);

	if (!library || !library->handle)
		return hleLogError(LOG_sceFont, library ? SCE_FONT_ERROR_INVALID_PARAMETER : SCE_FONT_ERROR_INVALID_LIBID, "invalid font lib");
	if (index >= (u32)internal_count)
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "invalid font index");
	if (!good_pointer(fontInfoPtr, sizeof(PGFFontStyle)))
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "invalid info pointer");

	write_style(fontInfoPtr, &internal_fonts[index]);
	return hleLogDebug(LOG_sceFont, 0);
}

static void char_info(const loaded_font_t *font, u32 code, bool shadow, PGFCharInfo *info)
{
	pgf_char_info(&font->font->pgf, code & 0xffff, libraries[font->library].alt_char, shadow, info);
}

static int get_char_info(u32 fontHandle, u32 charCode, u32 charInfoPtr, bool shadow)
{
	const loaded_font_t *font;
	library_t *library;
	PGFCharInfo info;

	if (!good_pointer(charInfoPtr, sizeof(info)))
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "bad charInfo pointer");
	font = open_font(fontHandle);
	/* The PSP crashes, but we assume it'd work like sceFontGetFontInfo(), and not touch charInfo. */
	if (!font)
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "bad font");

	char_info(font, charCode, shadow, &info);
	memcpy(GetPointerWriteUnchecked(charInfoPtr), &info, sizeof(info));

	if (!shadow && use_alloc_callbacks && (info.sfp26AdvanceH || info.sfp26AdvanceV))
	{
		library = &libraries[font->library];
		if (library->char_info_address)
			call_game(library, library->params.free_func, library->char_info_address, postCharInfoFreeAction, charInfoPtr, 0);
		else
			call_game(library, library->params.alloc_func, info.bitmapWidth * info.bitmapHeight, postCharInfoAllocAction, 0, 0);
	}
	return hleLogDebug(LOG_sceFont, 0);
}

static int sceFontGetCharInfo(u32 fontHandle, u32 charCode, u32 charInfoPtr)
{
	return get_char_info(fontHandle, charCode, charInfoPtr, false);
}

static int sceFontGetShadowInfo(u32 fontHandle, u32 charCode, u32 charInfoPtr)
{
	return get_char_info(fontHandle, charCode, charInfoPtr, true);
}

static int get_image_rect(u32 fontHandle, u32 charCode, u32 charRectPtr, bool shadow)
{
	const loaded_font_t *font = open_font(fontHandle);
	PGFCharInfo info;

	if (!font)
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "bad font");
	if (!good_pointer(charRectPtr, 4))
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "invalid rect pointer");

	char_info(font, charCode, shadow, &info);
	WriteUnchecked_U16((u16)info.bitmapWidth, charRectPtr);
	WriteUnchecked_U16((u16)info.bitmapHeight, charRectPtr + 2);
	return hleLogDebug(LOG_sceFont, 0, "w: %d h: %d", info.bitmapWidth, info.bitmapHeight);
}

static int sceFontGetCharImageRect(u32 fontHandle, u32 charCode, u32 charRectPtr)
{
	return get_image_rect(fontHandle, charCode, charRectPtr, false);
}

static int sceFontGetShadowImageRect(u32 fontHandle, u32 charCode, u32 charRectPtr)
{
	return get_image_rect(fontHandle, charCode, charRectPtr, true);
}

static int draw_glyph(u32 fontHandle, u32 charCode, u32 glyphImagePtr, int x, int y, int width, int height, bool shadow)
{
	const loaded_font_t *font;

	if (!good_pointer(glyphImagePtr, sizeof(GlyphImage)))
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "bad glyphImage pointer");
	font = open_font(fontHandle);
	if (!font)
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "bad font");

	pgf_draw(&font->font->pgf, (const GlyphImage *)GetPointerUnchecked(glyphImagePtr), x, y, width, height,
			charCode & 0xffff, libraries[font->library].alt_char, shadow);
	return hleLogDebug(LOG_sceFont, 0);
}

static int sceFontGetCharGlyphImage(u32 fontHandle, u32 charCode, u32 glyphImagePtr)
{
	return draw_glyph(fontHandle, charCode, glyphImagePtr, -1, -1, -1, -1, false);
}

static int sceFontGetCharGlyphImage_Clip(u32 fontHandle, u32 charCode, u32 glyphImagePtr, int clipXPos, int clipYPos, int clipWidth, int clipHeight)
{
	return draw_glyph(fontHandle, charCode, glyphImagePtr, clipXPos, clipYPos, clipWidth, clipHeight, false);
}

static int sceFontGetShadowGlyphImage(u32 fontHandle, u32 charCode, u32 glyphImagePtr)
{
	return draw_glyph(fontHandle, charCode, glyphImagePtr, -1, -1, -1, -1, true);
}

static int sceFontGetShadowGlyphImage_Clip(u32 fontHandle, u32 charCode, u32 glyphImagePtr, int clipXPos, int clipYPos, int clipWidth, int clipHeight)
{
	return draw_glyph(fontHandle, charCode, glyphImagePtr, clipXPos, clipYPos, clipWidth, clipHeight, true);
}

static int sceFontSetAltCharacterCode(u32 fontLibHandle, u32 charCode)
{
	library_t *library = find_library(fontLibHandle);

	if (!library)
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_LIBID, "invalid font lib");

	library->alt_char = charCode & 0xffff;
	if (good_pointer(library->native, sizeof(native_library_t)))
		WriteUnchecked_U16((u16)charCode, library->native + offsetof(native_library_t, altCharCode));
	return hleLogInfo(LOG_sceFont, 0);
}

static int sceFontFlush(u32 fontHandle)
{
	const loaded_font_t *font = open_font(fontHandle);

	if (!font)
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "bad font");
	library_flush(&libraries[font->library]);
	return hleLogDebug(LOG_sceFont, 0);
}

/* One would think that this should loop through the fonts loaded in the fontLibHandle,
 * but it seems not. */
static int sceFontGetFontList(u32 fontLibHandle, u32 fontStylePtr, int numFonts)
{
	const library_t *library = find_library(fontLibHandle);
	int i;

	if (!library)
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_LIBID, "invalid font lib");
	if (!good_pointer(fontStylePtr, sizeof(PGFFontStyle)))
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "invalid style pointer");

	if (library->handle)
		for (i = 0; i < MIN(numFonts, internal_count); i++)
		{
			const u32 address = fontStylePtr + i * sizeof(PGFFontStyle);

			if (!good_pointer(address, sizeof(PGFFontStyle)))
				break;
			write_style(address, &internal_fonts[i]);
		}
	return hleDelayResult(hleLogDebug(LOG_sceFont, 0), "font list read", 100);
}

static int sceFontGetNumFontList(u32 fontLibHandle, u32 errorCodePtr)
{
	const library_t *library = find_library(fontLibHandle);

	if (!good_pointer(errorCodePtr, 4))
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "invalid error address");
	if (!library)
	{
		write_error(errorCodePtr, SCE_FONT_ERROR_INVALID_LIBID);
		return hleLogError(LOG_sceFont, 0, "invalid font lib");
	}
	write_error(errorCodePtr, 0);
	return hleLogDebug(LOG_sceFont, library->handle ? internal_count : 0);
}

static int sceFontSetResolution(u32 fontLibHandle, float hRes, float vRes)
{
	library_t *library = find_library(fontLibHandle);

	if (!library)
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_LIBID, "invalid font lib");
	if (hRes <= 0.0f || vRes <= 0.0f)
		return hleLogError(LOG_sceFont, SCE_FONT_ERROR_INVALID_PARAMETER, "negative value in hRes %f or vRes %f", hRes, vRes);

	library->h_res = hRes;
	library->v_res = vRes;
	if (good_pointer(library->native, sizeof(native_library_t)))
	{
		WriteUnchecked_Float(hRes, library->native + offsetof(native_library_t, hRes));
		WriteUnchecked_Float(vRes, library->native + offsetof(native_library_t, vRes));
	}
	return hleLogInfo(LOG_sceFont, 0);
}

/* For the conversions: NULL, having logged and written the error, if one of the arguments isn't good. */
static const library_t *resolution_of(int fontLibHandle, u32 errorCodePtr)
{
	const library_t *library = find_library(fontLibHandle);

	hleLeave();
	if (!good_pointer(errorCodePtr, 4))
	{
		ERROR_LOG(LOG_sceFont, "Pixel or point conversion: invalid error address %08x", errorCodePtr);
		return NULL;
	}
	write_error(errorCodePtr, library ? 0 : SCE_FONT_ERROR_INVALID_LIBID);
	if (!library)
		ERROR_LOG(LOG_sceFont, "Pixel or point conversion: invalid font lib %08x", fontLibHandle);
	return library;
}

static float sceFontPixelToPointH(int fontLibHandle, float fontPixelsH, u32 errorCodePtr)
{
	const library_t *library = resolution_of(fontLibHandle, errorCodePtr);

	return library ? fontPixelsH * POINT_DPI / library->h_res : 0.0f;
}

static float sceFontPixelToPointV(int fontLibHandle, float fontPixelsV, u32 errorCodePtr)
{
	const library_t *library = resolution_of(fontLibHandle, errorCodePtr);

	return library ? fontPixelsV * POINT_DPI / library->v_res : 0.0f;
}

static float sceFontPointToPixelH(int fontLibHandle, float fontPointsH, u32 errorCodePtr)
{
	const library_t *library = resolution_of(fontLibHandle, errorCodePtr);

	return library ? fontPointsH * library->h_res / POINT_DPI : 0.0f;
}

static float sceFontPointToPixelV(int fontLibHandle, float fontPointsV, u32 errorCodePtr)
{
	const library_t *library = resolution_of(fontLibHandle, errorCodePtr);

	return library ? fontPointsV * library->v_res / POINT_DPI : 0.0f;
}

static int sceFontCalcMemorySize(void)
{
	return hleLogError(LOG_sceFont, 0, "UNIMPL");
}

/* sceLibFont is a user level library so it can touch the stack. Some games appear to rely a bit of stack
 * being wiped - although in reality, it won't be wiped with just zeroes.. */
HLE_WRAP2(HLE_RET, sceFontNewLib, N, N)
HLE_WRAP1(HLE_RET, sceFontDoneLib, N)
HLE_WRAP_NFF(HLE_RET, sceFontSetResolution)
HLE_WRAP2(HLE_RET, sceFontGetNumFontList, N, N)
HLE_WRAP3(HLE_RET, sceFontGetFontList, N, N, N)
HLE_WRAP3(HLE_RET, sceFontFindOptimumFont, N, N, N)
HLE_WRAP3(HLE_RET, sceFontFindFont, N, N, N)
HLE_WRAP0(HLE_RET, sceFontCalcMemorySize)
HLE_WRAP3(HLE_RET, sceFontGetFontInfoByIndexNumber, N, N, N)
HLE_WRAP4(HLE_RET, sceFontOpen, N, N, N, N)
HLE_WRAP4(HLE_RET, sceFontOpenUserFile, N, S, N, N)
HLE_WRAP4(HLE_RET, sceFontOpenUserMemory, N, N, N, N)
HLE_WRAP1(HLE_RET, sceFontClose, N)
HLE_WRAP2(HLE_RET, sceFontGetFontInfo, N, N)
HLE_WRAP3(HLE_RET, sceFontGetCharInfo, N, N, N)
HLE_WRAP3(HLE_RET, sceFontGetShadowInfo, N, N, N)
HLE_WRAP3(HLE_RET, sceFontGetCharImageRect, N, N, N)
HLE_WRAP3(HLE_RET, sceFontGetShadowImageRect, N, N, N)
HLE_WRAP3(HLE_RET, sceFontGetCharGlyphImage, N, N, N)
HLE_WRAP7(HLE_RET, sceFontGetCharGlyphImage_Clip, N, N, N, N, N, N, N)
HLE_WRAP_NFN(HLE_RETF, sceFontPixelToPointH)
HLE_WRAP_NFN(HLE_RETF, sceFontPixelToPointV)
HLE_WRAP_NFN(HLE_RETF, sceFontPointToPixelH)
HLE_WRAP_NFN(HLE_RETF, sceFontPointToPixelV)
HLE_WRAP2(HLE_RET, sceFontSetAltCharacterCode, N, N)
HLE_WRAP3(HLE_RET, sceFontGetShadowGlyphImage, N, N, N)
HLE_WRAP7(HLE_RET, sceFontGetShadowGlyphImage_Clip, N, N, N, N, N, N, N)
HLE_WRAP1(HLE_RET, sceFontFlush, N)

static const HLEFunction sceLibFont[] =
{
	{ 0x67F17ED7, &Wrap_sceFontNewLib, "sceFontNewLib", 'x', "xx", HLE_CLEAR_STACK_BYTES, 0x5A0 },
	{ 0x574B6FBC, &Wrap_sceFontDoneLib, "sceFontDoneLib", 'i', "x", HLE_CLEAR_STACK_BYTES, 0x2C },
	{ 0x48293280, &Wrap_sceFontSetResolution, "sceFontSetResolution", 'i', "xff" },
	{ 0x27F6E642, &Wrap_sceFontGetNumFontList, "sceFontGetNumFontList", 'i', "xx" },
	{ 0xBC75D85B, &Wrap_sceFontGetFontList, "sceFontGetFontList", 'i', "xxi", HLE_CLEAR_STACK_BYTES, 0x31C },
	{ 0x099EF33C, &Wrap_sceFontFindOptimumFont, "sceFontFindOptimumFont", 'i', "xxx", HLE_CLEAR_STACK_BYTES, 0xF0 },
	{ 0x681E61A7, &Wrap_sceFontFindFont, "sceFontFindFont", 'i', "xxx", HLE_CLEAR_STACK_BYTES, 0x40 },
	{ 0x2F67356A, &Wrap_sceFontCalcMemorySize, "sceFontCalcMemorySize", 'i', "" },
	{ 0x5333322D, &Wrap_sceFontGetFontInfoByIndexNumber, "sceFontGetFontInfoByIndexNumber", 'i', "xxx", HLE_CLEAR_STACK_BYTES, 0x20 },
	{ 0xA834319D, &Wrap_sceFontOpen, "sceFontOpen", 'x', "xxxp", HLE_CLEAR_STACK_BYTES, 0x460 },
	{ 0x57FCB733, &Wrap_sceFontOpenUserFile, "sceFontOpenUserFile", 'x', "xsxp" },
	{ 0xBB8E7FE6, &Wrap_sceFontOpenUserMemory, "sceFontOpenUserMemory", 'x', "xxxp", HLE_CLEAR_STACK_BYTES, 0x440 /*from JPCSP*/ },
	{ 0x3AEA8CB6, &Wrap_sceFontClose, "sceFontClose", 'i', "x", HLE_CLEAR_STACK_BYTES, 0x54 },
	{ 0x0DA7535E, &Wrap_sceFontGetFontInfo, "sceFontGetFontInfo", 'i', "xx" },
	{ 0xDCC80C2F, &Wrap_sceFontGetCharInfo, "sceFontGetCharInfo", 'i', "xxx", HLE_CLEAR_STACK_BYTES, 0x110 },
	{ 0xAA3DE7B5, &Wrap_sceFontGetShadowInfo, "sceFontGetShadowInfo", 'i', "xxx", HLE_CLEAR_STACK_BYTES, 0x150 },
	{ 0x5C3E4A9E, &Wrap_sceFontGetCharImageRect, "sceFontGetCharImageRect", 'i', "xxx", HLE_CLEAR_STACK_BYTES, 0x120 },
	{ 0x48B06520, &Wrap_sceFontGetShadowImageRect, "sceFontGetShadowImageRect", 'i', "xxx", HLE_CLEAR_STACK_BYTES, 0x150 },
	{ 0x980F4895, &Wrap_sceFontGetCharGlyphImage, "sceFontGetCharGlyphImage", 'i', "xxx", HLE_CLEAR_STACK_BYTES, 0x120 },
	{ 0xCA1E6945, &Wrap_sceFontGetCharGlyphImage_Clip, "sceFontGetCharGlyphImage_Clip", 'i', "xxxiiii", HLE_CLEAR_STACK_BYTES, 0x130 },
	{ 0x74B21701, &Wrap_sceFontPixelToPointH, "sceFontPixelToPointH", 'f', "ifx", HLE_CLEAR_STACK_BYTES, 0x10 },
	{ 0xF8F0752E, &Wrap_sceFontPixelToPointV, "sceFontPixelToPointV", 'f', "ifx", HLE_CLEAR_STACK_BYTES, 0x10 },
	{ 0x472694CD, &Wrap_sceFontPointToPixelH, "sceFontPointToPixelH", 'f', "ifx" },
	{ 0x3C4B7E82, &Wrap_sceFontPointToPixelV, "sceFontPointToPixelV", 'f', "ifx" },
	{ 0xEE232411, &Wrap_sceFontSetAltCharacterCode, "sceFontSetAltCharacterCode", 'i', "xx" },
	{ 0x568BE516, &Wrap_sceFontGetShadowGlyphImage, "sceFontGetShadowGlyphImage", 'i', "xxx", HLE_CLEAR_STACK_BYTES, 0x160 },
	{ 0x5DCF6858, &Wrap_sceFontGetShadowGlyphImage_Clip, "sceFontGetShadowGlyphImage_Clip", 'i', "xxxiiii", HLE_CLEAR_STACK_BYTES, 0x170 },
	{ 0x02D7F94B, &Wrap_sceFontFlush, "sceFontFlush", 'i', "x" }
};

void Register_sceFont(void)
{
	RegisterHLEModule("sceLibFont", ARRAY_SIZE(sceLibFont), sceLibFont);
}

void Register_sceLibFttt(void)
{
	RegisterHLEModule("sceLibFttt", ARRAY_SIZE(sceLibFont), sceLibFont);
}
