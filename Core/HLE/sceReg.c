#include <stdlib.h>
#include <string.h>

#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceReg.h"

/* With its NUL. */
#define REG_KEYNAME_SIZE 27

#define MAX_PATH_SIZE 256
#define FIRST_HANDLE  1337

enum {
	REG_TYPE_DIR = 1,
	REG_TYPE_INT = 2,
	REG_TYPE_STR = 3,
	REG_TYPE_BIN = 4
};

/* not sure what modes exist, this is conjecture. */
#define REG_OPEN_READONLY 2

typedef struct reg_key
{
	const char *name;
	int type;
	int value;                  /* the number, or how much there is of data or dir */
	const char *data;           /* NULL if it is all zeroes */
	const struct reg_key *dir;
} reg_key_t;

#define REG_INT(name, number)  { name, REG_TYPE_INT, number, NULL, NULL }
#define REG_STR(name, text)    { name, REG_TYPE_STR, sizeof(text), text, NULL }
#define REG_BIN(name, bytes)   { name, REG_TYPE_BIN, sizeof(bytes) - 1, bytes, NULL }
#define REG_ZEROES(name, size) { name, REG_TYPE_BIN, size, NULL, NULL }
#define REG_DIR(name, keys)    { name, REG_TYPE_DIR, ARRAY_SIZE(keys), NULL, keys }

/* TODO: /DATA/FONT/PROPERTY could just be generated from our fontRegistry in sceFont.cpp.
 *
 * Partial dump of the PSP registry using tests/misc/reg.prx in pspautotests
 * TODO: We will need something more dynamic if we want to support writes, too.
 * NOTE: updating with a new dump can cause tests to fail. These must stay as-is:
 * game_exec_count 0x46, usb_connect_count 0xec */

/* /DATA/FONT/PROPERTY/INFO0 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO0[] = {
	REG_INT("h_size", 0x288),
	REG_INT("v_size", 0x288),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x1),
	REG_INT("style", 0x67),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x1),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-NewRodin Pro DB"),
	REG_STR("file_name", "jpn0.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO1 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO1[] = {
	REG_INT("h_size", 0x288),
	REG_INT("v_size", 0x288),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x1),
	REG_INT("style", 0x1),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-NewRodin Pro Latin"),
	REG_STR("file_name", "ltn0.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO2 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO2[] = {
	REG_INT("h_size", 0x288),
	REG_INT("v_size", 0x288),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x2),
	REG_INT("style", 0x1),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-Matisse Pro Latin"),
	REG_STR("file_name", "ltn1.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO3 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO3[] = {
	REG_INT("h_size", 0x288),
	REG_INT("v_size", 0x288),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x1),
	REG_INT("style", 0x2),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-NewRodin Pro Latin"),
	REG_STR("file_name", "ltn2.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO4 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO4[] = {
	REG_INT("h_size", 0x288),
	REG_INT("v_size", 0x288),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x2),
	REG_INT("style", 0x2),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-Matisse Pro Latin"),
	REG_STR("file_name", "ltn3.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO5 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO5[] = {
	REG_INT("h_size", 0x288),
	REG_INT("v_size", 0x288),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x1),
	REG_INT("style", 0x5),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-NewRodin Pro Latin"),
	REG_STR("file_name", "ltn4.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO6 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO6[] = {
	REG_INT("h_size", 0x288),
	REG_INT("v_size", 0x288),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x2),
	REG_INT("style", 0x5),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-Matisse Pro Latin"),
	REG_STR("file_name", "ltn5.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO7 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO7[] = {
	REG_INT("h_size", 0x288),
	REG_INT("v_size", 0x288),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x1),
	REG_INT("style", 0x6),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-NewRodin Pro Latin"),
	REG_STR("file_name", "ltn6.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO8 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO8[] = {
	REG_INT("h_size", 0x288),
	REG_INT("v_size", 0x288),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x2),
	REG_INT("style", 0x6),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-Matisse Pro Latin"),
	REG_STR("file_name", "ltn7.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO9 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO9[] = {
	REG_INT("h_size", 0x1c0),
	REG_INT("v_size", 0x1c0),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x1),
	REG_INT("style", 0x1),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-NewRodin Pro Latin"),
	REG_STR("file_name", "ltn8.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO10 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO10[] = {
	REG_INT("h_size", 0x1c0),
	REG_INT("v_size", 0x1c0),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x2),
	REG_INT("style", 0x1),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-Matisse Pro Latin"),
	REG_STR("file_name", "ltn9.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO11 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO11[] = {
	REG_INT("h_size", 0x1c0),
	REG_INT("v_size", 0x1c0),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x1),
	REG_INT("style", 0x2),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-NewRodin Pro Latin"),
	REG_STR("file_name", "ltn10.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO12 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO12[] = {
	REG_INT("h_size", 0x1c0),
	REG_INT("v_size", 0x1c0),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x2),
	REG_INT("style", 0x2),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-Matisse Pro Latin"),
	REG_STR("file_name", "ltn11.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO13 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO13[] = {
	REG_INT("h_size", 0x1c0),
	REG_INT("v_size", 0x1c0),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x1),
	REG_INT("style", 0x5),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-NewRodin Pro Latin"),
	REG_STR("file_name", "ltn12.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO14 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO14[] = {
	REG_INT("h_size", 0x1c0),
	REG_INT("v_size", 0x1c0),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x2),
	REG_INT("style", 0x5),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-Matisse Pro Latin"),
	REG_STR("file_name", "ltn13.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO15 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO15[] = {
	REG_INT("h_size", 0x1c0),
	REG_INT("v_size", 0x1c0),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x1),
	REG_INT("style", 0x6),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-NewRodin Pro Latin"),
	REG_STR("file_name", "ltn14.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO16 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO16[] = {
	REG_INT("h_size", 0x1c0),
	REG_INT("v_size", 0x1c0),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x2),
	REG_INT("style", 0x6),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x2),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x1),
	REG_STR("font_name", "FTT-Matisse Pro Latin"),
	REG_STR("file_name", "ltn15.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY/INFO17 */
static const reg_key_t tree_DATA_FONT_PROPERTY_INFO17[] = {
	REG_INT("h_size", 0x288),
	REG_INT("v_size", 0x288),
	REG_INT("h_resolution", 0x2000),
	REG_INT("v_resolution", 0x2000),
	REG_INT("extra_attributes", 0x0),
	REG_INT("weight", 0x0),
	REG_INT("family_code", 0x1),
	REG_INT("style", 0x1),
	REG_INT("sub_style", 0x0),
	REG_INT("language_code", 0x3),
	REG_INT("region_code", 0x0),
	REG_INT("country_code", 0x3),
	REG_STR("font_name", "AsiaNHH(512Johab)"),
	REG_STR("file_name", "kr0.pgf"),
	REG_INT("expire_date", 0x0),
	REG_INT("shadow_option", 0x0)
};

/* /DATA/FONT/PROPERTY */
static const reg_key_t tree_DATA_FONT_PROPERTY[] = {
	REG_DIR("INFO0", tree_DATA_FONT_PROPERTY_INFO0),
	REG_DIR("INFO1", tree_DATA_FONT_PROPERTY_INFO1),
	REG_DIR("INFO2", tree_DATA_FONT_PROPERTY_INFO2),
	REG_DIR("INFO3", tree_DATA_FONT_PROPERTY_INFO3),
	REG_DIR("INFO4", tree_DATA_FONT_PROPERTY_INFO4),
	REG_DIR("INFO5", tree_DATA_FONT_PROPERTY_INFO5),
	REG_DIR("INFO6", tree_DATA_FONT_PROPERTY_INFO6),
	REG_DIR("INFO7", tree_DATA_FONT_PROPERTY_INFO7),
	REG_DIR("INFO8", tree_DATA_FONT_PROPERTY_INFO8),
	REG_DIR("INFO9", tree_DATA_FONT_PROPERTY_INFO9),
	REG_DIR("INFO10", tree_DATA_FONT_PROPERTY_INFO10),
	REG_DIR("INFO11", tree_DATA_FONT_PROPERTY_INFO11),
	REG_DIR("INFO12", tree_DATA_FONT_PROPERTY_INFO12),
	REG_DIR("INFO13", tree_DATA_FONT_PROPERTY_INFO13),
	REG_DIR("INFO14", tree_DATA_FONT_PROPERTY_INFO14),
	REG_DIR("INFO15", tree_DATA_FONT_PROPERTY_INFO15),
	REG_DIR("INFO16", tree_DATA_FONT_PROPERTY_INFO16),
	REG_DIR("INFO17", tree_DATA_FONT_PROPERTY_INFO17)
};

/* /DATA/FONT */
static const reg_key_t tree_DATA_FONT[] = {
	REG_STR("path_name", "flash0:/font"),
	REG_INT("num_fonts", 0x12),
	REG_DIR("PROPERTY", tree_DATA_FONT_PROPERTY)
};

/* /DATA/COUNT */
static const reg_key_t tree_DATA_COUNT[] = {
	REG_INT("boot_count", 0x0),
	REG_INT("game_exec_count", 0x46),
	REG_INT("slide_count", 0x0),
	REG_INT("usb_connect_count", 0xec),
	REG_INT("wifi_connect_count", 0x0),
	REG_INT("psn_access_count", 0x0)
};

/* /DATA */
static const reg_key_t tree_DATA[] = {
	REG_DIR("FONT", tree_DATA_FONT),
	REG_DIR("COUNT", tree_DATA_COUNT)
};

/* /SYSPROFILE/RESOLUTION */
static const reg_key_t tree_SYSPROFILE_RESOLUTION[] = {
	REG_INT("horizontal", 0x2012),
	REG_INT("vertical", 0x2012)
};

/* /SYSPROFILE */
static const reg_key_t tree_SYSPROFILE[] = {
	REG_INT("sound_reduction", 0x0),
	REG_DIR("RESOLUTION", tree_SYSPROFILE_RESOLUTION)
};

/* /CONFIG/VIDEO */
static const reg_key_t tree_CONFIG_VIDEO[] = {
	REG_BIN("menu_language", "en"),
	REG_BIN("sound_language", "00"),
	REG_BIN("subtitle_language", "en"),
	REG_INT("appended_volume", 0x0),
	REG_INT("lr_button_enable", 0x1),
	REG_INT("list_play_mode", 0x1),
	REG_INT("title_display_mode", 0x0),
	REG_INT("output_ext_menu", 0x0),
	REG_INT("output_ext_func", 0x0)
};

/* /CONFIG/PHOTO */
static const reg_key_t tree_CONFIG_PHOTO[] = {
	REG_INT("slideshow_speed", 0x1)
};

/* /CONFIG/MUSIC */
static const reg_key_t tree_CONFIG_MUSIC[] = {
	REG_INT("wma_play", 0x0),
	REG_INT("visualizer_mode", 0x0),
	REG_INT("track_info_mode", 0x1)
};

/* /CONFIG/BROWSER */
static const reg_key_t tree_CONFIG_BROWSER[] = {
	REG_STR("home_uri", ""),
	REG_INT("cookie_mode", 0x1),
	REG_INT("proxy_mode", 0x2),
	REG_STR("proxy_address", ""),
	REG_INT("proxy_port", 0x0),
	REG_INT("picture", 0x1),
	REG_INT("animation", 0x1),
	REG_INT("javascript", 0x1),
	REG_INT("cache_size", 0x200),
	REG_INT("char_size", 0x1),
	REG_INT("disp_mode", 0x0),
	REG_INT("connect_mode", 0x0),
	REG_INT("flash_activated", 0x0),
	REG_INT("flash_play", 0x0),
	REG_INT("proxy_protect", 0x0),
	REG_INT("proxy_autoauth", 0x0),
	REG_STR("proxy_user", ""),
	REG_STR("proxy_password", ""),
	REG_INT("webpage_quality", 0x0)
};

/* /CONFIG/BROWSER2 */
static const reg_key_t tree_CONFIG_BROWSER2[] = {
	REG_INT("tm_service", 0x0),
	REG_INT("tm_ec_ttl", 0x0),
	REG_ZEROES("tm_ec_ttl_update_time", 8),
	REG_INT("tm_service_sub_status", 0x0)
};

/* /CONFIG/LFTV */
static const reg_key_t tree_CONFIG_LFTV[] = {
	REG_INT("easy_reg_done", 0x0),
	REG_STR("netav_domain_name", ""),
	REG_STR("netav_ip_address", "172.29.71.1"),
	REG_INT("netav_port_no_home", 0x139d),
	REG_INT("netav_port_no_away", 0x139d),
	REG_STR("netav_nonce", ""),
	REG_STR("base_station_version", "0.000"),
	REG_INT("base_station_region", 0x0),
	REG_INT("tuner_type", 0x0),
	REG_INT("input_line", 0x0),
	REG_INT("tv_channel", 0x0),
	REG_INT("bitrate_home", 0x0),
	REG_INT("bitrate_away", 0x0),
	REG_ZEROES("channel_setting_jp", 24),
	REG_ZEROES("channel_setting_us", 68),
	REG_ZEROES("channel_setting_us_catv", 125),
	REG_INT("overwrite_netav_setting", 0x1),
	REG_INT("screen_mode", 0x0),
	REG_INT("remocon_setting_region", 0x0),
	REG_ZEROES("remocon_setting", 96),
	REG_STR("remocon_setting_revision", "0000.00"),
	REG_INT("external_tuner_channel", 0x0),
	REG_STR("ssid", ""),
	REG_INT("audio_gain", 0x0),
	REG_INT("broadcast_standard_video1", 0x0),
	REG_INT("broadcast_standard_video2", 0x0),
	REG_INT("version", 0x0),
	REG_INT("tv_channel_range", 0x0),
	REG_INT("tuner_type_no", 0x0),
	REG_INT("input_line_no", 0x0),
	REG_INT("audio_channel", 0x0),
	REG_ZEROES("shared_remocon_setting", 96)
};

/* /CONFIG/RSS */
static const reg_key_t tree_CONFIG_RSS[] = {
	REG_INT("download_items", 0x5)
};

/* /CONFIG/ALARM */
static const reg_key_t tree_CONFIG_ALARM[] = {
	REG_INT("alarm_0_time", 0xffffffff),
	REG_INT("alarm_1_time", 0xffffffff),
	REG_INT("alarm_2_time", 0xffffffff),
	REG_INT("alarm_3_time", 0xffffffff),
	REG_INT("alarm_4_time", 0xffffffff),
	REG_INT("alarm_5_time", 0xffffffff),
	REG_INT("alarm_6_time", 0xffffffff),
	REG_INT("alarm_7_time", 0xffffffff),
	REG_INT("alarm_8_time", 0xffffffff),
	REG_INT("alarm_9_time", 0xffffffff),
	REG_INT("alarm_0_property", 0x0),
	REG_INT("alarm_1_property", 0x0),
	REG_INT("alarm_2_property", 0x0),
	REG_INT("alarm_3_property", 0x0),
	REG_INT("alarm_4_property", 0x0),
	REG_INT("alarm_5_property", 0x0),
	REG_INT("alarm_6_property", 0x0),
	REG_INT("alarm_7_property", 0x0),
	REG_INT("alarm_8_property", 0x0),
	REG_INT("alarm_9_property", 0x0)
};

/* /CONFIG/PREMO */
static const reg_key_t tree_CONFIG_PREMO[] = {
	REG_INT("guide_page", 0x1),
	REG_INT("response", 0x0),
	REG_STR("ps3_name", ""),
	REG_ZEROES("ps3_mac", 6),
	REG_INT("ps3_keytype", 0x0),
	REG_ZEROES("ps3_key", 16),
	REG_INT("custom_video_bitrate1", 0x0),
	REG_INT("custom_video_bitrate2", 0x0),
	REG_INT("custom_video_buffer1", 0x0),
	REG_INT("custom_video_buffer2", 0x0),
	REG_INT("setting_internet", 0x0),
	REG_INT("button_assign", 0x0),
	REG_INT("flags", 0x0),
	REG_ZEROES("account_id", 16),
	REG_STR("login_id", ""),
	REG_STR("password", "")
};

/* /CONFIG/CAMERA */
static const reg_key_t tree_CONFIG_CAMERA[] = {
	REG_INT("still_size", 0x1),
	REG_INT("movie_size", 0x1),
	REG_INT("still_quality", 0x0),
	REG_INT("movie_quality", 0x0),
	REG_INT("movie_fps", 0x1),
	REG_INT("white_balance", 0x0),
	REG_INT("exposure_bias", 0x0),
	REG_INT("shutter_sound_mode", 0x0),
	REG_INT("file_folder", 0x65),
	REG_INT("file_number", 0x1),
	REG_ZEROES("msid", 16),
	REG_INT("still_effect", 0x0),
	REG_INT("medium_type", 0x0),
	REG_INT("file_number_eflash", 0x1),
	REG_INT("folder_number_eflash", 0x65)
};

/* /CONFIG/DISPLAY */
static const reg_key_t tree_CONFIG_DISPLAY[] = {
	REG_INT("aspect_ratio", 0x0),
	REG_INT("scan_mode", 0x0),
	REG_INT("screensaver_start_time", 0x258),
	REG_INT("color_space_mode", 0x0),
	REG_INT("pi_blending_mode", 0x1)
};

/* /CONFIG/NP */
static const reg_key_t tree_CONFIG_NP[] = {
	REG_STR("env", "np"),
	REG_ZEROES("account_id", 16),
	REG_STR("login_id", ""),
	REG_STR("password", ""),
	REG_INT("auto_sign_in_enable", 0x0),
	REG_INT("nav_only", 0x0),
	REG_INT("np_ad_clock_diff", 0x0),
	REG_INT("view_mode", 0x0),
	REG_INT("np_geo_filtering", 0x0),
	REG_STR("guest_country", ""),
	REG_STR("guest_lang", ""),
	REG_INT("guest_yob", 0x0),
	REG_INT("guest_mob", 0x0),
	REG_INT("guest_dob", 0x0),
	REG_INT("check_drm", 0x0)
};

/* /CONFIG/ONESEG */
static const reg_key_t tree_CONFIG_ONESEG[] = {
	REG_ZEROES("schedule_data_key", 16)
};

/* /CONFIG/SYSTEM/XMB/THEME */
static const reg_key_t tree_CONFIG_SYSTEM_XMB_THEME[] = {
	REG_INT("color_mode", 0x0),
	REG_INT("wallpaper_mode", 0x0),
	REG_INT("system_color", 0x0),
	REG_INT("custom_theme_mode", 0x0)
};

/* /CONFIG/SYSTEM/XMB */
static const reg_key_t tree_CONFIG_SYSTEM_XMB[] = {
	REG_INT("theme_type", 0x0),
	REG_INT("language", 0x1),
	REG_INT("button_assign", 0x1),
	REG_DIR("THEME", tree_CONFIG_SYSTEM_XMB_THEME)
};

/* /CONFIG/SYSTEM/SOUND */
static const reg_key_t tree_CONFIG_SYSTEM_SOUND[] = {
	REG_INT("main_volume", 0x1b),
	REG_INT("mute", 0x0),
	REG_INT("avls", 0x0),
	REG_INT("equalizer_mode", 0x0),
	REG_INT("operation_sound_mode", 0x1),
	REG_INT("dynamic_normalizer", 0x0)
};

/* /CONFIG/SYSTEM/POWER_SAVING */
static const reg_key_t tree_CONFIG_SYSTEM_POWER_SAVING[] = {
	REG_INT("suspend_interval", 0x258),
	REG_INT("backlight_off_interval", 0x12c),
	REG_INT("wlan_mode", 0x0),
	REG_INT("active_backlight_mode", 0x0)
};

/* /CONFIG/SYSTEM/LOCK */
static const reg_key_t tree_CONFIG_SYSTEM_LOCK[] = {
	REG_BIN("password", "0000"),
	REG_INT("parental_level", 0x0),
	REG_INT("browser_start", 0x0)
};

/* /CONFIG/SYSTEM/CHARACTER_SET */
static const reg_key_t tree_CONFIG_SYSTEM_CHARACTER_SET[] = {
	REG_INT("oem", 0x5),
	REG_INT("ansi", 0x13)
};

/* /CONFIG/SYSTEM */
static const reg_key_t tree_CONFIG_SYSTEM[] = {
	REG_STR("owner_name", "P939"),
	REG_INT("backlight_brightness", 0x3),
	REG_INT("umd_autoboot", 0x1),
	REG_INT("usb_charge", 0x1),
	REG_INT("umd_cache", 0x1),
	REG_INT("usb_auto_connect", 0x1),
	REG_INT("slide_action", 0x0),
	REG_BIN("first_boot_tick", "\307\216\216\266\023\074\341\000\000\000\000\000\377\377\377\377\377\377\377\377\000b\240\010p\262\241\010 \350\377\t\006\000\002\000\006\000\022\000\050\302\231\010\304\r\217\010\000\000\300\300\340\347\377\t\360\\\274\t6\077\034A"),
	REG_INT("owner_mob", 0x0),
	REG_INT("owner_dob", 0x0),
	REG_INT("slide_welcome", 0x0),
	REG_INT("exh_mode", 0x0),
	REG_DIR("XMB", tree_CONFIG_SYSTEM_XMB),
	REG_DIR("SOUND", tree_CONFIG_SYSTEM_SOUND),
	REG_DIR("POWER_SAVING", tree_CONFIG_SYSTEM_POWER_SAVING),
	REG_DIR("LOCK", tree_CONFIG_SYSTEM_LOCK),
	REG_DIR("CHARACTER_SET", tree_CONFIG_SYSTEM_CHARACTER_SET)
};

/* /CONFIG/DATE */
static const reg_key_t tree_CONFIG_DATE[] = {
	REG_INT("time_format", 0x0),
	REG_INT("date_format", 0x2),
	REG_INT("summer_time", 0x0),
	REG_INT("time_zone_offset", 0x3c),
	REG_STR("time_zone_area", "sweden")
};

/* /CONFIG/NETWORK/ADHOC */
static const reg_key_t tree_CONFIG_NETWORK_ADHOC[] = {
	REG_INT("channel", 0x0),
	REG_STR("ssid_prefix", "PSP")
};

/* /CONFIG/NETWORK/INFRASTRUCTURE/0/SUB1 */
static const reg_key_t tree_CONFIG_NETWORK_INFRASTRUCTURE_0_SUB1[] = {
	REG_STR("wifisvc_auth_name", ""),
	REG_STR("wifisvc_auth_key", ""),
	REG_INT("wifisvc_option", 0x0),
	REG_STR("last_leased_dhcp_addr", ""),
	REG_INT("bt_id", 0x0),
	REG_STR("at_command", ""),
	REG_STR("phone_number", "")
};

/* /CONFIG/NETWORK/INFRASTRUCTURE/0 */
static const reg_key_t tree_CONFIG_NETWORK_INFRASTRUCTURE_0[] = {
	REG_DIR("SUB1", tree_CONFIG_NETWORK_INFRASTRUCTURE_0_SUB1),
	REG_INT("version", 0x5),
	REG_INT("device", 0x1),
	REG_STR("cnf_name", ""),
	REG_STR("ssid", ""),
	REG_INT("auth_proto", 0x0),
	REG_ZEROES("wep_key", 5),
	REG_INT("how_to_set_ip", 0x0),
	REG_STR("ip_address", ""),
	REG_STR("netmask", ""),
	REG_STR("default_route", ""),
	REG_INT("dns_flag", 0x0),
	REG_STR("primary_dns", ""),
	REG_STR("secondary_dns", ""),
	REG_STR("auth_name", ""),
	REG_STR("auth_key", ""),
	REG_INT("http_proxy_flag", 0x0),
	REG_STR("http_proxy_server", ""),
	REG_INT("http_proxy_port", 0x1f90),
	REG_INT("auth_8021x_type", 0x0),
	REG_STR("auth_8021x_auth_name", ""),
	REG_STR("auth_8021x_auth_key", ""),
	REG_INT("wpa_key_type", 0x0),
	REG_ZEROES("wpa_key", 64),
	REG_INT("browser_flag", 0x0),
	REG_INT("wifisvc_config", 0x0)
};

/* /CONFIG/NETWORK/INFRASTRUCTURE */
static const reg_key_t tree_CONFIG_NETWORK_INFRASTRUCTURE[] = {
	REG_INT("latest_id", 0x0),
	REG_INT("eap_md5", 0x0),
	REG_INT("auto_setting", 0x2),
	REG_INT("wifisvc_setting", 0x0),
	REG_INT("btdun_warnings_check", 0x0),
	REG_DIR("0", tree_CONFIG_NETWORK_INFRASTRUCTURE_0)
};

/* /CONFIG/NETWORK/GO_MESSENGER */
static const reg_key_t tree_CONFIG_NETWORK_GO_MESSENGER[] = {
	REG_STR("auth_name", ""),
	REG_STR("auth_key", "")
};

/* /CONFIG/NETWORK */
static const reg_key_t tree_CONFIG_NETWORK[] = {
	REG_DIR("ADHOC", tree_CONFIG_NETWORK_ADHOC),
	REG_DIR("INFRASTRUCTURE", tree_CONFIG_NETWORK_INFRASTRUCTURE),
	REG_DIR("GO_MESSENGER", tree_CONFIG_NETWORK_GO_MESSENGER)
};

/* /CONFIG/OSK */
static const reg_key_t tree_CONFIG_OSK[] = {
	REG_INT("version_id", 0x226),
	REG_INT("disp_locale", 0x1),
	REG_INT("writing_locale", 0x1),
	REG_INT("input_char_mask", 0xf),
	REG_INT("keytop_index", 0x5)
};

/* /CONFIG/INFOBOARD */
static const reg_key_t tree_CONFIG_INFOBOARD[] = {
	REG_STR("locale_lang", ""),
	REG_INT("qa_server", 0x0)
};

/* /CONFIG/BT/DEVICE0 */
static const reg_key_t tree_CONFIG_BT_DEVICE0[] = {
	REG_INT("audio_type", 0x1),
	REG_INT("device_type", 0x0),
	REG_ZEROES("device_name", 64)
};

/* /CONFIG/BT/DEVICE1 */
static const reg_key_t tree_CONFIG_BT_DEVICE1[] = {
	REG_INT("audio_type", 0x1),
	REG_INT("device_type", 0x0),
	REG_ZEROES("device_name", 64)
};

/* /CONFIG/BT/DEVICE2 */
static const reg_key_t tree_CONFIG_BT_DEVICE2[] = {
	REG_INT("audio_type", 0x1),
	REG_INT("device_type", 0x0),
	REG_ZEROES("device_name", 64)
};

/* /CONFIG/BT/DEVICE3 */
static const reg_key_t tree_CONFIG_BT_DEVICE3[] = {
	REG_INT("audio_type", 0x1),
	REG_INT("device_type", 0x0),
	REG_ZEROES("device_name", 64)
};

/* /CONFIG/BT/DEVICE4 */
static const reg_key_t tree_CONFIG_BT_DEVICE4[] = {
	REG_INT("audio_type", 0x1),
	REG_INT("device_type", 0x0),
	REG_ZEROES("device_name", 64)
};

/* /CONFIG/BT/DEVICE5 */
static const reg_key_t tree_CONFIG_BT_DEVICE5[] = {
	REG_INT("audio_type", 0x1),
	REG_INT("device_type", 0x0),
	REG_ZEROES("device_name", 64)
};

/* /CONFIG/BT/DEVICE6 */
static const reg_key_t tree_CONFIG_BT_DEVICE6[] = {
	REG_INT("audio_type", 0x1),
	REG_INT("device_type", 0x0),
	REG_ZEROES("device_name", 64)
};

/* /CONFIG/BT/DEVICE7 */
static const reg_key_t tree_CONFIG_BT_DEVICE7[] = {
	REG_INT("audio_type", 0x1),
	REG_INT("device_type", 0x0),
	REG_ZEROES("device_name", 64)
};

/* /CONFIG/BT */
static const reg_key_t tree_CONFIG_BT[] = {
	REG_INT("connect_mode", 0x0),
	REG_DIR("DEVICE0", tree_CONFIG_BT_DEVICE0),
	REG_DIR("DEVICE1", tree_CONFIG_BT_DEVICE1),
	REG_DIR("DEVICE2", tree_CONFIG_BT_DEVICE2),
	REG_DIR("DEVICE3", tree_CONFIG_BT_DEVICE3),
	REG_DIR("DEVICE4", tree_CONFIG_BT_DEVICE4),
	REG_DIR("DEVICE5", tree_CONFIG_BT_DEVICE5),
	REG_DIR("DEVICE6", tree_CONFIG_BT_DEVICE6),
	REG_DIR("DEVICE7", tree_CONFIG_BT_DEVICE7)
};

/* /CONFIG/GAME */
static const reg_key_t tree_CONFIG_GAME[] = {
	REG_INT("hibernation_ow_guide", 0x1),
	REG_INT("hibernation_op_guide", 0x1),
	REG_INT("subs_expiration_guide", 0x1)
};

/* /CONFIG */
static const reg_key_t tree_CONFIG[] = {
	REG_DIR("VIDEO", tree_CONFIG_VIDEO),
	REG_DIR("PHOTO", tree_CONFIG_PHOTO),
	REG_DIR("MUSIC", tree_CONFIG_MUSIC),
	REG_DIR("BROWSER", tree_CONFIG_BROWSER),
	REG_DIR("BROWSER2", tree_CONFIG_BROWSER2),
	REG_DIR("LFTV", tree_CONFIG_LFTV),
	REG_DIR("RSS", tree_CONFIG_RSS),
	REG_DIR("ALARM", tree_CONFIG_ALARM),
	REG_DIR("PREMO", tree_CONFIG_PREMO),
	REG_DIR("CAMERA", tree_CONFIG_CAMERA),
	REG_DIR("DISPLAY", tree_CONFIG_DISPLAY),
	REG_DIR("NP", tree_CONFIG_NP),
	REG_DIR("ONESEG", tree_CONFIG_ONESEG),
	REG_DIR("SYSTEM", tree_CONFIG_SYSTEM),
	REG_DIR("DATE", tree_CONFIG_DATE),
	REG_DIR("NETWORK", tree_CONFIG_NETWORK),
	REG_DIR("OSK", tree_CONFIG_OSK),
	REG_DIR("INFOBOARD", tree_CONFIG_INFOBOARD),
	REG_DIR("BT", tree_CONFIG_BT),
	REG_DIR("GAME", tree_CONFIG_GAME)
};

/* /REGISTRY */
static const reg_key_t tree_REGISTRY[] = {
	/* A real 6.6x PSP has 0x66 here, which is what this tree was dumped from - but the VSH treats a
	 * category_version higher than the schema it knows as a corrupt registry and offers to reset your
	 * settings instead of booting. So we go very low. */
	REG_INT("category_version", 1)
};

/* There might be more categories. */
static const reg_key_t root[] = {
	REG_DIR("REGISTRY", tree_REGISTRY),
	REG_DIR("CONFIG", tree_CONFIG),
	REG_DIR("DATA", tree_DATA),
	REG_DIR("SYSPROFILE", tree_SYSPROFILE)
};

typedef struct
{
	int handle;
	int mode;
	char path[MAX_PATH_SIZE];
} open_category_t;

static int open_mode;
/* How many sceRegOpenRegistry calls are outstanding. It really is refcounted. */
static int open_count;
/* TODO: The real PSP seems to use memory addresses. Probably it's doing allocations, which we don't really
 * want to do unless we can match them exactly. */
static int next_handle;
/* By handle: the numbers only go up. */
static open_category_t *categories;
static int category_count;
static int category_capacity;

static void close_all(void)
{
	free(categories);
	categories        = NULL;
	category_count    = 0;
	category_capacity = 0;
}

void __RegInit(void)
{
	open_mode   = 0;
	open_count  = 0;
	next_handle = FIRST_HANDLE;
	close_all();
}

void __RegShutdown(void)
{
	open_count = 0;
	close_all();
}

/* Room for one more. NULL without memory. */
static open_category_t *add_category(void)
{
	if (category_count == category_capacity)
	{
		const int wanted       = category_capacity ? category_capacity * 2 : 8;
		open_category_t *grown = (open_category_t *)realloc(categories, wanted * sizeof(*grown));

		if (!grown)
			return NULL;
		categories        = grown;
		category_capacity = wanted;
	}
	memset(&categories[category_count], 0, sizeof(*categories));
	return &categories[category_count++];
}

static open_category_t *find_category(int handle)
{
	int i;

	for (i = 0; i < category_count; i++)
		if (categories[i].handle == handle)
			return &categories[i];
	return NULL;
}

/* What is in the directory. NULL if there is none. */
static const reg_key_t *find_dir(const char *path, int *count)
{
	const reg_key_t *dir = root;
	const char *part     = path[0] == '/' ? path + 1 : path;

	*count = ARRAY_SIZE(root);
	for (;;)
	{
		const size_t len = strcspn(part, "/");
		int i;

		for (i = 0; i < *count; i++)
			if (strlen(dir[i].name) == len && !memcmp(dir[i].name, part, len))
				break;
		if (i == *count)
		{
			WARN_LOG(LOG_sceReg, "LookupCategory: Path not found: %s", path);
			return NULL;
		}
		if (dir[i].type != REG_TYPE_DIR)
		{
			ERROR_LOG(LOG_sceReg, "Not a dir");
			return NULL;
		}
		*count = dir[i].value;
		dir    = dir[i].dir;
		part  += len;
		/* One slash at the end is fine. */
		if (part[0] == '\0' || part[1] == '\0')
			return dir;
		part++;
	}
}

void __RegDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceReg", 0, 3);
	int count;
	int i;

	if (!ver)
	{
		if (state_loading(p))
			__RegInit();
		return;
	}
	STATE_DO(p, open_mode);
	count = state_count(p, category_count, 3 * sizeof(int));
	if (state_loading(p))
		close_all();
	for (i = 0; i < count; i++)
	{
		open_category_t *category = state_loading(p) ? add_category() : &categories[i];

		if (!category)
		{
			state_fail(p);
			return;
		}
		STATE_DO(p, category->handle);
		state_string(p, category->path, sizeof(category->path));
		STATE_DO(p, category->mode);
	}
	/* Old states didn't track this. Anything with a category open had the registry open too. */
	if (ver >= 2)
		STATE_DO(p, open_count);
	else
		open_count = category_count ? 1 : 0;
	if (ver >= 3)
		STATE_DO(p, next_handle);
	else if (state_loading(p))
	{
		/* Don't hand out a handle that's still open in the state. */
		next_handle = FIRST_HANDLE;
		if (category_count && categories[category_count - 1].handle >= next_handle)
			next_handle = categories[category_count - 1].handle + 1;
	}
	state_section_end(p, "sceReg");
}

/* Registry level (it seems only /system can exist, so kinda pointless) */

static int sceRegOpenRegistry(u32 regParamAddr, int mode, u32 regHandleAddr)
{
	(void)regParamAddr;
	/* There's only one registry and its handle is 0. */
	if (IsValid4AlignedAddress(regHandleAddr))
		WriteUnchecked_U32(0, regHandleAddr);
	open_mode = mode;
	open_count++;
	if (mode != REG_OPEN_READONLY)
		WARN_LOG(LOG_HLE, "sceRegOpenRegistry: Opening registry in non-readonly mode. This is not yet supported (we'll simply emulate it as read-only anyway).");
	return hleLogDebug(LOG_sceReg, 0);
}

static int sceRegCloseRegistry(int regHandle)
{
	if (regHandle != 0)
		return hleLogError(LOG_sceReg, SCE_REG_ERROR_REGISTRY_NOT_FOUND);
	if (open_count > 0)
		open_count--;
	if (open_count == 0)
		close_all();
	return hleLogDebug(LOG_sceReg, 0);
}

static int sceRegFlushRegistry(int regHandle)
{
	if (regHandle != 0)
		return hleLogError(LOG_sceReg, SCE_REG_ERROR_REGISTRY_NOT_FOUND);
	/* For us this is a no-op. */
	return hleLogDebug(LOG_sceReg, 0);
}

/* Seems dangerous! Have not dared to test this on hardware. */
static int sceRegRemoveRegistry(u32 regParamAddr)
{
	(void)regParamAddr;
	return hleLogError(LOG_sceReg, 0, "UNIMPL");
}

static int sceRegOpenCategory(int regHandle, const char *name, int mode, u32 regHandleAddr)
{
	open_category_t *category;
	int count;

	if (!IsValid4AlignedAddress(regHandleAddr))
		return hleLogError(LOG_sceReg, -1, "bad output addr");
	if (!name)
		return hleLogError(LOG_sceReg, SCE_REG_ERROR_INVALID_NAME);
	if (regHandle != 0)
	{
		WriteUnchecked_U32(-1, regHandleAddr);
		return hleLogError(LOG_sceReg, SCE_REG_ERROR_REGISTRY_NOT_FOUND, "Invalid registry");
	}
	if (!strcmp(name, "") || !strcmp(name, "/"))
		return hleLogError(LOG_sceReg, SCE_REG_ERROR_INVALID_PATH);
	/* No path in there is that long. */
	if (strlen(name) >= MAX_PATH_SIZE || !find_dir(name, &count))
	{
		WriteUnchecked_U32(-1, regHandleAddr);
		return hleLogError(LOG_sceReg, SCE_REG_ERROR_CATEGORY_NOT_FOUND);
	}

	category = add_category();
	if (!category)
		return hleLogError(LOG_sceReg, SCE_REG_ERROR_MALLOC_FAILURE);
	category->handle = next_handle++;
	category->mode   = mode;
	strcpy(category->path, name);
	WriteUnchecked_U32(category->handle, regHandleAddr);
	return hleLogDebug(LOG_sceReg, 0, "open handle: %d", category->handle);
}

static int sceRegCloseCategory(int regHandle)
{
	open_category_t *category = find_category(regHandle);

	if (!category)
		return hleLogError(LOG_sceReg, 0, "Not an open category");
	category_count--;
	memmove(category, category + 1, (categories + category_count - category) * sizeof(*category));
	return hleLogDebug(LOG_sceReg, 0);
}

static int sceRegRemoveCategory(int regHandle, const char *name)
{
	(void)regHandle;
	(void)name;
	return hleLogError(LOG_sceReg, 0, "UNIMPL");
}

static int sceRegFlushCategory(int regHandle)
{
	(void)regHandle;
	return hleLogError(LOG_sceReg, 0, "UNIMPL");
}

/* Key level */

/* What is in an open category. NULL if there is none: then the call ended with result. */
static const reg_key_t *category_keys(int handle, int *count, int *result)
{
	const open_category_t *category = find_category(handle);
	const reg_key_t *keys;

	if (!category)
	{
		*result = hleLogError(LOG_sceReg, 0, "Not an open category");
		return NULL;
	}
	keys = find_dir(category->path, count);
	if (!keys)
		*result = hleLogWarning(LOG_sceReg, SCE_REG_ERROR_CATEGORY_NOT_FOUND);
	return keys;
}

/* The same for the one key with that name. */
static const reg_key_t *category_key(int handle, const char *name, int *index, int *result)
{
	const reg_key_t *keys;
	int count;
	int i;

	if (!name)
	{
		*result = hleLogError(LOG_sceReg, -1, "Invalid name pointer");
		return NULL;
	}
	keys = category_keys(handle, &count, result);
	if (!keys)
		return NULL;
	for (i = 0; i < count; i++)
	{
		if (strcmp(keys[i].name, name))
			continue;
		if (index)
			*index = i;
		return &keys[i];
	}
	*result = hleLogWarning(LOG_sceReg, -1, "key with name '%s' not found", name);
	return NULL;
}

static int key_size(const reg_key_t *key)
{
	switch (key->type)
	{
	case REG_TYPE_INT:
		return 4;
	case REG_TYPE_DIR:
		return 0;
	default:
		return key->value;
	}
}

static int sceRegGetKeysNum(int catHandle, u32 numAddr)
{
	int result;
	int count;

	if (!category_keys(catHandle, &count, &result))
		return result;
	if (!IsValid4AlignedAddress(numAddr))
		return hleLogError(LOG_sceReg, -1, "bad output addr");
	WriteUnchecked_U32(count, numAddr);
	return hleLogDebug(LOG_sceReg, 0);
}

static void put_names(u32 address, const reg_key_t *keys, int count)
{
	int i;

	for (i = 0; i < count; i++)
		strncpy((char *)GetPointerWriteUnchecked(address + i * REG_KEYNAME_SIZE), keys[i].name, REG_KEYNAME_SIZE);
}

static int sceRegGetKeys(int catHandle, u32 bufAddr, int num)
{
	const reg_key_t *keys;
	int result;
	int count;

	keys = category_keys(catHandle, &count, &result);
	if (!keys)
		return result;
	if (!IsValidRange(bufAddr, num * REG_KEYNAME_SIZE))
		return hleLogError(LOG_sceReg, -1, "bad output addr");
	put_names(bufAddr, keys, count < num ? count : num);
	return hleLogDebug(LOG_sceReg, 0);
}

static int sceRegGetKeyInfo(int catHandle, const char *name, u32 outKeyHandleAddr, u32 outTypeAddr, u32 outSizeAddr)
{
	int result;
	int index;
	const reg_key_t *key = category_key(catHandle, name, &index, &result);

	if (!key)
		return result;
	/* Let's just make the index the key handle. */
	if (IsValid4AlignedAddress(outKeyHandleAddr))
		WriteUnchecked_U32(index, outKeyHandleAddr);
	if (IsValid4AlignedAddress(outTypeAddr))
		WriteUnchecked_U32(key->type, outTypeAddr);
	if (IsValid4AlignedAddress(outSizeAddr))
		WriteUnchecked_U32(key_size(key), outSizeAddr);
	return hleLogDebug(LOG_sceReg, 0, "handle: %d type: %d size: %d", index, key->type, key_size(key));
}

static int sceRegGetKeyInfoByName(int catHandle, const char *name, u32 typeAddr, u32 sizeAddr)
{
	return sceRegGetKeyInfo(catHandle, name, 0, typeAddr, sizeAddr);
}

static int get_value(const reg_key_t *key, u32 bufAddr, u32 size)
{
	const u32 length = size < (u32)key->value ? size : (u32)key->value;

	switch (key->type)
	{
	case REG_TYPE_BIN:
	case REG_TYPE_STR:
		if (key->data)
			MemcpyToGuestUnchecked(bufAddr, key->data, length);
		else
			MemsetGuest(bufAddr, 0, length);
		return hleLogDebug(LOG_sceReg, 0, "%d bytes", length);
	case REG_TYPE_INT:
		if (size >= sizeof(u32))
			WriteUnchecked_U32(key->value, bufAddr);
		return hleLogDebug(LOG_sceReg, 0, "value: %d (0x%08x)", key->value, key->value);
	default:
		/* Return an error? */
		return hleLogWarning(LOG_sceReg, 0, "Unexpected type for sceRegGetKeyValue");
	}
}

static int sceRegGetKeyValue(int catHandle, int keyHandle, u32 bufAddr, u32 size)
{
	const reg_key_t *keys;
	int result;
	int count;

	if (!IsValidRange(bufAddr, size))
		return hleLogError(LOG_sceReg, -1, "bad output addr");
	keys = category_keys(catHandle, &count, &result);
	if (!keys)
		return result;
	if (keyHandle < 0 || keyHandle >= count)
		return hleLogWarning(LOG_sceReg, SCE_REG_ERROR_CATEGORY_NOT_FOUND);
	return get_value(&keys[keyHandle], bufAddr, size);
}

static int sceRegGetKeyValueByName(int catHandle, const char *name, u32 bufAddr, u32 size)
{
	const reg_key_t *key;
	int result;

	if (name && !IsValidRange(bufAddr, size))
		return hleLogError(LOG_sceReg, -1, "bad output addr");
	key = category_key(catHandle, name, NULL, &result);
	return key ? get_value(key, bufAddr, size) : result;
}

static int sceRegSetKeyValue(int catHandle, const char *name, u32 bufAddr, u32 size)
{
	(void)catHandle;
	(void)name;
	(void)bufAddr;
	(void)size;
	return hleLogError(LOG_sceReg, 0);
}

static int sceRegCreateKey(int catHandle, const char *name, int type, u32 size)
{
	(void)catHandle;
	(void)name;
	(void)type;
	(void)size;
	return hleLogError(LOG_sceReg, 0);
}

/* Speculated signature */
static int sceRegRemoveKey(int catHandle, int key)
{
	(void)catHandle;
	(void)key;
	return hleLogError(LOG_sceReg, 0);
}

static int sceRegGetCategoryNumAtRoot(int regHandle, u32 numCategoriesPtr)
{
	if (regHandle != 0)
		return hleLogError(LOG_sceReg, 0, "Not found");
	if (!IsValid4AlignedAddress(numCategoriesPtr))
		return hleLogError(LOG_sceReg, -1, "Invalid pointer");
	WriteUnchecked_U32(ARRAY_SIZE(root), numCategoriesPtr);
	return hleLogDebug(LOG_sceReg, 0);
}

static int sceRegGetCategoryListAtRoot(int regHandle, u32 bufPtr, int numCategories)
{
	if (regHandle != 0)
		return hleLogError(LOG_sceReg, 0, "Not found");
	if (numCategories > (int)ARRAY_SIZE(root))
	{
		WARN_LOG(LOG_sceReg, "numCategories too large");
		numCategories = ARRAY_SIZE(root);
	}
	if (!IsValidRange(bufPtr, numCategories * REG_KEYNAME_SIZE))
		return hleLogError(LOG_sceReg, -1, "bad output addr");
	put_names(bufPtr, root, numCategories);
	return hleLogDebug(LOG_sceReg, 0);
}

HLE_WRAP3(HLE_RET, sceRegOpenRegistry, N, N, N)
HLE_WRAP1(HLE_RET, sceRegCloseRegistry, N)
HLE_WRAP1(HLE_RET, sceRegRemoveRegistry, N)
HLE_WRAP4(HLE_RET, sceRegOpenCategory, N, S, N, N)
HLE_WRAP1(HLE_RET, sceRegCloseCategory, N)
HLE_WRAP1(HLE_RET, sceRegFlushRegistry, N)
HLE_WRAP1(HLE_RET, sceRegFlushCategory, N)
HLE_WRAP4(HLE_RET, sceRegCreateKey, N, S, N, N)
HLE_WRAP4(HLE_RET, sceRegSetKeyValue, N, S, N, N)
HLE_WRAP5(HLE_RET, sceRegGetKeyInfo, N, S, N, N, N)
HLE_WRAP4(HLE_RET, sceRegGetKeyValue, N, N, N, N)
HLE_WRAP2(HLE_RET, sceRegGetKeysNum, N, N)
HLE_WRAP3(HLE_RET, sceRegGetKeys, N, N, N)
HLE_WRAP4(HLE_RET, sceRegGetKeyInfoByName, N, S, N, N)
HLE_WRAP4(HLE_RET, sceRegGetKeyValueByName, N, S, N, N)
HLE_WRAP2(HLE_RET, sceRegRemoveCategory, N, S)
HLE_WRAP2(HLE_RET, sceRegRemoveKey, N, N)
HLE_WRAP2(HLE_RET, sceRegGetCategoryNumAtRoot, N, N)
HLE_WRAP3(HLE_RET, sceRegGetCategoryListAtRoot, N, N, N)

static const HLEFunction sceReg[] = {
	{ 0x92E41280, Wrap_sceRegOpenRegistry, "sceRegOpenRegistry", 'i', "xix", 0, 0 },
	{ 0xFA8A5739, Wrap_sceRegCloseRegistry, "sceRegCloseRegistry", 'i', "i", 0, 0 },
	{ 0xDEDA92BF, Wrap_sceRegRemoveRegistry, "sceRegRemoveRegistry", 'i', "x", 0, 0 },
	{ 0x1D8A762E, Wrap_sceRegOpenCategory, "sceRegOpenCategory", 'i', "isix", 0, 0 },
	{ 0x0CAE832B, Wrap_sceRegCloseCategory, "sceRegCloseCategory", 'i', "i", 0, 0 },
	{ 0x39461B4D, Wrap_sceRegFlushRegistry, "sceRegFlushRegistry", 'i', "i", 0, 0 },
	{ 0x0D69BF40, Wrap_sceRegFlushCategory, "sceRegFlushCategory", 'i', "i", 0, 0 },
	{ 0x57641A81, Wrap_sceRegCreateKey, "sceRegCreateKey", 'i', "isix", 0, 0 },
	{ 0x17768E14, Wrap_sceRegSetKeyValue, "sceRegSetKeyValue", 'i', "isxx", 0, 0 },
	{ 0xD4475AA8, Wrap_sceRegGetKeyInfo, "sceRegGetKeyInfo", 'i', "isxxx", 0, 0 },
	{ 0x28A8E98A, Wrap_sceRegGetKeyValue, "sceRegGetKeyValue", 'i', "iixx", 0, 0 },
	{ 0x2C0DB9DD, Wrap_sceRegGetKeysNum, "sceRegGetKeysNum", 'i', "ix", 0, 0 },
	{ 0x2D211135, Wrap_sceRegGetKeys, "sceRegGetKeys", 'i', "ipi", 0, 0 },
	{ 0xC5768D02, Wrap_sceRegGetKeyInfoByName, "sceRegGetKeyInfoByName", 'i', "isxx", 0, 0 },
	{ 0x30BE0259, Wrap_sceRegGetKeyValueByName, "sceRegGetKeyValueByName", 'i', "isxx", 0, 0 },
	{ 0x4CA16893, Wrap_sceRegRemoveCategory, "sceRegRemoveCategory", 'i', "i", 0, 0 },
	{ 0x3615BC87, Wrap_sceRegRemoveKey, "sceRegRemoveKey", 'i', "ii", 0, 0 },
	{ 0x9B25EDF1, NULL, "sceRegExit", 'i', "i", 0, 0 },
	{ 0xBE8C1263, Wrap_sceRegGetCategoryNumAtRoot, "sceRegGetCategoryNumAtRoot", 'i', "ii", 0, 0 },
	{ 0x835ECE6F, Wrap_sceRegGetCategoryListAtRoot, "sceRegGetCategoryListAtRoot", 'i', "ipi", 0, 0 }
};

void Register_sceReg(void)
{
	RegisterHLEModule("sceReg", ARRAY_SIZE(sceReg), sceReg);
}
