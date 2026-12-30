/* Copyright 2015 Dolphin Emulator Project
 * Licensed under GPLv2+
 * Refer to the license.txt file included. */

/* Writes the instructions of 64-bit ARM to code_ptr (CodeSpace.h). Those of one name with other operands have names
 * of their own:
 *   _S  the last operand is shifted            _R   the offset is a register
 *   _I  with a constant                        _TO  a branch to code that is there already
 *   _F  a register of the FPU, with the size   _FR  both
 *   _V  all elements, with their size          _E   all elements by one of another register
 * D0 as the destination of the last ones is 64 bits wide, Q0 is 128. */

#ifndef COMMON_ARM64EMITTER_H
#define COMMON_ARM64EMITTER_H

#include <stddef.h>
#include <boolean.h>
#include <retro_inline.h>
#include "Common/ArmCommon.h"
#include "Common/CodeSpace.h"
#include "Common/CommonTypes.h"

/* The number, with what kind it is above it: 0x20 is 64 bits, 0x40, 0x80 and 0xC0 are the parts of the FPU's. */
typedef int ARM64Reg;
enum
{
	W0 = 0, W1, W2, W3, W4, W5, W6, W7, W8, W9, W10, W11, W12, W13, W14, W15,
	W16, W17, W18, W19, W20, W21, W22, W23, W24, W25, W26, W27, W28, W29, W30,
	WSP,

	X0 = 0x20, X1, X2, X3, X4, X5, X6, X7, X8, X9, X10, X11, X12, X13, X14, X15,
	X16, X17, X18, X19, X20, X21, X22, X23, X24, X25, X26, X27, X28, X29, X30,
	SP,

	S0 = 0x40, S1, S2, S3, S4, S5, S6, S7, S8, S9, S10, S11, S12, S13, S14, S15,
	S16, S17, S18, S19, S20, S21, S22, S23, S24, S25, S26, S27, S28, S29, S30, S31,

	D0 = 0x80, D1, D2, D3, D4, D5, D6, D7, D8, D9, D10, D11, D12, D13, D14, D15,
	D16, D17, D18, D19, D20, D21, D22, D23, D24, D25, D26, D27, D28, D29, D30, D31,

	Q0 = 0xC0, Q1, Q2, Q3, Q4, Q5, Q6, Q7, Q8, Q9, Q10, Q11, Q12, Q13, Q14, Q15,
	Q16, Q17, Q18, Q19, Q20, Q21, Q22, Q23, Q24, Q25, Q26, Q27, Q28, Q29, Q30, Q31,

	WZR = WSP,
	ZR  = SP,
	FP  = X29,
	LR  = X30,

	INVALID_REG = -1
};

/* X19 to X28. X29 and X30 always are saved. */
#define ALL_CALLEE_SAVED    0x1FF80000
/* D8 to D15 */
#define ALL_CALLEE_SAVED_FP 0x0000FF00

typedef int ShiftType;
enum
{
	ST_LSL = 0,
	ST_LSR,
	ST_ASR,
	ST_ROR
};

typedef int IndexType;
enum
{
	INDEX_UNSIGNED = 0,
	INDEX_POST,
	INDEX_PRE,
	INDEX_SIGNED /* of pairs */
};

typedef int RoundingMode;
enum
{
	ROUND_M, /* to -inf */
	ROUND_N, /* to nearest, ties to even */
	ROUND_P, /* to +inf */
	ROUND_Z  /* to zero */
};

/* As MRS and MSR have it */
typedef int SystemReg;
enum
{
	FIELD_NZCV = 0x1B4200,
	FIELD_FPCR = 0x1B4400
};

/* A branch whose target isn't known yet, for SetJumpTarget */
typedef struct FixupBranch
{
	const u8 *ptr;
	u32 op;
} FixupBranch;

static INLINE bool Is64Bit(ARM64Reg reg) { return (reg & 0x20) != 0; }
static INLINE ARM64Reg DecodeReg(ARM64Reg reg) { return reg & 0x1F; }
static INLINE ARM64Reg EncodeRegTo64(ARM64Reg reg) { return reg | 0x20; }
static INLINE ARM64Reg EncodeRegToDouble(ARM64Reg reg) { return (reg & ~0xC0) | 0x80; }
static INLINE ARM64Reg EncodeRegToQuad(ARM64Reg reg) { return reg | 0xC0; }

#ifdef __cplusplus
extern "C" {
#endif

/* Whether it fits into AND, ORR and EOR, and into ADD and SUB, and how. width: 32 or 64 */
bool IsImmLogical(u64 value, int width, u32 *n, u32 *imm_s, u32 *imm_r);
bool IsImmArithmetic(u64 input, u32 *val, bool *shift);

/* Up to there with breakpoints, or with instructions that do nothing. The result is where it is then. */
const u8 *AlignCode16(void);
const u8 *AlignCodePage(void);
const u8 *NopAlignCode16(void);
/* The CPU has to see code that was written before it runs that. */
void FlushIcacheSection(const u8 *start, const u8 *end);

FixupBranch B(void);
FixupBranch B_CC(CCFlags cond);
FixupBranch CBZ(ARM64Reg Rt);
FixupBranch CBNZ(ARM64Reg Rt);
FixupBranch TBZ(ARM64Reg Rt, int bit);
FixupBranch TBNZ(ARM64Reg Rt, int bit);
/* It goes here. */
void SetJumpTarget(FixupBranch branch);

void B_TO(const void *ptr);
void B_CC_TO(CCFlags cond, const void *ptr);
void BR(ARM64Reg Rn);
void BLR(ARM64Reg Rn);
void RET(void);
/* scratchreg is used if it's too far away. */
void QuickCallFunction(ARM64Reg scratchreg, const void *func);

void MRS(ARM64Reg Rt, SystemReg reg);
void MSR(SystemReg reg, ARM64Reg Rt);

void ADD(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void SUB(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void SUBS(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void CMP(ARM64Reg Rn, ARM64Reg Rm);
/* As IsImmArithmetic has it */
void CMP_I(ARM64Reg Rn, u32 imm, bool shift);
void CMN_I(ARM64Reg Rn, u32 imm, bool shift);
void NEG(ARM64Reg Rd, ARM64Reg Rs);

void AND(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void ORR(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void ORR_S(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ShiftType type, int shift);
void ORN_S(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ShiftType type, int shift);
void EOR(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void TST(ARM64Reg Rn, ARM64Reg Rm);
void MOV(ARM64Reg Rd, ARM64Reg Rm);
void MOV_S(ARM64Reg Rd, ARM64Reg Rm, ShiftType type, int shift);
void MVN(ARM64Reg Rd, ARM64Reg Rm);

void CSEL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, CCFlags cond);
void CSINC(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, CCFlags cond);
void CSET(ARM64Reg Rd, CCFlags cond);

void RBIT(ARM64Reg Rd, ARM64Reg Rn);
void REV16(ARM64Reg Rd, ARM64Reg Rn);
void REV32(ARM64Reg Rd, ARM64Reg Rn);
void CLZ(ARM64Reg Rd, ARM64Reg Rn);

void UDIV(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void SDIV(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void LSLV(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void LSRV(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void ASRV(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void RORV(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);

/* Ra - Rn * Rm. The accumulator is last. */
void MSUB(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra);
void SMADDL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra);
void SMSUBL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra);
void SMULL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void UMADDL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra);
void UMSUBL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra);
void UMULL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);

void LSL(ARM64Reg Rd, ARM64Reg Rm, int shift);
void LSR(ARM64Reg Rd, ARM64Reg Rm, int shift);
void BFI(ARM64Reg Rd, ARM64Reg Rn, int lsb, int width);
void UBFX(ARM64Reg Rd, ARM64Reg Rn, int lsb, int width);
void SXTB(ARM64Reg Rd, ARM64Reg Rn);
void SXTH(ARM64Reg Rd, ARM64Reg Rn);

/* shift: 0, 16, 32 or 48 */
void MOVK(ARM64Reg Rd, u32 imm, int shift);
void MOVI2R(ARM64Reg Rd, u64 imm);
void MOVP2R(ARM64Reg Rd, const void *ptr);

/* With any constant. scratch is for those that don't fit into the instruction, INVALID_REG if this one does. */
void ANDI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm, ARM64Reg scratch);
void ORRI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm, ARM64Reg scratch);
void TSTI2R(ARM64Reg Rn, u64 imm, ARM64Reg scratch);
void ADDI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm, ARM64Reg scratch);
void SUBI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm, ARM64Reg scratch);
void SUBSI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm, ARM64Reg scratch);
void CMPI2R(ARM64Reg Rn, u64 imm, ARM64Reg scratch);
/* These write nothing and return false if it doesn't fit. */
bool TryANDI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm);
bool TryORRI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm);
bool TryEORI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm);
bool TryADDI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm);
bool TrySUBI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm);
bool TryCMPI2R(ARM64Reg Rn, u64 imm);

/* imm in bytes, INDEX_UNSIGNED takes multiples of the size */
void LDR(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm);
void LDRB(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm);
void LDRH(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm);
void LDRSB(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm);
void LDRSH(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm);
void STR(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm);
void STRB(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm);
void STRH(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm);
void LDUR(ARM64Reg Rt, ARM64Reg Rn, int imm);
void LDURH(ARM64Reg Rt, ARM64Reg Rn, int imm);
/* scaled: Rm times the size */
void LDR_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm, bool scaled);
void LDRB_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm);
void LDRH_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm);
void LDRSB_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm);
void LDRSH_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm);
void STR_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm);
void STRB_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm);
void STRH_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm);
void LDP(IndexType type, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn, int imm);
void STP(IndexType type, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn, int imm);

/* X29, X30 and those of the masks, on the stack */
void ABI_PushRegisters(u32 gprs, u32 fprs);
void ABI_PopRegisters(u32 gprs, u32 fprs);

/* The FPU. Sizes are in bits, 8 to 128. */
void LDR_F(int size, IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm);
void STR_F(int size, IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm);
void LDUR_F(int size, ARM64Reg Rt, ARM64Reg Rn, int imm);
void STUR_F(int size, ARM64Reg Rt, ARM64Reg Rn, int imm);
void LDR_FR(int size, ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm);
void STR_FR(int size, ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm);
void LDP_F(int size, IndexType type, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn, int imm);
void STP_F(int size, IndexType type, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn, int imm);
/* count registers one after the other, and Rn is behind them then. */
void LD1(int size, int count, ARM64Reg Rt, ARM64Reg Rn);
void ST1(int size, int count, ARM64Reg Rt, ARM64Reg Rn);

/* One float, or its bits between W0 and S0 */
void FMOV(ARM64Reg Rd, ARM64Reg Rn);
void FABS(ARM64Reg Rd, ARM64Reg Rn);
void FNEG(ARM64Reg Rd, ARM64Reg Rn);
void FSQRT(ARM64Reg Rd, ARM64Reg Rn);
void FADD(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void FSUB(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void FMUL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void FNMUL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void FDIV(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void FMAX(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void FMIN(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
/* Ra + Rn * Rm and Ra - Rn * Rm. The accumulator is last. */
void FMADD(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra);
void FMSUB(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra);
void FCMP(ARM64Reg Rn, ARM64Reg Rm);
void FCMP_0(ARM64Reg Rn);
void FCSEL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, CCFlags cond);
/* To and from integers that are in the FPU's registers too. scale is how many bits are behind the point. */
void SCVTF(ARM64Reg Rd, ARM64Reg Rn);
void FCVTS(ARM64Reg Rd, ARM64Reg Rn, RoundingMode round);
void FCVTZS_I(ARM64Reg Rd, ARM64Reg Rn, int scale);
/* If it fits into the instruction. 0 doesn't. */
bool TryMOVI2F(ARM64Reg Rd, float value);
/* scratch: a W register */
void MOVI2F(ARM64Reg Rd, float value, ARM64Reg scratch, bool negate);

/* Vectors */
void MOV_V(ARM64Reg Rd, ARM64Reg Rn);
void AND_V(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void ORR_V(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void EOR_V(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void FNEG_V(int size, ARM64Reg Rd, ARM64Reg Rn);
void FADD_V(int size, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void FMUL_V(int size, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void FMLA_V(int size, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void FMAXNM_V(int size, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void FMINNM_V(int size, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void FCMEQ_V(int size, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void SMAX_V(int size, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
/* Of 32 bits, by element index of Rm */
void FMUL_E(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, int index);
void FMLA_E(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, int index);
/* scale: as above, 0 for whole numbers */
void SCVTF_V(int size, ARM64Reg Rd, ARM64Reg Rn, int scale);
void UCVTF_V(int size, ARM64Reg Rd, ARM64Reg Rn, int scale);
void FCVTZU_V(int size, ARM64Reg Rd, ARM64Reg Rn);
void SHL_V(int size, ARM64Reg Rd, ARM64Reg Rn, int shift);
void USHR_V(int size, ARM64Reg Rd, ARM64Reg Rn, int shift);
/* To elements of twice the size, from half as many bits */
void SXTL(int src_size, ARM64Reg Rd, ARM64Reg Rn);
void UXTL(int src_size, ARM64Reg Rd, ARM64Reg Rn);
/* And back, the second one with saturation */
void XTN(int dest_size, ARM64Reg Rd, ARM64Reg Rn);
void UQXTN(int dest_size, ARM64Reg Rd, ARM64Reg Rn);
void SHRN(int dest_size, ARM64Reg Rd, ARM64Reg Rn, int shift);
/* From byte index on of Rn with Rm behind it */
void EXT(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, int index);
void INS(int size, ARM64Reg Rd, int index1, ARM64Reg Rn, int index2);
void UMOV(int size, ARM64Reg Rd, ARM64Reg Rn, int index);
/* From a W register */
void DUP(int size, ARM64Reg Rd, ARM64Reg Rn);
/* imm8 << shift, of 32 bits, and its bits the other way round */
void MOVI(ARM64Reg Rd, u32 imm8, int shift);
void MVNI(ARM64Reg Rd, u32 imm8, int shift);

#ifdef __cplusplus
}
#endif

#endif
