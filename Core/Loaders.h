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

/* What kind of file the content is. */

#pragma once

#include "Core/FileLoaders/FileLoader.h"
#include "Core/FileSystems/BlockDevices.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	CONTENT_ERROR,

	CONTENT_PSP_PBP_DIRECTORY,

	CONTENT_PSP_PBP,
	CONTENT_PSP_ELF,
	CONTENT_PSP_ISO,
	CONTENT_PSP_ISO_NP,

	CONTENT_PSP_DISC_DIRECTORY,

	CONTENT_UNKNOWN_BIN,
	CONTENT_UNKNOWN_ELF,
	CONTENT_UNKNOWN_ISO,

	/* Try to reduce support emails... */
	CONTENT_ARCHIVE_RAR,
	CONTENT_ARCHIVE_ZIP,
	CONTENT_ARCHIVE_7Z,
	CONTENT_PSP_PKG,
	CONTENT_PSP_PS1_PBP,
	CONTENT_PSX_ISO,
	CONTENT_PS2_ISO,
	CONTENT_PS3_ISO,
	CONTENT_PSP_UMD_VIDEO_ISO,

	CONTENT_NORMAL_DIRECTORY,

	CONTENT_PSP_SAVEDATA_DIRECTORY,
	CONTENT_SAVESTATE,

	CONTENT_GE_DUMP,

	CONTENT_UNKNOWN
} content_type_t;

typedef struct {
	content_type_t type;
	file_loader_t *loader;
	block_device_t *device;  /* for disc images */
	char error[512];         /* what there is to say about what can't run, or "" */
} content_t;

/* Finds the file to run, by way of a directory or a zip, and what it is. */
void content_open(content_t *content, const char *path);

#ifdef __cplusplus
}
#endif
