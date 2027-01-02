/* Copyright (c) 2016- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* The libretro interface: what the frontend calls */

#include <retro_posix_source.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ppsspp_config.h"

#include <libretro.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <retro_spsc.h>
#include <compat/strl.h>
#include <features/features_cpu.h>
#include <file/file_path.h>
#include <queues/mpsc_stack.h>
#include <rthreads/rthreads.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "Common/CPUDetect.h"
#include "Common/Data/Text/Translate.h"
#include "Common/File/VFS/Asset.h"
#include "Common/LogC.h"
#include "Common/Serialize/Serializer.h"
#include "Common/SwitchMemory.h"
#include "Common/System/AudioOutput.h"
#include "Common/System/System.h"
#include "Common/Thread/Parking.h"
#include "Common/Thread/ThreadUtil.h"
#include "Common/Thread/Workers.h"
#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/CwCheat.h"
#include "Core/HLE/SystemParam.h"
#include "Core/HLE/adhoc_link.h"
#include "Core/HLE/proAdhoc.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/HLE/sceRtc.h"
#include "Core/HW/AvcDecoder.h"
#include "Core/HW/Display.h"
#include "Core/HW/MemoryStick.h"
#include "Core/HW/VideoMemory.h"
#include "Core/Instance.h"
#include "Core/MemMapC.h"
#include "Core/SaveState.h"
#include "Core/System.h"
#include "Core/Util/PathC.h"
#include "GPU/Common/TextureScaler.h"
#include "GPU/Common/temporal_upscaler.h"
#include "GPU/GPU.h"
#include "GPU/GPUC.h"
#include "GPU/GPUCommon.h"
#include "libretro/LibretroGraphicsContext.h"
#include "libretro/libretro_clock.h"
#include "libretro/libretro_core_options.h"
#include "libretro/libretro_link.h"

#if PPSSPP_PLATFORM(ANDROID)
#include <sys/system_properties.h>
#endif

#define SAMPLERATE 44100

enum
{
	AUDIO_RING_FRAMES = 32768,

	/* A frame whose end would wait for a pipeline that is still being made stays open: its steps are kept, the frontend
	 * shows the last picture again, and the next run goes on in the same host frame. Only so many runs: its memory
	 * grows, and the picture stands still. */
	HELD_RUNS_MAX = 16,
	/* Runs in a row that begin no frame because the queue is behind */
	QUEUE_RUNS_MAX = 120,
	/* Runs that a picture is drawn in until it's shown even if the game doesn't */
	PICTURE_RUNS_MAX = 60
};

lr_video_t *lr_video;
retro_environment_t lr_environ;
enum retro_hw_context_type lr_backend = RETRO_HW_CONTEXT_DUMMY;
unsigned long lr_frames_held;
unsigned long lr_runs_behind;
bool lr_emu_thread;

static retro_audio_sample_batch_t audio_batch;
static retro_input_poll_t input_poll;
static retro_input_state_t input_state;
static retro_log_printf_t frontend_log;
static bool input_bitmasks;

/* The load goes on in the first runs. */
static bool pending_boot;
/* OpenGL stays black when it begins with software rendering: that is turned on after the boot, with a reset. */
static bool late_software_rendering;

/* A state that came before there was a GPU to load it */
static void *early_state;
static size_t early_state_size;

static retro_atomic_int_t emu_state = { LR_EMU_DISABLED };
static retro_atomic_int_t frame_requested;
static sthread_t *emu_thread;

static bool frame_open;                /* begun, and not ended */
static bool frame_held;                /* The run that was just made has no new picture. */
static int held_runs;
static int queue_runs;
/* Without buffer effects the game draws into the frontend's picture itself. It goes on with it, a run after another,
 * until it shows it. */
static bool picture_begun;
static int picture_runs;
static bool picture_drawn;

/* While the frontend's temporal upscaler is fed, the render scale that it asks for stands in for the Internal Resolution
 * option, and the output is not cropped. */
static int upscaler_factor;
static int option_resolution = 1;
static bool option_crop = true;

/* ---- Audio ---- */

/* audio_output_push() fills it on whichever thread runs the emulator (the emu thread with OpenGL), and retro_run() drains it
 * to the frontend. Stereo frames of 16 bits */
static retro_spsc_t audio_ring;
static bool audio_ring_ok;
static retro_atomic_size_t audio_discard_until;
static retro_atomic_int_t audio_clear_requested;

/* With neither side running */
static void audio_init(void)
{
	audio_ring_ok = retro_spsc_init(&audio_ring, AUDIO_RING_FRAMES * 4);
	retro_atomic_store_relaxed_size(&audio_discard_until, 0);
	retro_atomic_store_relaxed_int(&audio_clear_requested, 0);
	if (!audio_ring_ok)
		ERROR_LOG(LOG_Audio, "Failed to allocate the output audio buffer");
}

static void audio_free(void)
{
	retro_spsc_free(&audio_ring);
	audio_ring_ok = false;
}

/* The frontend gets the ring in place, in up to two runs. */
static void audio_upload(void)
{
	size_t left, bytes;
	const void *at;

	if (!audio_ring_ok)
		return;
	/* The producer only says up to where: the tail is the consumer's. */
	if (retro_atomic_exchange_int(&audio_clear_requested, 0))
	{
		const size_t discard = retro_atomic_load_acquire_size(&audio_discard_until) - retro_atomic_load_relaxed_size(&audio_ring.tail);

		if (discard <= retro_spsc_read_avail(&audio_ring))
			retro_spsc_skip(&audio_ring, discard);
	}
	/* What is there now, not what is made while a slow frontend takes it */
	left = retro_spsc_read_avail(&audio_ring) & ~(size_t)3;
	while (left && (bytes = retro_spsc_read_begin(&audio_ring, &at)) >= 4)
	{
		const size_t frames = MIN(bytes & ~(size_t)3, left) / 4;
		const size_t given = audio_batch((const int16_t *)at, frames);
		const size_t taken = MIN(given, frames);

		retro_spsc_read_end(&audio_ring, taken * 4);
		left -= taken * 4;
		if (taken < frames)
			break;
	}
}

static int16_t clamp16(s32 sample)
{
	return (int16_t)(sample < -32767 ? -32767 : sample > 32767 ? 32767 : sample);
}

/* Converted straight into the ring, in whole frames. What doesn't fit is dropped. */
void audio_output_push(const s32 *audio, int numSamples)
{
	if (!audio || !audio_ring_ok)
		return;
	while (numSamples > 0)
	{
		void *at;
		const size_t room = retro_spsc_write_begin(&audio_ring, &at) / 4;
		const int frames = (int)MIN(room, (size_t)numSamples);
		int i;

		if (!frames)
			break;
		for (i = 0; i < frames * 2; i++)
			((int16_t *)at)[i] = clamp16(audio[i]);
		retro_spsc_write_end(&audio_ring, (size_t)frames * 4);
		audio += frames * 2;
		numSamples -= frames;
	}
}

void audio_output_clear(void)
{
	if (!audio_ring_ok)
		return;
	retro_atomic_store_release_size(&audio_discard_until, retro_atomic_load_acquire_size(&audio_ring.head));
	retro_atomic_store_release_int(&audio_clear_requested, 1);
}

/* ---- Cheats ---- */

/* From the frontend to where the PSP runs, oldest first */
typedef struct cheat_change
{
	mpsc_stack_node_t link;             /* first */
	bool reset;
	bool enabled;
	unsigned index;
	char code[1];                       /* as long as it is */
} cheat_change_t;

static mpsc_stack_t cheat_changes;

static void push_cheat(bool reset, unsigned index, bool enabled, const char *code)
{
	const size_t length = strlen(code);
	cheat_change_t *change = (cheat_change_t *)malloc(sizeof(*change) + length);

	if (!change)
		return;
	change->reset = reset;
	change->enabled = enabled;
	change->index = index;
	memcpy(change->code, code, length + 1);
	mpsc_stack_push(&cheat_changes, &change->link);
}

static void take_cheats(bool apply)
{
	mpsc_stack_node_t *node = mpsc_stack_reverse(mpsc_stack_drain(&cheat_changes));

	while (node)
	{
		cheat_change_t *change = (cheat_change_t *)node;

		node = node->next;
		if (apply && change->reset)
			cheats_reset();
		else if (apply)
			cheats_set(change->index, change->enabled, change->code);
		free(change);
	}
}

void retro_cheat_reset(void)
{
	push_cheat(true, 0, false, "");
}

void retro_cheat_set(unsigned index, bool enabled, const char *code)
{
	if (code)
		push_cheat(false, index, enabled, code);
}

/* ---- Options ---- */

typedef struct option_value
{
	const char *name;
	int value;
} option_value_t;

typedef struct option_choice
{
	const char *key;
	int *setting;
	const option_value_t *values;       /* NULL: a number */
} option_choice_t;

typedef struct option_switch
{
	const char *key;
	bool *setting;
} option_switch_t;

static const option_value_t languages[] =
{
	{ "Automatic", -1 },
	{ "English", PSP_SYSTEMPARAM_LANGUAGE_ENGLISH },
	{ "Japanese", PSP_SYSTEMPARAM_LANGUAGE_JAPANESE },
	{ "French", PSP_SYSTEMPARAM_LANGUAGE_FRENCH },
	{ "Spanish", PSP_SYSTEMPARAM_LANGUAGE_SPANISH },
	{ "German", PSP_SYSTEMPARAM_LANGUAGE_GERMAN },
	{ "Italian", PSP_SYSTEMPARAM_LANGUAGE_ITALIAN },
	{ "Dutch", PSP_SYSTEMPARAM_LANGUAGE_DUTCH },
	{ "Portuguese", PSP_SYSTEMPARAM_LANGUAGE_PORTUGUESE },
	{ "Russian", PSP_SYSTEMPARAM_LANGUAGE_RUSSIAN },
	{ "Korean", PSP_SYSTEMPARAM_LANGUAGE_KOREAN },
	{ "Chinese Traditional", PSP_SYSTEMPARAM_LANGUAGE_CHINESE_TRADITIONAL },
	{ "Chinese Simplified", PSP_SYSTEMPARAM_LANGUAGE_CHINESE_SIMPLIFIED },
	{ NULL, 0 }
};

static const option_value_t cpu_cores[] =
{
	{ "JIT", CPU_CORE_JIT },
	{ "IR JIT", CPU_CORE_IR_INTERPRETER },
	{ "Interpreter", CPU_CORE_INTERPRETER },
	{ NULL, 0 }
};

static const option_value_t io_timings[] =
{
	{ "Fast", IOTIMING_FAST },
	{ "Host", IOTIMING_HOST },
	{ "Simulate UMD delays", IOTIMING_REALISTIC },
	{ "Simulate UMD slow reading speed", IOTIMING_UMDSLOWREALISTIC },
	{ NULL, 0 }
};

static const option_value_t models[] =
{
	{ "psp_1000", PSP_MODEL_FAT },
	{ "psp_2000_3000", PSP_MODEL_SLIM },
	{ NULL, 0 }
};

static const option_value_t buttons[] =
{
	{ "Cross", PSP_SYSTEMPARAM_BUTTON_CROSS },
	{ "Circle", PSP_SYSTEMPARAM_BUTTON_CIRCLE },
	{ NULL, 0 }
};

static const option_value_t resolutions[] =
{
	{ "480x272", 1 },
	{ "960x544", 2 },
	{ "1440x816", 3 },
	{ "1920x1088", 4 },
	{ "2400x1360", 5 },
	{ "2880x1632", 6 },
	{ "3360x1904", 7 },
	{ "3840x2176", 8 },
	{ "4320x2448", 9 },
	{ "4800x2720", 10 },
	{ NULL, 0 }
};

static const option_value_t sample_levels[] =
{
	{ "Disabled", 0 },
	{ "x2", 1 },
	{ "x4", 2 },
	{ "x8", 3 },
	{ NULL, 0 }
};

static const option_value_t inflight_frames[] =
{
	{ "No buffer", 1 },
	{ "Up to 1", 2 },
	{ NULL, 0 }
};

static const option_value_t readbacks[] =
{
	{ "disabled", READBACK_ALL },
	{ "enabled", READBACK_SKIP },
	{ NULL, 0 }
};

static const option_value_t spline_qualities[] =
{
	{ "Low", 0 },
	{ "Medium", 1 },
	{ "High", 2 },
	{ NULL, 0 }
};

static const option_value_t bloom_hacks[] =
{
	{ "disabled", 0 },
	{ "Safe", 1 },
	{ "Balanced", 2 },
	{ "Aggressive", 3 },
	{ NULL, 0 }
};

static const option_value_t scalers[] =
{
	{ "xbrz", TEXTURE_SCALER_XBRZ },
	{ "hybrid", TEXTURE_SCALER_HYBRID },
	{ "bicubic", TEXTURE_SCALER_BICUBIC },
	{ "hybrid_bicubic", TEXTURE_SCALER_HYBRID_BICUBIC },
	{ NULL, 0 }
};

static const option_value_t scaling_levels[] =
{
	{ "disabled", 1 },
	{ "2x", 2 },
	{ "3x", 3 },
	{ "4x", 4 },
	{ "5x", 5 },
	{ NULL, 0 }
};

static const option_value_t anisotropy_levels[] =
{
	{ "disabled", 0 },
	{ "2x", 1 },
	{ "4x", 2 },
	{ "8x", 3 },
	{ "16x", 4 },
	{ NULL, 0 }
};

static const option_value_t texture_filters[] =
{
	{ "Auto", 1 },
	{ "Nearest", 2 },
	{ "Linear", 3 },
	{ "Auto max quality", 4 },
	{ NULL, 0 }
};

static const option_value_t backends[] =
{
	{ "auto", RETRO_HW_CONTEXT_DUMMY },
	{ "opengl", RETRO_HW_CONTEXT_OPENGL },
	{ "vulkan", RETRO_HW_CONTEXT_VULKAN },
	{ "d3d9", RETRO_HW_CONTEXT_D3D9 },
	{ "d3d11", RETRO_HW_CONTEXT_D3D11 },
	{ "d3d12", RETRO_HW_CONTEXT_D3D12 },
	{ "deko3d", RETRO_HW_CONTEXT_DEKO3D },
	{ "none", RETRO_HW_CONTEXT_NONE },
	{ NULL, 0 }
};

static const option_choice_t choices[] =
{
	{ "ppsspp_language", &g_Config.iLanguage, languages },
	{ "ppsspp_io_timing_method", &g_Config.iIOTimingMethod, io_timings },
	{ "ppsspp_locked_cpu_speed", &g_Config.iLockedCPUSpeed, NULL },
	{ "ppsspp_psp_model", &g_Config.iPSPModel, models },
	{ "ppsspp_button_preference", &g_Config.iButtonPreference, buttons },
	{ "ppsspp_mulitsample_level", &g_Config.iMultiSampleLevel, sample_levels },
	{ "ppsspp_frameskip", &g_Config.iFrameSkip, NULL },
	{ "ppsspp_inflight_frames", &g_Config.iInflightFrames, inflight_frames },
	{ "ppsspp_skip_gpu_readbacks", &g_Config.iSkipGPUReadbackMode, readbacks },
	{ "ppsspp_spline_quality", &g_Config.iSplineBezierQuality, spline_qualities },
	{ "ppsspp_lower_resolution_for_effects", &g_Config.iBloomHack, bloom_hacks },
	{ "ppsspp_texture_scaling_type", &g_Config.iTexScalingType, scalers },
	{ "ppsspp_texture_scaling_level", &g_Config.iTexScalingLevel, scaling_levels },
	{ "ppsspp_texture_anisotropic_filtering", &g_Config.iAnisotropyLevel, anisotropy_levels },
	{ "ppsspp_texture_filtering", &g_Config.iTexFiltering, texture_filters },
	{ "ppsspp_wlan_channel", &g_Config.iWlanAdhocChannel, NULL },
	{ "ppsspp_port_offset", &g_Config.iPortOffset, NULL },
	{ "ppsspp_minimum_timeout", &g_Config.iMinTimeout, NULL }
};

static const option_switch_t switches[] =
{
	{ "ppsspp_fast_memory", &g_Config.bFastMemory },
	{ "ppsspp_ignore_bad_memory_access", &g_Config.bIgnoreBadMemAccess },
	{ "ppsspp_cache_iso", &g_Config.bCacheFullIsoInRam },
	{ "ppsspp_cheats", &g_Config.bEnableCheats },
	{ "ppsspp_analog_is_circular", &g_Config.bAnalogIsCircular },
	{ "ppsspp_memstick_inserted", &g_Config.bMemStickInserted },
	{ "ppsspp_cropto16x9", &g_Config.bDisplayCropTo16x9 },
	{ "ppsspp_frame_duplication", &g_Config.bRenderDuplicateFrames },
	{ "ppsspp_skip_buffer_effects", &g_Config.bSkipBufferEffects },
	{ "ppsspp_gpu_hardware_transform", &g_Config.bHardwareTransform },
	{ "ppsspp_texture_deposterize", &g_Config.bTexDeposterize },
	{ "ppsspp_smart_2d_texture_filtering", &g_Config.bSmart2DTexFiltering },
	{ "ppsspp_texture_replacement", &g_Config.bReplaceTextures },
	{ "ppsspp_enable_wlan", &g_Config.bEnableWlan },
	{ "ppsspp_enable_builtin_pro_ad_hoc_server", &g_Config.bEnableAdhocServer },
	{ "ppsspp_forced_first_connect", &g_Config.bForcedFirstConnect }
};

static const struct
{
	const char *name;
	const char *shader;
} texture_shaders[] =
{
	{ "disabled", "Off" },
	{ "2xBRZ", "Tex2xBRZ" },
	{ "4xBRZ", "Tex4xBRZ" },
	{ "MMPX", "TexMMPX" }
};

/* By language: the frontend's, and the PSP's with its file */
static const struct
{
	enum retro_language frontend;
	int psp;
	const char *locale;
} locales[] =
{
	{ RETRO_LANGUAGE_ENGLISH, PSP_SYSTEMPARAM_LANGUAGE_ENGLISH, "en_US" },
	{ RETRO_LANGUAGE_JAPANESE, PSP_SYSTEMPARAM_LANGUAGE_JAPANESE, "ja_JP" },
	{ RETRO_LANGUAGE_FRENCH, PSP_SYSTEMPARAM_LANGUAGE_FRENCH, "fr_FR" },
	{ RETRO_LANGUAGE_GERMAN, PSP_SYSTEMPARAM_LANGUAGE_GERMAN, "de_DE" },
	{ RETRO_LANGUAGE_SPANISH, PSP_SYSTEMPARAM_LANGUAGE_SPANISH, "es_ES" },
	{ RETRO_LANGUAGE_ITALIAN, PSP_SYSTEMPARAM_LANGUAGE_ITALIAN, "it_IT" },
	{ RETRO_LANGUAGE_PORTUGUESE_PORTUGAL, PSP_SYSTEMPARAM_LANGUAGE_PORTUGUESE, "pt_PT" },
	{ RETRO_LANGUAGE_PORTUGUESE_BRAZIL, PSP_SYSTEMPARAM_LANGUAGE_PORTUGUESE, "pt_PT" },
	{ RETRO_LANGUAGE_RUSSIAN, PSP_SYSTEMPARAM_LANGUAGE_RUSSIAN, "ru_RU" },
	{ RETRO_LANGUAGE_DUTCH, PSP_SYSTEMPARAM_LANGUAGE_DUTCH, "nl_NL" },
	{ RETRO_LANGUAGE_KOREAN, PSP_SYSTEMPARAM_LANGUAGE_KOREAN, "ko_KR" },
	{ RETRO_LANGUAGE_CHINESE_TRADITIONAL, PSP_SYSTEMPARAM_LANGUAGE_CHINESE_TRADITIONAL, "zh_TW" },
	{ RETRO_LANGUAGE_CHINESE_SIMPLIFIED, PSP_SYSTEMPARAM_LANGUAGE_CHINESE_SIMPLIFIED, "zh_CN" }
};

/* NULL if the frontend has none */
static const char *get_option(const char *key)
{
	struct retro_variable var;

	var.key = key;
	var.value = NULL;
	return lr_environ(RETRO_ENVIRONMENT_GET_VARIABLE, &var) ? var.value : NULL;
}

/* What it is when it isn't any of them stays. */
static void read_choice(const char *key, int *setting, const option_value_t *values)
{
	const char *value = get_option(key);

	if (!value)
		return;
	if (!values)
		*setting = atoi(value);
	for (; values && values->name; values++)
		if (!strcmp(values->name, value))
			*setting = values->value;
}

static void show_option(const char *key, bool visible)
{
	struct retro_core_option_display display;

	display.key = key;
	display.visible = visible;
	lr_environ(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display);
}

/* The digits of the address are only options of their own if the server isn't one of the known ones. */
static bool set_variable_visibility(void)
{
	static bool shown = true;
	const char *server = get_option("ppsspp_change_pro_ad_hoc_server_address");
	const bool show = !server || !strcmp(server, "IP address");
	int i;

	if (show == shown)
		return false;
	shown = show;
	for (i = 1; i <= 12; i++)
	{
		char key[64];

		snprintf(key, sizeof(key), "ppsspp_pro_ad_hoc_server_address%02d", i);
		show_option(key, show);
	}
	return true;
}

/* ---- Names and addresses ---- */

/* The consoles of a linked session have one set of options and one user name between them, but a folder for saves each
 * ("player2"). What tells them apart on the air comes from the last name in that path: its number goes on the address and the
 * nickname, and the rest of it into the address. */
static char user_name[112];
/* One for as long as the content is loaded: the options are read again on every change. */
static char random_mac[18];

static bool read_mac(const char *text, u8 *mac)
{
	unsigned parts[6];
	int i;

	if (sscanf(text, "%02x:%02x:%02x:%02x:%02x:%02x", &parts[0], &parts[1], &parts[2], &parts[3], &parts[4], &parts[5]) != 6)
		return false;
	for (i = 0; i < 6; i++)
		mac[i] = (u8)parts[i];
	return true;
}

static void name_linked_console(void)
{
	const char *dir = NULL;
	const char *end, *digits, *name;
	char number[13];
	u8 mac[6];

	if (!psplink_has_bus() || !lr_environ(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &dir) || !dir)
		return;
	end = dir + strlen(dir);
	while (end > dir && (end[-1] == '/' || end[-1] == '\\'))
		end--;
	digits = end;
	while (digits > dir && digits[-1] >= '0' && digits[-1] <= '9')
		digits--;
	name = digits;
	while (name > dir && name[-1] != '/' && name[-1] != '\\')
		name--;
	strlcpy(number, digits, MIN(sizeof(number), (size_t)(end - digits) + 1));

	if (read_mac(g_Config.sMACAddress, mac))
	{
		const int player = atoi(number);
		u32 hash = 2166136261u;

		for (; name < digits; name++)
			hash = (hash ^ (u8)*name) * 16777619u;
		mac[3] ^= (u8)(hash >> 8);
		mac[4] ^= (u8)hash;
		/* The second console is the first with a number. */
		mac[5] += (u8)MAX(player - 1, 0);
		snprintf(g_Config.sMACAddress, sizeof(g_Config.sMACAddress), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	}
	snprintf(g_Config.sNickName, sizeof(g_Config.sNickName), "%s%s%s", user_name, number[0] ? " " : "", number);
}

/* Of each address there is an option for every digit. */
static void read_addresses(void)
{
	static char server[256];
	const char *value = get_option("ppsspp_change_pro_ad_hoc_server_address");
	int digits[12];
	size_t length = 0;
	char key[64];
	int i;

	if (value)
		strlcpy(server, value, sizeof(server));
	for (i = 0; i < 12; i++)
	{
		snprintf(key, sizeof(key), "ppsspp_change_mac_address%02d", i + 1);
		value = get_option(key);
		if (value && value[0])
		{
			if (i && i % 2 == 0)
				g_Config.sMACAddress[length++] = ':';
			g_Config.sMACAddress[length++] = value[0];
		}
		snprintf(key, sizeof(key), "ppsspp_pro_ad_hoc_server_address%02d", i + 1);
		value = get_option(key);
		digits[i] = value ? atoi(value) : 0;
	}
	g_Config.sMACAddress[length] = '\0';

	if (!strcmp(g_Config.sMACAddress, "00:00:00:00:00:00"))
	{
		if (!random_mac[0])
			config_random_mac(random_mac);
		strlcpy(g_Config.sMACAddress, random_mac, sizeof(g_Config.sMACAddress));
		for (i = 0; i < 12; i++)
		{
			struct retro_variable var;
			char digit[2];

			digit[0] = random_mac[i + i / 2];
			digit[1] = '\0';
			snprintf(key, sizeof(key), "ppsspp_change_mac_address%02d", i + 1);
			var.key = key;
			var.value = digit;
			lr_environ(RETRO_ENVIRONMENT_SET_VARIABLE, &var);
		}
	}
	name_linked_console();

	if (strcmp(server, "IP address"))
		strlcpy(g_Config.sProAdhocServer, server, sizeof(g_Config.sProAdhocServer));
	else
		snprintf(g_Config.sProAdhocServer, sizeof(g_Config.sProAdhocServer), "%d.%d.%d.%d",
			digits[0] * 100 + digits[1] * 10 + digits[2], digits[3] * 100 + digits[4] * 10 + digits[5],
			digits[6] * 100 + digits[7] * 10 + digits[8], digits[9] * 100 + digits[10] * 10 + digits[11]);
}

/* ---- The settings ---- */

static void read_language(void)
{
	const bool automatic = g_Config.iLanguage < 0;
	enum retro_language language = RETRO_LANGUAGE_ENGLISH;
	unsigned i, found = 0;

	if (automatic)
		lr_environ(RETRO_ENVIRONMENT_GET_LANGUAGE, &language);
	for (i = 0; i < ARRAY_SIZE(locales) && !found; i++)
		if (automatic ? locales[i].frontend == language : locales[i].psp == g_Config.iLanguage)
			found = i;
	g_Config.iLanguage = locales[found].psp;
	g_Config.sLanguageIni = locales[found].locale;
	translate_load(g_Config.sLanguageIni);
}

static bool on_gpu(void)
{
	return lr_video && lr_backend != RETRO_HW_CONTEXT_NONE;
}

/* The largest one whose picture the device can hold, or 0 where that isn't known (yet: there is no device before the context's
 * reset) */
static int max_internal_resolution(void)
{
	const int size = on_gpu() && lr_video->draw ? (int)lr_video->draw->caps.maxTextureSize : 0;

	return size > 0 ? MAX(1, size / NATIVEWIDTH) : 0;
}

static void read_resolution(void)
{
	const int largest = max_internal_resolution();
	const char *software = get_option("ppsspp_software_rendering");

	read_choice("ppsspp_internal_resolution", &g_Config.iInternalResolution, resolutions);
	/* Without a context, or an option that is known */
	if (lr_backend == RETRO_HW_CONTEXT_NONE || g_Config.iInternalResolution < 1 || g_Config.iInternalResolution > 10)
		g_Config.iInternalResolution = 1;
	if (largest && g_Config.iInternalResolution > largest)
	{
		WARN_LOG(LOG_G3D, "The device's textures are too small for %dx the PSP's resolution: %dx", g_Config.iInternalResolution, largest);
		g_Config.iInternalResolution = largest;
	}
	if (software && psp_boot_state() != BOOT_COMPLETE)
		g_Config.bSoftwareRendering = strcmp(software, "disabled") || lr_backend == RETRO_HW_CONTEXT_NONE;
	if (software && g_Config.bSoftwareRendering)
		g_Config.iInternalResolution = 1;
}

static void read_cpu_core(void)
{
#ifdef __EMSCRIPTEN__
	g_Config.iCpuCore = CPU_CORE_INTERPRETER;
#else
	read_choice("ppsspp_cpu_core", &g_Config.iCpuCore, cpu_cores);
	if (g_Config.iCpuCore == CPU_CORE_JIT && !system_can_jit())
		g_Config.iCpuCore = CPU_CORE_IR_INTERPRETER;
#endif
}

static void set_render_size(int resolution, bool crop)
{
	g_CoreParameter.renderWidth = resolution * NATIVEWIDTH;
	g_CoreParameter.renderHeight = resolution * (crop ? NATIVEHEIGHT - 2 : NATIVEHEIGHT);
	g_CoreParameter.pixelWidth = g_CoreParameter.renderWidth;
	g_CoreParameter.pixelHeight = g_CoreParameter.renderHeight;
}

static void send_av_info(unsigned command)
{
	struct retro_system_av_info info;

	retro_get_system_av_info(&info);
	lr_environ(command, &info);
}

/* The size of the output changed. Software has nothing to make anew, and Vulkan does it by itself. A frontend that gives no
 * context gets the software renderer, whatever the option says. */
static void resize_output(void)
{
	if (!on_gpu() || lr_video->gpuCore == GPUCORE_VULKAN || lr_video->gpuCore == GPUCORE_SOFTWARE)
		return;
#ifdef HAVE_DEKO3D
	/* The frontend may be showing the pictures made so far: they go when it is done with them. */
	lr_video->ops->output_size(lr_video, g_CoreParameter.pixelWidth, g_CoreParameter.pixelHeight);
	if (gpu)
		gpu_notify_render_resized();
#else
	lr_video->ops->context_reset(lr_video);
#endif
}

static void check_variables(void)
{
	const int resolution = g_Config.iInternalResolution;
	const int scaler = g_Config.iTexScalingType;
	const int scaling = g_Config.iTexScalingLevel;
	const int samples = g_Config.iMultiSampleLevel;
	const bool crop = g_Config.bDisplayCropTo16x9;
	const char *shader = g_Config.sTextureShaderName;
	const char *value;
	bool resized = false;
	unsigned i;

	for (i = 0; i < ARRAY_SIZE(choices); i++)
		read_choice(choices[i].key, choices[i].setting, choices[i].values);
	for (i = 0; i < ARRAY_SIZE(switches); i++)
	{
		value = get_option(switches[i].key);
		if (value)
			*switches[i].setting = strcmp(value, "disabled") != 0;
	}
	value = get_option("ppsspp_analog_deadzone");
	if (value)
		g_Config.fAnalogDeadzone = (float)atof(value);
	value = get_option("ppsspp_analog_sensitivity");
	if (value)
		g_Config.fAnalogSensitivity = (float)atof(value);
	value = get_option("ppsspp_texture_shader");
	for (i = 0; value && i < ARRAY_SIZE(texture_shaders); i++)
		if (!strcmp(value, texture_shaders[i].name))
			g_Config.sTextureShaderName = texture_shaders[i].shader;
	g_Config.bTexHardwareScaling = strcmp(g_Config.sTextureShaderName, "Off") != 0;
	read_cpu_core();
	read_resolution();
	read_addresses();
	read_language();

	if (gpu && (g_Config.iTexScalingType != scaler || g_Config.iTexScalingLevel != scaling || strcmp(g_Config.sTextureShaderName, shader)))
		gpu_notify_config_changed();

	option_resolution = g_Config.iInternalResolution;
	option_crop = g_Config.bDisplayCropTo16x9;
	if (upscaler_factor)
	{
		g_Config.iInternalResolution = upscaler_factor;
		g_Config.bDisplayCropTo16x9 = false;
	}

	if (g_Config.iInternalResolution != resolution && lr_backend != RETRO_HW_CONTEXT_NONE)
	{
		set_render_size(g_Config.iInternalResolution, false);
		if (gpu)
		{
			send_av_info(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO);
			gpu_notify_display_resized();
			resized = true;
		}
	}
	if (psp_boot_state() == BOOT_COMPLETE)
	{
		if (g_Config.bDisplayCropTo16x9 != crop)
		{
			if (gpu)
				gpu_notify_display_resized();
			resized = true;
		}
		if (gpu && g_Config.iMultiSampleLevel != samples)
			gpu_notify_render_resized();
		if (g_Config.bDisplayCropTo16x9 != crop)
			send_av_info(RETRO_ENVIRONMENT_SET_GEOMETRY);
	}
	if (resized)
		resize_output();
	set_variable_visibility();
}

/* Once a run: what the frontend's temporal upscaler asks for, when it changes. The frames only change size, so the frontend's
 * video driver stays as it is. */
static void poll_upscaler(void)
{
	int factor, resolution;
	bool crop, crop_changed;

	if (!lr_video || !gpu || (lr_video->gpuCore != GPUCORE_VULKAN && lr_video->gpuCore != GPUCORE_DIRECTX12))
		return;
	tu_frame_shown(60000.0 / 1001.0);
	factor = tu_poll_factor(10);
	if (factor == upscaler_factor)
		return;
	upscaler_factor = factor;

	resolution = factor ? factor : option_resolution;
	crop = factor ? false : option_crop;
	crop_changed = crop != g_Config.bDisplayCropTo16x9;
	if (resolution != g_Config.iInternalResolution || crop_changed)
	{
		g_Config.iInternalResolution = resolution;
		g_Config.bDisplayCropTo16x9 = crop;
		set_render_size(resolution, crop);
		lr_video->ops->output_size(lr_video, g_CoreParameter.pixelWidth, g_CoreParameter.pixelHeight);
		gpu_notify_display_resized();
		gpu_notify_render_resized();
		if (crop_changed)
			send_av_info(RETRO_ENVIRONMENT_SET_GEOMETRY);
	}
	/* Neither does anything while the upscaler picks the size. */
	show_option("ppsspp_internal_resolution", !factor);
	show_option("ppsspp_cropto16x9", !factor);
}

/* ---- Frames ---- */

/* show: the picture is done. */
static void end_frame(DrawContext *draw, bool show)
{
	if (gpu)
	{
		gpu_end_host_frame();
		if (draw && show)
			gpu_prepare_display();
	}
	if (draw)
	{
		/* The backbuffer has to be bound somewhere. */
		if (!picture_begun)
			draw_bind_target(draw, NULL, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, "BackBuffer");
		if (gpu && show)
			gpu_show_display();
		draw_end_frame(draw);
		draw_present(draw);
	}
	frame_open = false;
	held_runs = 0;
	if (show)
		picture_begun = false;
}

void lr_finish_held_frame(void)
{
	/* The emu thread holds none open, and the state is its own. */
	if (lr_emu_thread)
		return;
	if (frame_open && lr_video)
	{
		end_frame(lr_video->draw, true);
		frame_held = false;
	}
	frame_open = false;
	held_runs = 0;
}

static void begin_frame(DrawContext *draw)
{
	if (frame_open && gpu && draw)
	{
		gpu_continue_host_frame();
		return;
	}
	if (draw)
		draw_begin_frame(draw);
	if (gpu)
		gpu_begin_host_frame();
	frame_open = true;
}

static void begin_picture(DrawContext *draw)
{
	const DrawLoad load = picture_begun ? DRAW_LOAD_KEEP : DRAW_LOAD_CLEAR;

	if (!gpu || !draw || !gpu_draws_to_output())
	{
		picture_begun = false;
		return;
	}
	draw_bind_target(draw, NULL, load, load, load, "Output");
	if (!picture_begun)
	{
		picture_runs = 0;
		picture_drawn = false;
	}
	picture_begun = true;
}

/* A picture that nothing was drawn in may take forever: the last one stays. */
static bool picture_done(void)
{
	picture_drawn |= gpuStats.perFrame.numDrawCalls != 0;
	return gpu_picture_done() || (picture_drawn && ++picture_runs >= PICTURE_RUNS_MAX);
}

static void emulate_frame(void)
{
	DrawContext *draw = lr_video->draw;

	/* They are a frame's: left alone they would add up over the session, and overflow. */
	if (!Core_IsStopped())
		memset(&gpuStats.perFrame, 0, sizeof(gpuStats.perFrame));
	/* Here, where the PSP runs: they touch its memory. */
	take_cheats(true);

	/* A frame begun while the queue still runs the ones before would wait for it. The run returns instead and the frontend
	 * shows the last picture: the wait is the frontend's to pace, a run at a time. Not with other consoles in the air: there
	 * every run is a frame of the link's time too. */
	if (!frame_open && gpu && draw && !lr_emu_thread && !psplink_others() && queue_runs < QUEUE_RUNS_MAX && draw_queue_behind(draw))
	{
		queue_runs++;
		lr_runs_behind++;
		frame_held = true;
		return;
	}
	queue_runs = 0;
	begin_frame(draw);
	begin_picture(draw);
	frame_held = false;
	adhoc_frame();

	psp_run_frame();
	if (CORE_STATE() == CORE_NEXTFRAME || CORE_STATE() == CORE_POWERDOWN)
		SET_CORE_STATE(CORE_RUNNING_CPU);

	if (gpu && draw && !lr_emu_thread && held_runs < HELD_RUNS_MAX && draw_pipelines_pending(draw))
	{
		held_runs++;
		lr_frames_held++;
		frame_held = true;
		return;
	}
	if (picture_begun && !picture_done())
	{
		frame_held = true;
		/* What was drawn goes out where the frontend has the context next, or waits for it. The picture is its own, and it
		 * isn't told of it yet. */
		if (lr_emu_thread || lr_video->ops->hold)
		{
			gpu_finish_drawing();
			end_frame(draw, false);
		}
		return;
	}
	end_frame(draw, true);
}

/* ---- The emu thread ---- */

lr_emu_state_t lr_emu_state(void)
{
	return (lr_emu_state_t)retro_atomic_load_acquire_int(&emu_state);
}

static void set_emu_state(lr_emu_state_t state)
{
	retro_atomic_store_release_int(&emu_state, state);
	parking_notify(&emu_state);
}

static bool has_work(void *arg)
{
	return retro_atomic_load_acquire_int(&frame_requested) || lr_emu_state() != LR_EMU_RUNNING;
}

static bool not_paused(void *arg)
{
	return lr_emu_state() != LR_EMU_PAUSED;
}

static void emu_thread_main(void *arg)
{
	SetCurrentThreadName("EmuThread");
	for (;;)
	{
		switch (lr_emu_state())
		{
		case LR_EMU_RUNNING:
			/* A run is one frame, after the input was polled: the PSP isn't to get ahead of it. */
			parking_wait(&emu_state, has_work, NULL);
			if (lr_emu_state() == LR_EMU_RUNNING && retro_atomic_exchange_int(&frame_requested, 0))
				emulate_frame();
			break;
		case LR_EMU_PAUSE_REQUESTED:
			/* Unless it is to quit by now. What is queued behind this frame's work tells the frontend that all of it is
			 * through. */
			/* The other thread can't fetch what is still on the GPU. */
			ResolveAllVideoMemory();
			if (retro_atomic_cas_int(&emu_state, LR_EMU_PAUSE_REQUESTED, LR_EMU_PAUSED))
				lr_video->ops->notify_paused(lr_video);
			break;
		case LR_EMU_PAUSED:
			parking_wait(&emu_state, not_paused, NULL);
			break;
		default:
			ResolveAllVideoMemory();
			lr_video->ops->notify_exit(lr_video);
			retro_atomic_store_release_int(&emu_state, LR_EMU_STOPPED);
			return;
		}
	}
}

void lr_emu_start(void)
{
	const lr_emu_state_t state = lr_emu_state();

	if (!lr_emu_thread || state == LR_EMU_RUNNING || (emu_thread && state != LR_EMU_PAUSED))
		return;
	set_emu_state(LR_EMU_RUNNING);
	if (state == LR_EMU_PAUSED)
		return;
	lr_video->ops->thread_start(lr_video);
	emu_thread = sthread_create(emu_thread_main, NULL);
}

/* From any state: unloading while it is paused, as retro_serialize_size() leaves it, must not leave a thread over what was
 * freed. */
void lr_emu_stop(void)
{
	if (!emu_thread)
		return;
	if (lr_emu_state() != LR_EMU_STOPPED)
		set_emu_state(LR_EMU_QUIT_REQUESTED);
	/* The frames that are left */
	while (lr_video->ops->thread_frame(lr_video, false))
		;
	sthread_join(emu_thread);
	emu_thread = NULL;
	retro_atomic_store_relaxed_int(&frame_requested, 0);
	lr_video->ops->thread_end(lr_video);
}

/* At the end of a frame, and with what was queued done, readbacks included */
void lr_emu_pause(void)
{
	if (lr_emu_state() != LR_EMU_RUNNING)
		return;
	set_emu_state(LR_EMU_PAUSE_REQUESTED);
	lr_video->ops->thread_run_until_paused(lr_video);
}

/* ---- Input ---- */

static float clamp_axis(float value)
{
	return value < -1.0f ? -1.0f : value > 1.0f ? 1.0f : value;
}

static float read_axis(unsigned stick, unsigned axis)
{
	return input_state(0, RETRO_DEVICE_ANALOG, stick, axis) / (axis == RETRO_DEVICE_ID_ANALOG_Y ? -32767.0f : 32767.0f);
}

/* The circle of a gamepad's stick to the PSP's square, with the dead zone and the sensitivity */
static void map_stick(float *x, float *y)
{
	float norm = MAX(fabsf(*x), fabsf(*y));
	float mapped;

	if (norm == 0.0f)
		return;
	if (g_Config.bAnalogIsCircular)
	{
		const float length = sqrtf(*x * *x + *y * *y);

		*x *= length / norm;
		*y *= length / norm;
		norm = length;
	}
	mapped = (norm - g_Config.fAnalogDeadzone) / (1.0f - g_Config.fAnalogDeadzone);
	mapped = mapped > 0.0f ? clamp_axis(MIN(mapped, 1.0f) * g_Config.fAnalogSensitivity) : 0.0f;
	*x = clamp_axis(*x / norm * mapped);
	*y = clamp_axis(*y / norm * mapped);
}

static void update_input(void)
{
	static const struct
	{
		u32 retro;
		u32 psp;
	} map[] =
	{
		{ RETRO_DEVICE_ID_JOYPAD_UP, CTRL_UP },
		{ RETRO_DEVICE_ID_JOYPAD_DOWN, CTRL_DOWN },
		{ RETRO_DEVICE_ID_JOYPAD_LEFT, CTRL_LEFT },
		{ RETRO_DEVICE_ID_JOYPAD_RIGHT, CTRL_RIGHT },
		{ RETRO_DEVICE_ID_JOYPAD_X, CTRL_TRIANGLE },
		{ RETRO_DEVICE_ID_JOYPAD_A, CTRL_CIRCLE },
		{ RETRO_DEVICE_ID_JOYPAD_B, CTRL_CROSS },
		{ RETRO_DEVICE_ID_JOYPAD_Y, CTRL_SQUARE },
		{ RETRO_DEVICE_ID_JOYPAD_L, CTRL_LTRIGGER },
		{ RETRO_DEVICE_ID_JOYPAD_R, CTRL_RTRIGGER },
		{ RETRO_DEVICE_ID_JOYPAD_START, CTRL_START },
		{ RETRO_DEVICE_ID_JOYPAD_SELECT, CTRL_SELECT }
	};
	float left[2], right[2];
	int16_t pad = 0;
	u32 all = 0;
	u32 down = 0;
	unsigned i;

	input_poll();
	if (input_bitmasks)
		pad = input_state(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
	else
		for (i = RETRO_DEVICE_ID_JOYPAD_B; i <= RETRO_DEVICE_ID_JOYPAD_R; i++)
			if (input_state(0, RETRO_DEVICE_JOYPAD, 0, i))
				pad |= 1 << i;
	for (i = 0; i < ARRAY_SIZE(map); i++)
	{
		all |= map[i].psp;
		if (pad & (1 << map[i].retro))
			down |= map[i].psp;
	}
	/* At once, rather than twelve states in between */
	__CtrlUpdateButtons(down, all & ~down);

	left[0] = read_axis(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
	left[1] = read_axis(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y);
	right[0] = read_axis(RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X);
	right[1] = read_axis(RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y);
	map_stick(&left[0], &left[1]);
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, left[0], left[1]);
	__CtrlSetAnalogXY(CTRL_STICK_RIGHT, right[0], right[1]);
}

/* ---- The frontend's setup ---- */

static void log_to_frontend(int level, const char *channel, const char *text)
{
	enum retro_log_level to;

	switch (level)
	{
	case ERROR_LEVEL: to = RETRO_LOG_ERROR; break;
	case NOTICE_LEVEL:
	case WARNING_LEVEL: to = RETRO_LOG_WARN; break;
	case INFO_LEVEL: to = RETRO_LOG_INFO; break;
	default: to = RETRO_LOG_DEBUG; break;
	}
	frontend_log(to, "[%s] %s", channel, text);
}

/* The newest version of the interface that the frontend has. NULL if none */
static struct retro_video_decode_interface *find_video_decoder(void)
{
	static struct retro_video_decode_interface iface;
	unsigned version;

	for (version = RETRO_VIDEO_DECODE_INTERFACE_VERSION; version; version--)
	{
		memset(&iface, 0, sizeof(iface));
		iface.interface_version = version;
		if (lr_environ(RETRO_ENVIRONMENT_GET_VIDEO_DECODE_INTERFACE, &iface))
			return iface.interface_version >= 1 && iface.interface_version <= RETRO_VIDEO_DECODE_INTERFACE_VERSION
				&& iface.open && iface.decode && iface.drain && iface.close ? &iface : NULL;
	}
	return NULL;
}

void retro_set_environment(retro_environment_t cb)
{
	struct retro_core_options_update_display_callback display;
	struct retro_vfs_interface_info vfs;
	bool categories = false;

	lr_environ = cb;
	avc_set_frontend_decoder(find_video_decoder());
	libretro_set_core_options(cb, &categories);
	display.callback = set_variable_visibility;
	cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK, &display);

	vfs.required_interface_version = 2;
	vfs.iface = NULL;
	if (cb(RETRO_ENVIRONMENT_GET_VFS_INTERFACE, &vfs))
	{
		filestream_vfs_init(&vfs);
		path_vfs_init(&vfs);
	}
}

void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb)
{
	audio_batch = cb;
}

void retro_set_audio_sample(retro_audio_sample_t cb)
{
}

void retro_set_input_poll(retro_input_poll_t cb)
{
	input_poll = cb;
}

void retro_set_input_state(retro_input_state_t cb)
{
	input_state = cb;
}

static void describe_input(void)
{
	static const struct retro_controller_description controllers[] =
	{
		{ "PSP", RETRO_DEVICE_JOYPAD },
		{ NULL, 0 }
	};
	static const struct retro_controller_info ports[] =
	{
		{ controllers, 1 },
		{ NULL, 0 }
	};
	static const struct retro_input_descriptor descriptors[] =
	{
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "D-Pad Left" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "D-Pad Down" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "Cross" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "Circle" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "Triangle" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Square" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "L" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "R" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X, "Right Analog X" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y, "Right Analog Y" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Left Analog X" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, "Left Analog Y" },
		{ 0, 0, 0, 0, NULL }
	};

	lr_environ(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, (void *)descriptors);
	lr_environ(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void *)ports);
	input_bitmasks = lr_environ(RETRO_ENVIRONMENT_GET_INPUT_BITMASKS, NULL);
}

static void warn_of_missing_files(void)
{
	static const char text[] = "Core system files missing, expect bugs.";
	unsigned version = 0;

	lr_environ(RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION, &version);
	if (version >= 1)
	{
		struct retro_message_ext message;

		message.msg = text;
		message.duration = 3000;
		message.priority = 3;
		message.level = RETRO_LOG_WARN;
		message.target = RETRO_MESSAGE_TARGET_ALL;
		message.type = RETRO_MESSAGE_TYPE_NOTIFICATION;
		message.progress = -1;
		lr_environ(RETRO_ENVIRONMENT_SET_MESSAGE_EXT, &message);
	}
	else
	{
		struct retro_message message;

		message.msg = text;
		message.frames = 180;
		lr_environ(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
	}
	WARN_LOG(LOG_System, "Please check the docs for more informations on how to install the PPSSPP assets: "
		"https://docs.libretro.com/library/ppsspp/");
}

static void set_directories(void)
{
	const char *dir = NULL;
	char path[2048];

	if (lr_environ(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) && dir)
		fill_pathname_join(path, dir, "PPSSPP", sizeof(path));
	else
		strlcpy(path, "/PPSSPP", sizeof(path));
	asset_set_directory(path);
	dir = NULL;
	memstick_set_directory(lr_environ(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &dir) && dir ? dir : "");

	/* Without this one, all of them are missing. */
	asset_path("compat.ini", path, sizeof(path));
	if (!filestream_exists(path))
		warn_of_missing_files();
}

void retro_init(void)
{
	struct retro_log_callback log;
	const char *name = NULL;

	SetCurrentThreadName("Main");
	cpu_info_detect();
	log.log = NULL;
	if (lr_environ(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log))
	{
		frontend_log = log.log;
		log_set_output(frontend_log ? log_to_frontend : NULL);
	}
	describe_input();

	InitInstanceCounter();
	config_defaults();
	g_Config.iInternalResolution = 0;
	if (lr_environ(RETRO_ENVIRONMENT_GET_USERNAME, &name) && name)
		strlcpy(g_Config.sNickName, name, sizeof(g_Config.sNickName));
	strlcpy(user_name, g_Config.sNickName, sizeof(user_name));
	set_directories();

	workers_start((int)cpu_features_get_core_amount());
	audio_init();
}

void retro_deinit(void)
{
	workers_stop();
	translate_unload();
	asset_set_directory(NULL);
	ShutdownInstanceCounter();
	log_set_output(NULL);
	input_bitmasks = false;
	audio_free();
#ifdef HAVE_SWITCH_CODE
	switch_memory_release();
#endif
}

void retro_set_controller_port_device(unsigned port, unsigned device)
{
}

void retro_get_system_info(struct retro_system_info *info)
{
	memset(info, 0, sizeof(*info));
	info->library_name = "PPSSPP";
	info->library_version = PPSSPP_GIT_VERSION;
	info->need_fullpath = true;
	info->valid_extensions = "elf|iso|cso|prx|pbp|chd";
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
	const int resolution = g_Config.iInternalResolution;

	memset(info, 0, sizeof(*info));
	info->timing.fps = 60.0 / 1.001;
	info->timing.sample_rate = SAMPLERATE;
	set_render_size(resolution, g_Config.bDisplayCropTo16x9);
	info->geometry.base_width = g_CoreParameter.pixelWidth;
	info->geometry.base_height = g_CoreParameter.pixelHeight;
	info->geometry.max_width = resolution * NATIVEWIDTH;
	info->geometry.max_height = resolution * NATIVEHEIGHT;
	info->geometry.aspect_ratio = (float)info->geometry.base_width / (float)info->geometry.base_height;
}

unsigned retro_api_version(void)
{
	return RETRO_API_VERSION;
}

unsigned retro_get_region(void)
{
	return RETRO_REGION_NTSC;
}

/* ---- Content ---- */

static DrawContext *frontend_draw(void)
{
	return lr_video ? lr_video->draw : NULL;
}

static void drop_early_state(void)
{
	free(early_state);
	early_state = NULL;
	early_state_size = 0;
}

bool retro_load_game(const struct retro_game_info *game)
{
	enum retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;
	int backend = lr_backend;
	bool vulkan;

	if (!lr_environ(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format))
	{
		ERROR_LOG(LOG_System, "XRGB8888 is not supported.");
		return false;
	}
	read_choice("ppsspp_backend", &backend, backends);
	lr_backend = (enum retro_hw_context_type)backend;
	lr_video = lr_video_create();
	if (!lr_video)
		return false;
	INFO_LOG(LOG_System, "Using %s backend", lr_video->name);
	gpu_frontend_draw = frontend_draw;
	lr_emu_thread = lr_video->ops->thread_start != NULL;

	/* Where there is no JIT, and the option isn't either */
	g_Config.iCpuCore = CPU_CORE_INTERPRETER;
	memset(&g_CoreParameter, 0, sizeof(g_CoreParameter));
	g_CoreParameter.renderScaleFactor = 1;
	strlcpy(g_CoreParameter.fileToStart, game->path, sizeof(g_CoreParameter.fileToStart));
#ifdef _WIN32
	string_replace_all_chars(g_CoreParameter.fileToStart, '\\', '/');
#endif
	g_CoreParameter.gpuCore = lr_video->gpuCore;
	psplink_load(lr_environ, frontend_log);
	random_mac[0] = '\0';
	check_variables();
	pspclock_load(lr_environ);
	late_software_rendering = lr_video->gpuCore == GPUCORE_GLES && g_Config.bSoftwareRendering;
	if (late_software_rendering)
		g_Config.bSoftwareRendering = false;
	g_CoreParameter.cpuCore = g_Config.iCpuCore;

	vulkan = g_Config.iGPUBackend == GPU_BACKEND_VULKAN;
	show_option("ppsspp_mulitsample_level", vulkan);
	show_option("ppsspp_texture_shader", vulkan);
	show_option("ppsspp_inflight_frames", vulkan || g_Config.iGPUBackend == GPU_BACKEND_OPENGL);
	set_variable_visibility();

	/* The runs ask how far it is: most errors come then. */
	pending_boot = psp_boot_start();
	if (!pending_boot)
	{
		ERROR_LOG(LOG_Boot, "%s", psp_boot_error());
		return false;
	}
	/* The other renderers have to have their context first. */
	return lr_video->gpuCore != GPUCORE_SOFTWARE || lr_finish_boot_for_link();
}

bool retro_load_game_special(unsigned type, const struct retro_game_info *info, size_t num)
{
	return false;
}

void retro_unload_game(void)
{
	psplink_unload();
	pspclock_unload();
	take_cheats(false);
	pending_boot = false;
	drop_early_state();
	if (!lr_video)
		return;
	lr_finish_held_frame();
	lr_emu_stop();
	lr_video_lock(lr_video);
	psp_shutdown();
	lr_video_unlock(lr_video);
	audio_output_clear();
	lr_video_destroy(lr_video);
	lr_video = NULL;
	picture_begun = false;
	gpu_frontend_draw = NULL;
}

void retro_reset(void)
{
	BootState state;

	lr_finish_held_frame();
	/* The next run starts it again. */
	lr_emu_stop();
	if (!pending_boot)
	{
		PSPTimeval now;

		__RtcTimeOfDay(&now);
		pspclock_go_on_from(now.tv_sec);
	}

	lr_video_lock(lr_video);
	psp_shutdown();
	tu_reset();
	audio_output_clear();
	pending_boot = false;
	drop_early_state();
	state = psp_boot_start() ? psp_boot_wait() : BOOT_FAILED;
	lr_video_unlock(lr_video);
	if (state != BOOT_COMPLETE)
	{
		ERROR_LOG(LOG_Boot, "%s", psp_boot_error());
		lr_environ(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
	}
}

/* Ends the boot that retro_load_game() started, once the loader thread is through. False while it isn't (unless this is to wait
 * for it), and when it failed: then pending_boot is false too. */
static bool finish_boot(bool wait)
{
	BootState state;

	lr_video_lock(lr_video);
	state = wait ? psp_boot_wait() : psp_boot_update();
	lr_video_unlock(lr_video);
	if (state == BOOT_FAILED)
	{
		pending_boot = false;
		ERROR_LOG(LOG_Boot, "%s", psp_boot_error());
		lr_environ(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
	}
	if (state != BOOT_COMPLETE)
		return false;

	SET_CORE_STATE(CORE_RUNNING_CPU);
	pending_boot = false;
	if (early_state)
		retro_unserialize(early_state, early_state_size);
	drop_early_state();
	return true;
}

/* On a link bus the runs that a boot takes would be frames of the room's time, as many as the host's disk makes of them, in which
 * the console is not there and has no state to save. So there it is over before the first run, in the load or the context reset. */
bool lr_finish_boot_for_link(void)
{
	return !pending_boot || !psplink_has_bus() || finish_boot(true);
}

static void update_options(void)
{
	/* The context may turn out to have a device that can't hold the picture that is asked for. */
	const int largest = upscaler_factor ? 0 : max_internal_resolution();
	bool updated = false;

	lr_environ(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated);
	if (!updated && (!largest || g_Config.iInternalResolution <= largest))
		return;
	/* It reads them in the middle of a frame. The run resumes it. */
	lr_emu_pause();
	check_variables();
}

void retro_run(void)
{
	SceNetEtherAddr mac;

	if (pending_boot && !finish_boot(false))
	{
		if (pending_boot)
		{
			update_input();
			lr_video_swap(lr_video);
		}
		return;
	}
	if (late_software_rendering)
	{
		late_software_rendering = false;
		g_Config.bSoftwareRendering = true;
		retro_reset();
	}
	update_options();
	poll_upscaler();
	update_input();

	/* The wireless LAN switch, and what the last frame put in the air for this one */
	getLocalMac(&mac);
	psplink_begin_run(g_Config.bEnableWlan, mac.data, g_Config.sNickName);

	if (lr_emu_thread)
	{
		/* From a pause too: a retro_serialize_size() alone must not stop the game. */
		lr_emu_start();
		/* Unless the last one is still to be drawn */
		if (!lr_video->ops->thread_held(lr_video))
		{
			retro_atomic_store_release_int(&frame_requested, 1);
			parking_notify(&emu_state);
		}
		/* With other consoles in the air every run is a frame. */
		if (!lr_video->ops->thread_frame(lr_video, !psplink_others()))
		{
			psplink_end_run();
			return;
		}
		if (lr_video->ops->thread_held(lr_video))
		{
			lr_frames_held++;
			lr_video_repeat();
			psplink_end_run();
			return;
		}
	}
	else
	{
		if (lr_video->ops->frame_begin)
			lr_video->ops->frame_begin(lr_video);
		emulate_frame();
	}

	if (frame_held)
	{
		if (lr_video->ops->hold)
			lr_video->ops->hold(lr_video);
		lr_video_repeat();
	}
	else
		lr_video_swap(lr_video);
	/* The frame's emulation is over, on its own thread too: what it sent goes out. */
	psplink_end_run();
	audio_upload();
}

/* ---- States ---- */

size_t retro_serialize_size(void)
{
	PointerWrap state;
	size_t size;

	/* Before there is a GPU nobody knows. */
	if (!gpu)
		return 128 * 1024 * 1024;
	lr_emu_pause();
	lr_video_lock(lr_video);
	state_measure(&state);
	save_state_do(&state);
	lr_video_unlock(lr_video);
	size = state_offset(&state);
	/* The sockets' buffers fill and empty: a frontend may ask only once. */
	if (adhocOverLink)
		size += adhoclink_state_size();
	/* It stays paused: what follows is the state itself. */
	return (size + 0x800000) & ~(size_t)0x7FFFFF;
}

bool retro_serialize(void *data, size_t size)
{
	PointerWrap state;
	bool ok;

	if (!gpu)
		return false;
	lr_emu_pause();
	lr_video_lock(lr_video);
	/* It may have grown since the frontend asked for the size. */
	state_write(&state, data, size);
	save_state_do(&state);
	ok = !state_failed(&state);
	/* The rest is the frontend's memory as it was: the same state has to have the same bytes. */
	if (ok)
		memset(state.at, 0, state_remaining(&state));
	else
		ERROR_LOG(LOG_SaveState, "The savestate does not fit in the frontend's buffer (%d bytes)", (int)size);
	lr_video_unlock(lr_video);
	lr_emu_start();
	return ok;
}

bool retro_unserialize(const void *data, size_t size)
{
	PointerWrap state;
	bool ok;

	if (!gpu)
	{
		void *copy = malloc(size);

		if (!copy)
			return false;
		memcpy(copy, data, size);
		free(early_state);
		early_state = copy;
		early_state_size = size;
		return true;
	}
	lr_finish_held_frame();
	lr_emu_pause();
	lr_video_lock(lr_video);
	state_read(&state, data, size);
	save_state_do(&state);
	ok = !state_failed(&state);
	lr_video_unlock(lr_video);
	if (ok && save_state_was_halted())
		SET_CORE_STATE(CORE_RUNTIME_ERROR);
	else if (ok && CORE_STATE() == CORE_RUNTIME_ERROR)
		SET_CORE_STATE(CORE_RUNNING_CPU);
	/* What is drawn next does not follow what was shown last. */
	tu_reset();
	lr_emu_start();
	return ok;
}

/* Frontends ask for both right after the load, before the PSP has its memory. */
void *retro_get_memory_data(unsigned id)
{
	return id == RETRO_MEMORY_SYSTEM_RAM && mem_map_active() ? GetPointerWriteUnchecked(PSP_GetKernelMemoryBase()) : NULL;
}

size_t retro_get_memory_size(unsigned id)
{
	return id == RETRO_MEMORY_SYSTEM_RAM && mem_map_active() ? g_MemorySize : 0;
}

/* ---- What the core asks the system ---- */

int system_android_version(void)
{
#if PPSSPP_PLATFORM(ANDROID)
	char sdk[PROP_VALUE_MAX] = { 0 };

	if (__system_property_get("ro.build.version.sdk", sdk))
		return atoi(sdk);
#endif
	return -1;
}

bool system_can_jit(void)
{
#if PPSSPP_PLATFORM(IOS)
	bool can = false;

	return lr_environ(RETRO_ENVIRONMENT_GET_JIT_CAPABLE, &can) && can;
#elif defined(HAVE_SWITCH_CODE)
	return switch_code_available() != 0;
#else
	return true;
#endif
}
