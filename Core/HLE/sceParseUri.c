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

#include <stdio.h>
#include <string.h>
#ifndef _MSC_VER
#include <strings.h>
#endif
#include <compat/posix_string.h>

#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceParseUri.h"

/* What a PSP does with all of this is in pspautotests net/parseuri. */

#define URI_ERROR_TOO_SMALL 0x80433022u
#define URI_ERROR_INVALID   0x80433060u
#define URI_ERROR_NO_SIZE   0x804331FEu

typedef struct
{
	s32 noSlash;
	u32 schemeAddr;
	u32 userInfoUserNameAddr;
	u32 userInfoPasswordAddr;
	u32 hostAddr;
	u32 pathAddr;
	u32 queryAddr;
	u32 fragmentAddr;
	u16 port;
	u8 unknown[10];
} PSPParsedUri;

/* A part of an address, which is not copied. */
typedef struct
{
	const char *text;
	int len;
} part_t;

enum {
	URI_SCHEME,
	URI_USER,
	URI_PASSWORD,
	URI_HOST,
	URI_PATH,
	URI_QUERY,
	URI_FRAGMENT,
	URI_PARTS
};

typedef struct
{
	part_t parts[URI_PARTS];
	bool has_slashes;
	int port;
} uri_t;

#define IS_ALPHA(c) (((c) >= 'A' && (c) <= 'Z') || ((c) >= 'a' && (c) <= 'z'))
#define IS_DIGIT(c) ((c) >= '0' && (c) <= '9')

static bool is_part(const part_t *part, const char *text)
{
	return part->len == (int)strlen(text) && !strncasecmp(part->text, text, part->len);
}

/* The next len characters. Returns what comes after them. */
static const char *take(part_t *part, const char *at, size_t len)
{
	part->text = at;
	part->len  = (int)len;
	return at + len;
}

/* scheme ":" ["//"] [user [":" password] "@"] host [":" port] path ["?" query] ["#" fragment], and
 * each of them can be missing. False for a port that is none. */
static bool parse_uri(const char *at, uri_t *uri)
{
	size_t len = 0;
	size_t user;
	int i;

	uri->has_slashes = false;
	uri->port        = 0;
	for (i = 0; i < URI_PARTS; i++)
		take(&uri->parts[i], at, 0);

	while (IS_ALPHA(at[len]) || (len && (IS_DIGIT(at[len]) || (at[len] && strchr("+-.", at[len])))))
		len++;
	if (len && at[len] == ':')
	{
		at = take(&uri->parts[URI_SCHEME], at, len) + 1;
		if (is_part(&uri->parts[URI_SCHEME], "http"))
			uri->port = 80;
		else if (is_part(&uri->parts[URI_SCHEME], "https"))
			uri->port = 443;
		if (at[0] == '/' && at[1] == '/')
		{
			uri->has_slashes = true;
			at              += 2;
		}
	}

	len = strcspn(at, "@/?#");
	if (at[len] == '@')
	{
		user = strcspn(at, ":@");
		take(&uri->parts[URI_USER], at, user);
		if (user < len)
			take(&uri->parts[URI_PASSWORD], at + user + 1, len - user - 1);
		at += len + 1;
	}

	/* Anything else than these belongs to the path. */
	for (len = 0; IS_ALPHA(at[len]) || IS_DIGIT(at[len]) || at[len] == '-' || at[len] == '.'; len++)
		;
	at = take(&uri->parts[URI_HOST], at, len);
	if (*at == ':')
	{
		int port = 0;

		for (len = 0, at++; IS_DIGIT(at[len]) && len < 6; len++)
			port = port * 10 + (at[len] - '0');
		/* 65536 is fine, and 0. */
		if (len > 5 || port > 65536 || (at[len] && !strchr("/?#", at[len])))
			return false;
		if (len)
			uri->port = port & 0xFFFF;
		at += len;
	}

	at  = take(&uri->parts[URI_PATH], at, strcspn(at, "?#"));
	len = strcspn(at, "#");
	/* A lone "?" is no query (according to JPCSP). */
	take(&uri->parts[URI_QUERY], at, len == 1 && !at[1] ? 0 : len);
	at += len;
	take(&uri->parts[URI_FRAGMENT], at, strlen(at));
	return true;
}

/* FIXME: LittleBigPlanet seems to set workAreaSizeAddr to 0 */
static int sceUriParse(u32 parsedUriAreaAddr, const char *url, u32 workAreaAddr, u32 workAreaSizeAddr, int workAreaSize)
{
	uri_t uri;
	PSPParsedUri *parsed;
	u32 addresses[URI_PARTS];
	int size = 0;
	int i;

	if (!url)
		return hleLogError(LOG_sceNet, URI_ERROR_INVALID, "no URI");
	/* It only measures when either area is missing, as long as it has somewhere to put the size. */
	if ((parsedUriAreaAddr == 0 || workAreaAddr == 0) && workAreaSizeAddr == 0)
		return hleLogError(LOG_sceNet, URI_ERROR_NO_SIZE, "no work area and no size pointer");
	if (!parse_uri(url, &uri))
		return hleLogError(LOG_sceNet, URI_ERROR_INVALID, "bad port: %s", url);

	for (i = 0; i < URI_PARTS; i++)
	{
		addresses[i] = workAreaAddr + size;
		size        += uri.parts[i].len + 1;
	}
	if (parsedUriAreaAddr != 0 && workAreaAddr != 0)
	{
		if (size > workAreaSize)
			return hleLogError(LOG_sceNet, URI_ERROR_TOO_SMALL, "need %d, have %d", size, workAreaSize);
		parsed = GUEST_PTR(PSPParsedUri, parsedUriAreaAddr);
		if (!parsed || !IsValidRange(workAreaAddr, size))
			return hleLogError(LOG_sceNet, URI_ERROR_INVALID, "bad address");

		for (i = 0; i < URI_PARTS; i++)
		{
			char *out = (char *)GetPointerWriteUnchecked(addresses[i]);

			memmove(out, uri.parts[i].text, uri.parts[i].len);
			out[uri.parts[i].len] = '\0';
		}
		parsed->noSlash              = uri.has_slashes ? 0 : 1;
		parsed->schemeAddr           = addresses[URI_SCHEME];
		parsed->userInfoUserNameAddr = addresses[URI_USER];
		parsed->userInfoPasswordAddr = addresses[URI_PASSWORD];
		parsed->hostAddr             = addresses[URI_HOST];
		parsed->pathAddr             = addresses[URI_PATH];
		parsed->queryAddr            = addresses[URI_QUERY];
		parsed->fragmentAddr         = addresses[URI_FRAGMENT];
		parsed->port                 = uri.port;
		memset(parsed->unknown, 0, sizeof(parsed->unknown));
	}
	if (IsValidRange(workAreaSizeAddr, 4))
		WriteUnchecked_U32(size, workAreaSizeAddr);
	return hleLogDebug(LOG_sceNet, 0, "size %d of %d", size, workAreaSize);
}

/* Text for the guest: written if there is an address, counted in any case. */
typedef struct
{
	char *text;
	int len;
} text_out_t;

static void append(text_out_t *out, const char *text, int len)
{
	if (out->text)
		memcpy(out->text + out->len, text, len);
	out->len += len;
}

static void append_text(text_out_t *out, const char *text)
{
	append(out, text, (int)strlen(text));
}

/* The parts that flags ask for, "" for the others. */
static const char *uri_text(u32 address, int flags, int flag)
{
	return (flags & flag) && address && IsValidNullTerminatedString(address) ? GetCharPointerUnchecked(address) : "";
}

static void build_uri(text_out_t *out, const PSPParsedUri *uri, int flags)
{
	const char *scheme   = uri_text(uri->schemeAddr, flags, 0x1);
	const char *user     = uri_text(uri->userInfoUserNameAddr, flags, 0x10);
	const char *password = uri_text(uri->userInfoPasswordAddr, flags, 0x20);
	const char *protocol = uri_text(uri->schemeAddr, 1, 1);
	int default_port     = -1;
	char port[16];

	if (*scheme)
	{
		/* https is unsupported */
		append_text(out, !strcmp(scheme, "https") ? "http" : scheme);
		append_text(out, ":");
	}
	if (uri->noSlash == 0)
		append_text(out, "//");
	if (*user)
	{
		append_text(out, user);
		if (*password)
		{
			append_text(out, ":");
			append_text(out, password);
		}
		append_text(out, "@");
	}
	append_text(out, uri_text(uri->hostAddr, flags, 0x2));

	if (!strcmp(protocol, "http"))
		default_port = 80;
	else if (!strcmp(protocol, "ftp"))
		default_port = 21;
	else if (!strcmp(protocol, "ssh"))
		default_port = 22;
	if ((flags & 0x4) && uri->port != 0 && uri->port != default_port)
	{
		sprintf(port, ":%d", uri->port);
		append_text(out, port);
	}

	append_text(out, uri_text(uri->pathAddr, flags, 0x8));
	append_text(out, uri_text(uri->queryAddr, flags, 0x40));
	append_text(out, uri_text(uri->fragmentAddr, flags, 0x80));
	append(out, "", 1);
}

static int sceUriBuild(u32 workAreaAddr, u32 workAreaSizeAddr, int workAreaSize, u32 parsedUriAddr, int flags)
{
	const PSPParsedUri *parsed = GUEST_PTR(PSPParsedUri, parsedUriAddr);
	PSPParsedUri uri;
	text_out_t out;

	WARN_LOG(LOG_sceNet, "UNTESTED sceUriBuild(%x, %x, %d, %x, %d) at %08x", workAreaAddr, workAreaSizeAddr, workAreaSize, parsedUriAddr, flags, mips_pc());
	if (parsedUriAddr == 0 || !parsed)
		return hleLogError(LOG_sceNet, -1, "invalid parsedUri structure");

	uri      = *parsed;
	out.text = NULL;
	out.len  = 0;
	build_uri(&out, &uri, flags);
	if (IsValidRange(workAreaSizeAddr, 4))
		WriteUnchecked_U32(out.len, workAreaSizeAddr);
	if (workAreaAddr == 0)
		return hleLogDebug(LOG_sceNet, 0, "size query, required size: %d", out.len);
	if (out.len > workAreaSize || !IsValidRange(workAreaAddr, out.len))
		return hleLogError(LOG_sceNet, -1, "work area too small: need %d, have %d", out.len, workAreaSize);

	out.text = (char *)GetPointerWriteUnchecked(workAreaAddr);
	out.len  = 0;
	build_uri(&out, &uri, flags);
	return hleLogDebug(LOG_sceNet, 0, "built URI: %s", out.text);
}

static bool is_unreserved(char c)
{
	return IS_ALPHA(c) || IS_DIGIT(c) || c == '-' || c == '.' || c == '_' || c == '*';
}

/* Whether there is room for the next ones. Without a buffer it is only counted. */
static bool has_room(u32 address, int len, int count, int size)
{
	return address == 0 || (len + count <= size && IsValidRange(address + len, count));
}

static int sceUriEscape(u32 escapedAddr, u32 escapedLengthAddr, int escapedBufferLength, const char *source)
{
	static const char hex[] = "0123456789ABCDEF";
	char *out;
	int len = 0;

	if (!source)
		return hleLogError(LOG_sceNet, URI_ERROR_INVALID, "invalid source");
	out = escapedAddr ? (char *)GetPointerWriteUnchecked(escapedAddr) : NULL;

	for (;; source++)
	{
		const u8 c      = (u8)*source;
		const int count = c == 0 || is_unreserved((char)c) ? 1 : 3;

		/* What did fit is there. */
		if (!has_room(escapedAddr, len, count, escapedBufferLength))
			return hleLogError(LOG_sceNet, URI_ERROR_TOO_SMALL, "buffer too small: %d", escapedBufferLength);
		if (out && count == 1)
			out[len] = (char)c;
		else if (out)
		{
			out[len]     = '%';
			out[len + 1] = hex[c >> 4];
			out[len + 2] = hex[c & 0xF];
		}
		len += count;
		if (c == 0)
			break;
	}
	if (IsValidRange(escapedLengthAddr, 4))
		WriteUnchecked_U32(len, escapedLengthAddr);
	return hleLogDebug(LOG_sceNet, 0, "%d bytes", len);
}

static int hex_digit(char c)
{
	if (IS_DIGIT(c))
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* Returns the length of the source, with two more for each that was escaped. */
static int sceUriUnescape(u32 unescapedAddr, u32 unescapedLengthAddr, int unescapedBufferLength, const char *source)
{
	char *out;
	int result = 0;
	int len    = 0;
	bool done  = false;

	if (!source)
		return hleLogError(LOG_sceNet, URI_ERROR_INVALID, "invalid source");
	out = unescapedAddr ? (char *)GetPointerWriteUnchecked(unescapedAddr) : NULL;

	while (!done)
	{
		char c = *source;

		done = c == '\0';
		if (c == '%')
		{
			const int high = hex_digit(source[1]);
			const int low  = high < 0 ? -1 : hex_digit(source[2]);

			if (low < 0)
				return hleLogError(LOG_sceNet, URI_ERROR_INVALID, "bad escape");
			c       = (char)(high << 4 | low);
			source += 2;
			result += 4;
		}
		if (!has_room(unescapedAddr, len, 1, unescapedBufferLength))
			return hleLogError(LOG_sceNet, URI_ERROR_TOO_SMALL, "buffer too small: %d", unescapedBufferLength);
		if (out)
			out[len] = c;
		len++;
		source++;
		if (!done)
			result++;
	}
	if (IsValidRange(unescapedLengthAddr, 4))
		WriteUnchecked_U32(len, unescapedLengthAddr);
	return hleLogDebug(LOG_sceNet, result, "%d bytes", len);
}

HLE_WRAP4(HLE_RET, sceUriEscape, N, N, N, S)
HLE_WRAP4(HLE_RET, sceUriUnescape, N, N, N, S)
HLE_WRAP5(HLE_RET, sceUriParse, N, S, N, N, N)
HLE_WRAP5(HLE_RET, sceUriBuild, N, N, N, N, N)

static const HLEFunction sceParseUri[] =
{
	{ 0x49E950EC, Wrap_sceUriEscape,   "sceUriEscape",   'i', "xxis",  0, 0 },
	{ 0x062BB07E, Wrap_sceUriUnescape, "sceUriUnescape", 'i', "xxis",  0, 0 },
	{ 0x568518C9, Wrap_sceUriParse,    "sceUriParse",    'i', "xsxxi", 0, 0 },
	{ 0x7EE318AF, Wrap_sceUriBuild,    "sceUriBuild",    'i', "xxxxi", 0, 0 }
};

void Register_sceParseUri(void)
{
	RegisterHLEModule("sceParseUri", ARRAY_SIZE(sceParseUri), sceParseUri);
}
