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

/* From a file to a game in the PSP's memory: what it says about itself, its devices and what to run. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Core/ELF/ParamSFO.h"
#include "Core/FileSystems/BlockDevices.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Of the game that runs. */
extern param_sfo_t game_sfo;
/* "ULUS12345". Homebrew that has none gets one made from the name of its file. Good until game_sfo
 * changes. */
const char *game_id(void);

/* Takes the device, which may be NULL. False with an error if the disc can't be read. */
bool mount_disc(file_loader_t *loader, block_device_t *device, char *error, size_t size);
/* These two fill game_sfo. False if there is none. */
bool load_disc_sfo(void);
bool load_pbp_sfo(file_loader_t *loader, bool *is_homebrew);
/* Some games say that they need more memory, and some are known to. */
void set_memory_size(void);

/* These run it. False with an error if they can't. */
bool load_disc(char *error, size_t size);
bool load_file(const char *path, char *error, size_t size);
void load_ge_dump(file_loader_t *loader);

/* Writes the disc image that source has within it to dest, while the game goes on. */
void dump_disc(const char *source, const char *dest);
/* Also if it isn't done. */
void dump_disc_stop(void);

#ifdef __cplusplus
}
#endif
