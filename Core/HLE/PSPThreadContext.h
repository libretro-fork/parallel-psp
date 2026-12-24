#pragma once

/* What of the CPU is a thread's own, as states have it. */

#include "Common/CommonTypes.h"

typedef struct PSPThreadContext
{
	/* r must be followed by f. */
	u32 r[32];
	u32 f[32];
	u32 v[128];
	u32 vfpuCtrl[16];
	/* From here on they are in the order of the CPU's. */
	u32 pc;
	u32 lo;
	u32 hi;
	u32 fcr31;
	u32 fpcond;
	u32 pad;
} PSPThreadContext;
