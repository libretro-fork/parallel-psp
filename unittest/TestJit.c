/* Copyright (c) 2012- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include "ppsspp_config.h"

#include "Common/CommonFuncs.h"
#include "Core/Config.h"
#include "Core/MIPS/JitCommon/JitC.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/MIPSTables.h"
#include "Core/MIPS/MIPSVFPUUtils.h"
#include "Core/MemMapC.h"
#include "Core/Core.h"
#include "Core/System.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/HLEC.h"
#include "unittest/UnitTest.h"

static void UnitTestTerminator(void)
{
	/* Bails out of jit so we can time things. */
	SET_CORE_STATE(CORE_POWERDOWN);
	hleSkipDeadbeef();
}

static const HLEFunction UnitTestFakeSyscalls[] = {
	{0x1234BEEF, &UnitTestTerminator, "UnitTestTerminator"},
};

/* From the start of the program until the system call */
static void run_program(void *arg)
{
	(void)arg;
	currentMIPS->pc = PSP_GetUserMemoryBase();
	SET_CORE_STATE(CORE_RUNNING_CPU);
	while (CORE_STATE() == CORE_RUNNING_CPU)
		mips_run_until(1000000);
}

static double ExecCPUTest(void)
{
	double speed;

	if (jit_exists())
	{
		currentMIPS->pc = PSP_GetUserMemoryBase();
		jit_compile_at_pc();
	}

	speed = calls_per_second(run_program, NULL, 0.5, 1000);

	if (jit_exists())
		jit_clear();

	return speed;
}

static void SetupJitHarness(void)
{
	/* We register a syscall so we have an easy way to finish the test. */
	RegisterHLEModule("UnitTestFakeSyscalls", ARRAY_SIZE(UnitTestFakeSyscalls), UnitTestFakeSyscalls);

	/* This is pretty much the bare minimum required to setup jit. */
	SET_CORE_STATE(CORE_RUNNING_CPU);
	currentMIPS = &mipsr4k;
	g_MemorySize = RAM_NORMAL_SIZE;

	mem_map_init(false);
	mips_reset(CPU_CORE_INTERPRETER);
	coretiming_init();
}

static void DestroyJitHarness(void)
{
	/* Clear our custom module out to be safe. */
	HLEShutdown();
	coretiming_shutdown();
	mips_shutdown();
	mem_map_shutdown();
	SET_CORE_STATE(CORE_POWERDOWN);
	currentMIPS = NULL;
}

/* Code that changes is compiled again, also when it's another block that jumps there. */
static bool TestChangedCode(int core)
{
	const u32 base = PSP_GetUserMemoryBase();
	u32 *p = (u32 *)GetPointerOrException(base);
	const u32 syscall = hle_syscall_op_by_name("UnitTestFakeSyscalls", "UnitTestTerminator");
	bool good;
	int n;

	/* addiu a0, a0, 1; j +0x40; nop. There: addiu v0, zero, n; syscall. Several times, so that they are linked. */
	p[0] = MIPS_MAKE_ADDIU(MIPS_REG_A0, MIPS_REG_A0, 1);
	p[1] = MIPS_MAKE_J(base + 0x40);
	p[2] = MIPS_MAKE_NOP();
	p[0x11] = MIPS_MAKE_J(base + 0x80);
	p[0x12] = MIPS_MAKE_NOP();
	p[0x20] = syscall;
	p[0x21] = MIPS_MAKE_JR_RA();
	p[0x22] = MIPS_MAKE_NOP();

	mips_set_core(core);
	good = true;
	for (n = 1; n <= 6; ++n)
	{
		int i;

		p[0x10] = MIPS_MAKE_ADDIU(MIPS_REG_V0, MIPS_REG_ZERO, n);
		jit_invalidate(base + 0x40, 4);
		for (i = 0; i < 3; ++i)
		{
			run_program(NULL);
		}
		if (currentMIPS->r[MIPS_REG_V0] != (u32)n)
		{
			printf("Core %d: changed code gives %d, not %d\n", core, currentMIPS->r[MIPS_REG_V0], n);
			good = false;
		}
	}
	return good;
}

bool TestJit(void)
{
	static const int cores[] = { CPU_CORE_INTERPRETER, CPU_CORE_IR_INTERPRETER, CPU_CORE_JIT };
	double jit_speed, ir_speed, interp_speed;
	bool ok;
	u32 *p;
	int i;
	size_t j;

	/* The sequence under test, assembled ahead. */
	static const struct {
		u32 op;
		const char *text;
	} lines[] = {
		{ 0x3C018910, "lui at, 0x8910" },
		{ 0xF008A480, "vmmul.q M000, M100, M200" },
		{ 0xF8200000, "sv.q C000, 0x0(at)" },
		{ 0xF8200010, "sv.q C000, 0x10(at)" },
		{ 0xF8200020, "sv.q C000, 0x20(at)" },
		{ 0xF8200030, "sv.q C000, 0x30(at)" },
	};

	SetupJitHarness();

	g_Config.bFastMemory = true;
	currentMIPS->pc = PSP_GetUserMemoryBase();
	p = (u32 *)GetPointerOrException(currentMIPS->pc);

	for (i = 0; i < 100; ++i)
	{
		size_t j;

		for (j = 0; j < ARRAY_SIZE(lines); ++j)
			*p++ = lines[j].op;
	}

	*p++ = hle_syscall_op_by_name("UnitTestFakeSyscalls", "UnitTestTerminator");
	*p++ = MIPS_MAKE_BREAK(1);
	*p++ = MIPS_MAKE_JR_RA();

	for (j = 0; j < ARRAY_SIZE(lines); ++j)
		printf("%s\n", lines[j].text);
	printf("\n");

	interp_speed = ExecCPUTest();
	mips_set_core(CPU_CORE_IR_INTERPRETER);
	ir_speed = ExecCPUTest();
	mips_set_core(CPU_CORE_JIT);
	jit_speed = ExecCPUTest();
	printf("Jit was %fx faster than interp, IR was %fx faster.\n\n", jit_speed / interp_speed, ir_speed / interp_speed);

	ok = jit_speed >= interp_speed;
	for (i = 0; i < 3; i++)
		ok = TestChangedCode(cores[i]) && ok;

	DestroyJitHarness();

	return ok;
}
