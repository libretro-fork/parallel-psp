/* Copyright (C) 2003 Dolphin Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official SVN repository and contact information can be found at
 * http://code.google.com/p/dolphin-emu/ */

#pragma once

#include "ppsspp_config.h"

#include <retro_inline.h>

#include "Common/CommonTypes.h"

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

#if !defined(_WIN32)

#include <unistd.h>
#include <errno.h>

#else /* WIN32 */

/* Function Cross-Compatibility */
#ifndef __MINGW32__
	#define strcasecmp _stricmp
	#define strncasecmp _strnicmp
#endif

#ifndef __MINGW32__
#define unlink _unlink
#endif

/* 64 bit offsets for windows */
#ifndef __MINGW32__
	#define fseeko _fseeki64
	#define ftello _ftelli64
	#define atoll _atoi64
#endif
#endif /* WIN32 ndef */

#if defined(_MSC_VER)
#include <stdlib.h>
#elif (PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64))
#include <x86intrin.h>
#endif

#if defined(_MSC_VER)
#define UNREACHABLE() __assume(0)
#elif defined(__GNUC__) || defined(__clang__)
#define UNREACHABLE() __builtin_unreachable()
#else
#define UNREACHABLE() ((void)0)
#endif

static INLINE u32 __rotr(u32 x, int shift)
{
#if defined(_MSC_VER)
	return _rotr(x, shift);
#elif (PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64))
	return __rord(x, shift);
#else
	shift &= 31;
	if (!shift)
		return x;
	return (x >> shift) | (x << (32 - shift));
#endif
}

/* --- GCC / Clang / Intel Definition --- */
#if defined(__GNUC__) || defined(__clang__)
#define ATTR_FORMAT_PRINTF(fmt_idx, first_arg_idx) \
        __attribute__((format(printf, fmt_idx, first_arg_idx)))
#else
#define ATTR_FORMAT_PRINTF(fmt_idx, first_arg_idx)
#endif

/* --- MSVC Definition --- */
#if defined(_MSC_VER)
#include <sal.h>
#define MSVC_FORMAT_PRINTF _Printf_format_string_
#else
#define MSVC_FORMAT_PRINTF
#endif
