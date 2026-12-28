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

/* The firmware updater that most discs carry, of the disc that is mounted as disc0:. The rest is in
 * PSARUnpack.h. */

#pragma once

#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Major * 100 + minor, or 0 if there is none or it doesn't say. */
int disc_updater_version(void);
/* Puts the files whose path begins with that into the NAND: "flash0:/font/". */
bool disc_updater_install(const char *prefix);
/* Puts all of it there, if what is there is older. */
void updater_auto_install(void);

#ifdef __cplusplus
}
#endif
