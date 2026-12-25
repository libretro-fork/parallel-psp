#include <algorithm>
#include <cstring>

#include "Common/File/DirListing.h"
#include "Common/File/HostFile.h"
#include "Common/Log.h"
#include "Common/StringUtils.h"

namespace File {

static void FromHost(FileInfo *info, const host_file_info_t &host) {
	info->exists = true;
	info->isDirectory = host.is_directory;
	info->size = host.size;
}

bool GetFileInfo(const Path &path, FileInfo *fileInfo) {
	host_file_info_t info;
	fileInfo->exists = host_file_info(path.c_str(), &info);
	if (!fileInfo->exists) {
		fileInfo->size = 0;
		fileInfo->isDirectory = false;
		return false;
	}
	fileInfo->fullName = path;
	FromHost(fileInfo, info);
	return true;
}

bool FileInfo::operator <(const FileInfo & other) const {
	if (isDirectory != other.isDirectory)
		return isDirectory;
	return strcasecmp(name.c_str(), other.name.c_str()) < 0;
}

// Whether the extension, without its dot, is one of those in filter, which have a ':' after or between them.
static bool IsInFilter(std::string_view filter, std::string_view extension) {
	while (!filter.empty()) {
		const size_t end = std::min(filter.find(':'), filter.size());
		if (filter.substr(0, end) == extension)
			return true;
		filter.remove_prefix(std::min(end + 1, filter.size()));
	}
	return false;
}

bool GetFilesInDir(const Path &directory, std::vector<FileInfo> *files, const char *filter) {
	host_dir_t dir;
	host_file_info_t host;
	char path[HOST_PATH_SIZE];
	if (truncate_cpy(path, directory.c_str()) < directory.size() || !host_dir_open(&dir, path, sizeof(path)))
		return false;
	while (host_dir_next(&dir, &host)) {
		// Dotfiles, and "." and "..".
		if (dir.name[0] == '.')
			continue;
		FileInfo info;
		info.name = dir.name;
		info.fullName = Path(path);
		FromHost(&info, host);
		if (!info.isDirectory && filter) {
			const std::string extension = info.fullName.GetFileExtension();
			if (!extension.empty() && !IsInFilter(filter, std::string_view(extension).substr(1)))
				continue;
		}
		files->push_back(std::move(info));
	}
	host_dir_close(&dir);
	std::sort(files->begin(), files->end());
	return true;
}

}  // namespace File
