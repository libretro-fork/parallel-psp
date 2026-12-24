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
#include "Core/HLE/sceSha256.h"
#include <lrc_hash.h>

static int sceSha256Digest(u32 data, int dataLen, u32 digestPtr) {
	u8 *digest;
	struct sha256_state ctx;
	if (!IsValidAddress(data) || !IsValidAddress(digestPtr) || !IsValidAddress(data + dataLen)) {
		ERROR_LOG(LOG_HLE, "sceSha256Digest(data=%08x, len=%d, digest=%08x) - bad address(es)", data, dataLen, digestPtr);
		return -1;
	}
	INFO_LOG(LOG_HLE, "sceSha256Digest(data=%08x, len=%d, digest=%08x)", data, dataLen, digestPtr);

	/* Already checked above... */
	digest = GetPointerWriteUnchecked(digestPtr);
	sha256_stream_init(&ctx, 0);
	sha256_stream_update(&ctx, GetPointerWriteUnchecked(data), dataLen);
	sha256_stream_final(&ctx, digest);

	return 0;
}

HLE_WRAP3(HLE_RET, sceSha256Digest, N, N, N)

static const HLEFunction sceSha256[] = {
	{0x318A350C, &Wrap_sceSha256Digest, "sceSha256Digest", 'i', "xix"},
};

void Register_sceSha256(void)
{
	RegisterHLEModule("sceSha256", ARRAY_SIZE(sceSha256), sceSha256);
}
