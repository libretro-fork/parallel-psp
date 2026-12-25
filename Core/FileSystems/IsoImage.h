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

/* The directories of an ISO9660 image, read from the disc as they are first looked in. */

#pragma once

#include "Core/FileSystems/BlockDevices.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct iso_entry iso_entry_t;

struct iso_entry {
	const char *name;
	iso_entry_t *parent;
	/* What is in a directory, in the order on the disc and with its "." and "..". */
	iso_entry_t *children;
	iso_entry_t *next;
	s64 size;
	/* The date/time from the directory record, as Unix UTC seconds (0 if there wasn't a
	 * usable one). ISO9660 only has the one timestamp per file. */
	s64 record_time;
	u32 first_sector;
	u32 dir_size;
	u32 name_len;
	bool is_directory;
	bool valid;  /* children are read */
};

typedef struct {
	block_device_t *device;    /* not owned */
	iso_entry_t root;
	iso_entry_t whole;         /* the disc itself, "umd0:". Its size is in sectors. */
	u32 last_read_block;       /* for seek times */
	struct iso_chunk *chunks;  /* what the entries and names are in */
} iso_image_t;

/* NULL if it isn't one, with the reason in error. */
iso_image_t *iso_image_open(block_device_t *device, const char **error);
void iso_image_close(iso_image_t *iso);

/* NULL if it isn't there. An empty path is the whole disc. */
const iso_entry_t *iso_image_find(iso_image_t *iso, const char *path, size_t path_len);
#define iso_image_find_str(iso, path) iso_image_find((iso), (path), strlen(path))

/* The path of entry, from the root, to out with a NUL if it fits in there. Returns its length. */
size_t iso_entry_path(const iso_entry_t *entry, char *out, size_t out_size);

/* "/sce_lbn0x10_size0x100" and the like. False if it isn't one. */
bool iso_parse_lbn(const char *filename, u32 *first_sector, u32 *read_size);

#ifdef __cplusplus
}
#endif
