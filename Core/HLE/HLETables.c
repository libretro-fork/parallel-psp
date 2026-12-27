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

/* The order of the modules, and those that are small or belong nowhere else. */

#include <string.h>

#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/HLETables.h"
#include "Core/HLE/KUBridge.h"
#include "Core/HLE/sceAac.h"
#include "Core/HLE/sceAdler.h"
#include "Core/HLE/sceAtrac.h"
#include "Core/HLE/sceAudio.h"
#include "Core/HLE/sceAudioRouting.h"
#include "Core/HLE/sceAudiocodec.h"
#include "Core/HLE/sceCcc.h"
#include "Core/HLE/sceChkreg.h"
#include "Core/HLE/sceChnnlsv.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/HLE/sceDeflt.h"
#include "Core/HLE/sceDmac.h"
#include "Core/HLE/sceFont.h"
#include "Core/HLE/sceG729.h"
#include "Core/HLE/sceGameUpdate.h"
#include "Core/HLE/sceHeap.h"
#include "Core/HLE/sceHprm.h"
#include "Core/HLE/sceHttp.h"
#include "Core/HLE/sceImpose.h"
#include "Core/HLE/sceIo.h"
#include "Core/HLE/sceJpeg.h"
#include "Core/HLE/sceKernel.h"
#include "Core/HLE/sceKernelEventFlag.h"
#include "Core/HLE/sceKernelHeap.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelMemory.h"
#include "Core/HLE/sceKernelModule.h"
#include "Core/HLE/sceKernelSemaphore.h"
#include "Core/HLE/sceKernelThread.h"
#include "Core/HLE/sceKernelTime.h"
#include "Core/HLE/sceMd5.h"
#include "Core/HLE/sceMp3.h"
#include "Core/HLE/sceMp4.h"
#include "Core/HLE/sceMpeg.h"
#include "Core/HLE/sceMpegbase.h"
#include "Core/HLE/sceMt19937.h"
#include "Core/HLE/sceNet.h"
#include "Core/HLE/sceNetAdhoc.h"
#include "Core/HLE/sceNetAdhocMatching.h"
#include "Core/HLE/sceNetInet.h"
#include "Core/HLE/sceNetResolver.h"
#include "Core/HLE/sceNet_lib.h"
#include "Core/HLE/sceNp.h"
#include "Core/HLE/sceOpenPSID.h"
#include "Core/HLE/sceP3da.h"
#include "Core/HLE/sceParseHttp.h"
#include "Core/HLE/sceParseUri.h"
#include "Core/HLE/scePauth.h"
#include "Core/HLE/scePower.h"
#include "Core/HLE/scePsmf.h"
#include "Core/HLE/scePspNpDrm_user.h"
#include "Core/HLE/sceReg.h"
#include "Core/HLE/sceResmgr.h"
#include "Core/HLE/sceRtc.h"
#include "Core/HLE/sceSas.h"
#include "Core/HLE/sceSfmt19937.h"
#include "Core/HLE/sceSha256.h"
#include "Core/HLE/sceSircs.h"
#include "Core/HLE/sceSsl.h"
#include "Core/HLE/sceUmd.h"
#include "Core/HLE/sceUsb.h"
#include "Core/HLE/sceUsbAcc.h"
#include "Core/HLE/sceUsbCam.h"
#include "Core/HLE/sceUsbGps.h"
#include "Core/HLE/sceUsbMic.h"
#include "Core/HLE/sceUtility.h"
#include "Core/HLE/sceVaudio.h"
#include "Core/HLE/sceVideocodec.h"
#include "Core/HLE/sceVshBridge.h"

static u32 sceKernelRegisterKprintfHandler(void)
{
	return hleLogWarning(LOG_sceKernel, 0, "UNIMPL");
}

/* sceKernelSm1ReferOperations() returns a pointer to a driver-registered "SM1 operations"
 * table (set up via the sibling sceKernelSm1RegisterOperations(), also unimplemented here),
 * or NULL if nothing has registered one. */
static u32 sceKernelSm1ReferOperations(void)
{
	return hleLogDebug(LOG_sceKernel, 0);
}

/* The kernel's debug printf. On hardware it formats the string and hands it to whatever
 * sceKernelRegisterKprintfHandler() installed, which on a retail PSP means the serial port -
 * so nothing a player ever sees, and games that call it are just leaving debug output in.
 * We format it and put it in the log, which is the useful thing to do with it.
 * Declared void in the SDK headers, so the return value doesn't matter, but 0 is what the
 * firmware leaves in v0. */
static u32 Kprintf(u32 fmtAddr)
{
	size_t length;
	const char *text = hle_format(fmtAddr, 1, &length);

	if (!text)
		return hleLogError(LOG_Printf, 0, "bad format string or args");
	/* Each log line is already a line, so don't double space. */
	if (length && text[length - 1] == '\n')
		length--;
	return hleLogInfo(LOG_Printf, 0, "\"%.*s\"", (int)length, text);
}

HLE_WRAP0(HLE_RET, __KernelGPUReplay)
HLE_WRAP0(HLE_RET, sceKernelLibcClock)
HLE_WRAP1(HLE_RET, sceKernelLibcTime, N)
HLE_WRAP2(HLE_RET, sceKernelLibcGettimeofday, N, N)
HLE_WRAP2(HLE_RET, sceKernelDcacheInvalidateRange, N, N)
HLE_WRAP3(HLE_RET, sceKernelUtilsMd5Digest, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelUtilsMd5BlockInit, N)
HLE_WRAP3(HLE_RET, sceKernelUtilsMd5BlockUpdate, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelUtilsMd5BlockResult, N, N)
HLE_WRAP3(HLE_RET, sceKernelUtilsSha1Digest, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelUtilsSha1BlockInit, N)
HLE_WRAP3(HLE_RET, sceKernelUtilsSha1BlockUpdate, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelUtilsSha1BlockResult, N, N)
HLE_WRAP2(HLE_RET, sceKernelUtilsMt19937Init, N, N)
HLE_WRAP1(HLE_RET, sceKernelUtilsMt19937UInt, N)
HLE_WRAP0(HLE_RET, sceKernelGetGPI)
HLE_WRAP1(HLE_VOID, sceKernelSetGPO, N)
HLE_WRAP0(HLE_RET, sceKernelDcacheWritebackAll)
HLE_WRAP0(HLE_RET, sceKernelDcacheWritebackInvalidateAll)
HLE_WRAP2(HLE_RET, sceKernelDcacheWritebackRange, N, N)
HLE_WRAP2(HLE_RET, sceKernelDcacheWritebackInvalidateRange, N, N)
HLE_WRAP2(HLE_RET, sceKernelIcacheInvalidateRange, N, N)
HLE_WRAP0(HLE_RET, sceKernelIcacheInvalidateAll)
HLE_WRAP0(HLE_RET, sceKernelIcacheClearAll)
HLE_WRAP1(HLE_RET, sceKernelFindModuleByUID, N)
HLE_WRAP1(HLE_RET, sceKernelFindModuleByName, S)
HLE_WRAP0(HLE_RET, sceKernelRegisterKprintfHandler)
HLE_WRAP1(HLE_RET, Kprintf, N)
HLE_WRAP0(HLE_RET, sceKernelSm1ReferOperations)

static const HLEFunction FakeSysCalls[] =
{
	{ NID_THREADRETURN, &__KernelReturnFromThread, "__KernelReturnFromThread", 'x', "" },
	{ NID_CALLBACKRETURN, &__KernelReturnFromMipsCall, "__KernelReturnFromMipsCall", 'x', "" },
	{ NID_INTERRUPTRETURN, &__KernelReturnFromInterrupt, "__KernelReturnFromInterrupt", 'x', "" },
	{ NID_EXTENDRETURN, &__KernelReturnFromExtendStack, "__KernelReturnFromExtendStack", 'x', "" },
	{ NID_MODULERETURN, &__KernelReturnFromModuleFunc, "__KernelReturnFromModuleFunc", 'x', "" },
	{ NID_IDLE, &__KernelIdle, "_sceKernelIdle", 'x', "" },
	{ NID_GPUREPLAY, &Wrap___KernelGPUReplay, "__KernelGPUReplay", 'x', "" },
	{ NID_HLECALLRETURN, &HLEReturnFromMipsCall, "HLEReturnFromMipsCall", 'x', "" }
};

static const HLEFunction UtilsForUser[] =
{
	{ 0x91E4F6A7, &Wrap_sceKernelLibcClock, "sceKernelLibcClock", 'x', "" },
	{ 0x27CC57F0, &Wrap_sceKernelLibcTime, "sceKernelLibcTime", 'x', "x" },
	{ 0x71EC4271, &Wrap_sceKernelLibcGettimeofday, "sceKernelLibcGettimeofday", 'x', "xx" },
	{ 0xBFA98062, &Wrap_sceKernelDcacheInvalidateRange, "sceKernelDcacheInvalidateRange", 'i', "xi" },
	{ 0xC8186A58, &Wrap_sceKernelUtilsMd5Digest, "sceKernelUtilsMd5Digest", 'i', "xix" },
	{ 0x9E5C5086, &Wrap_sceKernelUtilsMd5BlockInit, "sceKernelUtilsMd5BlockInit", 'i', "x" },
	{ 0x61E1E525, &Wrap_sceKernelUtilsMd5BlockUpdate, "sceKernelUtilsMd5BlockUpdate", 'i', "xxi" },
	{ 0xB8D24E78, &Wrap_sceKernelUtilsMd5BlockResult, "sceKernelUtilsMd5BlockResult", 'i', "xx" },
	{ 0x840259F1, &Wrap_sceKernelUtilsSha1Digest, "sceKernelUtilsSha1Digest", 'i', "xix" },
	{ 0xF8FCD5BA, &Wrap_sceKernelUtilsSha1BlockInit, "sceKernelUtilsSha1BlockInit", 'i', "x" },
	{ 0x346F6DA8, &Wrap_sceKernelUtilsSha1BlockUpdate, "sceKernelUtilsSha1BlockUpdate", 'i', "xxi" },
	{ 0x585F1C09, &Wrap_sceKernelUtilsSha1BlockResult, "sceKernelUtilsSha1BlockResult", 'i', "xx" },
	{ 0xE860E75E, &Wrap_sceKernelUtilsMt19937Init, "sceKernelUtilsMt19937Init", 'x', "xx" },
	{ 0x06FB8A63, &Wrap_sceKernelUtilsMt19937UInt, "sceKernelUtilsMt19937UInt", 'x', "x" },
	{ 0x37FB5C42, &Wrap_sceKernelGetGPI, "sceKernelGetGPI", 'x', "" },
	{ 0x6AD345D7, &Wrap_sceKernelSetGPO, "sceKernelSetGPO", 'v', "x" },
	{ 0x79D1C3FA, &Wrap_sceKernelDcacheWritebackAll, "sceKernelDcacheWritebackAll", 'i', "" },
	{ 0xB435DEC5, &Wrap_sceKernelDcacheWritebackInvalidateAll, "sceKernelDcacheWritebackInvalidateAll", 'i', "" },
	{ 0x3EE30821, &Wrap_sceKernelDcacheWritebackRange, "sceKernelDcacheWritebackRange", 'i', "xi" },
	{ 0x34B9FA9E, &Wrap_sceKernelDcacheWritebackInvalidateRange, "sceKernelDcacheWritebackInvalidateRange", 'i', "xi" },
	{ 0xC2DF770E, &Wrap_sceKernelIcacheInvalidateRange, "sceKernelIcacheInvalidateRange", 'i', "xi" },
	{ 0x80001C4C, NULL, "sceKernelDcacheProbe", '?', "" },
	{ 0x16641D70, NULL, "sceKernelDcacheReadTag", '?', "" },
	{ 0x4FD31C9D, NULL, "sceKernelIcacheProbe", '?', "" },
	{ 0xFB05FAD0, NULL, "sceKernelIcacheReadTag", '?', "" },
	{ 0x920F104A, &Wrap_sceKernelIcacheInvalidateAll, "sceKernelIcacheInvalidateAll", 'x', "" }
};

static const HLEFunction LoadCoreForKernel[] =
{
	{ 0xACE23476, NULL, "sceKernelCheckPspConfig", '?', "" },
	{ 0x7BE1421C, NULL, "sceKernelCheckExecFile", '?', "" },
	{ 0xBF983EF2, NULL, "sceKernelProbeExecutableObject", '?', "" },
	{ 0x7068E6BA, NULL, "sceKernelLoadExecutableObject", '?', "" },
	{ 0xB4D6FECC, NULL, "sceKernelApplyElfRelSection", '?', "" },
	{ 0x54AB2675, NULL, "sceKernelApplyPspRelSection", '?', "" },
	{ 0x2952F5AC, NULL, "sceKernelDcacheWBinvAll", '?', "" },
	{ 0xD8779AC6, &Wrap_sceKernelIcacheClearAll, "sceKernelIcacheClearAll", 'x', "", HLE_KERNEL_SYSCALL },
	{ 0x99A695F0, NULL, "sceKernelRegisterLibrary", '?', "" },
	{ 0x5873A31F, NULL, "sceKernelRegisterLibraryForUser", '?', "" },
	{ 0x0B464512, NULL, "sceKernelReleaseLibrary", '?', "" },
	{ 0x9BAF90F6, NULL, "sceKernelCanReleaseLibrary", '?', "" },
	{ 0x0E760DBA, NULL, "sceKernelLinkLibraryEntries", '?', "" },
	{ 0x0DE1F600, NULL, "sceKernelLinkLibraryEntriesForUser", '?', "" },
	{ 0xDA1B09AA, NULL, "sceKernelUnLinkLibraryEntries", '?', "" },
	{ 0xC99DD47A, NULL, "sceKernelQueryLoadCoreCB", '?', "" },
	{ 0x616FCCCD, NULL, "sceKernelSetBootCallbackLevel", '?', "" },
	{ 0xF32A2940, NULL, "sceKernelModuleFromUID", '?', "" },
	{ 0xCD0F3BAC, NULL, "sceKernelCreateModule", '?', "" },
	{ 0x6B2371C2, NULL, "sceKernelDeleteModule", '?', "" },
	{ 0x7320D964, NULL, "sceKernelModuleAssign", '?', "" },
	{ 0x44B292AB, NULL, "sceKernelAllocModule", '?', "" },
	{ 0xBD61D4D5, NULL, "sceKernelFreeModule", '?', "" },
	{ 0xAE7C6E76, NULL, "sceKernelRegisterModule", '?', "" },
	{ 0x74CF001A, NULL, "sceKernelReleaseModule", '?', "" },
	{ 0xFB8AE27D, NULL, "sceKernelFindModuleByAddress", '?', "" },
	{ 0xCCE4A157, &Wrap_sceKernelFindModuleByUID, "sceKernelFindModuleByUID", 'x', "x", HLE_KERNEL_SYSCALL },
	{ 0x82CE54ED, NULL, "sceKernelModuleCount", '?', "" },
	{ 0xC0584F0C, NULL, "sceKernelGetModuleList", '?', "" },
	{ 0xCF8A41B1, &Wrap_sceKernelFindModuleByName, "sceKernelFindModuleByName", 'x', "s", HLE_KERNEL_SYSCALL },
	{ 0xB95FA50D, NULL, "LoadCoreForKernel_B95FA50D", '?', "" }
};

static const HLEFunction KDebugForKernel[] =
{
	{ 0xE7A3874D, NULL, "sceKernelRegisterAssertHandler", '?', "" },
	{ 0x2FF4E9F9, NULL, "sceKernelAssert", '?', "" },
	{ 0x9B868276, NULL, "sceKernelGetDebugPutchar", '?', "" },
	{ 0xE146606D, NULL, "sceKernelRegisterDebugPutchar", '?', "" },
	{ 0x7CEB2C09, &Wrap_sceKernelRegisterKprintfHandler, "sceKernelRegisterKprintfHandler", 'x', "", HLE_KERNEL_SYSCALL },
	{ 0x84F370BC, &Wrap_Kprintf, "Kprintf", 'x', "x", HLE_KERNEL_SYSCALL },
	{ 0x5CE9838B, NULL, "sceKernelDebugWrite", '?', "" },
	{ 0x66253C4E, NULL, "sceKernelRegisterDebugWrite", '?', "" },
	{ 0xDBB5597F, NULL, "sceKernelDebugRead", '?', "" },
	{ 0xE6554FDA, NULL, "sceKernelRegisterDebugRead", '?', "" },
	{ 0xB9C643C9, NULL, "sceKernelDebugEcho", '?', "" },
	{ 0x7D1C74F0, NULL, "sceKernelDebugEchoSet", '?', "" },
	{ 0x24C32559, NULL, "sceKernelDipsw", '?', "" },
	{ 0xD636B827, NULL, "sceKernelRemoveByDebugSection", '?', "" },
	{ 0x5282DD5E, NULL, "sceKernelDipswSet", '?', "" },
	{ 0x9F8703E4, NULL, "sceKernelDipswCpTime", '?', "" },
	{ 0x333DCEC7, NULL, "sceKernelSm1RegisterOperations", '?', "" },
	{ 0xE892D9A1, &Wrap_sceKernelSm1ReferOperations, "sceKernelSm1ReferOperations", 'x', "" },
	{ 0xA126F497, NULL, "KDebugForKernel_A126F497", '?', "" },
	{ 0xB7251823, NULL, "sceKernelAcceptMbogoSig", '?', "" }
};

static const HLEFunction pspeDebug[] =
{
	{ 0xDEADBEAF, NULL, "pspeDebugWrite", '?', "" }
};

static const struct
{
	const char *name;
	int count;
	const HLEFunction *funcs;
} modules[] =
{
	{ "FakeSysCalls", ARRAY_SIZE(FakeSysCalls), FakeSysCalls },
	{ "UtilsForUser", ARRAY_SIZE(UtilsForUser), UtilsForUser },
	{ "KDebugForKernel", ARRAY_SIZE(KDebugForKernel), KDebugForKernel },
	{ "sceSAScore", 0, NULL },
	{ "SceBase64_Library", 0, NULL },
	{ "sceCert_Loader", 0, NULL },
	{ "SceFont_Library", 0, NULL },
	{ "sceNetApctl", 0, NULL },
	{ "sceSIRCS_IrDA_Driver", 0, NULL },
	{ "Pspnet_Scan", 0, NULL },
	{ "Pspnet_Show_MacAddr", 0, NULL },
	{ "pspeDebug", ARRAY_SIZE(pspeDebug), pspeDebug }
};

void RegisterAllModules(void)
{
	size_t i;

	Register_Kernel_Library();
	Register_ThreadManForUser();
	Register_ThreadManForKernel();
	Register_LoadExecForUser();
	Register_UtilsForKernel();
	Register_SysMemUserForUser();
	Register_InterruptManager();
	Register_IoFileMgrForUser();
	Register_ModuleMgrForUser();
	Register_ModuleMgrForKernel();
	Register_StdioForUser();

	Register_sceHprm();
	Register_sceCcc();
	Register_sceCtrl();
	Register_sceDisplay();
	Register_sceAudio();
	Register_sceSasCore();
	Register_sceFont();
	Register_sceNet();
	Register_sceNetResolver();
	Register_sceNetInet();
	Register_sceNetApctl();
	Register_sceNetAdhoc();
	Register_sceNetAdhocMatching();
	Register_sceNetAdhocDiscover();
	Register_sceNetAdhocctl();
	Register_sceRtc();
	Register_sceWlanDrv();
	Register_sceMpeg();
	Register_sceMp3();
	Register_sceHttp();
	Register_scePower();
	Register_sceImpose();
	Register_sceSuspendForUser();
	Register_sceGe_user();
	Register_sceUmdUser();
	Register_sceDmac();
	Register_sceUtility();
	Register_sceAtrac3plus();
	Register_scePsmf();
	Register_scePsmfPlayer();
	Register_sceOpenPSID();
	Register_sceParseUri();
	Register_sceSsl();
	Register_sceParseHttp();
	Register_sceVaudio();
	Register_sceUsb();
	Register_sceChnnlsv();
	Register_sceNpDrm();
	Register_sceP3da();
	Register_sceGameUpdate();
	Register_sceDeflt();
	Register_sceMp4();
	Register_sceAac();
	Register_scePauth();
	Register_sceNp();
	Register_sceNpCommerce2();
	Register_sceNpService();
	Register_sceNpAuth();
	Register_sceMd5();
	Register_sceJpeg();
	Register_sceAudiocodec();
	Register_sceHeap();

	for (i = 0; i < ARRAY_SIZE(modules); i++)
		RegisterHLEModule(modules[i].name, modules[i].count, modules[i].funcs);

	/* IMPORTANT: New modules have to be added at the end, or they will break savestates. */

	Register_StdioForKernel();
	RegisterHLEModule("LoadCoreForKernel", ARRAY_SIZE(LoadCoreForKernel), LoadCoreForKernel);
	Register_IoFileMgrForKernel();
	Register_LoadExecForKernel();
	Register_SysMemForKernel();
	Register_sceMt19937();
	Register_SysclibForKernel();
	Register_sceCtrl_driver();
	Register_sceDisplay_driver();
	Register_sceMpegbase();
	Register_sceUsbGps();
	Register_sceLibFttt();
	Register_sceSha256();
	Register_sceAdler();
	Register_sceSfmt19937();
	Register_sceAudioRouting();
	Register_sceUsbCam();
	Register_sceG729();
	Register_sceNetUpnp();
	Register_sceNetIfhandle();
	Register_KUBridge();
	Register_sceUsbAcc();
	Register_sceUsbMic();
	Register_sceOpenPSID_driver();
	Register_semaphore();
	Register_sceDdrdb();
	Register_mp4msv();
	Register_InterruptManagerForKernel();
	Register_sceSircs();
	Register_sceNet_lib();
	Register_sceReg();
	Register_sceRtc_driver();
	Register_scePower_driver();
	Register_sceImpose_driver();
	Register_sceHprm_driver();
	Register_sceChkreg();
	Register_sceVshBridge();
	Register_sceResmgr();
	Register_sceVideocodec();

	/* add new modules here. */
	Register_SystemCtrlForKernel();
}
