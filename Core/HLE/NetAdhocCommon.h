// Copyright (c) 2025- PPSSPP Project.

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

#include "CommonTypes.h"
#include "Swap.h"
#include "Core/HLE/AdhocC.h"


extern u32 dummyThreadHackAddr;
extern u32_le dummyThreadCode[3];

void netAdhocValidateLoopMemory();

extern int netAdhocEnterGameModeTimeout;

// TODO: this one is broken, perhaps delete it entirely?
extern int IsAdhocctlInCB;


extern u32 matchingThreadHackAddr;
extern u32_le matchingThreadCode[3];

extern bool g_adhocServerConnected;
// Set by the friend finder when its attempt to connect and log in for the latest login request
// failed, so a caller waiting on that login can stop waiting.
extern bool g_adhocServerLoginFailed;

constexpr u32 defaultLastRecvDelta = 10000; //10000 usec worked well for games published by Falcom (ie. Ys vs Sora Kiseki, Vantage Master Portable)
