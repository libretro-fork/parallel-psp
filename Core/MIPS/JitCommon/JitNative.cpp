#include "ppsspp_config.h"

#include <cstdio>

#include "Common/Log.h"
#include "Common/SwitchMemory.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/JitCommon/JitBlockCache.h"
#include "Core/MIPS/JitCommon/JitNative.h"

#if PPSSPP_ARCH(ARM)
#include "Core/MIPS/ARM/ArmJit.h"
#elif PPSSPP_ARCH(ARM64)
#include "Core/MIPS/ARM64/Arm64Jit.h"
#elif PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)
#include "Core/MIPS/x86/Jit.h"
#elif PPSSPP_ARCH(RISCV64)
#include "Core/MIPS/RiscV/RiscVJit.h"
#elif PPSSPP_ARCH(LOONGARCH64)
#include "Core/MIPS/LoongArch64/LoongArch64Jit.h"
#endif

using namespace MIPSComp;

static const mips_compile_func_t compileFuncs[COMPILE_COUNT] = {
	nullptr,
#define X(name) [](void *jit, u32 op) { ((MIPSFrontendInterface *)jit)->Comp_##name(op); },
	COMPILE_LIST(X)
#undef X
};

void MIPSCompileOp(MIPSOpcode op, MIPSFrontendInterface *jit, JitState *js) {
	mips_compile_op(op, compileFuncs, jit, js);
}

BlockJit::BlockJit() : mips_(currentMIPS) {
	jit_options_init(&jo);
	js_init(&js, mips_has_default_prefix(mips_));
}

BlockJit::~BlockJit() {
	jit_blocks_shutdown();
}

void BlockJit::InitBlocks(const u8 *code) {
	jit_blocks_init(this, code,
		[](void *jit, u8 *exit, const u8 *entry) { ((BlockJit *)jit)->LinkBlock(exit, entry); },
		[](void *jit, const u8 *entry, u32 address) { ((BlockJit *)jit)->UnlinkBlock(entry, address); });
}

void BlockJit::InvalidateCacheAt(u32 em_address, u32 length) {
	jit_blocks_invalidate(em_address, length);
}

MIPSOpcode BlockJit::GetOriginalOp(MIPSOpcode op) {
	return jit_blocks_original_op(op);
}

void BlockJit::DoState(PointerWrap *p) {
	js_do_state(&js, p);
}

void BlockJit::TakeOutBlocks() {
	jit_blocks_take_out();
}

void BlockJit::PutBackBlocks() {
	jit_blocks_put_back();
}

void BlockJit::Comp_RunBlock(MIPSOpcode op) {
	// This shouldn't be necessary, the dispatcher should catch us before we get here.
	ERROR_LOG(Log::JIT, "Comp_RunBlock should never be reached!");
}

MIPSOpcode BlockJit::GetOffsetInstruction(int offset) const {
	return mips_instruction_at(GetCompilerPC() + 4 * offset, false);
}

void BlockJit::EatInstruction(MIPSOpcode op) {
	if (mips_op_flags(op) & DELAYSLOT)
		ERROR_LOG(Log::JIT, "Ate a branch op.");
	if (js.inDelaySlot)
		ERROR_LOG(Log::JIT, "Ate an instruction inside a delay slot.");

	js.numInstructions++;
	js.compilerPC += 4;
	js.downcountAmount += mips_op_cycles(op);
}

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

#ifdef HAVE_SWITCH_CODE
	if (!switch_code_available()) {
		ir_jit_create();
		return;
	}
#endif
#if PPSSPP_ARCH(ARM)
	jit = new ArmJit();
#elif PPSSPP_ARCH(ARM64)
	jit = new Arm64Jit();
#elif PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)
	jit = new Jit();
#elif PPSSPP_ARCH(RISCV64)
	jit = new RiscVJit();
#elif PPSSPP_ARCH(LOONGARCH64)
	jit = new LoongArch64Jit();
#endif
	if (jit)
		jit_set(&nativeOps, jit);
	else
		ir_jit_create();
}
