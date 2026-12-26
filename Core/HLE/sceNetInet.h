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

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

extern bool netInetInited;

void __NetInetShutdown(void);

void Register_sceNetInet(void);

/* proAdhoc.cpp: what infrastructure sockets have to do with ad hoc mode. Addresses are in network order. */
bool adhoc_server_is_local(void);
bool adhoc_server_enabled(void);
/* False if it can't be found out. */
bool adhoc_local_ip(u32 *ip);
/* Where the others are, for a broadcast. */
int adhoc_peers(u32 *ips, int most);

#ifdef __cplusplus
}
#endif
