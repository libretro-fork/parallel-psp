/* Copyright (c) 2023- PPSSPP Project.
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

/* The recompiler for the CPUs that have one behind the IR: RISC-V and LoongArch, both with 64 bits. One of them is there.
 * What is the same for both is in IRNativeJit.c, IRNativeComp.c and IRRegCache.c, in RISC-V's words. */

#ifndef CORE_MIPS_IR_IR_NATIVE_H
#define CORE_MIPS_IR_IR_NATIVE_H

#include "ppsspp_config.h"

#include "Common/CommonTypes.h"
#include "Common/NativeEmitter.h"
#include "Core/MIPS/IR/IRInst.h"

#if PPSSPP_ARCH(RISCV64)

#define DOWNCOUNTREG X24
#define JITBASEREG X25
#define CTXREG X26
#define MEMBASEREG X27
/* TODO: X8 to X15 are in the short forms. X8 and X9 survive calls, so that they're good as static ones. */
#define SCRATCH1 X10
#define SCRATCH2 X11
/* The first argument of a function, and its result */
#define ARG_REG X10
/* For an address in the code that all blocks share */
#define CALL_REG X7

#define FARG_REG F10
/* What ANDI, ORI and XORI can have */
#define LOGIC_IMM_FITS(value) ((s32)(value) >= -2048 && (s32)(value) <= 2047)

/* FCLASS */
#define CLASS_INF 0x081
#define CLASS_ZERO 0x018
#define CLASS_DENORMAL 0x024
#define CLASS_NAN 0x300

#elif PPSSPP_ARCH(LOONGARCH64)

#define DOWNCOUNTREG R28
#define JITBASEREG R29
#define CTXREG R30
#define MEMBASEREG R31
#define SCRATCH1 R12
#define SCRATCH2 R13
#define SCRATCHF1 F8
#define SCRATCHF2 F9
#define FARG_REG F0
#define ARG_REG R4
#define CALL_REG R20

/* They don't extend the sign. */
#define LOGIC_IMM_FITS(value) ((u32)(value) < 4096)

#define CLASS_INF 0x044
#define CLASS_ZERO 0x220
#define CLASS_DENORMAL 0x110
#define CLASS_NAN 0x003

#endif

/* ---- What a CPU has (<CPU>Jit.c) ---- */

/* What a function has to leave as it was, and the jit doesn't */
extern const s8 native_saved_gprs[];
extern const s8 native_saved_fprs[];
extern const int native_num_saved_gprs;
extern const int native_num_saved_fprs;

/* Before anything is mapped */
void native_init(void);
/* rd = base + the lower 32 bits of rs */
void native_add_u32(int rd, int rs, int base);
/* The one for the rest of the core, which is to the nearest */
void native_restore_rounding(void);
/* The guest's, from fcr31. Uses both scratch registers. */
void native_apply_rounding(void);

/* ---- IRNativeJit.c ---- */

/* Those of the guest, which are in MIPSState while something else runs */
void jit_save_statics(void);
void jit_load_statics(void);
void jit_apply_rounding(void);
void jit_mov_from_pc(int reg);
void jit_mov_to_pc(int reg);

/* All has to be flushed for these. */
void jit_write_exit(u32 pc);
/* To the PC that is in SCRATCH1 */
void jit_write_exit_scratch(void);
/* To the one in MIPSState, unless the core stops */
void jit_write_exit_checked(void);
/* The same if ARG_REG isn't 0: that is the PC then. */
void jit_write_exit_if_result(void);

/* What doesn't take the same instructions (<CPU>Comp.c). All use the scratch registers, and may write rd only after all
 * is read. Integers have 32 bits, and the results are sign-extended. */
void native_sext_b(int rd, int rs);
void native_sext_h(int rd, int rs);
void native_reverse_bits(int rd, int rs);
/* In each half */
void native_swap_bytes16(int rd, int rs);
/* False if it isn't sign-extended */
bool native_swap_bytes(int rd, int rs);
void native_count_zeros(int rd, int rs);
void native_rotate(int rd, int rs, int amount);
void native_rotate_imm(int rd, int rs, int amount);
/* rd = bit number bit of rs */
void native_get_bit(int rd, int rs, int bit);
/* rs1 and rs2 are sign-extended. */
void native_max(int rd, int rs1, int rs2);
void native_min(int rd, int rs1, int rs2);
/* All 64 bits of the product */
void native_multiply_unsigned(int rd, int rs1, int rs2);
/* One half of lo_hi, and the other stays. */
void native_set_lo(int lo_hi, int rs);
void native_set_hi(int lo_hi, int rs);
/* Both halves, as the PSP does it. What is divided is sign-extended. */
void native_divide(int lo_hi, int rs1, int rs2);
void native_divide_unsigned(int lo_hi, int rs1, int rs2);
/* 0 if it's negative. temp is a free one. */
void native_clamp_to_zero(int reg, int temp);

/* rd isn't 0 if fs is one of those in mask. */
void native_classify(int rd, int fs, int mask);
/* rd = 1 or 0. compare is an IRFCMP_*, but not IRFCMP_False. */
void native_fcompare(int rd, int fs1, int fs2, int compare);
/* To 0 or -1, and 1. temp is a free one. */
void native_saturate(int fd, int fs, bool from_minus_one, int temp);
/* To an integer in fd. round is 0: nearest, 1: to zero, 2: up, 3: down (as fcr31 has it), or NATIVE_ROUND_CURRENT. */
#define NATIVE_ROUND_CURRENT 4
void native_float_to_int(int fd, int fs, int round);
/* The same for fs * scale. fd can be fs. */
void native_scaled_to_int(int fd, int fs, int scale, int round);
void native_int_to_float(int fd, int fs);

/* An instruction for vectors, if four lanes can be in one native reg */
void native_comp_vec(IRInst inst);

/* ---- IRNativeComp.c ---- */

void jit_comp_inst(IRInst inst);
/* With the interpreter */
void jit_comp_generic(IRInst inst);

/* ---- IRNativeFPU.c ---- */

void jit_comp_farith(IRInst inst);
void jit_comp_fcompare(IRInst inst);
void jit_comp_fcmov_vfpu(IRInst inst);
void jit_comp_fcompare_vfpu(IRInst inst);
void jit_comp_fcompare_vfpu_all(IRInst inst);
void jit_comp_fcvt(IRInst inst);
/* vfpu_sin() and others */
void jit_comp_fspecial(IRInst inst);
void jit_comp_vec(IRInst inst);

#endif
