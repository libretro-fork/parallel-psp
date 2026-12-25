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

#include <stdio.h>
#include <string.h>

#include <file/file_path.h>
#include <string/stdstring.h>

#include "Common/LogC.h"
#include "Core/ELF/PBPReader.h"
#include "Core/ELF/SfoFind.h"
#include "Core/FileSystems/IsoImage.h"
#include "Core/Loaders.h"

/* Where the IDs are in an ISO9660 volume descriptor */
#define PVD_MAGIC     1
#define PVD_SYSTEM_ID 8  /* 32 characters, normally PSP GAME */

static bool directory_has(const char *dir, const char *name)
{
	char path[4096];
	const int len = snprintf(path, sizeof(path), "%s/%s", dir, name);
	return len > 0 && len < (int)sizeof(path) && path_is_valid(path);
}

static content_type_t identify_directory(const char *path)
{
	/* As required for "Directory games". */
	if (directory_has(path, "EBOOT.PBP"))
		return CONTENT_PSP_PBP_DIRECTORY;
	if (directory_has(path, "PSP_GAME"))
		return CONTENT_PSP_DISC_DIRECTORY;
	/* Not that, okay, let's guess it's a savedata directory if it has a param.sfo... */
	if (directory_has(path, "PARAM.SFO"))
		return CONTENT_PSP_SAVEDATA_DIRECTORY;
	return CONTENT_NORMAL_DIRECTORY;
}

static bool disc_has_game(block_device_t *device)
{
	const char *error;
	iso_image_t *iso = iso_image_open(device, &error);
	const bool found = iso && iso_image_find_str(iso, "/PSP_GAME");
	iso_image_close(iso);
	return found;
}

/* CONTENT_UNKNOWN if it isn't in ISO9660. */
static content_type_t identify_disc(content_t *content, block_device_t *device)
{
	const content_type_t psp = device->is_disc ? CONTENT_PSP_ISO : CONTENT_PSP_ISO_NP;
	const char *path         = content->loader->path;
	const char *system;
	u8 pvd[BLOCK_DEVICE_SECTOR];

	block_device_read_blocks(device, 16, 1, pvd);
	if (memcmp(pvd + PVD_MAGIC, "CD001", 5))
		return CONTENT_UNKNOWN;
	system = (const char *)pvd + PVD_SYSTEM_ID;
	/* Yes, a known proper PSP game, let's get it going. */
	if (!memcmp(system, "PSP GAME", 8) || !memcmp(system, "\"PSP GAME\"", 10))
		return psp;
	if (!memcmp(system, "UMD VIDEO", 9) || !memcmp(system, "UMD AUDIO", 9))
	{
		/* This is rare so being slightly slow here shouldn't be a problem. */
		if (disc_has_game(device))
		{
			INFO_LOG(LOG_Loader, "Found an UMD VIDEO disc with game data. Treating as game.");
			return CONTENT_PSP_ISO;
		}
		/* UMD AUDIO exists technically, but in reality, not really? We support neither. */
		return CONTENT_PSP_UMD_VIDEO_ISO;
	}
	if (!memcmp(system, "PS3", 3))
	{
		snprintf(content->error, sizeof(content->error), "PS3 ISO");
		return CONTENT_PS3_ISO;
	}
	if (!memcmp(system, "PLAYSTATION", 11))
	{
		/* Just do a size heuristic here to differentiate. There are better ways but slower. */
		const bool ps2 = device->size > (u64)800 * 1024 * 1024;
		snprintf(content->error, sizeof(content->error), ps2 ? "PS2 ISO" : "PSX ISO?");
		return ps2 ? CONTENT_PS2_ISO : CONTENT_PSX_ISO;
	}
	if (disc_has_game(device))
	{
		INFO_LOG(LOG_Loader, "PSP ISO with unknown system ID: %.32s: %s", system, path);
		return psp;
	}
	INFO_LOG(LOG_Loader, "Unknown ISO with unknown system ID: %.32s: %s", system, path);
	snprintf(content->error, sizeof(content->error), "ISO with unknown system ID: %.32s", system);
	return CONTENT_UNKNOWN_ISO;
}

/* The category of PS1 games is "ME". Some of them are malformed otherwise. */
static bool pbp_is_ps1(file_loader_t *loader)
{
	u8 sfo[4096];
	pbp_reader_t pbp;
	u32 size;
	int category;
	if (!pbp_reader_open(&pbp, loader))
		return false;
	size = pbp_file_size(&pbp, PBP_PARAM_SFO);
	if (size > sizeof(sfo))
		size = sizeof(sfo);
	size     = (u32)file_loader_read(loader, pbp.offsets[PBP_PARAM_SFO], sfo, size);
	category = sfo_find(sfo, size, "CATEGORY");
	return category >= 0 && size - category >= 3 && !memcmp(sfo + category, "ME", 3);
}

static content_type_t identify_pbp(file_loader_t *loader)
{
	u8 offset[4] = { 0, 0, 0, 0 };
	u8 psar[4]   = { 0, 0, 0, 0 };
	size_t dir;

	/* Do this check first. It seems like some are malformed and slip through the PSAR check. */
	if (pbp_is_ps1(loader))
		return CONTENT_PSP_PS1_PBP;

	file_loader_read(loader, 0x24, offset, 4);
	file_loader_read(loader, (u32)offset[0] | ((u32)offset[1] << 8) | ((u32)offset[2] << 16) | ((u32)offset[3] << 24), psar, 4);
	if (!memcmp(psar, "NPUM", 4))
		return CONTENT_PSP_ISO_NP;
	/* "PSISOIMG0000" */
	if (!memcmp(psar, "PSIS", 4))
		return CONTENT_PSP_PS1_PBP;

	/* If loading from a memory stick, the directory is the game. */
	for (dir = 0; loader->path[dir]; dir++)
		if (string_starts_with_case_insensitive(loader->path + dir, "PSP/GAME/"))
			return CONTENT_PSP_PBP_DIRECTORY;
	return CONTENT_PSP_PBP;
}

/* On to loader's file: what it is, with the device for a disc image. */
static content_type_t identify(content_t *content)
{
	file_loader_t *loader = content->loader;
	const char *extension;
	u8 magic[8];
	bool is_disc_image;
	size_t i;

	static const struct {
		const char *extension;
		content_type_t type;
	} by_extension[] = {
		{ ".bin", CONTENT_UNKNOWN_BIN },
		{ ".zip", CONTENT_ARCHIVE_ZIP },
		{ ".rar", CONTENT_ARCHIVE_RAR },
		{ ".r00", CONTENT_ARCHIVE_RAR },
		{ ".r01", CONTENT_ARCHIVE_RAR },
		{ ".7z",  CONTENT_ARCHIVE_7Z },
		{ ".pkg", CONTENT_PSP_PKG }
	};

	content->error[0] = '\0';
	if (!loader)
	{
		snprintf(content->error, sizeof(content->error), "Out of memory");
		return CONTENT_ERROR;
	}
	if (loader->is_directory)
		return identify_directory(loader->path);
	if (!loader->exists)
	{
		snprintf(content->error, sizeof(content->error), "File doesn't exist: %s", loader->path);
		return CONTENT_ERROR;
	}

	extension     = loader->extension;
	is_disc_image = !strcmp(extension, ".iso") || !strcmp(extension, ".cso") || !strcmp(extension, ".chd");
	if (!strcmp(extension, ".ppst"))
		return CONTENT_SAVESTATE;
	if (!strcmp(extension, ".ppdmp") && file_loader_read(loader, 0, magic, 8) == 8 && !memcmp(magic, "PPSSPPGE", 8))
		return CONTENT_GE_DUMP;

	/* Quick methods of identification for common types failed. Moving on to more expensive
	 * methods, whatever it is called. */
	if (is_disc_image || loader->size >= 0x8800)
	{
		block_device_t *device = block_device_open(loader, content->error, sizeof(content->error));
		if (device)
		{
			const content_type_t type = identify_disc(content, device);
			if (type == CONTENT_PSP_ISO || type == CONTENT_PSP_ISO_NP)
				content->device = device;
			else
				block_device_close(device);
			if (type != CONTENT_UNKNOWN)
				return type;

			/* May be a PSX image, they have 2352 byte sectors. You never know what some
			 * people try to open. Each sector in a mode2 image starts with these 12 bytes. */
			if (loader->size % 2352 == 0)
			{
				u8 sync[12];
				if (file_loader_read(loader, 0, sync, 12) == 12
						&& !memcmp(sync, "\x00\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x00", 12))
				{
					snprintf(content->error, sizeof(content->error), "ISO is a CD - likely PSX");
					return CONTENT_PSX_ISO;
				}
			}
		}
		if (is_disc_image)
			return CONTENT_UNKNOWN_ISO;
		content->error[0] = '\0';
	}

	if (file_loader_read(loader, 0, magic, 4) != 4)
	{
		snprintf(content->error, sizeof(content->error), "Failed to read identification bytes");
		return CONTENT_ERROR;
	}
	if (!memcmp(magic, "PK\x03\x04", 4) || !memcmp(magic, "PK\x05\x06", 4) || !memcmp(magic, "PK\x07\x08", 4))
		return CONTENT_ARCHIVE_ZIP;
	if (!memcmp(magic, "Rar!", 4))
		return CONTENT_ARCHIVE_RAR;
	if (!memcmp(magic, "\x37\x7A\xBC\xAF", 4))
		return CONTENT_ARCHIVE_7Z;
	if (!memcmp(magic, "\x7F" "PKG", 4))
		return CONTENT_PSP_PKG;
	if (!memcmp(magic, "\0PBP", 4))
		return identify_pbp(loader);

	/* "~PSP" is an encrypted PRX. The module loader decrypts those on the way in, so as far as
	 * identification goes it's the same thing as a plain ELF. */
	if (!memcmp(magic, "\x7F" "ELF", 4) || !memcmp(magic, "~PSP", 4))
	{
		/* There are a few elfs misnamed as pbp (like Trig Wars), accept that. Also accept
		 * extension-less paths. */
		if (!strcmp(extension, ".plf") || strstr(path_basename(loader->path), "BOOT.BIN")
				|| !strcmp(extension, ".elf") || !strcmp(extension, ".prx") || !strcmp(extension, ".pbp") || !extension[0])
			return CONTENT_PSP_ELF;
		return CONTENT_UNKNOWN_ELF;
	}

	if (!strcmp(extension, ".pbp"))
	{
		ERROR_LOG(LOG_Loader, "A PBP with the wrong magic number?");
		return CONTENT_PSP_PBP;
	}
	/* Magic didn't match, but the name says what it was meant to be. */
	for (i = 0; i < sizeof(by_extension) / sizeof(by_extension[0]); i++)
		if (!strcmp(extension, by_extension[i].extension))
			return by_extension[i].type;
	return CONTENT_UNKNOWN;
}

void content_open(content_t *content, const char *path)
{
	content->device = NULL;
	content->loader = local_file_loader_open(path);
	content->type   = identify(content);

	if (content->type == CONTENT_PSP_PBP_DIRECTORY && content->loader->is_directory)
	{
		/* On to the actual EBOOT. */
		char eboot[4096];
		snprintf(eboot, sizeof(eboot), "%s/EBOOT.PBP", path);
		file_loader_close(content->loader);
		content->loader = local_file_loader_open(eboot);
		content->type   = identify(content);
	}
	else if (content->type == CONTENT_ARCHIVE_ZIP)
	{
		file_loader_t *zip = zip_file_loader_open(content->loader);
		if (zip)
		{
			content->loader = zip;
			content->type   = identify(content);
		}
	}
}
