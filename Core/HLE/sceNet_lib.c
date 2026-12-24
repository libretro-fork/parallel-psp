/* Copyright (c) 2025- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceNet_lib.h"

#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <strings.h>
#else
#define strcasecmp _stricmp
#endif

/* This is one of the firmware modules (pspnet.prx), the official PSP games can't call these funcs
 * Fortunately, because this is badly implemented currently. Need to go through all this and make
 * it safe. */

/* Ugh, this is ugly. */
u32 sceNetStrtoul(const char *str, u32 strEndAddrPtr, int base) {
	/* Redirect that to libc */
	char* str_end = NULL;
	u32 res = strtoul(str, &str_end, base);

	/* Remap the pointer */
	u32 psp_str_end = GetAddressFromHostPointer(str_end);
	if (IsValid4AlignedAddress(psp_str_end)) {
		WriteUnchecked_U32(psp_str_end, strEndAddrPtr);
	}
	return hleLogDebug(LOG_sceNet, res);
}

u32 sceNetMemmove(void* dest, u32 srcPtr, u32 count) {
	void *host_ptr;
	u32 res;
	if (!IsValidAddress(srcPtr)) {
		return hleLogError(LOG_sceNet, -1, "sceNetMemmove: Invalid source pointer 0x%08X", srcPtr);
	}
	/* Redirect that to libc */
	host_ptr = memmove(
		dest, GetPointerUnchecked(srcPtr), count
	);

	/* Remap the pointer */
	res = GetAddressFromHostPointer(host_ptr);
	return hleLogDebug(LOG_sceNet, res);
}

u32 sceNetStrcpy(void* dest, const char *src) {
	/* Redirect that to libc */
	char* host_ptr = strcpy((char*)(dest), src);

	/* Remap the pointer */
	u32 res = GetAddressFromHostPointer(host_ptr);
	return hleLogDebug(LOG_sceNet, res);
}

s32 sceNetStrncmp(const char *lhs, const char *rhs, u32 count) {
	/* Redirect that to libc */
	s32 res = strncmp(lhs, rhs, count);

	return hleLogDebug(LOG_sceNet, res);
}

s32 sceNetStrcasecmp(const char *lhs, const char *rhs) {
	/* Redirect that to eh... what is this, a libc extension? */
	s32 res = strcasecmp(lhs, rhs);

	return hleLogDebug(LOG_sceNet, res);
}

s32 sceNetStrcmp(const char *lhs, const char *rhs) {
	/* Redirect that to libc */
	s32 res = strcmp(lhs, rhs);

	return hleLogDebug(LOG_sceNet, res);
}

u32 sceNetStrncpy(void *dest, const char *src, u32 count) {
	/* Redirect that to libc */
	char* host_ptr = strncpy((char*)(dest), src, count);

	/* Remap the pointer */
	u32 res = GetAddressFromHostPointer(host_ptr);
	return hleLogDebug(LOG_sceNet, res);
}

u32 sceNetStrchr(void *str, int ch) {
	/* For some reason it doesn't build for me if I make 'str' a const char *
	 * At the same time I can't make it char *, because then WrapU_CI won't work */

	/* Redirect that to libc */
	char* host_ptr = strchr((char*)(str), ch);

	/* Remap the pointer */
	u32 res = GetAddressFromHostPointer(host_ptr);
	return hleLogDebug(LOG_sceNet, res);
}

u32 sceNetStrlen(const char* str) {
	/* Redirect that to libc */
	u32 res = (u32)strlen(str);

	return hleLogDebug(LOG_sceNet, res);
}

s32 sceNetMemcmp(u32 lhsPtr, u32 rhsPtr, u32 count) {
	/* Redirect that to libc */
	s32 res = memcmp(GetPointerOrException(lhsPtr), GetPointerOrException(rhsPtr), count);

	return hleLogDebug(LOG_sceNet, res);
}

HLE_WRAP3(HLE_RET, sceNetStrtoul, S, N, N)
HLE_WRAP3(HLE_RET, sceNetMemmove, P, N, N)
HLE_WRAP2(HLE_RET, sceNetStrcpy, P, S)
HLE_WRAP3(HLE_RET, sceNetStrncmp, S, S, N)
HLE_WRAP2(HLE_RET, sceNetStrcasecmp, S, S)
HLE_WRAP2(HLE_RET, sceNetStrcmp, S, S)
HLE_WRAP3(HLE_RET, sceNetStrncpy, P, S, N)
HLE_WRAP2(HLE_RET, sceNetStrchr, P, N)
HLE_WRAP1(HLE_RET, sceNetStrlen, S)
HLE_WRAP3(HLE_RET, sceNetMemcmp, N, N, N)

static const HLEFunction sceNet_lib[] = {
	{0x1858883D, NULL, "sceNetRand", 'i', ""},
	{0x2A73ADDC, &Wrap_sceNetStrtoul, "sceNetStrtoul", 'i', "sxi"},
	{0x4753D878, &Wrap_sceNetMemmove, "sceNetMemmove", 'i', "xxx"},
	{0x80C9F02A, &Wrap_sceNetStrcpy, "sceNetStrcpy", 'i', "xs"},
	{0x94DCA9F0, &Wrap_sceNetStrncmp, "sceNetStrncmp", 'i', "ssx"},
	{0x9CFBC7E3, &Wrap_sceNetStrcasecmp, "sceNetStrcasecmp", 'i', "ss"},
	{0xA0F16ABD, &Wrap_sceNetStrcmp, "sceNetStrcmp", 'i', "ss"},
	{0xB5CE388A, &Wrap_sceNetStrncpy, "sceNetStrncpy", 'i', "xsx"},
	{0xBCBE14CF, &Wrap_sceNetStrchr, "sceNetStrchr", 'i', "si"},
	{0xCF705E46, NULL, "sceNetSprintf", 'i', ""},
	{0xD8722983, &Wrap_sceNetStrlen, "sceNetStrlen", 'i', "s"},
	{0xE0A81C7C, &Wrap_sceNetMemcmp, "sceNetMemcmp", 'i', "xxx"},
};

void Register_sceNet_lib(void) {
	RegisterHLEModule("sceNet_lib", ARRAY_SIZE(sceNet_lib), sceNet_lib);
}
