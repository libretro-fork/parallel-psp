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
#include <map>
#include <vector>
#include <string>



#include "Common/Serialize/Serializer.h"
#include "Common/Serialize/SerializeFuncs.h"

#include "Core/SaveState.h"
#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/System.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/HLE.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/HLE/sceDisplay.h"
#include "Core/HLE/sceKernel.h"
#include "Core/HLE/sceUtility.h"
#include "Core/HLE/sceSas.h"
#include "Core/HLE/sceIo.h"
#include "Core/MemMap.h"
#include "GPU/GPU.h"
#include "GPU/GPUCommon.h"
#include "Core/MIPS/JitCommon/JitBlockCache.h"
#include "HW/MemoryStick.h"

#ifndef MOBILE_DEVICE
#include "Core/HLE/__sceAudio.h"
#endif

namespace SaveState {

static int saveStateGeneration = 0;
static int saveDataGeneration = 0;
static std::string saveStateInitialGitVersion;

	// The jit's own state, as a savestate holds it.
	static std::vector<u8> JitStateBytes() {
		u8 *ptr = nullptr;
		PointerWrap measure(&ptr, PointerWrap::MODE_MEASURE);
		MIPSComp::jit->DoState(measure);
		std::vector<u8> bytes(measure.Offset());
		ptr = bytes.data();
		PointerWrap write(&ptr, PointerWrap::MODE_WRITE);
		MIPSComp::jit->DoState(write);
		return bytes;
	}

	void SaveStart::DoState(PointerWrap &p) {
		// Nothing may still be writing PSP memory while it's saved, or be left to write into what's loaded.
		__SasWaitForMix();
		if (gpu)
			gpu->FlushPendingDrawing();

		auto s = p.Section("SaveStart", 1, 3);
		if (!s)
			return;

		if (s >= 2) {
			// Not counted up by a save: saving changes nothing, and a frontend saves at any time.
			Do(p, saveStateGeneration);
			// This saves the first git version to create this save state (or generation of save states.)
			if (saveStateInitialGitVersion.empty())
				saveStateInitialGitVersion = PPSSPP_GIT_VERSION;
			Do(p, saveStateInitialGitVersion);
		} else {
			saveStateGeneration = 1;
		}
		if (s >= 3) {
			// Keep track of savedata (not save states) too.
			Do(p, saveDataGeneration);
		} else {
			saveDataGeneration = 0;
		}

		// Gotta do CoreTiming before HLE, but from v3 we've moved it after the memory stuff.
		if (s <= 2) {
			CoreTiming::DoState(p);
		}

		// Memory is a bit tricky when jit is enabled, since there's emuhacks in it.
		// These must be saved before copying out memory and restored after.
		// Measuring reads no RAM.
		std::map<u32, u32> savedReplacements;
		if (p.mode != p.MODE_MEASURE)
			savedReplacements = SaveAndClearReplacements();
		// A load keeps the jit blocks whose code it leaves as it was, where the jit has a block
		// cache: they are hashed over memory with no emuhacks here, and again once it is all in.
		JitBlockCache *keptBlocks = p.mode == p.MODE_READ && MIPSComp::jit ? MIPSComp::jit->GetBlockCache() : nullptr;
		std::vector<uint64_t> codeHashes;
		std::vector<u8> jitAssumptions;
		if (keptBlocks) {
			MIPSComp::jit->SaveAndClearEmuHackOps();
			codeHashes = keptBlocks->HashCodeForLoad();
			jitAssumptions = JitStateBytes();
			currentMIPS->SetKeepJitOnLoad(true);
		}
		if (MIPSComp::jit && (p.mode == p.MODE_WRITE || p.mode == p.MODE_VERIFY)) {
			if (MIPSComp::jit) {
				std::vector<u32> savedBlocks;
				savedBlocks = MIPSComp::jit->SaveAndClearEmuHackOps();
				Memory::DoState(p);
				MIPSComp::jit->RestoreSavedEmuHackOps(savedBlocks);
			} else {
				Memory::DoState(p);
			}
		} else {
			Memory::DoState(p);
		}

		if (s >= 3) {
			CoreTiming::DoState(p);
		}

		// Don't bother restoring if reading, we'll deal with that in KernelModuleDoState.
		// In theory, different functions might have been runtime loaded in the state.
		if (p.mode != p.MODE_READ) {
			RestoreSavedReplacements(savedReplacements);
		}

		MemoryStick_DoState(p);
		currentMIPS->DoState(p);
		HLEDoState(p);
		__KernelDoState(p);
		// RetroArch owns achievements. Consume old client data without restoring it.
		{
			auto achievements = p.Section("Achievements", 0, 1);
			if (achievements) {
				uint32_t size = 0;
				Do(p, size);
				if (p.mode != PointerWrap::MODE_READ || p.CheckRead(size))
					p.SkipBytes(size);
			}
		}
		// Kernel object destructors might close open files, so do the filesystem last.
		pspFileSystem.DoState(p);

		if (keptBlocks) {
			currentMIPS->SetKeepJitOnLoad(false);
			const std::map<u32, u32> replacements = SaveAndClearReplacements();
			// All blocks go if the jit's own state (VFPU prefixes, rounding) changed, as do
			// those over an address replaced before or after the load.
			std::vector<u32> replaced;
			for (const auto &[addr, op] : savedReplacements)
				replaced.push_back(addr);
			for (const auto &[addr, op] : replacements)
				replaced.push_back(addr);
			std::sort(replaced.begin(), replaced.end());
			if (p.error != PointerWrap::ERROR_NONE || JitStateBytes() != jitAssumptions
				|| !keptBlocks->KeepUnchangedAfterLoad(codeHashes, replaced))
				MIPSComp::jit->ClearCache();
			RestoreSavedReplacements(replacements);
		}
	}

	void NotifySaveData() {
		saveDataGeneration++;
	}

	void Init() {
		saveStateGeneration = 0;
		saveDataGeneration = 0;
		saveStateInitialGitVersion.clear();
	}

}  // namespace SaveState
