/* Copyright (c) 2012- PPSSPP Project. */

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
#include "Core/HLE/sceSsl.h"
#include "Core/HLE/ErrorCodes.h"

static bool isSslInit;
static u32 maxMemSize;
static u32 currentMemSize;

void __SslInit(void) {
	isSslInit = 0;
	maxMemSize = 0;
	currentMemSize = 0;
}

void __SslDoState(PointerWrap *p) {
	const int s = state_section(p, "sceSsl", 1, 1);
	if (!s)
		return;

	STATE_DO(p, isSslInit);
	STATE_DO(p, maxMemSize);
	STATE_DO(p, currentMemSize);

	state_section_end(p, "sceSsl");
}

static int sceSslInit(int heapSize) {
	if (isSslInit) {
		return SCE_SSL_ERROR_ALREADY_INIT;
	}
	if (heapSize <= 0) {
		return SCE_SSL_ERROR_INVALID_PARAMETER;
	}

	maxMemSize = heapSize;
	currentMemSize = heapSize / 2; /* As per jpcsp */
	isSslInit = true;
	return hleLogDebug(LOG_HLE, 0);
}

static int sceSslEnd(void) {
	DEBUG_LOG(LOG_HLE, "sceSslEnd");
	if (!isSslInit) {
		return SCE_SSL_ERROR_NOT_INIT;
	}
	isSslInit = false;
	return hleLogDebug(LOG_HLE, 0);
}

static int sceSslGetUsedMemoryMax(u32 maxMemPtr) {
	if (!isSslInit) {
		return SCE_SSL_ERROR_NOT_INIT;
	}

	if (IsValid4AlignedAddress(maxMemPtr)) {
		WriteUnchecked_U32(maxMemSize, maxMemPtr);
	}
	return hleLogDebug(LOG_HLE, 0);
}

static int sceSslGetUsedMemoryCurrent(u32 currentMemPtr) {
	if (!isSslInit) {
		return SCE_SSL_ERROR_NOT_INIT;
	}

	if (IsValid4AlignedAddress(currentMemPtr)) {
		WriteUnchecked_U32(currentMemSize, currentMemPtr);
	}
	return hleLogDebug(LOG_HLE, 0);
}

HLE_WRAP1(HLE_RET, sceSslInit, N)
HLE_WRAP0(HLE_RET, sceSslEnd)
HLE_WRAP1(HLE_RET, sceSslGetUsedMemoryMax, N)
HLE_WRAP1(HLE_RET, sceSslGetUsedMemoryCurrent, N)

static const HLEFunction sceSsl[] = {
	{0x957ECBE2, &Wrap_sceSslInit, "sceSslInit", 'i', "i"},
	{0x191CDEFF, &Wrap_sceSslEnd, "sceSslEnd", 'i', ""},
	{0x5BFB6B61, NULL, "sceSslGetNotAfter", '?', ""},
	{0x17A10DCC, NULL, "sceSslGetNotBefore", '?', ""},
	{0x3DD5E023, NULL, "sceSslGetSubjectName", '?', ""},
	{0x1B7C8191, NULL, "sceSslGetIssuerName", '?', ""},
	{0xCC0919B0, NULL, "sceSslGetSerialNumber", '?', ""},
	{0x058D21C0, NULL, "sceSslGetNameEntryCount", '?', ""},
	{0xD6D097B4, NULL, "sceSslGetNameEntryInfo", '?', ""},
	{0xB99EDE6A, &Wrap_sceSslGetUsedMemoryMax, "sceSslGetUsedMemoryMax", 'i', "x"},
	{0x0EB43B06, &Wrap_sceSslGetUsedMemoryCurrent, "sceSslGetUsedMemoryCurrent", 'i', "x"},
	{0xF57765D3, NULL, "sceSslGetKeyUsage", '?', ""},
};

void Register_sceSsl(void) {
	RegisterHLEModule("sceSsl", ARRAY_SIZE(sceSsl), sceSsl);
}
