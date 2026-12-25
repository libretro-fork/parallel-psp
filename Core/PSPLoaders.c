/* Copyright (C) 2012 PPSSPP Project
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <streams/file_stream.h>

#include "Common/Data/Text/Translate.h"
#include "Common/File/HostFile.h"
#include "Common/LogC.h"
#include "Common/System/OSD.h"
#include "Core/ConfigC.h"
#include "Core/ELF/PBPReader.h"
#include "Core/FileSystems/BlobFileSystem.h"
#include "Core/FileSystems/DirectoryFileSystem.h"
#include "Core/FileSystems/ISOFileSystem.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/FileSystems/VirtualDiscFileSystem.h"
#include "Core/HDRemaster.h"
#include "Core/HLE/KernelC.h"
#include "Core/Loaders.h"
#include "Core/MemMapC.h"
#include "Core/PSPLoaders.h"

param_sfo_t game_sfo;

/* The game. */

static const char *file_name(const char *path)
{
	const char *slash = strrchr(path, '/');

	return slash ? slash + 1 : path;
}

static void set_text(const char *key, const char *text)
{
	const size_t len = strlen(text);

	sfo_set_text(&game_sfo, key, text, len, (int)len);
}

/* Without the spaces around it. */
static void set_game_id(const char *id)
{
	size_t len;

	id += strspn(id, " \t\r\n");
	len = strlen(id);
	while (len && strchr(" \t\r\n", id[len - 1]))
		len--;
	sfo_set_text(&game_sfo, "DISC_ID", id, len, (int)len);
}

/* The start of the name, and a number from all of it. */
static void make_game_id(void)
{
	const char *path = psp_boot_path();
	const char *name = file_name(path);
	char id[32];
	int sum = 0;
	int len = 0;
	int i;

	/* Deliberately ASCII-only, and as unsigned bytes: names are UTF-8, and a char is signed on
	 * some of the hosts. */
	for (i = 0; name[i]; i++)
	{
		char c = name[i];

		sum += (u8)c;
		if (len == 4)
			continue;
		/* Garbage characters that can arise when opening content URIs. */
		if (strchr("%() []", c))
			c = 'X';
		else if (c >= 'a' && c <= 'z')
			c = c - 'a' + 'A';
		id[len++] = c;
	}
	for (i = 0; len < 4; i++)
		id[len++] = "HOME"[i];
	sprintf(id + 4, "%05d", sum);
	WARN_LOG(LOG_Loader, "No DiscID found - generating a fake one: '%s' (from %s)", id, path);
	set_game_id(id);
}

const char *game_id(void)
{
	if (!*sfo_text(&game_sfo, "DISC_ID"))
		make_game_id();
	return sfo_text(&game_sfo, "DISC_ID");
}

void psp_disc_id(char *out, size_t size)
{
	strlcpy(out, game_id(), size);
}

/* What it says about itself. */

bool load_disc_sfo(void)
{
	static const char path[] = "disc0:/PSP_GAME/PARAM.SFO";
	size_t size;
	u8 *file;
	bool ok;

	if (!pspfs_exists(path))
		return false;
	file = pspfs_read_file(path, &size, false);
	ok   = file && sfo_read(&game_sfo, file, size);
	free(file);
	if (*sfo_text(&game_sfo, "DISC_ID"))
		set_game_id(sfo_text(&game_sfo, "DISC_ID"));
	return ok;
}

/* A lot of homebrew reuse real game disc IDs. */
static bool is_real_id(const param_sfo_t *sfo, const char *id)
{
	const char region = strlen(id) > 3 ? id[2] : '\0';

	return (strncmp(id, "NP", 2) && strncmp(id, "UL", 2) && strncmp(id, "UC", 2)) ||
		!region || !strchr("AEHIJKUX", region) ||
		/* Homebrew typically always leave this zero. */
		sfo_int(sfo, "DISC_TOTAL") != 0 || sfo_text(sfo, "PSP_SYSTEM_VER")[0] >= '5';
}

bool load_pbp_sfo(file_loader_t *loader, bool *is_homebrew)
{
	param_sfo_t sfo;
	pbp_reader_t pbp;
	const char *text;
	u32 size;
	u8 *file;

	memset(&sfo, 0, sizeof(sfo));
	*is_homebrew = true;
	if (!pbp_reader_open(&pbp, loader))
		return false;
	size = pbp_file_size(&pbp, PBP_PARAM_SFO);
	file = size ? (u8 *)malloc(size) : NULL;
	if (!file)
		return false;
	size = pbp_read_file(&pbp, PBP_PARAM_SFO, file);
	if (!sfo_read(&sfo, file, size))
	{
		sfo_clear(&sfo);
		free(file);
		return false;
	}
	free(file);

	/* Only some of it is taken over. */
	*is_homebrew = !strcmp(sfo_text(&sfo, "CATEGORY"), "MG");
	text         = sfo_text(&sfo, "TITLE");
	if (*text && !*sfo_text(&game_sfo, "TITLE"))
		set_text("TITLE", text);
	if (sfo_has(&sfo, "MEMSIZE"))
		sfo_set_int(&game_sfo, "MEMSIZE", sfo_int(&sfo, "MEMSIZE"), 4);

	/* Homebrew gets its ID when it is first asked for. */
	text = sfo_text(&sfo, "DISC_ID");
	if (*text && is_real_id(&sfo, text))
	{
		const char *version = sfo_text(&sfo, "DISC_VERSION");

		set_game_id(text);
		set_text("DISC_VERSION", *version ? version : "1.00");
	}
	sfo_clear(&sfo);
	return true;
}

static bool contains(const char *data, size_t size, const char *text)
{
	const size_t len = strlen(text);
	size_t i;

	for (i = 0; i + len <= size; i++)
		if (!memcmp(data + i, text, len))
			return true;
	return false;
}

/* The line with the disc's ID. NULL if there is none. */
static char *read_umd_data(size_t *size)
{
	static const char path[] = "disc0:/UMD_DATA.BIN";
	PSPFileInfo info;

	*size = 0;
	if (!pspfs_info(path, &info))
		return NULL;
	/* A real one is a few dozen bytes, and this comes off the disc image, which is not something we
	 * trust. */
	if (info.size > 4096)
	{
		WARN_LOG(LOG_Loader, "Ignoring implausibly large UMD_DATA.BIN (%d bytes)", (int)info.size);
		return NULL;
	}
	return (char *)pspfs_read_file(path, size, false);
}

void set_memory_size(void)
{
	const char *id = sfo_text(&game_sfo, "DISC_ID");
	char *umd_data = NULL;
	size_t size    = 0;
	int i;

	if (sfo_int(&game_sfo, "MEMSIZE") == 1)
	{
		if (g_PSPModel != PSP_MODEL_FAT)
		{
			INFO_LOG(LOG_Loader, "Game requested full PSP-2000 memory access");
			g_MemorySize = RAM_DOUBLE_SIZE;
		}
		else
			WARN_LOG(LOG_Loader, "Game requested full PSP-2000 memory access, ignoring in PSP-1000 mode");
	}

	for (i = 0; g_HDRemasters[i].gameID; i++)
	{
		const HDRemaster *remaster = &g_HDRemasters[i];

		if (strcmp(remaster->gameID, id))
			continue;
		if (remaster->umdDataValue)
		{
			if (!umd_data)
				umd_data = read_umd_data(&size);
			if (!umd_data || !contains(umd_data, size, remaster->umdDataValue))
				continue;
		}
		g_RemasterMode             = true;
		g_MemorySize               = remaster->memorySize;
		g_DoubleTextureCoordinates = remaster->doubleTextureCoordinates;
		INFO_LOG(LOG_Loader, "HDRemaster found, using increased memory");
		break;
	}
	free(umd_data);
}

/* Discs. */

void notify_disc_read_error(const char *path)
{
	osd_message(translate_error("Game disc read error - ISO corrupt"), path);
}

bool mount_disc(file_loader_t *loader, block_device_t *device, char *error, size_t size)
{
	static const char *const names[] = { "umd0:", "umd1:", "umd:" };
	const bool is_directory          = loader->is_directory;
	file_system_t *disc;
	int i;

	/* Can only fail if the ISO is bad. */
	if (!is_directory && !device)
		device = block_device_open(loader, error, size);
	if (!is_directory && !device)
		return false;

	/* The order is that of the save states. */
	disc = is_directory ? virtual_disc_file_system(loader->path) : iso_file_system(device);
	for (i = 0; i < 3; i++)
	{
		if (is_directory)
			pspfs_mount(names[i], disc);
		else
			pspfs_mount_whole(names[i], disc);
	}
	pspfs_mount("disc0:", disc);
	return true;
}

#define DUMP_SECTORS 64

static sthread_t *dump_thread;
static retro_atomic_int_t dump_stopped;
static char dump_source[HOST_PATH_SIZE];
static char dump_dest[HOST_PATH_SIZE];

/* Makes the directories the file is in. */
static RFILE *create_file(const char *path)
{
	char dir[HOST_PATH_SIZE];
	char *slash;

	strlcpy(dir, path, sizeof(dir));
	slash = strrchr(dir, '/');
	if (slash)
	{
		*slash = '\0';
		host_make_dir(dir);
	}
	return filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
}

static void dump_main(void *userdata)
{
	content_t content;
	u8 *sectors = (u8 *)malloc(DUMP_SECTORS * BLOCK_DEVICE_SECTOR);
	RFILE *dest = NULL;
	bool ok;
	u32 i;

	(void)userdata;
	/* The game goes on reading through its own loader and device. */
	content_open(&content, dump_source);
	if (sectors && content.device)
		dest = create_file(dump_dest);
	ok = dest != NULL;
	for (i = 0; ok && i < content.device->num_blocks; i += DUMP_SECTORS)
	{
		const u32 left  = content.device->num_blocks - i;
		const u32 count = left < DUMP_SECTORS ? left : DUMP_SECTORS;
		const s64 size  = (s64)count * BLOCK_DEVICE_SECTOR;

		block_device_read_blocks(content.device, i, count, sectors);
		ok = filestream_write(dest, sectors, size) == size && !retro_atomic_load_acquire_int(&dump_stopped);
	}
	if (dest)
	{
		filestream_close(dest);
		if (!ok)
			host_delete_file(dump_dest);
	}
	block_device_close(content.device);
	file_loader_close(content.loader);
	free(sectors);
	if (ok)
		osd_message("Finished dumping NPDRM demo ISO", dump_dest);
	else
		ERROR_LOG(LOG_System, "Failed to dump NPDRM demo ISO: %s", dump_dest);
}

void dump_disc(const char *source, const char *dest)
{
	host_file_info_t info;

	dump_disc_stop();
	if (host_file_info(dest, &info))
	{
		INFO_LOG(LOG_System, "Dump file already exists, skipping: %s", dest);
		return;
	}
	INFO_LOG(LOG_System, "Dumping NPDRM demo ISO... (%s)", dest);
	if (strlcpy(dump_source, source, sizeof(dump_source)) >= sizeof(dump_source) || strlcpy(dump_dest, dest, sizeof(dump_dest)) >= sizeof(dump_dest))
		return;
	retro_atomic_store_release_int(&dump_stopped, 0);
	dump_thread = sthread_create(dump_main, NULL);
}

void dump_disc_stop(void)
{
	retro_atomic_store_release_int(&dump_stopped, 1);
	if (dump_thread)
		sthread_join(dump_thread);
	dump_thread = NULL;
}

/* A game update installed from a .pkg lands in PSP/GAME/<DISC_ID>/, with the patched executable as
 * PBOOT.PBP. The PSP boots that instead of the disc's own EBOOT, leaving the disc mounted - so the
 * update overrides the files it ships and the disc supplies everything else. */

static bool read_update_sfo(const char *path, param_sfo_t *sfo)
{
	const int file = pspfs_open(path, FILEACCESS_READ);
	u8 *data       = NULL;
	bool ok        = false;
	/* A PBP starts with its magic, a version, and eight little-endian subfile offsets. PARAM.SFO
	 * is the first subfile, so it runs from its own offset to ICON0.PNG's. */
	u32 header[10];

	if (file < 0)
		return false;
	if (pspfs_read(file, header, sizeof(header), NULL) == sizeof(header) && !memcmp(header, "\0PBP", 4))
	{
		const u32 start = header[2];
		const u32 end   = header[3];

		if (start >= sizeof(header) && end > start && end - start <= 64 * 1024)
			data = (u8 *)malloc(end - start);
		ok = data && pspfs_seek(file, start, FILEMOVE_BEGIN) >= 0 && pspfs_read(file, data, end - start, NULL) == end - start && sfo_read(sfo, data, end - start);
		free(data);
	}
	pspfs_close(file);
	return ok;
}

/* The path of the update to boot. False to boot the disc normally. */
static bool find_update(char *path, size_t size)
{
	const char *id      = sfo_text(&game_sfo, "DISC_ID");
	const char *version = sfo_text(&game_sfo, "DISC_VERSION");
	const char *update_version;
	param_sfo_t sfo;
	bool ok = false;

	if (!*id || strlen(id) + 32 > size)
		return false;
	sprintf(path, "ms0:/PSP/GAME/%s/PBOOT.PBP", id);
	if (!pspfs_exists(path))
		return false;

	/* Check what the update claims to patch before handing it the boot. */
	memset(&sfo, 0, sizeof(sfo));
	if (!read_update_sfo(path, &sfo))
		WARN_LOG(LOG_Loader, "Ignoring '%s': couldn't read its PARAM.SFO", path);
	else if (strcmp(sfo_text(&sfo, "DISC_ID"), id))
		WARN_LOG(LOG_Loader, "Ignoring '%s': it's an update for %s, not %s", path, sfo_text(&sfo, "DISC_ID"), id);
	else
	{
		/* The disc version is advisory here. An update is built against one specific revision of a
		 * disc, but refusing to run one on a slightly different dump is a worse failure than letting
		 * the user find out - they went and installed it on purpose. */
		update_version = sfo_text(&sfo, "DISC_VERSION");
		if (*update_version && *version && strcmp(update_version, version))
			WARN_LOG(LOG_Loader, "Game update '%s' is for disc version %s, but this disc is %s. Booting it anyway.", path, update_version, version);
		NOTICE_LOG(LOG_Loader, "Booting game update '%s' (app version %s) instead of the disc's executable", path, sfo_text(&sfo, "APP_VER"));
		ok = true;
	}
	sfo_clear(&sfo);
	return ok;
}

/* Encrypted or not. */
static bool is_executable(const char *path)
{
	const int file = pspfs_open(path, FILEACCESS_READ);
	char head[4];
	bool ok;

	if (file < 0)
		return false;
	ok = pspfs_read(file, head, sizeof(head), NULL) == sizeof(head) && (!memcmp(head, "~PSP", 4) || !memcmp(head, "\177ELF", 4));
	pspfs_close(file);
	return ok;
}

static const char *find_executable(void)
{
	/* Chinese translators like to rename EBOOT.BIN and replace it with some kind of stub
	 * that probably loads a plugin and then launches the actual game. These stubs don't work in PPSSPP.
	 * No idea why they are doing this, but it works to just bypass it. They could stop
	 * inventing new filenames though...
	 * Not SYSDIR/OLD_EBOOT.BIN (Utawareru Mono), SYSDIR/EBOOT_LRC_CH.BIN (Hatsune Miku Project Diva
	 * Extend) and SYSDIR/ss.RAW (Code Geass: Lost Colors). */
	static const char *const renamed[] = {
		"disc0:/PSP_GAME/SYSDIR/EBOOT.OLD",
		"disc0:/PSP_GAME/SYSDIR/EBOOT.DAT",
		"disc0:/PSP_GAME/SYSDIR/EBOOT.BI",
		"disc0:/PSP_GAME/SYSDIR/EBOOT.LLD",
		"disc0:/PSP_GAME/SYSDIR/EBOOT.123",
		"disc0:/PSP_GAME/SYSDIR/BOOT0.OLD",
		"disc0:/PSP_GAME/SYSDIR/BOOT1.OLD",
		"disc0:/PSP_GAME/SYSDIR/BINOT.BIN",
		"disc0:/PSP_GAME/SYSDIR/EBOOT.FRY",
		"disc0:/PSP_GAME/SYSDIR/EBOOT.Z.Y",
		"disc0:/PSP_GAME/SYSDIR/EBOOT.LEI",
		"disc0:/PSP_GAME/SYSDIR/EBOOT.DNR",
		"disc0:/PSP_GAME/SYSDIR/DBZ2.BIN"
	};
	/* More dangerous ones where the file is in USRDIR - this could collide with files in some game. */
	static const struct {
		const char *id;
		const char *path;
	} moved[] = {
		{ "NPJH50624", "disc0:/PSP_GAME/USRDIR/PAKFILE2.BIN" },
		{ "NPJH00100", "disc0:/PSP_GAME/USRDIR/DATA/GIM/GBL" }
	};
	const char *path = "disc0:/PSP_GAME/SYSDIR/EBOOT.BIN";
	int i;

	/* The last of them. */
	for (i = 0; i < (int)(sizeof(renamed) / sizeof(renamed[0])); i++)
	{
		if (!pspfs_exists(renamed[i]))
			continue;
		WARN_LOG(LOG_Boot, "Bypassing suspected translation patch. Booting '%s' instead of '%s'.", renamed[i], path);
		path = renamed[i];
	}
	for (i = 0; i < (int)(sizeof(moved) / sizeof(moved[0])); i++)
		if (!strcmp(sfo_text(&game_sfo, "DISC_ID"), moved[i].id) && pspfs_exists(moved[i].path))
			path = moved[i].path;
	return is_executable(path) ? path : "disc0:/PSP_GAME/SYSDIR/BOOT.BIN";
}

static const char *what_disc_is(void)
{
	psp_dir_list_t files;
	bool any;

	/* Can't tell for sure if it's PS1 or PS2, but doesn't much matter. */
	if (pspfs_exists("disc0:/SYSTEM.CNF;1") || pspfs_exists("disc0:/PSX.EXE;1"))
		return "PPSSPP plays PSP games, not PlayStation 1 or 2 games.";
	if (pspfs_exists("disc0:/UMD_VIDEO/PLAYLIST.UMD"))
		return "PPSSPP doesn't support UMD Video.";
	if (pspfs_exists("disc0:/UMD_AUDIO/PLAYLIST.UMD"))
		return "PPSSPP doesn't support UMD Music.";
	pspfs_list("disc0:/", &files);
	any = files.count != 0;
	psp_dir_list_free(&files);
	return any ? "A PSP game couldn't be found on the disc." : "Not a valid disc image.";
}

bool load_disc(char *error, size_t size)
{
	char update[128];
	const char *path = find_update(update, sizeof(update)) ? update : find_executable();

	/* Fail early with a clearer message for some types of ISOs. */
	if (!pspfs_exists(path))
	{
		strlcpy(error, what_disc_is(), size);
		return false;
	}
	config_load_game(sfo_text(&game_sfo, "DISC_ID"));
	INFO_LOG(LOG_Loader, "Loading %s...", path);
	return kernel_load_exec(path, error, size);
}

/* Homebrew. */

bool load_file(const char *path, char *error, size_t size)
{
	/* The directory it is in, as the PSP has it: "ms0:/PSP/GAME/name/" or "host0:/". */
	char dir[HOST_PATH_SIZE];
	char file[PSP_PATH_SIZE];
	const char *name = file_name(path);
	const size_t len = name - path;
	const char *inner;

	if (len >= sizeof(dir))
	{
		strlcpy(error, "The path is too long.", size);
		return false;
	}
	/* Without the slash, but for the root. */
	memcpy(dir, path, len);
	dir[len > 1 ? len - 1 : len] = '\0';

	/* TODO: More robust check. */
	inner = strstr(dir, "PSP/GAME/");
	strlcpy(file, inner ? "ms0:/" : "host0:/", sizeof(file));
	if (inner)
	{
		strlcat(file, inner, sizeof(file));
		strlcat(file, "/", sizeof(file));
	}
	pspfs_set_starting_directory(file);
	pspfs_mount("host0:", directory_file_system(len ? dir : ".", FS_FLAG_SIMULATE_FAT32 | FS_FLAG_CARD));
	if (strlcat(file, name, sizeof(file)) >= sizeof(file))
	{
		strlcpy(error, "The path is too long.", size);
		return false;
	}

	config_load_game(game_id());
	return kernel_load_exec(file, error, size);
}

void load_ge_dump(file_loader_t *loader)
{
	pspfs_mount("disc0:", blob_file_system(loader, "data.ppdmp"));
	kernel_load_ge_dump("disc0:/data.ppdmp");
}
