// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#include <lrc_hash.h>

#include "Common/Data/Random/Rng.h"
#include "Core/HLE/HLE.h"
#include "Core/HLE/FunctionWrappers.h"
#include "Core/HLE/sceMd5.h"
#include "Core/MemMap.h"
#include "Common/LogOnce.h"

#ifdef USE_CRT_DBG
#undef new
#endif

// Not really sure where these belong - is it worth giving them their own file?
u32 sceKernelUtilsMt19937Init(u32 ctx, u32 seed) {
	DEBUG_LOG(Log::HLE, "sceKernelUtilsMt19937Init(%08x, %08x)", ctx, seed);
	if (!Memory::IsValidAddress(ctx))
		return -1;
	void *ptr = Memory::GetPointerWriteOrException(ctx);
	// This is made to match the memory layout of a PSP MT structure exactly.
	// Let's just construct it in place with placement new. Elite C++ hackery FTW.
	new (ptr) MersenneTwister(seed);
	return 0;
}

u32 sceKernelUtilsMt19937UInt(u32 ctx) {
	VERBOSE_LOG(Log::HLE, "sceKernelUtilsMt19937UInt(%08x)", ctx);
	if (!Memory::IsValidAddress(ctx))
		return -1;
	MersenneTwister *mt = (MersenneTwister *)Memory::GetPointerUnchecked(ctx);
	return mt->R32();
}

// The MD5 context lives in the game's own memory, exactly as it does on hardware, so two digests
// can be in flight at once. Layout confirmed against a real PSP by pspautotests hash/md5ctx:
// 96 bytes, and the word at offset 16 is never written by the kernel.
//
// SHA-1 gets the same treatment further down. Its context is the same size with the same
// bookkeeping, but note it does not stream whole blocks through buf the way MD5 does.
struct PSPMd5Context {
	u32_le h[4];
	u32_le pad;           // the kernel leaves this one alone
	u16_le usRemains;     // bytes currently held in buf
	u16_le usComputed;    // stays zero on hardware
	u64_le ullTotalLen;   // total bytes fed in so far
	u8 buf[64];
};

// libretro-common's MD5 (utils/md5.c) working on a context held in the game's memory: its
// state is the four words, its count the total in bytes split at bit 29, and its buffer the
// bytes of a block not yet hashed.
static void Md5ContextRead(const PSPPointer<PSPMd5Context> &ctx, MD5_CTX *out) {
	const u64 total = ctx->ullTotalLen;
	out->a = ctx->h[0];
	out->b = ctx->h[1];
	out->c = ctx->h[2];
	out->d = ctx->h[3];
	out->lo = (u32)(total & 0x1FFFFFFF);
	out->hi = (u32)(total >> 29);
	memcpy(out->buffer, ctx->buf, sizeof(out->buffer));
}

static void Md5ContextWrite(PSPPointer<PSPMd5Context> &ctx, const MD5_CTX *in) {
	const u64 total = (u64)in->lo | ((u64)in->hi << 29);
	ctx->h[0] = in->a;
	ctx->h[1] = in->b;
	ctx->h[2] = in->c;
	ctx->h[3] = in->d;
	ctx->ullTotalLen = total;
	ctx->usRemains = (u16)(total & 0x3F);
	ctx->usComputed = 0;
	ctx.NotifyWrite("Md5Context");
}

// Hardware streams every byte through buf on its way into the digest, so after a whole-block
// update buf holds that block - not just the leftover tail. Our md5 hashes full blocks straight
// out of the caller's buffer, so reproduce what the PSP would have left behind: the data laid
// into a 64 byte window at its absolute offset in the stream.
static void Md5ContextFillBuf(PSPPointer<PSPMd5Context> &ctx, u64 totalBefore, const u8 *data, u32 len) {
	if (len == 0) {
		return;
	}
	if (len >= 64) {
		data += len - 64;
		totalBefore += len - 64;
		len = 64;
	}
	for (u32 i = 0; i < len; i++) {
		ctx->buf[(u32)((totalBefore + i) % 64)] = data[i];
	}
	ctx.NotifyWrite("Md5Context");
}

// Init touches only the state and the counters - buf and the pad word are left as they were.
static int Md5BlockInit(u32 ctxAddr) {
	auto ctx = PSPPointer<PSPMd5Context>::Create(ctxAddr);
	if (!ctx.IsValid())
		return hleLogError(Log::HLE, -1, "bad context address");
	MD5_CTX fresh;
	MD5_Init(&fresh);
	ctx->h[0] = fresh.a;
	ctx->h[1] = fresh.b;
	ctx->h[2] = fresh.c;
	ctx->h[3] = fresh.d;
	ctx->usRemains = 0;
	ctx->usComputed = 0;
	ctx->ullTotalLen = 0;
	ctx.NotifyWrite("Md5Context");
	return hleLogDebug(Log::HLE, 0);
}

static void Md5Digest(const u8 *data, u32 len, u8 *digest) {
	MD5_CTX work;
	MD5_Init(&work);
	MD5_Update(&work, data, len);
	MD5_Final(digest, &work);
}

static int Md5BlockUpdate(u32 ctxAddr, u32 dataPtr, u32 len) {
	auto ctx = PSPPointer<PSPMd5Context>::Create(ctxAddr);
	if (!ctx.IsValid() || !Memory::IsValidRange(dataPtr, len))
		return hleLogError(Log::HLE, -1, "bad address");
	MD5_CTX work;
	Md5ContextRead(ctx, &work);
	u64 totalBefore = ctx->ullTotalLen;
	const u8 *data = Memory::GetPointerWriteUnchecked(dataPtr);
	MD5_Update(&work, data, len);
	Md5ContextWrite(ctx, &work);
	Md5ContextFillBuf(ctx, totalBefore, data, len);
	return hleLogDebug(Log::HLE, 0);
}

static int Md5BlockResult(u32 ctxAddr, u32 digestAddr) {
	auto ctx = PSPPointer<PSPMd5Context>::Create(ctxAddr);
	if (!ctx.IsValid() || !Memory::IsValidRange(digestAddr, 16))
		return hleLogError(Log::HLE, -1, "bad address");
	// The padding and the length go through as data, so the context ends as the PSP leaves
	// it: counting them, with the digest as its state.
	static const u8 padding[64] = { 0x80 };
	MD5_CTX work;
	Md5ContextRead(ctx, &work);
	const u64 total = ctx->ullTotalLen;
	const u32 last = (u32)(total & 0x3F);
	u8 bits[8];
	for (int i = 0; i < 8; i++)
		bits[i] = (u8)((total << 3) >> (8 * i));
	MD5_Update(&work, padding, last < 56 ? 56 - last : 120 - last);
	MD5_Update(&work, bits, 8);
	u8 *digest = Memory::GetPointerWriteUnchecked(digestAddr);
	const u32 state[4] = { work.a, work.b, work.c, work.d };
	for (int i = 0; i < 16; i++)
		digest[i] = (u8)(state[i >> 2] >> (8 * (i & 3)));
	Md5ContextWrite(ctx, &work);
	return hleLogDebug(Log::HLE, 0);
}


static int sceMd5Digest(u32 dataAddr, u32 len, u32 digestAddr) {
	DEBUG_LOG(Log::HLE, "sceMd5Digest(%08x, %d, %08x)", dataAddr, len, digestAddr);

	if (!Memory::IsValidAddress(dataAddr) || !Memory::IsValidAddress(digestAddr))
		return -1;

	Md5Digest(Memory::GetPointerWriteUnchecked(dataAddr), len, Memory::GetPointerWriteUnchecked(digestAddr));
	return 0;
}

static int sceMd5BlockInit(u32 ctxAddr) {
	return Md5BlockInit(ctxAddr);
}

static int sceMd5BlockUpdate(u32 ctxAddr, u32 dataPtr, u32 len) {
	return Md5BlockUpdate(ctxAddr, dataPtr, len);
}

static int sceMd5BlockResult(u32 ctxAddr, u32 digestAddr) {
	return Md5BlockResult(ctxAddr, digestAddr);
}

int sceKernelUtilsMd5Digest(u32 dataAddr, int len, u32 digestAddr) {
	DEBUG_LOG(Log::HLE, "sceKernelUtilsMd5Digest(%08x, %d, %08x)", dataAddr, len, digestAddr);

	if (!Memory::IsValidAddress(dataAddr) || !Memory::IsValidAddress(digestAddr))
		return -1;

	Md5Digest(Memory::GetPointerWriteUnchecked(dataAddr), len, Memory::GetPointerWriteUnchecked(digestAddr));
	return 0;
}

int sceKernelUtilsMd5BlockInit(u32 ctxAddr) {
	return Md5BlockInit(ctxAddr);
}

int sceKernelUtilsMd5BlockUpdate(u32 ctxAddr, u32 dataPtr, int len) {
	return Md5BlockUpdate(ctxAddr, dataPtr, (u32)len);
}

int sceKernelUtilsMd5BlockResult(u32 ctxAddr, u32 digestAddr) {
	return Md5BlockResult(ctxAddr, digestAddr);
}


// SHA-1's context, confirmed against a real PSP by pspautotests hash/sha1ctx. Same 96 bytes and
// same bookkeeping as MD5, but no pad word - and unlike MD5, a whole-block update leaves buf
// alone rather than copying the block through it, which is what our sha1 does anyway.
struct PSPSha1Context {
	u32_le h[5];
	u16_le usRemains;
	u16_le usComputed;
	u64_le ullTotalLen;
	u8 buf[64];
};

// The words of a starting SHA-1.
static const u32 sha1Start[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };

// Feeds data through libretro-common's SHA-1 (lrc_hash.h) on the context in the game's memory.
// Only the state comes back from it: buf is filled here as the PSP fills it, bytes joining a
// started block and the tail left over, with whole blocks hashed where they lie.
static void Sha1ContextUpdate(PSPPointer<PSPSha1Context> &ctx, const u8 *data, u32 len) {
	const u64 total = ctx->ullTotalLen;
	const u32 left = (u32)(total & 0x3F);
	struct sha1_state work;
	for (int i = 0; i < 5; i++)
		work.digest[i] = ctx->h[i];
	work.length_low = (u32)(total << 3);
	work.length_high = (u32)(total >> 29);
	memcpy(work.block, ctx->buf, sizeof(work.block));
	work.block_index = (int)left;
	work.computed = 0;
	work.corrupted = 0;
	sha1_stream_update(&work, data, len);
	for (int i = 0; i < 5; i++)
		ctx->h[i] = work.digest[i];
	ctx->ullTotalLen = total + len;
	ctx->usRemains = (u16)((total + len) & 0x3F);
	ctx->usComputed = 0;

	u32 at = left;
	if (left && len >= 64 - left) {
		memcpy(ctx->buf + left, data, 64 - left);
		data += 64 - left;
		len -= 64 - left;
		at = 0;
	}
	const u32 tail = len & 0x3F;
	if (tail)
		memcpy(ctx->buf + at, data + (len - tail), tail);
	ctx.NotifyWrite("Sha1Context");
}

static int Sha1BlockInit(u32 ctxAddr) {
	auto ctx = PSPPointer<PSPSha1Context>::Create(ctxAddr);
	if (!ctx.IsValid())
		return hleLogError(Log::HLE, -1, "bad context address");
	for (int i = 0; i < 5; i++) {
		ctx->h[i] = sha1Start[i];
	}
	ctx->usRemains = 0;
	ctx->usComputed = 0;
	ctx->ullTotalLen = 0;
	ctx.NotifyWrite("Sha1Context");
	return hleLogDebug(Log::HLE, 0);
}


int sceKernelUtilsSha1Digest(u32 dataAddr, int len, u32 digestAddr) {
	DEBUG_LOG(Log::HLE, "sceKernelUtilsSha1Digest(%08x, %d, %08x)", dataAddr, len, digestAddr);

	if (!Memory::IsValidAddress(dataAddr) || !Memory::IsValidAddress(digestAddr))
		return -1;

	SHA1Digest(Memory::GetPointerWriteUnchecked(dataAddr), (u32)len, Memory::GetPointerWriteUnchecked(digestAddr));
	return 0;
}

int sceKernelUtilsSha1BlockInit(u32 ctxAddr) {
	return Sha1BlockInit(ctxAddr);
}

int sceKernelUtilsSha1BlockUpdate(u32 ctxAddr, u32 dataAddr, int len) {
	auto ctx = PSPPointer<PSPSha1Context>::Create(ctxAddr);
	if (!ctx.IsValid() || !Memory::IsValidRange(dataAddr, len))
		return hleLogError(Log::HLE, -1, "bad address");
	Sha1ContextUpdate(ctx, Memory::GetPointerWriteUnchecked(dataAddr), (u32)len);
	return hleLogDebug(Log::HLE, 0);
}

int sceKernelUtilsSha1BlockResult(u32 ctxAddr, u32 digestAddr) {
	auto ctx = PSPPointer<PSPSha1Context>::Create(ctxAddr);
	if (!ctx.IsValid() || !Memory::IsValidRange(digestAddr, 20))
		return hleLogError(Log::HLE, -1, "bad address");
	// As with MD5: the padding and the length go through as data.
	static const u8 padding[64] = { 0x80 };
	const u64 total = ctx->ullTotalLen;
	const u32 last = (u32)(total & 0x3F);
	u8 bits[8];
	for (int i = 0; i < 8; i++)
		bits[i] = (u8)((total << 3) >> (8 * (7 - i)));
	Sha1ContextUpdate(ctx, padding, last < 56 ? 56 - last : 120 - last);
	Sha1ContextUpdate(ctx, bits, 8);
	u8 *digest = Memory::GetPointerWriteUnchecked(digestAddr);
	for (int i = 0; i < 20; i++)
		digest[i] = (u8)(ctx->h[i >> 2] >> (8 * (3 - (i & 3))));
	return hleLogDebug(Log::HLE, 0);
}


const HLEFunction sceMd5[] = {
	{0X19884A15, &WrapI_U<sceMd5BlockInit>,          "sceMd5BlockInit",   'i', "x"  },
	{0XA30206C2, &WrapI_UUU<sceMd5BlockUpdate>,      "sceMd5BlockUpdate", 'i', "xxx"},
	{0X4876AFFF, &WrapI_UU<sceMd5BlockResult>,       "sceMd5BlockResult", 'i', "xx" },
	{0X98E31A9E, &WrapI_UUU<sceMd5Digest>,           "sceMd5Digest",      'i', "xxx"},
};

void Register_sceMd5() {
	RegisterHLEModule("sceMd5", ARRAY_SIZE(sceMd5), sceMd5);
}
