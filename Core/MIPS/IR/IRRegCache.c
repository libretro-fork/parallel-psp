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

#include <retro_posix_source.h>

#include "ppsspp_config.h"

#if PPSSPP_ARCH(RISCV64) || PPSSPP_ARCH(LOONGARCH64)

#include <string.h>

#include "Common/LogC.h"
#include "Core/MIPS/IR/IRAnalysis.h"
#include "Core/MIPS/IR/IRNative.h"
#include "Core/MIPS/IR/IRRegCache.h"

ir_regs_t ir_regs;

/* What they are at the start of a block */
static ir_reg_t first_ir[NUM_IR_REGS];
static native_reg_t first_native[NUM_NATIVE_REGS];

static void set_native_value(int reg, u32 value);

/* ---- Kinds of registers ---- */

static bool is_temp(int ir)
{
	return (ir >= IRTEMP_0 && ir <= IRTEMP_LR_SHIFT) || (ir >= 32 + IRVTEMP_PFX_S && ir < 32 + IRVTEMP_0 + 4);
}

static bool in_general_reg(int loc)
{
	return loc == LOC_REG || loc == LOC_REG_AS_PTR || loc == LOC_REG_IMM;
}

int regs_offset(IRReg reg)
{
	return reg * 4;
}

/* How many IR regs are in it */
static int count_lanes(int reg)
{
	const int first = ir_regs.native[reg].ir;
	int lanes = 0;

	while (first + lanes < IRREG_INVALID && ir_regs.ir[first + lanes].native == reg)
		lanes++;
	return lanes;
}

/* ---- Start ---- */

void regs_init(bool simd, bool pointerify)
{
	int i;

	ir_regs.simd       = simd;
	ir_regs.pointerify = pointerify;

	memset(first_ir, 0, sizeof(first_ir));
	memset(first_native, 0, sizeof(first_native));
	for (i = 0; i < NUM_IR_REGS; i++)
	{
		first_ir[i].native    = -1;
		first_ir[i].lane      = -1;
		first_ir[i].locked_at = -1;
	}
	for (i = 0; i < NUM_NATIVE_REGS; i++)
	{
		first_native[i].ir        = IRREG_INVALID;
		first_native[i].locked_at = -1;
	}

	/* Both have one that is always zero. */
	first_native[R_ZERO].ir           = MIPS_REG_ZERO;
	first_native[R_ZERO].normalized   = true;
	first_ir[MIPS_REG_ZERO].loc       = LOC_REG_IMM;
	first_ir[MIPS_REG_ZERO].native    = R_ZERO;
	first_ir[MIPS_REG_ZERO].is_static = true;

	for (i = 0; i < native_num_statics; i++)
	{
		const static_reg_t *reg = &native_statics[i];

		first_native[reg->native].ir           = reg->ir;
		first_native[reg->native].pointerified = i == 0 && pointerify;
		first_ir[reg->ir].loc                  = LOC_REG;
		first_ir[reg->ir].native               = reg->native;
		first_ir[reg->ir].is_static            = true;
	}
}

void regs_start(const IRBlock *block)
{
	memcpy(ir_regs.native, first_native, sizeof(first_native));
	memcpy(ir_regs.ir, first_ir, sizeof(first_ir));
	ir_regs.block = block;
	ir_regs.insts = ir_block_instructions(block);
	ir_regs.index = 0;
}

void regs_write_load_statics(void)
{
	int i;

	for (i = 0; i < native_num_statics; i++)
	{
		const static_reg_t *reg = &native_statics[i];

		if (i == 0 && ir_regs.pointerify)
		{
			LWU(reg->native, CTXREG, regs_offset(reg->ir));
			ADD(reg->native, reg->native, MEMBASEREG);
		}
		else
			LW(reg->native, CTXREG, regs_offset(reg->ir));
	}
}

void regs_write_save_statics(void)
{
	int i;

	for (i = 0; i < native_num_statics; i++)
		SW(native_statics[i].native, CTXREG, regs_offset(native_statics[i].ir));
}

/* ---- Questions ---- */

static bool is_gpr_mapped(IRReg reg)
{
	return ir_regs.ir[reg].loc == LOC_REG || ir_regs.ir[reg].loc == LOC_REG_IMM;
}

bool regs_is_fpr_mapped(IRReg reg)
{
	return ir_regs.ir[reg + 32].loc == LOC_FREG;
}

int regs_fpr_lanes(IRReg reg)
{
	const ir_reg_t *first = &ir_regs.ir[reg + 32];
	int lanes = 1;

	if (!regs_is_fpr_mapped(reg))
		return 0;
	if (first->lane == -1)
		return 1;
	first -= first->lane;
	while (lanes < 4 && first[lanes].native == first->native && first[lanes].loc == first->loc && first[lanes].lane == lanes)
		lanes++;
	return lanes;
}

int regs_fpr_lane(IRReg reg)
{
	if (!regs_is_fpr_mapped(reg))
		return -1;
	return ir_regs.ir[reg + 32].lane == -1 ? 0 : ir_regs.ir[reg + 32].lane;
}

bool regs_is_pointer(IRReg reg)
{
	const ir_reg_t *ir = &ir_regs.ir[reg];

	return ir->loc == LOC_REG_AS_PTR || (ir->loc == LOC_REG && ir_regs.native[ir->native].pointerified);
}

bool regs_is_imm(IRReg reg)
{
	return reg == MIPS_REG_ZERO || ir_regs.ir[reg].loc == LOC_IMM || ir_regs.ir[reg].loc == LOC_REG_IMM;
}

u32 regs_get_imm(IRReg reg)
{
	return reg == MIPS_REG_ZERO ? 0 : ir_regs.ir[reg].imm;
}

bool regs_is_normalized(IRReg reg)
{
	return is_gpr_mapped(reg) && ir_regs.native[ir_regs.ir[reg].native].normalized;
}

int regs_R(IRReg reg)
{
	if (is_gpr_mapped(reg))
		return ir_regs.ir[reg].native;
	ERROR_LOG(LOG_JIT, "Reg %i is not in a native one", reg);
	return INVALID_REG;
}

int regs_RPtr(IRReg reg)
{
	if (ir_regs.ir[reg].loc == LOC_REG_AS_PTR || (is_gpr_mapped(reg) && ir_regs.native[ir_regs.ir[reg].native].pointerified))
		return ir_regs.ir[reg].native;
	ERROR_LOG(LOG_JIT, "Reg %i is not in a native one as a pointer", reg);
	return INVALID_REG;
}

int regs_F(IRReg reg)
{
	if (regs_is_fpr_mapped(reg))
		return ir_regs.ir[reg + 32].native;
	ERROR_LOG(LOG_JIT, "Floating-point reg %i is not in a native one", reg);
	return INVALID_REG;
}

/* ---- Locks ---- */

static void lock_at(int ir, int index)
{
	if (!ir_regs.ir[ir].is_static)
		ir_regs.ir[ir].locked_at = index;
}

void regs_lock_gpr(IRReg r1, IRReg r2, IRReg r3)
{
	lock_at(r1, ir_regs.index);
	if (r2 != IRREG_INVALID)
		lock_at(r2, ir_regs.index);
	if (r3 != IRREG_INVALID)
		lock_at(r3, ir_regs.index);
}

static void lock_fprs_at(IRReg r1, IRReg r2, IRReg r3, IRReg r4, int index)
{
	lock_at(r1 + 32, index);
	if (r2 != IRREG_INVALID)
		lock_at(r2 + 32, index);
	if (r3 != IRREG_INVALID)
		lock_at(r3 + 32, index);
	if (r4 != IRREG_INVALID)
		lock_at(r4 + 32, index);
}

void regs_lock_fpr(IRReg r1, IRReg r2, IRReg r3, IRReg r4)
{
	lock_fprs_at(r1, r2, r3, r4, ir_regs.index);
}

void regs_unlock_fpr(IRReg r1, IRReg r2, IRReg r3, IRReg r4)
{
	lock_fprs_at(r1, r2, r3, r4, -1);
}

/* ---- What comes later in the block ---- */

static void look_ahead(IRSituation *info, int from)
{
	info->lookaheadCount  = 30;
	info->currentIndex    = from;
	info->instructions    = ir_regs.insts;
	info->numInstructions = (int)ir_regs.block->numIRInstructions;
}

static IRUsage next_usage(const IRSituation *info, reg_loc_t loc, int ir)
{
	return loc == LOC_REG ? ir_next_gpr_usage(ir, info) : ir_next_fpr_usage(ir - 32, info);
}

bool regs_is_read(reg_loc_t loc, IRReg reg)
{
	IRSituation info;

	look_ahead(&info, ir_regs.index + 1);
	return next_usage(&info, loc, reg) == IR_USAGE_READ;
}

/* ---- Native regs ---- */

int native_find_free(reg_loc_t loc)
{
	int count, i;
	const s8 *order = native_order(loc, &count);

	for (i = 0; i < count; i++)
	{
		const native_reg_t *native = &ir_regs.native[order[i]];

		if (native->ir == IRREG_INVALID && native->locked_at < ir_regs.index)
			return order[i];
	}
	return -1;
}

/* clobbered is set if no one needs what it has. */
static int find_best_to_spill(reg_loc_t loc, bool unused_only, bool *clobbered)
{
	IRSituation info;
	int count, i;
	const s8 *order = native_order(loc, &count);

	look_ahead(&info, ir_regs.index);
	*clobbered = false;
	for (i = 0; i < count; i++)
	{
		const int reg = order[i];
		const native_reg_t *native = &ir_regs.native[reg];
		const int first = native->ir;
		IRUsage usage;

		if ((first != IRREG_INVALID && ir_regs.ir[first].locked_at >= ir_regs.index) || native->locked_at >= ir_regs.index)
			continue;

		usage = next_usage(&info, loc, first);
		if (usage == IR_USAGE_CLOBBERED)
		{
			const int lanes = count_lanes(reg);
			int lane = 1;

			/* All that it has have to be. */
			while (lane < lanes && next_usage(&info, loc, first + lane) == IR_USAGE_CLOBBERED)
				lane++;
			if (lane >= lanes)
			{
				*clobbered = true;
				return reg;
			}
		}
		if (!unused_only || usage == IR_USAGE_UNUSED)
		{
			*clobbered = first == MIPS_REG_ZERO;
			return reg;
		}
	}
	return -1;
}

static int allocate(reg_loc_t loc)
{
	int reg = native_find_free(loc);
	bool clobbered;

	if (reg != -1)
		return reg;

	reg = find_best_to_spill(loc, true, &clobbered);
	if (reg == -1)
		reg = find_best_to_spill(loc, false, &clobbered);
	if (reg == -1)
	{
		ERROR_LOG(LOG_JIT, "No register can be spilled in the block at %08x, instruction %d", ir_regs.block->origAddr, ir_regs.index);
		return -1;
	}
	if (clobbered)
		native_discard(reg);
	else
		native_flush(reg);
	return native_find_free(loc);
}

static void forget(ir_reg_t *ir)
{
	ir->loc    = LOC_MEM;
	ir->native = -1;
	ir->imm    = 0;
	ir->lane   = -1;
}

void native_discard(int reg)
{
	native_reg_t *native = &ir_regs.native[reg];

	if (native->ir != IRREG_INVALID)
	{
		const int lanes = count_lanes(reg);
		ir_reg_t *ir = &ir_regs.ir[native->ir];
		int i;

		if (ir->is_static)
		{
			if (native->ir != MIPS_REG_ZERO)
				ir->loc = LOC_REG;
		}
		else
		{
			for (i = 0; i < lanes; i++)
				forget(&ir[i]);
			native->ir = IRREG_INVALID;
		}
	}
	native->pointerified = false;
	native->dirty        = false;
	native->normalized   = false;
}

void native_flush(int reg)
{
	native_reg_t *native = &ir_regs.native[reg];
	ir_reg_t *ir = &ir_regs.ir[native->ir];
	int lanes, i;

	if (native->ir == IRREG_INVALID || native->ir == MIPS_REG_ZERO)
		return;
	if (ir->is_static)
	{
		ERROR_LOG(LOG_JIT, "A static register can't be flushed");
		return;
	}

	lanes = count_lanes(reg);
	if (native->dirty)
	{
		if (ir->loc == LOC_REG_AS_PTR)
		{
			native_adjust_ptr(reg, false);
			ir->loc = LOC_REG;
		}
		native_store(reg, native->ir, lanes);
	}
	for (i = 0; i < lanes; i++)
		forget(&ir[i]);
	native->ir           = IRREG_INVALID;
	native->dirty        = false;
	native->pointerified = false;
	native->normalized   = false;
}

static void set_native_value(int reg, u32 value)
{
	if (reg == R_ZERO)
		return;
	LI(reg, (u64)(s64)(s32)value);
	ir_regs.native[reg].normalized = true;
}

/* A reg that is known to have this value, INVALID_REG if none is */
static int reg_with_value(u32 value)
{
	int i;

	if (value == 0)
		return R_ZERO;
	for (i = 0; i < NUM_IR_REGS; i++)
		if (ir_regs.ir[i].loc == LOC_REG_IMM && ir_regs.ir[i].imm == value)
			return ir_regs.ir[i].native;
	return INVALID_REG;
}

static void store_value(IRReg ir, u32 value)
{
	int reg = reg_with_value(value);

	if (reg == INVALID_REG)
	{
		reg = SCRATCH1;
		LI(reg, (u64)(s64)(s32)value);
	}
	SW(reg, CTXREG, regs_offset(ir));
}

/* ---- Mapping ---- */

/* Nobody in the block reads what these have beside the lane that is overwritten. */
static bool others_clobbered(int first, int lanes, int lane)
{
	IRSituation info;
	int i;

	look_ahead(&info, ir_regs.index);
	info.lookaheadCount = 16;
	for (i = 0; i < lanes; i++)
		if (i != lane && ir_next_fpr_usage(first + i - 32, &info) != IR_USAGE_CLOBBERED)
			return false;
	return true;
}

/* Lane number lane of what is mapped has to be in reg with the others, or in none. */
static void free_from_others(reg_loc_t loc, int reg, int first, int lane, int lanes, int flags)
{
	const bool init = (flags & MAP_NOINIT) != MAP_NOINIT;
	ir_reg_t *ir = &ir_regs.ir[first + lane];
	const int old_lanes = count_lanes(ir->native);
	const int old_lane  = ir->lane == -1 ? 0 : ir->lane;
	bool mismatch = old_lanes != lanes || old_lane != lane;

	if (mismatch && init)
	{
		if (!native_transfer(ir->native, reg, loc, first, lanes, flags))
			native_flush(ir->native);
		mismatch = false;
	}
	else if (mismatch && old_lanes != 1 && (old_lane > lane || lane + old_lanes - old_lane > lanes))
	{
		/* There are others in it that aren't overwritten. */
		if (lanes == 1 && others_clobbered(first - old_lane, old_lanes, old_lane))
			native_discard(ir->native);
		else
			native_flush(ir->native);
		mismatch = false;
	}

	if (ir->native != -1 && (ir->native != reg || mismatch))
	{
		if (!init)
			native_discard(ir->native);
		else if (!native_transfer(ir->native, reg, loc, first, lanes, flags))
			native_flush(ir->native);
	}
}

static void map_to(reg_loc_t loc, int reg, int first, int lanes, int flags)
{
	const bool init  = (flags & MAP_NOINIT) != MAP_NOINIT;
	const bool dirty = (flags & MAP_DIRTY) != 0;
	native_reg_t *native = &ir_regs.native[reg];
	ir_reg_t *ir = &ir_regs.ir[first];
	int i;

	for (i = 0; i < lanes; i++)
	{
		if (ir[i].native != -1)
			free_from_others(loc, reg, first, i, lanes, flags);
		if (ir[i].loc == LOC_IMM && lanes > 1)
		{
			if (init)
				store_value(first + i, ir[i].imm);
			ir[i].loc = LOC_MEM;
			if (!ir[i].is_static)
				ir[i].native = -1;
			ir[i].imm = 0;
		}
	}

	if (ir->native != reg)
	{
		native->dirty        = dirty;
		native->pointerified = false;
		native->normalized   = false;
	}

	if (init && first == MIPS_REG_ZERO)
	{
		set_native_value(reg, 0);
		ir->loc = LOC_REG_IMM;
		ir->imm = 0;
	}
	else if (init && ir->loc == LOC_IMM)
	{
		set_native_value(reg, ir->imm);
		if (!ir->is_static)
			native->dirty = true;
		/* It won't be that value for long if it's for writing. */
		ir->loc = dirty ? LOC_REG : LOC_REG_IMM;
	}
	else if (init && ir->loc == LOC_REG_IMM)
	{
		if (dirty || lanes != 1)
			ir->loc = LOC_REG;
		for (i = 1; i < lanes; i++)
			ir[i].loc = loc;
	}
	else
	{
		const int before = ir->loc;

		if (init && before == LOC_REG_AS_PTR)
			native_adjust_ptr(reg, false);
		for (i = 0; i < lanes; i++)
			ir[i].loc = loc;
		if (init && before == LOC_MEM)
			native_load(reg, first, lanes);
	}

	for (i = 0; i < lanes; i++)
	{
		ir[i].native = reg;
		ir[i].lane   = lanes == 1 ? -1 : i;
	}
	native->ir = first;
	if (dirty)
	{
		native->dirty        = true;
		native->pointerified = false;
		native->normalized   = false;
	}
}

static int map_reg(reg_loc_t loc, int first, int lanes, int flags)
{
	int reg;

	if (first == IRREG_INVALID)
		return -1;
	reg = ir_regs.ir[first].native;
	if (!ir_regs.ir[first].is_static && (loc == LOC_REG ? !in_general_reg(ir_regs.ir[first].loc) : ir_regs.ir[first].loc != LOC_FREG))
		reg = allocate(loc);
	if (reg != -1)
		map_to(loc, reg, first, lanes, flags);
	return reg;
}

int regs_map_gpr(IRReg reg, int flags)
{
	return map_reg(LOC_REG, reg, 1, flags);
}

int regs_map_fpr(IRReg reg, int flags)
{
	return map_reg(LOC_FREG, reg + 32, 1, flags);
}

int regs_map_vec4(IRReg first, int flags)
{
	return map_reg(LOC_FREG, first + 32, 4, flags);
}

int regs_map_gpr_as_pointer(IRReg reg)
{
	ir_reg_t *ir = &ir_regs.ir[reg];
	int native;

	if (ir->loc == LOC_REG_AS_PTR)
		return ir->native;
	if (ir->native != -1 && ir->lane != -1)
		native_flush(ir->native);

	native = ir->native;
	if (!is_gpr_mapped(reg))
		native = map_reg(LOC_REG, reg, 1, MAP_INIT);
	if (!is_gpr_mapped(reg))
	{
		ERROR_LOG(LOG_JIT, "No register for a pointer");
		return native;
	}

	ir->loc = LOC_REG;
	ir->imm = 0;
	if (!ir_regs.pointerify)
	{
		native_adjust_ptr(native, true);
		ir->loc = LOC_REG_AS_PTR;
	}
	else if (!ir_regs.native[native].pointerified)
	{
		native_adjust_ptr(native, true);
		ir_regs.native[native].pointerified = true;
	}
	return native;
}

int regs_lock_temp(void)
{
	const int reg = allocate(LOC_REG);

	if (reg != -1)
		ir_regs.native[reg].locked_at = ir_regs.index;
	return reg;
}

/* What an instruction does with one of its regs */
typedef struct mapping
{
	/* LOC_MEM if it's none */
	reg_loc_t loc;
	int first;
	int lanes;
	int flags;
} mapping_t;

static void mapping_from_inst(IRInst inst, mapping_t *mapping)
{
	const IRMeta *meta = &ir_meta[inst.op];
	int i;

	mapping[0].first = inst.dest;
	mapping[1].first = inst.src1;
	mapping[2].first = inst.src2;
	for (i = 0; i < 3; i++)
	{
		mapping[i].loc   = LOC_MEM;
		mapping[i].lanes = 1;
		mapping[i].flags = MAP_INIT;
		switch (meta->types[i])
		{
		case 'T':
			mapping[i].first += IRREG_VFPU_CTRL_BASE;
			mapping[i].loc = LOC_REG;
			break;
		case 'G':
			mapping[i].loc = LOC_REG;
			break;
		case 'V':
		case '2':
		case 'F':
			mapping[i].first += 32;
			mapping[i].loc   = LOC_FREG;
			mapping[i].lanes = meta->types[i] == 'V' ? 4 : meta->types[i] == '2' ? 2 : 1;
			break;
		default:
			break;
		}
	}
	if (meta->flags & IRFLAG_SRC3DST)
		mapping[0].flags = MAP_DIRTY;
	else if (!(meta->flags & IRFLAG_SRC3))
		mapping[0].flags = MAP_NOINIT;
}

static void lock_mapping(const mapping_t *mapping, int count, int index)
{
	int i, lane;

	for (i = 0; i < count; i++)
	{
		if (mapping[i].loc == LOC_MEM)
			continue;
		lock_at(mapping[i].first, index);
		if (!ir_regs.simd && mapping[i].loc == LOC_FREG)
			for (lane = 1; lane < mapping[i].lanes; lane++)
				lock_at(mapping[i].first + lane, index);
	}
}

/* They stay locked. */
static void map_all(const mapping_t *mapping, int count)
{
	int i, j;

	lock_mapping(mapping, count, ir_regs.index);
	for (i = 0; i < count; i++)
	{
		int flags = mapping[i].flags;

		if (mapping[i].loc == LOC_MEM)
			continue;
		/* Is some of it read as well? */
		for (j = 0; j < count; j++)
			if (j != i && flags == MAP_NOINIT && mapping[j].flags != MAP_NOINIT && mapping[j].loc == mapping[i].loc
					&& mapping[j].first < mapping[i].first + mapping[i].lanes && mapping[i].first < mapping[j].first + mapping[j].lanes)
				flags = MAP_DIRTY;
		if (ir_regs.simd || mapping[i].loc == LOC_REG)
			map_reg(mapping[i].loc, mapping[i].first, mapping[i].lanes, flags);
		else
			for (j = 0; j < mapping[i].lanes; j++)
				map_reg(mapping[i].loc, mapping[i].first + j, 1, flags);
	}
}

void regs_map(IRInst inst)
{
	mapping_t mapping[3];

	mapping_from_inst(inst, mapping);
	map_all(mapping, 3);
	lock_mapping(mapping, 3, -1);
}

void regs_map_with(IRInst inst, IRReg extra, int lanes, int flags)
{
	mapping_t mapping[4];

	mapping[0].loc   = LOC_REG;
	mapping[0].first = extra;
	mapping[0].lanes = lanes;
	mapping[0].flags = flags;
	mapping_from_inst(inst, mapping + 1);
	map_all(mapping, 4);
	lock_mapping(mapping, 4, -1);
}

int regs_map_with_fpr_temp(IRInst inst)
{
	mapping_t mapping[3];
	int temp;

	mapping_from_inst(inst, mapping);
	map_all(mapping, 3);
	temp = allocate(LOC_FREG);
	lock_mapping(mapping, 3, -1);
	return temp;
}

/* ---- Values ---- */

void regs_set_imm(IRReg reg, u32 value)
{
	ir_reg_t *ir = &ir_regs.ir[reg];

	if (reg == MIPS_REG_ZERO && value != 0)
	{
		ERROR_LOG(LOG_JIT, "r0 can't be %08x", value);
		return;
	}
	if (ir->loc == LOC_REG_IMM && ir->imm == value)
		return;
	if (ir->native != -1)
		native_discard(ir->native);
	ir->loc = LOC_IMM;
	ir->imm = value;
}

int regs_try_map_temp_imm(IRReg reg)
{
	if (is_gpr_mapped(reg))
		return ir_regs.ir[reg].native;
	if (ir_regs.ir[reg].loc == LOC_IMM)
		return reg_with_value(ir_regs.ir[reg].imm);
	return INVALID_REG;
}

void regs_mark_dirty(IRReg reg, bool normalized)
{
	ir_reg_t *ir = &ir_regs.ir[reg];
	native_reg_t *native;

	if (!is_gpr_mapped(reg))
		return;
	native = &ir_regs.native[ir->native];
	native->dirty        = true;
	native->normalized   = normalized;
	native->pointerified = false;
	if (ir->loc == LOC_REG_IMM)
	{
		ir->loc = LOC_REG;
		ir->imm = (u32)-1;
	}
}

void regs_mark_pointer_dirty(IRReg reg)
{
	if (regs_is_pointer(reg))
		ir_regs.native[ir_regs.ir[reg].native].dirty = true;
}

int regs_normalize(IRReg reg, int dest)
{
	ir_reg_t *ir = &ir_regs.ir[reg];
	native_reg_t *native;

	if (!in_general_reg(ir->loc))
		return INVALID_REG;
	native = &ir_regs.native[ir->native];

	if (dest != INVALID_REG)
	{
		if (ir->loc == LOC_REG_AS_PTR && !ir_regs.pointerify)
		{
			SUB(dest, ir->native, MEMBASEREG);
			SEXT_W(dest, dest);
		}
		else
			SEXT_W(dest, ir->native);
		return dest;
	}

	if (ir->loc == LOC_REG_AS_PTR || !native->normalized)
	{
		if (ir->loc == LOC_REG_AS_PTR)
		{
			if (!ir_regs.pointerify)
				native_adjust_ptr(ir->native, false);
			ir->loc = LOC_REG;
		}
		SEXT_W(ir->native, ir->native);
		native->normalized   = true;
		native->pointerified = false;
	}
	return ir->native;
}

/* ---- At the end, or before something that wants them in memory ---- */

/* The block's later instructions read this temporary. */
static bool is_read_later(int ir)
{
	const bool gpr = ir < 32 + IRVTEMP_PFX_S;
	const int reg  = gpr ? ir : ir - 32;
	int i, j;

	for (i = ir_regs.index + 1; i < (int)ir_regs.block->numIRInstructions; i++)
	{
		const IRInst *inst = &ir_regs.insts[i];
		const IRMeta *meta = &ir_meta[inst->op];
		IRReg regs[3];

		regs[0] = inst->dest;
		regs[1] = inst->src1;
		regs[2] = inst->src2;
		for (j = meta->flags & (IRFLAG_SRC3 | IRFLAG_SRC3DST) ? 0 : 1; j < 3; j++)
		{
			const char type = meta->types[j];
			const int lanes = type == 'F' ? 1 : type == '2' ? 2 : type == 'V' ? 4 : 0;

			if (gpr ? type == 'G' && regs[j] == reg : reg >= regs[j] && reg < regs[j] + lanes)
				return true;
		}
		if (gpr ? ir_dest_gpr(inst) == reg : ir_writes_fpr(inst, reg))
			return false;
	}
	return false;
}

/* Temporaries don't live longer than the block. */
static void discard_dead_temps(void)
{
	int ir, other;

	if (ir_regs.index >= (int)ir_regs.block->numIRInstructions || !(ir_meta[ir_regs.insts[ir_regs.index].op].flags & IRFLAG_EXIT))
		return;
	for (ir = IRTEMP_0; ir < 32 + IRVTEMP_0 + 4; ir++)
	{
		const int reg = ir_regs.ir[ir].native;
		bool dead = true;

		if (!is_temp(ir) || ir_regs.ir[ir].is_static || ir_regs.ir[ir].loc == LOC_MEM || is_read_later(ir))
			continue;
		if (reg == -1)
		{
			forget(&ir_regs.ir[ir]);
			ir_regs.ir[ir].locked_at = -1;
			continue;
		}
		/* Others can be in it. */
		for (other = ir_regs.native[reg].ir; other < IRREG_INVALID && ir_regs.ir[other].native == reg; other++)
			if (other != ir && (!is_temp(other) || is_read_later(other)))
				dead = false;
		if (dead)
			native_discard(reg);
	}
}

void regs_flush_all(void)
{
	int i;

	discard_dead_temps();

	for (i = 1; i < NUM_IR_REGS; i++)
	{
		ir_reg_t *ir = &ir_regs.ir[i];

		if (ir->is_static)
		{
			/* An instruction that is interpreted can change it, so that its value isn't known after that. */
			if (ir->loc == LOC_IMM)
			{
				set_native_value(ir->native, ir->imm);
				ir_regs.native[ir->native].pointerified = false;
			}
			else if (ir->loc == LOC_REG_AS_PTR)
				native_adjust_ptr(ir->native, false);
			else if (ir->loc == LOC_REG_IMM)
				ir_regs.native[ir->native].pointerified = false;
			ir->loc = LOC_REG;
		}
		else if (ir->loc == LOC_IMM)
		{
			store_value((IRReg)i, ir->imm);
			ir->loc    = LOC_MEM;
			ir->native = -1;
			ir->imm    = 0;
		}
		else if (ir->loc != LOC_MEM)
			native_flush(ir->native);
	}

	for (i = 0; i < native_num_statics; i++)
	{
		native_reg_t *native = &ir_regs.native[native_statics[i].native];

		if (i != 0)
			native->pointerified = false;
		else if (ir_regs.pointerify && !native->pointerified)
		{
			native_adjust_ptr(native_statics[i].native, true);
			native->pointerified = true;
		}
	}
}

#endif
