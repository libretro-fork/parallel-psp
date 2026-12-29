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

#include <stddef.h>

#include "Common/LogC.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/Interpreter.h"
#include "Core/MIPS/MIPSTables.h"

/* The tables, by which bits of the instruction are the index */
enum
{
	TABLE_IMME,
	TABLE_SPEC,
	TABLE_SPE2,
	TABLE_SPE3,
	TABLE_REG_I,
	TABLE_COP0,
	TABLE_COP0CO,
	TABLE_COP1,
	TABLE_COP1BC,
	TABLE_COP1S,
	TABLE_COP1W,
	TABLE_COP2,
	TABLE_COP2BC2,
	TABLE_COP2RESE,
	TABLE_VFPU0,
	TABLE_VFPU1,
	TABLE_VFPU3,
	TABLE_VFPU4JUMP,
	TABLE_VFPU7,
	TABLE_VFPU4,
	TABLE_VFPU5,
	TABLE_VFPU6,
	TABLE_VFPUMATRIX1,
	TABLE_VFPU9,
	TABLE_ALLEGREX0,
	TABLE_EMU,
	TABLE_RESE,
	TABLE_COUNT,

	INSTRUCTION = -1,
	NO_INSTRUCTION = -2
};

typedef struct
{
	/* Where to go on with other bits, or one of the last two */
	s8 table;
	u8 compile;
	u8 cycles;
	mips_op_function_t interpret;
	u64 flags;
} instruction_t;

#define INVALID { NO_INSTRUCTION, COMPILE_NONE, 0, NULL, 0 }
#define INVALID_X_8 INVALID, INVALID, INVALID, INVALID, INVALID, INVALID, INVALID, INVALID

#define TABLE(a) { a, COMPILE_NONE, 0, NULL, 0 }
/* The name is for who reads the tables. */
#define INSTR_CYCLES(name, comp, inter, flags, cycles) { INSTRUCTION, COMPILE_##comp, cycles, inter, flags }
#define INSTR(name, comp, inter, flags) INSTR_CYCLES(name, comp, inter, flags, ((flags) & IS_VFPU) ? 2 : 1)

/* regregreg instructions */
static const instruction_t immediate_table[64] = { /* xxxxxx ..... ..... ................ */
	/* 0 */
	TABLE(TABLE_SPEC),
	TABLE(TABLE_REG_I),
	INSTR("j",    Jump, Int_JumpType, IS_JUMP|IN_IMM26|DELAYSLOT),
	INSTR("jal",  Jump, Int_JumpType, IS_JUMP|IN_IMM26|OUT_RA|DELAYSLOT),
	INSTR("beq",  RelBranch, Int_RelBranch, IS_CONDBRANCH|IN_IMM16|IN_RS|IN_RT|DELAYSLOT|CONDTYPE_EQ),
	INSTR("bne",  RelBranch, Int_RelBranch, IS_CONDBRANCH|IN_IMM16|IN_RS|IN_RT|DELAYSLOT|CONDTYPE_NE),
	INSTR("blez", RelBranch, Int_RelBranch, IS_CONDBRANCH|IN_IMM16|IN_RS|DELAYSLOT|CONDTYPE_LEZ),
	INSTR("bgtz", RelBranch, Int_RelBranch, IS_CONDBRANCH|IN_IMM16|IN_RS|DELAYSLOT|CONDTYPE_GTZ),
	/* 8 */
	INSTR("addi",  IType, Int_IType, IN_RS|IN_IMM16|OUT_RT),
	INSTR("addiu", IType, Int_IType, IN_RS|IN_IMM16|OUT_RT),
	INSTR("slti",  IType, Int_IType, IN_RS|IN_IMM16|OUT_RT),
	INSTR("sltiu", IType, Int_IType, IN_RS|IN_IMM16|OUT_RT),
	INSTR("andi",  IType, Int_IType, IN_RS|IN_IMM16|OUT_RT),
	INSTR("ori",   IType, Int_IType, IN_RS|IN_IMM16|OUT_RT),
	INSTR("xori",  IType, Int_IType, IN_RS|IN_IMM16|OUT_RT),
	INSTR("lui",   IType, Int_IType, IN_IMM16|OUT_RT),
	/* 16 */
	TABLE(TABLE_COP0), /* cop0 */
	TABLE(TABLE_COP1), /* cop1 */
	TABLE(TABLE_COP2), /* cop2 */
	INVALID, /* copU */

	INSTR("beql",  RelBranch, Int_RelBranch, IS_CONDBRANCH|IN_IMM16|IN_RS|IN_RT|DELAYSLOT|LIKELY|CONDTYPE_EQ), /* L = likely */
	INSTR("bnel",  RelBranch, Int_RelBranch, IS_CONDBRANCH|IN_IMM16|IN_RS|IN_RT|DELAYSLOT|LIKELY|CONDTYPE_NE),
	INSTR("blezl", RelBranch, Int_RelBranch, IS_CONDBRANCH|IN_IMM16|IN_RS|DELAYSLOT|LIKELY|CONDTYPE_LEZ),
	INSTR("bgtzl", RelBranch, Int_RelBranch, IS_CONDBRANCH|IN_IMM16|IN_RS|DELAYSLOT|LIKELY|CONDTYPE_GTZ),
	/* 24 */
	TABLE(TABLE_VFPU0),
	TABLE(TABLE_VFPU1),
	TABLE(TABLE_EMU),
	TABLE(TABLE_VFPU3),
	TABLE(TABLE_SPE2), /* special2 */
	INVALID,
	INVALID,
	TABLE(TABLE_SPE3), /* special3 */
	/* 32 */
	INSTR("lb",  ITypeMem, Int_ITypeMem, IN_MEM|IN_IMM16|IN_RS_ADDR|OUT_RT|MEMTYPE_BYTE),
	INSTR("lh",  ITypeMem, Int_ITypeMem, IN_MEM|IN_IMM16|IN_RS_ADDR|OUT_RT|MEMTYPE_HWORD),
	INSTR("lwl", ITypeMem, Int_ITypeMem, IN_MEM|IN_IMM16|IN_RS_ADDR|IN_RT|OUT_RT|MEMTYPE_WORD),
	INSTR("lw",  ITypeMem, Int_ITypeMem, IN_MEM|IN_IMM16|IN_RS_ADDR|OUT_RT|MEMTYPE_WORD),
	INSTR("lbu", ITypeMem, Int_ITypeMem, IN_MEM|IN_IMM16|IN_RS_ADDR|OUT_RT|MEMTYPE_BYTE),
	INSTR("lhu", ITypeMem, Int_ITypeMem, IN_MEM|IN_IMM16|IN_RS_ADDR|OUT_RT|MEMTYPE_HWORD),
	INSTR("lwr", ITypeMem, Int_ITypeMem, IN_MEM|IN_IMM16|IN_RS_ADDR|IN_RT|OUT_RT|MEMTYPE_WORD),
	INVALID,
	/* 40 */
	INSTR("sb",  ITypeMem, Int_ITypeMem, IN_IMM16|IN_RS_ADDR|IN_RT|OUT_MEM|MEMTYPE_BYTE),
	INSTR("sh",  ITypeMem, Int_ITypeMem, IN_IMM16|IN_RS_ADDR|IN_RT|OUT_MEM|MEMTYPE_HWORD),
	INSTR("swl", ITypeMem, Int_ITypeMem, IN_IMM16|IN_RS_ADDR|IN_RT|OUT_MEM|MEMTYPE_WORD),
	INSTR("sw",  ITypeMem, Int_ITypeMem, IN_IMM16|IN_RS_ADDR|IN_RT|OUT_MEM|MEMTYPE_WORD),
	INVALID,
	INVALID,
	INSTR("swr", ITypeMem, Int_ITypeMem, IN_IMM16|IN_RS_ADDR|IN_RT|OUT_MEM|MEMTYPE_WORD),
	INSTR("cache", Cache, Int_Cache, IN_MEM|IN_IMM16|IN_RS_ADDR),
	/* 48 */
	INSTR("ll", StoreSync, Int_StoreSync, IN_MEM|IN_IMM16|IN_RS_ADDR|OUT_RT|OUT_OTHER|MEMTYPE_WORD),
	INSTR("lwc1", FPULS, Int_FPULS, IN_MEM|IN_IMM16|IN_RS_ADDR|OUT_FT|MEMTYPE_FLOAT|IS_FPU),
	INSTR("lv.s", SV, Int_SV, IN_MEM|IN_IMM16|IN_RS_ADDR|OUT_OTHER|IS_VFPU|VFPU_NO_PREFIX|MEMTYPE_FLOAT),
	INVALID,
	TABLE(TABLE_VFPU4JUMP),
	INSTR("lv", SVQ, Int_SVQ, IN_MEM|IN_IMM16|IN_RS_ADDR|OUT_OTHER|IS_VFPU|VFPU_NO_PREFIX|MEMTYPE_VQUAD),
	INSTR("lv.q", SVQ, Int_SVQ, IN_MEM|IN_IMM16|IN_RS_ADDR|OUT_OTHER|IS_VFPU|VFPU_NO_PREFIX|MEMTYPE_VQUAD), /* copU */
	TABLE(TABLE_VFPU5),
	/* 56 */
	INSTR("sc", StoreSync, Int_StoreSync, IN_IMM16|IN_RS_ADDR|IN_OTHER|IN_RT|OUT_RT|OUT_MEM|MEMTYPE_WORD),
	INSTR("swc1", FPULS, Int_FPULS, IN_IMM16|IN_RS_ADDR|IN_FT|OUT_MEM|MEMTYPE_FLOAT|IS_FPU), /* copU */
	INSTR("sv.s", SV, Int_SV, IN_IMM16|IN_RS_ADDR|IN_OTHER|OUT_MEM|IS_VFPU|VFPU_NO_PREFIX|MEMTYPE_FLOAT),
	INVALID,
	/* 60 */
	TABLE(TABLE_VFPU6),
	INSTR("sv", SVQ, Int_SVQ, IN_IMM16|IN_RS_ADDR|IN_OTHER|OUT_MEM|IS_VFPU|VFPU_NO_PREFIX|MEMTYPE_VQUAD), /* copU */
	INSTR("sv.q", SVQ, Int_SVQ, IN_IMM16|IN_RS_ADDR|IN_OTHER|OUT_MEM|IS_VFPU|VFPU_NO_PREFIX|MEMTYPE_VQUAD),
	/* Some call this VFPU7 (vflush/vnop/vsync), but it's not super important. */
	INSTR("vflush", DoNothing, Int_Vflush, IS_VFPU|VFPU_NO_PREFIX),
};

static const instruction_t special_table[64] = { /* 000000 ..... ..... ..... ..... xxxxxx */
	INSTR("sll",   ShiftType, Int_ShiftType, OUT_RD|IN_RT|IN_SA),
	INVALID, /* copu */

	INSTR("srl",   ShiftType, Int_ShiftType, OUT_RD|IN_RT|IN_SA),
	INSTR("sra",   ShiftType, Int_ShiftType, OUT_RD|IN_RT|IN_SA),
	INSTR("sllv",  ShiftType, Int_ShiftType, OUT_RD|IN_RT|IN_RS_SHIFT),
	INVALID,
	INSTR("srlv",  ShiftType, Int_ShiftType, OUT_RD|IN_RT|IN_RS_SHIFT),
	INSTR("srav",  ShiftType, Int_ShiftType, OUT_RD|IN_RT|IN_RS_SHIFT),

	/* 8 */
	INSTR("jr",    JumpReg, Int_JumpRegType, IS_JUMP|IN_RS|DELAYSLOT),
	INSTR("jalr",  JumpReg, Int_JumpRegType, IS_JUMP|IN_RS|OUT_RD|DELAYSLOT),
	INSTR("movz",  RType3, Int_RType3, OUT_RD|IN_RS|IN_RT|IS_CONDMOVE|CONDTYPE_EQ),
	INSTR("movn",  RType3, Int_RType3, OUT_RD|IN_RS|IN_RT|IS_CONDMOVE|CONDTYPE_NE),
	INSTR("syscall", Syscall, Int_Syscall, IN_MEM|IN_OTHER|OUT_MEM|OUT_OTHER|IS_SYSCALL),
	INSTR("break", Break, Int_Break, 0),
	INVALID,
	INSTR("sync",  DoNothing, Int_Sync, 0),

	/* 16 */
	INSTR("mfhi",  MulDivType, Int_MulDivType, OUT_RD|IN_HI),
	INSTR("mthi",  MulDivType, Int_MulDivType, IN_RS|OUT_HI),
	INSTR("mflo",  MulDivType, Int_MulDivType, OUT_RD|IN_LO),
	INSTR("mtlo",  MulDivType, Int_MulDivType, IN_RS|OUT_LO),
	INVALID,
	INVALID,
	INSTR("clz",   RType2, Int_RType2, OUT_RD|IN_RS),
	INSTR("clo",   RType2, Int_RType2, OUT_RD|IN_RS),

	/* 24 */
	INSTR("mult",  MulDivType, Int_MulDivType, IN_RS|IN_RT|OUT_HI|OUT_LO),
	INSTR("multu", MulDivType, Int_MulDivType, IN_RS|IN_RT|OUT_HI|OUT_LO),
	INSTR("div",   MulDivType, Int_MulDivType, IN_RS|IN_RT|OUT_HI|OUT_LO),
	INSTR("divu",  MulDivType, Int_MulDivType, IN_RS|IN_RT|OUT_HI|OUT_LO),
	INSTR("madd",  MulDivType, Int_MulDivType, IN_RS|IN_RT|IN_HI|IN_LO|OUT_HI|OUT_LO),
	INSTR("maddu", MulDivType, Int_MulDivType, IN_RS|IN_RT|IN_HI|IN_LO|OUT_HI|OUT_LO),
	INVALID,
	INVALID,

	/* 32 */
	INSTR("add",  RType3, Int_RType3, IN_RS|IN_RT|OUT_RD),
	INSTR("addu", RType3, Int_RType3, IN_RS|IN_RT|OUT_RD),
	INSTR("sub",  RType3, Int_RType3, IN_RS|IN_RT|OUT_RD),
	INSTR("subu", RType3, Int_RType3, IN_RS|IN_RT|OUT_RD),
	INSTR("and",  RType3, Int_RType3, IN_RS|IN_RT|OUT_RD),
	INSTR("or",   RType3, Int_RType3, IN_RS|IN_RT|OUT_RD),
	INSTR("xor",  RType3, Int_RType3, IN_RS|IN_RT|OUT_RD),
	INSTR("nor",  RType3, Int_RType3, IN_RS|IN_RT|OUT_RD),

	/* 40 */
	INVALID,
	INVALID,
	INSTR("slt",  RType3, Int_RType3, IN_RS|IN_RT|OUT_RD),
	INSTR("sltu", RType3, Int_RType3, IN_RS|IN_RT|OUT_RD),
	INSTR("max",  RType3, Int_RType3, IN_RS|IN_RT|OUT_RD),
	INSTR("min",  RType3, Int_RType3, IN_RS|IN_RT|OUT_RD),
	INSTR("msub",  MulDivType, Int_MulDivType, IN_RS|IN_RT|IN_HI|IN_LO|OUT_HI|OUT_LO),
	INSTR("msubu", MulDivType, Int_MulDivType, IN_RS|IN_RT|IN_HI|IN_LO|OUT_HI|OUT_LO),

	/* 48 */
	INSTR("tge",  Generic, NULL, 0),
	INSTR("tgeu", Generic, NULL, 0),
	INSTR("tlt",  Generic, NULL, 0),
	INSTR("tltu", Generic, NULL, 0),
	INSTR("teq",  Generic, NULL, 0),
	INVALID,
	INSTR("tne",  Generic, NULL, 0),
	INVALID,

	/* 56 */
	INVALID_X_8,
};

/* Theoretically should not hit these. */
static const instruction_t special2_table[64] = { /* 011100 ..... ..... ..... ..... xxxxxx */
	INSTR("halt", Generic, NULL, 0),
	INVALID, INVALID, INVALID, INVALID, INVALID, INVALID, INVALID,
	/* 8 */
	INVALID_X_8,
	INVALID_X_8,
	INVALID_X_8,
	/* 32 */
	INVALID, INVALID, INVALID, INVALID,
	INSTR("mfic", Generic, Int_Special2, OUT_RT | OUT_OTHER),
	INVALID,
	INSTR("mtic", Generic, Int_Special2, IN_RT | OUT_OTHER),
	INVALID,
	/* 40 */
	INVALID_X_8,
	INVALID_X_8,
	INVALID_X_8,
};

static const instruction_t special3_table[64] = { /* 011111 ..... ..... ..... ..... xxxxxx */
	INSTR("ext", Special3, Int_Special3, IN_RS|OUT_RT),
	INVALID,
	INVALID,
	INVALID,
	INSTR("ins", Special3, Int_Special3, IN_RS|IN_RT|OUT_RT),
	INVALID,
	INVALID,
	INVALID,
	/* 8 */
	INVALID_X_8,
	/* 16 */
	INVALID_X_8,
	/* 24
	 * TODO: Is this right?  Or should it only be 32?  Comment above (24) was mistakenly 32 before. */
	TABLE(TABLE_ALLEGREX0),
	INVALID, INVALID, INVALID, INVALID, INVALID, INVALID, INVALID,
	/* 32 */
	TABLE(TABLE_ALLEGREX0),
	INVALID, INVALID, INVALID, INVALID, INVALID, INVALID, INVALID,
	/* 40 */
	INVALID_X_8,
	INVALID_X_8,
	/* 56 */
	INVALID, INVALID, INVALID,
	INSTR("rdhwr", Generic, NULL, 0),
	INVALID, INVALID, INVALID, INVALID,
};

static const instruction_t reg_imm_table[32] = { /* 000001 ..... xxxxx ................ */
	INSTR("bltz",  RelBranchRI, Int_RelBranchRI, IS_CONDBRANCH|IN_IMM16|IN_RS|DELAYSLOT|CONDTYPE_LTZ),
	INSTR("bgez",  RelBranchRI, Int_RelBranchRI, IS_CONDBRANCH|IN_IMM16|IN_RS|DELAYSLOT|CONDTYPE_GEZ),
	INSTR("bltzl", RelBranchRI, Int_RelBranchRI, IS_CONDBRANCH|IN_IMM16|IN_RS|DELAYSLOT|LIKELY|CONDTYPE_LTZ),
	INSTR("bgezl", RelBranchRI, Int_RelBranchRI, IS_CONDBRANCH|IN_IMM16|IN_RS|DELAYSLOT|LIKELY|CONDTYPE_GEZ),
	INVALID,
	INVALID,
	INVALID,
	INVALID,
	/* 8 */
	INSTR("tgei",  Generic, NULL, 0),
	INSTR("tgeiu", Generic, NULL, 0),
	INSTR("tlti",  Generic, NULL, 0),
	INSTR("tltiu", Generic, NULL, 0),
	INSTR("teqi",  Generic, NULL, 0),
	INVALID,
	INSTR("tnei",  Generic, NULL, 0),
	INVALID,
	/* 16 */
	INSTR("bltzal",  RelBranchRI, Int_RelBranchRI, IS_CONDBRANCH|IN_IMM16|IN_RS|OUT_RA|DELAYSLOT|CONDTYPE_LTZ),
	INSTR("bgezal",  RelBranchRI, Int_RelBranchRI, IS_CONDBRANCH|IN_IMM16|IN_RS|OUT_RA|DELAYSLOT|CONDTYPE_GEZ),
	INSTR("bltzall", RelBranchRI, Int_RelBranchRI, IS_CONDBRANCH|IN_IMM16|IN_RS|OUT_RA|DELAYSLOT|LIKELY|CONDTYPE_LTZ), /* L = likely */
	INSTR("bgezall", RelBranchRI, Int_RelBranchRI, IS_CONDBRANCH|IN_IMM16|IN_RS|OUT_RA|DELAYSLOT|LIKELY|CONDTYPE_GEZ),
	INVALID,
	INVALID,
	INVALID,
	INVALID,
	/* 24 */
	INVALID, INVALID, INVALID, INVALID, INVALID, INVALID, INVALID,
	INSTR("synci", Generic, NULL, 0),
};

static const instruction_t cop2_table[32] = { /* 010010 xxxxx ..... ................ */
	INSTR("mfc2", Generic, NULL, OUT_RT),
	INVALID,
	INSTR("cfc2", Generic, NULL, 0),
	INSTR("mfv", Mftv, Int_Mftv, IN_OTHER|IN_VFPU_CC|OUT_RT|IS_VFPU),
	INSTR("mtc2", Generic, NULL, IN_RT),
	INVALID,
	INSTR("ctc2", Generic, NULL, 0),
	INSTR("mtv", Mftv, Int_Mftv, IN_RT|OUT_VFPU_CC|OUT_OTHER|IS_VFPU|OUT_VFPU_PREFIX),
	/* 8 */
	TABLE(TABLE_COP2BC2),
	INSTR("??", Generic, NULL, 0),
	INSTR("??", Generic, NULL, 0),
	INSTR("??", Generic, NULL, 0),
	INSTR("??", Generic, NULL, 0),
	INSTR("??", Generic, NULL, 0),
	INSTR("??", Generic, NULL, 0),
	INSTR("??", Generic, NULL, 0),
	/* 16 */
	INVALID_X_8,
	INVALID_X_8,
};

static const instruction_t cop2bc2_table[4] = { /* 010010 01000 ...xx ................ */
	INSTR("bvf", VBranch, Int_VBranch, IS_CONDBRANCH|IN_IMM16|IN_VFPU_CC|DELAYSLOT|IS_VFPU),
	INSTR("bvt", VBranch, Int_VBranch, IS_CONDBRANCH|IN_IMM16|IN_VFPU_CC|DELAYSLOT|IS_VFPU),
	INSTR("bvfl", VBranch, Int_VBranch, IS_CONDBRANCH|IN_IMM16|IN_VFPU_CC|DELAYSLOT|LIKELY|IS_VFPU),
	INSTR("bvtl", VBranch, Int_VBranch, IS_CONDBRANCH|IN_IMM16|IN_VFPU_CC|DELAYSLOT|LIKELY|IS_VFPU),
};

static const instruction_t cop0_table[32] = { /* 010000 xxxxx ..... ................ */
	/* Dummy interpreter-only implementations (Int_Cop0, Interpreter.cpp) - real hardware
	 * semantics aren't modeled, just enough to not fault. Ordinary user-mode PSP code never
	 * executes these; kernel-mode boot code (flash0:/reboot.bin) does. See
	 * docs/VSHBootInvestigation.md. */
	INSTR("mfc0", Generic, Int_Cop0, OUT_RT),
	INVALID,
	INVALID,
	INVALID,
	INSTR("mtc0", Generic, Int_Cop0, IN_RT),
	INVALID,
	INVALID,
	INVALID,
	/* 8 */
	INVALID,
	INVALID,
	INSTR("rdpgpr", Generic, Int_Cop0, IN_OTHER|OUT_RT),
	INSTR("mfmc0", Generic, Int_Cop0, OUT_RT),

	INVALID,
	INVALID,
	INSTR("wrpgpr", Generic, Int_Cop0, IN_RT|OUT_RD),
	INVALID,
	/* 16 */
	TABLE(TABLE_COP0CO), TABLE(TABLE_COP0CO), TABLE(TABLE_COP0CO), TABLE(TABLE_COP0CO), TABLE(TABLE_COP0CO), TABLE(TABLE_COP0CO), TABLE(TABLE_COP0CO), TABLE(TABLE_COP0CO),
	TABLE(TABLE_COP0CO), TABLE(TABLE_COP0CO), TABLE(TABLE_COP0CO), TABLE(TABLE_COP0CO), TABLE(TABLE_COP0CO), TABLE(TABLE_COP0CO), TABLE(TABLE_COP0CO), TABLE(TABLE_COP0CO),
};

/* we won't encounter these since we only do user mode emulation */
static const instruction_t cop0co_table[64] = { /* 010000 1.... ..... ..... ..... xxxxxx */
	INVALID,
	INSTR("tlbr", Generic, NULL, 0),
	INSTR("tlbwi", Generic, NULL, 0),
	INVALID,
	INVALID,
	INVALID,
	INSTR("tlbwr", Generic, NULL, 0),
	INVALID,
	/* 8 */
	INSTR("tlbp", Generic, NULL, 0),
	INVALID, INVALID, INVALID, INVALID, INVALID, INVALID, INVALID,
	INVALID_X_8,
	/* 24 */
	INSTR("eret", Generic, NULL, 0),
	INSTR("iack", Generic, NULL, 0),
	INVALID, INVALID, INVALID, INVALID, INVALID,
	INSTR("deret", Generic, NULL, 0),
	/* 32 */
	INSTR("wait", Generic, NULL, 0),
	INVALID, INVALID, INVALID, INVALID, INVALID, INVALID, INVALID,
	/* 40 */
	INVALID_X_8,
	INVALID_X_8,
	INVALID_X_8,
};

static const instruction_t cop1_table[32] = { /* 010001 xxxxx ..... ..... ........... */
	INSTR("mfc1", mxc1, Int_mxc1, IN_FS|OUT_RT|IS_FPU),
	INVALID,
	INSTR("cfc1", mxc1, Int_mxc1, IN_OTHER|IN_FPUFLAG|OUT_RT|IS_FPU),
	INVALID,
	INSTR("mtc1", mxc1, Int_mxc1, IN_RT|OUT_FS|IS_FPU),
	INVALID,
	INSTR("ctc1", mxc1, Int_mxc1, IN_RT|OUT_FPUFLAG|OUT_OTHER|IS_FPU),
	INVALID,
	/* 8 */
	TABLE(TABLE_COP1BC), INVALID, INVALID, INVALID, INVALID, INVALID, INVALID, INVALID,
	/* 16 */
	TABLE(TABLE_COP1S), INVALID, INVALID, INVALID,
	TABLE(TABLE_COP1W), INVALID, INVALID, INVALID,
	/* 24 */
	INVALID_X_8,
};

static const instruction_t cop1bc_table[32] = { /* 010001 01000 xxxxx ................ */
	INSTR("bc1f",  FPUBranch, Int_FPUBranch, IS_CONDBRANCH|IN_IMM16|IN_FPUFLAG|DELAYSLOT|CONDTYPE_FPUFALSE|IS_FPU),
	INSTR("bc1t",  FPUBranch, Int_FPUBranch, IS_CONDBRANCH|IN_IMM16|IN_FPUFLAG|DELAYSLOT|CONDTYPE_FPUTRUE|IS_FPU),
	INSTR("bc1fl", FPUBranch, Int_FPUBranch, IS_CONDBRANCH|IN_IMM16|IN_FPUFLAG|DELAYSLOT|LIKELY|CONDTYPE_FPUFALSE|IS_FPU),
	INSTR("bc1tl", FPUBranch, Int_FPUBranch, IS_CONDBRANCH|IN_IMM16|IN_FPUFLAG|DELAYSLOT|LIKELY|CONDTYPE_FPUTRUE|IS_FPU),
	INVALID, INVALID, INVALID, INVALID,
	/* 8 */
	INVALID_X_8,
	INVALID_X_8,
	INVALID_X_8,
};

static const instruction_t cop1s_table[64] = { /* 010001 10000 ..... ..... ..... xxxxxx */
	INSTR("add.s",  FPU3op, Int_FPU3op, OUT_FD|IN_FS|IN_FT|IS_FPU),
	INSTR("sub.s",  FPU3op, Int_FPU3op, OUT_FD|IN_FS|IN_FT|IS_FPU),
	INSTR("mul.s",  FPU3op, Int_FPU3op, OUT_FD|IN_FS|IN_FT|IS_FPU),
	INSTR_CYCLES("div.s",  FPU3op, Int_FPU3op, OUT_FD|IN_FS|IN_FT|IS_FPU, 29),
	INSTR("sqrt.s", FPU2op, Int_FPU2op, OUT_FD|IN_FS|IS_FPU),
	INSTR("abs.s",  FPU2op, Int_FPU2op, OUT_FD|IN_FS|IS_FPU),
	INSTR("mov.s",  FPU2op, Int_FPU2op, OUT_FD|IN_FS|IS_FPU),
	INSTR("neg.s",  FPU2op, Int_FPU2op, OUT_FD|IN_FS|IS_FPU),
	/* 8 */
	INVALID, INVALID, INVALID, INVALID,
	INSTR("round.w.s",  FPU2op, Int_FPU2op, OUT_FD|IN_FS|IS_FPU),
	INSTR("trunc.w.s",  FPU2op, Int_FPU2op, OUT_FD|IN_FS|IS_FPU),
	INSTR("ceil.w.s",   FPU2op, Int_FPU2op, OUT_FD|IN_FS|IS_FPU),
	INSTR("floor.w.s",  FPU2op, Int_FPU2op, OUT_FD|IN_FS|IS_FPU),
	/* 16 */
	INVALID_X_8,
	/* 24 */
	INVALID_X_8,
	/* 32 */
	INVALID, INVALID, INVALID, INVALID,
	/* 36 */
	INSTR("cvt.w.s", FPU2op, Int_FPU2op, OUT_FD|IN_FS|IS_FPU),
	INVALID,
	INSTR("dis.int", Generic, Int_Interrupt, 0),
	INVALID,
	/* 40 */
	INVALID_X_8,
	/* 48 - 010001 10000 ..... ..... ..... 11xxxx */
	INSTR("c.f.s",   FPUComp, Int_FPUComp, OUT_FPUFLAG|IS_FPU),
	INSTR("c.un.s",  FPUComp, Int_FPUComp, IN_FS|IN_FT|OUT_FPUFLAG|IS_FPU),
	INSTR("c.eq.s",  FPUComp, Int_FPUComp, IN_FS|IN_FT|OUT_FPUFLAG|IS_FPU),
	INSTR("c.ueq.s", FPUComp, Int_FPUComp, IN_FS|IN_FT|OUT_FPUFLAG|IS_FPU),
	INSTR("c.olt.s", FPUComp, Int_FPUComp, IN_FS|IN_FT|OUT_FPUFLAG|IS_FPU),
	INSTR("c.ult.s", FPUComp, Int_FPUComp, IN_FS|IN_FT|OUT_FPUFLAG|IS_FPU),
	INSTR("c.ole.s", FPUComp, Int_FPUComp, IN_FS|IN_FT|OUT_FPUFLAG|IS_FPU),
	INSTR("c.ule.s", FPUComp, Int_FPUComp, IN_FS|IN_FT|OUT_FPUFLAG|IS_FPU),
	INSTR("c.sf.s",  FPUComp, Int_FPUComp, OUT_FPUFLAG|IS_FPU),
	INSTR("c.ngle.s",FPUComp, Int_FPUComp, IN_FS|IN_FT|OUT_FPUFLAG|IS_FPU),
	INSTR("c.seq.s", FPUComp, Int_FPUComp, IN_FS|IN_FT|OUT_FPUFLAG|IS_FPU),
	INSTR("c.ngl.s", FPUComp, Int_FPUComp, IN_FS|IN_FT|OUT_FPUFLAG|IS_FPU),
	INSTR("c.lt.s",  FPUComp, Int_FPUComp, IN_FS|IN_FT|OUT_FPUFLAG|IS_FPU),
	INSTR("c.nge.s", FPUComp, Int_FPUComp, IN_FS|IN_FT|OUT_FPUFLAG|IS_FPU),
	INSTR("c.le.s",  FPUComp, Int_FPUComp, IN_FS|IN_FT|OUT_FPUFLAG|IS_FPU),
	INSTR("c.ngt.s", FPUComp, Int_FPUComp, IN_FS|IN_FT|OUT_FPUFLAG|IS_FPU),
};

static const instruction_t cop1w_table[64] = { /* 010001 10100 ..... ..... ..... xxxxxx */
	INVALID_X_8,
	/* 8 */
	INVALID_X_8,
	/* 16 */
	INVALID_X_8,
	/* 24 */
	INVALID_X_8,
	/* 32 */
	INSTR("cvt.s.w", FPU2op, Int_FPU2op, OUT_FD|IN_FS|IS_FPU),
	INVALID, INVALID, INVALID,
	/* 36 */
	INVALID,
	INVALID,
	INVALID,
	INVALID,
	/* 40 */
	INVALID_X_8,
	/* 48 */
	INVALID_X_8,
	INVALID_X_8,
};

static const instruction_t vfpu0_table[8] = { /* 011000 xxx ....... . ....... . ....... */
	INSTR_CYCLES("vadd", VecDo3, Int_VecDo3, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX, 2),
	INSTR_CYCLES("vsub", VecDo3, Int_VecDo3, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX, 2),
	/* TODO: Disasm is wrong. */
	INSTR("vsbn", Generic, Int_Vsbn, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INVALID, INVALID, INVALID, INVALID,

	INSTR("vdiv", VecDo3, Int_VecDo3, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
};

static const instruction_t vfpu1_table[8] = { /* 011001 xxx ....... . ....... . ....... */
	INSTR("vmul", VecDo3, Int_VecDo3, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vdot", VDot, Int_VDot, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vscl", VScl, Int_VScl, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INVALID,
	INSTR("vhdp", VHdp, Int_VHdp, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vcrs", VCrs, Int_Vcrs, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vdet", VDet, Int_Vdet, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INVALID,
};

static const instruction_t vfpu3_table[8] = { /* 011011 xxx ....... . ....... . ....... */
	INSTR("vcmp", Vcmp, Int_Vcmp, IN_OTHER|OUT_VFPU_CC|IS_VFPU|OUT_EAT_PREFIX),
	INVALID,
	INSTR("vmin", VecDo3, Int_Vminmax, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vmax", VecDo3, Int_Vminmax, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INVALID,
	INSTR("vscmp", Generic, Int_Vscmp, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vsge", VecDo3, Int_Vsge, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vslt", VecDo3, Int_Vslt, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
};

static const instruction_t vfpu4_jump_table[32] = { /* 110100 xxxxx ..... . ....... . ....... */
	TABLE(TABLE_VFPU4),
	TABLE(TABLE_VFPU7),
	TABLE(TABLE_VFPU9),
	INSTR("vcst", Vcst, Int_Vcst, OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INVALID, INVALID, INVALID, INVALID,

	/* 8 */
	INVALID_X_8,

	/* 16 */
	INSTR("vf2in", Vf2i, Int_Vf2i, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vf2iz", Vf2i, Int_Vf2i, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vf2iu", Vf2i, Int_Vf2i, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vf2id", Vf2i, Int_Vf2i, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	/* 20 */
	INSTR("vi2f", Vi2f, Int_Vi2f, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vcmov", Vcmov, Int_Vcmov, IN_OTHER|IN_VFPU_CC|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INVALID,
	INVALID,
	/* 24 - 110100 11 ........ . ....... . ....... */
	INSTR("vwbn", Generic, Int_Vwbn, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vwbn", Generic, Int_Vwbn, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vwbn", Generic, Int_Vwbn, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vwbn", Generic, Int_Vwbn, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vwbn", Generic, Int_Vwbn, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vwbn", Generic, Int_Vwbn, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vwbn", Generic, Int_Vwbn, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vwbn", Generic, Int_Vwbn, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
};

static const instruction_t vfpu7_table[32] = { /* 110100 00001 xxxxx . ....... . ....... */
	INSTR("vrnds", Generic, Int_Vrnds, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vrndi", Generic, Int_VrndX, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vrndf1", Generic, Int_VrndX, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vrndf2", Generic, Int_VrndX, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),

	INVALID, INVALID, INVALID, INVALID,
	/* 8 */
	INVALID, INVALID, INVALID, INVALID,
	INVALID, INVALID, INVALID, INVALID,
	/* 16 */
	INVALID,
	INVALID,
	INSTR("vf2h", Generic, Int_Vf2h, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vh2f", Vh2f, Int_Vh2f, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),

	INVALID,
	INVALID,
	INSTR("vsbz", Generic, Int_Vsbz, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vlgb", Generic, Int_Vlgb, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	/* 24 */
	INSTR("vuc2ifs", Vx2i, Int_Vx2i, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX), /* Seen in BraveStory, initialization  110100 00001110000 000 0001 0000 0000 */
	INSTR("vc2i",  Vx2i, Int_Vx2i, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vus2i", Vx2i, Int_Vx2i, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vs2i",  Vx2i, Int_Vx2i, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),

	INSTR("vi2uc", Vi2x, Int_Vi2x, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vi2c",  Vi2x, Int_Vi2x, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vi2us", Vi2x, Int_Vi2x, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vi2s",  Vi2x, Int_Vi2x, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
};

/* 110100 00000 10100 0000000000000000
 * 110100 00000 10111 0000000000000000 */
static const instruction_t vfpu4_table[32] = { /* 110100 00000 xxxxx . ....... . ....... */
	INSTR("vmov", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vabs", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vneg", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vidt", VIdt, Int_Vidt, OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vsat0", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vsat1", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vzero", VVectorInit, Int_VVectorInit, OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vone",  VVectorInit, Int_VVectorInit, OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	/* 8 */
	INVALID_X_8,
	/* 16 */
	INSTR("vrcp", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vrsq", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vsin", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vcos", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vexp2", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vlog2", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vsqrt", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vasin", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	/* 24 */
	INSTR("vnrcp", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INVALID,
	INSTR("vnsin", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INVALID,
	INSTR("vrexp2", VV2Op, Int_VV2Op, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INVALID, INVALID, INVALID,
};

static const instruction_t vfpu5_table[8] = { /* 110111 xxx ....... ................ */
	INSTR("vpfxs", VPFX, Int_VPFX, IN_IMM16|OUT_OTHER|IS_VFPU),
	INSTR("vpfxs", VPFX, Int_VPFX, IN_IMM16|OUT_OTHER|IS_VFPU),
	INSTR("vpfxt", VPFX, Int_VPFX, IN_IMM16|OUT_OTHER|IS_VFPU),
	INSTR("vpfxt", VPFX, Int_VPFX, IN_IMM16|OUT_OTHER|IS_VFPU),
	INSTR("vpfxd", VPFX, Int_VPFX, IN_IMM16|OUT_OTHER|IS_VFPU),
	INSTR("vpfxd", VPFX, Int_VPFX, IN_IMM16|OUT_OTHER|IS_VFPU),
	INSTR("viim.s", Viim, Int_Viim, IN_IMM16|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vfim.s", Vfim, Int_Viim, IN_IMM16|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
};

static const instruction_t vfpu6_table[32] = { /* 111100 xxxxx ..... . ....... . ....... */
	/* 0 */
	INSTR("vmmul", Vmmul, Int_Vmmul, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vmmul", Vmmul, Int_Vmmul, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vmmul", Vmmul, Int_Vmmul, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vmmul", Vmmul, Int_Vmmul, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),

	INSTR("v(h)tfm2", Vtfm, Int_Vtfm, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("v(h)tfm2", Vtfm, Int_Vtfm, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("v(h)tfm2", Vtfm, Int_Vtfm, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("v(h)tfm2", Vtfm, Int_Vtfm, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	/* 8 */
	INSTR("v(h)tfm3", Vtfm, Int_Vtfm, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("v(h)tfm3", Vtfm, Int_Vtfm, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("v(h)tfm3", Vtfm, Int_Vtfm, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("v(h)tfm3", Vtfm, Int_Vtfm, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),

	INSTR("v(h)tfm4", Vtfm, Int_Vtfm, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("v(h)tfm4", Vtfm, Int_Vtfm, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("v(h)tfm4", Vtfm, Int_Vtfm, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("v(h)tfm4", Vtfm, Int_Vtfm, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	/* 16 */
	INSTR("vmscl", Vmscl, Int_Vmscl, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vmscl", Vmscl, Int_Vmscl, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vmscl", Vmscl, Int_Vmscl, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vmscl", Vmscl, Int_Vmscl, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),

	INSTR("vcrsp.t/vqmul.q", VCrossQuat, Int_CrossQuat, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vcrsp.t/vqmul.q", VCrossQuat, Int_CrossQuat, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vcrsp.t/vqmul.q", VCrossQuat, Int_CrossQuat, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vcrsp.t/vqmul.q", VCrossQuat, Int_CrossQuat, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	/* 24 */
	INVALID,
	INVALID,
	INVALID,
	INVALID,
	/* 28 */
	TABLE(TABLE_VFPUMATRIX1),
	INSTR("vrot", VRot, Int_Vrot, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INVALID,
	INVALID,
};

/* TODO: Should this only be when bit 20 is 0? */
static const instruction_t vfpumatrix_set1_table[16] = { /* 111100 11100 .xxxx . ....... . .......  (rm x is 16) */
	INSTR("vmmov", Vmmov, Int_Vmmov, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INVALID,
	INVALID,
	INSTR("vmidt", VMatrixInit, Int_VMatrixInit, OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),

	INVALID,
	INVALID,
	INSTR("vmzero", VMatrixInit, Int_VMatrixInit, OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vmone",  VMatrixInit, Int_VMatrixInit, OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),

	INVALID_X_8,
};

static const instruction_t vfpu9_table[32] = { /* 110100 00010 xxxxx . ....... . ....... */
	INSTR("vsrt1", Generic, Int_Vsrt1, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vsrt2", Generic, Int_Vsrt2, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vbfy1", Vbfy, Int_Vbfy, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vbfy2", Vbfy, Int_Vbfy, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	/* 4 */
	INSTR("vocp", Vocp, Int_Vocp, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX), /* one's complement */
	INSTR("vsocp", Generic, Int_Vsocp, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vfad", Vhoriz, Int_Vfad, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vavg", Vhoriz, Int_Vavg, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	/* 8 */
	INSTR("vsrt3", Generic, Int_Vsrt3, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vsrt4", Generic, Int_Vsrt4, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vsgn", Vsgn, Int_Vsgn, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INVALID,
	/* 12 */
	INVALID,
	INVALID,
	INVALID,
	INVALID,

	/* 16 */
	INSTR("vmfvc", Vmfvc, Int_Vmfvc, IN_OTHER|IN_VFPU_CC|OUT_OTHER|IS_VFPU),
	INSTR("vmtvc", Vmtvc, Int_Vmtvc, IN_OTHER|OUT_VFPU_CC|OUT_OTHER|IS_VFPU|OUT_VFPU_PREFIX),
	INVALID,
	INVALID,

	/* 20 */
	INVALID, INVALID, INVALID, INVALID,
	/* 24 */
	INVALID,
	INSTR("vt4444", ColorConv, Int_ColorConv, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vt5551", ColorConv, Int_ColorConv, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),
	INSTR("vt5650", ColorConv, Int_ColorConv, IN_OTHER|OUT_OTHER|IS_VFPU|OUT_EAT_PREFIX),

	/* 28 */
	INVALID, INVALID, INVALID, INVALID,
};

static const instruction_t allegrex0_table[32] = { /* 011111 ..... ..... ..... xxxxx 100000 - or ending with 011000? */
	INVALID,
	INVALID,
	INSTR("wsbh", Allegrex2, Int_Allegrex2, IN_RT|OUT_RD),
	INSTR("wsbw", Allegrex2, Int_Allegrex2, IN_RT|OUT_RD),
	INVALID, INVALID, INVALID, INVALID,
/* 8 */
	INVALID_X_8,
/* 16 */
	INSTR("seb", Allegrex, Int_Allegrex, IN_RT|OUT_RD),
	INVALID,
	INVALID,
	INVALID,
/* 20 */
	INSTR("bitrev", Allegrex, Int_Allegrex, IN_RT|OUT_RD),
	INVALID,
	INVALID,
	INVALID,
/* 24 */
	INSTR("seh", Allegrex, Int_Allegrex, IN_RT|OUT_RD),
	INVALID,
	INVALID,
	INVALID,
/* 28 */
	INVALID,
	INVALID,
	INVALID,
	INVALID,
};

static const instruction_t emu_table[4] = {
	INSTR("RUNBLOCK", RunBlock, Int_Emuhack, 0xFFFFFFFF),
	INSTR("RetKrnl", NONE, Int_Emuhack, 0),
	INSTR("CallRepl", ReplacementFunc, Int_Emuhack, 0),
	INVALID,
};

static const struct
{
	const instruction_t *table;
	int shift;
	u32 mask;
} tables[TABLE_COUNT] = {
	{ immediate_table, 26, 0x3F }, /* TABLE_IMME */
	{ special_table, 0, 0x3F }, /* TABLE_SPEC */
	{ special2_table, 0, 0x3F }, /* TABLE_SPE2 */
	{ special3_table, 0, 0x3F }, /* TABLE_SPE3 */
	{ reg_imm_table, 16, 0x1F }, /* TABLE_REG_I */
	{ cop0_table, 21, 0x1F }, /* TABLE_COP0 */
	{ cop0co_table, 0, 0x3F }, /* TABLE_COP0CO */
	{ cop1_table, 21, 0x1F }, /* TABLE_COP1 */
	{ cop1bc_table, 16, 0x1F }, /* TABLE_COP1BC */
	{ cop1s_table, 0, 0x3F }, /* TABLE_COP1S */
	{ cop1w_table, 0, 0x3F }, /* TABLE_COP1W */
	{ cop2_table, 21, 0x1F }, /* TABLE_COP2 */
	{ cop2bc2_table, 16, 0x03 }, /* TABLE_COP2BC2 */
	{ NULL, 0, 0x00 }, /* TABLE_COP2RESE */
	{ vfpu0_table, 23, 0x07 }, /* TABLE_VFPU0 */
	{ vfpu1_table, 23, 0x07 }, /* TABLE_VFPU1 */
	{ vfpu3_table, 23, 0x07 }, /* TABLE_VFPU3 */
	{ vfpu4_jump_table, 21, 0x1F }, /* TABLE_VFPU4JUMP */
	{ vfpu7_table, 16, 0x1F }, /* TABLE_VFPU7 */
	{ vfpu4_table, 16, 0x1F }, /* TABLE_VFPU4 */
	{ vfpu5_table, 23, 0x07 }, /* TABLE_VFPU5 */
	{ vfpu6_table, 21, 0x1F }, /* TABLE_VFPU6 */
	{ vfpumatrix_set1_table, 16, 0x0F }, /* TABLE_VFPUMATRIX1 */
	{ vfpu9_table, 16, 0x1F }, /* TABLE_VFPU9 */
	{ allegrex0_table, 6, 0x1F }, /* TABLE_ALLEGREX0 */
	{ emu_table, 24, 0x03 }, /* TABLE_EMU */
	{ NULL, 0, 0x00 }, /* TABLE_RESE */
};

/* NULL if there is no such instruction. */
static const instruction_t *find_instruction(u32 op)
{
	const instruction_t *instr = &immediate_table[op >> 26];

	while (instr->table >= 0)
		instr = &tables[instr->table].table[(op >> tables[instr->table].shift) & tables[instr->table].mask];
	return instr->table == INSTRUCTION ? instr : NULL;
}

u64 mips_op_flags(u32 op)
{
	const instruction_t *instr = find_instruction(op);

	return instr ? instr->flags : BAD_INSTRUCTION;
}

int mips_op_cycles(u32 op)
{
	const instruction_t *instr = find_instruction(op);

	return instr ? instr->cycles : 1;
}

int mips_op_compile(u32 op)
{
	const instruction_t *instr = find_instruction(op);

	return instr ? instr->compile : -1;
}

mips_op_function_t mips_op_function(u32 op)
{
	const instruction_t *instr = find_instruction(op);

	return instr ? instr->interpret : NULL;
}

static INLINE void interpret(MIPSState *mips, const instruction_t *instr, u32 op)
{
	if (instr && instr->interpret)
		instr->interpret(mips, op);
	else
		Core_ExecException(mips->pc, mips->pc, EXEC_EXCEPTION_ILLEGAL);
}

void mips_interpret(MIPSState *mips, u32 op)
{
	interpret(mips, find_instruction(op), op);
}

void mips_interpret_current(u32 op)
{
	mips_interpret(currentMIPS, op);
}

/* The reason we have to check for one that was already there is the delay slot hack in Int_Syscall. */
static INLINE void leave_delay_slot(MIPSState *mips, bool was_in_delay_slot)
{
	if (mips->inDelaySlot && was_in_delay_slot)
	{
		mips->pc          = mips->nextPC;
		mips->inDelaySlot = false;
	}
}

int mips_interpreter_step(MIPSState *mips)
{
	const bool was_in_delay_slot = mips->inDelaySlot;

	if (!IsValid4AlignedAddress(mips->pc))
	{
		Core_ExecException(mips->pc, mips->pc, EXEC_EXCEPTION_JUMP);
		return 0;
	}
	/* Same reason as in mips_interpreter_run */
	mips_rounding_apply(mips);
	mips_interpret(mips, mips_instruction_at(mips->pc, false));
	leave_delay_slot(mips, was_in_delay_slot);
	mips_rounding_restore();
	return 1;
}

/* The fast one: until the next event. When making changes, always make sure it's in sync with
 * run_until_ticks. */
static void run_until_event(MIPSState *mips)
{
	while (mips->downcount >= 0 && CORE_STATE() == CORE_RUNNING_CPU)
	{
		int cycles = 0;

		/* Don't stop in a delay slot! */
		do
		{
			const u32 pc                 = mips->pc;
			const bool was_in_delay_slot = mips->inDelaySlot;
			int count;

			if (!IsValid4AlignedAddress(pc))
			{
				Core_ExecException(pc, pc, EXEC_EXCEPTION_JUMP);
				return;
			}
			count = ExecInstruction(mips, ReadUnchecked_U32(pc));
			if (count < 0)
			{
				/* Not a recognized instruction (invalid encoding, or an unimplemented kernel-mode only
				 * instruction with no interpreter implementation, e.g. tge/tlt/teq/). */
				Core_ExecException(pc, pc, EXEC_EXCEPTION_ILLEGAL);
				return;
			}
			cycles += count;
			leave_delay_slot(mips, was_in_delay_slot);
		} while (mips->inDelaySlot);
		mips->downcount -= cycles;
	}
}

/* The same for a slice that ends within the downcount, so the ticks are looked at each time. */
static void run_until_ticks(MIPSState *mips, u64 ticks)
{
	while (mips->downcount >= 0 && CORE_STATE() == CORE_RUNNING_CPU)
	{
		/* Don't stop in a delay slot! */
		do
		{
			const bool was_in_delay_slot = mips->inDelaySlot;
			const instruction_t *instr;
			u32 op;

			if (!IsValid4AlignedAddress(mips->pc))
			{
				Core_ExecException(mips->pc, mips->pc, EXEC_EXCEPTION_JUMP);
				return;
			}
			op = ReadUnchecked_U32(mips->pc);
			/* Replacements and similar are processed here, intentionally. */
			instr = find_instruction(op);
			interpret(mips, instr, op);
			mips->downcount -= instr ? instr->cycles : 1;
			leave_delay_slot(mips, was_in_delay_slot);
		} while (mips->inDelaySlot);

		if (coretiming_ticks() > ticks)
			return;
	}
}

void mips_interpreter_run(MIPSState *mips, u64 ticks)
{
	while (CORE_STATE() == CORE_RUNNING_CPU)
	{
		coretiming_advance();

		/* The emulated instructions below do their float math with plain host float ops, so the
		 * host FPU has to be in the guest's rounding mode while they run - and back in the normal
		 * one whenever we're not running them, which is what the JITs do too. Calls out from
		 * inside the run loops (syscalls, replacement functions) restore it themselves. */
		mips_rounding_apply(mips);
		if (ticks - coretiming_ticks() <= (u64)(s64)mips->downcount)
			run_until_ticks(mips, ticks);
		else
			run_until_event(mips);
		mips_rounding_restore();

		if (coretiming_ticks() > ticks)
			return;
	}
}
