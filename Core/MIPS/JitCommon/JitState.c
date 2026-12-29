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

#include <retro_posix_source.h>

#include "ppsspp_config.h"

#include <string.h>

#include "Common/LogC.h"
#include "Common/Serialize/Serializer.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/JitCommon/JitState.h"

void jit_options_init(JitOptions *jo)
{
	memset(jo, 0, sizeof(*jo));
	jo->cachePointers = true;
	jo->downcountInRegister = true;
	/* We can get block linking to work with W^X by doing even more unprotect/re-protect. */
#if !PPSSPP_ARCH(MIPS)
	jo->enableBlocklink = true;
#endif
#if PPSSPP_ARCH(ARM64) || PPSSPP_ARCH(RISCV64) || PPSSPP_ARCH(LOONGARCH64)
	jo->useStaticAlloc = true;
	/* iOS/etc. may disable at runtime if g_memBase is not nicely aligned. */
	jo->enablePointerify = true;
#endif
#if PPSSPP_ARCH(RISCV64)
	/* Seems to perform slightly better than a checked entry at the start. */
	jo->useBackJump = true;
#endif
}

void js_init(JitState *js, bool default_prefix)
{
	memset(js, 0, sizeof(*js));
	js->startDefaultPrefix = default_prefix;
}

void js_begin(JitState *js, u32 address)
{
	js->blockStart = address;
	js->compilerPC = address;
	js->nextExit = 0;
	js->downcountAmount = 0;
	js->numInstructions = 0;
	js->curBlock = NULL;
	js->compiling = true;
	js->inDelaySlot = false;
	js->blockWrotePrefixes = false;
	js->afterOp = JIT_AFTER_NONE;
	js->kernelMode = IsKernelCodeAddress(address);
	if (js->startDefaultPrefix)
		js_eat_prefix(js);
	else
		js_prefix_unknown(js);
}

static void log_prefix(const char *name, u32 prefix, int flag, u32 none)
{
	if ((flag & JIT_PREFIX_KNOWN) == 0)
		ERROR_LOG(LOG_JIT, "%s: unknown  (%08x %i)", name, prefix, flag);
	else if (prefix != none)
		ERROR_LOG(LOG_JIT, "%s: %08x flag: %i", name, prefix, flag);
	else
		WARN_LOG(LOG_JIT, "%s: %08x flag: %i", name, prefix, flag);
}

bool js_wrong_assumptions(JitState *js, u32 address)
{
	bool wrong = false;

	if (js->hasSetRounding && !js->lastSetRounding)
	{
		WARN_LOG(LOG_JIT, "Detected rounding mode usage, rebuilding jit with checks");
		/* Won't loop, since hasSetRounding is only ever set to 1. */
		js->lastSetRounding = js->hasSetRounding;
		wrong = true;
	}

	/* Drat.  The VFPU hit an uneaten prefix at the end of a block. */
	if (js->startDefaultPrefix && !js_has_no_prefix(js))
	{
		WARN_LOG(LOG_JIT, "An uneaten prefix at end of block for %08x", address);
		log_prefix("S", js->prefixS, js->prefixSFlag, 0xE4);
		log_prefix("T", js->prefixT, js->prefixTFlag, 0xE4);
		log_prefix("D", js->prefixD, js->prefixDFlag, 0);

		/* Let's try that one more time.  We won't get back here because we toggled the value. */
		js->startDefaultPrefix = false;
		wrong = true;
	}
	return wrong;
}

bool js_prefixes_in_memory(JitState *js)
{
	if (!js->startDefaultPrefix || js->blockWrotePrefixes || !js_has_no_prefix(js))
		return false;
	js->prefixSFlag &= ~JIT_PREFIX_DIRTY;
	js->prefixTFlag &= ~JIT_PREFIX_DIRTY;
	js->prefixDFlag &= ~JIT_PREFIX_DIRTY;
	return true;
}

void js_do_state(JitState *js, PointerWrap *p)
{
	const int s = state_section(p, "Jit", 1, 2);

	if (!s)
		return;

	STATE_DO(p, js->startDefaultPrefix);
	if (state_loading(p) && !js->startDefaultPrefix)
		WARN_LOG(LOG_CPU, "Jit: An uneaten prefix was previously detected. Jitting in unknown-prefix mode.");
	if (s >= 2)
	{
		STATE_DO(p, js->hasSetRounding);
		if (state_loading(p))
			js->lastSetRounding = 0;
	}
	else
		js->hasSetRounding = 1;
	state_section_end(p, "Jit");
}
