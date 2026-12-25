/* Copyright (c) 2017- PPSSPP Project.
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

/* One file as all there is on a device, whatever is asked for. For playing GE dumps. */

#pragma once

#include "Core/FileLoaders/FileLoader.h"
#include "Core/FileSystems/FileSystem.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The loader isn't owned. name isn't copied. NULL without memory. */
file_system_t *blob_file_system(file_loader_t *loader, const char *name);

#ifdef __cplusplus
}
#endif
