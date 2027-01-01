/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* For code that is the same on RISC-V and LoongArch: RISC-V's words for LoongArch's instructions. */

#ifndef COMMON_NATIVE_EMITTER_H
#define COMMON_NATIVE_EMITTER_H

#include <stdint.h>

#include "ppsspp_config.h"

#if PPSSPP_ARCH(RISCV64)

#include "Common/RiscVEmitter.h"

/* ebreak */
#define NATIVE_BREAK 0x00100073

#define BEQZ(rs) BEQ(rs, R_ZERO)
#define BNEZ(rs) BNE(rs, R_ZERO)
#define BEQZ_TO(rs, dst) BEQ_TO(rs, R_ZERO, dst)
#define BNEZ_TO(rs, dst) BNE_TO(rs, R_ZERO, dst)
#define BranchInRange BInRange
#define BranchZeroInRange BInRange

#elif PPSSPP_ARCH(LOONGARCH64)

#include "Common/LoongArch64Emitter.h"

/* break 0 */
#define NATIVE_BREAK 0x002A0000

#define ADD ADD_D
#define ADDI ADDI_D
#define ADDW ADD_W
#define ADDIW ADDI_W
#define SUB SUB_D
#define SUBW SUB_W
#define SEXT_W(rd, rj) ADDI_W(rd, rj, 0)
#define MV MOVE
#define NOT(rd, rj) ORN(rd, R_ZERO, rj)
#define SEQZ(rd, rj) SLTUI(rd, rj, 1)
#define SNEZ(rd, rj) SLTU(rd, R_ZERO, rj)
#define SLTIU SLTUI
#define MUL MUL_D
#define SLLI SLLI_D
#define SRLI SRLI_D
#define SRAI SRAI_D
#define SLLW SLL_W
#define SRLW SRL_W
#define SRAW SRA_W
#define SLLIW SLLI_W
#define SRLIW SRLI_W
#define SRAIW SRAI_W
#define LB LD_B
#define LBU LD_BU
#define LH LD_H
#define LHU LD_HU
#define LW LD_W
#define LWU LD_WU
#define LD LD_D
#define SB ST_B
#define SH ST_H
#define SW ST_W
#define SD ST_D
#define FLW FLD_S
#define FSW FST_S
#define FLD FLD_D
#define FSD FST_D
#define FMV_W_X MOVGR2FR_W
#define FMV_X_W MOVFR2GR_S
#define FMV_X_D MOVFR2GR_D
#define FMV_S FMOV_S
#define J B
#define J_TO B_TO
#define LI_TEMP(rd, value, temp) LI(rd, value)

#endif

/* Of a function for QuickCallFunction() */
#define FN(func) ((const void *)(uintptr_t)(func))

#endif
