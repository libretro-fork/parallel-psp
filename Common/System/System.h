#pragma once

/* What the core asks the frontend for. */

#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Whether code can be made at run time. */
bool system_can_jit(void);
/* Android's API level, -1 elsewhere. */
int system_android_version(void);

#ifdef __cplusplus
}
#endif
