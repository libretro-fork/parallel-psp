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


#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>
#include <time.h>

#include <compat/strl.h>
#include <features/features_cpu.h>
#include <retro_miscellaneous.h>

#include "ppsspp_config.h"
#include "Common/CommonTypes.h"
#include "Common/System/System.h"
#include "Core/Config.h"
#include "Core/HLE/SystemParam.h"
#include "Core/MemMapC.h"
#include "Core/System.h"

Config g_Config;

static int default_cpu_core(void)
{
#if PPSSPP_ARCH(ARM) || PPSSPP_ARCH(ARM64) || PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64) || PPSSPP_ARCH(RISCV64) || PPSSPP_ARCH(LOONGARCH64)
	if (system_can_jit())
		return CPU_CORE_JIT;
#endif
	return CPU_CORE_IR_INTERPRETER;
}

void config_random_mac(char out[18])
{
	/* splitmix64, from what no two consoles that are started have in common */
	u64 state = (u64)cpu_features_get_time_usec() ^ ((u64)time(NULL) << 20) ^ ((u64)cpu_features_get_perf_counter() << 32) ^ (u64)(size_t)&state;
	u8 mac[6];
	int i;

	for (i = 0; i < 6; i++)
	{
		u64 z = (state += 0x9E3779B97F4A7C15ULL);

		z      = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
		z      = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
		mac[i] = (u8)(z ^ (z >> 31));
	}
	mac[0] &= 0xFC;
	snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

void config_defaults(void)
{
	Config *c = &g_Config;

	memset(c, 0, sizeof(*c));
	c->iCpuCore             = default_cpu_core();
	c->bFastMemory          = true;
	c->bIgnoreBadMemAccess  = true;

	c->iPSPModel            = PSP_MODEL_SLIM;
	c->iIOTimingMethod      = IOTIMING_FAST;
	c->iLanguage            = -1;
	c->iButtonPreference    = PSP_SYSTEMPARAM_BUTTON_CROSS;
	c->bMemStickInserted    = true;
	c->fAnalogDeadzone      = 0.15f;
	c->fAnalogSensitivity   = 1.1f;

	c->iGPUBackend          = GPU_BACKEND_OPENGL;
	c->iInflightFrames      = 2;
	c->iTexFiltering        = TEX_FILTER_AUTO;
	c->iAnisotropyLevel     = 4;
	c->iTexScalingLevel     = 1;
	c->iSplineBezierQuality = SPLINE_QUALITY_HIGH;
	c->bSoftwareRenderingJit = true;
	c->bHardwareTransform   = true;
	c->bVertexDecoderJit    = default_cpu_core() == CPU_CORE_JIT;
	c->bReplaceTextures     = true;
	c->bDisplayCropTo16x9   = true;
	c->sTextureShaderName   = "Off";

	c->iPortOffset          = 10000;
	strlcpy(c->sProAdhocServer, "socom.cc", sizeof(c->sProAdhocServer));
	config_random_mac(c->sMACAddress);
	strlcpy(c->sNickName, "PPSSPP", sizeof(c->sNickName));
	c->sLanguageIni         = "en_US";
}

int config_psp_model(void)
{
	return g_Config.iPSPModel;
}

int config_locked_cpu_speed(void)
{
	return g_Config.iLockedCPUSpeed;
}

int config_button_preference(void)
{
	return g_Config.iButtonPreference;
}

bool config_ignore_bad_memory_access(void)
{
	return g_Config.bIgnoreBadMemAccess;
}

bool config_fast_memory(void)
{
	return g_Config.bFastMemory;
}

bool config_separate_sas_thread(void)
{
	return cpu_features_get_core_amount() > 1;
}

int config_render_zoom(void)
{
	return MIN((g_CoreParameter.pixelHeight + 479) / 480, g_CoreParameter.renderScaleFactor);
}

bool config_software_rendering(void)
{
	return g_Config.bSoftwareRendering || g_CoreParameter.gpuCore == GPUCORE_SOFTWARE;
}

bool config_cheats(void)
{
	return g_Config.bEnableCheats;
}

int config_frame_skip(void)
{
	return g_Config.iFrameSkip;
}

bool config_skip_buffer_effects(void)
{
	return g_Config.bSkipBufferEffects;
}

bool config_every_frame(void)
{
	return !g_Config.bSkipBufferEffects && g_Config.bRenderDuplicateFrames && g_Config.iFrameSkip == 0;
}

int config_io_timing(void)
{
	return g_Config.iIOTimingMethod;
}

bool config_memstick_inserted(void)
{
	return g_Config.bMemStickInserted;
}

bool config_wlan_enabled(void)
{
	return g_Config.bEnableWlan;
}

const char *config_adhoc_server(void)
{
	return g_Config.sProAdhocServer;
}

bool config_adhoc_server_enabled(void)
{
	return g_Config.bEnableAdhocServer;
}

int config_adhoc_port_offset(void)
{
	return g_Config.iPortOffset;
}

int config_adhoc_min_timeout_ms(void)
{
	return g_Config.iMinTimeout;
}

bool config_adhoc_forced_connect(void)
{
	return g_Config.bForcedFirstConnect;
}

int config_adhoc_channel(void)
{
	return g_Config.iWlanAdhocChannel;
}

const char *config_nickname(void)
{
	return g_Config.sNickName;
}

int config_language(void)
{
	return g_Config.iLanguage;
}

const char *config_language_code(void)
{
	return g_Config.sLanguageIni;
}

const char *config_mac_address(void)
{
	return g_Config.sMACAddress;
}

const char *config_version(void)
{
	return PPSSPP_GIT_VERSION;
}
