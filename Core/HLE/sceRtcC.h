/* The console's calendar, for C and C++ alike. */

#pragma once

#include "Common/CommonTypes.h"

typedef struct PSPTimeval {
	s32 tv_sec;
	s32 tv_usec;
} PSPTimeval;

#ifdef __cplusplus
extern "C" {
#endif

void __RtcTimeOfDay(PSPTimeval *tv);
u64 __RtcGetCurrentTick(void);
/* UTC seconds that the console's clock starts at in this boot. */
s64 RtcStartTime(void);

#ifdef __cplusplus
}
#endif
