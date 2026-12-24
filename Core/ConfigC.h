/* The settings C modules read, one function each. */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

int config_psp_model(void);
/* PSP_SYSTEMPARAM_BUTTON_* */
int config_button_preference(void);

#ifdef __cplusplus
}
#endif
