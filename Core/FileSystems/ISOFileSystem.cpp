// Copyright (c) 2012- PPSSPP Project.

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

#include <algorithm>
#include <cstring>
#include <cstdio>
#include <ctime>

#include "Common/CommonTypes.h"
#include "Common/File/FileUtil.h"  // for localtime_r on Windows
#include "Common/Serialize/Serializer.h"
#include "Common/Serialize/SerializeFuncs.h"
#include "Common/StringUtils.h"
#include "Core/FileSystems/ISOFileSystem.h"
#include "Core/HLE/sceKernel.h"
#include "Core/MemMap.h"
#include "Common/LogOnce.h"

static void FillFileTimes(PSPFileInfo *info, s64 unixTime) {
	if (unixTime == 0) {
		return;
	}
	const time_t t = (time_t)unixTime;
	localtime_r(&t, &info->mtime);
	info->atime = info->ctime = info->mtime;
}

// Removes version numbers from filenames.
static PSPFileInfo InfoFromEntry(const iso_entry_t *entry) {
	PSPFileInfo x;
	x.name = entry->name;
	// Strangely, it seems to be executable even for files.
	x.access = 0555;
	x.size = entry->size;
	x.exists = true;
	x.type = entry->is_directory ? FILETYPE_DIRECTORY : FILETYPE_NORMAL;
	x.isOnSectorSystem = true;
	// The root has always been reported at 0.
	x.startSector = entry->parent ? entry->first_sector : 0;
	FillFileTimes(&x, entry->record_time);
	return x;
}

ISOFileSystem::ISOFileSystem(IHandleAllocator *hAlloc, block_device_t *device) : hAlloc(hAlloc), device_(device) {
	const char *error = "";
	iso_ = iso_image_open(device, &error);
	if (!iso_) {
		ERROR_LOG(Log::FileSystem, "%s", error);
	}
}

ISOFileSystem::~ISOFileSystem() {
	iso_image_close(iso_);
	block_device_close(device_);
}

int ISOFileSystem::OpenFile(std::string filename, FileAccess access, const char *devicename) {
	OpenFileEntry entry;
	entry.isRawSector = false;
	entry.isBlockSectorMode = false;

	if (!iso_) {
		return SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND;
	}

	if (access & FILEACCESS_WRITE) {
		ERROR_LOG(Log::FileSystem, "Can't open file '%s' with write access on an ISO partition", filename.c_str());
		return SCE_KERNEL_ERROR_ERRNO_INVALID_FLAG;
	}

	if (filename.compare(0, 8, "/sce_lbn") == 0) {
		// Raw sector read.
		u32 sectorStart = 0xFFFFFFFF, readSize = 0xFFFFFFFF;
		iso_parse_lbn(filename.c_str(), &sectorStart, &readSize);
		if (sectorStart > device_->num_blocks) {
			WARN_LOG(Log::FileSystem, "Unable to open raw sector, out of range: '%s', sector %08x, max %08x", filename.c_str(), sectorStart, device_->num_blocks);
			return SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND;
		}
		else if (sectorStart == device_->num_blocks)
		{
			ERROR_LOG(Log::FileSystem, "Should not be able to open the block after the last on disc! %08x", sectorStart);
		}

		DEBUG_LOG(Log::FileSystem, "Got a raw sector open: '%s', sector %08x, size %08x", filename.c_str(), sectorStart, readSize);
		u32 newHandle = hAlloc->GetNewHandle();
		entry.seekPos = 0;
		entry.file = 0;
		entry.isRawSector = true;
		entry.sectorStart = sectorStart;
		entry.openSize = readSize;
		// when open as "umd1:/sce_lbn0x0_size0x6B49D200", that mean open umd1 as a block device.
		// the param in sceIoLseek and sceIoRead is lba mode. we must mark it.
		if (strncmp(devicename, "umd0:", 5) == 0 || strncmp(devicename, "umd1:", 5) == 0)
			entry.isBlockSectorMode = true;

		entries[newHandle] = entry;
		return newHandle;
	}

	// May return entireISO for "umd0:".
	entry.file = Find(filename);
	if (!entry.file) {
		return SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND;
	}

	if (entry.file == &iso_->whole)
		entry.isBlockSectorMode = true;

	entry.seekPos = 0;

	u32 newHandle = hAlloc->GetNewHandle();
	entries[newHandle] = entry;
	return newHandle;
}

void ISOFileSystem::CloseFile(u32 handle) {
	EntryMap::iterator iter = entries.find(handle);
	if (iter != entries.end()) {
		//CloseHandle((*iter).second.hFile);
		hAlloc->FreeHandle(handle);
		entries.erase(iter);
	} else {
		//This shouldn't happen...
		ERROR_LOG(Log::FileSystem, "Hey, what are you doing? Closing non-open files?");
	}
}

bool ISOFileSystem::OwnsHandle(u32 handle) {
	EntryMap::iterator iter = entries.find(handle);
	return (iter != entries.end());
}

int ISOFileSystem::Ioctl(u32 handle, u32 cmd, u32 indataPtr, u32 inlen, u32 outdataPtr, u32 outlen, int &usec) {
	EntryMap::iterator iter = entries.find(handle);
	if (iter == entries.end()) {
		ERROR_LOG(Log::FileSystem, "Ioctl on a bad file handle");
		return SCE_KERNEL_ERROR_BADF;
	}

	OpenFileEntry &e = iter->second;

	switch (cmd) {
	// Get ISO9660 volume descriptor (from open ISO9660 file.)
	case 0x01020001:
		if (e.isBlockSectorMode) {
			ERROR_LOG(Log::FileSystem, "Unsupported read volume descriptor command on a umd block device");
			return SCE_KERNEL_ERROR_ERRNO_FUNCTION_NOT_SUPPORTED;
		}

		if (!Memory::IsValidRange(outdataPtr, 0x800) || outlen < 0x800) {
			WARN_LOG(Log::FileSystem, "sceIoIoctl: Invalid out pointer %08x while reading ISO9660 volume descriptor", outdataPtr);
			return SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT;
		}

		INFO_LOG(Log::sceIo, "sceIoIoctl: reading ISO9660 volume descriptor read");
		block_device_read_blocks(device_, 16, 1, Memory::GetPointerWriteUnchecked(outdataPtr));
		return 0;

	// Get ISO9660 path table (from open ISO9660 file.)
	case 0x01020002:
		if (e.isBlockSectorMode) {
			ERROR_LOG(Log::FileSystem, "Unsupported read path table command on a umd block device");
			return SCE_KERNEL_ERROR_ERRNO_FUNCTION_NOT_SUPPORTED;
		}

		u8 desc[BLOCK_DEVICE_SECTOR];
		if (!block_device_read_blocks(device_, 16, 1, desc)) {
			block_device_report_error(device_);
			ERROR_LOG(Log::FileSystem, "Failed to read volume descriptor for the path table");
			return SCE_KERNEL_ERROR_ERRNO_IO_ERROR;
		}
		u32_le pathTableLength;
		u16_le firstTableSector;
		memcpy(&pathTableLength, desc + 132, 4);
		memcpy(&firstTableSector, desc + 140, 2);
		if (outlen < pathTableLength) {
			return SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT;
		}
		const u32 size = Memory::ClampValidSizeAt(outdataPtr, pathTableLength);
		u8 *out = Memory::GetPointerWriteRangeOrException(outdataPtr, size);
		block_device_read_bytes(device_, (u64)firstTableSector * BLOCK_DEVICE_SECTOR, size, out);
		return 0;
	}
	return SCE_KERNEL_ERROR_ERRNO_FUNCTION_NOT_SUPPORTED;
}

PSPDevType ISOFileSystem::DevType(u32 handle) {
	EntryMap::iterator iter = entries.find(handle);
	if (iter == entries.end())
		return PSPDevType::FILE;
	PSPDevType type = iter->second.isBlockSectorMode ? PSPDevType::BLOCK : PSPDevType::FILE;
	if (iter->second.isRawSector)
		type |= PSPDevType::EMU_LBN;
	return type;
}

FileSystemFlags ISOFileSystem::Flags() const {
	// TODO: Here may be a good place to force things, in case users recompress games
	// as PBP or CSO when they were originally the other type.
	return device_->is_disc ? FileSystemFlags::UMD : FileSystemFlags::CARD;
}

size_t ISOFileSystem::ReadFile(u32 handle, u8 *pointer, s64 size)
{
	int ignored;
	return ReadFile(handle, pointer, size, ignored);
}

size_t ISOFileSystem::ReadFile(u32 handle, u8 *pointer, s64 size, int &usec) {
	EntryMap::iterator iter = entries.find(handle);
	if (iter != entries.end()) {
		OpenFileEntry &e = iter->second;

		if (size < 0) {
			ERROR_LOG(Log::FileSystem, "Invalid read for %lld bytes from umd %s", size, e.file ? e.file->name : "device");
			return 0;
		}
		
		if (e.isBlockSectorMode) {
			// Whole sectors! Shortcut to this simple code.
			block_device_read_blocks(device_, e.seekPos, (u32)size, pointer);
			if (abs((int)iso_->last_read_block - (int)e.seekPos) > 100) {
				// This is an estimate, sometimes it takes 1+ seconds, but it definitely takes time.
				usec = 100000;
			}
			e.seekPos += (int)size;
			iso_->last_read_block = e.seekPos;
			return (int)size;
		}

		u64 positionOnIso;
		s64 fileSize;
		if (e.isRawSector) {
			positionOnIso = e.sectorStart * 2048ULL + e.seekPos;
			fileSize = (s64)e.openSize;
		} else if (e.file == nullptr) {
			ERROR_LOG(Log::FileSystem, "File no longer exists (loaded savestate with different ISO?)");
			return 0;
		} else {
			positionOnIso = (u64)e.file->first_sector * BLOCK_DEVICE_SECTOR + e.seekPos;
			fileSize = e.file->size;
		}

		if ((s64)e.seekPos > fileSize) {
			WARN_LOG(Log::FileSystem, "Read starting outside of file, at %lld / %lld", (s64)e.seekPos, fileSize);
			return 0;
		}
		if ((s64)e.seekPos + size > fileSize) {
			// Clamp to the remaining size, but read what we can.
			const s64 newSize = fileSize - (s64)e.seekPos;
			// Reading beyond the file is really quite normal behavior (if return value handled correctly), so
			// not doing WARN here.
			if (newSize == 0) {
				DEBUG_LOG(Log::FileSystem, "Attempted read at end of file, 0-size read simulated");
			} else {
				DEBUG_LOG(Log::FileSystem, "Reading beyond end of file from seekPos %d, clamping size %lld to %lld", e.seekPos, size, newSize);
			}
			size = newSize;
		}

		// Okay, we have size and position, let's rock.
		block_device_read_bytes(device_, positionOnIso, (size_t)size, pointer);
		// The sector after the last one touched, for the seek-time estimate.
		const u32 secNum = (u32)(size > 0 ? (positionOnIso + size + 2047) / 2048 : positionOnIso / 2048);
		const size_t totalBytes = (size_t)size;
		if (abs((int)iso_->last_read_block - (int)secNum) > 100) {
			// This is an estimate, sometimes it takes 1+ seconds, but it definitely takes time.
			usec = 100000;
		}
		iso_->last_read_block = secNum;
		e.seekPos += (unsigned int)totalBytes;
		return (size_t)totalBytes;
	} else {
		//This shouldn't happen...
		ERROR_LOG(Log::FileSystem, "Hey, what are you doing? Reading non-open files?");
		return 0;
	}
}

size_t ISOFileSystem::WriteFile(u32 handle, const u8 *pointer, s64 size) {
	ERROR_LOG(Log::FileSystem, "Hey, what are you doing? You can't write to an ISO!");
	return 0;
}

size_t ISOFileSystem::WriteFile(u32 handle, const u8 *pointer, s64 size, int &usec) {
	ERROR_LOG(Log::FileSystem, "Hey, what are you doing? You can't write to an ISO!");
	return 0;
}

size_t ISOFileSystem::SeekFile(u32 handle, s32 position, FileMove type) {
	EntryMap::iterator iter = entries.find(handle);
	if (iter != entries.end()) {
		OpenFileEntry &e = iter->second;
		switch (type)
		{
		case FILEMOVE_BEGIN:
			e.seekPos = position;
			break;
		case FILEMOVE_CURRENT:
			e.seekPos += position;
			break;
		case FILEMOVE_END:
			if (e.isRawSector)
				e.seekPos = e.openSize + position;
			else
				e.seekPos = (unsigned int)(e.file->size + position);
			break;
		}
		return (size_t)e.seekPos;
	} else {
		//This shouldn't happen...
		ERROR_LOG(Log::FileSystem, "Hey, what are you doing? Seeking in non-open files?");
		return 0;
	}
}

PSPFileInfo ISOFileSystem::GetFileInfo(std::string filename) {
	if (filename.compare(0,8,"/sce_lbn") == 0) {
		u32 sectorStart = 0xFFFFFFFF, readSize = 0xFFFFFFFF;
		iso_parse_lbn(filename.c_str(), &sectorStart, &readSize);

		PSPFileInfo fileInfo;
		fileInfo.name = filename;
		fileInfo.exists = true;
		fileInfo.type = FILETYPE_NORMAL;
		fileInfo.size = readSize;
		fileInfo.access = 0444;
		fileInfo.startSector = sectorStart;
		fileInfo.isOnSectorSystem = true;
		fileInfo.numSectors = (readSize + BLOCK_DEVICE_SECTOR - 1) / BLOCK_DEVICE_SECTOR;
		return fileInfo;
	}

	const iso_entry_t *entry = Find(filename);
	return entry ? InfoFromEntry(entry) : PSPFileInfo();
}

PSPFileInfo ISOFileSystem::GetFileInfoByHandle(u32 handle) {
	auto iter = entries.find(handle);
	if (iter == entries.end() || !iter->second.file)
		return PSPFileInfo();
	return InfoFromEntry(iter->second.file);
}

std::vector<PSPFileInfo> ISOFileSystem::GetDirListing(std::string_view path, bool *exists) {
	std::vector<PSPFileInfo> listing;
	const iso_entry_t *dir = Find(path);
	if (exists)
		*exists = dir != nullptr;
	if (!dir) {
		ERROR_LOG(Log::FileSystem, "File '%.*s' not found", STR_VIEW(path));
		return listing;
	}
	if (dir == &iso_->whole) {
		dir = Find("/");
	}

	for (const iso_entry_t *e = dir->children; e; e = e->next) {
		// do not include the relative entries in the list
		if (!strcmp(e->name, ".") || !strcmp(e->name, ".."))
			continue;

		PSPFileInfo x = InfoFromEntry(e);
		x.sectorSize = BLOCK_DEVICE_SECTOR;
		x.numSectors = (u32)((e->size + BLOCK_DEVICE_SECTOR - 1) / BLOCK_DEVICE_SECTOR);
		listing.push_back(std::move(x));
	}
	return listing;
}

void ISOFileSystem::DoState(PointerWrap &p) {
	u32 lastReadBlock = iso_ ? iso_->last_read_block : 0;
	auto s = p.Section("ISOFileSystem", 1, 2);
	if (!s)
		return;

	int n = (int) entries.size();
	Do(p, n);

	if (p.mode == p.MODE_READ) {
		entries.clear();
		for (int i = 0; i < n; ++i) {
			u32 fd = 0;
			OpenFileEntry of;

			Do(p, fd);
			Do(p, of.seekPos);
			Do(p, of.isRawSector);
			Do(p, of.isBlockSectorMode);
			Do(p, of.sectorStart);
			Do(p, of.openSize);

			bool hasFile = false;
			Do(p, hasFile);
			if (hasFile) {
				std::string path;
				Do(p, path);
				of.file = Find(path);
				if (!of.file) {
					// Loaded against a different image. Like a file that's gone from a directory,
					// drop the handle rather than keep one that points at nothing.
					ERROR_LOG(Log::FileSystem, "Failed to reopen file while loading state: %s", path.c_str());
					continue;
				}
			} else {
				of.file = NULL;
			}

			entries[fd] = of;
		}
	} else {
		for (EntryMap::iterator it = entries.begin(), end = entries.end(); it != end; ++it) {
			OpenFileEntry &of = it->second;
			Do(p, it->first);
			Do(p, of.seekPos);
			Do(p, of.isRawSector);
			Do(p, of.isBlockSectorMode);
			Do(p, of.sectorStart);
			Do(p, of.openSize);

			bool hasFile = of.file != NULL;
			Do(p, hasFile);
			if (hasFile) {
				std::string path(iso_entry_path(of.file, nullptr, 0), '\0');
				iso_entry_path(of.file, &path[0], path.size() + 1);
				Do(p, path);
			}
		}
	}

	if (s >= 2) {
		Do(p, lastReadBlock);
	} else {
		lastReadBlock = 0;
	}
	if (iso_) {
		iso_->last_read_block = lastReadBlock;
	}
}
