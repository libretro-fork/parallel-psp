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
#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/AdhocC.h"

#define APCTL_PROFILENAME_MAXLEN 64
#define APCTL_SSID_MAXLEN        32
#define APCTL_IPADDR_MAXLEN      16
#define APCTL_URL_MAXLEN         128

/* It is in states as it is. */
typedef struct SceNetApctlInfoInternal
{
	char name[APCTL_PROFILENAME_MAXLEN];
	u8 bssid[ETHER_ADDR_LEN];
	char ssid[APCTL_SSID_MAXLEN];
	u32 ssidLength;            /* excluding null terminator */
	u32 securityType;          /* PSP_NET_APCTL_INFO_SECURITY_TYPE_* */
	u8 strength;               /* Signal strength in % */
	u8 channel;
	u8 powerSave;              /* 1 on, 0 off */
	char ip[APCTL_IPADDR_MAXLEN]; /* PSP's IP */
	char subNetMask[APCTL_IPADDR_MAXLEN];
	char gateway[APCTL_IPADDR_MAXLEN];
	char primaryDns[APCTL_IPADDR_MAXLEN];
	char secondaryDns[APCTL_IPADDR_MAXLEN];
	u32 useProxy;              /* 1 for proxy, 0 for no proxy */
	char proxyUrl[APCTL_URL_MAXLEN];
	u16 proxyPort;
	u32 eapType;               /* 0 is none, 1 is EAP-MD5 */
	u32 startBrowser;          /* 1 = start browser */
	u32 wifisp;                /* 1 if connection is for Wifi service providers (WISP) for sharing internet connection */
} SceNetApctlInfoInternal;

/* The name of a profile is this and its number. */
#define NET_CONFIG_NAME "NetConf"

#ifdef __cplusplus
extern "C" {
#endif

extern bool g_netInited;
extern bool g_netApctlInited;
extern u32 netApctlState;      /* PSP_NET_APCTL_STATE_* */
extern SceNetApctlInfoInternal netApctlInfo;

void Register_sceNet(void);
void Register_sceNetApctl(void);
void Register_sceWlanDrv(void);
void Register_sceNetUpnp(void);
void Register_sceNetIfhandle(void);

void __NetInit(void);
void __NetShutdown(void);
void __NetDoState(PointerWrap *p);

/* What a thread of the core's runs: it calls func for ever. code gets the three words, to put them back. */
u32 net_make_loop(u32 *code, const char *module, const char *func, const char *tag);

/* NOTE: use hleCall for these! */
int sceNetApctlConnect(int config);
int sceNetApctlDisconnect(void);

#ifdef __cplusplus
}
#endif
