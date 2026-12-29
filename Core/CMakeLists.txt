set(CoreExtra)

list(APPEND CoreExtra
	MIPS/IR/IRAnalysis.c
	MIPS/IR/IRAnalysis.h
	MIPS/IR/IRCompALU.c
	MIPS/IR/IRCompBranch.c
	MIPS/IR/IRCompFPU.c
	MIPS/IR/IRCompLoadStore.c
	MIPS/IR/IRCompVFPU.c
	MIPS/IR/IRFrontend.c
	MIPS/IR/IRFrontend.h
	MIPS/IR/IRInst.c
	MIPS/IR/IRInst.h
	MIPS/IR/IRInterpreter.c
	MIPS/IR/IRInterpreter.h
	MIPS/IR/IROps.h
	MIPS/IR/IRJit.c
	MIPS/IR/IRJit.h
	MIPS/IR/IRNativeCommon.cpp
	MIPS/IR/IRNativeCommon.h
	MIPS/IR/IRPassSimplify.c
	MIPS/IR/IRPassSimplify.h
	MIPS/IR/IRRegCache.cpp
	MIPS/IR/IRRegCache.h
)

list(APPEND CoreExtra
	MIPS/ARM/ArmAsm.cpp
	MIPS/ARM/ArmCompALU.cpp
	MIPS/ARM/ArmCompBranch.cpp
	MIPS/ARM/ArmCompFPU.cpp
	MIPS/ARM/ArmCompLoadStore.cpp
	MIPS/ARM/ArmCompVFPU.cpp
	MIPS/ARM/ArmJit.cpp
	MIPS/ARM/ArmJit.h
	MIPS/ARM/ArmRegCache.cpp
	MIPS/ARM/ArmRegCache.h
	MIPS/ARM/ArmRegCacheFPU.cpp
	MIPS/ARM/ArmRegCacheFPU.h
)

list(APPEND CoreExtra
	MIPS/ARM64/Arm64Asm.cpp
	MIPS/ARM64/Arm64CompALU.cpp
	MIPS/ARM64/Arm64CompBranch.cpp
	MIPS/ARM64/Arm64CompFPU.cpp
	MIPS/ARM64/Arm64CompLoadStore.cpp
	MIPS/ARM64/Arm64CompVFPU.cpp
	MIPS/ARM64/Arm64Jit.cpp
	MIPS/ARM64/Arm64Jit.h
	MIPS/ARM64/Arm64RegCache.cpp
	MIPS/ARM64/Arm64RegCache.h
	MIPS/ARM64/Arm64RegCacheFPU.cpp
	MIPS/ARM64/Arm64RegCacheFPU.h
)

list(APPEND CoreExtra
	MIPS/x86/Asm.cpp
	MIPS/x86/CompALU.cpp
	MIPS/x86/CompBranch.cpp
	MIPS/x86/CompFPU.cpp
	MIPS/x86/CompLoadStore.cpp
	MIPS/x86/CompVFPU.cpp
	MIPS/x86/Jit.cpp
	MIPS/x86/Jit.h
	MIPS/x86/JitSafeMem.cpp
	MIPS/x86/JitSafeMem.h
	MIPS/x86/RegCache.cpp
	MIPS/x86/RegCache.h
	MIPS/x86/RegCacheFPU.cpp
	MIPS/x86/RegCacheFPU.h
)

list(APPEND CoreExtra
	MIPS/RiscV/RiscVAsm.cpp
	MIPS/RiscV/RiscVCompALU.cpp
	MIPS/RiscV/RiscVCompBranch.cpp
	MIPS/RiscV/RiscVCompFPU.cpp
	MIPS/RiscV/RiscVCompLoadStore.cpp
	MIPS/RiscV/RiscVCompSystem.cpp
	MIPS/RiscV/RiscVCompVec.cpp
	MIPS/RiscV/RiscVJit.cpp
	MIPS/RiscV/RiscVJit.h
	MIPS/RiscV/RiscVRegCache.cpp
	MIPS/RiscV/RiscVRegCache.h
)

list(APPEND CoreExtra
	MIPS/LoongArch64/LoongArch64Asm.cpp
	MIPS/LoongArch64/LoongArch64CompALU.cpp
	MIPS/LoongArch64/LoongArch64CompBranch.cpp
	MIPS/LoongArch64/LoongArch64CompFPU.cpp
	MIPS/LoongArch64/LoongArch64CompLoadStore.cpp
	MIPS/LoongArch64/LoongArch64CompSystem.cpp
	MIPS/LoongArch64/LoongArch64CompVec.cpp
	MIPS/LoongArch64/LoongArch64Jit.cpp
	MIPS/LoongArch64/LoongArch64Jit.h
	MIPS/LoongArch64/LoongArch64RegCache.cpp
	MIPS/LoongArch64/LoongArch64RegCache.h
)

if(NOT MOBILE_DEVICE)
	list(APPEND CoreExtra
	)
endif()


add_library(Core STATIC
	${CoreExtra}

	Config.c
	Config.h
	Core.c
	Core.h
	CompatFlags.c
	CoreTiming.c
	CwCheat.c
	CwCheat.h
	HDRemaster.c
	HDRemaster.h
	Instance.c
	Instance.h
	Dialog/PSPDialog.c
	Dialog/PSPDialog.h
	Dialog/PSPGamedataInstallDialog.c
	Dialog/PSPMsgDialog.c
	Dialog/PSPNetconfDialog.c
	Dialog/PSPNpSigninDialog.c
	Dialog/PSPHtmlViewerDialog.c
	Dialog/PSPOskDialog.c
	Dialog/OskText.c
	Dialog/OskText.h
	Dialog/PSPPlaceholderDialog.c
	Dialog/PSPSaveDialog.c
	Dialog/PSPScreenshotDialog.c
	Dialog/SavedataParam.c
	Dialog/SavedataParam.h
	ELF/ElfReader.c
	ELF/ElfReader.h
	ELF/PSPElfTypes.h
	ELF/PBPReader.c
	ELF/PBPReader.h
	ELF/SfoFind.c
	ELF/SfoFind.h
	ELF/PrxDecrypter.c
	ELF/PrxDecrypter.h
	ELF/ParamSFO.c
	ELF/ParamSFO.h
	FileSystems/tlzrc.c
	FileSystems/tlzrc.h
	FileSystems/BlobFileSystem.c
	FileSystems/BlobFileSystem.h
	FileSystems/BlockDevices.c
	FileSystems/BlockDevices.h
	FileSystems/IsoImage.c
	FileSystems/IsoImage.h
	FileSystems/DirectoryFileSystem.c
	FileSystems/DirectoryFileSystem.h
	FileSystems/FileSystem.h
	FileSystems/FileSystem.c
	FileSystems/ISOFileSystem.c
	FileSystems/ISOFileSystem.h
	FileSystems/MetaFileSystem.c
	FileSystems/MetaFileSystem.h
	FileSystems/VirtualDiscFileSystem.c
	FileSystems/VirtualDiscFileSystem.h
	Font/PGF.c
	Font/PGF.h
	HLE/HLE.c
	HLE/HLEC.h
	HLE/HLEFormat.c
	HLE/FuncHashes.c
	HLE/KernelObject.c
	HLE/KernelWait.c
	HLE/ReplaceTables.c
	HLE/ReplaceTables.h
	HLE/HLEHelperThread.c
	HLE/HLEHelperThread.h
	HLE/HLETables.c
	HLE/HLETables.h
	HLE/PSPThreadContext.h
	HLE/KUBridge.h
	HLE/KUBridge.c
	HLE/Plugins.h
	HLE/Plugins.c
	HLE/ThreadQueue.c
	HLE/ThreadQueue.h
	HLE/HLECalls.c
	HLE/HLECalls.h
	HLE/__sceAudio.c
	HLE/__sceAudio.h
	HLE/sceAdler.c
	HLE/sceAdler.h
	HLE/AtracBase.h
	HLE/AtracCtx.c
	HLE/AtracCtx2.c
	HLE/NetInetConstants.c
	HLE/NetInetConstants.h
	HLE/NetWaits.c
	HLE/NetWaits.h
	HLE/AdhocC.h
	HLE/GameMode.c
	HLE/GameMode.h
	HLE/InfraDNS.c
	HLE/InfraDNS.h
	HLE/sceAtrac.c
	HLE/sceAtrac.h
	HLE/sceAudio.c
	HLE/sceAudiocodec.c
	HLE/sceAudiocodec.h
	HLE/sceAudioRouting.c
	HLE/sceAudioRouting.h
	HLE/sceAudio.h
	HLE/sceCcc.h
	HLE/sceCcc.c
	HLE/sceChkreg.c
	HLE/sceChkreg.h
	HLE/sceChnnlsv.c
	HLE/sceChnnlsv.h
	HLE/sceCtrl.c
	HLE/sceCtrl.h
	HLE/sceDeflt.c
	HLE/sceDeflt.h
	HLE/sceDisplay.c
	HLE/sceDisplay.h
	HLE/sceDmac.c
	HLE/sceDmac.h
	HLE/sceG729.c
	HLE/sceG729.h
	HLE/sceGameUpdate.c
	HLE/sceGameUpdate.h
	HLE/sceGe.c
	HLE/sceGe.h
	HLE/sceFont.c
	HLE/sceFont.h
	HLE/sceHeap.c
	HLE/sceHeap.h
	HLE/sceHprm.c
	HLE/sceHprm.h
	HLE/sceHttp.c
	HLE/sceHttp.h
	HLE/sceImpose.c
	HLE/sceImpose.h
	HLE/sceIo.c
	HLE/sceIo.h
	HLE/sceJpeg.c
	HLE/sceJpeg.h
	HLE/sceKernel.c
	HLE/sceKernel.h
	HLE/UidList.c
	HLE/UidList.h
	HLE/sceKernelAlarm.c
	HLE/sceKernelAlarm.h
	HLE/sceKernelEventFlag.c
	HLE/sceKernelEventFlag.h
	HLE/sceKernelHeap.c
	HLE/sceKernelHeap.h
	HLE/sceKernelInterrupt.c
	HLE/sceKernelInterrupt.h
	HLE/sceKernelMbx.c
	HLE/sceKernelMbx.h
	HLE/sceKernelMemory.c
	HLE/sceKernelMemory.h
	HLE/sceKernelModule.c
	HLE/sceKernelModule.h
	HLE/sceKernelMsgPipe.c
	HLE/sceKernelMsgPipe.h
	HLE/sceKernelMutex.c
	HLE/sceKernelMutex.h
	HLE/sceKernelSemaphore.c
	HLE/sceKernelSemaphore.h
	HLE/sceKernelThread.c
	HLE/sceKernelThread.h
	HLE/sceKernelTime.c
	HLE/sceKernelTime.h
	HLE/sceKernelVTimer.c
	HLE/sceKernelVTimer.h
	HLE/sceVideocodec.c
	HLE/sceVideocodec.h
	HLE/sceMpeg.c
	HLE/sceMpeg.h
	HLE/sceMpegbase.c
	HLE/sceMpegbase.h
	HLE/MpegCscRow.h
	HLE/sceNet.c
	HLE/sceNet.h
	HLE/sceNet_lib.c
	HLE/sceNet_lib.h
	HLE/NetAdhocCommon.c
	HLE/NetAdhocCommon.h
	HLE/AdhocInternal.h
	HLE/AdhocSockets.c
	HLE/AdhocSockets.h
	HLE/AdhocState.c
	HLE/sceNetAdhoc.c
	HLE/sceNetAdhoc.h
	HLE/sceNetAdhocDiscover.c
	HLE/sceNetAdhocGameMode.c
	HLE/sceNetAdhocctl.c
	HLE/sceNetAdhocMatching.c
	HLE/sceNetAdhocMatching.h
	HLE/sceNetInet.c
	HLE/sceNetInet.h
	HLE/sceNetApctl.h
	HLE/sceNetResolver.c
	HLE/sceNetResolver.h
	HLE/proAdhoc.h
	HLE/proAdhoc.c
	HLE/adhoc_link.c
	HLE/adhoc_link.h
	../libretro/libretro_clock.c
	../libretro/libretro_clock.h
	../libretro/libretro_link.c
	../libretro/libretro_link.h
	HLE/AdhocServer.h
	HLE/AdhocServer.c
	HLE/sceOpenPSID.c
	HLE/sceOpenPSID.h
	HLE/sceResmgr.c
	HLE/sceResmgr.h
	HLE/sceP3da.c
	HLE/sceP3da.h
	HLE/sceMt19937.c
	HLE/sceMt19937.h
	HLE/sceMd5.c
	HLE/sceMd5.h
	HLE/sceAac.c
	HLE/sceAac.h
	HLE/sceMp4.c
	HLE/sceMp4.h
	HLE/sceMp3.c
	HLE/sceMp3.h
	HLE/sceParseHttp.c
	HLE/sceParseHttp.h
	HLE/sceParseUri.c
	HLE/sceParseUri.h
	HLE/scePower.c
	HLE/scePower.h
	HLE/scePsmf.c
	HLE/scePsmf.h
	HLE/sceReg.c
	HLE/sceReg.h
	HLE/sceRtc.c
	HLE/sceRtc.h
	HLE/sceSas.c
	HLE/sceSas.h
	HLE/MediaEngineC.h
	HLE/sceSfmt19937.c
	HLE/sceSfmt19937.h
	HLE/sceSha256.c
	HLE/sceSha256.h
	HLE/sceSircs.c
	HLE/sceSircs.h
	HLE/sceSsl.c
	HLE/sceSsl.h
	HLE/sceUmd.c
	HLE/sceUmd.h
	HLE/sceUsb.c
	HLE/sceUsb.h
	HLE/sceUsbAcc.c
	HLE/sceUsbAcc.h
	HLE/sceUsbCam.c
	HLE/sceUsbCam.h
	HLE/sceUsbGps.c
	HLE/sceUsbGps.h
	HLE/sceUsbMic.c
	HLE/sceUsbMic.h
	HLE/sceUtility.c
	HLE/sceUtility.h
	HLE/sceVaudio.c
	HLE/sceVaudio.h
	HLE/sceVshBridge.c
	HLE/sceVshBridge.h
	HLE/scePspNpDrm_user.c
	HLE/scePspNpDrm_user.h
	HLE/sceNp.c
	HLE/sceNp.h
	HLE/scePauth.c
	HLE/scePauth.h
	HW/AudioDecoder.c
	HW/AudioDecoder.h
	HW/AudioStream.c
	HW/AudioStream.h
	HW/BufferQueue.c
	HW/BufferQueue.h
	HW/Display.c
	HW/Display.h
	HW/GpioMMIO.c
	HW/GpioMMIO.h
	HW/VideoMemoryHost.c
	HW/TiledVideoSurface.c
	HW/TiledVideoSurface.h
	HW/VideoMemory.c
	HW/VideoMemory.h
	HW/AvcDecoder.c
	HW/AvcDecoder.h
	HW/MediaEngine.c
	HW/MediaEngine.h
	HW/MpegDemux.c
	HW/MpegDemux.h
	HW/MemoryStick.c
	HW/MemoryStick.h
	HW/SasAudio.c
	HW/SasAudio.h
	HW/SasReverb.c
	HW/SasReverb.h
	Loaders.c
	Loaders.h
	FileLoaders/FileLoader.h
	FileLoaders/LocalFileLoader.c
	FileLoaders/RamCachingFileLoader.c
	FileLoaders/ZipFileLoader.c
	MIPS/MIPS.c
	MIPS/MIPS.h
	MIPS/MIPSAnalyst.c
	MIPS/MIPSAnalyst.h
	MIPS/MIPSCode.h
	MIPS/Interpreter.c
	MIPS/Interpreter.h
	MIPS/InterpreterDispatch.c
	MIPS/InterpreterVFPU.c
	MIPS/MIPSTables.c
	MIPS/MIPSTables.h
	MIPS/MIPSVFPUUtils.c
	MIPS/MIPSVFPUUtils.h
	MIPS/JitCommon/BlockPages.c
	MIPS/JitCommon/BlockPages.h
	MIPS/JitCommon/JitCommon.c
	MIPS/JitCommon/JitNative.cpp
	MIPS/JitCommon/JitNative.h
	MIPS/JitCommon/JitC.h
	MIPS/JitCommon/JitCommon.h
	MIPS/JitCommon/JitBlockCache.c
	MIPS/JitCommon/JitBlockCache.h
	MIPS/JitCommon/JitState.c
	MIPS/JitCommon/JitState.h
	LoadStore.c
	LoadStore.h
	MemFault.c
	MemFault.h
	MemMap.c
	MemMapFunctions.c
	PSPLoaders.c
	PSPLoaders.h
	SaveState.c
	SaveState.h
	System.c
	System.h
	Util/AtracTrack.c
	Util/AtracTrack.h
	Util/AudioFormat.h
	Util/Path.c
	Util/PathC.h
	Util/SafePath.c
	Util/SafePath.h
	Util/BlockAllocator.c
	Util/BlockAllocator.h
	Util/PPGeDraw.c
	Util/PPGeDraw.h
	Util/KL4E.c
	Util/KL4E.h
	Util/Updater.c
	Util/Updater.h
	${CMAKE_BINARY_DIR}/git-version.cpp
)


set(CoreExtraLibs)
if(ANDROID)
	list(APPEND CoreExtraLibs android)
	if(X86_64)
		set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,-Bsymbolic")
	endif()
endif()

target_link_libraries(Core GPU Common libretro-common kirk sfmt19937 xbrz
	aemu_postoffice_client ${CoreExtraLibs} ${CMAKE_DL_LIBS})

# Winsock
if(WIN32)
	target_link_libraries(Core ws2_32)
endif()

target_compile_features(Core PUBLIC cxx_std_17)

setup_target_project(Core Core)

# Generate git-version at build time.
add_custom_target(GitVersion DEPENDS something_that_never_exists)

add_custom_command(OUTPUT something_that_never_exists
	COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
		-DOUTPUT_DIR=${CMAKE_BINARY_DIR}
		-P ${CMAKE_SOURCE_DIR}/git-version.cmake)

set_source_files_properties(${CMAKE_BINARY_DIR}/git-version.cpp
	PROPERTIES GENERATED TRUE
	SKIP_AUTOMOC ON)
add_dependencies(Core GitVersion)

# No fused multiply-adds in CPU emulation unless written explicitly, so its float results are the
# same on every CPU. Elsewhere (the vertex decoder, say) they're fine. MSVC doesn't fuse by default.
if(NOT MSVC)
	get_target_property(CoreCPUSources Core SOURCES)
	list(FILTER CoreCPUSources INCLUDE REGEX "^MIPS/")
	set_source_files_properties(${CoreCPUSources} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endif()
