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

#include "Common/CommonTypes.h"
#include "Core/CoreC.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemMapC.h"

/* What isn't in memory is said, and the game stopped if it can't be ignored. The size is 0 where it isn't known. */
static bool check_address(u32 address, u32 size, int type)
{
	if (IsValidAddress(address))
		return true;
	Core_MemoryException(address, size, mips_pc(), type, NULL);
	return false;
}

u8 *GetPointerWriteOrException(u32 address)
{
	return check_address(address, 0, MEMORY_EXCEPTION_WRITE_BLOCK) ? GetPointerWriteUnchecked(address) : NULL;
}

const u8 *GetPointerOrException(u32 address)
{
	return check_address(address, 0, MEMORY_EXCEPTION_READ_BLOCK) ? GetPointerUnchecked(address) : NULL;
}

/* TODO: Adjust reported address to the end of the range? */
static bool check_range(u32 address, u32 size, int type)
{
	if (!check_address(address, 0, type))
		return false;
	if (!IsValidRange(address, size))
	{
		Core_MemoryException(address, size, mips_pc(), type, NULL);
		return false;
	}
	PrepareVideoMemoryAccess(address, size);
	return true;
}

u8 *GetPointerWriteRangeOrException(u32 address, u32 size)
{
	return check_range(address, size, MEMORY_EXCEPTION_WRITE_BLOCK) ? GetPointerWriteUnchecked(address) : NULL;
}

const u8 *GetPointerRangeOrException(u32 address, u32 size)
{
	return check_range(address, size, MEMORY_EXCEPTION_READ_BLOCK) ? GetPointerUnchecked(address) : NULL;
}

bool IsRAMAddress(u32 address)
{
	return (address & 0x3E000000) == 0x08000000 || ((address & 0x3FFFFFFF) >= 0x08000000 && (address & 0x3FFFFFFF) < 0x08000000 + g_MemorySize);
}

/* It is mirrored with the kernel bit (0x80000000) and the uncached bit (0x40000000), as RAM is (see MemMap.cpp). */
bool IsScratchpadAddress(u32 address)
{
	return (address & ~(0xC0000000 | (SCRATCHPAD_SIZE - 1))) == 0x00010000;
}

u8 ReadOrException_U8(u32 address)
{
	return check_address(address, 1, MEMORY_EXCEPTION_READ_WORD) ? ReadUnchecked_U8(address) : 0;
}

u16 ReadOrException_U16(u32 address)
{
	return check_address(address, 2, MEMORY_EXCEPTION_READ_WORD) ? ReadUnchecked_U16(address) : 0;
}

u32 ReadOrException_U32(u32 address)
{
	return check_address(address, 4, MEMORY_EXCEPTION_READ_WORD) ? ReadUnchecked_U32(address) : 0;
}

void WriteOrException_U8(u8 data, u32 address)
{
	if (check_address(address, 1, MEMORY_EXCEPTION_WRITE_WORD))
		WriteUnchecked_U8(data, address);
}

void WriteOrException_U16(u16 data, u32 address)
{
	if (check_address(address, 2, MEMORY_EXCEPTION_WRITE_WORD))
		WriteUnchecked_U16(data, address);
}

void WriteOrException_U32(u32 data, u32 address)
{
	if (check_address(address, 4, MEMORY_EXCEPTION_WRITE_WORD))
		WriteUnchecked_U32(data, address);
}
