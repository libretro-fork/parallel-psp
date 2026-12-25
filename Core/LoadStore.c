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

#include "Core/LoadStore.h"

static bool found(load_store_t *info, int size, bool is_write)
{
	info->size     = size;
	info->is_write = is_write;
	return true;
}

static bool none(load_store_t *info, int instruction_size)
{
	info->instruction_size = instruction_size;
	info->size             = 1;
	info->is_write         = false;
	return false;
}

bool load_store_arm64(u32 op, load_store_t *info)
{
	const u32 kind = (op >> 25) & 0xF;

	none(info, 4);
	if (kind != 0x4 && kind != 0x6 && kind != 0xC && kind != 0xE)
		return false;
	return found(info, 1 << (op >> 30), ((op >> 22) & 1) == 0);
}

bool load_store_riscv(u32 op, load_store_t *info)
{
	const int size = 1 << ((op >> 12) & 3);

	/* Compressed instructions have low bits 00, 01, or 10. */
	none(info, (op & 3) == 3 ? 4 : 2);
	switch (op & 0x7F)
	{
	case 0x03:    /* LOAD, LOAD-FP */
	case 0x07:
		return found(info, size, false);
	case 0x23:    /* STORE, STORE-FP */
	case 0x27:
		return found(info, size, true);
	}

	switch (op & 0x6003)
	{
	case 0x4000:  /* C.LW, C.SW and with SP */
	case 0x4002:
		return found(info, 4, (op & 0x8000) != 0);
	case 0x6000:  /* C.LD, C.SD */
	case 0x6002:
	case 0x2000:  /* C.FLD, C.FSD */
	case 0x2002:
		return found(info, 8, (op & 0x8000) != 0);
	}
	return false;
}

bool load_store_loongarch(u32 op, load_store_t *info)
{
	const u32 kind = (op >> 22) & 0xF;

	none(info, 4);
	switch (op >> 26)
	{
	case 0x0A:
		/* fld.s, fst.s, fld.d, fst.d */
		if (kind >= 12)
			return found(info, kind >= 14 ? 8 : 4, (kind & 1) != 0);
		/* ld, st and ld without a sign, each for b, h, w, d */
		return found(info, 1 << (kind & 3), (kind >> 2) == 1);
	case 0x0B:
		/* vld, vst */
		return kind < 2 && found(info, 16, kind == 1);
	case 0x0C:
		/* vldrepl.w */
		return ((op >> 20) & 0x3F) == 0x02 && found(info, 4, false);
	}
	return false;
}
