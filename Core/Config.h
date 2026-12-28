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


/* What the core is set to: by the frontend's options, and by what it says about its user. C++ and the front read
 * and write it as it is, C has the getters of ConfigC.h. */

#pragma once

#include <stdint.h>
#include <boolean.h>

#include "Core/ConfigC.h"

/* The renderer's API. The numbers are in logs. */
enum
{
	GPU_BACKEND_OPENGL     = 0,
	GPU_BACKEND_DIRECT3D9  = 1,
	GPU_BACKEND_DIRECT3D11 = 2,
	GPU_BACKEND_VULKAN     = 3,
	GPU_BACKEND_DIRECT3D12 = 4
};

typedef enum TextureFiltering
{
	TEX_FILTER_AUTO             = 1,
	TEX_FILTER_FORCE_NEAREST    = 2,
	TEX_FILTER_FORCE_LINEAR     = 3,
	TEX_FILTER_AUTO_MAX_QUALITY = 4
} TextureFiltering;

enum
{
	SPLINE_QUALITY_LOW    = 0,
	SPLINE_QUALITY_MEDIUM = 1,
	SPLINE_QUALITY_HIGH   = 2
};

/* What becomes of a framebuffer's pixels that the game reads */
enum
{
	READBACK_ALL        = 0,
	READBACK_SKIP       = 1,
	READBACK_TO_TEXTURE = 2
};

typedef struct Config
{
	/* The CPU: CPU_CORE_* */
	int iCpuCore;
	int iLockedCPUSpeed;            /* in MHz, 0 for what the game sets */
	bool bFastMemory;
	bool bIgnoreBadMemAccess;

	/* The console and its memory stick */
	int iPSPModel;
	int iIOTimingMethod;            /* IOTIMING_* */
	int iLanguage;                  /* PSP_SYSTEMPARAM_LANGUAGE_*, -1 for the frontend's */
	int iButtonPreference;          /* PSP_SYSTEMPARAM_BUTTON_* */
	bool bMemStickInserted;
	bool bCacheFullIsoInRam;
	bool bEnableCheats;
	bool bAnalogIsCircular;         /* the stick's circle is made a square */
	float fAnalogDeadzone;
	float fAnalogSensitivity;

	/* Drawing. The internal resolution is in PSPs. */
	int iGPUBackend;                /* GPU_BACKEND_* */
	int iInternalResolution;
	int iMultiSampleLevel;          /* there are 1 << this samples */
	int iFrameSkip;
	int iInflightFrames;
	int iTexFiltering;              /* TEX_FILTER_* */
	int iAnisotropyLevel;           /* 0 to 4: 1 << this */
	int iTexScalingLevel;           /* 1 is off, up to 5 times */
	int iTexScalingType;
	int iBloomHack;                 /* 0 is off, 1 safe, 2 balanced, 3 aggressive */
	int iSkipGPUReadbackMode;       /* READBACK_* */
	int iSplineBezierQuality;       /* SPLINE_QUALITY_* */
	bool bSoftwareRendering;
	bool bSoftwareRenderingJit;
	bool bHardwareTransform;
	bool bVertexDecoderJit;
	bool bSkipBufferEffects;
	bool bSmart2DTexFiltering;
	bool bReplaceTextures;
	bool bTexDeposterize;
	bool bTexHardwareScaling;
	bool bDisplayCropTo16x9;        /* from the PSP's 272 lines to 270 */
	bool bRenderDuplicateFrames;
	const char *sTextureShaderName; /* "Off" for none */

	/* Networking */
	int iPortOffset;
	int iMinTimeout;                /* in ms */
	int iWlanAdhocChannel;
	bool bEnableWlan;
	bool bEnableAdhocServer;
	bool bForcedFirstConnect;
	char sProAdhocServer[256];
	char sMACAddress[18];           /* "01:23:45:67:89:ab" */

	/* The user */
	char sNickName[128];
	const char *sLanguageIni;       /* "en_US" */
	char memStickDirectory[2048];
} Config;

#ifdef __cplusplus
extern "C" {
#endif

extern Config g_Config;
extern const char *PPSSPP_GIT_VERSION;

void config_defaults(void);
/* As in sMACAddress. The first two bits are 0: some games (ie. Gran Turismo) have an issue otherwise. */
void config_random_mac(char out[18]);

#ifdef __cplusplus
}
#endif
