/* The settings C modules read, one function each. */

#pragma once

#include <stddef.h>
#include <boolean.h>

/* How long files take. */
enum {
	IOTIMING_FAST = 0,
	IOTIMING_HOST = 1,
	IOTIMING_REALISTIC = 2,
	IOTIMING_UMDSLOWREALISTIC = 3
};

/* Between consoles that don't reach each other */

/* The libraries that can run for real in place of ours. These are in save states and settings. */
enum {
	HLE_LIB_FONT       = 1 << 0,
	HLE_LIB_ATRAC      = 1 << 1,
	HLE_LIB_PSMF       = 1 << 2,
	HLE_LIB_PSMFPLAYER = 1 << 3,
	HLE_LIB_MPEG       = 1 << 4,
	HLE_LIB_MP3        = 1 << 5,
	HLE_LIB_PARSEHTTP  = 1 << 6,
	HLE_LIB_CCC        = 1 << 7,   /* character conversion */
	/* Swaps in flash0:/kd/libmp4.prx and mp4msv.prx, which then decode through our sceAudiocodec. */
	HLE_LIB_MP4        = 1 << 8,
	/* Small leaf libraries games carry on the disc themselves. None of them is provided in any
	 * firmware version. */
	HLE_LIB_DEFLT      = 1 << 9,
	HLE_LIB_ADLER      = 1 << 10,
	HLE_LIB_MD5        = 1 << 11,
	HLE_LIB_SHA256     = 1 << 12,
	HLE_LIB_MT19937    = 1 << 13,
	HLE_LIB_SFMT19937  = 1 << 14,
	HLE_LIB_HEAP       = 1 << 15,
	HLE_LIB_PARSEURI   = 1 << 16
	/* TODO: Some of the networking libraries may be interesting candidates, like HTTP. */
};

/* How the CPU is emulated */
enum {
	CPU_CORE_INTERPRETER    = 0,
	CPU_CORE_JIT            = 1,
	CPU_CORE_IR_INTERPRETER = 2
};

#ifdef __cplusplus
extern "C" {
#endif

int config_psp_model(void);
/* In MHz, 0 for what the game sets. */
int config_locked_cpu_speed(void);
/* PSP_SYSTEMPARAM_BUTTON_* */
int config_button_preference(void);
bool config_ignore_bad_memory_access(void);
/* Whether the jits leave out checks of addresses. */
bool config_fast_memory(void);
bool config_separate_sas_thread(void);
/* How many times the size of a PSP's a dialog may be drawn, and shown, at. */
int config_render_zoom(void);
bool config_software_rendering(void);
/* Whether there are any. */
bool config_cheats(void);
/* Frames that aren't drawn after each one that is. */
int config_frame_skip(void);
/* Framebuffers aren't kept: what is drawn goes to the screen. */
bool config_skip_buffer_effects(void);
/* A frame of the host's for each vblank, whether there is something new or not. */
bool config_every_frame(void);
/* IOTIMING_* */
int config_io_timing(void);
bool config_memstick_inserted(void);
bool config_wlan_enabled(void);
/* Ad hoc mode */
const char *config_adhoc_server(void);
bool config_adhoc_server_enabled(void);
/* What the host's ports are above the game's */
int config_adhoc_port_offset(void);
/* The least that a socket's timeout is */
int config_adhoc_min_timeout_ms(void);
/* The first attempt to connect waits, whatever the game wants. */
bool config_adhoc_forced_connect(void);
/* 0 for what the console chooses */
int config_adhoc_channel(void);
const char *config_nickname(void);
/* -1 for the frontend's, which is what the code is: "en_US" */
int config_language(void);
const char *config_language_code(void);
/* "01:23:45:67:89:ab" */
const char *config_mac_address(void);
/* The core's */
const char *config_version(void);
/* What the frontend was told to run. */
const char *psp_boot_path(void);
/* The ID of the game that runs, "ULUS12345". */
void psp_disc_id(char *out, size_t size);

#ifdef __cplusplus
}
#endif
