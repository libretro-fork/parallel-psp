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
#include "Core/HLE/sceResmgr.h"
#include <stdlib.h>

#include "Core/ELF/PrxDecrypter.h"

/* The resource manager. Games never touch this - it exists for the VSH, which uses the one
 * function below to decrypt flash0:/vsh/etc/index_XXg.dat, the index of what the XMB shows. With
 * this unresolved the call traps, the index stays encrypted, the job thread building the top menu
 * gives up, and the shell ends on an error screen instead. */

/* Decrypts a buffer in place. Named after its NID, as in JPCSP - the real name isn't known, though
 * the index file is the only caller we've seen. */

/* Parameters:
 *  - bufferAddr: encrypted data in, decrypted data out.
 *  - bufferSize: how much is there.
 *  - resultLengthAddr: receives the decrypted length, which is smaller - the header goes away. */
static int sceResmgr_9DC14891(u32 bufferAddr, int bufferSize, u32 resultLengthAddr) {
	u8 *buffer;
	u8 *decrypted;
	int decryptedSize;
	bool plausible;
	if (bufferSize < 0 || !IsValidRange(bufferAddr, bufferSize))
		return hleLogError(LOG_sceMisc, -1, "bad buffer");

	buffer = GetPointerWriteUnchecked(bufferAddr);

	/* Already plaintext - the check JPCSP uses, and cheap insurance against decrypting twice. */
	if (bufferSize >= 8 && !memcmp(buffer, "release:", 8)) {
		if (IsValidAddress(resultLengthAddr))
			WriteUnchecked_U32(bufferSize, resultLengthAddr);
		return hleLogDebug(LOG_sceMisc, 0, "already decrypted");
	}

	/* Decrypting in place is fine for the caller, but pspDecryptPRX walks the input while writing
	 * the output, so give it somewhere separate to write and copy back on success. On failure the
	 * guest buffer is left exactly as it was. */
	decrypted = (u8 *)calloc(1, bufferSize ? bufferSize : 1);
	decryptedSize = decrypted ? pspDecryptPRX(buffer, decrypted, bufferSize, NULL) : -1;
	if (decryptedSize <= 0) {
		free(decrypted);
		return hleLogError(LOG_sceMisc, -1, "failed to decrypt %d bytes (decrypter said %d)", bufferSize, decryptedSize);
	}

	memcpy(buffer, decrypted, decryptedSize);
	free(decrypted);
	if (IsValidAddress(resultLengthAddr))
		WriteUnchecked_U32(decryptedSize, resultLengthAddr);
	/* A correctly decrypted index starts "release:", so say whether it does - a wrong-but-plausible
	 * decrypt otherwise just looks like success here and fails much later as an unreadable index. */
	plausible = decryptedSize >= 8 && !memcmp(buffer, "release:", 8);
	return hleLogInfo(LOG_sceMisc, 0, "decrypted %d bytes to %d (%s)", bufferSize, decryptedSize,
		plausible ? "looks right" : "SUSPECT - does not start with 'release:'");
}

HLE_WRAP3(HLE_RET, sceResmgr_9DC14891, N, N, N)

static const HLEFunction sceResmgr[] = {
	{0x9DC14891, &Wrap_sceResmgr_9DC14891, "sceResmgr_9DC14891", 'i', "xix"},
};

void Register_sceResmgr(void) {
	RegisterHLEModule("sceResmgr", ARRAY_SIZE(sceResmgr), sceResmgr);
}
