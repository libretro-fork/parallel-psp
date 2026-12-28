// Copyright (c) 2016- PPSSPP Project.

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

#include "ppsspp_config.h"

#include <cstring>
#include <memory>

#include "ext/basis_universal/basisu_transcoder.h"
#include <encodings/xxh3.h>
#include <encodings/xxh32.h>
#include <encodings/xxh64.h>

#include "Common/Data/Format/IniRead.h"
#include "Common/Data/Format/PNGLoad.h"
#include "Common/Data/Text/Translate.h"
#include "Common/File/VFS/DirectoryReader.h"
#include "Common/File/VFS/ZipFileReader.h"
#include "Common/File/FileUtil.h"
#include "Common/File/VFS/VFS.h"
#include "Core/Util/SafePath.h"
#include "Core/Util/PathC.h"
#include "Common/StringUtils.h"
#include "Common/System/OSD.h"
#include "Common/Thread/Workers.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "Core/PSPLoaders.h"
#include "GPU/Common/TextureReplacer.h"
#include "GPU/Common/TextureDecoder.h"

static const char *const INI_FILENAME = "textures.ini";
static const std::string ZIP_FILENAME = "textures.zip";
static const int VERSION = 1;
static const double MAX_CACHE_SIZE = 4.0;

// basisu only needs to be initialized once, to build some tables. This global is enough to track that.
// Doesn't need to be deinited.
static bool basisu_initialized = false;

static void ScanForHashNamedFiles(VFSBackend *dir, std::map<ReplacementCacheKey, std::map<int, std::string>> *filenameMap);
static void ComputeAliasMap(std::unordered_map<ReplacementCacheKey, std::string> *aliases, const std::map<ReplacementCacheKey, std::map<int, std::string>> &filenameMap);

TextureReplacer::TextureReplacer(Draw::DrawContext *draw) {
	if (!basisu_initialized) {
		basist::basisu_transcoder_init();
		basisu_initialized = true;
	}

	// We don't want to keep the draw object around, so extract the info we need.
	// In tests, draw may be null; formats then just default to unsupported.
	if (draw) {
		if (draw->GetDataFormatSupport(Draw::DataFormat::BC3_UNORM_BLOCK)) formatSupport_.bc123 = true;
		if (draw->GetDataFormatSupport(Draw::DataFormat::ASTC_4x4_UNORM_BLOCK)) formatSupport_.astc = true;
		if (draw->GetDataFormatSupport(Draw::DataFormat::BC7_UNORM_BLOCK)) formatSupport_.bc7 = true;
		if (draw->GetDataFormatSupport(Draw::DataFormat::ETC2_R8G8B8_UNORM_BLOCK)) formatSupport_.etc2 = true;
	}
}

TextureReplacer::~TextureReplacer() {
	for (const auto &iter : levelCache_) {
		delete iter.second;
	}
	delete vfs_;
}

bool TextureReplacer::LoadPackForTesting(const Path &basePath, std::string *error) {
	basePath_ = basePath;
	gameID_ = "";
	replaceEnabled_ = true;
	replaceEnabled_ = LoadIni(error, false);
	return replaceEnabled_;
}

void TextureReplacer::NotifyConfigChanged() {
	gameID_ = game_id();

	bool wasReplaceEnabled = replaceEnabled_;
	replaceEnabled_ = g_Config.bReplaceTextures;
	if (replaceEnabled_) {
		char path[2048];
		psp_directory("TEXTURES", path, sizeof(path));
		basePath_ = Path(path) / gameID_;
		replaceEnabled_ = File::IsDirectory(basePath_);
	}

	if (!replaceEnabled_ && wasReplaceEnabled) {
		DeleteVFS();
		Decimate(ReplacerDecimateMode::ALL);
	} else if (!wasReplaceEnabled && replaceEnabled_) {
		std::string error;
		replaceEnabled_ = LoadIni(&error);
		if (!error.empty() && !replaceEnabled_) {
			ERROR_LOG(Log::G3D, "ERROR: %s", error.c_str());
			osd_message(error.c_str(), "");
		}
	}
}

void TextureReplacer::DeleteVFS() {
	// Everything in levelCache_ uses the VFS, and may have a load task running against it.
	for (auto &repl : levelCache_) {
		repl.second->Unload();
	}
	delete vfs_;
	vfs_ = nullptr;
}

bool TextureReplacer::LoadIni(std::string *error, bool notify) {
	textureHash_ = ReplacedTextureHash::QUICK;
	aliases_.clear();
	hashranges_.clear();
	filtering_.clear();
	reducehashranges_.clear();
	// These hold what the old ini said about each texture, including "no replacement" markers.
	// Only references go, the textures stay in levelCache_.
	cache_.clear();

	ignoreAddress_ = false;
	reduceHash_ = false;
	reduceHashGlobalValue = 0.5;

	DeleteVFS();

	Path zipPath = basePath_ / ZIP_FILENAME;

	// First, check for textures.zip, which is used to reduce IO.
	VFSBackend *dir = ZipFileReader::Create(zipPath, "", false);
	if (!dir) {
		INFO_LOG(Log::TexReplacement, "%s wasn't a zip file - opening the directory %s instead.", zipPath.c_str(), basePath_.c_str());
		vfsIsZip_ = false;
		dir = new DirectoryReader(basePath_);
	} else {
		vfsIsZip_ = true;
	}

	size_t iniSize = 0;
	const std::unique_ptr<uint8_t[]> ini(dir->ReadFile(INI_FILENAME, &iniSize));

	if (ini) {
		if (!LoadIniValues((const char *)ini.get(), dir, false, error)) {
			delete dir;
			return false;
		}

		// Allow overriding settings per game id.
		char overrideName[512];
		if (ini_get((const char *)ini.get(), "games", gameID_.c_str(), overrideName, sizeof(overrideName))) {
			const std::string overrideFilename = overrideName;
			if (overrideFilename == "true") {
				// Ignore it
			} else if (path_has_parent(overrideFilename.data(), overrideFilename.size())) {
				// Same reason the [hashes] filenames are checked: for a directory-backed pack,
				// DirectoryReader resolves this against the pack directory, so "../.." reaches
				// anything on disk. Third-party packs are just downloads.
				*error = "Override ini name must stay inside the pack: '" + overrideFilename + "'";
				ERROR_LOG(Log::TexReplacement, "%s", error->c_str());
				delete dir;
				return false;
			} else if (!overrideFilename.empty() && overrideFilename != INI_FILENAME) {
				const std::unique_ptr<uint8_t[]> overrideIni(dir->ReadFile(overrideFilename, &iniSize));
				if (!overrideIni) {
					*error = "Loading override ini failed: '" + overrideFilename + "'";
					ERROR_LOG(Log::TexReplacement, "Failed to load extra texture ini: '%s'", overrideFilename.c_str());
					// Since this error is most likely to occure for texture pack creators, let's just bail here
					// so that the creator is more likely to look in the logs for what happened.
					delete dir;
					return false;
				}

				INFO_LOG(Log::TexReplacement, "Loading extra texture ini: %s", overrideFilename.c_str());
				if (!LoadIniValues((const char *)overrideIni.get(), nullptr, true, error)) {
					*error = "Override: " + *error;
					delete dir;
					return false;
				}
			}
		}
	} else {
		if (vfsIsZip_) {
			// We don't accept zip files without inis.
			ERROR_LOG(Log::TexReplacement, "Texture pack lacking ini file: %s", basePath_.c_str());
			*error = "Zip files without ini files will not load";
			delete dir;
			return false;
		} else {
			if (replaceEnabled_) {
				WARN_LOG(Log::TexReplacement, "Texture pack lacking ini file: %s  Proceeding with only hash-named textures in the root.", basePath_.c_str());
			}
			// Do what we can do anyway: Scan for textures and build the map.
			std::map<ReplacementCacheKey, std::map<int, std::string>> filenameMap;
			ScanForHashNamedFiles(dir, &filenameMap);

			if (filenameMap.empty()) {
				WARN_LOG(Log::TexReplacement, "No replacement textures found.");
				delete dir;
				return false;
			}

			ComputeAliasMap(&aliases_, filenameMap);
		}
	}

	if (replaceEnabled_ && notify) {
		osd_message(translate_graphics("Texture replacement pack activated", NULL), "");
	}

	vfs_ = dir;

	// If we have stuff loaded from before, need to update the vfs pointers to avoid
	// crash on exit. The actual problem is that we tend to call LoadIni a little too much...
	for (auto &repl : levelCache_) {
		repl.second->vfs_ = vfs_;
	}

	if (replaceEnabled_) {
		if (vfsIsZip_) {
			INFO_LOG(Log::TexReplacement, "Texture pack activated from '%s'", (basePath_ / ZIP_FILENAME).c_str());
		} else {
			INFO_LOG(Log::TexReplacement, "Texture pack activated from '%s'", basePath_.c_str());
		}
	}

	// The ini doesn't have to exist for the texture directory or zip to be valid.
	return true;
}

static void ScanForHashNamedFiles(VFSBackend *dir, std::map<ReplacementCacheKey, std::map<int, std::string>> *filenameMap) {
	// Scan the root of the texture folder/zip and preinitialize the hash map.
	// TODO: Could put VFSFileReference into the map...
	std::vector<File::FileInfo> filesInRoot;
	dir->GetFileListing("", &filesInRoot, nullptr);
	for (auto file : filesInRoot) {
		if (file.isDirectory)
			continue;
		if (file.name.empty() || file.name[0] == '.')
			continue;
		Path path(file.name);
		std::string ext = path.GetFileExtension();

		std::string hash = file.name.substr(0, file.name.size() - ext.size());
		if (!((hash.size() >= 26 && hash.size() <= 27 && hash[24] == '_') || hash.size() == 24)) {
			continue;
		}
		// OK, it's hash-like enough to try to parse it into the map.
		if (equalsNoCase(ext, ".ktx2") || equalsNoCase(ext, ".png") || equalsNoCase(ext, ".dds") || equalsNoCase(ext, ".zim")) {
			ReplacementCacheKey key(0, 0);
			int level = 0;  // sscanf might fail to pluck the level, but that's ok, we default to 0. sscanf doesn't write to non-matched outputs.
			if (sscanf(hash.c_str(), "%16llx%8x_%d", &key.cachekey, &key.hash, &level) >= 1) {
				// INFO_LOG(Log::TexReplacement, "hash-like file in root, adding: %s", file.name.c_str());
				(*filenameMap)[key][level] = file.name;
			}
		}
	}
}

static void ComputeAliasMap(std::unordered_map<ReplacementCacheKey, std::string> *aliases, const std::map<ReplacementCacheKey, std::map<int, std::string>> &filenameMap) {
	for (auto &pair : filenameMap) {
		std::string alias;
		int mipIndex = 0;
		for (auto &level : pair.second) {
			if (level.first == mipIndex) {
				alias += level.second + "|";
				mipIndex++;
			} else {
				WARN_LOG(Log::TexReplacement, "Non-sequential mip index %d, breaking. filenames=%s", level.first, level.second.c_str());
				break;
			}
		}
		if (alias == "|") {
			alias.clear();  // marker for no replacement
		}
		// Replace any '\' with '/', to be safe and consistent. Since these are from the ini file, we do this on all platforms.
		for (auto &c : alias) {
			if (c == '\\') {
				c = '/';
			}
		}
		(*aliases)[pair.first] = alias;
	}
}

static void ReadBool(const char *ini, const char *key, bool *value) {
	char text[8];
	if (!ini_get(ini, "options", key, text, sizeof(text)))
		return;
	if (!strcmp(text, "1") || !strcasecmp(text, "true"))
		*value = true;
	else if (!strcmp(text, "0") || !strcasecmp(text, "false"))
		*value = false;
}

static void ReadInt(const char *ini, const char *key, int *value) {
	char text[16];
	if (ini_get(ini, "options", key, text, sizeof(text)))
		sscanf(text, "%d", value);
}

bool TextureReplacer::LoadIniValues(const char *ini, VFSBackend *dir, bool isOverride, std::string *error) {
	INFO_LOG(Log::G3D, "Loading ini values...");

	char hash[32];
	if (!ini_get(ini, "options", "hash", hash, sizeof(hash))) {
		*error = "textures.ini: Hash type not specified";
		return false;
	}
	if (strcasecmp(hash, "quick") == 0) {
		textureHash_ = ReplacedTextureHash::QUICK;
	} else if (strcasecmp(hash, "xxh32") == 0) {
		textureHash_ = ReplacedTextureHash::XXH32;
	} else if (strcasecmp(hash, "xxh64") == 0) {
		textureHash_ = ReplacedTextureHash::XXH64;
	} else if (!isOverride || hash[0]) {
		*error = std::string("textures.ini: Unsupported hash type: ") + hash;
		return false;
	}

	ReadBool(ini, "ignoreAddress", &ignoreAddress_);
	// Multiplies sizeInRAM/bytesPerLine in XXHASH by 0.5.
	ReadBool(ini, "reduceHash", &reduceHash_);
	ReadInt(ini, "skipLastDXT1Blocks128x64", &skipLastDXT1Blocks128x64_);
	ReadInt(ini, "skipLastDXT1Blocks128x128", &skipLastDXT1Blocks128x128_);
	if (reduceHash_ && textureHash_ == ReplacedTextureHash::QUICK) {
		reduceHash_ = false;
		ERROR_LOG(Log::TexReplacement, "Texture Replacement: reduceHash option requires safer hash, use xxh32 or xxh64 instead.");
	}

	if (ignoreAddress_ && textureHash_ == ReplacedTextureHash::QUICK) {
		ignoreAddress_ = false;
		ERROR_LOG(Log::TexReplacement, "Texture Replacement: ignoreAddress option requires safer hash, use xxh32 or xxh64 instead.");
	}

	int version = 0;
	ReadInt(ini, "version", &version);
	if (version > VERSION) {
		ERROR_LOG(Log::TexReplacement, "Unsupported texture replacement version %d, trying anyway", version);
	}

	std::map<ReplacementCacheKey, std::map<int, std::string>> filenameMap;
	if (dir) {
		ScanForHashNamedFiles(dir, &filenameMap);
	}

	ini_reader_t line;
	ini_start(&line, ini);
	while (ini_next(&line)) {
		if (!strcasecmp(line.section, "hashes")) {
			// Format: hashname = filename.png
			ReplacementCacheKey key(0, 0);
			// sscanf might fail to pluck the level if omitted from the line, but that's ok, we default level to 0.
			// sscanf doesn't write to non-matched outputs.
			int level = 0;
			if (sscanf(line.key, "%16llx%8x_%d", &key.cachekey, &key.hash, &level) < 1) {
				ERROR_LOG(Log::TexReplacement, "Unsupported syntax under [hashes], ignoring: %s = ", line.key);
			} else if (path_has_parent(line.value, strlen(line.value))) {
				// Reject path traversal: a "../" component could make us read files outside the texture pack directory.
				ERROR_LOG(Log::TexReplacement, "Ignoring texture filename with parent dir component: %s", line.value);
			} else {
				// We allow empty filenames, to mark textures that are to stay.
				filenameMap[key][level] = line.value;
			}
		} else if (!strcasecmp(line.section, "hashranges")) {
			// Format: addr,w,h = newW,newH
			ParseHashRange(line.key, line.value);
		} else if (!strcasecmp(line.section, "filtering")) {
			// Format: hashname = nearest or linear
			ParseFiltering(line.key, line.value);
		} else if (!strcasecmp(line.section, "reducehashranges")) {
			// Format: w,h = reducehashvalues
			ParseReduceHashRange(line.key, line.value);
		}
	}

	// Now, translate the filenameMap to the final aliasMap.
	ComputeAliasMap(&aliases_, filenameMap);
	return true;
}

// All of the text has to be numbers with a comma in between, exactly that many. Decimal, or hexadecimal with 0x.
static bool ParseNumbers(const char *text, u32 *numbers, int count) {
	for (int i = 0; i < count; i++) {
		char *end;
		errno = 0;
		const unsigned long long number = strtoull(text, &end, 0);
		if (end == text || errno == ERANGE || number > 0xFFFFFFFFULL || *end != (i + 1 < count ? ',' : '\0'))
			return false;
		numbers[i] = (u32)number;
		text = end + 1;
	}
	return true;
}

void TextureReplacer::ParseHashRange(const char *key, const char *value) {
	// Allow addr not starting with 0x, for consistency.
	char keyText[64];
	snprintf(keyText, sizeof(keyText), "%s%s", key[0] == '0' && (key[1] == 'x' || key[1] == 'X') ? "" : "0x", key);

	u32 from[3], to[2];
	if (!ParseNumbers(keyText, from, 3) || !ParseNumbers(value, to, 2)) {
		ERROR_LOG(Log::TexReplacement, "Ignoring invalid hashrange %s = %s, format is 0x12345678,512,512 = 512,512", key, value);
		return;
	}
	const u32 addr = from[0], fromW = from[1], fromH = from[2], toW = to[0], toH = to[1];

	if (toW > fromW || toH > fromH) {
		ERROR_LOG(Log::TexReplacement, "Ignoring invalid hashrange %s = %s, range bigger than source", key, value);
		return;
	}

	if (toW == 0 || toH == 0) {
		// These end up as desc_.newW/newH, which ReplacedTexture::Prepare divides by.
		ERROR_LOG(Log::TexReplacement, "Ignoring invalid hashrange %s = %s, range is empty", key, value);
		return;
	}

	const u64 rangeKey = ((u64)addr << 32) | ((u64)fromW << 16) | fromH;
	hashranges_[rangeKey] = WidthHeightPair(toW, toH);
}

void TextureReplacer::ParseFiltering(const char *key, const char *value) {
	ReplacementCacheKey itemKey(0, 0);
	if (sscanf(key, "%16llx%8x", &itemKey.cachekey, &itemKey.hash) >= 1) {
		if (!strcasecmp(value, "nearest")) {
			filtering_[itemKey] = TEX_FILTER_FORCE_NEAREST;
		} else if (!strcasecmp(value, "linear")) {
			filtering_[itemKey] = TEX_FILTER_FORCE_LINEAR;
		} else if (!strcasecmp(value, "auto")) {
			filtering_[itemKey] = TEX_FILTER_AUTO;
		} else {
			ERROR_LOG(Log::TexReplacement, "Unsupported syntax under [filtering]: %s", value);
		}
	} else {
		ERROR_LOG(Log::TexReplacement, "Unsupported syntax under [filtering]: %s", key);
	}
}

void TextureReplacer::ParseReduceHashRange(const char *key, const char *value) {
	u32 size[2];
	char *end;
	const float rhashvalue = strtof(value, &end);
	if (!ParseNumbers(key, size, 2) || end == value) {
		ERROR_LOG(Log::TexReplacement, "Ignoring invalid reducehashrange %s = %s, format is 512,512 = 0.5", key, value);
		return;
	}

	if (rhashvalue == 0) {
		ERROR_LOG(Log::TexReplacement, "Ignoring invalid reducehashrange %s = %s, reducehashvalue can't be 0", key, value);
		return;
	}

	const u64 reducerangeKey = ((u64)size[0] << 16) | size[1];
	reducehashranges_[reducerangeKey] = rhashvalue;
}

u32 TextureReplacer::ComputeHash(u32 addr, int bufw, int w, int h, bool swizzled, GETextureFormat fmt, u16 maxSeenV) {
	_dbg_assert_msg_(replaceEnabled_, "Replacement not enabled");

	// TODO: Take swizzled into account, like in ComputeTextureHash().
	// Note: Currently, only the MLB games are known to need this.

	if (!LookupHashRange(addr, w, h, &w, &h)) {
		// There wasn't any hash range, let's fall back to maxSeenV logic.
		if (h == 512 && maxSeenV < 512 && maxSeenV != 0) {
			h = (int)maxSeenV;
		}
	}

	const u8 *checkp = GetPointerUnchecked(addr);

	float reduceHashSize = 1.0f;
	if (reduceHash_) {
		reduceHashSize = LookupReduceHashRange(w, h);
		// default to reduceHashGlobalValue which default is 0.5
	}
	// It's a reduction factor and comes from the pack's ini, so don't let it hash more than the texture.
	reduceHashSize = std::clamp(reduceHashSize, 0.0f, 1.0f);

	if (bufw <= w) {
		// We can assume the data is contiguous.  These are the total used pixels.
		const u32 totalPixels = bufw * h + (w - bufw);
		u32 sizeInRAM = (textureBitsPerPixel[fmt] * totalPixels) / 8 * reduceHashSize;

		// Sanity check: Ignore textures that are at the end of RAM.
		if (MaxSizeAtAddress(addr) < sizeInRAM) {
			ERROR_LOG(Log::G3D, "Can't hash a %d bytes textures at %08x - end point is outside memory", sizeInRAM, addr);
			return 0;
		}

		// Hack for Yu Gi Oh texture hashing problem. See issue #19714
		if (skipLastDXT1Blocks128x64_ && fmt == GE_TFMT_DXT1 && w == 128 && h == 64) {
			// Skip the last few blocks as specified.
			sizeInRAM -= 8 * skipLastDXT1Blocks128x64_;
		}
		if (skipLastDXT1Blocks128x128_ && fmt == GE_TFMT_DXT1 && w == 128 && h == 128) {
			sizeInRAM -= 8 * skipLastDXT1Blocks128x128_;
		}

		switch (textureHash_) {
		case ReplacedTextureHash::QUICK:
			return StableQuickTexHash(checkp, sizeInRAM);
		case ReplacedTextureHash::XXH32:
			return xxh32(checkp, sizeInRAM, 0xBACD7814);
		case ReplacedTextureHash::XXH64:
			return xxh64(checkp, sizeInRAM, 0xBACD7814);
		default:
			return 0;
		}
	} else {
		// We have gaps.  Let's hash each row and sum.
		const u32 bytesPerLine = (textureBitsPerPixel[fmt] * w) / 8 * reduceHashSize;
		const u32 stride = (textureBitsPerPixel[fmt] * bufw) / 8;

		// Same sanity check as the contiguous path above - the rows are strided, so this is the
		// span we actually touch. Without it, a large h walks far past the end of the region.
		const u32 sizeInRAM = h > 0 ? (h - 1) * stride + bytesPerLine : 0;
		if (MaxSizeAtAddress(addr) < sizeInRAM) {
			ERROR_LOG(Log::G3D, "Can't hash a %d bytes texture at %08x - end point is outside memory", sizeInRAM, addr);
			return 0;
		}

		u32 result = 0;
		switch (textureHash_) {
		case ReplacedTextureHash::QUICK:
			for (int y = 0; y < h; ++y) {
				u32 rowHash = StableQuickTexHash(checkp, bytesPerLine);
				result = (result * 11) ^ rowHash;
				checkp += stride;
			}
			break;

		case ReplacedTextureHash::XXH32:
			for (int y = 0; y < h; ++y) {
				u32 rowHash = xxh32(checkp, bytesPerLine, 0xBACD7814);
				result = (result * 11) ^ rowHash;
				checkp += stride;
			}
			break;

		case ReplacedTextureHash::XXH64:
			for (int y = 0; y < h; ++y) {
				u32 rowHash = xxh64(checkp, bytesPerLine, 0xBACD7814);
				result = (result * 11) ^ rowHash;
				checkp += stride;
			}
			break;

		default:
			break;
		}

		return result;
	}
}

ReplacedTexture *TextureReplacer::FindReplacement(ReplacementCacheKey replacementKey, int w, int h) {
	if (!replaceEnabled_) {
		return nullptr;
	}

	auto it = cache_.find(replacementKey);
	if (it != cache_.end()) {
		return it->second.texture;
	}

	ReplacementDesc desc;
	desc.newW = w;
	desc.newH = h;
	desc.w = w;
	desc.h = h;
	desc.cacheKey = replacementKey;
	desc.forceFiltering = (TextureFiltering)0;  // invalid value

	// Hash ranges are per address even with ignoreAddress, since ComputeHash applies them.
	LookupHashRange(replacementKey.Address(), w, h, &desc.newW, &desc.newH);

	// cache_ stays keyed by the full key. ignoreAddress only affects finding the files.
	ReplacementCacheKey lookupKey = replacementKey;
	if (ignoreAddress_) {
		lookupKey.ZeroAddress();
	}

	bool foundAlias = false;
	bool ignored = false;
	std::string hashfiles = LookupHashFile(lookupKey, &foundAlias, &ignored);

	// Early-out for ignored textures, let's not bother even starting a thread task.
	if (ignored) {
		// WARN_LOG(Log::TexReplacement, "Not found/ignored: %s (%d, %d)", hashfiles.c_str(), (int)foundReplacement, (int)ignored);
		// Insert an entry into the cache for faster lookup next time.
		ReplacedTextureRef ref{};
		cache_.emplace(std::make_pair(replacementKey, ref));
		return nullptr;
	}

	FindFiltering(lookupKey, &desc.forceFiltering);

	if (foundAlias) {
		desc.logId = hashfiles;
		SplitString(hashfiles, '|', desc.filenames);
		desc.hashfiles = hashfiles;
	} else {
		DEBUG_LOG(Log::TexReplacement, "Replacement not found in alias list - skipping!");
		// Not found in the alias map.
		//
		// Since we've added aliases generated from the file listing, if we didn't found an alias, that means that
		// we shouldn't replace this texture. Add a marker to cache_.
		ReplacedTextureRef ref{};
		cache_.emplace(std::make_pair(replacementKey, ref));
		return nullptr;
	}

	_dbg_assert_(!hashfiles.empty());
	// OK, we might already have a matching texture. Textures sharing files can still differ in how
	// they're scaled and filtered, so those go in the level cache key too.
	std::string levelKey = StringFromFormat("%s#%dx%d>%dx%d#%d", hashfiles.c_str(), desc.w, desc.h, desc.newW, desc.newH, (int)desc.forceFiltering);
	auto iter = levelCache_.find(levelKey);
	if (iter != levelCache_.end()) {
		// Insert an entry into the cache for faster lookup next time.
		ReplacedTextureRef ref;
		ref.hashfiles = levelKey;
		ref.texture = iter->second;
		cache_.emplace(std::make_pair(replacementKey, ref));
		return iter->second;
	}

	// Final path - we actually need a new replacement texture, because we haven't seen "hashfiles" before.
	desc.basePath = basePath_;
	desc.formatSupport = formatSupport_;

	ReplacedTexture *texture = new ReplacedTexture(vfs_, desc);

	ReplacedTextureRef ref;
	ref.hashfiles = levelKey;
	ref.texture = texture;
	cache_.emplace(std::make_pair(replacementKey, ref));

	levelCache_.emplace(std::make_pair(levelKey, texture));
	return texture;
}

void TextureReplacer::Decimate(ReplacerDecimateMode mode) {
	// Allow replacements to be cached for a long time, although they're large. In seconds of 60 frames.
	double age = 1800.0;
	if (mode == ReplacerDecimateMode::FORCE_PRESSURE) {
		age = 90.0;
	} else if (mode == ReplacerDecimateMode::ALL) {
		age = 0.0;
	} else if (lastTextureCacheSizeGB_ > 1.0) {
		double pressure = std::min(MAX_CACHE_SIZE, lastTextureCacheSizeGB_) / MAX_CACHE_SIZE;
		// Get more aggressive the closer we are to the max.
		age = 90.0 + (1.0 - pressure) * 1710.0;
	}

	const uint32_t ageFrames = (uint32_t)(age * 60.0);
	size_t totalSize = 0;
	for (auto &item : levelCache_) {
		// Skips levels still being loaded: only ACTIVE ones are done with their data.
		item.second->PurgeIfUnusedFor(frame_, ageFrames);
		if (item.second->State() == ReplacementState::ACTIVE) {
			totalSize += item.second->GetTotalDataSize();  // TODO: Make something better.
		}
		// don't actually delete the items here, just clean out the data.
	}

	double totalSizeGB = totalSize / (1024.0 * 1024.0 * 1024.0);
	if (totalSizeGB >= 1.0) {
		WARN_LOG(Log::TexReplacement, "Decimated replacements older than %fs, currently using %f GB of RAM", age, totalSizeGB);
	}
	lastTextureCacheSizeGB_ = totalSizeGB;
}

template <typename Value>
static typename std::unordered_map<ReplacementCacheKey, Value>::const_iterator LookupWildcard(const std::unordered_map<ReplacementCacheKey, Value> &map, ReplacementCacheKey key, bool ignoreAddress) {
	u64 cachekey = key.CacheKey();
	u32 hash = key.ContentsHash();

	auto alias = map.find(key);
	if (alias != map.end())
		return alias;

	// Also check for a few more aliases with zeroed portions:
	// Only clut hash (very dangerous in theory, in practice not more than missing "just" data hash)
	key.cachekey = cachekey & 0xFFFFFFFFULL;
	key.hash = 0;
	alias = map.find(key);
	if (alias != map.end())
		return alias;

	if (!ignoreAddress) {
		// No data hash.
		key.cachekey = cachekey;
		key.hash = 0;
		alias = map.find(key);
		if (alias != map.end())
			return alias;
	}

	// No address.
	key.cachekey = cachekey & 0xFFFFFFFFULL;
	key.hash = hash;
	alias = map.find(key);
	if (alias != map.end())
		return alias;

	if (!ignoreAddress) {
		// Address, but not clut hash (in case of garbage clut data.)
		key.cachekey = cachekey & ~0xFFFFFFFFULL;
		key.hash = hash;
		alias = map.find(key);
		if (alias != map.end())
			return alias;
	}

	if (!ignoreAddress) {
		// Address Only.
		key.cachekey = cachekey & ~0xFFFFFFFFULL;
		key.hash = 0;
		alias = map.find(key);
		if (alias != map.end())
			return alias;
	}

	// Anything with this data hash (a little dangerous.)
	key.cachekey = 0;
	key.hash = hash;
	return map.find(key);
}

bool TextureReplacer::FindFiltering(ReplacementCacheKey replacementKey, TextureFiltering *forceFiltering) {
	if (!replaceEnabled_) {
		return false;
	}

	auto filter = LookupWildcard(filtering_, replacementKey, ignoreAddress_);
	if (filter == filtering_.end()) {
		// Allow a global wildcard.
		replacementKey.cachekey = 0;
		replacementKey.hash = 0;
		filter = filtering_.find(replacementKey);
	}
	if (filter != filtering_.end()) {
		*forceFiltering = filter->second;
		return true;
	}
	return false;
}

std::string TextureReplacer::LookupHashFile(ReplacementCacheKey key, bool *foundAlias, bool *ignored) {
	auto alias = LookupWildcard(aliases_, key, ignoreAddress_);
	if (alias != aliases_.end()) {
		// Note: this will be blank if explicitly ignored.
		*foundAlias = true;
		*ignored = alias->second.empty();
		return alias->second;
	}
	*foundAlias = false;
	*ignored = false;
	return "";
}

std::string TextureReplacer::HashName(ReplacementCacheKey key, int level) {
	char hashname[16 + 8 + 1 + 11 + 1] = {};
	if (level > 0) {
		snprintf(hashname, sizeof(hashname), "%016llx%08x_%d", key.cachekey, key.hash, level);
	} else {
		snprintf(hashname, sizeof(hashname), "%016llx%08x", key.cachekey, key.hash);
	}

	return hashname;
}

bool TextureReplacer::LookupHashRange(u32 addr, int w, int h, int *newW, int *newH) {
	const u64 rangeKey = ((u64)addr << 32) | ((u64)w << 16) | h;
	auto range = hashranges_.find(rangeKey);
	if (range != hashranges_.end()) {
		const WidthHeightPair &wh = range->second;
		*newW = wh.first;
		*newH = wh.second;
		return true;
	} else {
		*newW = w;
		*newH = h;
		return false;
	}
}

float TextureReplacer::LookupReduceHashRange(int w, int h) {
	const u64 reducerangeKey = ((u64)w << 16) | h;
	auto range = reducehashranges_.find(reducerangeKey);
	if (range != reducehashranges_.end()) {
		float rhv = range->second;
		return rhv;
	}
	else {
		return reduceHashGlobalValue;
	}
}
