#include "ppsspp_config.h"

#if PPSSPP_ARCH(AMD64) || PPSSPP_ARCH(X86)

#include "Common/CPUDetect.h"
#include "Core/LoadStore.h"
#include "Common/x64Emitter.h"
#include "Core/MIPS/x86/RegCacheFPU.h"
#include "Core/MIPS/x86/Jit.h"
#include "Core/MIPS/JitCommon/JitState.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/MIPSVFPUUtils.h"
#include "unittest/X86Disasm.h"

#include "UnitTest.h"

static const u8 *prevStart = NULL;

static bool CheckLast(const char *comp) {
	auto vec = DisassembleX86(prevStart, (int)(code_ptr - prevStart));
	EXPECT_EQ_STR(vec[0], std::string(comp));
	return true;
}

// Emits nothing itself - runs the x64 crash-handler instruction analyzer (Common/x64Analyzer.cpp)
// on the instruction most recently emitted (from prevStart to the emitter's current position),
// and checks that it decoded it the way we expect.
static bool CheckAnalyze(bool expectWrite, int expectOperandSize) {
	load_store_t info;
	EXPECT_TRUE(load_store_x86(prevStart, &info));
	EXPECT_EQ_INT(info.instruction_size, (int)(code_ptr - prevStart));
	EXPECT_EQ_INT(info.is_write, expectWrite);
	EXPECT_EQ_INT(info.size, expectOperandSize);
	return true;
}

static void PrintLast() {
	for (const u8 *p = prevStart; p < code_ptr; p++) {
		printf("%02x ", *p);
	}
	printf("\n");
}

bool TestX64Emitter() {
	u32 code[512];
	code_ptr = (u8 *)code;

	bool prevAVX = cpu_info.bAVX;
	cpu_info.bAVX = true;

	prevStart = code_ptr;
	VADDSD(XMM0, XMM1, R(XMM7));
	RET(CheckLast("vaddsd xmm0, xmm1, xmm7"));

	prevStart = code_ptr;
	VMULSD(XMM0, XMM1, R(XMM7));
	RET(CheckLast("vmulsd xmm0, xmm1, xmm7"));

	cpu_info.bAVX = prevAVX;

	// Exercise Common/x64Analyzer.cpp (used by the JIT crash handler to figure out what a faulting
	// load/store instruction was doing) against instructions written by the emitter, for the most
	// common memory access instructions.
	prevStart = code_ptr;
	MOV(32, R(EAX), MDisp(RCX, 4));
	RET(CheckAnalyze(false, 4));

	prevStart = code_ptr;
	MOV(32, MDisp(RCX, 4), R(EAX));
	RET(CheckAnalyze(true, 4));

	// The 8-bit forms, which the JIT emits for a guest sb/lb. These used to fail to decode
	// entirely, so MemFault couldn't skip or ignore a bad byte access the way it can a word one.
	prevStart = code_ptr;
	MOV(8, MDisp(RCX, 4), R(AL));
	RET(CheckAnalyze(true, 1));

	prevStart = code_ptr;
	MOV(8, R(AL), MDisp(RCX, 4));
	RET(CheckAnalyze(false, 1));

	prevStart = code_ptr;
	MOVZX(32, 8, EAX, MDisp(RCX, 4));
	RET(CheckAnalyze(false, 1));

	prevStart = code_ptr;
	MOVZX(32, 16, EAX, MDisp(RCX, 4));
	RET(CheckAnalyze(false, 2));

	prevStart = code_ptr;
	MOVSX(32, 8, EAX, MDisp(RCX, 4));
	RET(CheckAnalyze(false, 1));

	prevStart = code_ptr;
	MOVSX(32, 16, EAX, MDisp(RCX, 4));
	RET(CheckAnalyze(false, 2));

	prevStart = code_ptr;
	MOVSS(XMM0, MDisp(RCX, 4));
	RET(CheckAnalyze(false, 4));

	prevStart = code_ptr;
	MOVSS_ST(MDisp(RCX, 4), XMM0);
	RET(CheckAnalyze(true, 4));

	prevStart = code_ptr;
	MOVUPS(XMM0, MDisp(RCX, 4));
	RET(CheckAnalyze(false, 16));

	prevStart = code_ptr;
	MOVUPS_ST(MDisp(RCX, 4), XMM0);
	RET(CheckAnalyze(true, 16));

	prevStart = code_ptr;
	MOVAPS(XMM0, MDisp(RCX, 4));
	RET(CheckAnalyze(false, 16));

	prevStart = code_ptr;
	MOVAPS_ST(MDisp(RCX, 4), XMM0);
	RET(CheckAnalyze(true, 16));

	// Just for checking.
	PrintLast();
	return true;
}

#else

bool TestX64Emitter() {
	return true;
}

#endif
