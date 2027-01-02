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

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <compat/strl.h>
#include <encodings/xxh3.h>
#include <retro_miscellaneous.h>

#include "ppsspp_config.h"
#include "Common/Data/Text/Translate.h"
#include "Common/LogC.h"
#include "Common/System/OSD.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/Dialog/SavedataParam.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/ELF/SfoFind.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/sceChnnlsv.h"
#include "Core/HLE/sceIo.h"
#include "Core/HW/MemoryStick.h"
#include "Core/MemMapC.h"
#include "Core/Util/SafePath.h"

#define SAVE_ROOT "ms0:/PSP/SAVEDATA/"
/* The root, the name of a save and one of a file in it */
#define SAVE_PATH_SIZE (SAVE_NAME_SIZE + 64)

#define ICON0_FILENAME "ICON0.PNG"
#define ICON1_FILENAME "ICON1.PMF"
#define PIC1_FILENAME  "PIC1.PNG"
#define SND0_FILENAME  "SND0.AT3"
#define SFO_FILENAME   "PARAM.SFO"

#define FILE_NAME_SIZE 14

typedef char text_t[64];

/* What SAVEDATA_FILE_LIST in PARAM.SFO has */
typedef struct
{
	char filename[13];  /* "" for none */
	u8 hash[16];
	u8 pad[3];
} sfo_file_t;

#define FILE_LIST_COUNT 99
#define FILE_LIST_SIZE  (FILE_LIST_COUNT * sizeof(sfo_file_t))
typedef char sfo_file_size[sizeof(sfo_file_t) == 32 ? 1 : -1];
typedef char request_size[sizeof(SceUtilitySavedataParam) == 1536 ? 1 : -1];

/* PARAM.SFO of the save that was looked at last, also if it has none */
static struct
{
	char path[SAVE_PATH_SIZE];  /* "" for none */
	param_sfo_t sfo;
	bool exists;
} cache;

static struct
{
	SceUtilitySavedataParam *request;
	int selected;
	save_info_t *entries;
	int capacity;
	int count;          /* of entries */
	int shown;          /* how many of them there are to select */
	bool no_icons;
	/* What saves that aren't there yet have as their icon, which may have failed to load */
	bool has_new_icon;
	ppge_image_t *new_icon;
	/* What it was made of: what the request says, and what was on the memory stick. */
	bool made;
	u64 made_for;
	u32 made_at;
	/* The entries of a state, until savelist_loaded() */
	save_info_t *loaded;
	int loaded_capacity;
	int loaded_count;
} list;

/* Names */

/* As strncpy(): a field that is full has no NUL. */
static void put_text(char *field, const char *text, size_t size)
{
	const size_t len = strnlen(text, size);

	memcpy(field, text, len);
	memset(field + len, 0, size - len);
}

static void get_text(char *out, const char *field, size_t size)
{
	const size_t len = strnlen(field, size);

	memcpy(out, field, len);
	out[len] = '\0';
}

static bool field_is(const char *field, size_t size, const char *text)
{
	const size_t len = strnlen(field, size);

	return strlen(text) == len && !memcmp(field, text, len);
}

/* The game's name, and that of the save if it isn't NULL */
static void dir_name(char out[SAVE_NAME_SIZE], const SceUtilitySavedataParam *param, const char *save)
{
	get_text(out, param->gameName, sizeof(param->gameName));
	if (save)
		strlcat(out, save, SAVE_NAME_SIZE);
}

static void save_name(char out[SAVE_NAME_SIZE], const char *field)
{
	get_text(out, field, sizeof(SceUtilitySavedataSaveName));
	/* That's any. */
	if (!strcmp(out, "<>"))
		out[0] = '\0';
}

/* The directory that the request is about */
static void request_dir(char out[SAVE_NAME_SIZE], const SceUtilitySavedataParam *param)
{
	char save[SAVE_NAME_SIZE];

	save_name(save, param->saveName);
	dir_name(out, param, save);
}

/* Of the save's directory, or of a file in it */
static void save_path(char out[SAVE_PATH_SIZE], const char *dir, const char *file)
{
	strlcpy(out, SAVE_ROOT, SAVE_PATH_SIZE);
	strlcat(out, dir, SAVE_PATH_SIZE);
	if (file)
	{
		strlcat(out, "/", SAVE_PATH_SIZE);
		strlcat(out, file, SAVE_PATH_SIZE);
	}
}

void savedata_key(char out[SAVE_KEY_SIZE], const SceUtilitySavedataParam *param)
{
	static const char digits[] = "0123456789ABCDEF";
	u8 any                     = 0;
	int i;

	for (i = 0; i < (int)sizeof(param->key); i++)
	{
		out[i * 2]     = digits[param->key[i] >> 4];
		out[i * 2 + 1] = digits[param->key[i] & 15];
		any           |= param->key[i];
	}
	out[any ? i * 2 : 0] = '\0';
}

static bool has_key(const SceUtilitySavedataParam *param)
{
	int i;

	for (i = 0; i < (int)sizeof(param->key); i++)
		if (param->key[i] != 0)
			return true;
	return false;
}

/* Files */

void savedata_init(void)
{
#if PPSSPP_PLATFORM(ANDROID)
	int handle;
#endif

	/* If the folder already exists, this is a no-op. */
	pspfs_make_dir(SAVE_ROOT);
#if PPSSPP_PLATFORM(ANDROID)
	/* Hides save icons from the image viewer */
	handle = pspfs_open(SAVE_ROOT ".nomedia", FILEACCESS_CREATE | FILEACCESS_WRITE);
	if (handle >= 0)
		pspfs_close(handle);
	else
		INFO_LOG(LOG_IO, "Failed to create .nomedia file (might be ok if it already exists)");
#endif
}

void savedata_forget_sfo(void)
{
	cache.path[0] = '\0';
	cache.exists  = false;
	sfo_clear(&cache.sfo);
}

/* That of a save, which is good until the next call. NULL if there is none, unless it's to be made. */
static param_sfo_t *load_sfo(const char *dir, bool create)
{
	char path[SAVE_PATH_SIZE];

	save_path(path, dir, SFO_FILENAME);
	if (strcmp(cache.path, path))
	{
		size_t size;
		u8 *data;

		savedata_forget_sfo();
		data         = pspfs_read_file(path, &size, true);
		cache.exists = data && sfo_read(&cache.sfo, data, size);
		if (!cache.exists)
			sfo_clear(&cache.sfo);
		free(data);
		strlcpy(cache.path, path, sizeof(cache.path));
	}
	if (!cache.exists && !create)
		return NULL;
	cache.exists = true;
	return &cache.sfo;
}

/* The files of a save that are secure. Good for as long as its PARAM.SFO */
static const sfo_file_t *secure_files(const char *dir, int *count)
{
	const param_sfo_t *sfo  = load_sfo(dir, false);
	const sfo_file_t *files = NULL;
	u32 size                = 0;

	if (sfo)
		files = (const sfo_file_t *)sfo_data(sfo, "SAVEDATA_FILE_LIST", &size);
	*count = files ? (int)MIN(size / sizeof(sfo_file_t), FILE_LIST_COUNT) : 0;
	return files;
}

static const sfo_file_t *find_secure_file(const sfo_file_t *files, int count, const char *name)
{
	int i;

	for (i = 0; i < count; i++)
		if (files[i].filename[0] != '\0' && !strncmp(files[i].filename, name, sizeof(files[i].filename)))
			return &files[i];
	return NULL;
}

/* From the guest's memory. Nothing happens without a file there. */
static bool write_guest(const char *path, u32 address, u32 size)
{
	size = ClampValidSizeAt(address, size);
	PrepareVideoMemoryAccess(address, size);
	return pspfs_write_file(path, GetPointerUnchecked(address), size);
}

static void save_extra(const char *dir, const char *name, const PspUtilitySavedataFileData *file, bool even_empty)
{
	char path[SAVE_PATH_SIZE];

	if (!IsValidAddress(file->buf) || (file->size == 0 && !even_empty))
		return;
	save_path(path, dir, name);
	write_guest(path, file->buf, file->size);
}

static void load_extra(const char *dir, const char *name, PspUtilitySavedataFileData *file)
{
	char path[SAVE_PATH_SIZE];
	s64 size = 0;
	int handle;

	if (!IsValidAddress(file->buf))
		return;
	save_path(path, dir, name);
	handle = pspfs_open(path, FILEACCESS_READ | FILEACCESS_PPSSPP_QUIET);
	if (handle >= 0)
	{
		const u32 room = ClampValidSizeAt(file->buf, file->bufSize);

		PrepareVideoMemoryAccess(file->buf, room);
		size = pspfs_read(handle, GetPointerWriteUnchecked(file->buf), room, NULL);
		pspfs_close(handle);
	}
	if (size > 0)
	{
		file->size = (u32)size;
		INFO_LOG(LOG_sceUtility, "Loaded subfile %s (size: %d bytes) into %08x", path, file->size, file->buf);
	}
	else
		WARN_LOG(LOG_sceUtility, "Failed to load subfile %s into %08x", path, file->buf);
}

/* NULL if it isn't there. */
static const PSPFileInfo *find_file(const psp_dir_list_t *files, const char *name)
{
	int i;

	for (i = 0; i < files->count; i++)
		if (!strcmp(files->entries[i].name, name))
			return &files->entries[i];
	return NULL;
}

static bool is_dots(const char *name)
{
	return !strcmp(name, ".") || !strcmp(name, "..");
}

/* Encryption */

#define ALIGN16(size) (((size) + 15) & ~15)

/* secureVersion and the key only matter for the full 1536-byte request (the two older sizes have
 * neither field). From there the game's SDK version decides between the old and new keyed hash:
 * SDK 2.07 and later get the new one for versions 0 and 3 (see utility/savedata/secureversion). */
static bool uses_secure_version(const SceUtilitySavedataParam *param)
{
	return param->common.size >= 1536;
}

/* secureVersion 0, 2 and 3 need a key, even where 3 then saves without one (older SDKs).
 * Hardware returns SAVE_PARAM for a save without one. */
static bool misses_key(const SceUtilitySavedataParam *param)
{
	return uses_secure_version(param) && param->secureVersion != 1 && !has_key(param);
}

static int crypt_mode(const SceUtilitySavedataParam *param)
{
	const bool new_hash = sceKernelGetCompiledSdkVersion() > 0x0206FFFF;

	if (!uses_secure_version(param))
		return 1;
	switch (param->secureVersion)
	{
		case 0:
			return new_hash ? 5 : 3;
		case 2:
			return 3;
		case 3:
			return new_hash ? 5 : 1;
		default:
			return 1;
	}
}

/* What a save was made with, 0 if it isn't encrypted */
static int saved_crypt_mode(const char *dir)
{
	const param_sfo_t *sfo = load_sfo(dir, false);
	const u8 *params       = NULL;
	u32 size               = 0;

	if (sfo)
		params = sfo_data(sfo, "SAVEDATA_PARAMS", &size);
	if (!params || size == 0)
		return 0;
	switch (params[0])
	{
		case 0x00:
			return 0;
		case 0x01:
			return 1;
		case 0x21:
			return 3;
		case 0x41:
			return 5;
		default:
			/* Well, it's not zero, so yes. */
			ERROR_LOG(LOG_sceUtility, "Unexpected SAVEDATA_PARAMS hash flag: %02x", params[0]);
			return 1;
	}
}

/* Data has len bytes and zeroes up to a multiple of 16 at 0x10, and gets the IV in front. */
static int encrypt_data(int mode, u8 *data, int len, u8 hash[16], const u8 *key)
{
	const int aligned = ALIGN16(len);
	pspChnnlsvContext1 mac;
	pspChnnlsvContext2 cipher;

	INFO_LOG(LOG_sceUtility, "EncryptData(mode=%d, *dataLen=%d, *alignedLen=%d)", mode, len, aligned);

	memset(&mac, 0, sizeof(mac));
	memset(&cipher, 0, sizeof(cipher));
	memset(hash, 0, 16);
	memset(data, 0, 0x10);

	/* Build the 0x10-byte IV and setup encryption */
	if (sceSdCipherInit(&cipher, mode, 1, data, key) < 0)
		return -1;
	if (sceSdMacInit(&mac, mode) < 0)
		return -2;
	if (sceSdMacUpdate(&mac, data, 0x10) < 0)
		return -3;
	if (sceSdCipherUpdate(&cipher, data + 0x10, aligned) < 0)
		return -4;

	/* Clear any extra bytes left from the previous steps */
	memset(data + 0x10 + len, 0, aligned - len);

	if (sceSdMacUpdate(&mac, data + 0x10, aligned) < 0)
		return -5;
	if (sceSdCipherFinal(&cipher) < 0)
		return -6;
	/* Build the file hash from this PSP */
	if (sceSdMacFinal(&mac, hash, key) < 0)
		return -7;
	return 0;
}

/* What is in the file is at data + 0x10 then, which is 0x10 less than size. size isn't changed if
 * it's too short. */
static int decrypt_data(int mode, u8 *data, int *size, const u8 *key, const u8 *expected_hash)
{
	const int aligned = ALIGN16(*size) - 0x10;
	pspChnnlsvContext1 mac;
	pspChnnlsvContext2 cipher;

	/* Need a 16-byte IV plus some data */
	if (aligned <= 0)
		return -1;
	*size -= 0x10;

	memset(&mac, 0, sizeof(mac));
	memset(&cipher, 0, sizeof(cipher));
	if (sceSdMacInit(&mac, mode) < 0)
		return -2;
	if (sceSdCipherInit(&cipher, mode, 2, data, key) < 0)
		return -3;
	if (sceSdMacUpdate(&mac, data, 0x10) < 0)
		return -4;
	if (sceSdMacUpdate(&mac, data + 0x10, aligned) < 0)
		return -5;
	if (sceSdCipherUpdate(&cipher, data + 0x10, aligned) < 0)
		return -6;
	if (sceSdCipherFinal(&cipher) < 0)
		return -7;

	if (expected_hash)
	{
		u8 hash[16];

		if (sceSdMacFinal(&mac, hash, key) < 0)
			return -7;
		if (memcmp(hash, expected_hash, sizeof(hash)) != 0)
			return -8;
	}
	return 0;
}

/* data has zeroes from len up to a multiple of 16. */
static int build_hash(u8 output[16], const u8 *data, int len, int mode)
{
	pspChnnlsvContext1 mac;

	memset(&mac, 0, sizeof(mac));
	memset(output, 0, 16);
	if (sceSdMacInit(&mac, mode) < 0)
		return -1;
	if (sceSdMacUpdate(&mac, data, ALIGN16(len)) < 0)
		return -2;
	/* Got here since Kirk CMD5 missing, return random value */
	if (sceSdMacFinal(&mac, output, NULL) < 0)
		memset(output, 0x1, 16);
	return 0;
}

/* params is the value of SAVEDATA_PARAMS in that file, which has zeroes up to a multiple of 16 after it. */
static void update_hash(u8 *sfo, int size, u8 *params, int mode)
{
	const int first  = mode & 4 ? 6 : mode & 2 ? 4 : 2;
	const int second = mode & 4 ? 5 : mode & 2 ? 3 : 0;
	u8 hash[16];

	memset(params, 0, 128);

	/* The 11D0 hash over the entire file, and a flag that it's there */
	if (build_hash(hash, sfo, size, first) < 0)
		return;
	memcpy(params + 0x20, hash, 16);
	params[0] |= 0x01;

	/* If new encryption mode, compute and insert the 1220 hash. */
	if (mode & 6)
	{
		/* Enable the hash bit first */
		params[0] |= (mode & 6) << 4;
		if (build_hash(hash, sfo, size, second) < 0)
			return;
		memcpy(params + 0x70, hash, 16);
	}

	/* Compute and insert the 11C0 hash. */
	if (build_hash(hash, sfo, size, 1) < 0)
		return;
	memcpy(params + 0x10, hash, 16);
}

/* Requests */

bool savedata_delete(const SceUtilitySavedataParam *param, const char *dir)
{
	char path[SAVE_PATH_SIZE];

	/* Sanity check, preventing full delete of savedata/ in MGS PW demo (!) */
	if (param->gameName[0] == '\0' && param->mode != SCE_UTILITY_SAVEDATA_TYPE_LISTALLDELETE)
	{
		ERROR_LOG(LOG_sceUtility, "Bad param with gameName empty - cannot delete save directory");
		return false;
	}
	if (dir[0] == '\0')
	{
		ERROR_LOG(LOG_sceUtility, "No save directory of %.13s to delete. Might already be deleted?", param->gameName);
		return false;
	}

	save_path(path, dir, NULL);
	if (!pspfs_exists(path))
		return false;
	savedata_forget_sfo();
	pspfs_remove_dir(path);
	return true;
}

/* Writes it, with its hashes for a PSP if mode isn't 0. It's forgotten then. */
static void write_sfo(const char *dir, param_sfo_t *sfo, int mode)
{
	char path[SAVE_PATH_SIZE];
	size_t size;
	u8 *data = sfo_write(sfo, &size);

	savedata_forget_sfo();
	if (!data)
		return;
	if (mode != 0)
	{
		const int params = sfo_find(data, size, "SAVEDATA_PARAMS");

		if (params >= 0)
			update_hash(data, (int)size, data + params, mode);
	}
	save_path(path, dir, SFO_FILENAME);
	pspfs_write_file(path, data, size);
	free(data);
}

/* The files of a PARAM.SFO to change, FILE_LIST_COUNT of them, and the size of what it had */
static sfo_file_t *borrow_files(const param_sfo_t *sfo, u32 *size)
{
	static sfo_file_t files[FILE_LIST_COUNT];
	const u8 *data = sfo_data(sfo, "SAVEDATA_FILE_LIST", size);

	*size = data ? MIN(*size, (u32)FILE_LIST_SIZE) : 0;
	memset(files, 0, sizeof(files));
	if (*size)
		memcpy(files, data, *size);
	return files;
}

int savedata_delete_file(const SceUtilitySavedataParam *param)
{
	char dir[SAVE_NAME_SIZE];
	char path[SAVE_PATH_SIZE];
	char file[FILE_NAME_SIZE];
	param_sfo_t *sfo;

	request_dir(dir, param);
	get_text(file, param->fileName, sizeof(param->fileName));

	save_path(path, dir, NULL);
	if (!pspfs_exists(path))
		return SCE_UTILITY_SAVEDATA_ERROR_RW_NO_DATA;
	save_path(path, dir, SFO_FILENAME);
	if (!pspfs_exists(path))
		return SCE_UTILITY_SAVEDATA_ERROR_RW_DATA_BROKEN;
	if (file[0] == '\0')
		return 0;
	save_path(path, dir, file);
	if (!pspfs_exists(path))
		return SCE_UTILITY_SAVEDATA_ERROR_RW_FILE_NOT_FOUND;
	if (dir[0] == '\0')
	{
		ERROR_LOG(LOG_sceUtility, "Bad subfolder, ignoring delete of %s", path);
		return 0;
	}

	savedata_forget_sfo();
	pspfs_remove(path);

	/* Update PARAM.SFO to remove the file, if it was in the list.
	 * Note: do not update values such as TITLE in this operation. */
	sfo = load_sfo(dir, false);
	if (sfo)
	{
		u32 size;
		sfo_file_t *files = borrow_files(sfo, &size);
		int i;

		for (i = 0; i < (int)(size / sizeof(*files)); i++)
		{
			if (strncmp(files[i].filename, file, sizeof(files[i].filename)) != 0)
				continue;
			memset(files[i].filename, 0, sizeof(files[i].filename));
			memset(files[i].hash, 0, sizeof(files[i].hash));
			sfo_set_data(sfo, "SAVEDATA_FILE_LIST", files, size, FILE_LIST_SIZE);
			write_sfo(dir, sfo, 0);
			break;
		}
	}
	return 0;
}

static bool size_fits(const PspUtilitySavedataFileData *file)
{
	if (IsValidAddress(file->buf) && file->bufSize < file->size)
	{
		ERROR_LOG(LOG_sceUtility, "Savedata subdata buffer overflow: %d / %d", file->size, file->bufSize);
		return false;
	}
	return true;
}

static void set_sfo_text(param_sfo_t *sfo, const char *key, const char *field, size_t size)
{
	sfo_set_text(sfo, key, field, strnlen(field, size), (int)size);
}

int savedata_save(SceUtilitySavedataParam *param, const char *save, bool secure)
{
	static const u8 zeroes[128];
	const bool has_data = IsValidAddress(param->dataBuf);
	char dir[SAVE_NAME_SIZE];
	char path[SAVE_PATH_SIZE];
	char file[FILE_NAME_SIZE];
	u8 hash[16];
	u8 *encrypted = NULL;
	u32 size      = param->dataSize;
	param_sfo_t *sfo;
	sfo_file_t *files;
	u32 files_size;
	bool sub_write, was_encrypted;
	int i;

	if (param->dataSize > param->dataBufSize)
	{
		ERROR_LOG(LOG_sceUtility, "Savedata buffer overflow: %d / %d", param->dataSize, param->dataBufSize);
		return SCE_UTILITY_SAVEDATA_ERROR_RW_BAD_PARAMS;
	}
	if (!size_fits(&param->icon0FileData) || !size_fits(&param->icon1FileData) || !size_fits(&param->pic1FileData) || !size_fits(&param->snd0FileData))
		return SCE_UTILITY_SAVEDATA_ERROR_RW_BAD_PARAMS;

	if (param->secureVersion > 3)
	{
		ERROR_LOG(LOG_sceUtility, "Savedata version requested on save: %d", param->secureVersion);
		return SCE_UTILITY_SAVEDATA_ERROR_SAVE_PARAM;
	}
	if (secure && misses_key(param))
	{
		ERROR_LOG(LOG_sceUtility, "Savedata version with missing key on save: %d", param->secureVersion);
		return SCE_UTILITY_SAVEDATA_ERROR_SAVE_PARAM;
	}
	if (param->secureVersion != 0)
		INFO_LOG(LOG_sceUtility, "Savedata version requested on save: %d", param->secureVersion);

	dir_name(dir, param, save);
	get_text(file, param->fileName, sizeof(param->fileName));
	if (dir[0] == '\0')
	{
		ERROR_LOG(LOG_sceUtility, "Savedata without a name");
		return SCE_UTILITY_SAVEDATA_ERROR_SAVE_PARAM;
	}
	save_path(path, dir, NULL);
	if (!pspfs_exists(path) && !pspfs_make_dir(path))
		osd_message(translate_error("Unable to write savedata, disk may be full"), "");

	if (size == 0)
		size = param->dataBufSize; /* fallback, should never use this */

	/* TODO: Is this the correct difference between MAKEDATA and MAKEDATASECURE? */
	memset(hash, 0, sizeof(hash));
	if (has_data && secure)
	{
		const int mode = crypt_mode(param);

		if (mode > 1 && !has_key(param))
			return SCE_UTILITY_SAVEDATA_ERROR_SAVE_PARAM;

		/* The IV goes in front of the data. */
		if (size <= g_MemorySize)
			encrypted = (u8 *)calloc(1, ALIGN16(size) + 0x10);
		if (encrypted)
			MemcpyFromGuestUnchecked(encrypted + 0x10, param->dataBuf, ClampValidSizeAt(param->dataBuf, size));
		if (!encrypted || encrypt_data(mode, encrypted, (int)size, hash, mode > 1 ? param->key : NULL) != 0)
		{
			osd_message(translate_error("Save encryption failed. This save won't work on real PSP"), "");
			ERROR_LOG(LOG_sceUtility, "Save encryption failed. This save won't work on real PSP");
			free(encrypted);
			encrypted = NULL;
		}
	}

	sfo           = load_sfo(dir, true);
	/* This was added in #18430, see below. */
	sub_write     = param->mode == SCE_UTILITY_SAVEDATA_TYPE_WRITEDATASECURE || param->mode == SCE_UTILITY_SAVEDATA_TYPE_WRITEDATA;
	was_encrypted = saved_crypt_mode(dir) != 0;

	/* NOTE! #18430 made this conditional on !sub_write, but this is not correct, as it causes #18687.
	 * So now we do a hacky trick and just check for a valid title before we proceed with updating it. */
	if (param->sfoParam.title[0] != '\0')
	{
		set_sfo_text(sfo, "TITLE", param->sfoParam.title, sizeof(param->sfoParam.title));
		set_sfo_text(sfo, "SAVEDATA_TITLE", param->sfoParam.savedataTitle, sizeof(param->sfoParam.savedataTitle));
		set_sfo_text(sfo, "SAVEDATA_DETAIL", param->sfoParam.detail, sizeof(param->sfoParam.detail));
		sfo_set_int(sfo, "PARENTAL_LEVEL", param->sfoParam.parentalLevel, 4);
		sfo_set_text(sfo, "CATEGORY", "MS", 2, 4);
		sfo_set_text(sfo, "SAVEDATA_DIRECTORY", dir, strlen(dir), 64);
	}

	/* Always write and update the file list. A hash that was already there stays. */
	files = borrow_files(sfo, &files_size);
	for (i = 0; secure && has_data && i < FILE_LIST_COUNT; i++)
	{
		if (files[i].filename[0] != '\0' && strncmp(files[i].filename, file, sizeof(files[i].filename)) != 0)
			continue;
		strlcpy(files[i].filename, file, sizeof(files[i].filename));
		memcpy(files[i].hash, hash, sizeof(hash));
		break;
	}
	sfo_set_data(sfo, "SAVEDATA_FILE_LIST", files, FILE_LIST_SIZE, FILE_LIST_SIZE);

	/* Zeroes are how a save that isn't encrypted is known. */
	sfo_set_data(sfo, "SAVEDATA_PARAMS", zeroes, sizeof(zeroes), sizeof(zeroes));
	write_sfo(dir, sfo, encrypted || (sub_write && was_encrypted) ? crypt_mode(param) : 0);

	/* Can launch save without save data in mode 13 */
	if (has_data)
	{
		bool written = true;

		if (encrypted)
			size += 0x10;
		save_path(path, dir, file);
		INFO_LOG(LOG_sceUtility, "Saving file with size %u in %s", size, path);

		put_text(param->saveName, save, sizeof(param->saveName));
		if (file[0] != '\0')
			written = encrypted ? pspfs_write_file(path, encrypted, size) : write_guest(path, param->dataBuf, size);
		free(encrypted);
		if (!written)
		{
			ERROR_LOG(LOG_sceUtility, "Error writing file %s", path);
			return SCE_UTILITY_SAVEDATA_ERROR_SAVE_MS_NOSPACE;
		}
	}

	save_extra(dir, ICON0_FILENAME, &param->icon0FileData, true);
	save_extra(dir, ICON1_FILENAME, &param->icon1FileData, false);
	save_extra(dir, PIC1_FILENAME, &param->pic1FileData, true);
	save_extra(dir, SND0_FILENAME, &param->snd0FileData, false);
	return 0;
}

/* Reads all of the file, which data has room for with zeroes up to a multiple of 16 after it, and decrypts it. */
static int decrypt_file(const SceUtilitySavedataParam *param, int handle, u8 *data, int *size, int mode, const u8 *hash)
{
	pspfs_seek(handle, 0, FILEMOVE_BEGIN);
	if (pspfs_read(handle, data, *size, NULL) != *size)
		return -9;
	memset(data + *size, 0, ALIGN16(*size) - *size);
	return decrypt_data(mode, data, size, mode > 1 ? param->key : NULL, hash);
}

/* False if it can't be decrypted. Then size can still be less than it was. */
static bool load_encrypted(const SceUtilitySavedataParam *param, int handle, int *size, int saved_mode, const u8 *hash, int *result)
{
	const int file_size = *size;
	const int detected  = crypt_mode(param);
	int mode            = detected;
	u8 *data            = (u8 *)malloc(ALIGN16(file_size));
	int error;

	*result = 0;
	if (!data)
		return false;

	if (mode != saved_mode)
	{
		mode = saved_mode;
		if (saved_mode == 1 && param->key[0] == 0)
		{
			/* Backwards compat for a bug we used to have. */
			WARN_LOG(LOG_sceUtility, "Savedata loading with hashmode %d instead of detected %d", saved_mode, detected);
		}
		else
		{
			WARN_LOG(LOG_sceUtility, "Savedata loading with detected hashmode %d instead of file's %d", detected, saved_mode);
			osd_message(translate_dialog("When you save, it will not work on outdated PSP Firmware anymore", NULL), "");
			osd_message(translate_dialog("Old savedata detected", NULL), "");
		}
	}

	error = decrypt_file(param, handle, data, size, mode, hash);
	/* Perhaps the file had the wrong mode.... */
	if (error != 0 && detected != mode)
	{
		*size = file_size;
		error = decrypt_file(param, handle, data, size, detected, hash);
	}
	/* TODO: Should return an error, but let's just try with a bad hash. */
	if (error != 0 && hash)
	{
		WARN_LOG(LOG_sceUtility, "Incorrect hash on save data, likely corrupt");
		*size = file_size;
		error = decrypt_file(param, handle, data, size, mode, NULL);
	}

	if (error == 0 && IsValidAddress(param->dataBuf))
	{
		if (*size < 0 || (u32)*size > param->dataBufSize || !IsValidRange(param->dataBuf, *size))
			*result = SCE_UTILITY_SAVEDATA_ERROR_LOAD_DATA_BROKEN;
		else
			MemcpyToGuestUnchecked(param->dataBuf, data + 0x10, *size);
	}
	free(data);
	return error == 0;
}

/* The save's own file */
static int load_data(SceUtilitySavedataParam *param, const char *save, const char *dir, bool secure)
{
	char path[SAVE_PATH_SIZE];
	char file[FILE_NAME_SIZE];
	int result = 0;
	bool done  = false;
	int handle, size, saved_mode;
	s64 end;

	if (param->secureVersion > 3)
	{
		ERROR_LOG(LOG_sceUtility, "Savedata version requested: %d", param->secureVersion);
		return SCE_UTILITY_SAVEDATA_ERROR_LOAD_PARAM;
	}
	if (secure && misses_key(param))
	{
		ERROR_LOG(LOG_sceUtility, "Savedata version with missing key: %d", param->secureVersion);
		return SCE_UTILITY_SAVEDATA_ERROR_LOAD_PARAM;
	}
	if (param->secureVersion != 0)
		WARN_LOG(LOG_sceUtility, "Savedata version requested: %d", param->secureVersion);

	/* Blank filename always means success, if secureVersion was correct. */
	get_text(file, param->fileName, sizeof(param->fileName));
	if (file[0] == '\0')
		return 0;

	save_path(path, dir, file);
	INFO_LOG(LOG_sceUtility, "Loading file with size %u in %s", param->dataBufSize, path);
	handle = pspfs_open(path, FILEACCESS_READ | FILEACCESS_PPSSPP_QUIET);
	end    = handle < 0 ? 0 : pspfs_seek(handle, 0, FILEMOVE_END);
	if (end <= 0 || end > 0x7FFFFFF0)
	{
		ERROR_LOG(LOG_sceUtility, "Error reading file %s", path);
		if (handle >= 0)
			pspfs_close(handle);
		return SCE_UTILITY_SAVEDATA_ERROR_LOAD_NO_DATA;
	}
	size = (int)end;

	put_text(param->saveName, save, sizeof(param->saveName));

	saved_mode = saved_crypt_mode(dir);
	if (saved_mode != 0 && secure)
	{
		int count;
		const sfo_file_t *files = secure_files(dir, &count);
		const sfo_file_t *entry = find_secure_file(files, count, file);

		if (crypt_mode(param) > 1 && !has_key(param))
		{
			pspfs_close(handle);
			return SCE_UTILITY_SAVEDATA_ERROR_LOAD_PARAM;
		}
		/* TODO: Should return SCE_UTILITY_SAVEDATA_ERROR_LOAD_DATA_BROKEN here if it isn't done. */
		done = load_encrypted(param, handle, &size, saved_mode, entry ? entry->hash : NULL, &result);
	}
	if (!done && IsValidAddress(param->dataBuf))
	{
		if (size < 0 || (u32)size > param->dataBufSize || !IsValidRange(param->dataBuf, size))
			result = SCE_UTILITY_SAVEDATA_ERROR_LOAD_DATA_BROKEN;
		else
		{
			PrepareVideoMemoryAccess(param->dataBuf, size);
			pspfs_seek(handle, 0, FILEMOVE_BEGIN);
			size = (int)pspfs_read(handle, GetPointerWriteUnchecked(param->dataBuf), size, NULL);
		}
	}
	pspfs_close(handle);

	if (result == 0)
		param->dataSize = (u32)size;
	return result;
}

int savedata_load(SceUtilitySavedataParam *param, const char *save, bool secure)
{
	const bool rw = param->mode == SCE_UTILITY_SAVEDATA_TYPE_READDATA || param->mode == SCE_UTILITY_SAVEDATA_TYPE_READDATASECURE;
	char dir[SAVE_NAME_SIZE];
	char path[SAVE_PATH_SIZE];
	char file[FILE_NAME_SIZE];
	const param_sfo_t *sfo;
	int result;

	dir_name(dir, param, save);
	save_path(path, dir, NULL);
	if (dir[0] == '\0' || !pspfs_exists(path))
		return rw ? SCE_UTILITY_SAVEDATA_ERROR_RW_NO_DATA : SCE_UTILITY_SAVEDATA_ERROR_LOAD_NO_DATA;
	get_text(file, param->fileName, sizeof(param->fileName));
	save_path(path, dir, file);
	if (file[0] != '\0' && !pspfs_exists(path))
		return rw ? SCE_UTILITY_SAVEDATA_ERROR_RW_FILE_NOT_FOUND : SCE_UTILITY_SAVEDATA_ERROR_LOAD_FILE_NOT_FOUND;

	/* If it wasn't zero, force to zero before loading and especially in case of error.
	 * This isn't reset if the path doesn't even exist. */
	param->dataSize = 0;
	result = load_data(param, save, dir, secure);
	if (result != 0)
		return result;

	sfo = load_sfo(dir, false);
	if (!sfo)
	{
		WARN_LOG(LOG_sceUtility, "Load: Failed to load the SFO of %s", dir);
		return rw ? SCE_UTILITY_SAVEDATA_ERROR_RW_DATA_BROKEN : SCE_UTILITY_SAVEDATA_ERROR_LOAD_DATA_BROKEN;
	}
	put_text(param->sfoParam.title, sfo_text(sfo, "TITLE"), sizeof(param->sfoParam.title));
	put_text(param->sfoParam.savedataTitle, sfo_text(sfo, "SAVEDATA_TITLE"), sizeof(param->sfoParam.savedataTitle));
	put_text(param->sfoParam.detail, sfo_text(sfo, "SAVEDATA_DETAIL"), sizeof(param->sfoParam.detail));
	param->sfoParam.parentalLevel = (u8)sfo_int(sfo, "PARENTAL_LEVEL");

	/* Don't know what it is, but PSP always respond this and this unlock some game */
	param->bind = 1021;

	/* Load other files, seems these are required by some games, e.g. Fushigi no Dungeon Fuurai no Shiren 4 Plus. */
	load_extra(dir, ICON0_FILENAME, &param->icon0FileData);
	load_extra(dir, ICON1_FILENAME, &param->icon1FileData);
	load_extra(dir, PIC1_FILENAME, &param->pic1FileData);
	load_extra(dir, SND0_FILENAME, &param->snd0FileData);
	return 0;
}

/* TODO: Merge with NiceSizeFormat? That one has a decimal though. */
static void space_text(text_t out, u64 size, bool round_up)
{
	static const char *const units[] = { "B", "KB", "MB", "GB", "TB" };
	int i;

	for (i = 0; i < (int)ARRAY_SIZE(units) - 1 && size >= 1024; i++)
		size = round_up ? (size + 1023) / 1024 : size / 1024;
	snprintf(out, sizeof(text_t), "%llu %s", (unsigned long long)size, units[i]);
}

/* What a file of that many bytes takes */
static int cluster_size(int size)
{
	return (size + MEMORY_STICK_SECTOR_SIZE - 1) / MEMORY_STICK_SECTOR_SIZE * MEMORY_STICK_SECTOR_SIZE;
}

/* The two sizes seem to be the same.
 * TODO: Maybe the second is rounded to the nearest 32KB?  Or something? */
static void set_used_size(SceUtilitySavedataUsedDataInfo *info, int size, const char *text)
{
	info->usedClusters  = size / MEMORY_STICK_SECTOR_SIZE;
	info->usedSpaceKB   = size / 0x400;
	info->usedSpace32KB = size / 0x400;
	put_text(info->usedSpaceStr, text, sizeof(info->usedSpaceStr));
	put_text(info->usedSpace32Str, text, sizeof(info->usedSpace32Str));
}

int savedata_get_sizes(SceUtilitySavedataParam *param)
{
	SceUtilitySavedataMsFreeInfo *ms_free = GUEST_PTR(SceUtilitySavedataMsFreeInfo, param->msFree);
	SceUtilitySavedataMsDataInfo *ms_data = GUEST_PTR(SceUtilitySavedataMsDataInfo, param->msData);
	SceUtilitySavedataUsedDataInfo *used  = GUEST_PTR(SceUtilitySavedataUsedDataInfo, param->utilityData);
	char dir[SAVE_NAME_SIZE];
	text_t text;
	int result = 0;

	if (ms_free)
	{
		u64 bytes;

		dir_name(dir, param, NULL);
		bytes = MemoryStick_FreeSpace(dir);
		ms_free->clusterSize  = MEMORY_STICK_SECTOR_SIZE;
		ms_free->freeClusters = (s32)(bytes / MEMORY_STICK_SECTOR_SIZE);
		ms_free->freeSpaceKB  = (s32)(bytes / 0x400);
		space_text(text, bytes, false);
		put_text(ms_free->freeSpaceStr, text, sizeof(ms_free->freeSpaceStr));
	}
	if (ms_data)
	{
		char save[SAVE_NAME_SIZE];
		char path[SAVE_PATH_SIZE];
		psp_dir_list_t files;

		/* TODO: How should <> be handled? */
		save_name(save, ms_data->saveName);
		get_text(dir, ms_data->gameName, sizeof(ms_data->gameName));
		strlcat(dir, save, sizeof(dir));
		save_path(path, dir, NULL);
		memset(&files, 0, sizeof(files));
		if (dir[0] != '\0' && pspfs_list(path, &files))
		{
			int clusters = 0;
			int i;

			for (i = 0; i < files.count; i++)
				clusters += (int)((files.entries[i].size + MEMORY_STICK_SECTOR_SIZE - 1) / MEMORY_STICK_SECTOR_SIZE);
			/* The usedSpaceKB value is definitely based on clusters, not bytes or even KB.
			 * Fieldrunners expects 736 KB, even though the files add up to ~600 KB. */
			space_text(text, clusters * MEMORY_STICK_SECTOR_SIZE, true);
			set_used_size(&ms_data->info, clusters * MEMORY_STICK_SECTOR_SIZE, text);
		}
		else
		{
			set_used_size(&ms_data->info, 0, "");
			result = SCE_UTILITY_SAVEDATA_ERROR_SIZES_NO_DATA;
		}
		psp_dir_list_free(&files);
	}
	if (used)
	{
		/* The directory record itself, and the SFO (is this always 1 sector?)
		 * TODO: Account for number of files / actual record size? */
		int size = cluster_size(1) + cluster_size(1);

		/* Add the size of the data itself (don't forget encryption overhead.)
		 * This is only added if a filename is specified. */
		if (param->fileName[0] != '\0')
			size += cluster_size(param->dataSize + 16);
		size += cluster_size(param->icon0FileData.size);
		size += cluster_size(param->icon1FileData.size);
		size += cluster_size(param->pic1FileData.size);
		size += cluster_size(param->snd0FileData.size);

		space_text(text, size, true);
		set_used_size(used, size, text);
		INFO_LOG(LOG_sceUtility, "GetSize: usedSpaceKB: %d (str: %s) (clusters: %d)", used->usedSpaceKB, text, used->usedClusters);
	}
	return result;
}

/* As a PSP does it for the name of a save: * is one character or more, ? is one. */
static bool name_matches(const char *name, const char *pattern)
{
	for (; *name && *pattern; name++, pattern++)
	{
		if (*pattern == '*')
		{
			if (!pattern[1])
				return true;
			while (*name++)
				if (name_matches(name, pattern + 1))
					return true;
			return false;
		}
		if (*pattern != '?' && *pattern != *name)
			return false;
	}
	return !*name && (!*pattern || !strcmp(pattern, "*"));
}

static void time_text(text_t out, const ScePspDateTime *t)
{
	snprintf(out, sizeof(text_t), "%04d-%02d-%02d %02d:%02d:%02d", t->year, t->month, t->day, t->hour, t->minute, t->second);
}

static void log_entry(const char *what, const char *name, int size, int mode, const ScePspDateTime *created, const ScePspDateTime *accessed, const ScePspDateTime *modified)
{
	text_t ctime, atime, mtime;

	time_text(ctime, created);
	time_text(atime, accessed);
	time_text(mtime, modified);
	NOTICE_LOG(LOG_sceUtility, "%s %.*s: mode %08x, ctime: %s, atime: %s, mtime: %s", what, size, name, mode, ctime, atime, mtime);
}

static void convert_times(ScePspDateTime *created, ScePspDateTime *accessed, ScePspDateTime *modified, const PSPFileInfo *info, bool hide_created)
{
	struct tm none;

	memset(&none, 0, sizeof(none));
	ConvertTmToPspDateTime(created, hide_created ? &none : &info->ctime, info->ctimeUs);
	ConvertTmToPspDateTime(accessed, &info->atime, info->atimeUs);
	ConvertTmToPspDateTime(modified, &info->mtime, info->mtimeUs);
}

void savedata_get_list(const SceUtilitySavedataParam *param)
{
	SceUtilitySavedataIdListInfo *info = GUEST_PTR(SceUtilitySavedataIdListInfo, param->idList);
	char pattern[SAVE_NAME_SIZE];
	psp_dir_list_t saves;
	size_t game_len;
	u32 max_count, count = 0;
	bool log;
	int i;

	if (!info)
		return;
	max_count = info->maxCount;
	game_len  = strnlen(param->gameName, sizeof(param->gameName));
	log       = GENERIC_LOG_ENABLED(LOG_sceUtility, INFO_LEVEL);

	/* TODO: Here we can filter by prefix - only the savename in param is likely to be a regex. */
	pspfs_list(SAVE_ROOT, &saves);
	request_dir(pattern, param);
	for (i = 0; i < saves.count && count < max_count; i++)
	{
		const PSPFileInfo *save = &saves.entries[i];
		SceUtilitySavedataIdListEntry *entry;
		char path[SAVE_PATH_SIZE];
		PSPFileInfo sfo;
		bool has_sfo;

		if (!name_matches(save->name, pattern))
			continue;
		entry = GUEST_PTR(SceUtilitySavedataIdListEntry, info->entries + count * sizeof(*entry));
		if (!entry)
			break;
		count++;

		/* There is no file name here, so use sfo files to set the date. */
		save_path(path, save->name, SFO_FILENAME);
		has_sfo        = pspfs_info(path, &sfo);
		entry->st_mode = 0x11FF;
		convert_times(&entry->st_ctime, &entry->st_atime, &entry->st_mtime, has_sfo ? &sfo : save, has_sfo && psp_compat_flags()->FileCreatedTimeHack);
		/* folder name without gamename (max 20 u8) */
		put_text(entry->name, save->name + MIN(game_len, strlen(save->name)), sizeof(entry->name));
		if (log)
			log_entry("LIST", entry->name, sizeof(entry->name), entry->st_mode, &entry->st_ctime, &entry->st_atime, &entry->st_mtime);
	}
	psp_dir_list_free(&saves);
	info->resultCount = count;
	INFO_LOG(LOG_sceUtility, "LIST (searchstring=%s): %d files (max: %d)", pattern, count, max_count);
}

/* The next free entry of one of the lists, or NULL */
static SceUtilitySavedataFileListEntry *next_entry(u32 entries, u32 *count, u32 max_count)
{
	SceUtilitySavedataFileListEntry *entry = NULL;

	if (IsValidAddress(entries) && *count < max_count)
		entry = GUEST_PTR(SceUtilitySavedataFileListEntry, entries + *count * sizeof(*entry));
	if (entry)
		(*count)++;
	return entry;
}

int savedata_get_files(SceUtilitySavedataParam *param, u32 request, const char *save)
{
	SceUtilitySavedataFileListInfo *info = GUEST_PTR(SceUtilitySavedataFileListInfo, param->fileList);
	char dir[SAVE_NAME_SIZE];
	char path[SAVE_PATH_SIZE];
	const sfo_file_t *secure;
	psp_dir_list_t files;
	int num_secure, i;
	bool encrypted;

	if (!info)
	{
		ERROR_LOG(LOG_sceUtility, "GetFilesList: bad fileList address %08x", param->fileList);
		/* Should crash. */
		return -1;
	}
	if (IsValidAddress(info->secureEntries) && info->maxSecureEntries > 99)
	{
		ERROR_LOG(LOG_sceUtility, "GetFilesList: too many secure entries, %d", info->maxSecureEntries);
		return SCE_UTILITY_SAVEDATA_ERROR_RW_BAD_PARAMS;
	}
	if (IsValidAddress(info->normalEntries) && info->maxNormalEntries > 8192)
	{
		ERROR_LOG(LOG_sceUtility, "GetFilesList: too many normal entries, %d", info->maxNormalEntries);
		return SCE_UTILITY_SAVEDATA_ERROR_RW_BAD_PARAMS;
	}
	if (sceKernelGetCompiledSdkVersion() >= 0x02060000 && IsValidAddress(info->systemEntries) && info->maxSystemEntries > 5)
	{
		ERROR_LOG(LOG_sceUtility, "GetFilesList: too many system entries, %d", info->maxSystemEntries);
		return SCE_UTILITY_SAVEDATA_ERROR_RW_BAD_PARAMS;
	}

	request_dir(dir, param);
	save_path(path, dir, NULL);
	if (!pspfs_list(path, &files))
	{
		DEBUG_LOG(LOG_sceUtility, "GetFilesList: directory %s does not exist", path);
		psp_dir_list_free(&files);
		return SCE_UTILITY_SAVEDATA_ERROR_RW_NO_DATA;
	}

	/* Even if there are no files, initialize to 0. */
	info->resultNumSecureEntries = 0;
	info->resultNumNormalEntries = 0;
	info->resultNumSystemEntries = 0;

	/* We need PARAM.SFO's SAVEDATA_FILE_LIST to determine which entries are secure. */
	if (!find_file(&files, SFO_FILENAME))
	{
		psp_dir_list_free(&files);
		return SCE_UTILITY_SAVEDATA_ERROR_RW_DATA_BROKEN;
	}

	/* TODO: Does this always happen?
	 * Don't know what it is, but PSP always respond this.
	 * This should be set around the same time as the file data.  This runs on a thread, so set immediately. */
	param->bind = 1021;
	WriteUnchecked_U32(1021, request + offsetof(SceUtilitySavedataParam, bind));

	{
		char crypt_dir[SAVE_NAME_SIZE];

		dir_name(crypt_dir, param, save);
		encrypted = saved_crypt_mode(crypt_dir) != 0;
	}
	secure = secure_files(dir, &num_secure);

	/* Does not list directories, nor recurse into them, and ignores files not ALL UPPERCASE. */
	for (i = 0; i < files.count; i++)
	{
		const PSPFileInfo *file = &files.entries[i];
		SceUtilitySavedataFileListEntry *entry;
		int extra = 0;

		if (file->type == FILETYPE_DIRECTORY)
			continue;
		/* TODO: What are the exact rules?  It definitely skips lowercase, and allows FILE or FILE.EXT. */
		if (strpbrk(file->name, "abcdefghijklmnopqrstuvwxyz"))
		{
			DEBUG_LOG(LOG_sceUtility, "GetFilesList: skipping file %s with lowercase", file->name);
			continue;
		}

		if (!strcmp(file->name, ICON0_FILENAME) || !strcmp(file->name, ICON1_FILENAME) || !strcmp(file->name, PIC1_FILENAME)
			|| !strcmp(file->name, SND0_FILENAME) || !strcmp(file->name, SFO_FILENAME))
			entry = next_entry(info->systemEntries, &info->resultNumSystemEntries, info->maxSystemEntries);
		else if (strlen(file->name) < FILE_NAME_SIZE && find_secure_file(secure, num_secure, file->name))
		{
			entry = next_entry(info->secureEntries, &info->resultNumSecureEntries, info->maxSecureEntries);
			/* Secure files are slightly bigger. */
			extra = encrypted ? 0x10 : 0;
		}
		else
			entry = next_entry(info->normalEntries, &info->resultNumNormalEntries, info->maxNormalEntries);
		/* Out of space for this file in the list. */
		if (!entry)
			continue;

		entry->st_mode = 0x21FF;
		entry->st_size = file->size - extra;
		convert_times(&entry->st_ctime, &entry->st_atime, &entry->st_mtime, file, psp_compat_flags()->FileCreatedTimeHack);
		/* TODO: Probably actually 13 + 3 pad... */
		put_text(entry->name, file->name, sizeof(entry->name));
		entry->name[15] = '\0';
		if (GENERIC_LOG_ENABLED(LOG_sceUtility, INFO_LEVEL))
			log_entry("FILES", entry->name, sizeof(entry->name), entry->st_mode, &entry->st_ctime, &entry->st_atime, &entry->st_mtime);
	}
	psp_dir_list_free(&files);
	INFO_LOG(LOG_sceUtility, "FILES: %d files listed (+ %d system, %d secure)", info->resultNumNormalEntries, info->resultNumSystemEntries, info->resultNumSecureEntries);
	return 0;
}

/* Of files that a game wants to write: how much that is, and how much of it there is already */
static void add_sizes(const psp_dir_list_t *files, u32 address, s32 count, u32 extra, s64 *write, s64 *overwrite)
{
	s32 i;

	for (i = 0; i < count; i++)
	{
		const PspUtilitySavedataSizeEntry *entry = GUEST_PTR(PspUtilitySavedataSizeEntry, address + i * sizeof(*entry));
		int j;

		if (!entry)
			break;
		*write += entry->size + extra;
		for (j = 0; j < files->count; j++)
		{
			if (field_is(entry->name, sizeof(entry->name), files->entries[j].name))
			{
				*overwrite += files->entries[j].size;
				break;
			}
		}
	}
}

bool savedata_get_size(const SceUtilitySavedataParam *param)
{
	PspUtilitySavedataSizeInfo *info = GUEST_PTR(PspUtilitySavedataSizeInfo, param->sizeInfo);
	char name[SAVE_NAME_SIZE];
	char path[SAVE_PATH_SIZE];
	psp_dir_list_t files;
	text_t text;
	s64 write = 0, overwrite = 0, free_bytes;
	bool exists;

	if (!info)
		return false;

	request_dir(name, param);
	save_path(path, name, NULL);
	exists = pspfs_list(path, &files);
	dir_name(name, param, NULL);
	free_bytes = (s64)MemoryStick_FreeSpace(name);

	add_sizes(&files, info->normalEntries, info->numNormalEntries, 0, &write, &overwrite);
	add_sizes(&files, info->secureEntries, info->numSecureEntries, 0x10, &write, &overwrite);
	psp_dir_list_free(&files);

	/* TODO: Is this after the specified files?  Probably before? */
	info->sectorSize  = MEMORY_STICK_SECTOR_SIZE;
	info->freeSectors = (s32)(free_bytes / MEMORY_STICK_SECTOR_SIZE);
	info->freeKB      = (s32)(free_bytes / 1024);
	space_text(text, free_bytes, false);
	strlcpy(info->freeString, text, sizeof(info->freeString));

	if (write - overwrite < free_bytes)
	{
		/* The strings are left alone when nothing is needed (tests/utility/savedata/getsize). */
		info->neededKB    = 0;
		info->overwriteKB = 0;
	}
	else
	{
		/* What is missing to save it as new data, and what is to overwrite it. */
		const s64 needed           = write - free_bytes;
		const s64 needed_overwrite = needed - overwrite;

		info->neededKB = (s32)((needed + 1023) / 1024);
		space_text(text, needed, true);
		strlcpy(info->neededString, text, sizeof(info->neededString));
		info->overwriteKB = (s32)((needed_overwrite + 1023) / 1024);
		space_text(text, needed_overwrite, true);
		strlcpy(info->overwriteString, text, sizeof(info->overwriteString));
	}

	INFO_LOG(LOG_sceUtility, "GETSIZE: SectorSize: %d FreeSectors: %d FreeKB: %d neededKb: %d overwriteKb: %d",
		info->sectorSize, info->freeSectors, info->freeKB, info->neededKB, info->overwriteKB);
	return exists;
}

/* The list */

static void clear_list(void)
{
	int i;

	for (i = 0; i < list.count; i++)
	{
		if (list.entries[i].texture != list.new_icon)
			ppge_image_free(list.entries[i].texture);
		list.entries[i].texture = NULL;
	}
	list.count = 0;
	ppge_image_free(list.new_icon);
	list.new_icon     = NULL;
	list.has_new_icon = false;
	list.made         = false;
}

/* Empty ones. The memory is kept for the next list. */
static bool make_empty(save_info_t **entries, int *capacity, int count)
{
	if (count > *capacity)
	{
		save_info_t *more = (save_info_t *)malloc(count * sizeof(*more));

		if (!more)
			return false;
		free(*entries);
		*entries  = more;
		*capacity = count;
	}
	if (count > 0)
		memset(*entries, 0, count * sizeof(**entries));
	return true;
}

static bool set_count(int count)
{
	if (!make_empty(&list.entries, &list.capacity, count))
		return false;
	list.count = count;
	return true;
}

/* A save's directory, with the size of what is in it, and the time that it was saved. False if there is none. */
static bool find_save(const char *dir, PSPFileInfo *info)
{
	char path[SAVE_PATH_SIZE];
	psp_dir_list_t files;
	bool first = true;
	int i;

	save_path(path, dir, NULL);
	if (!pspfs_info(path, info))
		return false;

	pspfs_list(path, &files);
	for (i = 0; i < files.count; i++)
	{
		const PSPFileInfo *file = &files.entries[i];

		if (file->type == FILETYPE_DIRECTORY)
			continue;
		/* Use PARAM.SFO to determine save date, like the savedata manager does, or else the first file. */
		if (first || !strcmp(file->name, SFO_FILENAME))
		{
			info->mtime = file->mtime;
			first       = false;
		}
		info->size += file->size;
	}
	psp_dir_list_free(&files);
	return true;
}

/* The next one of the list. name is what the game calls it. */
static void add_save(const PSPFileInfo *info, const char *name, const char *dir)
{
	save_info_t *save = &list.entries[list.shown];
	const param_sfo_t *sfo;

	save->size       = info->size;
	save->modif_time = info->mtime;
	save->idx        = list.shown++;
	strlcpy(save->name, name, sizeof(save->name));
	strlcpy(save->dir, dir, sizeof(save->dir));

	/* TODO : If icon0 don't exist, need to use icon1 which is a moving icon. Also play sound */
	if (!list.no_icons)
	{
		char path[SAVE_PATH_SIZE];

		save_path(path, dir, ICON0_FILENAME);
		save->texture = ppge_image_from_file(path);
	}

	sfo = load_sfo(dir, false);
	if (sfo)
	{
		strlcpy(save->title, sfo_text(sfo, "TITLE"), sizeof(save->title));
		strlcpy(save->saveTitle, sfo_text(sfo, "SAVEDATA_TITLE"), sizeof(save->saveTitle));
		strlcpy(save->saveDetail, sfo_text(sfo, "SAVEDATA_DETAIL"), sizeof(save->saveDetail));
	}
	else
	{
		save->broken = true;
		strlcpy(save->title, dir, sizeof(save->title));
	}
}

/* One that isn't there yet, whose icon the game may have */
static void set_new_save(save_info_t *save, const char *name)
{
	const SceUtilitySavedataParam *param       = list.request;
	const PspUtilitySavedataFileData *new_data = GUEST_PTR(PspUtilitySavedataFileData, param->newData);

	strlcpy(save->name, name, sizeof(save->name));
	if (new_data && IsValidAddress(new_data->buf))
	{
		if (!list.has_new_icon && IsValidRange(new_data->buf, new_data->size))
			list.new_icon = ppge_image_from_memory(new_data->buf, new_data->size);
		list.has_new_icon = true;
		save->texture     = list.new_icon;
	}
	else if (param->mode == SCE_UTILITY_SAVEDATA_TYPE_SAVE && IsValidAddress(param->icon0FileData.buf))
		save->texture = ppge_image_from_memory(param->icon0FileData.buf, param->icon0FileData.size);
}

static bool is_listed(const char *name)
{
	int i;

	for (i = 0; i < list.shown; i++)
		if (!strcmp(list.entries[i].name, name))
			return true;
	return false;
}

static void list_all(void)
{
	psp_dir_list_t saves;
	int i;

	list.shown = 0;
	pspfs_list(SAVE_ROOT, &saves);
	if (set_count(saves.count))
	{
		for (i = 0; i < saves.count; i++)
		{
			const PSPFileInfo *save = &saves.entries[i];
			PSPFileInfo info;

			if (save->type != FILETYPE_DIRECTORY || is_dots(save->name))
				continue;
			find_save(save->name, &info);
			add_save(&info, "", save->name);
		}
	}
	psp_dir_list_free(&saves);
}

/* How many names there are up to an empty one, or below 0 if one can't be a name: it becomes a part of a path
 * on the host. */
static int count_names(u32 address)
{
	const char *name;
	int count = 0;

	while ((name = GUEST_PTR(const char, address)) != NULL && *name && IsValidRange(address, sizeof(SceUtilitySavedataSaveName)))
	{
		const size_t len = strnlen(name, sizeof(SceUtilitySavedataSaveName));

		if (path_has_separator(name, len))
		{
			ERROR_LOG(LOG_sceUtility, "SavedataParam: invalid saveName in list: %.*s", (int)len, name);
			return -1;
		}
		address += sizeof(SceUtilitySavedataSaveName);
		count++;
	}
	return count;
}

static void list_names(const SceUtilitySavedataParam *param, int count, bool with_new)
{
	const size_t game_len = strnlen(param->gameName, sizeof(param->gameName));
	psp_dir_list_t saves;
	int i, j;

	list.shown = 0;
	if (!set_count(count))
		return;

	/* TODO: Filter away non-directories directly? */
	pspfs_list(SAVE_ROOT, &saves);
	for (i = 0; i < count; i++)
	{
		char name[SAVE_NAME_SIZE];
		char dir[SAVE_NAME_SIZE];
		PSPFileInfo info;

		get_text(name, (const char *)GetPointerUnchecked(param->saveNameList + i * sizeof(SceUtilitySavedataSaveName)), sizeof(SceUtilitySavedataSaveName));

		/* "<>" means saveName can be anything...
		 * TODO: Maybe we need a way to reorder the files? */
		if (!strcmp(name, "<>"))
		{
			for (j = 0; j < saves.count; j++)
			{
				const PSPFileInfo *save = &saves.entries[j];

				if (strncmp(save->name, param->gameName, game_len) || is_listed(save->name + game_len))
					continue;
				add_save(save, save->name + game_len, save->name);
				break;
			}
			continue;
		}

		/* Check if it is in the listing before processing.
		 * This is hopefully faster than doing file I/O. */
		dir_name(dir, param, name);
		if (find_file(&saves, dir) && find_save(dir, &info))
		{
			add_save(&info, name, dir);
			INFO_LOG(LOG_sceUtility, "Save data exists: %s = %s", name, dir);
		}
		else if (with_new)
		{
			set_new_save(&list.entries[list.shown++], name);
			DEBUG_LOG(LOG_sceUtility, "Listing missing save data: %s = %s", name, dir);
		}
		else
			INFO_LOG(LOG_sceUtility, "Save data not found: %s = %s", name, dir);
	}
	psp_dir_list_free(&saves);
}

/* A number for all that the list is made of but the files. */
static u64 hash_request(const SceUtilitySavedataParam *param)
{
	struct
	{
		u64 names;
		u32 new_data[2];
		u32 icon[2];
		s32 mode;
		s32 count;
		s32 no_icons;
		char game[sizeof(param->gameName)];
		SceUtilitySavedataSaveName save;
	} key;
	const PspUtilitySavedataFileData *new_data = GUEST_PTR(PspUtilitySavedataFileData, param->newData);

	memset(&key, 0, sizeof(key));
	key.mode     = (s32)param->mode;
	key.no_icons = list.no_icons;
	key.icon[0]  = param->icon0FileData.buf;
	key.icon[1]  = param->icon0FileData.size;
	memcpy(key.game, param->gameName, sizeof(key.game));
	memcpy(key.save, param->saveName, sizeof(key.save));
	if (new_data)
	{
		key.new_data[0] = new_data->buf;
		key.new_data[1] = new_data->size;
	}
	if (savelist_is_multiple(param) && IsValidRange(param->saveNameList, sizeof(SceUtilitySavedataSaveName)))
	{
		key.count = count_names(param->saveNameList);
		if (key.count > 0)
			key.names = xxh3_64(GetPointerUnchecked(param->saveNameList), key.count * sizeof(SceUtilitySavedataSaveName), 0);
	}
	return xxh3_64(&key, sizeof(key), 0);
}

static int make_list(SceUtilitySavedataParam *param);

int savelist_set_request(SceUtilitySavedataParam *param)
{
	const int result = make_list(param);

	if (param)
	{
		list.made     = true;
		list.made_for = hash_request(param);
		list.made_at  = MemoryStick_WriteGeneration();
	}
	return result;
}

static int make_list(SceUtilitySavedataParam *param)
{
	char name[SAVE_NAME_SIZE];
	char dir[SAVE_NAME_SIZE];
	PSPFileInfo info;
	bool with_new;

	clear_list();
	list.request = param;
	if (!param)
		return 0;

	dir_name(dir, param, NULL);
	if (dir[0] != '\0')
		MemoryStick_NotifyGameName(dir);

	if (param->mode == SCE_UTILITY_SAVEDATA_TYPE_LISTALLDELETE)
	{
		list_all();
		return 0;
	}

	with_new = param->mode != SCE_UTILITY_SAVEDATA_TYPE_LISTLOAD && param->mode != SCE_UTILITY_SAVEDATA_TYPE_LISTDELETE;
	if (savelist_is_multiple(param) && IsValidRange(param->saveNameList, sizeof(SceUtilitySavedataSaveName)))
	{
		const int count = count_names(param->saveNameList);

		if (count < 0)
			return SCE_ERROR_UTILITY_INVALID_PARAM_SIZE;
		if (count > 0)
		{
			list_names(param, count, with_new);
			return 0;
		}
	}

	list.shown = 0;
	if (!set_count(1))
		return 0;
	save_name(name, param->saveName);
	dir_name(dir, param, name);
	if (find_save(dir, &info))
	{
		add_save(&info, name, dir);
		INFO_LOG(LOG_sceUtility, "Save data exists: %s = %s", name, dir);
	}
	else if (with_new)
	{
		set_new_save(&list.entries[0], name);
		DEBUG_LOG(LOG_sceUtility, "Listing missing save data: %s = %s", name, dir);
	}
	else
		INFO_LOG(LOG_sceUtility, "Save data not found: %s = %s", name, dir);
	return 0;
}

SceUtilitySavedataParam *savelist_request(void)
{
	return list.request;
}

void savelist_set_icons(bool icons)
{
	list.no_icons = !icons;
}

bool savelist_is_multiple(const SceUtilitySavedataParam *param)
{
	switch (param->mode)
	{
		case SCE_UTILITY_SAVEDATA_TYPE_LOAD:
		case SCE_UTILITY_SAVEDATA_TYPE_AUTOLOAD:
		case SCE_UTILITY_SAVEDATA_TYPE_SAVE:
		case SCE_UTILITY_SAVEDATA_TYPE_AUTOSAVE:
		case SCE_UTILITY_SAVEDATA_TYPE_MAKEDATASECURE:
		case SCE_UTILITY_SAVEDATA_TYPE_MAKEDATA:
		case SCE_UTILITY_SAVEDATA_TYPE_READDATASECURE:
		case SCE_UTILITY_SAVEDATA_TYPE_READDATA:
		case SCE_UTILITY_SAVEDATA_TYPE_WRITEDATASECURE:
		case SCE_UTILITY_SAVEDATA_TYPE_WRITEDATA:
		case SCE_UTILITY_SAVEDATA_TYPE_AUTODELETE:
		case SCE_UTILITY_SAVEDATA_TYPE_DELETE:
		case SCE_UTILITY_SAVEDATA_TYPE_ERASESECURE:
		case SCE_UTILITY_SAVEDATA_TYPE_ERASE:
		case SCE_UTILITY_SAVEDATA_TYPE_DELETEDATA:
			return false;
		default:
			return true;
	}
}

int savelist_count(void)
{
	return list.shown;
}

const save_info_t *savelist_get(int i)
{
	static const save_info_t none;

	return i >= 0 && i < list.count ? &list.entries[i] : &none;
}

/* The first or the last that is empty, or isn't. The first of all if there is none. */
static int find_empty(bool empty, bool last)
{
	int i;

	for (i = 0; i < list.shown; i++)
	{
		const int at = last ? list.shown - 1 - i : i;

		if ((list.entries[at].size == 0) == empty)
			return at;
	}
	return 0;
}

static int find_time(bool latest)
{
	int found       = -1;
	time_t found_at = 0;
	int i;

	for (i = 0; i < list.shown; i++)
	{
		struct tm t = list.entries[i].modif_time;
		time_t at;

		if (list.entries[i].size == 0)
			continue;
		at = mktime(&t);
		if (found < 0 || (latest ? at > found_at : at < found_at))
		{
			found    = i;
			found_at = at;
		}
	}
	return MAX(found, 0);
}

int savelist_focus(void)
{
	char name[SAVE_NAME_SIZE];
	int i;

	switch (list.request->focus)
	{
		case SCE_UTILITY_SAVEDATA_FOCUS_NAME:
			/* TODO: saveName may contain wildcards */
			save_name(name, list.request->saveName);
			for (i = 0; i < list.shown; i++)
				if (!strcmp(list.entries[i].name, name))
					return i;
			return 0;
		case SCE_UTILITY_SAVEDATA_FOCUS_FIRSTLIST:
			return 0;
		case SCE_UTILITY_SAVEDATA_FOCUS_LASTLIST:
			return MAX(list.shown - 1, 0);
		case SCE_UTILITY_SAVEDATA_FOCUS_LATEST:
			return find_time(true);
		case SCE_UTILITY_SAVEDATA_FOCUS_OLDEST:
			return find_time(false);
		case SCE_UTILITY_SAVEDATA_FOCUS_FIRSTDATA:
			return find_empty(false, false);
		case SCE_UTILITY_SAVEDATA_FOCUS_LASTDATA:
			return find_empty(false, true);
		case SCE_UTILITY_SAVEDATA_FOCUS_FIRSTEMPTY:
			return find_empty(true, false);
		case SCE_UTILITY_SAVEDATA_FOCUS_LASTEMPTY:
			return find_empty(true, true);
		default:
			WARN_LOG(LOG_sceUtility, "Unknown save list focus option: %d", list.request->focus);
			return 0;
	}
}

int savelist_selected(void)
{
	/* The slot # of the same save on LOAD/SAVE lists can dismatch so this isn't right anyhow */
	return list.selected < list.shown ? list.selected : 0;
}

void savelist_select(int i)
{
	list.selected = i;
}

void savelist_name(char out[SAVE_NAME_SIZE], int i)
{
	if (i >= 0 && list.shown > 0)
		strlcpy(out, savelist_get(i)->name, SAVE_NAME_SIZE);
	else
		save_name(out, list.request->saveName);
}

/* The guest's memory that they were in isn't theirs anymore: a state was loaded, or another game. */
static void forget_icons(void)
{
	int i;

	for (i = 0; i < list.count; i++)
		if (list.entries[i].texture)
			ppge_image_forget(list.entries[i].texture);
	if (list.new_icon)
		ppge_image_forget(list.new_icon);
}

void savelist_reset(void)
{
	forget_icons();
	clear_list();
	free(list.entries);
	free(list.loaded);
	memset(&list, 0, sizeof(list));
}

static void entry_do_state(PointerWrap *p, save_info_t *save)
{
	const int version = state_section(p, "SaveFileInfo", 1, 2);
	bool has_texture  = save->texture != NULL;

	if (!version)
		return;
	STATE_DO(p, save->size);
	state_string(p, save->name, sizeof(save->name));
	STATE_DO(p, save->idx);
	STATE_DO(p, save->title);
	STATE_DO(p, save->saveTitle);
	STATE_DO(p, save->saveDetail);
	state_time(p, &save->modif_time);

	if (version == 1)
	{
		u32 texture = 0;
		int size[2] = { 0, 0 };

		STATE_DO(p, texture);
		STATE_DO(p, size);
		if (texture != 0)
			save->texture = ppge_image_from_file("");
		if (save->texture)
		{
			save->texture->texture = texture;
			save->texture->width   = size[0];
			save->texture->height  = size[1];
		}
	}
	else
	{
		STATE_DO(p, has_texture);
		if (has_texture && state_loading(p))
			save->texture = ppge_image_from_file("");
		if (has_texture && save->texture)
			ppge_image_do_state(p, save->texture);
	}
	state_section_end(p, "SaveFileInfo");
}

static void drop_loaded(void)
{
	int i, j;

	for (i = 0; i < list.loaded_count; i++)
	{
		ppge_image_t *image = list.loaded[i].texture;

		if (!image)
			continue;
		/* Those of saves that aren't there yet have the same one. */
		for (j = i + 1; j < list.loaded_count && image->texture; j++)
			if (list.loaded[j].texture && list.loaded[j].texture->texture == image->texture)
				list.loaded[j].texture->texture = 0;
		ppge_image_free(image);
	}
	list.loaded_count = 0;
}

/* With the textures that the state has for them. */
static void resume_icons(void)
{
	int i;

	for (i = 0; i < list.count; i++)
	{
		ppge_image_t *image = list.entries[i].texture;
		bool failed;

		if (!image)
			continue;
		/* A file that is no picture still isn't one. */
		failed = image->load_failed && image->path[0];
		ppge_image_forget(image);
		image->load_failed = failed;
	}
	for (i = 0; i < list.count && i < list.loaded_count; i++)
		if (list.entries[i].texture && list.loaded[i].texture)
			ppge_image_resume(list.entries[i].texture, list.loaded[i].texture);
}

void savelist_loaded(SceUtilitySavedataParam *param)
{
	if (param && list.made && list.request == param && list.made_at == MemoryStick_WriteGeneration() && list.made_for == hash_request(param))
		resume_icons();
	else
	{
		forget_icons();
		clear_list();
		if (param)
			savelist_set_request(param);
		else
		{
			list.request = NULL;
			list.shown   = 0;
		}
	}
	drop_loaded();
}

void savelist_do_state(PointerWrap *p)
{
	const int version = state_section(p, "SavedataParam", 1, 2);
	const int shown   = list.shown;
	int count, i;

	if (!version)
		return;

	/* The request is the dialog's. Those there are stay until it is known, as they may be the same. */
	count = list.count;
	STATE_DO(p, list.selected);
	STATE_DO(p, count);
	STATE_DO(p, list.shown);
	if (state_loading(p))
	{
		const size_t least = sizeof(list.entries[0].title) + sizeof(list.entries[0].saveTitle) + sizeof(list.entries[0].saveDetail);

		/* What a load that failed left, whose textures were in another memory. */
		for (i = 0; i < list.loaded_count; i++)
			if (list.loaded[i].texture)
				ppge_image_forget(list.loaded[i].texture);
		drop_loaded();
		if (count < 0 || (size_t)count > state_remaining(p) / least || !make_empty(&list.loaded, &list.loaded_capacity, count))
		{
			list.shown = shown;
			state_fail(p);
			return;
		}
		list.loaded_count = count;
		list.shown        = shown;
	}
	for (i = 0; i < count; i++)
		entry_do_state(p, state_loading(p) ? &list.loaded[i] : &list.entries[i]);

	if (version >= 2)
		STATE_DO(p, list.no_icons);
	else
		list.no_icons = false;
	state_section_end(p, "SavedataParam");
}
