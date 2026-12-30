#include "ppsspp_config.h"
#if !PPSSPP_ARCH(X86) && !PPSSPP_ARCH(AMD64) && !PPSSPP_ARCH(ARM) && !PPSSPP_ARCH(ARM64)

#include <cstdio>

#include "Common/Log.h"
#include "Core/MIPS/JitCommon/JitNative.h"

#if PPSSPP_ARCH(RISCV64)
#include "Core/MIPS/RiscV/RiscVJit.h"
#elif PPSSPP_ARCH(LOONGARCH64)
#include "Core/MIPS/LoongArch64/LoongArch64Jit.h"
#endif

using namespace MIPSComp;

static JitInterface *self(void *jit) {
	return (JitInterface *)jit;
}

static bool Describe(void *jit, const void *code, char *out, size_t size) {
	std::string name;
	if (!self(jit)->DescribeCodePtr((const u8 *)code, name))
		return false;
	snprintf(out, size, "%s", name.c_str());
	return true;
}

static const jit_ops_t nativeOps = {
	[](void *jit) { delete self(jit); },
	[](void *jit) { self(jit)->RunLoop(); },
	[](void *jit, u32 address) { self(jit)->Compile(address); },
	[](void *jit) { self(jit)->ClearCache(); },
	[](void *jit, u32 address, u32 length) { self(jit)->InvalidateCacheAt(address, length); },
	[](void *jit) { self(jit)->UpdateFCR31(); },
	[](void *jit, u32 op) { return self(jit)->GetOriginalOp(op); },
	[](void *jit, PointerWrap *p) { self(jit)->DoState(p); },
	[](void *jit) { self(jit)->TakeOutBlocks(); },
	[](void *jit) { self(jit)->PutBackBlocks(); },
	[](void *jit, const void *code) { return self(jit)->CodeInRange((const u8 *)code); },
	[](void *jit, const void *code) { return self(jit)->IsAtDispatchFetch((const u8 *)code); },
	[](void *jit) { return (const void *)self(jit)->GetCrashHandler(); },
	Describe,
};

void jit_create_native() {
	JitInterface *jit = nullptr;
#if PPSSPP_ARCH(RISCV64)
	jit = new RiscVJit();
#elif PPSSPP_ARCH(LOONGARCH64)
	jit = new LoongArch64Jit();
#endif
	if (jit)
		jit_set(&nativeOps, jit);
	else
		ir_jit_create();
}

#endif
