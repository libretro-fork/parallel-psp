/* Copyright (c) 2013- PPSSPP Project.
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

/* What the jits keep while they compile a block, and what they do or don't do on this CPU. */

#pragma once

#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"

struct JitBlock;
struct PointerWrap;

enum
{
	/* Easy, nothing extra. */
	DELAYSLOT_NICE = 0,
	/* Flush registers after delay slot. */
	DELAYSLOT_FLUSH = 1,
	/* Preserve flags. */
	DELAYSLOT_SAFE = 2,
	/* Flush registers after and preserve flags. */
	DELAYSLOT_SAFE_FLUSH = DELAYSLOT_FLUSH | DELAYSLOT_SAFE
};

/* Of a VFPU prefix */
enum
{
	JIT_PREFIX_UNKNOWN = 0x00,
	JIT_PREFIX_KNOWN = 0x01,
	JIT_PREFIX_DIRTY = 0x10,
	JIT_PREFIX_KNOWN_DIRTY = 0x11
};

enum
{
	JIT_AFTER_NONE = 0x00,
	JIT_AFTER_CORE_STATE = 0x01
};

typedef struct JitState
{
	u32 compilerPC;
	u32 blockStart;
	int nextExit;
	bool inDelaySlot;
	bool kernelMode; /* Changes what instructions are allowed. */
	/* JIT_AFTER_* */
	int afterOp;
	int downcountAmount;
	int numInstructions;
	bool compiling; /* TODO: get rid of this in favor of using analysis results to determine end of block */
	struct JitBlock *curBlock;

	u8 hasSetRounding;
	u8 lastSetRounding;
	const u8 *currentRoundingFunc;

	/* VFPU prefix magic */
	bool startDefaultPrefix;
	bool blockWrotePrefixes;
	u32 prefixS;
	u32 prefixT;
	u32 prefixD;
	/* JIT_PREFIX_* */
	int prefixSFlag;
	int prefixTFlag;
	int prefixDFlag;
} JitState;

typedef struct JitOptions
{
	/* x86 */
	bool reserveR15ForAsm;

	/* ARM/ARM64 */
	bool useBackJump;
	bool useForwardJump;
	bool cachePointers;
	/* ARM only */
	bool downcountInRegister;
	/* ARM64 and RV64 */
	bool useStaticAlloc;
	bool enablePointerify;

	bool enableBlocklink;
} JitOptions;

#ifdef __cplusplus
extern "C" {
#endif

void jit_options_init(JitOptions *jo);

/* Before the first block. Whether blocks may start with other prefixes than the default ones. */
void js_init(JitState *js, bool default_prefix);
/* For the block at that address, curBlock is left to the jit. */
void js_begin(JitState *js, u32 address);
/* When the block is done: whether what it was compiled with turned out to be wrong. All blocks have to go then. */
bool js_wrong_assumptions(JitState *js, u32 address);
/* Nothing in memory needs writing if the block started with the default prefixes, never wrote others, and has them
 * now. This is common at the end of blocks. */
bool js_prefixes_in_memory(JitState *js);
/* What is assumed, in save states */
void js_do_state(JitState *js, struct PointerWrap *p);

#ifdef __cplusplus
}
#endif

static INLINE bool js_has_s_prefix(const JitState *js)
{
	return (js->prefixSFlag & JIT_PREFIX_KNOWN) == 0 || js->prefixS != 0xE4;
}

static INLINE bool js_has_t_prefix(const JitState *js)
{
	return (js->prefixTFlag & JIT_PREFIX_KNOWN) == 0 || js->prefixT != 0xE4;
}

static INLINE bool js_has_d_prefix(const JitState *js)
{
	return (js->prefixDFlag & JIT_PREFIX_KNOWN) == 0 || js->prefixD != 0x0;
}

static INLINE bool js_has_no_prefix(const JitState *js)
{
	return !js_has_s_prefix(js) && !js_has_t_prefix(js) && !js_has_d_prefix(js);
}

static INLINE bool js_has_unknown_prefix(const JitState *js)
{
	return (js->prefixSFlag & js->prefixTFlag & js->prefixDFlag & JIT_PREFIX_KNOWN) == 0;
}

static INLINE void js_prefix_unknown(JitState *js)
{
	js->prefixSFlag = JIT_PREFIX_UNKNOWN;
	js->prefixTFlag = JIT_PREFIX_UNKNOWN;
	js->prefixDFlag = JIT_PREFIX_UNKNOWN;
}

static INLINE void js_eat_prefix(JitState *js)
{
	if (js_has_s_prefix(js))
		js->prefixSFlag = JIT_PREFIX_KNOWN_DIRTY;
	js->prefixS = 0xE4;
	if (js_has_t_prefix(js))
		js->prefixTFlag = JIT_PREFIX_KNOWN_DIRTY;
	js->prefixT = 0xE4;
	if (js_has_d_prefix(js))
		js->prefixDFlag = JIT_PREFIX_KNOWN_DIRTY;
	js->prefixD = 0x0;
}

/* The lanes that aren't written */
static INLINE u8 js_write_mask(const JitState *js)
{
	return (js->prefixD >> 8) & 0xF;
}

static INLINE bool js_masks_lane(const JitState *js, int i)
{
	return (js->prefixD >> (8 + i)) & 1;
}
