/* The emulated machine's clock, for C and C++ alike. Core/CoreTiming.h has the events. */

#pragma once

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

extern int CPU_HZ;

/* CPU cycles since the start of the game. */
u64 coretiming_ticks(void);
u64 coretiming_us(void);

#ifdef __cplusplus
}
#endif
