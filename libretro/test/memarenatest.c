/* The memory of the guest and its mirrors: Common/MemArena.c */

#include <stdio.h>
#include <string.h>

#include "ppsspp_config.h"
#include "Common/LogC.h"
#include "Common/MemArena.h"

#define SCRATCHPAD 0x4000
#define VRAM       0x200000
#define RAM        0x1F00000

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL: memarenatest: line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static bool        log_enabled = false;
bool              *g_bLogEnabledSetting = &log_enabled;
retro_atomic_int_t g_log[LOG_NUMBER_OF_LOGS];
void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }

static void test_arena(int number)
{
	/* An address, how much and which memory. The kernel's mirrors are masked away in 32 bits. */
	static const struct
	{
		u32 address;
		u32 size;
		int memory;
	} views[] =
	{
		{ 0x00010000, SCRATCHPAD, 0 }, { 0x04000000, VRAM, 1 }, { 0x04200000, VRAM, 1 }, { 0x04600000, VRAM, 1 },
		{ 0x08000000, RAM, 2 }, { 0x09F00000, 0x100000, 3 }
#if PPSSPP_ARCH(64BIT)
		, { 0x40010000, SCRATCHPAD, 0 }, { 0x44000000, VRAM, 1 }, { 0x48000000, RAM, 2 }, { 0x88000000, RAM, 2 },
		{ 0xC9F00000, 0x100000, 3 }
#endif
	};
	const int count = (int)(sizeof(views) / sizeof(views[0]));
	size_t offsets[4];
	size_t total;
	u8 *base;
	int i, k;

	offsets[0] = 0;
	offsets[1] = mem_arena_round(SCRATCHPAD);
	offsets[2] = offsets[1] + mem_arena_round(VRAM);
	offsets[3] = offsets[2] + mem_arena_round(RAM);
	total      = offsets[3] + mem_arena_round(0x100000);
	CHECK(mem_arena_open(total));
	base = mem_arena_base();
	CHECK(base != NULL);
	if (!base)
		return;
#if PPSSPP_ARCH(ARM64)
	CHECK(((uintptr_t)base & 0xFFFFFFFF) == 0);
#endif
	for (i = 0; i < count; i++)
		CHECK(mem_arena_map(offsets[views[i].memory], views[i].size, base + views[i].address));
	if (failures)
		return;

	/* New memory is empty, and the same in all views of it. */
	for (i = 0; i < count; i++)
	{
		u8 *first = base + views[i].address;
		u8 *last  = first + views[i].size - 1;

		for (k = 0; k < i && views[k].memory != views[i].memory; k++)
			;
		CHECK(*first == (k < i ? 0x10 + k : 0) && *last == (k < i ? 0x80 + k : 0));
		if (k == i)
		{
			*first = (u8)(0x10 + i);
			*last  = (u8)(0x80 + i);
		}
	}
	/* What is mapped stays so. */
	if (number == 0)
	{
		mem_arena_unmap(offsets[1], VRAM, base + 0x04200000);
		CHECK(base[0x04000000] == 0x11 && base[0x04600000] == 0x11);
		CHECK(mem_arena_map(offsets[1], VRAM, base + 0x04200000) && base[0x04200000] == 0x11);
	}
	for (i = 0; i < count; i++)
		mem_arena_unmap(offsets[views[i].memory], views[i].size, base + views[i].address);
	mem_arena_close();
	CHECK(mem_arena_base() == NULL);
}

int main(void)
{
	int i;

	for (i = 0; i < 20; i++)
		test_arena(i);
	printf("memarenatest: %d failures\n", failures);
	return failures ? 1 : 0;
}
