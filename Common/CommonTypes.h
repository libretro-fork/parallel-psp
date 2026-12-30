/* Copyright (C) 2003 Dolphin Project. */

/* This program is free software: you can redistribute it and/or modify */
/* it under the terms of the GNU General Public License as published by */
/* the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful, */
/* but WITHOUT ANY WARRANTY; without even the implied warranty of */
/* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the */
/* GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program. */
/* If not, see http://www.gnu.org/licenses/ */

/* Official SVN repository and contact information can be found at */
/* http://code.google.com/p/dolphin-emu/ */


/* This header contains type definitions that are shared between the Dolphin core and */
/* other parts of the code. Any definitions that are only used by the core should be */
/* placed in "Common.h" instead. */

#pragma once

#if defined(_MSC_VER)

#define NO_INLINE __declspec(noinline)

typedef unsigned __int8 u8;
typedef unsigned __int16 u16;
typedef unsigned __int32 u32;
typedef unsigned __int64 u64;

typedef signed __int8 s8;
typedef signed __int16 s16;
typedef signed __int32 s32;
typedef signed __int64 s64;

#else

#define NO_INLINE __attribute__((noinline))

#ifdef __SWITCH__
#include "Common/SwitchHeader.h"

/* Conflicting types with libnx */
#ifndef _u64
#define u64 _u64
#endif /* _u64 */

#ifndef s64
#define s64 _s64
#endif /* _s64 */

typedef unsigned char   u_char;
typedef unsigned short  u_short;
typedef unsigned int    u_int;
typedef unsigned long   u_long;
#endif /* __SWITCH__ */

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;

typedef signed char s8;
typedef signed short s16;
typedef signed int s32;
typedef signed long long s64;

#endif

/* 64 bits in the memory of a game, which is only sure to have them where a word may be:
 * some of the instructions of ARM for two words fault there. */
#if defined(__GNUC__)
typedef u64 guest_u64 __attribute__((aligned(4)));
typedef s64 guest_s64 __attribute__((aligned(4)));
#else
typedef u64 guest_u64;
typedef s64 guest_s64;
#endif /* _WIN32 */

/* A variable for what needs 16 byte aligned memory */
#ifdef _MSC_VER
#define MEM_ALIGNED16(type, name) __declspec(align(16)) type name
#else
#define MEM_ALIGNED16(type, name) type name __attribute__((aligned(16)))

/* For what is only fast once its arguments are constants */
#if defined(_MSC_VER)
#define FORCE_INLINE __forceinline
#elif defined(__GNUC__)
#define FORCE_INLINE __inline__ __attribute__((always_inline))
#else
#define FORCE_INLINE
#endif

/* For a struct or union without a name in another: not in C89, but every compiler has it. */
#ifdef __GNUC__
#define GE_UNNAMED __extension__
#else
#define GE_UNNAMED
#endif

#endif
