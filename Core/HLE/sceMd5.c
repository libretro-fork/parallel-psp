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
#include "Core/HLE/sceMd5.h"
#include <lrc_hash.h>

#include "Common/Data/Random/MersenneTwister.h"

/* Not really sure where these belong - is it worth giving them their own file? */
u32 sceKernelUtilsMt19937Init(u32 ctx, u32 seed) {
	DEBUG_LOG(LOG_HLE, "sceKernelUtilsMt19937Init(%08x, %08x)", ctx, seed);
	if (!IsValidAddress(ctx))
		return -1;
	mt_init((MersenneTwister *)GetPointerWriteUnchecked(ctx), seed);
	return 0;
}

u32 sceKernelUtilsMt19937UInt(u32 ctx) {
	VERBOSE_LOG(LOG_HLE, "sceKernelUtilsMt19937UInt(%08x)", ctx);
	if (!IsValidAddress(ctx))
		return -1;
	return mt_next((MersenneTwister *)GetPointerWriteUnchecked(ctx));
}

/* The MD5 context lives in the game's own memory, exactly as it does on hardware, so two digests
 * can be in flight at once. Layout confirmed against a real PSP by pspautotests hash/md5ctx:
 * 96 bytes, and the word at offset 16 is never written by the kernel. */

/* SHA-1 gets the same treatment further down. Its context is the same size with the same
 * bookkeeping, but note it does not stream whole blocks through buf the way MD5 does. */
typedef struct PSPMd5Context {
	u32 h[4];
	u32 pad;           /* the kernel leaves this one alone */
	u16 usRemains;     /* bytes currently held in buf */
	u16 usComputed;    /* stays zero on hardware */
	guest_u64 ullTotalLen;   /* total bytes fed in so far */
	u8 buf[64];
} PSPMd5Context;

/* libretro-common's MD5 (utils/md5.c) working on a context held in the game's memory: its
 * state is the four words, its count the total in bytes split at bit 29, and its buffer the
 * bytes of a block not yet hashed. */
static void Md5ContextRead(const PSPMd5Context *ctx, MD5_CTX *out) {
	const u64 total = ctx->ullTotalLen;
	out->a = ctx->h[0];
	out->b = ctx->h[1];
	out->c = ctx->h[2];
	out->d = ctx->h[3];
	out->lo = (u32)(total & 0x1FFFFFFF);
	out->hi = (u32)(total >> 29);
	memcpy(out->buffer, ctx->buf, sizeof(out->buffer));
}

static void Md5ContextWrite(PSPMd5Context *ctx, const MD5_CTX *in) {
	const u64 total = (u64)in->lo | ((u64)in->hi << 29);
	ctx->h[0] = in->a;
	ctx->h[1] = in->b;
	ctx->h[2] = in->c;
	ctx->h[3] = in->d;
	ctx->ullTotalLen = total;
	ctx->usRemains = (u16)(total & 0x3F);
	ctx->usComputed = 0;
}

/* Hardware streams every byte through buf on its way into the digest, so after a whole-block
 * update buf holds that block - not just the leftover tail. Our md5 hashes full blocks straight
 * out of the caller's buffer, so reproduce what the PSP would have left behind: the data laid
 * into a 64 byte window at its absolute offset in the stream. */
static void Md5ContextFillBuf(PSPMd5Context *ctx, u64 totalBefore, const u8 *data, u32 len) {
	u32 i;
	if (len == 0) {
		return;
	}
	if (len >= 64) {
		data += len - 64;
		totalBefore += len - 64;
		len = 64;
	}
	for (i = 0; i < len; i++) {
		ctx->buf[(u32)((totalBefore + i) % 64)] = data[i];
	}
}

/* Init touches only the state and the counters - buf and the pad word are left as they were. */
static int Md5BlockInit(u32 ctxAddr) {
	PSPMd5Context *ctx = GUEST_PTR(PSPMd5Context, ctxAddr);
	MD5_CTX fresh;
	if (!ctx)
		return hleLogError(LOG_HLE, -1, "bad context address");
	MD5_Init(&fresh);
	ctx->h[0] = fresh.a;
	ctx->h[1] = fresh.b;
	ctx->h[2] = fresh.c;
	ctx->h[3] = fresh.d;
	ctx->usRemains = 0;
	ctx->usComputed = 0;
	ctx->ullTotalLen = 0;
	return hleLogDebug(LOG_HLE, 0);
}

static void Md5Digest(const u8 *data, u32 len, u8 *digest) {
	MD5_CTX work;
	MD5_Init(&work);
	MD5_Update(&work, data, len);
	MD5_Final(digest, &work);
}

static int Md5BlockUpdate(u32 ctxAddr, u32 dataPtr, u32 len) {
	PSPMd5Context *ctx = GUEST_PTR(PSPMd5Context, ctxAddr);
	MD5_CTX work;
	u64 totalBefore;
	const u8 *data;
	if (!ctx || !IsValidRange(dataPtr, len))
		return hleLogError(LOG_HLE, -1, "bad address");
	Md5ContextRead(ctx, &work);
	totalBefore = ctx->ullTotalLen;
	data = GetPointerWriteUnchecked(dataPtr);
	MD5_Update(&work, data, len);
	Md5ContextWrite(ctx, &work);
	Md5ContextFillBuf(ctx, totalBefore, data, len);
	return hleLogDebug(LOG_HLE, 0);
}

static int Md5BlockResult(u32 ctxAddr, u32 digestAddr) {
	PSPMd5Context *ctx = GUEST_PTR(PSPMd5Context, ctxAddr);
	static const u8 padding[64] = { 0x80 };
	MD5_CTX work;
	u64 total;
	u32 last;
	u8 bits[8];
	u8 *digest;
	u32 state[4];
	int i;
	if (!ctx || !IsValidRange(digestAddr, 16))
		return hleLogError(LOG_HLE, -1, "bad address");
	/* The padding and the length go through as data, so the context ends as the PSP leaves
	 * it: counting them, with the digest as its state. */
	Md5ContextRead(ctx, &work);
	total = ctx->ullTotalLen;
	last = (u32)(total & 0x3F);
	for (i = 0; i < 8; i++)
		bits[i] = (u8)((total << 3) >> (8 * i));
	MD5_Update(&work, padding, last < 56 ? 56 - last : 120 - last);
	MD5_Update(&work, bits, 8);
	digest = GetPointerWriteUnchecked(digestAddr);
	state[0] = work.a;
	state[1] = work.b;
	state[2] = work.c;
	state[3] = work.d;
	for (i = 0; i < 16; i++)
		digest[i] = (u8)(state[i >> 2] >> (8 * (i & 3)));
	Md5ContextWrite(ctx, &work);
	return hleLogDebug(LOG_HLE, 0);
}

static int sceMd5Digest(u32 dataAddr, u32 len, u32 digestAddr) {
	DEBUG_LOG(LOG_HLE, "sceMd5Digest(%08x, %d, %08x)", dataAddr, len, digestAddr);

	if (!IsValidAddress(dataAddr) || !IsValidAddress(digestAddr))
		return -1;

	Md5Digest(GetPointerWriteUnchecked(dataAddr), len, GetPointerWriteUnchecked(digestAddr));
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
	DEBUG_LOG(LOG_HLE, "sceKernelUtilsMd5Digest(%08x, %d, %08x)", dataAddr, len, digestAddr);

	if (!IsValidAddress(dataAddr) || !IsValidAddress(digestAddr))
		return -1;

	Md5Digest(GetPointerWriteUnchecked(dataAddr), len, GetPointerWriteUnchecked(digestAddr));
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

/* SHA-1's context, confirmed against a real PSP by pspautotests hash/sha1ctx. Same 96 bytes and
 * same bookkeeping as MD5, but no pad word - and unlike MD5, a whole-block update leaves buf
 * alone rather than copying the block through it, which is what our sha1 does anyway. */
typedef struct PSPSha1Context {
	u32 h[5];
	u16 usRemains;
	u16 usComputed;
	guest_u64 ullTotalLen;
	u8 buf[64];
} PSPSha1Context;

/* The words of a starting SHA-1. */
static const u32 sha1Start[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };

/* Feeds data through libretro-common's SHA-1 (lrc_hash.h) on the context in the game's memory.
 * Only the state comes back from it: buf is filled here as the PSP fills it, bytes joining a
 * started block and the tail left over, with whole blocks hashed where they lie. */
static void Sha1ContextUpdate(PSPSha1Context *ctx, const u8 *data, u32 len) {
	const u64 total = ctx->ullTotalLen;
	const u32 left = (u32)(total & 0x3F);
	struct sha1_state work;
	u32 at;
	u32 tail;
	int i;
	for (i = 0; i < 5; i++)
		work.digest[i] = ctx->h[i];
	work.length_low = (u32)(total << 3);
	work.length_high = (u32)(total >> 29);
	memcpy(work.block, ctx->buf, sizeof(work.block));
	work.block_index = (int)left;
	work.computed = 0;
	work.corrupted = 0;
	sha1_stream_update(&work, data, len);
	for (i = 0; i < 5; i++)
		ctx->h[i] = work.digest[i];
	ctx->ullTotalLen = total + len;
	ctx->usRemains = (u16)((total + len) & 0x3F);
	ctx->usComputed = 0;

	at = left;
	if (left && len >= 64 - left) {
		memcpy(ctx->buf + left, data, 64 - left);
		data += 64 - left;
		len -= 64 - left;
		at = 0;
	}
	tail = len & 0x3F;
	if (tail)
		memcpy(ctx->buf + at, data + (len - tail), tail);
}

static int Sha1BlockInit(u32 ctxAddr) {
	PSPSha1Context *ctx = GUEST_PTR(PSPSha1Context, ctxAddr);
	int i;
	if (!ctx)
		return hleLogError(LOG_HLE, -1, "bad context address");
	for (i = 0; i < 5; i++) {
		ctx->h[i] = sha1Start[i];
	}
	ctx->usRemains = 0;
	ctx->usComputed = 0;
	ctx->ullTotalLen = 0;
	return hleLogDebug(LOG_HLE, 0);
}

int sceKernelUtilsSha1Digest(u32 dataAddr, int len, u32 digestAddr) {
	DEBUG_LOG(LOG_HLE, "sceKernelUtilsSha1Digest(%08x, %d, %08x)", dataAddr, len, digestAddr);

	if (!IsValidAddress(dataAddr) || !IsValidAddress(digestAddr))
		return -1;

	SHA1Digest(GetPointerWriteUnchecked(dataAddr), (u32)len, GetPointerWriteUnchecked(digestAddr));
	return 0;
}

int sceKernelUtilsSha1BlockInit(u32 ctxAddr) {
	return Sha1BlockInit(ctxAddr);
}

int sceKernelUtilsSha1BlockUpdate(u32 ctxAddr, u32 dataAddr, int len) {
	PSPSha1Context *ctx = GUEST_PTR(PSPSha1Context, ctxAddr);
	if (!ctx || !IsValidRange(dataAddr, len))
		return hleLogError(LOG_HLE, -1, "bad address");
	Sha1ContextUpdate(ctx, GetPointerWriteUnchecked(dataAddr), (u32)len);
	return hleLogDebug(LOG_HLE, 0);
}

int sceKernelUtilsSha1BlockResult(u32 ctxAddr, u32 digestAddr) {
	PSPSha1Context *ctx = GUEST_PTR(PSPSha1Context, ctxAddr);
	static const u8 padding[64] = { 0x80 };
	u64 total;
	u32 last;
	u8 bits[8];
	u8 *digest;
	int i;
	if (!ctx || !IsValidRange(digestAddr, 20))
		return hleLogError(LOG_HLE, -1, "bad address");
	/* As with MD5: the padding and the length go through as data. */
	total = ctx->ullTotalLen;
	last = (u32)(total & 0x3F);
	for (i = 0; i < 8; i++)
		bits[i] = (u8)((total << 3) >> (8 * (7 - i)));
	Sha1ContextUpdate(ctx, padding, last < 56 ? 56 - last : 120 - last);
	Sha1ContextUpdate(ctx, bits, 8);
	digest = GetPointerWriteUnchecked(digestAddr);
	for (i = 0; i < 20; i++)
		digest[i] = (u8)(ctx->h[i >> 2] >> (8 * (3 - (i & 3))));
	return hleLogDebug(LOG_HLE, 0);
}

HLE_WRAP1(HLE_RET, sceMd5BlockInit, N)
HLE_WRAP3(HLE_RET, sceMd5BlockUpdate, N, N, N)
HLE_WRAP2(HLE_RET, sceMd5BlockResult, N, N)
HLE_WRAP3(HLE_RET, sceMd5Digest, N, N, N)

static const HLEFunction sceMd5[] = {
	{0x19884A15, &Wrap_sceMd5BlockInit, "sceMd5BlockInit", 'i', "x"},
	{0xA30206C2, &Wrap_sceMd5BlockUpdate, "sceMd5BlockUpdate", 'i', "xxx"},
	{0x4876AFFF, &Wrap_sceMd5BlockResult, "sceMd5BlockResult", 'i', "xx"},
	{0x98E31A9E, &Wrap_sceMd5Digest, "sceMd5Digest", 'i', "xxx"},
};

void Register_sceMd5(void) {
	RegisterHLEModule("sceMd5", ARRAY_SIZE(sceMd5), sceMd5);
}
