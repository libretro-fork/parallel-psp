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
bool config_wlan_enabled(void);
/* Infrastructure mode. A string is good until the settings change. */
bool config_infra_auto_dns(void);
bool config_infra_download(void);
const char *config_infra_dns_server(void);
const char *config_infra_username(void);
/* Ad hoc mode */
const char *config_adhoc_server(void);
bool config_adhoc_server_enabled(void);
/* 0 for what the console chooses */
int config_adhoc_channel(void);
const char *config_nickname(void);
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
