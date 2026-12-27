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

/* Text out of the arguments of a system call: printf for the guest, and what the log has. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Core/HLE/HLEC.h"

/* Kept for the next one. */
static char *text;
static size_t text_length;
static size_t text_size;

static bool append(const char *data, size_t length)
{
	if (text_length + length + 1 > text_size)
	{
		const size_t size = MAX(text_size * 2, text_length + length + 256);
		char *more        = (char *)realloc(text, size);

		if (!more)
			return false;
		text      = more;
		text_size = size;
	}
	memcpy(text + text_length, data, length);
	text_length      += length;
	text[text_length] = '\0';
	return true;
}

void hle_format_free(void)
{
	free(text);
	text      = NULL;
	text_size = 0;
}

/* A word of a variadic argument list. Note that this is not the o32 layout - psp-gcc
 * builds for the MIPS EABI, where the first eight arguments go in a0-a3 and t0-t3, and the rest
 * on the stack starting at sp+0 (o32 would pass four in registers and start the stack at sp+16). */
static bool next_word(int *arg, u32 *value)
{
	const int i = (*arg)++;
	u32 address;

	if (i < 8)
	{
		*value = currentMIPS->r[MIPS_REG_A0 + i];
		return true;
	}
	address = currentMIPS->r[MIPS_REG_SP] + (i - 8) * 4;
	if (!IsValid4AlignedAddress(address))
	{
		ERROR_LOG(LOG_HLE, "printf: bad stack pointer %08x", address);
		return false;
	}
	*value = ReadUnchecked_U32(address);
	return true;
}

/* Two words, which start at an even one. */
static bool next_long(int *arg, u64 *value)
{
	u32 low, high;

	*arg += *arg & 1;
	if (!next_word(arg, &low) || !next_word(arg, &high))
		return false;
	*value = low | ((u64)high << 32);
	return true;
}

/* A width or precision, or the argument that has it. */
static bool read_number(const char **at, int *arg, int *number)
{
	*number = 0;
	if (**at == '*')
	{
		u32 word;

		(*at)++;
		if (!next_word(arg, &word))
			return false;
		*number = (int)word;
		return true;
	}
	for (; **at >= '0' && **at <= '9'; (*at)++)
		if (*number < 100000)
			*number = *number * 10 + (**at - '0');
	return true;
}

const char *hle_format(u32 fmt, int first_arg, size_t *length)
{
	int arg = first_arg;
	const char *c;

	if (!IsValidNullTerminatedString(fmt))
	{
		ERROR_LOG(LOG_HLE, "printf: bad format string at %08x", fmt);
		return NULL;
	}
	c           = GetCharPointerUnchecked(fmt);
	text_length = 0;
	if (!append("", 0))
		return NULL;

	while (*c)
	{
		const char *start = c;
		char spec[48];
		char out[512];
		int flags, width, precision = -1, longs = 0;
		u32 word;
		u64 both;
		double real;
		int written;
		size_t used = 1;

		while (*c && *c != '%')
			c++;
		if (c != start && !append(start, c - start))
			return NULL;
		if (!*c)
			break;

		/* The host's printf gets one that is put together again, with nothing in it that isn't meant for it. */
		start   = c++;
		spec[0] = '%';
		for (flags = 0; *c && strchr("-+ #0", *c); c++)
			if (flags++ < 5)
				spec[used++] = *c;
		if (!read_number(&c, &arg, &width))
			return NULL;
		if (*c == '.')
		{
			c++;
			if (!read_number(&c, &arg, &precision))
				return NULL;
		}
		if (width < 0)
		{
			/* It was an argument. */
			spec[used++] = '-';
			width        = width < -400 ? 400 : -width;
		}
		/* What there is room for, of a number */
		width     = MIN(width, 400);
		if (width)
			used += snprintf(spec + used, 8, "%d", width);
		if (precision >= 0)
			used += snprintf(spec + used, 8, ".%d", MIN(precision, 60));
		for (; *c == 'h' || *c == 'l'; c++)
			longs += *c == 'l';

		switch (*c)
		{
		case '%':
			if (!append("%", 1))
				return NULL;
			c++;
			continue;

		case 's':
		{
			const char *s;
			size_t size, pad;

			if (!next_word(&arg, &word))
				return NULL;
			if (!IsValidNullTerminatedString(word))
			{
				ERROR_LOG(LOG_HLE, "printf: bad string reference at %08x", word);
				return NULL;
			}
			s    = GetCharPointerUnchecked(word);
			size = strlen(s);
			if (precision >= 0)
				size = MIN(size, (size_t)precision);
			pad  = (size_t)width > size ? width - size : 0;
			memset(out, ' ', pad);
			spec[used] = '\0';
			if (!strchr(spec, '-') && !append(out, pad))
				return NULL;
			if (!append(s, size))
				return NULL;
			if (strchr(spec, '-') && !append(out, pad))
				return NULL;
			c++;
			continue;
		}

		case 'd':
		case 'i':
		case 'u':
		case 'o':
		case 'x':
		case 'X':
			if (longs < 2)
			{
				if (!next_word(&arg, &word))
					return NULL;
				spec[used++] = *c;
				spec[used]   = '\0';
				written      = snprintf(out, sizeof(out), spec, word);
				break;
			}
			if (!next_long(&arg, &both))
				return NULL;
			spec[used++] = 'l';
			spec[used++] = 'l';
			spec[used++] = *c;
			spec[used]   = '\0';
			written      = snprintf(out, sizeof(out), spec, (long long)both);
			break;

		case 'p':
			if (!next_word(&arg, &word))
				return NULL;
			written = snprintf(out, sizeof(out), "0x%x", word);
			break;

		case 'c':
			if (!next_word(&arg, &word))
				return NULL;
			out[0]  = (char)word;
			written = 1;
			break;

		case 'f':
		case 'e':
		case 'E':
		case 'g':
		case 'G':
			if (!next_long(&arg, &both))
				return NULL;
			memcpy(&real, &both, sizeof(real));
			spec[used++] = *c;
			spec[used]   = '\0';
			written      = snprintf(out, sizeof(out), spec, real);
			break;

		case 'n':
			/* Nothing needs it, and it isn't the host's to write. */
			if (!next_word(&arg, &word))
				return NULL;
			written = 0;
			break;

		default:
			/* It isn't one. */
			if (!append(start, c - start))
				return NULL;
			continue;
		}
		c++;
		if (written > 0 && !append(out, MIN((size_t)written, sizeof(out) - 1)))
			return NULL;
	}

	if (length)
		*length = text_length;
	return text;
}

int hle_sprintf(u32 dst, int limit, u32 fmt, int firstVarArg)
{
	size_t length, size;
	const char *result = hle_format(fmt, firstVarArg, &length);

	if (!result)
		return 0;

	/* Note: > 0, not != 0: a size from snprintf can be negative. */
	size = length;
	if (limit > 0)
		size = MIN(size, (size_t)limit - 1);

	if (!IsValidRange(dst, (u32)size + 1))
	{
		ERROR_LOG(LOG_sceKernel, "sprintf result string is too long or dst is invalid");
		return 0;
	}
	MemcpyToGuestUnchecked(dst, result, (u32)size);
	WriteUnchecked_U8(0, dst + (u32)size);
	return (int)length;
}

/* TODO: Also add support for argument names. */
void HLEFormatLogArgs(const MIPSState *mips, char *message, size_t size, const char *argmask)
{
	size_t used = 0;
	int reg     = 0;
	int regf    = 0;

	message[0] = '\0';
	for (; *argmask && used < size; argmask++, reg++)
	{
		char *at    = message + used;
		size_t left = size - used;
		u32 value   = 0;

		if (reg < 8)
			value = mips->r[MIPS_REG_A0 + reg];
		else
		{
			/* Goes upward on stack.
			 * NOTE: Currently we only support > 8 for 32-bit integer args. */
			const u32 address = mips->r[MIPS_REG_SP] + (reg - 8) * 4;

			if (IsValid4AlignedAddress(address))
				value = ReadUnchecked_U32(address);
		}

		switch (*argmask)
		{
		case 'p':
			if (IsValidRange(value, 4))
				used += snprintf(at, left, "%08x[%08x]", value, ReadUnchecked_U32(value));
			else
				used += snprintf(at, left, "%08x[invalid]", value);
			break;

		case 'P':
			if (IsValidRange(value, 8))
				used += snprintf(at, left, "%08x[%016llx]", value, (unsigned long long)ReadUnchecked_U64(value));
			else
				used += snprintf(at, left, "%08x[invalid]", value);
			break;

		case 's':
			if (IsValidAddress(value))
			{
				const char *s   = GetCharPointerUnchecked(value);
				const int limit = (int)ClampValidSizeAt(value, 128);

				used += snprintf(at, left, "%.*s%s", limit, s, strnlen(s, limit) >= (size_t)limit ? "..." : "");
			}
			else
				used += snprintf(at, left, "(invalid)");
			break;

		case 'x':
			used += snprintf(at, left, "%08x", value);
			break;

		case 'i':
			used += snprintf(at, left, "%d", (int)value);
			break;

		case 'X':
		case 'I':
			/* 64-bit regs are always aligned. */
			reg  += reg & 1;
			used += snprintf(at, left, "%08x%08x", mips->r[MIPS_REG_A0 + reg + 1], mips->r[MIPS_REG_A0 + reg]);
			reg++;
			break;

		case 'f':
			used += snprintf(at, left, "%f", mips->f[12 + regf++]);
			/* This doesn't consume a gp reg. */
			reg--;
			break;

		/* TODO: Double?  Does it ever happen? */

		default:
			used += snprintf(at, left, " -- invalid arg format: %c -- %08x", *argmask, value);
			break;
		}
		if (argmask[1] && used < size)
			used += snprintf(message + used, size - used, ", ");
	}
}
