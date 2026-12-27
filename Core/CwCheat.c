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

#include <retro_posix_source.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>
#include <streams/file_stream.h>

#include "Common/File/HostFile.h"
#include "Common/LogC.h"
#include "Common/System/OSD.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/CwCheat.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemMapC.h"
#include "Core/PSPLoaders.h"
#include "Core/Util/PathC.h"

/* Cache invalidation
 *
 * It should be obvious why we need to invalidate the instruction cache (effectively, in PPSSPP's case,
 * the JIT translation cache) for writes. But currently we do also need to do it for reads, in case
 * cheats check what MIPS opcode is at an address - the JIT sometimes overwrites them. Invalidating
 * the cache will restore that.
 *
 * Long term, we should get rid of the instruction overwriting hack, or we could use mips_instruction_at()
 * with workarounds for 8 and 16 bit reads. */

typedef struct
{
	u32 part1;
	u32 part2;
} cheat_line_t;

/* A piece of the file. */
typedef struct
{
	const char *text;
	size_t len;
} text_t;

static int cheat_event = -1;
static bool cheats_enabled;
/* Those of the cheats that are on, one after the other. */
static cheat_line_t *lines;
static int line_count;
static int line_capacity;
/* Where each cheat's lines end. */
static int *ends;
static int cheat_count;
static int cheat_capacity;

static void invalidate(u32 addr, u32 size)
{
	/* Round start down and size up to the nearest word. */
	const u32 aligned = addr & ~3u;

	mips_invalidate_icache(aligned, (addr + size - aligned + 3) & ~3u);
}

/* Whether it is there. */
static bool touch(u32 addr, u32 size)
{
	if (!IsValidRange(addr, size))
		return false;
	invalidate(addr, size);
	return true;
}

/* Any other size than 1, 2 or 4 does nothing. */
static u32 load(u32 addr, u32 size)
{
	switch (size)
	{
	case 1:
		return ReadUnchecked_U8(addr);
	case 2:
		return ReadUnchecked_U16(addr);
	case 4:
		return ReadUnchecked_U32(addr);
	default:
		return 0;
	}
}

static void store(u32 addr, u32 size, u32 value)
{
	switch (size)
	{
	case 1:
		WriteUnchecked_U8((u8)value, addr);
		break;
	case 2:
		WriteUnchecked_U16((u16)value, addr);
		break;
	case 4:
		WriteUnchecked_U32(value, addr);
		break;
	default:
		break;
	}
}

static void write_value(u32 addr, u32 size, u32 value)
{
	if (touch(addr, size))
		store(addr, size, value);
}

static void write_many(u32 addr, u32 size, u32 value, u32 count, u32 step, u32 add)
{
	const u64 range = (u64)count * step + size;

	if (range >= 24 * 1024 * 1024 || !touch(addr, (u32)range))
		return;
	for (; count; count--, addr += step, value += add)
		store(addr, size, value);
}

static void copy(u32 dest, u32 src, u32 size)
{
	if (IsValidRange(src, size) && IsValidRange(dest, size))
	{
		invalidate(src, size);
		invalidate(dest, size);
		MemcpyGuestUnchecked(dest, src, size);
	}
}

/* Returns static address used by ppsspp. Some games may not like this, and causes cheats to not work without offset */
static u32 address_of(u32 value)
{
	return ((value & 0x0FFFFFFF) + 0x08800000) & 0x3FFFFFFF;
}

/* Equal, not equal, less, or greater. */
static bool compare(int how, int a, int b)
{
	switch (how)
	{
	case 0:
		return a == b;
	case 1:
		return a != b;
	case 2:
		return a < b;
	default:
		return a > b;
	}
}

static bool compare_value(int how, u32 addr, u32 size, u32 value)
{
	return touch(addr, size) && compare(how, load(addr, size), value);
}

/* 0x20000000 is forwards and 0x30000000 back. */
static u32 walk_offset(u32 part)
{
	const u32 offset = part & 0x0FFFFFFF;

	return (part >> 28) == 0x3 ? 0u - offset : offset;
}

/* The pointer at base, with an offset, and what is written there. The lines are more pointers to
 * follow, or additions to the address and the value. */
static void pointer_command(const cheat_line_t *cheat, int count, u32 addr, u32 value, u32 kind, u32 offset)
{
	const u32 pointer = addr + (u32)(((s32)kind >> 20) * 4);
	/* TODO: Verify sign handling.  Is this really supposed to sign extend? */
	int type          = (kind >> 16) & 0xF;
	u32 base;
	int i;

	if (!touch(pointer, 4))
		return;
	base = ReadUnchecked_U32(pointer);
	for (i = 0; i < count; i++)
	{
		const cheat_line_t *line = &cheat[i];

		switch (line->part1 >> 28)
		{
		case 0x1: /* type copy byte */
			if (touch(addr, 4))
			{
				copy(ReadUnchecked_U32(pointer) + (line->part1 & 0x0FFFFFFF), ReadUnchecked_U32(addr) + offset, value);
				/* Don't perform any further action. */
				type = -1;
			}
			break;

		case 0x2:
		case 0x3: /* type pointer walk */
			if (!IsValidRange(base + walk_offset(line->part1), 4))
				break;
			base = ReadUnchecked_U32(base + walk_offset(line->part1));
			if ((line->part2 >> 28) == 0x2 || (line->part2 >> 28) == 0x3)
				if (touch(base + walk_offset(line->part2), 4))
					base = ReadUnchecked_U32(base + walk_offset(line->part2));
			break;

		case 0x9: /* type multi address write */
			base  += line->part1 & 0x0FFFFFFF;
			value += line->part2;
			break;

		default:
			/* Unexpected value in cheat line? */
			break;
		}
	}

	/* A write of 8, 16 or 32 bits, and the same three with the offset the other way. */
	if (type >= 0 && type < 6)
		write_value(type < 3 ? base + offset : base - offset, 1 << (type % 3), value);
}

/* Runs the line of a cheat, with those that belong to it. How many lines it goes on after, which can be more
 * than there are. */
static u32 run_line(const cheat_line_t *cheat, int count)
{
	const u32 stop           = count;
	const cheat_line_t *next = count > 1 ? &cheat[1] : NULL;
	const u32 part1          = cheat->part1;
	const u32 arg            = cheat->part2;
	const u32 addr           = address_of(part1);

	switch (part1 >> 28)
	{
	case 0x0: /* Write 8-bit data (up to 4 bytes.) */
		write_value(addr, (arg & 0xFFFF0000) ? 4 : (arg & 0x0000FF00) ? 2 : 1, arg);
		return 1;

	case 0x1: /* Write 16-bit data. */
		write_value(addr, 2, arg);
		return 1;

	case 0x2: /* Write 32-bit data. */
		write_value(addr, 4, arg);
		return 1;

	case 0x3: /* Increment/decrement data. */
	{
		const u32 target = address_of(arg);
		const int how    = (part1 >> 20) & 0xF;
		u32 size, value;

		/* 1 and 2 are 8 bits, up to 5 and 6 with 32 which are in the next line. The even ones subtract. */
		if (how < 1 || how > 6 || (how >= 5 && !next))
			return stop;
		size  = 1 << ((how - 1) >> 1);
		value = how >= 5 ? next->part1 : part1 & (size == 1 ? 0xFF : 0xFFFF);
		if (touch(target, size))
			store(target, size, load(target, size) + ((how & 1) ? value : 0u - value));
		return how >= 5 ? 2 : 1;
	}

	case 0x4: /* 32-bit multi-write patch data. */
		if (!next)
			return stop;
		write_many(addr, 4, next->part1, arg >> 16, (arg & 0xFFFF) * 4, next->part2);
		return 2;

	case 0x5: /* Memcpy command. */
		if (!next)
			return stop;
		copy(address_of(next->part1), addr, arg);
		return 2;

	case 0x6: /* Pointer commands. */
	{
		int more;

		/* Make sure we stay inside the cheat. */
		if (!next)
			return stop;
		more = (int)(next->part1 & 0xFFFF) - 1;
		if (2 + more > count)
			return stop;
		pointer_command(cheat + 2, more, addr, arg, next->part1, next->part2);
		return 2 + MAX(more, 0);
	}

	case 0x7: /* Boolean data operations. */
	{
		const u32 how  = arg >> 16;
		const u32 size = (how & 1) ? 2 : 1;
		u32 value;

		/* Or, and, xor: 8 and 16 bits of each. */
		if (how > 5)
			return stop;
		if (touch(addr, size))
		{
			value = load(addr, size);
			store(addr, size, how < 2 ? value | arg : how < 4 ? value & arg : value ^ arg);
		}
		return 1;
	}

	case 0x8: /* 8-bit or 16-bit multi-write patch data. */
	{
		u32 size;

		if (!next)
			return stop;
		size = (next->part1 & 0xFFFF0000) ? 2 : 1;
		write_many(addr, size, next->part1, arg >> 16, (arg & 0xFFFF) * size, next->part2);
		return 2;
	}

	case 0xA: /* PPSSPP specific cheats */
		/* 0 sets gamepad vibration by cheat parameters, 1 reads value for gamepad vibration from memory:
		 * there is no vibration. */
		return ((part1 >> 24) & 0xF) <= 1 ? 1 : stop;

	case 0xB: /* Delay command. */
		/* TODO: Not supported. */
		return 1;

	case 0xC: /* 32-bit equal check / code stopper. */
		return touch(addr, 4) && ReadUnchecked_U32(addr) != arg ? stop : 1;

	case 0xD: /* Line skip tests & joker codes. */
		switch (arg >> 28)
		{
		case 0x0: /* 16-bit next line skip test. */
		case 0x2: /* 8-bit next line skip test. */
		{
			const int how  = (arg >> 20) & 0xF;
			const u32 size = (arg >> 28) ? 1 : 2;

			if (how > 3)
				return stop;
			return compare_value(how, addr, size, arg & (size == 1 ? 0xFF : 0xFFFF)) ? 1 : 2;
		}

		case 0x1: /* Joker code - button pressed. */
		case 0x3: /* Inverse joker code - button not pressed. */
		{
			/* The PSP's buttons, as in sceCtrl.h. */
			const u32 buttons = arg & 0x0FFFFFFF;
			const bool down   = (__CtrlPeekButtons() & buttons) == buttons;

			return down == ((arg >> 28) == 0x1) ? 1 : 2 + (part1 & 0xFF);
		}

		case 0x4: /* Adress equal test. */
		case 0x5: /* Address not equal test. */
		case 0x6: /* Address less than test. */
		case 0x7: /* Address greater than test. */
		{
			const u32 other = address_of(arg);
			u32 size;

			if (!next)
				return stop;
			size = 1 << (next->part2 & 0xF);
			if (IsValidRange(addr, size) && touch(other, size) && touch(addr, size) &&
					compare((arg >> 28) - 4, load(addr, size), load(other, size)))
				return 2;
			return next->part1 < stop ? 2 + next->part1 : stop;
		}

		default:
			return stop;
		}

	case 0xE: /* Multiple line skip tests. */
	{
		const u32 size = (part1 >> 24) == 0xE1 ? 1 : 2;
		const u32 mask = size == 1 ? 0xFF : 0xFFFF;

		if ((arg >> 28) > 3)
			return stop;
		if (compare_value(arg >> 28, address_of(arg), size, part1 & mask))
			return 1;
		return 1 + ((part1 >> 16) & (size == 1 ? 0xFF : 0xFFF));
	}

	default:
		return stop;
	}
}

static void run_cheats(void)
{
	int i, from;

	for (i = 0, from = 0; i < cheat_count; from = ends[i++])
	{
		u32 at = from;

		while (at < (u32)ends[i])
			at += run_line(&lines[at], ends[i] - at);
	}
}

/* Room for one more, or NULL. */
static void *grow(void *array, int count, int *capacity, size_t size)
{
	void *more;

	if (count < *capacity)
		return array;
	more = realloc(array, (*capacity ? *capacity * 2 : 64) * size);
	if (more)
		*capacity = *capacity ? *capacity * 2 : 64;
	return more;
}

/* The lines since the last one, if there are any, are a cheat. */
static void end_cheat(void)
{
	int *more;

	if (line_count == (cheat_count ? ends[cheat_count - 1] : 0))
		return;
	more = (int *)grow(ends, cheat_count, &cheat_capacity, sizeof(*ends));
	if (!more)
		return;
	ends                = more;
	ends[cheat_count++] = line_count;
}

static void add_line(u32 part1, u32 part2)
{
	cheat_line_t *more = (cheat_line_t *)grow(lines, line_count, &line_capacity, sizeof(*lines));

	if (!more)
		return;
	lines                     = more;
	lines[line_count].part1   = part1;
	lines[line_count++].part2 = part2;
}

static text_t trim(const char *text, size_t len)
{
	text_t trimmed;

	for (; len && isspace((u8)text[0]); text++, len--) {}
	while (len && isspace((u8)text[len - 1]))
		len--;
	trimmed.text = text;
	trimmed.len  = len;
	return trimmed;
}

/* The next line, without its end and the spaces around it. False if there is none. */
static bool next_line(const char **at, const char *end, text_t *line)
{
	const char *eol;

	if (*at >= end)
		return false;
	eol   = (const char *)memchr(*at, '\n', end - *at);
	eol   = eol ? eol : end;
	*line = trim(*at, eol - *at);
	*at   = eol + 1;
	return true;
}

/* Whether it is the same as the game's, apart from where they have a "-". */
static bool is_game(text_t id, const char *game)
{
	const char *end = id.text + id.len;
	const char *at  = id.text;

	for (;;)
	{
		for (; at < end && *at == '-'; at++) {}
		for (; *game == '-'; game++) {}
		if (at == end || !*game)
			return at == end && !*game;
		if (*at++ != *game++)
			return false;
	}
}

/* The two numbers of a line. False if it has others, true if just what follows them is wrong. */
static bool parse_numbers(text_t text, u32 *part1, u32 *part2, bool *junk)
{
	char copy[64];
	int len = 0;

	*junk = text.len >= sizeof(copy);
	snprintf(copy, sizeof(copy), "%.*s", (int)MIN(text.len, sizeof(copy) - 1), text.text);
	if (sscanf(copy, "%x %x %n", part1, part2, &len) != 2)
		return false;
	*junk |= (size_t)len < strlen(copy);
	return true;
}

/* TODO: Report errors in a user-visible way. */
static void parse_cheats(const char *at, size_t size)
{
	const char *end    = at + size;
	const char *game   = game_id();
	int games          = 0;
	bool game_on       = true;
	/* The first one isn't for this game, but there may be no other. */
	bool risky         = false;
	bool cheat_on      = false;
	int number;
	text_t line;

	line_count  = 0;
	cheat_count = 0;
	/* Detect UTF-8 BOM sequence, and ignore it. */
	if (size >= 3 && !memcmp(at, "\xEF\xBB\xBF", 3))
		at += 3;

	for (number = 1; next_line(&at, end, &line); number++)
	{
		u32 part1, part2;
		bool junk;

		if (!line.len || line.text[0] == '#' || (line.len >= 2 && line.text[0] == '/' && line.text[1] == '/'))
			continue;
		/* Minimum length 5 is shortest possible _ lines name of the game "_G N+"
		 * and a minimum of 1 displayable character in cheat name string "_C0 1"
		 * which both equal to 5 characters. */
		if (line.len < 5 || line.text[0] != '_')
		{
			ERROR_LOG(LOG_System, "CwCheat error: Unrecognized content on line %d: expecting _", number);
			continue;
		}

		switch (line.text[1])
		{
		case 'S': /* Disc ID, validate (for multi-disc cheat files)? */
			end_cheat();
			games++;
			game_on = !*game || is_game(trim(line.text + 2, line.len - 2), game);
			/* We found the right one, or there are multiple games here: let's not use this risky stuff. */
			if (risky)
			{
				line_count  = 0;
				cheat_count = 0;
				risky       = false;
			}
			/* Old behavior was to ignore.
			 * For BC, let's allow if the game id doesn't match, but there's only one line. */
			else if (!game_on && games == 1)
			{
				risky   = true;
				game_on = true;
			}
			break;

		case 'G': /* Game title. */
			break;

		case 'C': /* Cheat name and activation status. */
			end_cheat();
			cheat_on = line.text[2] >= '1' && line.text[2] <= '9';
			if (!cheat_on && line.text[2] != '0')
				ERROR_LOG(LOG_System, "CwCheat error: Error on line %d: could not parse cheat name line", number);
			break;

		case 'L': /* CwCheat data line. */
			if (!game_on || !cheat_on)
				break;
			if (parse_numbers(trim(line.text + 2, line.len - 2), &part1, &part2, &junk))
			{
				if (junk)
					ERROR_LOG(LOG_System, "CwCheat error: Error on line %d: junk after line data", number);
				add_line(part1, part2);
			}
			else
				ERROR_LOG(LOG_System, "CwCheat error: Error on line %d: expecting two values", number);
			break;

		case 'M': /* TempAR data line. */
			ERROR_LOG(LOG_System, "CwCheat error: Error on line %d: TempAR codes not supported", number);
			break;

		default:
			ERROR_LOG(LOG_System, "CwCheat error: Error on line %d: unknown line type", number);
			break;
		}
	}
	end_cheat();
}

static bool cheat_file(char *path, size_t size, bool make_dir)
{
	size_t len;

	if (!psp_directory("Cheats", path, size))
		return false;
	if (make_dir)
		host_make_dir(path);
	len = strlen(path);
	return (size_t)snprintf(path + len, size - len, "/%s.ini", game_id()) < size - len;
}

static bool write_file(const char *path, const char *text, size_t size)
{
	if (filestream_write_file(path, text, size))
		return true;
	osd_message("Unable to create cheat file, disk may be full", "");
	return false;
}

/* What is in the file. NULL if there is none. */
static char *read_file(const char *path, size_t *size)
{
	void *text  = NULL;
	int64_t len = 0;

	if (!filestream_exists(path) || !filestream_read_file(path, &text, &len))
		return NULL;
	*size = (size_t)len;
	return (char *)text;
}

static void load_cheats(void)
{
	char path[1024];
	char *text = NULL;
	size_t size;

	if (cheat_file(path, sizeof(path), false))
		text = read_file(path, &size);
	parse_cheats(text ? text : "", text ? size : 0);
	free(text);
}

static void stop_cheats(void)
{
	free(lines);
	free(ends);
	lines          = NULL;
	ends           = NULL;
	line_count     = 0;
	line_capacity  = 0;
	cheat_count    = 0;
	cheat_capacity = 0;
	cheats_enabled = false;
}

static void start_cheats(void)
{
	char path[1024];

	/* This only generates ini files on boot, let's leave homebrew ini file for UI. */
	if (*sfo_text(&game_sfo, "DISC_ID") && cheat_file(path, sizeof(path), true) && !filestream_exists(path))
		write_file(path, "\xEF\xBB\xBF\n", 4);
	load_cheats();
	cheats_enabled = true;
}

void cheats_reset(void)
{
	char path[1024];
	char text[64];

	snprintf(text, sizeof(text), "_S %s\n", game_id());
	if (cheat_file(path, sizeof(path), true))
		write_file(path, text, strlen(text));
	line_count  = 0;
	cheat_count = 0;
}

/* The frontend's code as lines of the file. */
static size_t format_code(char *out, size_t size, unsigned index, bool enabled, const char *code)
{
	size_t len   = snprintf(out, size, "_C%d %u\n", enabled, index);
	text_t first = { NULL, 0 };

	while (*(code += strspn(code, " +\t\r\n")))
	{
		const size_t part = strcspn(code, " +\t\r\n");

		/* _L _M ..etc
		 * Assume _L */
		if (part > 2 && !first.text)
		{
			first.text = code;
			first.len  = part;
		}
		else if (part > 2)
		{
			len       += snprintf(out + len, size - len, "_L %.*s %.*s\n", (int)first.len, first.text, (int)part, code);
			first.text = NULL;
		}
		code += part;
	}
	len += snprintf(out + len, size - len, "\n");
	return len;
}

void cheats_set(unsigned index, bool enabled, const char *code)
{
	const char *at, *end, *start;
	char path[1024];
	/* Every two numbers get a "_L " and an end, and are at least 6 long. */
	const size_t code_size = strlen(code) * 2 + 32;
	size_t size            = 0;
	size_t len;
	unsigned count         = 0;
	bool keep              = false;
	bool done              = false;
	char *text, *out;
	text_t line;

	if (!cheat_file(path, sizeof(path), true))
		return;
	text = read_file(path, &size);
	out  = (char *)malloc(size + code_size + 64);
	if (!out)
	{
		free(text);
		return;
	}

	/* The same file with this one in its place, or at the end. Only the cheats are kept, and not
	 * the "_C_S" that this used to leave. */
	len = snprintf(out, 64, "_S %s\n", game_id());
	at  = text ? text : "";
	end = at + size;
	for (start = at; next_line(&at, end, &line); start = at)
	{
		if (line.len >= 2 && line.text[0] == '_' && line.text[1] == 'C')
		{
			const bool ours = line.len < 3 || line.text[2] != '_';

			keep = ours && count != index;
			if (ours && count++ == index)
			{
				len += format_code(out + len, code_size, index, enabled, code);
				done = true;
			}
		}
		if (keep)
		{
			const size_t whole = MIN(at, end) - start;

			memcpy(out + len, start, whole);
			len += whole;
			/* The last one may have no end. */
			if (out[len - 1] != '\n')
				out[len++] = '\n';
		}
	}
	if (!done)
		len += format_code(out + len, code_size, index, enabled, code);
	write_file(path, out, len);

	/* They work right away, and then as long as cheats are on. */
	parse_cheats(out, len);
	run_cheats();
	free(out);
	free(text);
}

static s64 refresh_cycles(void)
{
	/* Only check once a second for cheats to be enabled. */
	int ms = cheats_enabled ? config_cheat_refresh_ms() : 1000;

	/* Horrible hack for Tony Hawk - Underground 2. See #3854. Avoids crashing somehow
	 * but still causes regular JIT invalidations which causes stutters. */
	if (psp_compat_flags()->JitInvalidationHack)
		ms = 2;
	return CPU_HZ / 1000 * ms;
}

/* What the JitInvalidationHack is for. */
static void invalidation_hack(void)
{
	static const struct
	{
		const char *game;
		u32 address;
		u32 size;
	} ranges[] = {
		{ "ULUS10014", 0x08865600, 72 },
		{ "ULUS10014", 0x08865690, 4 },
		{ "ULES00033", 0x088655D8, 72 }, /* euro, also 34 and 35 */
		{ "ULES00033", 0x08865668, 4 },
		{ "ULES00034", 0x088655D8, 72 },
		{ "ULES00034", 0x08865668, 4 },
		{ "ULES00035", 0x088655D8, 72 },
		{ "ULES00035", 0x08865668, 4 },
		{ "ULUS10138", 0x0886DCC0, 72 }, /* MTX MotoTrax US */
		{ "ULUS10138", 0x0886DC20, 4 },
		{ "ULUS10138", 0x0886DD40, 4 },
		{ "ULES00581", 0x0886E1D8, 72 }, /* MTX MotoTrax EU (ported from US cwcheat codes) */
		{ "ULES00581", 0x0886E138, 4 },
		{ "ULES00581", 0x0886E258, 4 }
	};
	const char *game = sfo_text(&game_sfo, "DISC_ID");
	size_t i;

	for (i = 0; i < ARRAY_SIZE(ranges); i++)
		if (!strcmp(game, ranges[i].game))
			mips_invalidate_icache(ranges[i].address, ranges[i].size);
}

static void check_cheats(u64 userdata, int cycles_late)
{
	const bool wanted = config_cheats();

	(void)userdata;
	(void)cycles_late;
	if (cheats_enabled != wanted)
	{
		stop_cheats();
		if (wanted)
			start_cheats();
	}

	/* Check periodically for cheats. */
	coretiming_schedule(refresh_cycles(), cheat_event, 0);

	if (psp_compat_flags()->JitInvalidationHack)
		invalidation_hack();
	if (cheats_enabled)
		run_cheats();
}

void __CheatInit(void)
{
	/* Always register the event, want savestates to be compatible whether cheats on or off. */
	cheat_event = coretiming_register("CheatEvent", check_cheats);

	stop_cheats();
	if (config_cheats())
		start_cheats();
	coretiming_schedule(refresh_cycles(), cheat_event, 0);
}

void __CheatShutdown(void)
{
	stop_cheats();
}

void __CheatDoState(PointerWrap *p)
{
	const int ver = state_section(p, "CwCheat", 0, 2);

	/* A savestate from before this section existed: the queue is the state's now, which has no cheat
	 * event in it, so without scheduling one here cheats (plus the enable/disable polling) stay
	 * dead for the rest of the session.
	 * (Not when a save failed earlier and every section after comes back missing.) */
	if (!ver && !state_loading(p))
		return;

	if (ver)
		STATE_DO(p, cheat_event);
	else
		cheat_event = -1;
	cheat_event = coretiming_restore(cheat_event, "CheatEvent", check_cheats);

	/* Before this we didn't have a checkpoint, so reset didn't work.
	 * Let's just force one in. */
	if (ver < 2)
	{
		coretiming_remove(cheat_event);
		coretiming_schedule(refresh_cycles(), cheat_event, 0);
	}
	if (ver)
		state_section_end(p, "CwCheat");
}
