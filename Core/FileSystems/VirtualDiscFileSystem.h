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

/* A directory of the host with what was on a disc in it. Its files get sectors as they are asked
 * for, or from an index in the directory:
 *
 *	; hexadecimal first sector, a space, the file
 *	0000a0 PSP_GAME/PARAM.SFO */

#pragma once

#include "Core/FileSystems/FileSystem.h"

#define VIRTUAL_DISC_INDEX ".ppsspp-index.lst"

#ifdef __cplusplus
extern "C" {
#endif

/* NULL without memory. */
file_system_t *virtual_disc_file_system(const char *base);

#ifdef __cplusplus
}
#endif
