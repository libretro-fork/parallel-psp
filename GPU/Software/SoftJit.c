/* Copyright (c) 2021- PPSSPP Project.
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

#include <string.h>
#include <retro_miscellaneous.h>

#include "Common/MemoryUtil.h"
#include "GPU/Software/SoftJit.h"

#ifdef HAVE_SOFT_JIT
#include "Common/x64Emitter.h"
#endif

/* 256k should be plenty of space for plenty of variations. */
#define SOFT_JIT_SPACE (1024 * 64 * 4)

/* The value of one that couldn't be compiled */
static char failed;

enum {
	WAITING_FREE,
	WAITING_BUSY,
	WAITING_READY
};

bool soft_jit_init(soft_jit_t *jit)
{
	int i;

	for (i = 0; i < SOFT_JIT_SLOTS; i++)
		retro_atomic_ptr_init(&jit->slots[i].value, NULL);
	for (i = 0; i < SOFT_JIT_WAITING; i++)
		retro_atomic_int_init(&jit->waiting[i].state, WAITING_FREE);
	jit->count = 0;
	retro_atomic_fetch_add_int(&jit->clear_generation, 1);
#ifdef HAVE_SOFT_JIT
	if (!code_space_alloc(&jit->space, SOFT_JIT_SPACE))
		return false;
	code_space_clear(&jit->space, 0, 0xCCCCCCCC);
#endif
	return true;
}

void soft_jit_free(soft_jit_t *jit)
{
#ifdef HAVE_SOFT_JIT
	code_space_free(&jit->space);
#endif
}

void soft_jit_clear(soft_jit_t *jit)
{
	int i;

	retro_atomic_fetch_add_int(&jit->clear_generation, 1);
#ifdef HAVE_SOFT_JIT
	code_space_clear(&jit->space, 0, 0xCCCCCCCC);
#endif
	for (i = 0; i < SOFT_JIT_SLOTS; i++)
		retro_atomic_store_relaxed_ptr(&jit->slots[i].value, NULL);
	jit->count = 0;
}

static u32 first_slot(u64 key)
{
	return (u32)((key * 0x9E3779B97F4A7C15ULL) >> 32) & (SOFT_JIT_SLOTS - 1);
}

bool soft_jit_get(soft_jit_t *jit, u64 key, void **func)
{
	u32 i = first_slot(key);

	/* It's never full. */
	for (;; i = (i + 1) & (SOFT_JIT_SLOTS - 1))
	{
		void *value = retro_atomic_load_acquire_ptr(&jit->slots[i].value);

		if (!value)
			return false;
		if (jit->slots[i].key == key)
		{
			*func = value == &failed ? NULL : value;
			return true;
		}
	}
}

void soft_jit_insert(soft_jit_t *jit, u64 key, const void *func)
{
	u32 i = first_slot(key);

	for (;; i = (i + 1) & (SOFT_JIT_SLOTS - 1))
	{
		if (!retro_atomic_load_relaxed_ptr(&jit->slots[i].value))
		{
			jit->slots[i].key = key;
			retro_atomic_store_release_ptr(&jit->slots[i].value, func ? (void *)func : &failed);
			jit->count++;
			return;
		}
		if (jit->slots[i].key == key)
			return;
	}
}

bool soft_jit_full(const soft_jit_t *jit, size_t space)
{
	return code_space_left(&jit->space) < space || jit->count >= SOFT_JIT_SLOTS - SOFT_JIT_SLOTS / 4;
}

/* From any thread */
static void wait_for_flush(soft_jit_t *jit, const void *id, size_t size)
{
	int i;

	for (i = 0; i < SOFT_JIT_WAITING; i++)
	{
		soft_jit_waiting_t *waiting = &jit->waiting[i];

		if (retro_atomic_load_relaxed_int(&waiting->state) == WAITING_FREE
				&& retro_atomic_cas_int(&waiting->state, WAITING_FREE, WAITING_BUSY))
		{
			memcpy(waiting->id, id, size);
			retro_atomic_store_release_int(&waiting->state, WAITING_READY);
			return;
		}
	}
}

void soft_jit_flush(soft_jit_t *jit, size_t id_size, soft_jit_compile_t compile)
{
	u64 id[SOFT_JIT_ID_SIZE / 8];
	int i;

	for (i = 0; i < SOFT_JIT_WAITING; i++)
	{
		soft_jit_waiting_t *waiting = &jit->waiting[i];

		if (retro_atomic_load_acquire_int(&waiting->state) == WAITING_READY)
		{
			memcpy(id, waiting->id, id_size);
			retro_atomic_store_release_int(&waiting->state, WAITING_FREE);
			compile(id);
		}
	}
}

void *soft_jit_find(soft_jit_t *jit, u64 key, const void *id, size_t id_size, void *binner, soft_jit_compile_t compile)
{
	void *func = NULL;

	if (soft_jit_get(jit, key, &func))
		return func;
	if (!binner)
	{
		wait_for_flush(jit, id, id_size);
		return NULL;
	}

	/* The GPU thread, with nothing drawing after this. */
	soft_jit_flush_binner(binner);
	soft_jit_flush(jit, id_size, compile);
	compile(id);
	soft_jit_get(jit, key, &func);
	return func;
}

#ifdef HAVE_SOFT_JIT

typedef struct reg_status_t
{
	int reg;
	int purpose;
	int locked;
	bool force_retained;
	bool ever_locked;
} reg_status_t;

/* One function is compiled at a time. */
static reg_status_t regs[32];
static int num_regs;

static void add_args(const int *args, int count)
{
	int i;
#if PPSSPP_PLATFORM(WINDOWS)
	/* The Windows convention is annoying, as it wastes registers and keeps to "positions." */
	static const int genArgs[] = { RCX, RDX, R8, R9 };
	static const int vecArgs[] = { XMM0, XMM1, XMM2, XMM3, XMM4, XMM5 };
	bool usedGen[ARRAY_SIZE(genArgs)] = { false };
	bool usedVec[ARRAY_SIZE(vecArgs)] = { false };

	for (i = 0; i < count; i++)
	{
		if ((args[i] & FLAG_GEN) && i < (int)ARRAY_SIZE(genArgs))
		{
			rc_add(genArgs[i], args[i]);
			usedGen[i] = true;
		}
		else if (!(args[i] & FLAG_GEN) && i < (int)ARRAY_SIZE(vecArgs))
		{
			rc_add(vecArgs[i], args[i]);
			usedVec[i] = true;
		}
		rc_force_retain(args[i]);
	}

	/* Any unused regs can be used freely as temps. */
	for (i = 0; i < (int)ARRAY_SIZE(genArgs); i++)
		if (!usedGen[i])
			rc_add(genArgs[i], GEN_INVALID);
	for (i = 0; i < (int)ARRAY_SIZE(vecArgs); i++)
		if (!usedVec[i])
			rc_add(vecArgs[i], VEC_INVALID);
#else
	/* SystemV gives to the first of each usable pool. */
	static const int genArgs[] = { RDI, RSI, RDX, RCX, R8, R9 };
	static const int vecArgs[] = { XMM0, XMM1, XMM2, XMM3, XMM4, XMM5, XMM6, XMM7 };
	int gen = 0;
	int vec = 0;

	for (i = 0; i < count; i++)
	{
		if ((args[i] & FLAG_GEN) && gen < (int)ARRAY_SIZE(genArgs))
			rc_add(genArgs[gen++], args[i]);
		else if (!(args[i] & FLAG_GEN) && vec < (int)ARRAY_SIZE(vecArgs))
			rc_add(vecArgs[vec++], args[i]);
		rc_force_retain(args[i]);
	}

	/* Any others are free and purposeless. */
	while (gen < (int)ARRAY_SIZE(genArgs))
		rc_add(genArgs[gen++], GEN_INVALID);
	while (vec < (int)ARRAY_SIZE(vecArgs))
		rc_add(vecArgs[vec++], VEC_INVALID);
#endif
}

void rc_setup_abi(const int *args, int count)
{
	/* Volatile on Windows as well, where RBX, RSP, RBP, RDI, RSI, R12-R15 and XMM6-15 must be saved.  Elsewhere it's RBX, RSP,
	 * RBP and R12-R15. */
	static const int genTemps[] = { RAX, R10, R11 };
	int i;

	add_args(args, count);
	for (i = 0; i < (int)ARRAY_SIZE(genTemps); i++)
		rc_add(genTemps[i], GEN_INVALID);
#if !PPSSPP_PLATFORM(WINDOWS)
	for (i = XMM8; i <= XMM15; i++)
		rc_add(i, VEC_INVALID);
#endif
}

void rc_reset(void)
{
	num_regs = 0;
}

void rc_add(int r, int purpose)
{
	reg_status_t *reg = &regs[num_regs++];

	reg->reg            = r;
	reg->purpose        = purpose;
	reg->locked         = 0;
	reg->force_retained = false;
	reg->ever_locked    = false;
}

static reg_status_t *with_purpose(int purpose)
{
	int i;

	for (i = 0; i < num_regs; i++)
		if (regs[i].purpose == purpose)
			return &regs[i];
	return NULL;
}

/* The general and the vector registers have the same numbers. */
static reg_status_t *with_number(int r, int purpose)
{
	int i;

	for (i = 0; i < num_regs; i++)
		if (regs[i].reg == r && ((regs[i].purpose ^ purpose) & FLAG_GEN) == 0)
			return &regs[i];
	return NULL;
}

static int invalid_like(int purpose)
{
	return (purpose & FLAG_GEN) ? GEN_INVALID : VEC_INVALID;
}

void rc_change(int history, int destiny)
{
	reg_status_t *reg = with_purpose(history);

	if (reg)
		reg->purpose = destiny;
}

void rc_release(int *r, int purpose)
{
	reg_status_t *reg = with_number(*r, purpose);

	if (reg && reg->purpose == purpose && --reg->locked == 0)
		reg->purpose = invalid_like(purpose);
	*r = INVALID_REG;
}

void rc_unlock(int *r, int purpose)
{
	reg_status_t *reg = with_number(*r, purpose);

	if (reg && reg->purpose == purpose)
	{
		reg->locked--;
		*r = INVALID_REG;
	}
}

bool rc_has(int purpose)
{
	return with_purpose(purpose) != NULL;
}

int rc_find(int purpose)
{
	reg_status_t *reg = with_purpose(purpose);

	if (!reg)
		return INVALID_REG;
	reg->locked++;
	reg->ever_locked = true;
	return reg->reg;
}

int rc_alloc(int purpose)
{
	reg_status_t *best = NULL;
	int i;

	for (i = 0; i < num_regs; i++)
	{
		reg_status_t *reg = &regs[i];

		if (reg->locked != 0 || reg->force_retained)
			continue;
		/* Needs to be the same type. */
		if ((reg->purpose ^ purpose) & FLAG_GEN)
			continue;

		/* Prefer a free/purposeless reg (includes INVALID.) */
		if (reg->purpose & FLAG_TEMP)
		{
			best = reg;
			break;
		}
		/* But also prefer a lower priority reg. */
		if (!best || reg->purpose < best->purpose)
			best = reg;
	}

	if (!best)
		return INVALID_REG;
	best->locked      = 1;
	best->ever_locked = true;
	best->purpose     = purpose;
	return best->reg;
}

void rc_force_retain(int purpose)
{
	reg_status_t *reg = with_purpose(purpose);

	if (reg)
		reg->force_retained = true;
}

void rc_force_release(int purpose)
{
	reg_status_t *reg = with_purpose(purpose);

	if (reg)
	{
		reg->force_retained = false;
		reg->purpose        = invalid_like(purpose);
	}
}

bool rc_change_reg(int r, int purpose)
{
	reg_status_t *reg = with_number(r, purpose);

	if (!reg)
		return false;
	if (reg->purpose != purpose)
	{
		if (reg->locked != 0 || reg->force_retained)
			return false;
		reg->purpose     = purpose;
		/* Since we're setting its purpose, we must've used it. */
		reg->ever_locked = true;
	}
	return true;
}

void rc_take(int r, int purpose)
{
	rc_change_reg(r, purpose);
	rc_force_retain(purpose);
}

static bool was_used(int r, int invalid)
{
	const reg_status_t *reg = with_number(r, invalid);
	return reg && reg->ever_locked;
}

int soft_zero_vec(void)
{
	int r;

	if (rc_has(VEC_ZERO))
		return rc_find(VEC_ZERO);
	r = rc_alloc(VEC_ZERO);
	PXOR(r, R(r));
	return r;
}

/* What soft_prolog() did, for soft_epilog() */
static const int *prolog_vec, *prolog_gen;
static int prolog_num_vec, prolog_num_gen;
static int saved_stack;
static u8 *prolog_start, *prolog_end;

int soft_prolog(code_space_t *space, const int *vec, int num_vec, const int *gen, int num_gen)
{
	int i;

	prolog_vec     = vec;
	prolog_num_vec = num_vec;
	prolog_gen     = gen;
	prolog_num_gen = num_gen;

	code_space_begin(space, 32768);
	AlignCode16();
	prolog_start = code_ptr;

	for (i = 0; i < num_gen; i++)
	{
		PUSH(gen[i]);
		rc_add(gen[i], GEN_INVALID);
	}

	/* We want to align if possible.  It starts out unaligned. */
	saved_stack = 16 * num_vec + ((num_gen & 1) ? 0 : 8);
	if (saved_stack != 0)
		SUB(64, R(RSP), Imm32(saved_stack));

	for (i = 0; i < num_vec; i++)
	{
		MOVUPS_ST(MDisp(RSP, i * 16), vec[i]);
		rc_add(vec[i], VEC_INVALID);
	}

	prolog_end = code_ptr;
	return num_gen * 8 + saved_stack;
}

const u8 *soft_epilog(code_space_t *space)
{
	u8 *prolog              = prolog_start;
	const ptrdiff_t max_len = prolog_end - prolog_start;
	/* The offsets in the function count on the stack as it was. */
	int stack               = saved_stack;
	int offset              = 0;
	bool change             = false;
	int i;

	for (i = 0; i < prolog_num_vec; i++)
	{
		if (was_used(prolog_vec[i], VEC_INVALID))
		{
			MOVUPS(prolog_vec[i], MDisp(RSP, offset));
			offset += 16;
		}
		else
			change = true;
	}
	for (i = 0; i < prolog_num_gen; i++)
	{
		if (!was_used(prolog_gen[i], GEN_INVALID))
		{
			stack += 8;
			change = true;
		}
	}

	if (stack != 0)
		ADD(64, R(RSP), Imm32(stack));
	for (i = prolog_num_gen - 1; i >= 0; i--)
		if (was_used(prolog_gen[i], GEN_INVALID))
			POP(prolog_gen[i]);

	RET();
	code_space_end(space);

	if (change)
	{
		/* Okay, now let's rewrite the prolog since we didn't need all those regs. */
		u8 *before = code_ptr;
		ptrdiff_t len;

		if (PlatformIsWXExclusive())
			ProtectMemoryPages(prolog, 128, MEM_PROT_READ | MEM_PROT_WRITE);

		/* First, write the new prolog at the original position. */
		code_ptr = prolog;
		for (i = 0; i < prolog_num_gen; i++)
			if (was_used(prolog_gen[i], GEN_INVALID))
				PUSH(prolog_gen[i]);

		/* Even if less of the stack is actually used, we want the number to match to references. */
		if (stack != 0)
			SUB(64, R(RSP), Imm32(stack));

		offset = 0;
		for (i = 0; i < prolog_num_vec; i++)
		{
			if (was_used(prolog_vec[i], VEC_INVALID))
			{
				MOVUPS_ST(MDisp(RSP, offset), prolog_vec[i]);
				offset += 16;
			}
		}

		len      = code_ptr - prolog;
		code_ptr = before;
		if (len < max_len)
		{
			/* We wrote it at the start, but we actually want it at the end. */
			memmove(prolog + max_len - len, prolog, len);
			/* Set INT3s before the new start to be safe. */
			memset(prolog, 0xCC, max_len - len);
			prolog += max_len - len;
		}

		if (PlatformIsWXExclusive())
			ProtectMemoryPages(prolog, 128, MEM_PROT_READ | MEM_PROT_EXEC);
	}

	return prolog;
}

void soft_const_8x16(const u8 **ptr, u16 value)
{
	int i;

	if (*ptr)
		return;
	*ptr = AlignCode16();
	for (i = 0; i < 8; i++)
		code_write16(value);
}

void soft_const_4x32(const u8 **ptr, u32 value)
{
	int i;

	if (*ptr)
		return;
	*ptr = AlignCode16();
	for (i = 0; i < 4; i++)
		code_write32(value);
}

#endif
