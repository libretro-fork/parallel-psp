/* Copyright (c) 2013- PPSSPP Project.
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

/* The files in a PBP, the package that homebrew, downloaded games and updates come as. */

#pragma once

#include "Common/CommonTypes.h"
#include "Core/FileLoaders/FileLoader.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
	PBP_PARAM_SFO = 0,
	PBP_ICON0_PNG,
	PBP_ICON1_PMF,
	PBP_PIC0_PNG,
	PBP_PIC1_PNG,
	PBP_SND0_AT3,
	PBP_EXECUTABLE_PSP,
	PBP_UNKNOWN_PSAR,
	PBP_NUM_FILES
};

typedef struct {
	file_loader_t *loader;  /* not owned */
	u32 offsets[PBP_NUM_FILES];
} pbp_reader_t;

/* False if it isn't one. */
bool pbp_reader_open(pbp_reader_t *pbp, file_loader_t *loader);
/* The size of one of the files: 0 if it isn't in there or can't be. */
u32 pbp_file_size(const pbp_reader_t *pbp, int file);
/* All of it to out. Returns what was read of it. */
u32 pbp_read_file(const pbp_reader_t *pbp, int file, void *out);

#ifdef __cplusplus
}
#endif
