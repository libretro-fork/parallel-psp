/* Copyright (c) 2012- PPSSPP Project.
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


#include <retro_posix_source.h>

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "Common/Data/Format/IniRead.h"
#include "Common/Data/Text/Translate.h"
#include "Common/File/HostFile.h"
#include "Common/File/VFS/AssetC.h"
#include "Common/LogC.h"
#include "Common/System/OSD.h"
#include "Core/CompatFlags.h"
#include "Core/Util/PathC.h"

/* Compatibility flags are controlled by assets/compat.ini. Alternatively, if PSP/SYSTEM/compat.ini exists, it is
 * merged on top, for tests.
 *
 * The uses cases are strict:
 *   * Enable fixes for things we can't reasonably emulate without completely ruining
 *     performance for other games, such as the screen copies in Dangan Ronpa
 *   * Disabling accuracy features like 16-bit depth rounding, when we can't seem to
 *     implement them at all in a 100% compatible way
 *   * Emergency game-specific compatibility fixes before releases, such as the GTA
 *     music problem where every attempted fix has reduced compatibility with other games
 *   * Enable "unsafe" performance optimizations that some games can tolerate and
 *     others cannot. We do not currently have any of those.
 *
 * This functionality should NOT be used for any of the following:
 *   * Cheats
 *   * Fun hacks, like enlarged heads or whatever
 *   * Fixing general compatibility issues. First try to find a general solution. Try hard.
 *
 * We already have the Action Replay-based cheat system for such use cases. */

#define FLAG(name) { #name, offsetof(CompatFlags, name) }
static const struct
{
	const char *name;
	size_t offset;
} options[] =
{
	FLAG(VertexDepthRounding),
	FLAG(PixelDepthRounding),
	FLAG(ClearToRAM),
	FLAG(Force04154000Download),
	FLAG(DrawSyncEatCycles),
	FLAG(DrawSyncInstant),
	FLAG(FakeMipmapChange),
	FLAG(RequireBufferedRendering),
	FLAG(RequireBlockTransfer),
	FLAG(RequireDefaultCPUClock),
	FLAG(MGS2AcidHack),
	FLAG(SonicRivalsHack),
	FLAG(BlockTransferAllowCreateFB),
	FLAG(IntraVRAMBlockTransferAllowCreateFB),
	FLAG(YugiohSaveFix),
	FLAG(ForceUMDDelay),
	FLAG(ForceMax60FPS),
	FLAG(GoWFramerateHack60),
	FLAG(FramerateHack30),
	FLAG(JitInvalidationHack),
	FLAG(HideISOFiles),
	FLAG(MoreAccurateVMMUL),
	FLAG(ForceSoftwareRenderer),
	FLAG(DarkStalkersPresentHack),
	FLAG(ReportSmallMemstick),
	FLAG(MemstickFixedFree),
	FLAG(DateLimited),
	FLAG(ShaderColorBitmask),
	FLAG(DisableFirstFrameReadback),
	FLAG(MpegAvcWarmUp),
	FLAG(BlueToAlpha),
	FLAG(CenteredLines),
	FLAG(ZZT3SelectHack),
	FLAG(AllowLargeFBTextureOffsets),
	FLAG(AtracLoopHack),
	FLAG(DeswizzleDepth),
	FLAG(SplitFramebufferMargin),
	FLAG(ForceLowerResolutionForEffectsOn),
	FLAG(ForceLowerResolutionForEffectsOff),
	FLAG(AllowDownloadCLUT),
	FLAG(NearestFilteringOnFramebufferCreate),
	FLAG(EnglishOrJapaneseOnly),
	FLAG(OldAdrenoPixelDepthRoundingGL),
	FLAG(ForceCircleButtonConfirm),
	FLAG(DisallowFramebufferAtOffset),
	FLAG(RockmanDash2SoundFix),
	FLAG(ReadbackDepth),
	FLAG(BlockTransferDepth),
	FLAG(DaxterRotatedAnalogStick),
	FLAG(ForceMaxDepthResolution),
	FLAG(SOCOMClut8Replacement),
	FLAG(LoadCLUTFromCurrentFrameOnly),
	FLAG(ForceUMDReadSpeed),
	FLAG(KernelGetSystemTimeLowEatMoreCycles),
	FLAG(TacticsOgreEliminateDebugReadback),
	FLAG(FramebufferAllowLargeVerticalOffset),
	FLAG(DisableMemcpySlicing),
	FLAG(ForceEnableGPUReadback),
	FLAG(SoftwareRasterDepth),
	FLAG(DisableHLESceFont),
	FLAG(ForceHLEPsmf),
	FLAG(SaveStatesNotRecommended),
	FLAG(MsgDialogAutoStatus),
	FLAG(NullPageValid),
	FLAG(DetectDestBlendSquared),
	FLAG(BoostExactFramebufferMatch),
	FLAG(PersistentFramebuffers),
	FLAG(FileCreatedTimeHack),
	FLAG(FastEmulatedGPU),
	FLAG(CorrectCullAfterClip),
	FLAG(SpriteBorderFix),
	FLAG(TextureCLUTInShader),
	FLAG(DisableRangeCulling)
};

static CompatFlags flags;

const CompatFlags *psp_compat_flags(void)
{
	return &flags;
}

static int find_option(const char *name)
{
	int i;

	for (i = 0; i < (int)ARRAY_SIZE(options); i++)
		if (string_is_equal_noncase(options[i].name, name))
			return i;
	return -1;
}

static void set_option(size_t offset, const char *game, const char *value)
{
	bool *flag = (bool *)((char *)&flags + offset);

	if (offset == offsetof(CompatFlags, SpriteBorderFix))
	{
		char *end;
		const double number = strtod(value, &end);

		if (end != value)
			flags.SpriteBorderFix = (float)number;
		else
			WARN_LOG(LOG_Loader, "compat.ini: [SpriteBorderFix] %s is not a number: '%s'", game, value);
	}
	else if (string_is_equal(value, "1") || string_is_equal_noncase(value, "true"))
		*flag = true;
	else if (string_is_equal(value, "0") || string_is_equal_noncase(value, "false"))
		*flag = false;
}

void compat_flags_read(const char *text, const char *game)
{
	/* For ALL games, sometimes useful for debugging: whatever a game has of its own. */
	bool all[ARRAY_SIZE(options)];
	bool own[ARRAY_SIZE(options)];
	char section[128];
	ini_reader_t ini;
	int option = -1;
	int i;

	memset(all, 0, sizeof(all));
	memset(own, 0, sizeof(own));
	section[0] = '\0';
	ini_start(&ini, text);
	while (ini_next(&ini))
	{
		if (!string_is_equal(section, ini.section))
		{
			memcpy(section, ini.section, sizeof(section));
			option = find_option(section);
		}
		if (option < 0)
			continue;
		if (string_is_equal_noncase(ini.key, game))
		{
			if (!own[option])
				set_option(options[option].offset, game, ini.value);
			own[option] = true;
		}
		else if (string_is_equal_noncase(ini.key, "ALL"))
			all[option] = string_is_equal(ini.value, "1") || string_is_equal_noncase(ini.value, "true");
	}
	for (i = 0; i < (int)ARRAY_SIZE(options); i++)
		if (all[i] && options[i].offset != offsetof(CompatFlags, SpriteBorderFix))
			*(bool *)((char *)&flags + options[i].offset) = true;
}

void compat_flags_load(const char *game)
{
	host_file_info_t info;
	char path[2048];
	size_t size;
	u8 *asset;

	memset(&flags, 0, sizeof(flags));
	asset = asset_read("compat.ini", &size);
	if (asset)
		compat_flags_read((const char *)asset, game);
	else
		osd_message_about(translate_error("File not found: %1"), "compat.ini");
	asset_free(asset);

	/* This one is user-editable. */
	if (psp_directory("SYSTEM/compat.ini", path, sizeof(path)) && host_file_info(path, &info))
	{
		void *text = NULL;
		int64_t length;

		if (filestream_read_file(path, &text, &length) && text)
			compat_flags_read((const char *)text, game);
		free(text);
	}
}
