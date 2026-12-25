// Copyright (C) 2003 Dolphin Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official SVN repository and contact information can be found at
// http://code.google.com/p/dolphin-emu/

#include <cstring>

#include <file/file_path.h>

#include "Common/File/FileUtil.h"
#include "Common/File/HostFile.h"
#include "Common/Log.h"
#include "Common/SysError.h"

namespace File {

void InitLibretroVFS(const struct retro_vfs_interface_info *vfs) noexcept {
	filestream_vfs_init(vfs);
	path_vfs_init(vfs);
}

FILE *OpenCFile(const Path &path, const char *mode) {
	const bool append = mode[0] == 'a';
	if (path.empty() || (mode[0] != 'r' && mode[0] != 'w' && !append) || strchr(mode, '+')) {
		ERROR_LOG(Log::IO, "OpenCFile(%s): Mode not yet supported (libretro vfs): %s", path.c_str(), mode);
		return nullptr;
	}
	unsigned access = RETRO_VFS_FILE_ACCESS_READ;
	if (mode[0] != 'r') {
		access = RETRO_VFS_FILE_ACCESS_WRITE;
		if (append && Exists(path))
			access |= RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING;
	}
	FILE *f = filestream_open(path.c_str(), access, RETRO_VFS_FILE_ACCESS_HINT_NONE);
	INFO_LOG(Log::IO, "OpenCFile(%s): Opening content file for %s (libretro vfs): %s", path.c_str(), mode[0] == 'r' ? "read" : "write", f ? "ok" : "null");
	if (f && append) {
		Fseek(f, 0, SEEK_END);
	}
	return f;
}

bool Exists(const Path &path) {
	return path_is_valid(path.c_str());
}

bool IsDirectory(const Path &path) {
	return path_is_directory(path.c_str());
}

bool Delete(const Path &path) {
	return host_delete_file(path.c_str());
}

bool DeleteDirRecursively(const Path &path) {
	char buffer[HOST_PATH_SIZE];
	if (path.size() >= sizeof(buffer))
		return false;
	memcpy(buffer, path.c_str(), path.size() + 1);
	return host_delete_dir(buffer, sizeof(buffer));
}

bool CreateFullPath(const Path &path) {
	if (path.empty()) {
		ERROR_LOG(Log::IO, "Can't create an empty path");
		return false;
	}
	return host_make_dir(path.c_str());
}

bool Rename(const Path &from, const Path &to) {
	return host_rename(from.c_str(), to.c_str());
}

static uint64_t GetFileSize(FILE *f) {
	const int64_t size = filestream_get_size(f);
	return size < 0 ? 0 : size;
}

int Fseek(FILE *file, int64_t offset, int whence) {
	switch (whence) {
	case SEEK_CUR:
		whence = RETRO_VFS_SEEK_POSITION_CURRENT;
		break;
	case SEEK_END:
		whence = RETRO_VFS_SEEK_POSITION_END;
		break;
	default:
		whence = RETRO_VFS_SEEK_POSITION_START;
		break;
	}
	return filestream_seek(file, offset, whence) != 0 ? -1 : 0;
}

int64_t Ftell(FILE *file) {
	return filestream_tell(file);
}

IOFile::IOFile(const Path &filename, const char openmode[]) {
	Open(filename, openmode);
}

IOFile::~IOFile() {
	Close();
}

bool IOFile::Open(const Path& filename, const char openmode[])
{
	Close();
	m_file = File::OpenCFile(filename, openmode);
	m_good = IsOpen();
	return m_good;
}

bool IOFile::Close()
{
	if (!IsOpen() || 0 != fclose(m_file))
		m_good = false;

	m_file = NULL;
	return m_good;
}

uint64_t IOFile::GetSize()
{
	if (IsOpen())
		return File::GetFileSize(m_file);
	else
		return 0;
}

bool IOFile::Seek(int64_t off, int origin)
{
	if (!IsOpen() || 0 != Fseek(m_file, off, origin))
		m_good = false;

	return m_good;
}

bool ReadFileToStringOptions(bool textFile, bool allowShort, const Path &filename, std::string *str) {
	FILE *f = File::OpenCFile(filename, textFile ? "r" : "rb");
	if (!f)
		return false;
	// Warning: some files, like in /sys/, may return a fixed size like 4096.
	size_t len = (size_t)File::GetFileSize(f);
	bool success;
	if (len == 0) {
		// Just read until we can't read anymore.
		size_t totalSize = 1024;
		size_t totalRead = 0;
		do {
			totalSize *= 2;
			str->resize(totalSize);
			totalRead += fread(&(*str)[totalRead], 1, totalSize - totalRead, f);
		} while (totalRead == totalSize);
		str->resize(totalRead);
		success = true;
	} else {
		str->resize(len);
		size_t totalRead = fread(&(*str)[0], 1, len, f);
		str->resize(totalRead);
		// Allow less, because some system files will report incorrect lengths.
		// Also, when reading text with CRLF, the read length may be shorter.
		if (textFile) {
			// totalRead doesn't take \r into account since they might be skipped in this mode.
			// So let's just ask how far the cursor got.
			totalRead = Ftell(f);
		}
		success = allowShort ? (totalRead <= len) : (totalRead == len);
	}
	fclose(f);
	return success;
}

uint8_t *ReadLocalFile(const Path &filename, size_t *size) {
	FILE *file = File::OpenCFile(filename, "rb");
	if (!file) {
		*size = 0;
		return nullptr;
	}
	const int64_t f_size = filestream_get_size(file);
	if (f_size < 0) {
		*size = 0;
		fclose(file);
		return nullptr;
	}
	// NOTE: If you find up to ~10-ish memory leaks from here, with very varying sizes, it might be the VFPU LUTs.
	uint8_t *contents = new uint8_t[f_size + 1];
	if (fread(contents, 1, f_size, file) != f_size) {
		delete[] contents;
		contents = nullptr;
		*size = 0;
	} else {
		contents[f_size] = 0;
		*size = f_size;
	}
	fclose(file);
	return contents;
}

bool WriteStringToFile(bool text_file, std::string_view str, const Path &filename) {
	FILE *f = File::OpenCFile(filename, text_file ? "w" : "wb");
	if (!f)
		return false;
	size_t len = str.size();
	if (len != fwrite(str.data(), 1, str.size(), f))
	{
		fclose(f);
		return false;
	}
	fclose(f);
	return true;
}

bool WriteDataToFile(bool text_file, const void* data, size_t size, const Path &filename) {
	FILE *f = File::OpenCFile(filename, text_file ? "w" : "wb");
	if (!f)
		return false;
	if (size != fwrite(data, 1, size, f))
	{
		fclose(f);
		return false;
	}
	fclose(f);
	return true;
}

}  // namespace File
