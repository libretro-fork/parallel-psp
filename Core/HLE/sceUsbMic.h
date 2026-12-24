/* Copyright (c) 2019- PPSSPP Project.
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

typedef enum
{
	MIC_AUDIO_INPUT,
	MIC_USB,
	MIC_CAMERA
} mic_type_t;

#ifdef __cplusplus
extern "C" {
#endif

void __UsbMicInit(void);
void __UsbMicShutdown(void);
void __UsbMicDoState(PointerWrap *p);

/* Records into the guest's memory. With block the thread waits until that is done. Returns the
 * samples, or for the camera the bytes. */
u32 __MicInput(u32 maxSamples, u32 sampleRate, u32 bufAddr, mic_type_t type, bool block);
/* The bytes there were of the last one. */
int __MicReadDataLength(void);

void Register_sceUsbMic(void);

#ifdef __cplusplus
}
#endif
