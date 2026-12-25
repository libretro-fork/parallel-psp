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

#pragma once

#include <string>
#include <string_view>
#include <map>
#include <vector>

#include "ppsspp_config.h"

#include "Common/CommonTypes.h"
#include "Common/File/Path.h"
#include "Common/Math/geom2d.h"
#include "Core/ConfigValues.h"

extern const char *PPSSPP_GIT_VERSION;

namespace http {
	class Request;
	class RequestManager;
}

struct UrlEncoder;

class Section;
class IniFile;

struct ConfigSetting;

struct ConfigSectionMeta {
	ConfigBlock *configBlock;
	const ConfigSetting *settings;
	size_t settingsCount;
	std::string_view section;
	std::string_view fallbackSectionName;  // used if section is not found (useful when moving settings into a struct from Config).
};

struct DisplayLayoutConfig : public ConfigBlock {
	int iDisplayFilter = SCALE_LINEAR;    // 1 = linear, 2 = nearest
	bool bDisplayStretch = false;  // Automatically matches the aspect ratio of the window.
	float fDisplayOffsetX = 0.5f;
	float fDisplayOffsetY = 0.5f;
	float fDisplayScale = 1.0f;   // Relative to the most constraining axis (x or y).
	bool bDisplayIntegerScale = false;  // Snaps scaling to integer scale factors in raw pixels.
	float fDisplayAspectRatio = 1.0f;  // Stored relative to the PSP's native ratio, so 1.0 is the normal pixel aspect ratio.
	int iInternalScreenRotation = ROTATION_LOCKED_HORIZONTAL;  // The internal screen rotation angle. Useful for vertical SHMUPs and similar.
	bool bIgnoreScreenInsets = true;  // Android: Center screen disregarding insets if this is enabled.

	// Deprecated
	bool bEnableCardboardVR = false; // Cardboard Master Switch
	int iCardboardScreenSize = 50; // Screen Size (in %)
	int iCardboardXShift = 0; // X-Shift of Screen (in %)
	int iCardboardYShift = 0; // Y-Shift of Screen (in %)

	bool InternalRotationIsPortrait() const;
	bool ResetToDefault(std::string_view blockName) override;
	size_t Size() const override { return sizeof(DisplayLayoutConfig); }  // For sanity checks
};

struct Config : public ConfigBlock {
public:
	~Config();

	size_t Size() const override { return sizeof(Config); }

	bool bUpdatedInstanceCounter = false;

	// General
	bool bShowSaveLoadIndicator;
	bool bEnableLogging;
	bool bEnableFileLogging;
	int iDumpFileTypes;  // DumpFileType bitflag enum

	// Core
	bool bIgnoreBadMemAccess;

	// Detect FPU exceptions the game has unmasked in fcr31 and report them, instead of
	// silently producing the IEEE default result. Off by default: PSP threads start with
	// fcr31 = 0x00000e00, i.e. three of the traps already enabled, so this changes behavior
	// in plenty of games that divide by zero without meaning anything by it.
	bool bEnableFPUExceptionTraps;

	bool bFastMemory;
	int iCpuCore;
	bool bFuncReplacements;
	uint32_t uJitDisableFlags;

	bool bSeparateSASThread;
	int iIOTimingMethod;
	int iLockedCPUSpeed;
	bool bCacheFullIsoInRam;
	bool bAutoUpgradeFirmware;
	bool bMemStickInserted;
	int iMemStickSizeGB;
	bool bLoadPlugins;
	int iDisableHLE;
	int iForceEnableHLE;  // The opposite of DisableHLE: puts the HLE back for a module that has graduated to always running for real. Saved as ForceEnableHLEFlags, and the way out if one of those turns out to break a game.

	std::string sLanguageIni;

	std::string sIgnoreCompatSettings;

	// GFX
	int iGPUBackend;
	std::string sCustomDriver;
	int iDisplayRefreshRate = 60;

	bool bSoftwareRendering;
	bool bSoftwareRenderingJit;
	bool bSoftwareDisableDithering;
	bool bHardwareTransform;
	bool bVendorBugChecksEnabled;

	// Speedhacks (more will be moved here):
	bool bSkipBufferEffects;
	int iDepthRasterMode;

	int iTexFiltering; // 1 = auto , 2 = nearest , 3 = linear , 4 = auto max quality
	bool bSmart2DTexFiltering;

	// We'll carry over the old single layout into landscape for now.
	DisplayLayoutConfig displayLayoutLandscape;
	DisplayLayoutConfig displayLayoutPortrait;

	bool bDisplayCropTo16x9;  // Crops to 16:9 if the resolution is very close.

	int iFrameSkip;

	bool bVertexDecoderJit;
	int iInternalResolution;  // 0 = Auto (native), 1 = 1x (480x272), 2 = 2x, 3 = 3x, 4 = 4x and so on.
	int iAnisotropyLevel;  // 0 - 5, powers of 2: 0 = 1x = no aniso
	int iMultiSampleLevel;
	bool bReplaceTextures;
	bool bSaveNewTextures;
	int iReplacementTextureLoadSpeed;
	bool bIgnoreTextureFilenames;
	int iTexScalingLevel; // 0 = auto, 1 = off, 2 = 2x, ..., 5 = 5x
	int iTexScalingType; // 0 = xBRZ, 1 = Hybrid
	bool bTexDeposterize;
	bool bTexHardwareScaling;
	bool bEnableCheats;
	bool bReloadCheats;
	bool bEnablePlugins;
	bool bEnableFileHandlerPlugins;
	int iCwCheatRefreshIntervalMs;
	bool bReportAccurateFreeStorageSpace;
	int iBloomHack; //0 = off, 1 = safe, 2 = balanced, 3 = aggressive
	int iSkipGPUReadbackMode;  // 0 = off, 1 = skip, 2 = to texture
	int iSplineBezierQuality; // 0 = low , 1 = Intermediate , 2 = High
	bool bShaderCache;  // Hidden ini-only setting, useful for debugging shader compile times.
	bool bUberShaderVertex;
	bool bVulkanDisableImplicitLayers;

	// Note that this is separate from VR stereo, though it'll share some code paths.
	bool bStereoRendering;
	bool bShaderChainRequires60FPS;
	std::string sTextureShaderName;
	int iInflightFrames;
	bool bRenderDuplicateFrames;
	bool bRenderMultiThreading;

	// Sound
	bool bEnableSound;

	// Legacy volume settings, 0-10. These get auto-upgraded and should not be used.
	int iLegacyReverbVolume;

	// Newer volume settings, 0-100
	int iReverbVolume;

	bool bUseOldAtrac;

	// We also use the XInput settings as analog settings on other platforms like Android.
	float fAnalogDeadzone;
	float fAnalogSensitivity;
	// convert analog stick circle to square
	bool bAnalogIsCircular;
	// Risky JIT optimizations
	bool bDiscardRegsOnJRRA;

	// SystemParam
	std::string sNickName;  // AdHoc and system nickname
	std::string sMACAddress;

	int iLanguage;
	int iTimeFormat;
	int iDateFormat;
	int iTimeZone;
	bool bDayLightSavings;
	int iButtonPreference;
	int iLockParentalLevel;
	bool bEncryptSave;

	// Networking
	bool bEnableAdhocServer;
	std::string sProAdhocServer;
	int iAdhocServerRelayMode;
	std::string sInfrastructureDNSServer;
	std::string sInfrastructureUsername;  // Username used for Infrastructure play. Different restrictions.
	bool bInfrastructureAutoDNS;

	std::string sAdhocServerListUrl;
	std::vector<std::string> vCustomAdhocServerList;
	std::vector<std::string> vCustomAdhocServerListWithRelay;

	bool bEnableWlan;
	std::map<std::string, std::string> mHostToAlias;  // Local DNS database stored in ini file
	bool bForcedFirstConnect;
	int iPortOffset;
	int iMinTimeout;
	int iWlanAdhocChannel;
	bool bWlanPowerSave;
	bool bEnableNetworkChat;
	bool bDontDownloadInfraJson;

	int iPSPModel;
	int iFirmwareVersion;

	// Various directories. Autoconfigured, not read from ini.
	Path currentDirectory;  // The directory selected in the game browsing window.
	Path defaultCurrentDirectory;  // Platform dependent, initialized at startup.

	Path memStickDirectory;
	Path nandRootDirectory;
	Path internalDataDirectory;
	Path appCacheDirectory;

	void Load();

	bool LoadGameConfig(const std::string &gameId);
	void UnloadGameConfig();

	bool IsGameSpecific() const { return !gameId_.empty(); }

	const DisplayLayoutConfig &GetDisplayLayoutConfig(DeviceOrientation orientation) const {
		return orientation == DeviceOrientation::Portrait ? displayLayoutPortrait : displayLayoutLandscape;
	}
	DisplayLayoutConfig &GetDisplayLayoutConfig(DeviceOrientation orientation) {
		return orientation == DeviceOrientation::Portrait ? displayLayoutPortrait : displayLayoutLandscape;
	}

private:
	void PostLoadCleanup();

	// Applies defaults for missing settings.
	void ReadAllSettings(const IniFile &iniFile);

	// If not empty, we're using a game-specific config.
	std::string gameId_;

	// Of the main config, doesn't change with a game-specific one.
	Path iniFilename_;
};

std::string CreateRandMAC();
std::string DefaultProAdhocServer();

// TODO: Find a better place for this.
extern http::RequestManager g_DownloadManager;
extern Config g_Config;
