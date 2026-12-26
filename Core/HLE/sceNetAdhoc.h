/* Copyright (c) 2013- PPSSPP Project.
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
#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"

/* Ad hoc mode: PDP and PTP sockets, adhocctl with its groups, and game mode. */

#ifdef __cplusplus
extern "C" {
#endif

void Register_sceNetAdhoc(void);
void Register_sceNetAdhocctl(void);
void Register_sceNetAdhocDiscover(void);

void __NetAdhocInit(void);
void __NetAdhocShutdown(void);
void __NetAdhocDoState(PointerWrap *p);

/* ADHOCCTL_STATE_* */
int NetAdhocctl_GetState(void);

/* NOTE: use hleCall for these! */
int sceNetAdhocctlInit(int stack_size, int priority, u32 product_addr);
int sceNetAdhocctlTerm(void);
int sceNetAdhocctlCreate(const char *group);
int sceNetAdhocctlConnect(const char *group);
int sceNetAdhocctlJoin(u32 scan_info_addr);
int sceNetAdhocctlScan(void);
int sceNetAdhocctlGetScanInfo(u32 size_addr, u32 addr);
int sceNetAdhocctlDisconnect(void);

#ifdef __cplusplus
}
#endif
