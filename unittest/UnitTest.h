/* Copyright (c) 2012- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
/* What the unit tests have in common. Their list is in UnitTest.c. */

#pragma once

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <boolean.h>

#include "libretro/test/testutil.h"

#ifdef __cplusplus
extern "C" {
#endif

/* These leave the test that they are in, which has failed. */
#define EXPECT_TRUE(a) do { if (!(a)) { printf("%s:%i: Test Fail\n", __FILE__, __LINE__); return false; } } while (0)
#define EXPECT_FALSE(a) EXPECT_TRUE(!(a))
#define EXPECT_EQ_INT(a, b) do { if ((a) != (b)) { printf("%s:%i: Test Fail\n%d\nvs\n%d\n", __FILE__, __LINE__, (int)(a), (int)(b)); return false; } } while (0)
#define EXPECT_EQ_HEX(a, b) do { if ((a) != (b)) { printf("%s:%i: Test Fail\n%x\nvs\n%x\n", __FILE__, __LINE__, (unsigned)(a), (unsigned)(b)); return false; } } while (0)
#define EXPECT_EQ_FLOAT(a, b) do { if ((a) != (b)) { printf("%s:%i: Test Fail\n%0.9f\nvs\n%0.9f\n", __FILE__, __LINE__, a, b); return false; } } while (0)
#define EXPECT_EQ_STR(a, b) do { if (strcmp(a, b)) { printf("%s:%i: Test Fail\n%s\nvs\n%s\n", __FILE__, __LINE__, a, b); return false; } } while (0)
/* This one only says so. */
#define EXPECT_APPROX_EQ_FLOAT(a, b) do { if (fabs((a) - (b)) > 0.00001) printf("%s:%i: Test Fail\n%f\nvs\n%f\n", __FILE__, __LINE__, a, b); } while (0)
#define RET(a) do { if (!(a)) return false; } while (0)

/* How often a second it can be called, from as many calls at a time as in batch for that long. */
double calls_per_second(void (*fn)(void *arg), void *arg, double seconds, int batch);

bool TestBasisVectorAllocFails(void);
bool TestBuiltinDepalShaders(void);
bool TestBuiltinGameFragmentShaders(void);
bool TestBuiltinGameVertexShaders(void);
bool TestBuiltinTextureShaders(void);
bool TestBuiltinVulkanShaders(void);
bool TestD3D12ShaderBank(void);
bool TestDeferredVideoDecode(void);
bool TestGEMath(void);
bool TestIndexGenerator(void);
bool TestJit(void);
bool TestKtx2Transcode(void);
bool TestLzrc(void);
bool TestMpegCsc(void);
bool TestNetWait(void);
bool TestShaderGenerators(void);
bool TestSoftwareGPUJit(void);
bool TestSplineTessellation(void);
bool TestTemporalUpscaler(void);
bool TestTextureReplacer(void);
bool TestThreadManager(void);
bool TestVideoMemory(void);
bool TestVideoMemoryHost(void);
bool TestVulkanVideoSurface(void);
bool TestX64Emitter(void);
bool TestZipSlip(void);

#ifdef __cplusplus
}
#endif
