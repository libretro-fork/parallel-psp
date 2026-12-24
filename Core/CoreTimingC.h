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

#define US_TO_CYCLES(us)     ((s64)(CPU_HZ / 1000000) * (s64)(us))
#define CYCLES_TO_US(cycles) (((s64)(cycles) * 1000000) / CPU_HZ)

typedef void (*coretiming_callback_t)(u64 userdata, int cycles_late);
/* The number of the event. The name is kept, not copied. */
int coretiming_register(const char *name, coretiming_callback_t callback);
/* The same for a number out of a state. */
void coretiming_restore(int event, const char *name, coretiming_callback_t callback);

/* userdata gets written to states, so no pointers. */
void coretiming_schedule(s64 cycles, int event, u64 userdata);
/* The cycles that were left. */
s64 coretiming_unschedule(int event, u64 userdata);
/* Runs the events that are due. */
void coretiming_advance(void);
/* Skips the time to the next one. */
void coretiming_idle(void);
/* All there are of that event. */
void coretiming_remove(int event);

#ifdef __cplusplus
}
#endif
