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


#include "Core/Core.h"

#include "Common/Data/Text/I18n.h"
#include "Common/File/FileUtil.h"
#include "Common/StringUtils.h"
#ifdef _WIN32
#include "Common/CommonWindows.h"
#endif
#include "Common/System/OSD.h"

#include "Core/ELF/ParamSFO.h"
#include "Core/ELF/PBPReader.h"

#include "Core/FileSystems/BlockDevices.h"
#include "Core/FileSystems/BlobFileSystem.h"
#include "Core/FileSystems/DirectoryFileSystem.h"
#include "Core/FileSystems/ISOFileSystem.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/FileSystems/VirtualDiscFileSystem.h"

#include "Core/Loaders.h"
#include "Core/MemMap.h"
#include "Core/HDRemaster.h"
#include "Core/Util/PathUtil.h"
#include "Core/MIPS/MIPS.h"

#include "Core/Config.h"
#include "Core/ConfigValues.h"
#include "Core/System.h"
#include "Core/PSPLoaders.h"
#include "Core/HLE/sceKernelModule.h"
#include "Common/Thread/Thread.h"

static void UseLargeMem(int memsize) {
	if (memsize != 1) {
		// Nothing requested.
		return;
	}

	if (Memory::g_PSPModel != PSP_MODEL_FAT) {
		INFO_LOG(Log::Loader, "Game requested full PSP-2000 memory access");
		Memory::g_MemorySize = Memory::RAM_DOUBLE_SIZE;
	} else {
		WARN_LOG(Log::Loader, "Game requested full PSP-2000 memory access, ignoring in PSP-1000 mode");
	}
}

void notify_disc_read_error(const char *path) {
	auto err = GetI18NCategory(I18NCat::ERRORS);
	OSDMessage(OSDType::MESSAGE_WARNING, err->T("Game disc read error - ISO corrupt"), GetFriendlyPath(Path(path)));
}

static Thread g_dumpThread;
static retro_atomic_int_t g_dumpCancel;

static void DumpDisc(const Path &source, const Path &destPath, const std::string &title) {
	enum { SECTORS = 64 };
	if (File::Exists(destPath)) {
		INFO_LOG(Log::System, "Dump file already exists, skipping: %s", destPath.c_str());
		return;
	}
	// The game goes on reading through its own loader and device.
	content_t content;
	content_open(&content, source.c_str());
	FILE *dest = nullptr;
	if (content.device) {
		File::CreateFullPath(destPath.NavigateUp());
		dest = File::OpenCFile(destPath, "wb");
	}
	bool ok = dest != nullptr;
	if (dest) {
		std::vector<u8> buf(SECTORS * BLOCK_DEVICE_SECTOR);
		const u32 total = content.device->num_blocks;
		for (u32 i = 0; i < total && ok; i += SECTORS) {
			const u32 count = std::min<u32>(SECTORS, total - i);
			block_device_read_blocks(content.device, i, count, buf.data());
			ok = fwrite(buf.data(), BLOCK_DEVICE_SECTOR, count, dest) == count && !retro_atomic_load_acquire_int(&g_dumpCancel);
		}
		fclose(dest);
		if (!ok) {
			File::Delete(destPath);
		}
	}
	block_device_close(content.device);
	file_loader_close(content.loader);
	if (ok) {
		OSDMessage(OSDType::MESSAGE_SUCCESS, title, GetFriendlyPath(destPath));
		INFO_LOG(Log::System, "Finished dumping NPDRM demo ISO... (%s)", title.c_str());
	} else {
		ERROR_LOG(Log::System, "Failed to dump NPDRM demo ISO: %s", destPath.c_str());
	}
}

void DumpDiscAsync(const Path &source, const Path &destPath, const std::string &title) {
	INFO_LOG(Log::System, "Dumping NPDRM demo ISO... (%s)", destPath.c_str());
	DumpDiscCancel();
	retro_atomic_store_release_int(&g_dumpCancel, 0);
	g_dumpThread = Thread([source, title, destPath]() {
		DumpDisc(source, destPath, title);
	});
}

void DumpDiscCancel() {
	retro_atomic_store_release_int(&g_dumpCancel, 1);
	if (g_dumpThread.joinable()) {
		g_dumpThread.join();
	}
}

bool MountGameISO(file_loader_t *fileLoader, block_device_t *device, std::string *errorString) {
	static const char *const blockDevices[] = { "umd0:", "umd1:", "umd:" };

	if (fileLoader->is_directory) {
		file_system_t *disc = virtual_disc_file_system(fileLoader->path);
		for (const char *name : blockDevices) {
			pspfs_mount(name, disc);
		}
		pspfs_mount("disc0:", disc);
	} else {
		if (!device) {
			char error[512];
			device = block_device_open(fileLoader, error, sizeof(error));
			if (!device) {
				// Can only fail if the ISO is bad.
				*errorString = error;
				return false;
			}
		}

		file_system_t *iso = iso_file_system(device);
		for (const char *name : blockDevices) {
			pspfs_mount_whole(name, iso);
		}
		pspfs_mount("disc0:", iso);
	}
	return true;
}

bool LoadParamSFOFromDisc() {
	static const char *const sfoPath = "disc0:/PSP_GAME/PARAM.SFO";
	size_t size;
	u8 *sfo = pspfs_exists(sfoPath) ? pspfs_read_file(sfoPath, &size, false) : nullptr;
	const bool success = sfo && size && g_paramSFO.ReadSFO(sfo, size);
	free(sfo);
	if (success) {
		g_paramSFORaw = g_paramSFO;
	}
	return success;
}

// We gather the game info before actually loading/booting the ISO
// to determine if the emulator should enable extra memory and
// double-sized texture coordinates.
void InitMemorySizeForGame() {
	std::string gameID;
	std::string umdData;

	if (g_paramSFO.IsValid()) {
		UseLargeMem(g_paramSFO.GetValueInt("MEMSIZE"));
		gameID = g_paramSFO.GetValueString("DISC_ID");
	}

	for (size_t i = 0; g_HDRemasters[i].gameID; i++) {
		const auto &entry = g_HDRemasters[i];
		if (entry.gameID != gameID) {
			continue;
		}

		if (umdData.empty()) {
			// A real UMD_DATA.BIN is a few dozen bytes - it's just the disc ID line matched below.
			// Check the size first: this comes off the disc image, which is not something we trust,
			// and pspfs_read_file has no limit of its own.
			const s64 MAX_UMD_DATA_SIZE = 4096;
			PSPFileInfo info;
			pspfs_info("disc0:/UMD_DATA.BIN", &info);
			if (info.exists && info.size > MAX_UMD_DATA_SIZE) {
				WARN_LOG(Log::Loader, "Ignoring implausibly large UMD_DATA.BIN (%lld bytes)", (long long)info.size);
			} else if (info.exists) {
				size_t size;
				u8 *data = pspfs_read_file("disc0:/UMD_DATA.BIN", &size, false);
				if (data) {
					umdData = std::string((const char *)data, size);
					free(data);
				}
			}
		}

		if (entry.umdDataValue && umdData.find(entry.umdDataValue) == umdData.npos) {
			continue;
		}

		g_RemasterMode = true;
		Memory::g_MemorySize = entry.memorySize;
		g_DoubleTextureCoordinates = entry.doubleTextureCoordinates;
		break;
	}
	if (g_RemasterMode) {
		INFO_LOG(Log::Loader, "HDRemaster found, using increased memory");
	}
}

bool LoadParamSFOFromPBP(file_loader_t *fileLoader) {
	pbp_reader_t pbp;
	if (pbp_reader_open(&pbp, fileLoader)) {
		std::vector<u8> sfoData(pbp_file_size(&pbp, PBP_PARAM_SFO));
		if (!sfoData.empty()) {
			sfoData.resize(pbp_read_file(&pbp, PBP_PARAM_SFO, sfoData.data()));
			// Carefully parse param SFO for PBP files.
			ParamSFOData paramSFO;
			if (paramSFO.ReadSFO(sfoData)) {
				g_paramSFORaw = paramSFO;
				std::string title = paramSFO.GetValueString("TITLE");
				if (g_paramSFO.GetValueString("TITLE").empty() && !title.empty()) {
					g_paramSFO.SetValue("TITLE", title, (int)title.size());
				}

				// Copy over the MEMSIZE flag for later inspection.
				if (paramSFO.HasKey("MEMSIZE")) {
					g_paramSFO.SetValue("MEMSIZE", paramSFO.GetValueInt("MEMSIZE"), 4);
				}

				std::string discID = paramSFO.GetValueString("DISC_ID");
				std::string systemVer = paramSFO.GetValueString("PSP_SYSTEM_VER");
				// Homebrew typically always leave this zero.
				bool discTotalCheck = paramSFO.GetValueInt("DISC_TOTAL") != 0;
				// A lot of homebrew reuse real game disc IDs - avoid.
				bool formatCheck = discID.substr(0, 2) != "NP" && discID.substr(0, 2) != "UL" && discID.substr(0, 2) != "UC";
				char region = discID.size() > 3 ? discID[2] : '\0';
				bool regionCheck = region != 'A' && region != 'E' && region != 'H' && region != 'I' && region != 'J' && region != 'K' && region != 'U' && region != 'X';
				bool systemVerCheck = !systemVer.empty() && systemVer[0] >= '5';
				if ((formatCheck || regionCheck || discTotalCheck || systemVerCheck) && !discID.empty()) {
					// This is NOT a homebrew, so we set the ID. Otherwise it'll later be generated
					// on the first access. This is kinda backwards and weird.
					g_paramSFO.SetValue("DISC_ID", discID, (int)discID.size());
					std::string ver = paramSFO.GetValueString("DISC_VERSION");
					if (ver.empty())
						ver = "1.00";
					g_paramSFO.SetValue("DISC_VERSION", ver, (int)ver.size());
				}
				return true;
			}
		}
	}
	return false;
}


// Chinese translators like to rename EBOOT.BIN and replace it with some kind of stub
// that probably loads a plugin and then launches the actual game. These stubs don't work in PPSSPP.
// No idea why they are doing this, but it works to just bypass it. They could stop
// inventing new filenames though...
static const char * const altBootNames[] = {
	"disc0:/PSP_GAME/SYSDIR/EBOOT.OLD",
	"disc0:/PSP_GAME/SYSDIR/EBOOT.DAT",
	"disc0:/PSP_GAME/SYSDIR/EBOOT.BI",
	"disc0:/PSP_GAME/SYSDIR/EBOOT.LLD",
	//"disc0:/PSP_GAME/SYSDIR/OLD_EBOOT.BIN", //Utawareru Mono Chinese version
	"disc0:/PSP_GAME/SYSDIR/EBOOT.123",
	//"disc0:/PSP_GAME/SYSDIR/EBOOT_LRC_CH.BIN", // Hatsune Miku Project Diva Extend chinese version
	"disc0:/PSP_GAME/SYSDIR/BOOT0.OLD",
	"disc0:/PSP_GAME/SYSDIR/BOOT1.OLD",
	"disc0:/PSP_GAME/SYSDIR/BINOT.BIN",
	"disc0:/PSP_GAME/SYSDIR/EBOOT.FRY",
	"disc0:/PSP_GAME/SYSDIR/EBOOT.Z.Y",
	"disc0:/PSP_GAME/SYSDIR/EBOOT.LEI",
	"disc0:/PSP_GAME/SYSDIR/EBOOT.DNR",
	"disc0:/PSP_GAME/SYSDIR/DBZ2.BIN",
	//"disc0:/PSP_GAME/SYSDIR/ss.RAW",//Code Geass: Lost Colors chinese version
};

// A game update installed from a .pkg (see Core/Util/PkgUnpack.h) lands in PSP/GAME/<DISC_ID>/,
// with the patched executable as PBOOT.PBP. The PSP boots that instead of the disc's own EBOOT,
// leaving the disc mounted - so the update overrides the files it ships and the disc supplies
// everything else.

static bool ReadPBPParamSFO(const std::string &path, ParamSFOData *sfo) {
	const int fd = pspfs_open(path.c_str(), FILEACCESS_READ);
	if (fd < 0) {
		return false;
	}

	bool success = false;
	// A PBP starts with its magic, a version, and eight little-endian subfile offsets. PARAM.SFO
	// is the first subfile, so it runs from its own offset to ICON0.PNG's.
	u8 header[0x28];
	if (pspfs_read(fd, header, sizeof(header), NULL) == sizeof(header) && !memcmp(header, "\0PBP", 4)) {
		u32_le sfoOffset, iconOffset;
		memcpy(&sfoOffset, header + 0x08, sizeof(sfoOffset));
		memcpy(&iconOffset, header + 0x0C, sizeof(iconOffset));
		const u32 sfoSize = iconOffset - sfoOffset;
		if (sfoOffset >= sizeof(header) && iconOffset > sfoOffset && sfoSize <= 64 * 1024) {
			std::vector<u8> sfoData(sfoSize);
			if (pspfs_seek(fd, sfoOffset, FILEMOVE_BEGIN) >= 0 &&
				pspfs_read(fd, sfoData.data(), sfoSize, NULL) == sfoSize) {
				success = sfo->ReadSFO(sfoData);
			}
		}
	}
	pspfs_close(fd);
	return success;
}

// Returns the path of the update to boot, or an empty string to boot the disc normally.
static std::string FindGameUpdatePBOOT(const std::string &discId, const std::string &discVersion) {
	if (discId.empty()) {
		return std::string();
	}
	const std::string path = "ms0:/PSP/GAME/" + discId + "/PBOOT.PBP";
	if (!pspfs_exists(path.c_str())) {
		return std::string();
	}

	// Check what the update claims to patch before handing it the boot.
	ParamSFOData sfo;
	if (!ReadPBPParamSFO(path, &sfo)) {
		WARN_LOG(Log::Loader, "Ignoring '%s': couldn't read its PARAM.SFO", path.c_str());
		return std::string();
	}

	const std::string updateDiscId = sfo.GetValueString("DISC_ID");
	if (updateDiscId != discId) {
		WARN_LOG(Log::Loader, "Ignoring '%s': it's an update for %s, not %s", path.c_str(), updateDiscId.c_str(), discId.c_str());
		return std::string();
	}

	// The disc version is advisory here. An update is built against one specific revision of a
	// disc, but refusing to run one on a slightly different dump is a worse failure than letting
	// the user find out - they went and installed it on purpose.
	const std::string updateDiscVersion = sfo.GetValueString("DISC_VERSION");
	if (!updateDiscVersion.empty() && !discVersion.empty() && updateDiscVersion != discVersion) {
		WARN_LOG(Log::Loader, "Game update '%s' is for disc version %s, but this disc is %s. Booting it anyway.",
			path.c_str(), updateDiscVersion.c_str(), discVersion.c_str());
	}

	NOTICE_LOG(Log::Loader, "Booting game update '%s' (app version %s) instead of the disc's executable",
		path.c_str(), sfo.GetValueString("APP_VER").c_str());
	return path;
}

bool Load_PSP_ISO(file_loader_t *fileLoader, std::string *error_string) {
	const std::string id = g_paramSFO.GetValueString("DISC_ID");

	// An installed game update replaces the disc's executable - see FindGameUpdatePBOOT above.
	std::string bootpath = FindGameUpdatePBOOT(id, g_paramSFO.GetValueString("DISC_VERSION"));
	if (bootpath.empty()) {
		bootpath = "disc0:/PSP_GAME/SYSDIR/EBOOT.BIN";

		// Bypass Chinese translation patches, see comment above.
		for (size_t i = 0; i < ARRAY_SIZE(altBootNames); i++) {
			if (pspfs_exists(altBootNames[i])) {
				WARN_LOG(Log::Boot, "Bypassing suspected translation patch. Booting '%s' instead of '%s'.", altBootNames[i], bootpath.c_str());
				bootpath = altBootNames[i];
				// break;  // should have a break here, but it would effectively reverse the evaluation order.
			}
		}

		// Bypass another more dangerous one where the file is in USRDIR - this could collide with files in some game.
		if (id == "NPJH50624" && pspfs_exists("disc0:/PSP_GAME/USRDIR/PAKFILE2.BIN")) {
			bootpath = "disc0:/PSP_GAME/USRDIR/PAKFILE2.BIN";
		}
		if (id == "NPJH00100" && pspfs_exists("disc0:/PSP_GAME/USRDIR/DATA/GIM/GBL")) {
			bootpath = "disc0:/PSP_GAME/USRDIR/DATA/GIM/GBL";
		}

		bool hasEncrypted = false;
		int fd;
		if ((fd = pspfs_open(bootpath.c_str(), FILEACCESS_READ)) >= 0) {
			u8 head[4]{};
			// A file shorter than the magic used to leave head partly uninitialized, and then decided
			// which boot file to use by comparing against it.
			if (pspfs_read(fd, head, sizeof(head), NULL) == sizeof(head)) {
				if (memcmp(head, "~PSP", 4) == 0 || memcmp(head, "\x7F""ELF", 4) == 0) {
					hasEncrypted = true;
				}
			}
			pspfs_close(fd);
		}

		if (!hasEncrypted) {
			// try unencrypted Boot.BIN
			bootpath = "disc0:/PSP_GAME/SYSDIR/BOOT.BIN";
		}
	}

	// Fail early with a clearer message for some types of ISOs.
	if (!pspfs_exists(bootpath.c_str())) {
		// Can't tell for sure if it's PS1 or PS2, but doesn't much matter.
		if (pspfs_exists("disc0:/SYSTEM.CNF;1") || pspfs_exists("disc0:/PSX.EXE;1")) {
			*error_string = "PPSSPP plays PSP games, not PlayStation 1 or 2 games.";
		} else if (pspfs_exists("disc0:/UMD_VIDEO/PLAYLIST.UMD")) {
			*error_string = "PPSSPP doesn't support UMD Video.";
		} else if (pspfs_exists("disc0:/UMD_AUDIO/PLAYLIST.UMD")) {
			*error_string = "PPSSPP doesn't support UMD Music.";
		} else {
			psp_dir_list_t listing;
			pspfs_list("disc0:/", &listing);
			*error_string = listing.count ? "A PSP game couldn't be found on the disc." : "Not a valid disc image.";
			psp_dir_list_free(&listing);
		}
		return false;
	}

	// If there's a game-specific config, load it.
	g_Config.LoadGameConfig(id);

	INFO_LOG(Log::Loader, "Loading %s...", bootpath.c_str());
	// TODO: We can't use the initial error_string pointer.
	return __KernelLoadExec(currentMIPS, bootpath.c_str(), 0, &PSP_CoreParameter().errorString);
}

static Path NormalizePath(const Path &path) {
#ifdef _WIN32
	const std::wstring wpath = path.ToWString();
	std::wstring buf;
	buf.resize(512);
	// On success GetFullPathName returns the length without the terminator; if the buffer is too
	// small it returns the required length *including* it, and on failure it returns 0. A zero used
	// to fall through both branches below and hand back 512 characters of uninitialized buffer.
	DWORD sz = GetFullPathName(wpath.c_str(), (DWORD)buf.size(), buf.data(), nullptr);
	if (sz >= buf.size()) {
		buf.resize(sz);
		sz = GetFullPathName(wpath.c_str(), (DWORD)buf.size(), buf.data(), nullptr);
	}
	if (sz == 0 || sz >= buf.size()) {
		WARN_LOG(Log::Loader, "GetFullPathName failed for '%s'", path.c_str());
		return Path();
	}
	// Truncates off the null terminator.
	buf.resize(sz);
	return Path(buf);
#else
	char buf[PATH_MAX + 1];
	if (!realpath(path.c_str(), buf))
		return Path();
	return Path(buf);
#endif
}

bool Load_PSP_ELF_PBP(file_loader_t *fileLoader, std::string_view discId, bool loadGameConfigs, std::string *error_string) {
	Path full_path(fileLoader->path);
	std::string path = full_path.GetDirectory();
	std::string file = full_path.GetFilename();

	// TODO: More robust check.
	size_t pos = path.find("PSP/GAME/");
	std::string ms_path;
	if (pos != std::string::npos) {
		ms_path = "ms0:/" + path.substr(pos) + "/";
	} else {
		// We map host0: to the containing directory, see below. This will also be set as the current dir
		ms_path = "host0:/";
	}

	pspfs_set_starting_directory(ms_path.c_str());
	pspfs_mount("host0:", directory_file_system(full_path.NavigateUp().c_str(), FS_FLAG_SIMULATE_FAT32 | FS_FLAG_CARD));

	std::string finalName = ms_path + file;

	std::string homebrewName = PSP_CoreParameter().fileToStart.ToVisualString();
	std::size_t lslash = homebrewName.find_last_of('/');
	std::size_t rslash = homebrewName.find_last_of('\\');
	if (lslash != homebrewName.npos) {
		homebrewName = homebrewName.substr(lslash + 1);
	}
	if (rslash != homebrewName.npos) {
		homebrewName = homebrewName.substr(rslash + 1);
	}
	std::string discID = g_paramSFO.GetDiscID();
	std::string discVersion = g_paramSFO.GetValueString("DISC_VERSION");
	std::string madeUpID = g_paramSFO.GenerateFakeID(Path());

	// TODO: This was long enough ago that I think this can be safely removed.
	// Migrate old save states from old versions of fake game IDs.
	// Ugh, this might actually be slow on Android.
	// The strings here are attacker-controlled (from PARAM.SFO / filenames), so
	// if any of them contain a path separator, skip the migration to avoid
	// building traversal paths.
	const bool anyPathSeparator =
		HasPathTraversal(discID) || HasPathTraversal(discVersion) ||
		HasPathTraversal(homebrewName) || HasPathTraversal(madeUpID);
	const Path savestateDir = GetSysDirectory(DIRECTORY_SAVESTATE);
	for (int i = 0; i < 5 && !anyPathSeparator; ++i) {
		Path newPrefix = savestateDir / StringFromFormat("%s_%s_%d", discID.c_str(), discVersion.c_str(), i);
		Path oldNamePrefix = savestateDir / StringFromFormat("%s_%d", homebrewName.c_str(), i);
		Path oldIDPrefix = savestateDir / StringFromFormat("%s_1.00_%d", madeUpID.c_str(), i);

		if (oldIDPrefix != newPrefix && File::Exists(oldIDPrefix.WithExtraExtension(".ppst")))
			File::Rename(oldIDPrefix.WithExtraExtension(".ppst"), newPrefix.WithExtraExtension(".ppst"));
		else if (File::Exists(oldNamePrefix.WithExtraExtension(".ppst")))
			File::Rename(oldNamePrefix.WithExtraExtension(".ppst"), newPrefix.WithExtraExtension(".ppst"));
		if (oldIDPrefix != newPrefix && File::Exists(oldIDPrefix.WithExtraExtension(".jpg")))
			File::Rename(oldIDPrefix.WithExtraExtension(".jpg"), newPrefix.WithExtraExtension(".jpg"));
		else if (File::Exists(oldNamePrefix.WithExtraExtension(".jpg")))
			File::Rename(oldNamePrefix.WithExtraExtension(".jpg"), newPrefix.WithExtraExtension(".jpg"));
	}

	if (loadGameConfigs) {
		g_Config.LoadGameConfig(discID);
	}

	return __KernelLoadExec(currentMIPS, finalName.c_str(), 0, error_string);
}

bool Load_PSP_GE_Dump(file_loader_t *fileLoader, std::string *error_string) {
	pspfs_mount("disc0:", blob_file_system(fileLoader, "data.ppdmp"));

	return __KernelLoadGEDump(currentMIPS, "disc0:/data.ppdmp", &PSP_CoreParameter().errorString);
}
