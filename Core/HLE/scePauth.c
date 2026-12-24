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
#include "Core/HLE/scePauth.h"
#include "Core/ELF/PrxDecrypter.h"

/* workarea is actually the key? */
static int scePauth_F7AA47F6(u32 srcPtr, int srcLength, u32 destLengthPtr, u32 workArea) {
	u8 *src;
	const u8 *key;
	int decryptResult;
	if (!IsValidRange(srcPtr, srcLength)) {
		return hleLogError(LOG_HLE, -1, "invalid source range");
	}
	if (!IsValidRange(workArea, 16)) {  /* guess about the key size */
		return hleLogError(LOG_HLE, -1, "invalid work area pointer");
	}
	if (!IsValid4AlignedAddress(destLengthPtr)) {
		return hleLogError(LOG_HLE, -1, "invalid dest length pointer");
	}

	src = GetPointerWriteUnchecked(srcPtr);
	key = GetPointerUnchecked(workArea);

	decryptResult = pspDecryptPRX(src, src, srcLength, key);
	if (decryptResult < 0) {
		ERROR_LOG(LOG_HLE, "Pauth decryption failed 0x%08X", decryptResult);
		return decryptResult;
	}

	WriteUnchecked_U32(decryptResult, destLengthPtr);
	return 0;
}

static int scePauth_98B83B5D(u32 srcPtr, int srcLength, u32 destLengthPtr, u32 workArea) {
	u8 *src;
	const u8 *key;
	int decryptResult;
	if (!IsValidRange(srcPtr, srcLength)) {
		return hleLogError(LOG_HLE, -1, "invalid source range");
	}
	if (!IsValidRange(workArea, 16)) {  /* guess about the key size */
		return hleLogError(LOG_HLE, -1, "invalid work area pointer");
	}
	if (!IsValid4AlignedAddress(destLengthPtr)) {
		return hleLogError(LOG_HLE, -1, "invalid dest length pointer");
	}

	src = GetPointerWriteUnchecked(srcPtr);
	key = GetPointerUnchecked(workArea);

	decryptResult = pspDecryptPRX(src, src, srcLength, key);

	if (decryptResult < 0) {
		ERROR_LOG(LOG_HLE, "Pauth decryption failed 0x%08X", decryptResult);
		return decryptResult;
	}

	WriteUnchecked_U32(decryptResult, destLengthPtr);
	return 0;
}

HLE_WRAP4(HLE_RET, scePauth_F7AA47F6, N, N, N, N)
HLE_WRAP4(HLE_RET, scePauth_98B83B5D, N, N, N, N)

static const HLEFunction scePauth[] = {
	{0xF7AA47F6, &Wrap_scePauth_F7AA47F6, "scePauth_F7AA47F6", 'i', "xixx"},
	{0x98B83B5D, &Wrap_scePauth_98B83B5D, "scePauth_98B83B5D", 'i', "xixx"},
};

void Register_scePauth(void) {
	RegisterHLEModule("scePauth", ARRAY_SIZE(scePauth), scePauth);
}
