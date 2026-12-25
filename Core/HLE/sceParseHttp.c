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

#include <string.h>
#ifndef _MSC_VER
#include <strings.h>
#endif
#include <compat/posix_string.h>

#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceParseHttp.h"

#define SCE_HTTP_ERROR_PARSE_HTTP_NOT_FOUND 0x80432025u

/* All of these positions are in the guest's headers, which nothing copies. */

static const char *skip_spaces(const char *at, const char *end)
{
	while (at < end && *at && strchr(" \t\r\n", *at))
		at++;
	return at;
}

static const char *trim_end(const char *start, const char *end)
{
	while (end > start && end[-1] && strchr(" \t\r\n", end[-1]))
		end--;
	return end;
}

/* The end of the line that starts there. */
static const char *line_end(const char *at, const char *end)
{
	while (at < end && *at != '\n' && *at != '\r')
		at++;
	return at;
}

static const char *find_char(const char *at, const char *end, char c)
{
	const char *found = (const char *)memchr(at, c, end - at);

	return found ? found : end;
}

/* FIXME: Is it allowed for fieldName to be null/0 or empty string ? JPCSP seems to ignore it */
static int sceParseHttpResponseHeader(u32 headerAddr, int headerLength, const char *fieldName, u32 valueAddr, u32 valueLengthAddr)
{
	const char *headers, *end, *line, *field;
	size_t field_len;

	/* FIXME: Not sure whether valueAddr can be null or not (in case the game just need to get the size to allocate the value buffer first)
	 * Note: Based on the outputted value address from JPCSP, the address seems to be within the input headers address range, thus no need to allocate output value buffer */
	if (!IsValidRange(headerAddr, headerLength) || !IsValidRange(valueLengthAddr, 4) || !IsValidRange(valueAddr, 4) ||
		!IsValidRange(valueAddr, ReadUnchecked_U32(valueLengthAddr)))
		return hleLogError(LOG_sceNet, -1, "invalid arg");

	field     = fieldName ? fieldName : "";
	field     = skip_spaces(field, field + strlen(field));
	field_len = trim_end(field, field + strlen(field)) - field;
	headers   = GetCharPointerUnchecked(headerAddr);
	end       = headers + headerLength;

	for (line = headers; line < end; line++)
	{
		const char *stop  = line_end(line, end);
		const char *colon = find_char(line, stop, ':'); /* JPCSP use ": " delimiter */
		const char *key   = skip_spaces(line, colon);

		if ((size_t)(trim_end(key, colon) - key) == field_len && !strncasecmp(key, field, field_len))
		{
			const char *value = colon < stop ? colon + 1 : stop;

			while (value < stop && *value == ' ')
				value++;
			WriteUnchecked_U32(headerAddr + (u32)(value - headers), valueAddr);
			WriteUnchecked_U32((u32)(stop - value), valueLengthAddr);
			return hleLogDebug(LOG_sceNet, (u32)(stop - value));
		}
		line = stop;
	}

	WriteUnchecked_U32(0, valueAddr);
	WriteUnchecked_U32(0, valueLengthAddr);
	return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_PARSE_HTTP_NOT_FOUND, "parse http not found");
}

#define IS_DIGIT(c) ((c) >= '0' && (c) <= '9')
#define IS_SPACE(c) ((c) == ' ' || ((c) >= '\t' && (c) <= '\r'))

/* "HTTP/1.1 200" at the start. Returns where it ends, NULL if it isn't one. */
static const char *parse_status(const char *at, const char *end, u32 *major, u32 *minor, u32 *code)
{
	u64 number = 0;

	if (end - at < 10 || memcmp(at, "HTTP/", 5) || !IS_DIGIT(at[5]) || at[6] != '.' || !IS_DIGIT(at[7]) || !IS_SPACE(at[8]))
		return NULL;
	*major = at[5] - '0';
	*minor = at[7] - '0';
	for (at += 8; at < end && IS_SPACE(*at); at++)
		;
	if (at == end || !IS_DIGIT(*at))
		return NULL;
	for (; at < end && IS_DIGIT(*at); at++)
	{
		number = number * 10 + (*at - '0');
		if (number > 0x7FFFFFFF)
			return NULL;
	}
	*code = (u32)number;
	return at;
}

static void put(u32 address, u32 value)
{
	if (IsValidRange(address, 4))
		WriteUnchecked_U32(value, address);
}

static int sceParseHttpStatusLine(u32 headerAddr, u32 headerLength, u32 httpVersionMajorAddr, u32 httpVersionMinorAddr, u32 httpStatusCodeAddr, u32 httpStatusCommentAddr, u32 httpStatusCommentLengthAddr)
{
	const char *headers, *end, *at;
	const char *comment = NULL;
	u32 major           = 0;
	u32 minor           = 0;
	u32 code            = 0;

	WARN_LOG(LOG_sceNet, "UNTESTED sceParseHttpStatusLine(%x, %d, %x, %x, %x, %x, %x) at %08x", headerAddr, headerLength, httpVersionMajorAddr, httpVersionMinorAddr, httpStatusCodeAddr, httpStatusCommentAddr, httpStatusCommentLengthAddr, mips_pc());
	if (!IsValidRange(headerAddr, headerLength))
		return hleLogError(LOG_sceNet, -1, "invalid arg");

	/* Anywhere in the first line, based on JPCSP. */
	headers = GetCharPointerUnchecked(headerAddr);
	end     = line_end(headers, headers + headerLength);
	for (at = headers; at < end && !comment; at++)
		comment = parse_status(at, end, &major, &minor, &code);
	if (!comment)
		return hleLogError(LOG_sceNet, -1, "invalid arg");

	put(httpVersionMajorAddr, major);
	put(httpVersionMinorAddr, minor);
	put(httpStatusCodeAddr, code);
	put(httpStatusCommentAddr, headerAddr + (u32)(comment - headers));
	put(httpStatusCommentLengthAddr, (u32)(end - comment));
	return hleLogDebug(LOG_sceNet, 0);
}

HLE_WRAP7(HLE_RET, sceParseHttpStatusLine, N, N, N, N, N, N, N)
HLE_WRAP5(HLE_RET, sceParseHttpResponseHeader, N, N, S, N, N)

static const HLEFunction sceParseHttp[] = {
	{ 0x8077A433, Wrap_sceParseHttpStatusLine,     "sceParseHttpStatusLine",     'i', "xxxxxxx", 0, 0 },
	{ 0xAD7BFDEF, Wrap_sceParseHttpResponseHeader, "sceParseHttpResponseHeader", 'i', "xisxx",   0, 0 }
};

void Register_sceParseHttp(void)
{
	RegisterHLEModule("sceParseHttp", ARRAY_SIZE(sceParseHttp), sceParseHttp);
}
