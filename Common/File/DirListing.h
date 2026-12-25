#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "Common/File/Path.h"

namespace File {

struct FileInfo {
	std::string name;  // local name in directory
	Path fullName;

	bool exists = false;
	bool isDirectory = false;
	uint64_t size = 0;  // in bytes

	bool operator <(const FileInfo &other) const;
};

bool GetFileInfo(const Path &path, FileInfo *fileInfo);

// Hidden files are left out. Note: extensionFilter is ignored for directories, so you can recurse.
bool GetFilesInDir(const Path &directory, std::vector<FileInfo> *files, const char *extensionFilter = nullptr);

}  // namespace File
