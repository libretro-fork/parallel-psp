/* Copyright (c) 2012- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify */
/* it under the terms of the GNU General Public License as published by */
/* the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful, */
/* but WITHOUT ANY WARRANTY; without even the implied warranty of */
/* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the */
/* GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program. */
/* If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at */
/* https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define 	PSP_DNAS_USER_DATA_MAX_LEN   2048
#define		PSP_OPENPSID_SIZE 16

typedef struct SceOpenPSID {
	u8 data[PSP_OPENPSID_SIZE];
} SceOpenPSID;

void __OpenPSIDInit(void);
void __OpenPSIDShutdown(void);

void Register_sceOpenPSID(void);
void Register_sceOpenPSID_driver(void);
void Register_sceDdrdb(void);

#ifdef __cplusplus
}
#endif
