/* Copyright (C) 2003 Dolphin Project.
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
 * Official SVN repository and contact information can be found at
 * http://code.google.com/p/dolphin-emu/ */

#include <retro_posix_source.h>

#include <string.h>

#include <features/features_cpu.h>
#include <libretro.h>
#include <streams/file_stream.h>

#if defined(__linux__) || defined(__FreeBSD__)
#include <sys/auxv.h>
#endif

#include "ppsspp_config.h"

#include "Common/CPUDetect.h"
#include "Common/CommonTypes.h"

CPUInfo cpu_info;

#if PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)

#if defined(_MSC_VER)
#include <intrin.h>
static void cpuid(u32 regs[4], u32 leaf)
{
#if _MSC_VER >= 1500
	__cpuidex((int *)regs, (int)leaf, 0);
#else
	__cpuid((int *)regs, (int)leaf);
#endif
}
#else
#include <cpuid.h>
static void cpuid(u32 regs[4], u32 leaf)
{
	__cpuid_count(leaf, 0, regs[0], regs[1], regs[2], regs[3]);
}
#endif

static void detect(void)
{
	const uint64_t simd = cpu_features_get();
	u32 regs[4];
	u32 last;
	bool amd;
	int family;

	cpu_info.bSSE3 = (simd & RETRO_SIMD_SSE3) != 0;
	cpu_info.bSSSE3 = (simd & RETRO_SIMD_SSSE3) != 0;
	cpu_info.bSSE4_1 = (simd & RETRO_SIMD_SSE4) != 0;
	cpu_info.bAVX = (simd & RETRO_SIMD_AVX) != 0;
	cpu_info.bAVX2 = (simd & RETRO_SIMD_AVX2) != 0;
	cpu_info.bLZCNT = (simd & RETRO_SIMD_LZCNT) != 0;

	/* It hasn't BMI. */
	cpuid(regs, 0);
	last = regs[0];
	amd = regs[1] == 0x68747541;  /* "Auth" */
	if (last < 7)
		return;
	cpuid(regs, 1);
	family = ((regs[0] >> 8) & 0xF) + ((regs[0] >> 20) & 0xFF);
	cpuid(regs, 7);
	cpu_info.bBMI1 = ((regs[1] >> 3) & 1) != 0;
	cpu_info.bBMI2 = ((regs[1] >> 8) & 1) != 0;
	/* Before Zen 3 they are. */
	cpu_info.bBMI2_fast = cpu_info.bBMI2 && (!amd || family >= 0x19);
}

#elif PPSSPP_ARCH(ARM) && !PPSSPP_ARCH(ARM64)

static void detect(void)
{
#if defined(__linux__)
	const unsigned long caps = getauxval(16);  /* AT_HWCAP */

	cpu_info.bHalf = ((caps >> 1) & 1) != 0;
	cpu_info.bVFPv4 = ((caps >> 16) & 1) != 0;
	cpu_info.bIDIVa = ((caps >> 17) & 1) != 0;
	/* Qualcomm's Krait has it but doesn't say so. */
	if (!cpu_info.bIDIVa)
	{
		char text[4096];
		RFILE *file = filestream_open("/proc/cpuinfo", RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
		int64_t size = file ? filestream_read(file, text, sizeof(text) - 1) : 0;

		if (file)
			filestream_close(file);
		text[size > 0 ? size : 0] = 0;
		if (strstr(text, "CPU implementer\t: 0x51") && (strstr(text, "CPU part\t: 0x04d") || strstr(text, "CPU part\t: 0x06f")))
			cpu_info.bIDIVa = true;
	}
#else
	cpu_info.bHalf = true;
#if defined(__ARM_ARCH_7S__)
	cpu_info.bVFPv4 = true;
	cpu_info.bIDIVa = true;
#endif
#endif
}

#elif PPSSPP_ARCH(RISCV64)

#if defined(__linux__)
/* The device tree has a list of names, with a NUL after each. */
static bool is_board(const char *names, size_t size, const char *name)
{
	const char *end = names + size;

	for (; names < end; names += strlen(names) + 1)
	{
		if (!strcmp(names, name))
			return true;
	}
	return false;
}

static void detect_board(void)
{
	char names[1024];
	RFILE *file = filestream_open("/sys/firmware/devicetree/base/compatible", RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
	int64_t size;

	if (!file)
		return;
	size = filestream_read(file, names, sizeof(names) - 1);
	filestream_close(file);
	if (size <= 0)
		return;
	names[size] = 0;

	/* A number of CPUs support a limited set of bitmanip. It's not all U74, so this goes by the
	 * SOC for now. */
	if (is_board(names, (size_t)size, "starfive,jh7110"))
	{
		cpu_info.RiscV_Zba = true;
		cpu_info.RiscV_Zbb = true;
	}
	if (is_board(names, (size_t)size, "spacemit,k1-x") || is_board(names, (size_t)size, "spacemit,k1"))
	{
		cpu_info.RiscV_Zba = true;
		cpu_info.RiscV_Zbb = true;
		cpu_info.RiscV_Zbc = true;
		cpu_info.RiscV_Zbs = true;
		cpu_info.RiscV_Zfh = true;
		cpu_info.RiscV_Zfhmin = true;
		cpu_info.RiscV_Zicond = true;
	}
}
#endif

static void detect(void)
{
	/* A bit for each letter. OpenBSD needs RV64GC. */
	unsigned long caps = (1 << ('I' - 'A')) | (1 << ('M' - 'A')) | (1 << 0) | (1 << ('F' - 'A')) | (1 << ('D' - 'A')) | (1 << ('C' - 'A'));

#if defined(__linux__)
	caps = getauxval(AT_HWCAP);
	detect_board();
#elif defined(__FreeBSD__)
	elf_aux_info(AT_HWCAP, &caps, sizeof(caps));
#endif
	cpu_info.RiscV_M = ((caps >> ('M' - 'A')) & 1) != 0;
	cpu_info.RiscV_A = ((caps >> ('A' - 'A')) & 1) != 0;
	cpu_info.RiscV_F = ((caps >> ('F' - 'A')) & 1) != 0;
	cpu_info.RiscV_D = ((caps >> ('D' - 'A')) & 1) != 0;
	cpu_info.RiscV_C = ((caps >> ('C' - 'A')) & 1) != 0;
	cpu_info.RiscV_V = ((caps >> ('V' - 'A')) & 1) != 0;
	/* As in RVA20U64, F means that it is there. */
	cpu_info.RiscV_Zicsr = cpu_info.RiscV_F;
}

#elif PPSSPP_ARCH(LOONGARCH64)

static void detect(void)
{
	/* https://github.com/torvalds/linux/blob/master/arch/loongarch/include/uapi/asm/hwcap.h */
	const unsigned long caps = getauxval(AT_HWCAP);

	cpu_info.LOONGARCH_CPUCFG   = true;
	cpu_info.LOONGARCH_LAM      = ((caps >> 1) & 1) != 0;
	cpu_info.LOONGARCH_UAL      = ((caps >> 2) & 1) != 0;
	cpu_info.LOONGARCH_FPU      = ((caps >> 3) & 1) != 0;
	cpu_info.LOONGARCH_LSX      = ((caps >> 4) & 1) != 0;
	cpu_info.LOONGARCH_LASX     = ((caps >> 5) & 1) != 0;
	cpu_info.LOONGARCH_CRC32    = ((caps >> 6) & 1) != 0;
	cpu_info.LOONGARCH_COMPLEX  = ((caps >> 7) & 1) != 0;
	cpu_info.LOONGARCH_CRYPTO   = ((caps >> 8) & 1) != 0;
	cpu_info.LOONGARCH_LVZ      = ((caps >> 9) & 1) != 0;
	cpu_info.LOONGARCH_LBT_X86  = ((caps >> 10) & 1) != 0;
	cpu_info.LOONGARCH_LBT_ARM  = ((caps >> 11) & 1) != 0;
	cpu_info.LOONGARCH_LBT_MIPS = ((caps >> 12) & 1) != 0;
	cpu_info.LOONGARCH_PTW      = ((caps >> 13) & 1) != 0;
}

#else

static void detect(void)
{
}

#endif

void cpu_info_detect(void)
{
	memset(&cpu_info, 0, sizeof(cpu_info));
	detect();
}
