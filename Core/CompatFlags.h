/* The per-game switches of compat.ini, for C and C++ alike. */

#pragma once

#include <boolean.h>

typedef struct CompatFlags {
	bool VertexDepthRounding;
	bool PixelDepthRounding;
	bool ClearToRAM;
	bool Force04154000Download;
	bool DrawSyncEatCycles;
	bool DrawSyncInstant;
	bool FakeMipmapChange;
	bool RequireBufferedRendering;
	bool RequireBlockTransfer;
	bool RequireDefaultCPUClock;
	bool MGS2AcidHack;
	bool SonicRivalsHack;
	bool BlockTransferAllowCreateFB;
	bool IntraVRAMBlockTransferAllowCreateFB;
	bool YugiohSaveFix;
	bool ForceUMDDelay;
	bool ForceMax60FPS;
	bool GoWFramerateHack60;
	bool FramerateHack30;
	bool JitInvalidationHack;
	bool HideISOFiles;
	bool MoreAccurateVMMUL;
	bool ForceSoftwareRenderer;
	bool DarkStalkersPresentHack;
	bool ReportSmallMemstick;
	bool MemstickFixedFree;
	bool DateLimited;
	bool ShaderColorBitmask;
	bool DisableFirstFrameReadback;
	bool MpegAvcWarmUp;
	bool BlueToAlpha;
	bool CenteredLines;
	bool ZZT3SelectHack;
	bool AllowLargeFBTextureOffsets;
	bool AtracLoopHack;
	bool DeswizzleDepth;
	bool SplitFramebufferMargin;
	bool ForceLowerResolutionForEffectsOn;
	bool ForceLowerResolutionForEffectsOff;
	bool AllowDownloadCLUT;
	bool NearestFilteringOnFramebufferCreate;
	bool EnglishOrJapaneseOnly;
	bool OldAdrenoPixelDepthRoundingGL;
	bool ForceCircleButtonConfirm;
	bool DisallowFramebufferAtOffset;
	bool RockmanDash2SoundFix;
	bool ReadbackDepth;
	bool BlockTransferDepth;
	bool DaxterRotatedAnalogStick;
	bool ForceMaxDepthResolution;
	bool SOCOMClut8Replacement;
	bool LoadCLUTFromCurrentFrameOnly;
	bool ForceUMDReadSpeed;
	bool KernelGetSystemTimeLowEatMoreCycles;
	bool TacticsOgreEliminateDebugReadback;
	bool FramebufferAllowLargeVerticalOffset;
	bool DisableMemcpySlicing;
	bool ForceEnableGPUReadback;
	bool SoftwareRasterDepth;
	bool DisableHLESceFont;
	bool ForceHLEPsmf;
	bool SaveStatesNotRecommended;
	bool MsgDialogAutoStatus;
	bool NullPageValid;
	bool DetectDestBlendSquared;
	bool BoostExactFramebufferMatch;
	bool PersistentFramebuffers;
	bool FileCreatedTimeHack;
	bool FastEmulatedGPU;
	bool CorrectCullAfterClip;
	float SpriteBorderFix;
	bool TextureCLUTInShader;
	bool DisableRangeCulling;
} CompatFlags;

#ifdef __cplusplus
extern "C" {
#endif

/* Those of the game that runs. */
const CompatFlags *psp_compat_flags(void);
/* Those of the game with that ID, out of compat.ini */
void compat_flags_load(const char *game);
/* What a file says on top of those there are. text ends in a NUL. */
void compat_flags_read(const char *text, const char *game);

#ifdef __cplusplus
}
#endif
