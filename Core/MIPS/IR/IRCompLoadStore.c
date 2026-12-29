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

#include <retro_posix_source.h>

#include "Core/MIPS/IR/IRFrontend.h"

void ir_comp_ITypeMem(void *jit, u32 op)
{
	int offset = _IMM16;
	int rt = _RT;
	int rs = _RS;
	int o = op >> 26;

	if (ir_js.kernelMode)
	{
		/* Send all memory accesses to the interpreter in kernel mode.
		 * TODO: Do something faster - but it hardly matters, currently this is VSH-only. */
		DISABLE;
	}

	if (((op >> 29) & 1) == 0 && rt == MIPS_REG_ZERO)
	{
		/* Don't load anything into $zr */
		return;
	}

	switch (o)
	{
		/* Load */
	case 35:
		ir_emit(IROP_Load32, rt, rs, 0, offset);
		break;
	case 37:
		ir_emit(IROP_Load16, rt, rs, 0, offset);
		break;
	case 33:
		ir_emit(IROP_Load16Ext, rt, rs, 0, offset);
		break;
	case 36:
		ir_emit(IROP_Load8, rt, rs, 0, offset);
		break;
	case 32:
		ir_emit(IROP_Load8Ext, rt, rs, 0, offset);
		break;
		/* Store */
	case 43:
		ir_emit(IROP_Store32, rt, rs, 0, offset);
		break;
	case 41:
		ir_emit(IROP_Store16, rt, rs, 0, offset);
		break;
	case 40:
		ir_emit(IROP_Store8, rt, rs, 0, offset);
		break;

	case 34: /* lwl */
		ir_emit(IROP_Load32Left, rt, rs, 0, offset);
		break;
	case 38: /* lwr */
		ir_emit(IROP_Load32Right, rt, rs, 0, offset);
		break;
	case 42: /* swl */
		ir_emit(IROP_Store32Left, rt, rs, 0, offset);
		break;
	case 46: /* swr */
		ir_emit(IROP_Store32Right, rt, rs, 0, offset);
		break;

	default:
		INVALIDOP;
	}
}

void ir_comp_StoreSync(void *jit, u32 op)
{
	int offset = _IMM16;
	int rt = _RT;
	int rs = _RS;

	/* Note: still does something even if loading to zero. */

	if (ir_js.kernelMode)
	{
		/* Send all memory accesses to the interpreter in kernel mode.
		 * TODO: Do something faster - but it hardly matters, currently this is VSH-only. */
		DISABLE;
	}

	switch (op >> 26)
	{
	case 48: /* ll */
		ir_emit(IROP_Load32Linked, rt, rs, 0, offset);
		break;

	case 56: /* sc */
		ir_emit(IROP_Store32Conditional, rt, rs, 0, offset);
		break;

	default:
		INVALIDOP;
	}
}

void ir_comp_Cache(void *jit, u32 op)
{
	int func = (op >> 16) & 0x1F;

	/* See Int_Cache for the definitions. */
	switch (func)
	{
	case 24: break;
	case 25: break;
	case 27: break;
	case 30: break;
	default:
		/* Fall back to the interpreter. */
		DISABLE;
	}
}
