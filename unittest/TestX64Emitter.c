/* Copyright (c) 2012- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
/* The crash handler's look at a load or store (Core/LoadStore.h) against what the emitter for x86 wrote. */

#include "ppsspp_config.h"

#include "Common/CPUDetect.h"
#include "Common/x64Emitter.h"
#include "Core/LoadStore.h"
#include "unittest/UnitTest.h"

#if PPSSPP_ARCH(AMD64) || PPSSPP_ARCH(X86)

static const u8 *last;

static bool is_access(bool write, int size)
{
	load_store_t info;

	EXPECT_TRUE(load_store_x86(last, &info));
	EXPECT_EQ_INT(info.instruction_size, (int)(code_ptr - last));
	EXPECT_EQ_INT(info.is_write, write);
	EXPECT_EQ_INT(info.size, size);
	return true;
}

#define ACCESS(emit, write, size) do { last = code_ptr; emit; RET(is_access(write, size)); } while (0)

bool TestX64Emitter(void)
{
	static const u8 avx[] = { 0xC5, 0xF3, 0x58, 0xC7, 0xC5, 0xF3, 0x59, 0xC7 };
	static u8 code[2048];
	const bool has_avx = cpu_info.bAVX;
	const OpArg there = MDisp(RCX, 4);

	code_ptr = code;
	cpu_info.bAVX = true;
	VADDSD(XMM0, XMM1, R(XMM7));
	VMULSD(XMM0, XMM1, R(XMM7));
	cpu_info.bAVX = has_avx;
	EXPECT_TRUE(code_ptr == code + sizeof(avx) && !memcmp(code, avx, sizeof(avx)));

	ACCESS(MOV(32, R(EAX), there), false, 4);
	ACCESS(MOV(32, there, R(EAX)), true, 4);
	/* The 8-bit forms, which the JIT emits for a guest sb/lb. */
	ACCESS(MOV(8, there, R(AL)), true, 1);
	ACCESS(MOV(8, R(AL), there), false, 1);
	ACCESS(MOVZX(32, 8, EAX, there), false, 1);
	ACCESS(MOVZX(32, 16, EAX, there), false, 2);
	ACCESS(MOVSX(32, 8, EAX, there), false, 1);
	ACCESS(MOVSX(32, 16, EAX, there), false, 2);
	ACCESS(MOVSS(XMM0, there), false, 4);
	ACCESS(MOVSS_ST(there, XMM0), true, 4);
	ACCESS(MOVUPS(XMM0, there), false, 16);
	ACCESS(MOVUPS_ST(there, XMM0), true, 16);
	ACCESS(MOVAPS(XMM0, there), false, 16);
	ACCESS(MOVAPS_ST(there, XMM0), true, 16);
	return true;
}

#else

bool TestX64Emitter(void) { return true; }

#endif
