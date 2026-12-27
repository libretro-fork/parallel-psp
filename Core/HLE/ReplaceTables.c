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

#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/LogC.h"
#include "Core/CompatFlags.h"
#include "Core/HLE/FuncHashes.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/HLE/sceDisplay.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MIPS/MIPSCode.h"
#include "Core/MemMapC.h"
#include "GPU/GPUC.h"
#include "GPU/ge_constants.h"

#define REG(name) (currentMIPS->r[MIPS_REG_##name])
#define PARAM(n)  (currentMIPS->r[MIPS_REG_A0 + (n)])

/* A screen of 512 * 272. */
#define FRAME_16   0x00044000
#define FRAME_8888 0x00088000

/* What a slow function does at once, for other threads to run in between. */
#define SLICE_SIZE 32768

/* Pairs. Key is an address, value the instruction that was there. */
static uid_list_t replaced;
/* Pairs of an address and our instruction, while they are out for a save state. */
static uid_list_t taken_out;

/* In Star Ocean's clearing of the framebuffer, whose result is uploaded instead. */
static bool memset_without_gpu;

static u32 marvelalliance1_dst;
static u32 marvelalliance1_size;
static u32 openseason_first_write;

/* These have to be pretty accurate, as they are libc's. The cycles are guesses. */

/* The GPU's part of a copy that may be of a framebuffer or a video frame: true if it did all of it. Some games
 * copy executable code, where the jit's instructions have to go first. */
static bool gpu_copies(u32 dest, u32 src, u32 bytes)
{
	bool done = false;

	mips_invalidate_icache_now(src, bytes);
	if (IsVRAMAddress(dest) || IsVRAMAddress(src))
		done = gpu_memory_copy(dest, src, bytes);
	gpu_notify_video_copy(dest, src, bytes);
	return done;
}

static int replace_memcpy(void)
{
	const u32 dest  = PARAM(0);
	const u32 src   = PARAM(1);
	const u32 bytes = PARAM(2);

	if (!bytes)
	{
		REG(V0) = dest;
		return 10;
	}

	if (!gpu_copies(dest, src, bytes))
	{
		u8 *to         = GetPointerWriteRangeOrException(dest, bytes);
		const u8 *from = GetPointerRangeOrException(src, bytes);

		if (!to || !from) {} /* Already logged. */
		else if (MIN(dest, src) + bytes > MAX(dest, src))
		{
			/* Overlap.  Star Ocean breaks if it's not handled in 16 bytes blocks. */
			const u32 blocks = bytes & ~0x0fU;
			u32 i;

			for (i = 0; i < blocks; i += 0x10)
			{
				u8 block[0x10];

				memcpy(block, from + i, sizeof(block));
				memcpy(to + i, block, sizeof(block));
			}
			for (; i < bytes; i++)
				to[i] = from[i];
		}
		else
			memcpy(to, from, bytes);
	}
	REG(V0) = dest;
	return 10 + bytes / 4;
}

static int replace_memcpy_jak(void)
{
	const u32 dest = PARAM(0);
	const u32 src  = PARAM(1);
	u32 bytes      = PARAM(2);
	bool sliced    = false;

	if (!bytes)
	{
		REG(V0) = dest;
		return 5;
	}

	if (!gpu_copies(dest, src, bytes))
	{
		u8 *to;
		const u8 *from;

		/* This is a very slow func.  To avoid thread blocking, do a slice at a time.
		 * Avoiding exactly 512 * 272 * 4 to detect videos, though. */
		if (bytes > SLICE_SIZE && bytes != FRAME_8888 && !psp_compat_flags()->DisableMemcpySlicing)
		{
			bytes  = SLICE_SIZE;
			sliced = true;
		}
		to   = GetPointerWriteRangeOrException(dest, bytes);
		from = GetPointerRangeOrException(src, bytes);
		/* Jak style overlap. */
		if (to && from)
		{
			u32 i;
			for (i = 0; i < bytes; i++)
				to[i] = from[i];
		}
	}

	if (sliced)
	{
		REG(A0) += SLICE_SIZE;
		REG(A1) += SLICE_SIZE;
		REG(A2) -= SLICE_SIZE;
		/* Negative causes the function to be run again for the next slice. */
		return 5 + (int)bytes * -8 + 2;
	}

	/* Jak relies on more registers coming out right than the ABI specifies.
	 * See the disassembly of the function for the explanations for these...
	 * Even after slicing, this ends up correct. */
	REG(T0) = 0;
	REG(A0) = -1;
	REG(A2) = 0;
	REG(A3) = dest + bytes;
	REG(V0) = dest;
	return 5 + bytes * 8 + 2; /* A byte copy loop.. */
}

static int move(u32 bytes)
{
	const u32 dest = PARAM(0);
	const u32 src  = PARAM(1);

	if (bytes && !gpu_copies(dest, src, bytes))
	{
		u8 *to         = GetPointerWriteRangeOrException(dest, bytes);
		const u8 *from = GetPointerRangeOrException(src, bytes);

		if (to && from)
			memmove(to, from, bytes);
	}
	REG(V0) = dest;
	return 10 + bytes / 4;
}

static int replace_memmove(void)  { return move(PARAM(2)); }
static int replace_memcpy16(void) { return move(PARAM(2) * 16); }

static int replace_memcpy_swizzled(void)
{
	const u32 dest  = PARAM(0);
	const u32 src   = PARAM(1);
	const u32 pitch = PARAM(2);
	const u32 h     = PARAM(4);
	u8 *to;
	const u8 *from;

	if (IsVRAMAddress(src))
		gpu_read_back(src, pitch * h);

	to   = GetPointerWriteRangeOrException(dest, pitch * h);
	from = GetPointerRangeOrException(src, pitch * h);
	if (to && from)
	{
		u32 x, y;
		int n;

		for (y = 0; y < h; y += 8, from += 8 * pitch)
			for (x = 0; x < pitch; x += 16)
			{
				const u8 *line = from + x;

				for (n = 0; n < 8; n++, line += pitch, to += 16)
					memcpy(to, line, 16);
			}
	}

	REG(V0) = 0;
	return 10 + (pitch * h) / 4;
}

static bool gpu_sets(u32 dest, u8 value, u32 bytes)
{
	return IsVRAMAddress(dest) && !memset_without_gpu && gpu_memory_set(dest, value, bytes);
}

static void set(u32 dest, u8 value, u32 bytes)
{
	u8 *to = GetPointerWriteRangeOrException(dest, bytes);

	if (to)
		memset(to, value, bytes);
}

static int replace_memset(void)
{
	const u32 dest  = PARAM(0);
	const u8 value  = (u8)PARAM(1);
	const u32 bytes = PARAM(2);

	if (!gpu_sets(dest, value, bytes) && bytes)
		set(dest, value, bytes);
	REG(V0) = dest;
	return 10 + bytes / 4;
}

static int replace_memset_jak(void)
{
	const u32 dest  = PARAM(0);
	const u8 value  = (u8)PARAM(1);
	const u32 bytes = PARAM(2);

	if (!bytes)
	{
		REG(V0) = dest;
		return 5;
	}

	if (!gpu_sets(dest, value, bytes))
	{
		/* This is a very slow func.  To avoid thread blocking, do a slice at a time. */
		if (bytes > SLICE_SIZE && !psp_compat_flags()->DisableMemcpySlicing)
		{
			set(dest, value, SLICE_SIZE);
			REG(A0) += SLICE_SIZE;
			REG(A2) -= SLICE_SIZE;
			/* This is approximate, and must be a negative value.
			 * Negative causes the function to be run again for the next slice. */
			return 5 + SLICE_SIZE * -6 + 2;
		}
		set(dest, value, bytes);
	}

	/* Even after slicing, this ends up correct. */
	REG(T0) = dest + bytes;
	REG(A2) = -1;
	REG(A3) = -1;
	REG(V0) = dest;
	return 5 + bytes * 6 + 2;
}

/* The hooks. They let a function find in memory what the GPU drew, or give the GPU what one wrote. */

/* The address that the function at PC loads with a lui and a lw or ori, at those offsets. */
static bool static_address(u32 *address, s32 lui_offset, s32 lw_offset)
{
	const u32 upper = mips_instruction_at(currentMIPS->pc + lui_offset, true);
	u32 lower;

	if (upper != (u32)MIPS_MAKE_LUI(MIPS_GET_RT(upper), upper & 0xffff))
		return false;
	lower = mips_instruction_at(currentMIPS->pc + lw_offset, true);
	if (lower != (u32)MIPS_MAKE_LW(MIPS_GET_RT(lower), MIPS_GET_RS(lower), lower & 0xffff) &&
			lower != (u32)MIPS_MAKE_ORI(MIPS_GET_RT(lower), MIPS_GET_RS(lower), lower & 0xffff))
		return false;
	*address = ((upper & 0xffff) << 16) + (s16)(lower & 0xffff);
	return true;
}

/* What is at that address, and whether there is something. */
static bool static_value(u32 *value, s32 lui_offset, s32 lw_offset)
{
	u32 address;

	if (!static_address(&address, lui_offset, lw_offset) || !IsValid4AlignedAddress(address))
		return false;
	*value = ReadUnchecked_U32(address);
	return true;
}

static bool gp_address(u32 *address, s32 offset)
{
	const u32 op = mips_instruction_at(currentMIPS->pc + offset, true);

	if (MIPS_GET_RS(op) != MIPS_REG_GP)
		return false;
	*address = REG(GP) + (s16)(op & 0xffff);
	return true;
}

/* Where a function's framebuffer is. Many are given other addresses at times. */
static int read_back(u32 fb_address, u32 size)
{
	if (IsVRAMAddress(fb_address))
		gpu_read_back(fb_address, size);
	return 0;
}

/* Those that have it in a register. */
#define READ_BACK(name, reg, size) \
	static int name(void) { return read_back(REG(reg), size); }

READ_BACK(ff1_battle_effect,                            A1, FRAME_8888)
READ_BACK(dissidia_recordframe_avi,                     A1, FRAME_16)
READ_BACK(narisokonai_download_frame,                   V0, FRAME_16)
READ_BACK(kirameki_school_life_download_frame,          A2, FRAME_8888)
READ_BACK(orenoimouto_download_frame,                   A4, FRAME_8888)
READ_BACK(sakurasou_download_frame,                     V0, FRAME_8888)
READ_BACK(suikoden1_and_2_download_frame_1,             S4, FRAME_8888)
READ_BACK(suikoden1_and_2_download_frame_2,             S2, FRAME_8888)
READ_BACK(kagaku_no_ensemble_download_frame,            V0, FRAME_8888)
READ_BACK(soranokiseki_fc_download_frame,               A2, FRAME_16)
READ_BACK(bokunonatsuyasumi4_download_frame,            A3, FRAME_16)
READ_BACK(kankabanchoutbr_download_frame,               A1, FRAME_16)
READ_BACK(orenoimouto_download_frame_2,                 A4, FRAME_8888)
READ_BACK(rewrite_download_frame,                       A0, FRAME_8888)
READ_BACK(kudwafter_download_frame,                     A0, FRAME_8888)
READ_BACK(kumonohatateni_download_frame,                A0, FRAME_8888)
READ_BACK(otomenoheihou_download_frame,                 A0, FRAME_8888)
READ_BACK(grisaianokajitsu_download_frame,              A0, FRAME_8888)
READ_BACK(kokoroconnect_download_frame,                 A3, FRAME_8888)
READ_BACK(toheart2_download_frame,                      A1, FRAME_16)
READ_BACK(toheart2_download_frame_2,                    A0, FRAME_8888)
READ_BACK(flowers_download_frame,                       A0, FRAME_8888)
READ_BACK(utawarerumono_download_frame,                 A0, FRAME_8888)
READ_BACK(photokano_download_frame,                     A1, FRAME_8888)
READ_BACK(photokano_download_frame_2,                   A1, FRAME_8888)
READ_BACK(gakuenheaven_download_frame,                  A0, FRAME_8888)
READ_BACK(youkosohitsujimura_download_frame,            V0, FRAME_8888)
READ_BACK(sdgundamggenerationportable_download_frame,   A3, FRAME_8888)
READ_BACK(littlebustersce_download_frame,               A0, FRAME_8888)
READ_BACK(shinigamitoshoujo_download_frame,             S2, FRAME_8888)
READ_BACK(unendingbloodycall_download_frame,            T3, FRAME_8888)

/* The one of two that isn't drawn to, whose index is loaded at that offset. */
static int read_back_other(s32 lui_offset, s32 lw_offset, s32 index_offset)
{
	u32 info, load, index;

	if (!static_value(&info, lui_offset, lw_offset))
		return 0;
	load = mips_instruction_at(currentMIPS->pc + index_offset, true);
	if (load != (u32)MIPS_MAKE_LW(MIPS_GET_RT(load), MIPS_GET_RS(load), load & 0xffff))
		return 0;
	info += (s16)(load & 0xffff);
	if (!IsValid4AlignedAddress(info))
		return 0;
	index = (ReadUnchecked_U32(info) + 1) & 1;
	if (IsRAMAddress(REG(A1)))
		gpu_read_back(0x04000000 + FRAME_16 * index, FRAME_16);
	return 0;
}

static int brandish_download_frame(void)         { return read_back_other(0x2c, 0x30, 0x38); }
static int soranokiseki_sc_download_frame(void)  { return read_back_other(0x28, 0x2C, 0x34); }

/* One whose address and format are on the stack. */
static int read_back_stacked(s32 address_offset, s32 format_offset)
{
	const u32 fb_address = ReadUnchecked_U32(REG(SP) + address_offset);
	const u32 fmt        = ReadUnchecked_U32(REG(SP) + format_offset);

	if (fmt <= GE_FORMAT_8888)
		read_back(fb_address, fmt == GE_FORMAT_8888 ? FRAME_8888 : FRAME_16);
	return 0;
}

static int sd_gundam_g_generation_download_frame(void) { return read_back_stacked(8, 4); }
static int rezel_cross_download_frame(void)            { return read_back_stacked(0x1C, 0x14); }

static int omertachinmokunookitethelegacy_download_frame(void)
{
	return read_back(ReadUnchecked_U32(REG(SP) + 4), FRAME_16);
}

static int danganronpa2_1_download_frame(void) { return read_back(REG(V0) + (REG(V1) & ~3U), FRAME_8888); }
static int danganronpa2_2_download_frame(void) { return read_back(REG(V0) + (REG(V1) & ~3U), FRAME_8888); }
static int danganronpa1_1_download_frame(void) { return read_back(REG(A5) + (REG(V0) & ~3U), FRAME_8888); }

static int danganronpa1_2_download_frame(void)
{
	const u32 op = mips_instruction_at(currentMIPS->pc + 0x8, true);

	return read_back(currentMIPS->r[MIPS_GET_RD(op)] + (REG(V0) & ~3U), FRAME_8888);
}

static int atvoffroadfurypro_download_frame(void)          { return read_back(REG(S2), (REG(S4) >> 3) * REG(S3)); }
static int atvoffroadfuryblazintrails_download_frame(void) { return read_back(REG(S5), (REG(S3) >> 3) * REG(S2)); }
static int atvoffroadfuryprodemo_download_frame(void)
{
	return read_back(REG(S5), ((REG(A0) + REG(A1)) >> 3) * REG(S2));
}

static int godseaterburst_blit_texture(void)
{
	u32 texture, info;

	/* Only if there's no texture. */
	if (static_value(&texture, 0x000c, 0x0030) && !texture &&
			static_value(&info, 0x01d0, 0x01d4) && IsValid4AlignedAddress(info))
		read_back(ReadUnchecked_U32(info), FRAME_16);
	return 0;
}

static int godseaterburst_depthmask_5551(void)
{
	/* This function copies the 5551 framebuffer to a temporary, generating alpha based on depth.
	 * Depth is optional, in which case all pixels get full alpha.
	 * Called when your avatar changes to screenshot for save data. */
	const u32 color = REG(A1);
	const u32 depth = REG(T2);
	const u32 size  = REG(A2) * REG(T1);

	if (!IsVRAMAddress(color) || !IsValidRange(color, size))
		return 0;
	if (depth)
	{
		if (!IsValidRange(depth, size))
			return 0;
		/* Depth download required, or it won't work and will be transparent.
		 * The offset is added to read from the linearized mirror. */
		gpu_copy_onto_itself(depth + 0x00200000, size, true);
	}
	gpu_read_back(color, size);
	return 0;
}

static int hexyzforce_monoclome_thread(void)
{
	u32 fb_address;

	if (static_value(&fb_address, -4, 0))
		read_back(fb_address, FRAME_8888);
	return 0;
}

static int starocean_write_stencil(void)
{
	if (IsVRAMAddress(REG(T7)))
		gpu_write_stencil(REG(T7), FRAME_8888);
	return 0;
}

static int topx_create_saveicon(void)
{
	if (IsVRAMAddress(REG(V0)))
		gpu_copy_onto_itself(REG(V0), FRAME_16, false);
	return 0;
}

static int growlanser_create_saveicon(void)
{
	const u32 fb_address = ReadUnchecked_U32(REG(SP) + 4);
	const u32 fmt        = ReadUnchecked_U32(REG(SP));

	if (IsVRAMAddress(fb_address) && fmt <= GE_FORMAT_8888)
		gpu_copy_onto_itself(fb_address, fmt == GE_FORMAT_8888 ? FRAME_8888 : FRAME_16, false);
	return 0;
}

static int motorstorm_download_frame(void)
{
	if (IsValid4AlignedAddress(REG(A1) + 0x18))
		read_back(ReadUnchecked_U32(REG(A1) + 0x18), FRAME_8888);
	return 0;
}

static int motorstorm_pixel_read(void)
{
	const u32 info = REG(A0) + 0x18;

	/* The address, height and stride. */
	if (IsValidRange(info, 0x20))
		gpu_read_back(ReadUnchecked_U32(info), ReadUnchecked_U16(info + 0xE) * ReadUnchecked_U16(info + 0x10));
	return 0;
}

static int zettai_hero_update_minimap_tex(void)
{
	/* The function's last store may change the texture, too little for the hash to see. */
	const s32 offset   = (s16)(mips_instruction_at(currentMIPS->pc + 4, true) & 0xffff);
	const u32 texture  = REG(A0) + offset;
	const u32 address  = REG(V1) + offset;
	const u32 size     = 64 * 64;

	if (IsValidRange(texture, size) && address >= texture && address < texture + size &&
			ReadUnchecked_U8(address) != REG(A3))
		gpu_texture_rewritten(texture, size);
	return 0;
}

static int write_color(u32 fb_address)
{
	if (IsVRAMAddress(fb_address))
		gpu_write_color(fb_address, FRAME_8888);
	return 0;
}

static int tonyhawkp8_upload_tutorial_frame(void) { return write_color(REG(A0)); }
static int mytranwars_upload_frame(void)          { return write_color(REG(S0)); }

static int persona_download_frame(void)
{
	/* Function at 0886665C in US version (Persona 1)
	 * Function at 08807DC4 in EU version (Persona 2)
	 * Depending on a global (curframe kind of thing), this either reads from
	 * 0x04088000 or 0x04000000 (the two addresses are hardcoded).
	 * We'd have to do some gnarly stuff to get this address, so let's just download both. */
	gpu_read_back(0x04000000, FRAME_8888);
	gpu_read_back(0x04088000, FRAME_8888);
	return 0;
}

static int steinsgate_download_frame(void)
{
	u32 offset;

	if (static_value(&offset, 0x1C, 0x20))
		read_back(0x04000000 + offset, FRAME_8888);
	return 0;
}

static int infinity_download_frame(void)
{
	/* There are a few games that share this same function.
	 * The hash matches, but due to relocations, the addresses it references differ.
	 * Because of this, the address, even though hardcoded, has to be fetched from the function. */
	u32 magic;

	/* Not sure why it was done like this, but that's what the actual function does. */
	if (static_value(&magic, 0x08, 0x1C))
		gpu_read_back((magic & 1) ? 0x04000000 : 0x04088000, FRAME_8888);
	return 0;
}

static int takuyo_download_frame(void)
{
	/* The address is hardcoded. */
	gpu_read_back(0x04088000, FRAME_8888);
	return 0;
}

/* Offsets in comments are valid for the US version of "KINGDOM HEARTS Birth by Sleep".
 * Function at 0x0881EF68 */
static int kingdomhearts_download_frame(void)
{
	const u32 pc = currentMIPS->pc;
	/* The function at 0x08821EB0, which returns the framebuffer's offset. */
	const u32 get_offset = mips_jump_target(pc + 0x5C);
	u32 index, table, lui, addiu, magic_address, magic, offset;

	if (get_offset == INVALIDTARGET)
		return 0;
	/* 0x08821E90-0x08821E98 */
	if (!static_value(&index, get_offset - pc, get_offset + 0x04 - pc) || index > 2)
		return 0;

	lui   = mips_instruction_at(get_offset + 0x08, true); /* 0x08821EB8 */
	addiu = mips_instruction_at(get_offset + 0x10, true); /* 0x08821EC0 */
	if (lui != (u32)MIPS_MAKE_LUI(MIPS_REG_A1, lui & 0xFFFF) ||
			addiu != (u32)MIPS_MAKE_ADDIU(MIPS_REG_A1, MIPS_REG_A1, addiu & 0xFFFF))
		return 0;
	table = ((lui & 0xFFFF) << 16) + (s16)(addiu & 0xFFFF);
	if (!IsValidRange(table, 12))
		return 0;
	offset = ReadUnchecked_U32(table + index * 4); /* 0x08821E98-0x08821EB0 */

	/* 0x0881EF70, 0x0881EF78 */
	if (!static_address(&magic_address, 0x08, 0x10) || !IsValid4AlignedAddress(magic_address))
		return 0;
	magic = ReadUnchecked_U32(magic_address);
	if (!IsValidAddress(magic + 0x50))
		return 0;

	/* That is the bytes per pixel, by a guess. 0x0881EFE0, branch at 0x0881EFE8, s3 set at 0x0881EFB8.
	 * The base is set in 0x0880C458, and doesn't seem to be overwritten ever. */
	return read_back(0x04000000 + offset, ReadUnchecked_U8(magic + 0x50) == 2 ? FRAME_16 : FRAME_8888);
}

static int katamari_render_check(void)
{
	u32 fb_address, info, size_info;

	if (!IsValidRange(REG(A0) + 0x3C, 8))
		return 0;
	fb_address = ReadUnchecked_U32(REG(A0) + 0x3C);
	info       = ReadUnchecked_U32(REG(A0) + 0x40);
	if (!IsVRAMAddress(fb_address) || !IsValid4AlignedRange(info, 0x10))
		return 0;
	size_info = ReadUnchecked_U32(info + 0x0C);
	if (IsValidRange(size_info, 0x10))
	{
		/* These are the values it uses to control the loop.
		 * Width in memory appears to be stride / 8. */
		const u32 stride = ReadUnchecked_U16(size_info + 0x08) * 8;
		/* Height in memory is also divided by 8 (but this one isn't hardcoded.) */
		const u32 lines  = ReadUnchecked_U16(size_info + 0x0A);
		/* For some reason this is the number of blocks less 1. */
		const u32 blocks = ReadUnchecked_U8(info + 0x08) + 1;

		gpu_read_back(fb_address, stride * lines * blocks);
	}
	return 0;
}

static int katamari_screenshot_to_565(void)
{
	u32 fb_address;

	if (static_address(&fb_address, 0x0040, 0x0044))
		gpu_read_back(0x04000000 | fb_address, FRAME_8888);
	return 0;
}

static int marvelalliance1_copy(u32 src, u32 end, u32 dst)
{
	marvelalliance1_dst  = dst;
	marvelalliance1_size = end - src;
	if (IsValidRange(src, marvelalliance1_size))
		gpu_read_back(src, marvelalliance1_size);
	return 0;
}

static int marvelalliance1_copy_a1_before(void) { return marvelalliance1_copy(REG(A1), REG(V0), REG(V1)); }
static int marvelalliance1_copy_a2_before(void) { return marvelalliance1_copy(REG(A2), REG(A1), REG(V0)); }

static int marvelalliance1_copy_after(void)
{
	if (IsValidRange(marvelalliance1_dst, marvelalliance1_size))
		gpu_write_color(marvelalliance1_dst, marvelalliance1_size);
	return 0;
}

static int starocean_clear_framebuf_before(void)
{
	memset_without_gpu = true;
	return 0;
}

static int starocean_clear_framebuf_after(void)
{
	/* This hook runs after the copy, this is the final memcpy destination. */
	const u32 fb_address = REG(V0) - 512 * 4 * 271;
	u32 y_address, h_address;

	memset_without_gpu = false;
	if (gp_address(&y_address, -204) && gp_address(&h_address, -200) &&
			IsValid2AlignedAddress(y_address) && IsValid2AlignedAddress(h_address))
	{
		const int y = (s16)ReadUnchecked_U16(y_address);
		const int h = (s16)ReadUnchecked_U16(h_address);

		/* TODO: This is always clearing to 0, actually, which could be faster than an upload. */
		gpu_write_color(fb_address + 512 * y * 4, 512 * h * 4);
	}
	return 0;
}

static int worms_copy_normalize_alpha(void)
{
	/* At this point in the function (0x0CC), s1 is the framebuf and a2 is the size. */
	if (IsVRAMAddress(REG(S1)) && IsValidRange(REG(S1), REG(A2)))
		gpu_read_back(REG(S1), REG(A2));
	return 0;
}

static int openseason_data_decode(void)
{
	const u32 end   = REG(A1);
	const u32 start = REG(A0) - REG(V0);

	if (IsVRAMAddress(start) && (!openseason_first_write || start < openseason_first_write))
		openseason_first_write = start;
	if (IsVRAMAddress(end) && REG(A0) == end)
	{
		gpu_write_color(openseason_first_write, end - openseason_first_write);
		openseason_first_write = 0;
	}
	return 0;
}

static int soltrigger_render_ucschar(void)
{
	const u32 info = IsValidRange(REG(A2), 4) ? ReadUnchecked_U32(REG(A2)) : 0;

	/* The target and its stride. We don't know the height specifically. */
	if (IsValidRange(info, 32))
		gpu_memory_changed(ReadUnchecked_U32(info + 8), ReadUnchecked_U32(info + 16) * 512);
	return 0;
}

static int gow_fps_hack(void)
{
	if (psp_compat_flags()->FramerateHack30)
		__DisplayWaitForVblanks("vblank start waited", 2, false);
	else if (psp_compat_flags()->GoWFramerateHack60)
		__DisplayWaitForVblanks("vblank start waited", 1, false);
	return 0;
}

static int blitz_fps_hack(void)
{
	if (psp_compat_flags()->FramerateHack30)
		__DisplayWaitForVblanks("vblank start waited", 1, false);
	return 0;
}

static int brian_lara_fps_hack(void) { return blitz_fps_hack(); }

static int gow_vortex_hack(void)
{
	/* From my tests both ==0x3F800000 and !=0x3F800000 takes around 1:40-1:50, that seems to match
	 * correct behaviour. */
	if (psp_compat_flags()->GoWFramerateHack60 && !REG(S1) && REG(A0) == 0xC0 && REG(T4) != 0x3F800000)
		REG(S1) = 1;
	return 0;
}

static int ZZT3_select_hack(void)
{
	if (psp_compat_flags()->ZZT3SelectHack && !REG(V0))
		REG(V0) = 1;
	return 0;
}

/* The library has more names (FuncHashes.c), of functions that aren't replaced. */
static const ReplacementTableEntry entries[] = {
	{ "memcpy", replace_memcpy, 0, 0 },
	{ "memcpy_jak", replace_memcpy_jak, 0, 0 },
	{ "memcpy16", replace_memcpy16, 0, 0 },
	{ "memcpy_swizzled", replace_memcpy_swizzled, 0, 0 },
	{ "memmove", replace_memmove, 0, 0 },
	{ "memset", replace_memset, 0, 0 },
	{ "memset_jak", replace_memset_jak, 0, 0 },
	{ "godseaterburst_blit_texture", godseaterburst_blit_texture, REPFLAG_HOOKENTER, 0 },
	{ "godseaterburst_depthmask_5551", godseaterburst_depthmask_5551, REPFLAG_HOOKENTER, 0 },
	{ "hexyzforce_monoclome_thread", hexyzforce_monoclome_thread, REPFLAG_HOOKENTER, 0x58 },
	{ "starocean_write_stencil", starocean_write_stencil, REPFLAG_HOOKENTER, 0x260 },
	{ "topx_create_saveicon", topx_create_saveicon, REPFLAG_HOOKENTER, 0x34 },
	{ "ff1_battle_effect", ff1_battle_effect, REPFLAG_HOOKENTER, 0 },
	{ "dissidia_recordframe_avi", dissidia_recordframe_avi, REPFLAG_HOOKENTER, 0 },
	{ "brandish_download_frame", brandish_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "growlanser_create_saveicon", growlanser_create_saveicon, REPFLAG_HOOKENTER, 0x7C },
	{ "sd_gundam_g_generation_download_frame", sd_gundam_g_generation_download_frame, REPFLAG_HOOKENTER, 0x48 },
	{ "narisokonai_download_frame", narisokonai_download_frame, REPFLAG_HOOKENTER, 0x14 },
	{ "kirameki_school_life_download_frame", kirameki_school_life_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "orenoimouto_download_frame", orenoimouto_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "sakurasou_download_frame", sakurasou_download_frame, REPFLAG_HOOKENTER, 0xF8 },
	{ "suikoden1_and_2_download_frame_1", suikoden1_and_2_download_frame_1, REPFLAG_HOOKENTER, 0x9C },
	{ "suikoden1_and_2_download_frame_2", suikoden1_and_2_download_frame_2, REPFLAG_HOOKENTER, 0x48 },
	{ "rezel_cross_download_frame", rezel_cross_download_frame, REPFLAG_HOOKENTER, 0x54 },
	{ "kagaku_no_ensemble_download_frame", kagaku_no_ensemble_download_frame, REPFLAG_HOOKENTER, 0x38 },
	{ "soranokiseki_fc_download_frame", soranokiseki_fc_download_frame, REPFLAG_HOOKENTER, 0x180 },
	{ "soranokiseki_sc_download_frame", soranokiseki_sc_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "bokunonatsuyasumi4_download_frame", bokunonatsuyasumi4_download_frame, REPFLAG_HOOKENTER, 0x8C },
	{ "danganronpa2_1_download_frame", danganronpa2_1_download_frame, REPFLAG_HOOKENTER, 0x68 },
	{ "danganronpa2_2_download_frame", danganronpa2_2_download_frame, REPFLAG_HOOKENTER, 0x94 },
	{ "danganronpa1_1_download_frame", danganronpa1_1_download_frame, REPFLAG_HOOKENTER, 0x78 },
	{ "danganronpa1_2_download_frame", danganronpa1_2_download_frame, REPFLAG_HOOKENTER, 0xA8 },
	{ "kankabanchoutbr_download_frame", kankabanchoutbr_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "orenoimouto_download_frame_2", orenoimouto_download_frame_2, REPFLAG_HOOKENTER, 0 },
	{ "rewrite_download_frame", rewrite_download_frame, REPFLAG_HOOKENTER, 0x5C },
	{ "kudwafter_download_frame", kudwafter_download_frame, REPFLAG_HOOKENTER, 0x58 },
	{ "kumonohatateni_download_frame", kumonohatateni_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "otomenoheihou_download_frame", otomenoheihou_download_frame, REPFLAG_HOOKENTER, 0x14 },
	{ "grisaianokajitsu_download_frame", grisaianokajitsu_download_frame, REPFLAG_HOOKENTER, 0x14 },
	{ "kokoroconnect_download_frame", kokoroconnect_download_frame, REPFLAG_HOOKENTER, 0x60 },
	{ "toheart2_download_frame", toheart2_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "toheart2_download_frame_2", toheart2_download_frame_2, REPFLAG_HOOKENTER, 0x18 },
	{ "flowers_download_frame", flowers_download_frame, REPFLAG_HOOKENTER, 0x44 },
	{ "motorstorm_download_frame", motorstorm_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "utawarerumono_download_frame", utawarerumono_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "photokano_download_frame", photokano_download_frame, REPFLAG_HOOKENTER, 0x2C },
	{ "photokano_download_frame_2", photokano_download_frame_2, REPFLAG_HOOKENTER, 0 },
	{ "gakuenheaven_download_frame", gakuenheaven_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "youkosohitsujimura_download_frame", youkosohitsujimura_download_frame, REPFLAG_HOOKENTER, 0x94 },
	{ "zettai_hero_update_minimap_tex", zettai_hero_update_minimap_tex, REPFLAG_HOOKEXIT, 0 },
	{ "tonyhawkp8_upload_tutorial_frame", tonyhawkp8_upload_tutorial_frame, REPFLAG_HOOKENTER, 0 },
	{ "sdgundamggenerationportable_download_frame", sdgundamggenerationportable_download_frame, REPFLAG_HOOKENTER, 0x34 },
	{ "atvoffroadfurypro_download_frame", atvoffroadfurypro_download_frame, REPFLAG_HOOKENTER, 0xA0 },
	{ "atvoffroadfuryblazintrails_download_frame", atvoffroadfuryblazintrails_download_frame, REPFLAG_HOOKENTER, 0x80 },
	{ "littlebustersce_download_frame", littlebustersce_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "shinigamitoshoujo_download_frame", shinigamitoshoujo_download_frame, REPFLAG_HOOKENTER, 0xBC },
	{ "atvoffroadfuryprodemo_download_frame", atvoffroadfuryprodemo_download_frame, REPFLAG_HOOKENTER, 0x80 },
	{ "unendingbloodycall_download_frame", unendingbloodycall_download_frame, REPFLAG_HOOKENTER, 0x54 },
	{ "omertachinmokunookitethelegacy_download_frame", omertachinmokunookitethelegacy_download_frame, REPFLAG_HOOKENTER, 0x88 },
	{ "katamari_render_check", katamari_render_check, REPFLAG_HOOKENTER, 0 },
	{ "katamari_screenshot_to_565", katamari_screenshot_to_565, REPFLAG_HOOKENTER, 0 },
	{ "mytranwars_upload_frame", mytranwars_upload_frame, REPFLAG_HOOKENTER, 0x128 },
	{ "marvelalliance1_copy", marvelalliance1_copy_a1_before, REPFLAG_HOOKENTER, 0x284 },
	{ "marvelalliance1_copy", marvelalliance1_copy_after, REPFLAG_HOOKENTER, 0x2bc },
	{ "marvelalliance1_copy", marvelalliance1_copy_a1_before, REPFLAG_HOOKENTER, 0x2e8 },
	{ "marvelalliance1_copy", marvelalliance1_copy_after, REPFLAG_HOOKENTER, 0x320 },
	{ "marvelalliance1_copy", marvelalliance1_copy_a2_before, REPFLAG_HOOKENTER, 0x3b0 },
	{ "marvelalliance1_copy", marvelalliance1_copy_after, REPFLAG_HOOKENTER, 0x3e8 },
	{ "marvelalliance1_copy", marvelalliance1_copy_a2_before, REPFLAG_HOOKENTER, 0x410 },
	{ "marvelalliance1_copy", marvelalliance1_copy_after, REPFLAG_HOOKENTER, 0x448 },
	{ "marvelalliance1_copy", marvelalliance1_copy_a1_before, REPFLAG_HOOKENTER, 0x600 },
	{ "marvelalliance1_copy", marvelalliance1_copy_after, REPFLAG_HOOKENTER, 0x638 },
	{ "marvelalliance1_copy", marvelalliance1_copy_a1_before, REPFLAG_HOOKENTER, 0x664 },
	{ "marvelalliance1_copy", marvelalliance1_copy_after, REPFLAG_HOOKENTER, 0x69c },
	{ "starocean_clear_framebuf", starocean_clear_framebuf_before, REPFLAG_HOOKENTER, 0 },
	{ "starocean_clear_framebuf", starocean_clear_framebuf_after, REPFLAG_HOOKEXIT, 0 },
	{ "motorstorm_pixel_read", motorstorm_pixel_read, REPFLAG_HOOKENTER, 0 },
	{ "worms_copy_normalize_alpha", worms_copy_normalize_alpha, REPFLAG_HOOKENTER, 0x0CC },
	{ "openseason_data_decode", openseason_data_decode, REPFLAG_HOOKENTER, 0x2F0 },
	{ "soltrigger_render_ucschar", soltrigger_render_ucschar, REPFLAG_HOOKENTER, 0 },
	{ "gow_fps_hack", gow_fps_hack, REPFLAG_HOOKEXIT, 0 },
	{ "gow_vortex_hack", gow_vortex_hack, REPFLAG_HOOKENTER, 0x60 },
	{ "ZZT3_select_hack", ZZT3_select_hack, REPFLAG_HOOKENTER, 0xC4 },
	{ "blitz_fps_hack", blitz_fps_hack, REPFLAG_HOOKEXIT, 0 },
	{ "brian_lara_fps_hack", brian_lara_fps_hack, REPFLAG_HOOKEXIT, 0 },
	{ "persona1_download_frame", persona_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "persona2_download_frame", persona_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "steinsgate_download_frame", steinsgate_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "infinity_download_frame", infinity_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "takuyo_1_download_frame", takuyo_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "takuyo_2_download_frame", takuyo_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "takuyo_3_download_frame", takuyo_download_frame, REPFLAG_HOOKENTER, 0 },
	{ "kingdomhearts_download_frame", kingdomhearts_download_frame, REPFLAG_HOOKENTER, 0 }
};

void Replacement_Init(void)
{
	memset_without_gpu     = false;
	marvelalliance1_dst    = 0;
	marvelalliance1_size   = 0;
	openseason_first_write = 0;
}

void Replacement_Shutdown(void)
{
	uid_list_free(&replaced);
	uid_list_free(&taken_out);
}

const ReplacementTableEntry *GetReplacementFunc(size_t i)
{
	return i < ARRAY_SIZE(entries) ? &entries[i] : NULL;
}

static bool replace_instruction(u32 address, int index)
{
	u32 before = mips_instruction_at(address, false);
	const int i = uid_pairs_find(&replaced, address);
	const bool known = uid_pairs_is(&replaced, i, address);

	if (MIPS_IS_REPLACEMENT(before))
	{
		const int before_index = before & MIPS_EMUHACK_VALUE_MASK;

		if (before_index == index)
			return false;
		WARN_LOG(LOG_HLE, "Replacement func changed at %08x (%d -> %d)", address, before_index, index);
		/* Make sure we don't save the old replacement. */
		before = known ? (u32)replaced.ids[i + 1] : 0;
	}

	if (MIPS_IS_RUNBLOCK(ReadUnchecked_U32(address)))
		WARN_LOG(LOG_HLE, "Replacing jitted func address %08x", address);
	if (known)
		replaced.ids[i + 1] = before;
	else
		uid_pairs_add(&replaced, address, before);
	WriteUnchecked_U32(MIPS_EMUHACK_CALL_REPLACEMENT | index, address);
	return true;
}

void replace_function(u32 address, u64 hash, int size)
{
	const char *name = func_hash_name(hash, size);
	int index;

	if (!name)
		return;

	for (index = 0; index < (int)ARRAY_SIZE(entries); index++)
	{
		const ReplacementTableEntry *entry = &entries[index];
		bool did                           = false;

		if (strcmp(entry->name, name))
			continue;
		if (entry->flags & REPFLAG_HOOKEXIT)
		{
			/* When hooking func exit, we search for jr ra, and replace those. */
			u32 offset;
			for (offset = 0; offset < (u32)size; offset += 4)
				if (mips_instruction_at(address + offset, false) == MIPS_MAKE_JR_RA())
					did |= replace_instruction(address + offset, index);
		}
		else
			did = replace_instruction(address + entry->hookOffset, index);
		if (did)
			INFO_LOG(LOG_HLE, "Replaced %s at %08x with hash %08x%08x", name, address, (u32)(hash >> 32), (u32)hash);
	}
}

void replacements_restore(u32 start, u32 end)
{
	int restored = 0;
	int first, i;

	if (start == end)
		return;
	if (end < start)
	{
		const u32 swapped = start;
		start             = end;
		end               = swapped;
	}
	first = uid_pairs_find(&replaced, start);
	for (i = first; i < replaced.count && (u32)replaced.ids[i] <= end; i += 2)
		if (MIPS_IS_REPLACEMENT(ReadUnchecked_U32(replaced.ids[i])))
		{
			WriteUnchecked_U32(replaced.ids[i + 1], replaced.ids[i]);
			restored++;
		}
	INFO_LOG(LOG_HLE, "Restored %d replaced funcs between %08x-%08x", restored, start, end);
	if (i > first)
	{
		memmove(&replaced.ids[first], &replaced.ids[i], (replaced.count - i) * sizeof(*replaced.ids));
		replaced.count -= i - first;
	}
}

const uid_list_t *replacements_take_out(void)
{
	int i;

	taken_out.count = 0;
	for (i = 0; i < replaced.count; i += 2)
	{
		const u32 address = replaced.ids[i];
		u32 op;

		if (!IsValid4AlignedAddress(address))
			continue;
		/* This will not retain jit blocks. */
		op = mips_instruction_at(address, false);
		if (!MIPS_IS_REPLACEMENT(op))
			continue;
		uid_list_add(&taken_out, address);
		uid_list_add(&taken_out, op);
		WriteUnchecked_U32(replaced.ids[i + 1], address);
	}
	return &taken_out;
}

void replacements_put_back(void)
{
	int i;

	for (i = 0; i < taken_out.count; i += 2)
		WriteUnchecked_U32(taken_out.ids[i + 1], taken_out.ids[i]);
}

bool replaced_instruction(u32 address, u32 *op)
{
	const int i = uid_pairs_find(&replaced, address);

	if (!uid_pairs_is(&replaced, i, address))
		return false;
	*op = replaced.ids[i + 1];
	return true;
}
