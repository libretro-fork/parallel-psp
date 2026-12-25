/* The settings C modules read, one function each. */

#pragma once

#include <boolean.h>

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

#ifdef __cplusplus
}
#endif
