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

/* The IR's instructions: X(name, what it is printed as, types of dest, src1 and src2, IRFLAG_*). To be included more
 * than once, with X defined.
 *
 *  _ = ignore
 *  G = GPR register
 *  C = the 32-bit constant
 *  c = 8 bits of the constant
 *  I = immediate value from instruction
 *  F = FPR register, single
 *  V = FPR register, Vec4. Reg number always divisible by 4.
 *  2 = FPR register, Vec2 (uncommon)
 *  v = VEC4_* constant, chosen by immediate
 *  s = Shuffle immediate (4 2-bit fields, choosing a xyzw shuffle)
 *  r = Replacement function (in constant field)
 *
 *  WARNING: The IR jits also use these letters for semantic information!
 *  So if you add new letters, don't forget to add them to IRNativeRegCacheBase::MappingFromInst.
 *
 * Those beginning with "Opt" are only for the interpreter. They aren't produced for the jits. */

	X(SetConst, "SetConst", "GC", 0)
	X(SetConstF, "SetConstF", "FC", 0)

	X(Mov, "Mov", "GG", 0)

	X(Add, "Add", "GGG", 0)
	X(Sub, "Sub", "GGG", 0)
	X(Neg, "Neg", "GG", 0)
	X(Not, "Not", "GG", 0)

	X(And, "And", "GGG", 0)
	X(Or, "Or", "GGG", 0)
	X(Xor, "Xor", "GGG", 0)

	X(AddConst, "AddConst", "GGC", 0)
	X(OptAddConst, "OptAddConst", "GC", 0)
	X(SubConst, "SubConst", "GGC", 0)

	X(AndConst, "AndConst", "GGC", 0)
	X(OrConst, "OrConst", "GGC", 0)
	X(XorConst, "XorConst", "GGC", 0)
	X(OptAndConst, "OptAndConst", "GC", 0)
	X(OptOrConst, "OptOrConst", "GC", 0)

	X(Shl, "Shl", "GGG", 0)
	X(Shr, "Shr", "GGG", 0)
	X(Sar, "Sar", "GGG", 0)
	X(Ror, "Ror", "GGG", 0)

	/* The shift is stored directly, not in the const table, so Imm instead of Const */
	X(ShlImm, "ShlImm", "GGI", 0)
	X(ShrImm, "ShrImm", "GGI", 0)
	X(SarImm, "SarImm", "GGI", 0)
	X(RorImm, "RorImm", "GGI", 0)

	X(Slt, "Slt", "GGG", 0)
	X(SltConst, "SltConst", "GGC", 0)
	X(SltU, "SltU", "GGG", 0)
	X(SltUConst, "SltUConst", "GGC", 0)

	X(Clz, "Clz", "GG", 0)

	/* Conditional moves */
	X(MovZ, "MovZ", "GGG", IRFLAG_SRC3DST)
	X(MovNZ, "MovNZ", "GGG", IRFLAG_SRC3DST)

	X(Max, "Max", "GGG", 0)
	X(Min, "Min", "GGG", 0)

	/* Byte swaps. All CPUs have native ones so worth keeping. The first swaps both the high and low byte pairs. */
	X(BSwap16, "BSwap16", "GG", 0)
	X(BSwap32, "BSwap32", "GG", 0)

	/* Weird Hi/Lo semantics preserved. Too annoying to do something more generic. */
	X(MtLo, "MtLo", "_G", 0)
	X(MtHi, "MtHi", "_G", 0)
	X(MfLo, "MfLo", "G", 0)
	X(MfHi, "MfHi", "G", 0)
	X(Mult, "Mult", "_GG", 0)
	X(MultU, "MultU", "_GG", 0)
	X(Madd, "Madd", "_GG", 0)
	X(MaddU, "MaddU", "_GG", 0)
	X(Msub, "Msub", "_GG", 0)
	X(MsubU, "MsubU", "_GG", 0)
	X(Div, "Div", "_GG", 0)
	X(DivU, "DivU", "_GG", 0)

	/* These take a constant from the pool as an offset.
	 * Loads from a constant address can be represented by using r0. */
	X(Load8, "Load8", "GGC", 0)
	X(Load8Ext, "Load8Ext", "GGC", 0)
	X(Load16, "Load16", "GGC", 0)
	X(Load16Ext, "Load16Ext", "GGC", 0)
	X(Load32, "Load32", "GGC", 0)
	X(Load32Left, "Load32Left", "GGC", IRFLAG_SRC3DST)
	X(Load32Right, "Load32Right", "GGC", IRFLAG_SRC3DST)
	X(Load32Linked, "Load32Linked", "GGC", 0)
	X(LoadFloat, "LoadFloat", "FGC", 0)
	X(LoadVec4, "LoadVec4", "VGC", 0)

	X(Store8, "Store8", "GGC", IRFLAG_SRC3)
	X(Store16, "Store16", "GGC", IRFLAG_SRC3)
	X(Store32, "Store32", "GGC", IRFLAG_SRC3)
	X(Store32Left, "Store32Left", "GGC", IRFLAG_SRC3)
	X(Store32Right, "Store32Right", "GGC", IRFLAG_SRC3)
	X(Store32Conditional, "Store32Conditional", "GGC", IRFLAG_SRC3DST)
	X(StoreFloat, "StoreFloat", "FGC", IRFLAG_SRC3)
	X(StoreVec4, "StoreVec4", "VGC", IRFLAG_SRC3)

	X(Ext8to32, "Ext8to32", "GG", 0)
	X(Ext16to32, "Ext16to32", "GG", 0)
	X(ReverseBits, "ReverseBits", "GG", 0)

	X(FAdd, "FAdd", "FFF", 0)
	X(FSub, "FSub", "FFF", 0)
	X(FMul, "FMul", "FFF", 0)
	X(FDiv, "FDiv", "FFF", 0)
	X(FMin, "FMin", "FFF", 0)
	X(FMax, "FMax", "FFF", 0)

	X(FMov, "FMov", "FF", 0)
	X(FSqrt, "FSqrt", "FF", 0)
	X(FNeg, "FNeg", "FF", 0)
	X(FAbs, "FAbs", "FF", 0)
	X(FSign, "FSign", "FF", 0)

	X(FRound, "FRound", "FF", 0)
	X(FTrunc, "FTrunc", "FF", 0)
	X(FCeil, "FCeil", "FF", 0)
	X(FFloor, "FFloor", "FF", 0)

	X(FCvtWS, "FCvtWS", "FF", 0)
	X(FCvtSW, "FCvtSW", "FF", 0)
	X(FCvtScaledWS, "FCvtScaledWS", "FFI", 0)
	X(FCvtScaledSW, "FCvtScaledSW", "FFI", 0)

	X(FMovFromGPR, "FMovFromGPR", "FG", 0)
	X(OptFCvtSWFromGPR, "OptFCvtSWFromGPR", "FG", 0)
	X(FMovToGPR, "FMovToGPR", "GF", 0)
	X(OptFMovToGPRShr8, "OptFMovToGPRShr8", "GF", 0)
	/* A conditional exit merged with the ExitToConst after it, which stays behind as the target
	 * to take otherwise (in its constant). */
	X(OptExitToConstIfEqElse, "OptExitIfEqElse", "CGG", IRFLAG_EXIT)
	X(OptExitToConstIfNeqElse, "OptExitIfNeqElse", "CGG", IRFLAG_EXIT)
	X(OptExitToConstIfGtZElse, "OptExitIfGtZElse", "CG", IRFLAG_EXIT)
	X(OptExitToConstIfGeZElse, "OptExitIfGeZElse", "CG", IRFLAG_EXIT)
	X(OptExitToConstIfLtZElse, "OptExitIfLtZElse", "CG", IRFLAG_EXIT)
	X(OptExitToConstIfLeZElse, "OptExitIfLeZElse", "CG", IRFLAG_EXIT)

	X(FSat0_1, "FSat(0 - 1)", "FF", 0)
	X(FSatMinus1_1, "FSat(-1 - 1)", "FF", 0)

	X(FpCondFromReg, "FpCondFromReg", "_G", 0)
	X(FpCondToReg, "FpCondToReg", "G", 0)
	X(FpCtrlFromReg, "FpCtrlFromReg", "_G", 0)
	X(FpCtrlToReg, "FpCtrlToReg", "G", 0)
	X(VfpuCtrlToReg, "VfpuCtrlToReg", "GT", 0)

	X(FCmp, "FCmp", "mFF", 0)

	X(FCmovVfpuCC, "FCmovVfpuCC", "FFI", IRFLAG_SRC3DST)
	X(FCmpVfpuBit, "FCmpVfpuBit", "IFF", 0)
	X(FCmpVfpuAggregate, "FCmpVfpuAggregate", "I", 0)

	/* Rounding Mode */
	X(RestoreRoundingMode, "RestoreRoundingMode", "", 0)
	X(ApplyRoundingMode, "ApplyRoundingMode", "", 0)
	X(UpdateRoundingMode, "UpdateRoundingMode", "", 0)

	X(SetCtrlVFPU, "SetCtrlVFPU", "TC", 0)
	X(SetCtrlVFPUReg, "SetCtrlVFPUReg", "TG", 0)
	X(SetCtrlVFPUFReg, "SetCtrlVFPUFReg", "TF", 0)

	/* 4-wide instructions to assist SIMD.
	 * Can of course add a pass to break them up if a target does not
	 * support SIMD. */
	X(Vec4Init, "Vec4Init", "Vv", 0)
	X(Vec4Shuffle, "Vec4Shuffle", "VVs", 0)
	X(Vec4Blend, "Vec4Blend", "VVVc", 0)
	X(Vec4Mov, "Vec4Mov", "VV", 0)
	X(Vec4Add, "Vec4Add", "VVV", 0)
	X(Vec4Sub, "Vec4Sub", "VVV", 0)
	X(Vec4Mul, "Vec4Mul", "VVV", 0)
	X(Vec4Div, "Vec4Div", "VVV", 0)
	X(Vec4Scale, "Vec4Scale", "VVF", 0)
	X(Vec4Dot, "Vec4Dot", "FVV", 0)
	X(Vec4Neg, "Vec4Neg", "VV", 0)
	X(Vec4Abs, "Vec4Abs", "VV", 0)

	/* vx2i. The result of the first is shifted down by 1, hence 31. */
	X(Vec2Unpack16To31, "Vec2Unpack16To31", "2F", 0)
	X(Vec2Unpack16To32, "Vec2Unpack16To32", "2F", 0)
	X(Vec4Unpack8To32, "Vec4Unpack8To32", "VF", 0)
	/* Bizarro vuc2i behaviour, in an instruction. Split? */
	X(Vec4DuplicateUpperBitsAndShift1, "Vec4DuplicateUpperBitsAndShift1", "VV", 0)
	/* vi2x. The 31 ones take bits 30 and down, after clamping negative lanes to zero (vi2uc, vi2us). */
	X(Vec4Pack31To8, "Vec4Pack31To8", "FV", 0)
	X(Vec4Pack32To8, "Vec4Pack32To8", "FV", 0)
	X(Vec2Pack31To16, "Vec2Pack31To16", "F2", 0)
	X(Vec2Pack32To16, "Vec2Pack32To16", "F2", 0)

	/* Slow special functions. Used on singles. */
	X(FSin, "FSin", "FF", 0)
	X(FCos, "FCos", "FF", 0)
	/* vrsq, bit-exact with the PSP */
	X(FRSqrt, "FRSqrt", "FF", 0)
	/* vrcp, bit-exact with the PSP */
	X(FRecip, "FRecip", "FF", 0)
	X(FAsin, "FAsin", "FF", 0)
	/* vsqrt, bit-exact with the PSP (FSqrt is the FPU's IEEE sqrt.s) */
	X(FVSqrt, "FVSqrt", "FF", 0)
	/* vexp2, bit-exact with the PSP */
	X(FExp2, "FExp2", "FF", 0)
	/* vlog2, bit-exact with the PSP */
	X(FLog2, "FLog2", "FF", 0)
	/* vh2f of the lower (src2 = 0) or upper (src2 = 1) half of src1 */
	X(FHalfToFloat, "FHalfToFloat", "FFI", 0)
	/* dest = sin(src1), dest + 1 = cos(src1), from one argument reduction */
	X(FSinCos, "FSinCos", "2F", 0)

	/* Fake/System instructions */
	X(Interpret, "Interpret", "_C", IRFLAG_BARRIER)

	/* Emit this before you exit. Semantic is to set the downcount
	 * that will be used at the actual exit. */
	X(Downcount, "Downcount", "_C", 0)

	/* End-of-basic-block. Where to is the constant, or in src1; what is compared is src1 with src2 or zero. */
	X(ExitToConst, "Exit", "C", IRFLAG_EXIT)
	X(ExitToReg, "ExitToReg", "_G", IRFLAG_EXIT)
	X(ExitToConstIfEq, "ExitIfEq", "CGG", IRFLAG_EXIT)
	X(ExitToConstIfNeq, "ExitIfNeq", "CGG", IRFLAG_EXIT)
	X(ExitToConstIfGtZ, "ExitIfGtZ", "CG", IRFLAG_EXIT)
	X(ExitToConstIfGeZ, "ExitIfGeZ", "CG", IRFLAG_EXIT)
	X(ExitToConstIfLtZ, "ExitIfLtZ", "CG", IRFLAG_EXIT)
	X(ExitToConstIfLeZ, "ExitIfLeZ", "CG", IRFLAG_EXIT)

	/* Used after a syscall to give us a way to do things before returning. */
	X(ExitToPC, "ExitToPC", "", IRFLAG_EXIT)

	/* Needs the syscall instruction work in the constant. */
	X(Syscall, "Syscall", "_C", IRFLAG_EXIT)
	/* Used when the syscall is not resolved at compile time. PC in the constant. */
	X(SyscallUnresolved, "SyscallUnresolved", "C", IRFLAG_EXIT)
	/* hack to make syscall returns work */
	X(SetPC, "SetPC", "_G", 0)
	/* hack to make replacement know PC */
	X(SetPCConst, "SetPC", "_C", 0)
	X(CallReplacement, "CallRepl", "Gr", IRFLAG_BARRIER)
	X(Break, "Break", "", IRFLAG_EXIT)

	X(ValidateAddress8, "ValidAddr8", "_GC", IRFLAG_BARRIER)
	X(ValidateAddress16, "ValidAddr16", "_GC", IRFLAG_BARRIER)
	X(ValidateAddress32, "ValidAddr32", "_GC", IRFLAG_BARRIER)
	X(ValidateAddress128, "ValidAddr128", "_GC", IRFLAG_BARRIER)

	X(Nop, "Nop", "", 0)
	X(Bad, "Bad", "", 0)
