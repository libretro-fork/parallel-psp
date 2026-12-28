#pragma once

#include <vector>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "Common/File/DirListing.h"

// A read-only file system in a directory or a ZIP file, for texture packs. The core's own files are in AssetC.h.

// The VFSFileReference level of abstraction is there to hold things like zip file indices,
// for fast re-open etc.

class VFSFileReference {
public:
	virtual ~VFSFileReference() {}
};

class VFSOpenFile {
public:
	virtual ~VFSOpenFile() {}
};

class VFSBackend {
public:
	virtual ~VFSBackend() {}

	// The return value should be delete[]-ed.
	virtual uint8_t *ReadFile(std::string_view path, size_t *size) = 0;

	// Slow convenience wrapper (well, we should probably change the interface).
	bool ReadFileInto(std::string_view path, std::vector<uint8_t> *buf) {
		size_t sz;
		uint8_t *data = ReadFile(path, &sz);
		if (!data) {
			return false;
		}
		buf->resize(sz);
		memcpy(buf->data(), data, sz);
		delete[] data;
		return true;
	}

	// If listing already contains files, it'll be cleared.
	virtual bool GetFileListing(std::string_view path, std::vector<File::FileInfo> *listing, const char *filter = nullptr) = 0;
	virtual VFSFileReference *GetFile(std::string_view path) = 0;
	virtual bool GetFileInfo(VFSFileReference *vfsReference, File::FileInfo *fileInfo) = 0;
	virtual void ReleaseFile(VFSFileReference *vfsReference) = 0;

	// Must write the size of the file to *size. Both backends can do this efficiently here,
	// avoiding a call to GetFileInfo.
	virtual VFSOpenFile *OpenFileForRead(VFSFileReference *vfsReference, size_t *size) = 0;
	virtual void Rewind(VFSOpenFile *vfsOpenFile) = 0;
	virtual size_t Read(VFSOpenFile *vfsOpenFile, void *buffer, size_t length) = 0;
	virtual void CloseFile(VFSOpenFile *vfsOpenFile) = 0;

	// Filter support is optional but nice to have
	virtual bool GetFileInfo(std::string_view path, File::FileInfo *info) = 0;
	virtual bool Exists(std::string_view path) {
		File::FileInfo info{};
		return GetFileInfo(path, &info) && info.exists;
	}

	virtual std::string toString() const = 0;
};
