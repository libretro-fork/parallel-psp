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
enum {
	ADHOC_RELAY_AUTO = 0,      /* where the ad hoc server has one */
	ADHOC_RELAY_ON = 1,
	ADHOC_RELAY_OFF = 2
};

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

/* What of the game's is written to the host's directory for dumps */
enum {
	DUMP_EBOOT   = 1 << 0,
	DUMP_PRX     = 1 << 1,
	DUMP_PBP_ISO = 1 << 3
};

/* How the CPU is emulated */
enum {
	CPU_CORE_INTERPRETER    = 0,
	CPU_CORE_JIT            = 1,
	CPU_CORE_IR_INTERPRETER = 2,
	CPU_CORE_JIT_IR         = 3
};

#ifdef __cplusplus
extern "C" {
#endif

int config_psp_model(void);
/* In MHz, 0 for what the game sets. */
int config_locked_cpu_speed(void);
bool config_sound_enabled(void);
/* PSP_SYSTEMPARAM_BUTTON_* */
int config_button_preference(void);
bool config_ignore_bad_memory_access(void);
bool config_separate_sas_thread(void);
/* What the reverb is multiplied with. */
float config_reverb_gain(void);
/* The older way to play Atrac3 and Atrac3+, see AtracBase.h. */
bool config_use_old_atrac(void);
/* How many times the size of a PSP's a dialog may be drawn, and shown, at. */
int config_render_zoom(void);
bool config_software_rendering(void);
/* Whether there are any, and how often they run. */
bool config_cheats(void);
int config_cheat_refresh_ms(void);
/* Frames that aren't drawn after each one that is. */
int config_frame_skip(void);
/* Framebuffers aren't kept: what is drawn goes to the screen. */
bool config_skip_buffer_effects(void);
/* A frame of the host's for each vblank, whether there is something new or not. */
bool config_every_frame(void);
/* In Hz: what the PSP's 59.94 are taken for */
int config_refresh_rate(void);
/* What the display is shown as. */
float config_display_aspect(void);
/* IOTIMING_* */
int config_io_timing(void);
bool config_memstick_inserted(void);
int config_memstick_size_gb(void);
/* What the host has free counts too. */
bool config_accurate_free_space(void);
/* The host's directory with the save data of all games. False if it doesn't fit. */
bool config_savedata_dir(char *out, size_t size);
/* And with the plugins */
bool config_plugins_dir(char *out, size_t size);
bool config_load_plugins(void);
bool config_enable_plugins(void);
/* DUMP_* that the player wants, and where they go. */
int config_dump_types(void);
bool config_dump_dir(char *out, size_t size);
/* HLE_LIB_* that the player wants to run for real, and those they don't. */
int config_disabled_hle(void);
int config_forced_hle(void);
bool config_replace_functions(void);
/* The game's divisions by zero that it wants to know of stop it. */
bool config_fpu_exception_traps(void);
/* 660 for 6.60 */
int config_firmware_version(void);
bool config_wlan_enabled(void);
/* Infrastructure mode. A string is good until the settings change. */
bool config_infra_auto_dns(void);
bool config_infra_download(void);
const char *config_infra_dns_server(void);
const char *config_infra_username(void);
/* Ad hoc mode */
const char *config_adhoc_server(void);
bool config_adhoc_server_enabled(void);
/* ADHOC_RELAY_* */
int config_adhoc_relay(void);
/* What the host's ports are above the game's */
int config_adhoc_port_offset(void);
/* The least that a socket's timeout is */
int config_adhoc_min_timeout_ms(void);
/* The first attempt to connect waits, whatever the game wants. */
bool config_adhoc_forced_connect(void);
/* 0 for what the console chooses */
int config_adhoc_channel(void);
const char *config_nickname(void);
/* As sceUtility has them: PSP_SYSTEMPARAM_* */
int config_time_format(void);
int config_date_format(void);
int config_time_zone(void);
bool config_daylight_savings(void);
int config_parental_level(void);
bool config_wlan_power_save(void);
/* -1 for the frontend's, which is what the code is: "en_US" */
int config_language(void);
const char *config_language_code(void);
/* Save data as a PSP has it */
bool config_encrypt_save(void);
/* "01:23:45:67:89:ab" */
const char *config_mac_address(void);
/* What the player has in place of a host, or NULL. */
const char *config_host_alias(const char *host);
/* A URL, or the path of a file of the player's */
const char *config_adhoc_server_list(void);
/* A server that the player added: 1 with a relay, 0 without, -1 if it is none. */
int config_custom_adhoc_server(const char *host);
/* The core's */
const char *config_version(void);
/* The settings of one game on top of those for all, if there are any. */
void config_load_game(const char *id);
/* What the frontend was told to run. */
const char *psp_boot_path(void);
/* The ID of the game that runs, "ULUS12345". */
void psp_disc_id(char *out, size_t size);

#ifdef __cplusplus
}
#endif
