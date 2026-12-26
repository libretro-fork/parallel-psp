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

/* Based on https://playstationdev.wiki/psvitadevwiki/index.php?title=Error_Codes */
#define SCE_NP_ERROR_INVALID_ARGUMENT         0x80550003
#define SCE_NP_AUTH_ERROR_INVALID_ARGUMENT    0x80550311
#define SCE_NP_AUTH_ERROR_UNKNOWN             0x80550480
#define SCE_NP_MANAGER_ERROR_INVALID_ARGUMENT 0x80550503

#define NP_SIGNIN_STATUS_NONE     0 /* SIGNEDOUT? */
#define NP_SIGNIN_STATUS_SUCCESS  1
#define NP_SIGNIN_STATUS_CANCELED 2
#define NP_SIGNIN_STATUS_FAILED   3 /* ERROR/ABORTED/SIGNEDOUT? */

#ifdef __cplusplus
extern "C" {
#endif

extern int npSigninState;      /* NP_SIGNIN_STATUS_* */

void __NpInit(void);

/* sceNetApctl's thread calls the game's handlers.
 * TODO: NP events should be processed on it's own PSPThread */
bool NpAuthProcessEvents(void);

void Register_sceNp(void);
void Register_sceNpService(void);
void Register_sceNpAuth(void);
void Register_sceNpCommerce2(void);

#ifdef __cplusplus
}
#endif
