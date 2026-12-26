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

#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/SystemParam.h"

/* For sceUtilityGetNetParam() */
enum
{
	PSP_NETPARAM_NAME            = 0,   /* string */
	PSP_NETPARAM_SSID            = 1,   /* string */
	PSP_NETPARAM_SECURE          = 2,
	PSP_NETPARAM_WEPKEY          = 3,   /* string */
	PSP_NETPARAM_IS_STATIC_IP    = 4,
	PSP_NETPARAM_IP              = 5,   /* string */
	PSP_NETPARAM_NETMASK         = 6,   /* string */
	PSP_NETPARAM_ROUTE           = 7,   /* string */
	PSP_NETPARAM_MANUAL_DNS      = 8,
	PSP_NETPARAM_PRIMARYDNS      = 9,   /* string */
	PSP_NETPARAM_SECONDARYDNS    = 10,  /* string */
	PSP_NETPARAM_PROXY_USER      = 11,  /* string */
	PSP_NETPARAM_PROXY_PASS      = 12,  /* string */
	PSP_NETPARAM_USE_PROXY       = 13,
	PSP_NETPARAM_PROXY_SERVER    = 14,  /* string */
	PSP_NETPARAM_PROXY_PORT      = 15,
	PSP_NETPARAM_VERSION         = 16,
	PSP_NETPARAM_UNKNOWN         = 17,
	PSP_NETPARAM_8021X_AUTH_TYPE = 18,
	PSP_NETPARAM_8021X_USER      = 19,  /* string */
	PSP_NETPARAM_8021X_PASS      = 20,  /* string */
	PSP_NETPARAM_WPA_TYPE        = 21,
	PSP_NETPARAM_WPA_KEY         = 22,  /* string */
	PSP_NETPARAM_BROWSER         = 23,
	PSP_NETPARAM_WIFI_CONFIG     = 24
};

/* X-Men Legends 2, and some homebrew, may have up to 10 of these. We have one, that is made up. */
#define PSP_NETPARAM_MAX_NUMBER_DUMMY_ENTRIES 1

#ifdef __cplusplus
extern "C" {
#endif

/* Whether a dialog has been started, and not shut down yet */
extern bool currentDialogActive;

void __UtilityInit(void);
void __UtilityDoState(PointerWrap *p);
void __UtilityShutdown(void);

void Register_sceUtility(void);

#ifdef __cplusplus
}
#endif
