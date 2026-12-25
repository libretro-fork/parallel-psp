// Copyright (C) 2012 PPSSPP Project

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#pragma once

#include <string>
#include <memory>

#include "Common/File/Path.h"
#include "Core/FileSystems/BlockDevices.h"

bool Load_PSP_ISO(file_loader_t *fileLoader, std::string *error_string);
bool Load_PSP_ELF_PBP(file_loader_t *fileLoader, std::string_view discId, bool loadGameConfigs, std::string *error_string);
bool Load_PSP_GE_Dump(file_loader_t *fileLoader, std::string *error_string);

// Takes ownership of the device, which may be null.
bool MountGameISO(file_loader_t *fileLoader, block_device_t *device, std::string *errorString);
bool LoadParamSFOFromDisc();
bool LoadParamSFOFromPBP(file_loader_t *fileLoader);
void InitMemorySizeForGame();
// Writes the disc image that source has within it to destPath.
void DumpDiscAsync(const Path &source, const Path &destPath, const std::string &title);
void DumpDiscCancel();
