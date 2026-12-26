/* Copyright (c) 2012- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

/* What a system call module is made of, for C and C++ alike. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/LogC.h"
#include "Common/Serialize/SerializeC.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemMapC.h"

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof(a[0]))
#endif

typedef void (*HLEFunc)(void);

enum {
	/* The low 8 bits are a value, indicating special jit handling.
	 * Currently there are none. */

	/* The remaining 24 bits are flags.
	 * Don't allow the call within an interrupt.  Not yet implemented. */
	HLE_NOT_IN_INTERRUPT = 1 << 8,
	/* Don't allow the call if dispatch or interrupts are disabled. */
	HLE_NOT_DISPATCH_SUSPENDED = 1 << 9,
	/* Indicates the call should write zeros to the stack (stackBytesToClear in the table.) */
	HLE_CLEAR_STACK_BYTES = 1 << 10,
	/* Indicates that this call operates in kernel mode. */
	HLE_KERNEL_SYSCALL = 1 << 11
};

typedef struct HLEFunction {
	/* This is the id, or nid, of the function (which is how it's linked.)
	 * Generally, the truncated least significant 32 bits of a SHA-1 hash. */
	u32 ID;
	/* A pointer to the C++ handler; see FunctionWrappers.h for helpers. */
	HLEFunc func;
	/* Name of the function.  Often the same as func, this should match the PSP func's name and hash. */
	const char *name;
	/* The return type, see argmask for the possible values.
	 * An additional value is possible - 'v', which means void (no return type.) */
	char retmask;
	/* The argument types, in order.  Use the following characters:
	 *   - x: for u32 (shown as hex in log)
	 *   - i: for int/s32
	 *   - f: for float
	 *   - X: uppercase, for u64
	 *   - I: uppercase, for s64
	 *   - F: uppercase, for double
	 *   - s: a string pointer (const char *, utf-8)
	 *   - p: a pointer (e.g. u32 *, shown with value in log) */
	const char *argmask;
	/* Flags (see above, e.g. HLE_NOT_IN_INTERRUPT.) */
	u32 flags;
	/* See HLE_CLEAR_STACK_BYTES. */
	u32 stackBytesToClear;
} HLEFunction;


#define PARAM(n) currentMIPS->r[MIPS_REG_A0 + n]
#define PARAM64(n) (currentMIPS->r[MIPS_REG_A0 + n] | ((u64)currentMIPS->r[MIPS_REG_A0 + n + 1] << 32))
#define PARAMF(n) currentMIPS->f[12 + n]
#define RETURN(n) currentMIPS->r[MIPS_REG_V0] = n;
#define RETURN64(n) {u64 RETURN64_tmp = n; currentMIPS->r[MIPS_REG_V0] = RETURN64_tmp & 0xFFFFFFFF; currentMIPS->r[MIPS_REG_V1] = RETURN64_tmp >> 32;}
#define RETURNF(fl) currentMIPS->f[0] = fl

#ifdef __cplusplus
extern "C" {
#endif

/* The name is kept, not copied. */
void RegisterHLEModule(const char *name, int numFunctions, const HLEFunction *funcTable);

/* After hleSplitSyscallOverGe, once the display lists have run. */
void hleFinishSyscallAfterGe(void);
/* NULL outside of a system call. */
const HLEFunction *HLEGetFunctionBeingCalled(void);
/* The arguments as argmask has them, for a log. */
size_t HLEFormatLogArgs(const MIPSState *mips, char *message, size_t sz, const char *argmask);

/* Before a call of another module's function, or of one that is in a table twice: the log has its
 * name until it ends. */
void hle_push_call(const char *module, const char *func);
/* The same where a timed event can be the caller, which has no end that puts the log right: what the
 * first returns goes to the second, after the call. */
int hle_begin_call(const char *module, const char *func);
void hle_end_call(int depth);
/* Every system call ends with one of these, once: the log macros below do it. */
void hleLeave(void);
void hleEatCycles(int cycles);
void hleEatMicro(int usec);
/* Run the current thread's callbacks after the syscall finishes. */
void hleCheckCurrentCallbacks(void);
/* Run interrupts after the syscall finishes. */
void hleRunInterrupts(void);
/* Don't set temp regs to 0xDEADBEEF. */
void hleSkipDeadbeef(void);
/* Whether a module of the firmware's is to run in place of ours for any of these HLE_LIB_* (ConfigC.h). It
 * stays the same from the first module that is loaded on, and is in save states. */
bool hle_library_disabled(int library);
/* Check if the current syscall context is kernel. */
bool hleIsKernelMode(void);

/* Reschedule after the syscall finishes. */
void hle_reschedule(const char *reason);
/* The same, and runs the callbacks that are ready. */
void hle_reschedule_callbacks(const char *reason);
/* hleEnqueueCall was called. */
void hle_calls_queued(void);
/* The instruction for a system call, or one that isn't valid. */
u32 hle_syscall_op(const char *module, u32 nid);
u32 hle_syscall_op_by_name(const char *module, const char *func);
/* That and a return, at the address. */
void hle_write_syscall(const char *module, u32 nid, u32 address);
/* printf for the guest: the format's arguments are the call's from firstVarArg on. Writes at most
 * limit bytes to dst if limit is above 0, and returns the length without a limit. */
int hle_sprintf(u32 dst, int limit, u32 fmt, int firstVarArg);
/* Delays the result for usec microseconds, allowing other threads to run during this time. */
u32 hle_delay_result(u32 result, const char *reason, int usec);
/* A level for hle_log: a result that is no error goes to the debug level. */
#define HLE_LOG_IF_ERROR 0x100
/* Ends the call and says what it returns, in the log if that is on. */
u32 hle_log(int type, int level, const char *file, int line, u32 res, const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#ifndef __cplusplus

#define hleReSchedule(reason) hle_reschedule(reason)
#define hleDelayResult(result, reason, usec) hle_delay_result(result, reason, usec)

static INLINE u32 hleNoLog(u32 res) { hleLeave(); return res; }
static INLINE u64 hleNoLog64(u64 res) { hleLeave(); return res; }
#define hleNoLogVoid() hleLeave()

/* The result, and if there is more to say a format string and its arguments. The NULL ends the
 * call where there isn't. */
#define hleLogError(t, ...)        hle_log(t, ERROR_LEVEL,   __FILE__, __LINE__, __VA_ARGS__, NULL)
#define hleLogWarning(t, ...)      hle_log(t, WARNING_LEVEL, __FILE__, __LINE__, __VA_ARGS__, NULL)
#define hleLogInfo(t, ...)         hle_log(t, INFO_LEVEL,    __FILE__, __LINE__, __VA_ARGS__, NULL)
#define hleLogDebug(t, ...)        hle_log(t, DEBUG_LEVEL,   __FILE__, __LINE__, __VA_ARGS__, NULL)
#define hleLogVerbose(t, ...)      hle_log(t, VERBOSE_LEVEL, __FILE__, __LINE__, __VA_ARGS__, NULL)
#define hleLogDebugOrWarn(t, ...)  hle_log(t, WARNING_LEVEL | HLE_LOG_IF_ERROR, __FILE__, __LINE__, __VA_ARGS__, NULL)
#define hleLogDebugOrError(t, ...) hle_log(t, ERROR_LEVEL | HLE_LOG_IF_ERROR, __FILE__, __LINE__, __VA_ARGS__, NULL)

/* HLE_WRAPn(ret, func, kinds of the n arguments) makes Wrap_func for the module's table, which
 * takes the arguments out of the guest's registers and puts the result back.
 *   ret: HLE_RET, or HLE_RET64 (u64), or HLE_RETF (float), or HLE_VOID.
 *   kinds: N a number of 32 bits, S a string (NULL if the address is no good), P a pointer. */
#define HLE_ARG_N(n) PARAM(n)
#define HLE_ARG_S(n) GetCharPointer(PARAM(n))
#define HLE_ARG_P(n) GetPointerWriteOrException(PARAM(n))
#define HLE_RET(call) RETURN(call)
#define HLE_RET64(call) RETURN64(call)
#define HLE_RETF(call) RETURNF(call);
#define HLE_VOID(call) call;
#define HLE_WRAP0(ret, func) \
	static void Wrap_##func(void) { ret(func()) }
#define HLE_WRAP1(ret, func, a) \
	static void Wrap_##func(void) { ret(func(HLE_ARG_##a(0))) }
#define HLE_WRAP2(ret, func, a, b) \
	static void Wrap_##func(void) { ret(func(HLE_ARG_##a(0), HLE_ARG_##b(1))) }
#define HLE_WRAP3(ret, func, a, b, c) \
	static void Wrap_##func(void) { ret(func(HLE_ARG_##a(0), HLE_ARG_##b(1), HLE_ARG_##c(2))) }
#define HLE_WRAP4(ret, func, a, b, c, d) \
	static void Wrap_##func(void) { ret(func(HLE_ARG_##a(0), HLE_ARG_##b(1), HLE_ARG_##c(2), HLE_ARG_##d(3))) }
#define HLE_WRAP5(ret, func, a, b, c, d, e) \
	static void Wrap_##func(void) { ret(func(HLE_ARG_##a(0), HLE_ARG_##b(1), HLE_ARG_##c(2), HLE_ARG_##d(3), HLE_ARG_##e(4))) }
#define HLE_WRAP6(ret, func, a, b, c, d, e, f) \
	static void Wrap_##func(void) { ret(func(HLE_ARG_##a(0), HLE_ARG_##b(1), HLE_ARG_##c(2), HLE_ARG_##d(3), HLE_ARG_##e(4), HLE_ARG_##f(5))) }
#define HLE_WRAP7(ret, func, a, b, c, d, e, f, g) \
	static void Wrap_##func(void) { ret(func(HLE_ARG_##a(0), HLE_ARG_##b(1), HLE_ARG_##c(2), HLE_ARG_##d(3), HLE_ARG_##e(4), HLE_ARG_##f(5), HLE_ARG_##g(6))) }
#define HLE_WRAP8(ret, func, a, b, c, d, e, f, g, h) \
	static void Wrap_##func(void) { ret(func(HLE_ARG_##a(0), HLE_ARG_##b(1), HLE_ARG_##c(2), HLE_ARG_##d(3), HLE_ARG_##e(4), HLE_ARG_##f(5), HLE_ARG_##g(6), HLE_ARG_##h(7))) }
#define HLE_WRAP9(ret, func, a, b, c, d, e, f, g, h, i) \
	static void Wrap_##func(void) { ret(func(HLE_ARG_##a(0), HLE_ARG_##b(1), HLE_ARG_##c(2), HLE_ARG_##d(3), HLE_ARG_##e(4), HLE_ARG_##f(5), HLE_ARG_##g(6), HLE_ARG_##h(7), HLE_ARG_##i(8))) }
#endif
