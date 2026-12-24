#pragma once

/* What of the CPU is a thread's own. C only keeps it, by the functions in KernelThreadC.h. */

#include "Common/CommonTypes.h"

#ifdef __cplusplus
struct PSPThreadContext {
	void reset();

	// r must be followed by f.
	u32 r[32];
	union {
		float f[32];
		u32 fi[32];
		int fs[32];
	};
	union {
		float v[128];
		u32 vi[128];
	};
	u32 vfpuCtrl[16];

	union {
		struct {
			u32 pc;

			u32 lo;
			u32 hi;

			u32 fcr31;
			u32 fpcond;
		};
		u32 other[6];
	};
};

static_assert(sizeof(PSPThreadContext) == 214 * sizeof(u32), "C and save states have this size");
#else
typedef struct PSPThreadContext {
	u32 words[214];
} PSPThreadContext;
#endif
