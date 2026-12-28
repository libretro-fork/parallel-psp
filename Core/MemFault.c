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


/* For the names of the registers */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#include "Common/LogC.h"
#include "Common/MachineContext.h"
#include "Core/ConfigC.h"
#include "Core/Core.h"
#include "Core/LoadStore.h"
#include "Core/MIPS/JitCommon/JitC.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemFault.h"
#include "Core/MemMapC.h"

#ifndef MACHINE_CONTEXT_SUPPORTED

void MemFault_Init(void)
{
}

bool HandleFault(uintptr_t host_address, void *context)
{
	(void)host_address;
	(void)context;
	return false;
}

#else

#ifdef MASKED_PSP_MEMORY
#define ADDRESS_SPACE 0x3FFFFFFF
#else
#define ADDRESS_SPACE 0xFFFFFFFF
#endif

static int ignored_accesses;
static bool in_fault;

void MemFault_Init(void)
{
	ignored_accesses = 0;
}

static bool what_it_did(const u8 *code, load_store_t *info)
{
#if PPSSPP_ARCH(AMD64) || PPSSPP_ARCH(X86)
	return load_store_x86(code, info);
#else
	u32 op;

	memcpy(&op, code, sizeof(op));
#if PPSSPP_ARCH(ARM64)
	return load_store_arm64(op, info);
#elif PPSSPP_ARCH(RISCV64)
	return load_store_riscv(op, info);
#else
	info->instruction_size = 4;
	info->size             = 1;
	info->is_write         = false;
#if PPSSPP_ARCH(LOONGARCH64)
	/* Those can't be skipped there yet. */
	load_store_loongarch(op, info);
#endif
	return false;
#endif
#endif
}

/* The code goes on at another place: where the core is stopped. False if there is none. */
static bool go_to_crash_handler(SContext *context)
{
	const void *handler = jit_crash_handler();

	if (handler)
		context->CTX_PC = (uintptr_t)handler;
	return handler != NULL;
}

/* The address it wanted to go to isn't one. */
static bool bad_jump(SContext *context, uintptr_t host_address)
{
	u32 target = currentMIPS->pc;  /* bad approximation. TODO: Do the other archs and platforms. */

#if PPSSPP_ARCH(AMD64) && PPSSPP_PLATFORM(WINDOWS)
	/* We know which register the address is in, look in Asm.cpp. */
	target = (u32)context->Rax;
#endif
	Core_ExecException(target, currentMIPS->pc, EXEC_EXCEPTION_JUMP);
	if (!go_to_crash_handler(context))
		return false;
	ERROR_LOG(LOG_MemMap, "Bad execution access detected, halting: %08x (last known pc %08x, host: %p)", target, currentMIPS->pc, (void *)host_address);
	return true;
}

static bool bad_access(SContext *context, uintptr_t host_address, u32 address)
{
	const u8 *code = (const u8 *)(uintptr_t)context->CTX_PC;
	load_store_t info;
	const bool known = what_it_did(code, &info);
	char block[128];
	char text[256];
	size_t length;
	int i;

	if (!jit_describe(code, block, sizeof(block)))
		block[0] = '\0';

	if (known && config_ignore_bad_memory_access())
	{
		/* TODO: A read's destination register is to be 0. */
		context->CTX_PC += info.instruction_size;
		/* This is pretty slow. */
		if (++ignored_accesses < 100)
			ERROR_LOG(LOG_MemMap, "Bad memory access detected and ignored: %08x (%p) at %s", address, (void *)host_address, block);
		return true;
	}

	/* With the instruction's bytes, for who has the binary at hand. */
	length = (size_t)snprintf(text, sizeof(text), "%s (", block);
	for (i = 0; i < info.instruction_size; i++)
		length += (size_t)snprintf(text + length, sizeof(text) - length, i ? " %02x" : "%02x", code[i]);
	snprintf(text + length, sizeof(text) - length, ") ");
	Core_MemoryException(address, (u32)info.size, currentMIPS->pc,
		!known ? MEMORY_EXCEPTION_UNKNOWN : info.is_write ? MEMORY_EXCEPTION_WRITE_WORD : MEMORY_EXCEPTION_READ_WORD, text);
	return go_to_crash_handler(context);
}

bool HandleFault(uintptr_t host_address, void *registers)
{
	SContext *context    = (SContext *)registers;
	const void *code     = (const void *)(uintptr_t)context->CTX_PC;
	const uintptr_t base = (uintptr_t)g_memBase;
	/* All that is known of an address that isn't canonical */
	const bool unknown   = host_address == ~(uintptr_t)0;
	bool handled;

	if (in_fault)
		return false;
	in_fault = true;
	/* Not of the recompiled code, or not of an address the game has: another kind of crash. */
	if (!jit_has_code(code) || (!unknown && (host_address < base || host_address - base > ADDRESS_SPACE)))
		handled = false;
	else if (jit_is_dispatching(code))
		handled = bad_jump(context, host_address);
	else
		handled = bad_access(context, host_address, unknown ? 0xFFFFFFFF : (u32)(host_address - base));
	in_fault = false;
	return handled;
}

#endif
