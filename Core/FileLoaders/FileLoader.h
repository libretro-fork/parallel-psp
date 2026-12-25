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

/* Where the bytes of the game come from: a file, a file within a zip, or either one held in
 * RAM. Reads may come from any thread, one at a time: a zip and the RAM cache have one reader. */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct file_loader file_loader_t;

struct file_loader {
	/* The bytes read: fewer than asked for at the end, or on error. */
	size_t (*read)(file_loader_t *loader, int64_t pos, void *data, size_t bytes);
	void (*close)(file_loader_t *loader);
	int64_t size;
	const char *path;       /* the file on the host, also for what is in a zip */
	const char *extension;  /* in lower case and with its dot, or "" */
	bool exists;            /* and can be read */
	bool is_directory;
};

#define file_loader_read(loader, pos, data, bytes) ((loader)->read((loader), (int64_t)(pos), (data), (bytes)))
/* NULL is fine. */
void file_loader_close(file_loader_t *loader);

/* Never fails: look at exists. NULL only without memory. */
file_loader_t *local_file_loader_open(const char *path);
/* The disc image or frame dump in the zip that backend is, which then belongs to the loader.
 * NULL if there is none, and backend is still the caller's. */
file_loader_t *zip_file_loader_open(file_loader_t *backend);
/* Reads all of backend into RAM as it goes, and owns it. Without the memory for it, backend. */
file_loader_t *ram_file_loader_open(file_loader_t *backend);

/* The extension of path into out, in lower case and with its dot. Cut to what fits. */
void path_lower_extension(const char *path, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif
