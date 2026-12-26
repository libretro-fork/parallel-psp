/* Copyright (c) 2025- PPSSPP Project.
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

#include <string/stdstring.h>

#include "Core/HLE/KernelC.h"
#include "Core/HLE/NetAdhocCommon.h"
#include "Core/MemMapC.h"
#include "Core/Util/BlockAllocator.h"

u32 dummyThreadHackAddr;
u32 dummyThreadCode[3];
u32 matchingThreadHackAddr;
u32 matchingThreadCode[3];

int netAdhocEnterGameModeTimeout = 15000000; /* 15 sec as default timeout, to wait for all players to join */
int IsAdhocctlInCB;
bool g_adhocServerConnected;
bool g_adhocServerLoginFailed;

void netAdhocValidateLoopMemory(void)
{
	u32 size = sizeof(dummyThreadCode);

	if (dummyThreadHackAddr && string_is_equal(block_tag(&kernelMemory, dummyThreadHackAddr), "dummythreadhack"))
		return;
	dummyThreadHackAddr = block_alloc(&kernelMemory, &size, false, "dummythreadhack");
	if (dummyThreadHackAddr)
		MemcpyToGuest(dummyThreadHackAddr, dummyThreadCode, sizeof(dummyThreadCode));
}
