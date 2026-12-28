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

#include <stdint.h>
#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

void MemFault_Init(void);

/* Called by exception handlers. We simply filter out accesses to PSP RAM and otherwise
 * just leave it as-is. */
bool HandleFault(uintptr_t host_address, void *context);

#ifdef __cplusplus
}
#endif
