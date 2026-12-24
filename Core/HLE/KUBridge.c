/* Copyright (c) 2012- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

/* KUBridge seems to be some utility module that comes with some custom firmware for PSP,
 * providing the ability to call some kernel-only functions from user mode.
 * A few homebrew applications use this. We only simulate a small subset of the functionality for now. */

#include "Core/HLE/HLEC.h"
#include "Core/HLE/KUBridge.h"
#include "Core/ConfigC.h"
#include "Core/HLE/KernelC.h"

static int kuKernelLoadModule(const char *path, uint32_t flags, uint32_t lmOptionAddr) {
	INFO_LOG(LOG_sceKernel, "kuKernelLoadModule - forwarding to sceKernelLoadModule");
	/* Simply forward the call, like JPSCP does. */
	return sceKernelLoadModule(path, flags, lmOptionAddr);
}

static int kuKernelGetModel(void) {
	INFO_LOG(LOG_sceKernel, "kuKernelGetModel()");
	return config_psp_model();
}

HLE_WRAP3(HLE_RET, kuKernelLoadModule, S, N, N)
HLE_WRAP0(HLE_RET, kuKernelGetModel)

static const HLEFunction KUBridge[] = {
	{0x4C25EA72, &Wrap_kuKernelLoadModule, "kuKernelLoadModule", 'i', "sxx"},
	{0x24331850, &Wrap_kuKernelGetModel, "kuKernelGetModel", 'i', ""},
};

void Register_KUBridge(void) {
	RegisterHLEModule("KUBridge", ARRAY_SIZE(KUBridge), KUBridge);
}
