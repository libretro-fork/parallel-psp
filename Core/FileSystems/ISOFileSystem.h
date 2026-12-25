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

/* The files on a disc image as a device of the PSP. An empty path is the whole disc. */

#pragma once

#include "Core/FileSystems/BlockDevices.h"
#include "Core/FileSystems/FileSystem.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Takes ownership of the device. One that has another format has no files. NULL without memory. */
file_system_t *iso_file_system(block_device_t *device);

#ifdef __cplusplus
}
#endif
