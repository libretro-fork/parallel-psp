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
#include "Core/HLE/sceDeflt.h"
#include <encodings/crc32.h>

#include "Common/Data/Encoding/Inflate.h"

/* All the decompress functions are identical with only differing window bits. */
static int CommonDecompress(int windowBits, u32 OutBuffer, int OutBufferLength, u32 InBuffer, u32 Crc32Addr) {
	u32 *crc32Addr;
	u8 *outBufferPtr;
	const u8 *inBufferPtr;
	size_t inAvail;
	size_t outAvail;
	size_t totalIn;
	int64_t totalOut;
	if (!IsValidAddress(OutBuffer) || !IsValidAddress(InBuffer)) {
		return hleLogError(LOG_HLE, 0, "bad address");
	}

	crc32Addr = GUEST_PTR(u32, Crc32Addr);
	if (Crc32Addr && !crc32Addr) {
		return hleLogError(LOG_HLE, 0, "bad crc32 address");
	}

	outBufferPtr = GetPointerWriteOrException(OutBuffer);
	inBufferPtr = GetPointerOrException(InBuffer);
	/* We don't know the available length, just let it use as much as it wants. */
	inAvail = ClampValidSizeAt(InBuffer, g_MemorySize);
	outAvail = OutBufferLength > 0 ? ClampValidSizeAt(OutBuffer, (u32)OutBufferLength) : 0;

	totalIn = 0;
	totalOut = InflateBuffer(windowBits, inBufferPtr, inAvail, outBufferPtr, outAvail, &totalIn);
	if (totalOut < 0) {
		return hleLogError(LOG_HLE, 0, "inflate failed");
	}
	if (crc32Addr) {
		*crc32Addr = encoding_crc32(0, outBufferPtr, (size_t)totalOut);
	}

	return hleLogDebug(LOG_HLE, (int)totalOut);
}

static int sceDeflateDecompress(u32 OutBuffer, int OutBufferLength, u32 InBuffer, u32 Crc32Addr) {
	return CommonDecompress(-15, OutBuffer, OutBufferLength, InBuffer, Crc32Addr);
}

static int sceGzipDecompress(u32 OutBuffer, int OutBufferLength, u32 InBuffer, u32 Crc32Addr) {
	return CommonDecompress(31, OutBuffer, OutBufferLength, InBuffer, Crc32Addr);
}

static int sceZlibDecompress(u32 OutBuffer, int OutBufferLength, u32 InBuffer, u32 Crc32Addr) {
	return CommonDecompress(15, OutBuffer, OutBufferLength, InBuffer, Crc32Addr);
}

HLE_WRAP4(HLE_RET, sceDeflateDecompress, N, N, N, N)
HLE_WRAP4(HLE_RET, sceGzipDecompress, N, N, N, N)
HLE_WRAP4(HLE_RET, sceZlibDecompress, N, N, N, N)

static const HLEFunction sceDeflt[] = {
	{0x0BA3B9CC, NULL, "sceGzipGetCompressedData", '?', ""},
	{0x106A3552, NULL, "sceGzipGetName", '?', ""},
	{0x1B5B82BC, NULL, "sceGzipIsValid", '?', ""},
	{0x2EE39A64, NULL, "sceZlibAdler32", '?', ""},
	{0x44054E03, &Wrap_sceDeflateDecompress, "sceDeflateDecompress", 'i', "xixp"},
	{0x6A548477, NULL, "sceZlibGetCompressedData", '?', ""},
	{0x6DBCF897, &Wrap_sceGzipDecompress, "sceGzipDecompress", 'i', "xixp"},
	{0x8AA82C92, NULL, "sceGzipGetInfo", '?', ""},
	{0xA9E4FB28, &Wrap_sceZlibDecompress, "sceZlibDecompress", 'i', "xixp"},
	{0xAFE01FD3, NULL, "sceZlibGetInfo", '?', ""},
	{0xB767F9A0, NULL, "sceGzipGetComment", '?', ""},
	{0xE46EB986, NULL, "sceZlibIsValid", '?', ""},
};

void Register_sceDeflt(void) {
	RegisterHLEModule("sceDeflt", ARRAY_SIZE(sceDeflt), sceDeflt);
}
