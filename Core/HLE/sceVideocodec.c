/* Copyright (c) 2026- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

/* The H.264 decoding interface the Media Engine exposes.
 *
 * This exists so that flash0:/kd/mpeg.prx can be run in place of our sceMpeg HLE: mpeg.prx needs
 * only sceVideocodec, sceMpegbase and sceAudiocodec from us, and the other two we already have.
 * The point is to have a reference to compare the HLE against, so it aims to behave like the
 * hardware rather than to be the fastest way to get pixels on screen.
 *
 * Behaviour cross-checked against JPCSP, whose description of the buffer layout was established
 * by looking at sceMpegBaseYCrCbCopy output on a real PSP. */

#include <stdlib.h>
#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/scePower.h"
#include "Core/HLE/sceMpegbase.h"
#include "Core/HLE/sceVideocodec.h"
#include "Core/HW/AvcDecoder.h"
#include "Core/HW/TiledVideoSurface.h"
#include "Core/Util/BlockAllocator.h"

/* The context the caller hands us is 96 bytes. The offsets below are what mpeg.prx actually
 * reads and writes; anything not listed here it doesn't look at. */
enum
{
	CTX_MAGIC      = 0,     /* 0x05100601, same marker sceAudiocodec's context carries */
	CTX_VERSION    = 4,     /* GetVersion writes 0x78 here */
	CTX_STATUS     = 8,
	CTX_MEM        = 12,
	CTX_OUT_INFO   = 16,    /* pointer to the 108-byte result descriptor */
	CTX_EDRAM      = 20,
	CTX_EDRAM_SIZE = 24,
	CTX_AU_DATA    = 36,    /* the access unit to decode */
	CTX_AU_SIZE    = 40,
	CTX_YUV_STRUCT = 44,    /* type 0: pointer to the eight output buffers */
	CTX_EDRAM_RAW  = 92
};

/* Fields of the descriptor at CTX_OUT_INFO that mpeg.prx reads back. */
enum
{
	OUT_DATA        = 0,
	OUT_SIZE        = 4,
	OUT_UNK12       = 12,
	OUT_CONSUMED    = 44,
	OUT_WIDTH       = 48,
	OUT_HEIGHT      = 52,
	OUT_FRAME_READY = 60,   /* 2 when a frame came out, 1 when it didn't */
	OUT_UNK64       = 64,
	OUT_UNK72       = 72,
	OUT_TIMESTAMP   = 76,
	OUT_FPS         = 80,
	OUT_WIDTH_Y     = 96,
	OUT_WIDTH_CR    = 100,
	OUT_WIDTH_CB    = 104
};

/* A game can have more than one of these open at once - Silent Hill Origins runs two, one that
 * owns the EDRAM and one that does the decoding - so everything here is per context. */
typedef struct
{
	u32 address;
	avc_decoder_t *decoder;
	int type;
	int frame_count;
	/* What sceVideocodecGetEDRAM handed out, as an address in me_ram. */
	u32 edram;
	/* The frame buffers the ME reported back, also in me_ram - see publish_frame_buffers. */
	u32 frame_buffers;
	u32 frame_buffers_size;
	int frame_width;
	int frame_height;
} context_t;

/* By address, which is the order states have them in. */
static context_t *contexts;
static int context_count;
static int context_capacity;

/* The Media Engine's own memory, modelled as an address space rather than a pool of blocks.
 *
 * mpeg.prx bounds-checks the ones it uses against 0x3FFFFF (4MB). However only 2MB are available
 * for the ME: the rest of the EDRAM is actually allocated to the GPU on a real PSP in the default
 * configuration, which is what we emulate. DMA:s can arrive in multiple pieces so this has to be
 * a "real" separate address space, so a subsequent larger read will work. */
#define ME_MEM_SIZE   (2 * 1024 * 1024)
/* What we hand out ourselves lives in the top half, out of the way of the addresses mpeg.prx
 * picks for itself, which have all been well down in the first megabyte. */
#define ME_ALLOC_BASE (ME_MEM_SIZE / 2)

static u8 *me_ram;
static BlockAllocator me_alloc = BLOCK_ALLOC_INIT(64);

/* When the Media Engine finishes the last job it was given, on the global clock. */
static s64 me_busy_until_us;

/* Only committed once something asks for a piece of it, so a game that never plays a video pays
 * nothing for this and its savestates don't carry it. */
static bool ensure_me_ram(void)
{
	if (me_ram)
		return true;
	me_ram = (u8 *)calloc(1, ME_MEM_SIZE);
	if (!me_ram)
		return false;
	block_alloc_init(&me_alloc, ME_ALLOC_BASE, ME_MEM_SIZE - ME_ALLOC_BASE);
	return true;
}

static void free_me_ram(void)
{
	free(me_ram);
	me_ram = NULL;
}

int MEScheduleJob(int us)
{
	const s64 now   = (s64)coretiming_us();
	const s64 start = now > me_busy_until_us ? now : me_busy_until_us;

	me_busy_until_us = start + us;
	return (int)(me_busy_until_us - now);
}

bool MEIsValidRange(u32 addr, u32 size)
{
	return me_ram && addr < ME_MEM_SIZE && size <= ME_MEM_SIZE - addr;
}

u8 *MEGetPointerRange(u32 addr, u32 size)
{
	return MEIsValidRange(addr, size) && tiled_video_resolve(addr, size) ? me_ram + addr : NULL;
}

static context_t *find_context(u32 address)
{
	int i;

	for (i = 0; i < context_count; i++)
		if (contexts[i].address == address)
			return &contexts[i];
	return NULL;
}

/* Makes it if it isn't there. NULL without memory. */
static context_t *get_context(u32 address)
{
	context_t *ctx = find_context(address);
	int at         = context_count;

	if (ctx)
		return ctx;
	if (context_count == context_capacity)
	{
		const int capacity = context_capacity ? context_capacity * 2 : 4;
		context_t *grown   = (context_t *)pool_resize(contexts, capacity * sizeof(*contexts));

		if (!grown)
			return NULL;
		contexts         = grown;
		context_capacity = capacity;
	}
	while (at > 0 && contexts[at - 1].address > address)
		at--;
	ctx = &contexts[at];
	memmove(ctx + 1, ctx, (context_count - at) * sizeof(*ctx));
	memset(ctx, 0, sizeof(*ctx));
	ctx->address = address;
	context_count++;
	return ctx;
}

static void free_context(context_t *ctx)
{
	tiled_video_discard(ctx->frame_buffers, ctx->frame_buffers_size);
	avc_decoder_free(ctx->decoder);
	if (ctx->edram)
		block_free(&me_alloc, ctx->edram);
	if (ctx->frame_buffers)
		block_free(&me_alloc, ctx->frame_buffers);
}

/* The memory they hold is only given back if with_memory. Not when loading a savestate: that has its
 * own allocator, so the blocks belong to a world that no longer exists and freeing them would be
 * freeing someone else's memory. */
static void clear_contexts(bool with_memory)
{
	int i;

	tiled_video_clear();
	for (i = 0; i < context_count; i++)
	{
		if (with_memory)
			free_context(&contexts[i]);
		else
			avc_decoder_free(contexts[i].decoder);
	}
	pool_free(contexts);
	contexts         = NULL;
	context_count    = 0;
	context_capacity = 0;
}

void __VideocodecInit(void)
{
	clear_contexts(false);
	me_busy_until_us = 0;
	free_me_ram();
	block_alloc_shutdown(&me_alloc);
}

void __VideocodecShutdown(void)
{
	clear_contexts(true);
	free_me_ram();
	block_alloc_shutdown(&me_alloc);
}

static void context_state(PointerWrap *p, context_t *ctx, int version)
{
	STATE_DO(p, ctx->type);
	STATE_DO(p, ctx->frame_count);
	STATE_DO(p, ctx->frame_buffers);
	STATE_DO(p, ctx->frame_buffers_size);
	STATE_DO(p, ctx->frame_width);
	STATE_DO(p, ctx->frame_height);
	STATE_DO(p, ctx->edram);
	if (version >= 2)
	{
		/* Only a context that had one gets a decoder back; one without makes it at decode. */
		u8 has_decoder = ctx->decoder != NULL;

		STATE_DO(p, has_decoder);
		if (state_loading(p) && has_decoder)
			ctx->decoder = avc_decoder_new();
		avc_decoder_state(p, ctx->decoder);
	}
}

/* The Media Engine's memory. Empty until a video plays, and then it is the one copy - the contexts only
 * carry addresses into it. */
static void me_ram_state(PointerWrap *p)
{
	const int size = state_count(p, me_ram ? ME_MEM_SIZE : 0, 1);

	if (state_loading(p))
	{
		if (size == ME_MEM_SIZE)
		{
			if (!ensure_me_ram())
			{
				state_fail(p);
				return;
			}
		}
		else
		{
			free_me_ram();
			state_skip(p, size);
			return;
		}
	}
	if (size)
		state_do(p, me_ram, size);
}

void __VideocodecDoState(PointerWrap *p)
{
	int version, count, i;

	/* Only when it is written: what is measured is as large either way. */
	if (state_writing(p) && !tiled_video_resolve_all())
	{
		state_fail(p);
		return;
	}
	if (state_loading(p))
	{
		clear_contexts(false);
		/* States before version 2 don't have it, and the clock it was measured against just
		 * moved (maybe backwards): free. */
		me_busy_until_us = 0;
	}

	version = state_section(p, "sceVideocodec", 0, 2);
	if (!version)
	{
		if (state_loading(p))
		{
			/* A state from before this module. Don't keep the ME memory of the session
			 * before the load. */
			free_me_ram();
			block_alloc_shutdown(&me_alloc);
		}
		return;
	}

	/* The frame buffer allocations have to come back, or we'd lose track of memory the restored
	 * allocator still has handed out. From version 2 the decoders' pictures come back too; before
	 * that a load resumes with fresh decoders, up to the next keyframe. */
	count = state_count(p, context_count, 32);
	for (i = 0; i < count && !state_failed(p); i++)
	{
		if (state_loading(p))
		{
			context_t *ctx;
			u32 address = 0;

			STATE_DO(p, address);
			ctx = get_context(address);
			if (!ctx)
			{
				state_fail(p);
				break;
			}
			avc_decoder_free(ctx->decoder);
			ctx->decoder = NULL;
			context_state(p, ctx, version);
		}
		else
		{
			STATE_DO(p, contexts[i].address);
			context_state(p, &contexts[i], version);
		}
	}
	/* When the ME is free again: the next job's delay, and so when its caller wakes, depends on it. */
	if (version >= 2)
		STATE_DO(p, me_busy_until_us);

	me_ram_state(p);
	block_alloc_do_state(p, &me_alloc);
	state_section_end(p, "sceVideocodec");
}

u32 VideocodecFrameBufferLayout(int width, int height, int sizes[8], u32 offsets[8])
{
	/* buffer0/2 take the odd band out when the width isn't a multiple of 32. */
	const int left  = ((width + 16) >> 5) * (height >> 1) * 16;
	const int right = (width >> 5) * (height >> 1) * 16;
	u32 total       = 0;
	int i;

	/* Chroma is paired like luma (left/right of a band, then even/odd rows), which is what
	 * sceMpegBaseYCrCbCopy's flags assume: bit 0 selects buffers 0,1,4,5 and bit 1 selects 2,3,6,7.
	 * The sizes have to match that, or a copy writes the wrong count into a buffer someone else
	 * sized. */
	for (i = 0; i < 8; i++)
	{
		const int size = ((i & 1) ? right : left) >> (i >= 4 ? 1 : 0);

		if (sizes)
			sizes[i] = size;
		if (offsets)
			offsets[i] = total;
		total += (size + 63) & ~63;
	}
	return total;
}

/* The descriptor mpeg.prx passes in is empty: on hardware the ME owns the frame buffers and
 * reports where it put them. So allocate them here and fill in the eight buffer addresses. */
static bool publish_frame_buffers(context_t *ctx, u32 address, int width, int height, u32 buffers[8])
{
	u32 offsets[8];
	const u32 total = VideocodecFrameBufferLayout(width, height, NULL, offsets);
	int i;

	if (total == 0)
		return false;
	if (ctx->frame_buffers && (width != ctx->frame_width || height != ctx->frame_height))
	{
		tiled_video_discard(ctx->frame_buffers, ctx->frame_buffers_size);
		block_free(&me_alloc, ctx->frame_buffers);
		ctx->frame_buffers = 0;
	}
	if (!ctx->frame_buffers)
	{
		u32 size = total;
		u32 at   = ensure_me_ram() ? block_alloc(&me_alloc, &size, false, "VideocodecFrame") : (u32)-1;

		if (at == (u32)-1)
		{
			ERROR_LOG(LOG_ME, "sceVideocodec: no room in ME memory for %d bytes of frame buffers", (int)total);
			return false;
		}
		ctx->frame_buffers      = at;
		ctx->frame_buffers_size = total;
		ctx->frame_width        = width;
		ctx->frame_height       = height;
		INFO_LOG(LOG_ME, "sceVideocodec: %d bytes of frame buffers at %08x for %dx%d", (int)total, at, width, height);
	}

	/* mpeg.prx reads eight buffer addresses off the front of this structure (`lw` at 0x00..0x1C,
	 * verified in 1.3 at 08805698 and 1.8 at 08805898) and takes the frame dimensions from its own
	 * context. So write only the addresses; anything else at the front lands in slots 0 and 1,
	 * which sceMpegBaseYCrCbCopy then DMAs to. */
	if (!IsValidRange(address, 8 * 4))
		return false;
	for (i = 0; i < 8; i++)
	{
		buffers[i] = ctx->frame_buffers + offsets[i];
		WriteUnchecked_U32(buffers[i], address + i * 4);
	}
	return true;
}

/* Writes the decoded frame into the eight buffers the hardware uses: the exact inverse of
 * UntileYCbCr, which is what reads it back out - see there for the full layout. */
static void write_tiled(const u32 buffers[8], const avc_decoder_t *d, int width, int height)
{
	const int width2      = width >> 1;
	const int height2     = height >> 1;
	const u8 *luma        = avc_decoder_plane(d, 0);
	const u8 *cb          = avc_decoder_plane(d, 1);
	const u8 *cr          = avc_decoder_plane(d, 2);
	const int luma_stride = avc_decoder_stride(d, 0);
	const int cb_stride   = avc_decoder_stride(d, 1);
	const int cr_stride   = avc_decoder_stride(d, 2);
	int sizes[8];
	int b, x, y, k;

	if (!luma || !cb || !cr)
		return;
	VideocodecFrameBufferLayout(width, height, sizes, NULL);

	for (b = 0; b < 4; b++)
	{
		u8 *dst = sizes[b] > 0 ? MEGetPointerRange(buffers[b], sizes[b]) : NULL;
		int at  = 0;

		if (!dst)
			continue;
		for (x = (b & 1) * 16; x < width; x += 32)
		{
			const int run = width - x < 16 ? width - x : 16;

			for (y = b >> 1; y < height; y += 2, at += 16)
				if (at + run <= sizes[b])
					memcpy(dst + at, luma + (size_t)y * luma_stride + x, run);
		}
	}
	for (b = 0; b < 4; b++)
	{
		const int size = sizes[4 + b];
		u8 *dst        = size > 0 ? MEGetPointerRange(buffers[4 + b], size) : NULL;
		int at         = 0;

		if (!dst)
			continue;
		for (x = (b & 1) * 8; x < width2; x += 16)
		{
			const int fits = width2 - x < 8 ? width2 - x : 8;

			for (y = b >> 1; y < height2; y += 2, at += 16)
			{
				const u8 *from_cb = cb + (size_t)y * cb_stride + x;
				const u8 *from_cr = cr + (size_t)y * cr_stride + x;
				const int left    = (size - at) >> 1;
				const int run     = left < fits ? left : fits;

				for (k = 0; k < run; k++)
				{
					dst[at + k * 2]     = from_cb[k];
					dst[at + k * 2 + 1] = from_cr[k];
				}
			}
		}
	}
}

/* Every call here that reaches the ME blocks while it answers. Measured at 222MHz in pspautotests
 * video/mp4/mp4timing: Open, GetEDRAM, GetVersion and ReleaseEDRAM called directly, the rest through
 * mpeg.prx's thin wrappers. sceMpegCreate (Open, Init, GetVersion, SetMemory) took 26.9-28.0ms,
 * nearly all of it Init and SetMemory, which are charged together to Init here. sceMpegDelete took
 * 21.2ms, and 35.9ms in a run that had stopped the decoder twice first. An sceMpegAvcDecodeStop with
 * nothing held back took 132us (with three pictures to hand over, 4.9ms, the rest being their output). */
#define OPEN_US          96
#define GET_EDRAM_US     146
#define GET_VERSION_US   94
#define RELEASE_EDRAM_US 66
#define INIT_US          26600
#define STOP_US          132
#define DELETE_US        21000

static int me_call(int result, const char *reason, int us)
{
	return hleDelayResult(result, reason, MEScheduleJob(PowerScaleFromDefaultClock(us)));
}

/* Init and Delete take tens of milliseconds for the caller, but they don't hold the ME for that
 * long: queueing them there stalled the SAS mix behind them, and with it Jak and Daxter's sound
 * threads, whose last wake to video_sound_thread then came after the game had deleted it
 * (NOT_DORMANT, then the orphan reads a freed context). On hardware SAS keeps mixing through them:
 * pspautotests audio/timing/meshare saw ~1.3ms SAS calls throughout a 39ms sceMpegCreate and a 32ms
 * sceMpegDelete, the longest 2.2ms. */
static int caller_wait(int result, const char *reason, int us)
{
	return hleDelayResult(result, reason, PowerScaleFromDefaultClock(us));
}

static int sceVideocodecOpen(u32 address, int type)
{
	context_t *ctx;

	if (!IsValidRange(address, 96))
		return hleLogError(LOG_ME, -1, "bad context pointer");
	WriteUnchecked_U32(0x05100601, address + CTX_MAGIC);
	ctx = get_context(address);
	if (!ctx)
		return hleLogError(LOG_ME, -1, "no memory");
	ctx->type = type;
	/* The EDRAM the decoder needs, which mpeg.prx reads back and passes to GetEDRAM. */
	if (type == 0)
		WriteUnchecked_U32(0x3c2c, address + CTX_EDRAM_SIZE);
	return me_call(hleLogInfo(LOG_ME, 0, "type %d", type), "videocodec open", OPEN_US);
}

static int sceVideocodecInit(u32 address, int type)
{
	context_t *ctx;

	if (!IsValidRange(address, 96))
		return hleLogError(LOG_ME, -1, "bad context pointer");
	WriteUnchecked_U32(ReadUnchecked_U32(address + CTX_EDRAM) + 8, address + CTX_MEM);
	ctx = get_context(address);
	if (!ctx)
		return hleLogError(LOG_ME, -1, "no memory");
	if (ctx->decoder)
		avc_decoder_flush(ctx->decoder);
	else
		ctx->decoder = avc_decoder_new();
	ctx->frame_count = 0;
	ctx->type        = type;
	return caller_wait(hleLogInfo(LOG_ME, 0, "type %d", type), "videocodec init", INIT_US);
}

/* See me_ram for why this doesn't come out of the game's memory. */
static int sceVideocodecGetEDRAM(u32 address, int type)
{
	context_t *ctx;
	u32 size, at;

	(void)type;
	if (!IsValidRange(address, 96))
		return hleLogError(LOG_ME, -1, "bad context pointer");
	/* The firmware refuses rather than replacing one it already handed out, and a game that asks
	 * twice would otherwise leave the first block with nothing pointing at it. */
	if (ReadUnchecked_U32(address + CTX_EDRAM_RAW) != 0)
		return hleLogError(LOG_ME, SCE_MPEG_ERROR_AVC_INVALID_VALUE, "context already has EDRAM");
	/* Rounding as the firmware does it - the OR really is an OR, so every size ends in 0x3F. */
	size = (ReadUnchecked_U32(address + CTX_EDRAM_SIZE) + 63) | 0x3F;
	ctx  = get_context(address);
	at   = ctx && ensure_me_ram() ? block_alloc(&me_alloc, &size, false, "VideocodecEDRAM") : (u32)-1;
	if (at == (u32)-1)
		return hleLogError(LOG_ME, SCE_MPEG_ERROR_AVC_INVALID_VALUE, "no room in ME memory for %u bytes", size);
	ctx->edram = at;
	/* Both fields as hardware fills them: the raw value and the 64-byte-aligned one. The allocator
	 * works in 64-byte grains, so the two only differ in what they mean, not in value. */
	WriteUnchecked_U32(at, address + CTX_EDRAM);
	WriteUnchecked_U32(at, address + CTX_EDRAM_RAW);
	return me_call(hleLogInfo(LOG_ME, 0, "%u bytes at %08x in ME memory", size, at), "videocodec getedram", GET_EDRAM_US);
}

static int sceVideocodecReleaseEDRAM(u32 address)
{
	context_t *ctx;
	u32 token;

	if (!IsValidRange(address, 96))
		return hleLogError(LOG_ME, -1, "bad context pointer");
	/* Whether this context has one is recorded in the context struct, as on hardware. */
	token = ReadUnchecked_U32(address + CTX_EDRAM_RAW);
	if (!token)
		return hleLogError(LOG_ME, SCE_MPEG_ERROR_AVC_INVALID_VALUE, "context has no EDRAM");
	ctx = find_context(address);
	if (ctx && ctx->edram)
	{
		block_free(&me_alloc, ctx->edram);
		ctx->edram = 0;
	}
	WriteUnchecked_U32(0, address + CTX_EDRAM);
	WriteUnchecked_U32(0, address + CTX_EDRAM_RAW);
	return me_call(hleLogInfo(LOG_ME, 0, "released %08x", token), "videocodec releaseedram", RELEASE_EDRAM_US);
}

/* The access unit mpeg.prx points at is normally in Media Engine memory, which the DMA in
 * sceMpegBasePESpacketCopy has already filled in, so read it straight from there - the size is
 * the length it says it wrote. A caller pointing at main memory instead is served from there. */
static const u8 *access_unit(u32 address, int size)
{
	const u8 *au;

	if (size <= 0)
		return NULL;
	au = MEGetPointerRange(address, size);
	if (!au && IsValidRange(address, size))
	{
		PrepareVideoMemoryAccess(address, size);
		au = GetPointerUnchecked(address);
	}
	if (!au)
		WARN_LOG(LOG_ME, "sceVideocodecDecode: %d bytes at %08x is neither game nor ME memory", size, address);
	return au;
}

/* Has the frame in the ME's buffers, and the caller told where they are. */
static bool deliver_tiled(context_t *ctx, u32 address, int width, int height)
{
	const u32 list = ReadUnchecked_U32(address + CTX_YUV_STRUCT);
	u32 buffers[8];

	if (!IsValidRange(list, 8 * 4))
	{
		WARN_LOG(LOG_ME, "sceVideocodecDecode: type 0 without a usable buffer list");
		return false;
	}
	if (!publish_frame_buffers(ctx, list, width, height, buffers))
		return false;
	if (tiled_video_defer(ctx->decoder, buffers, width, height))
		return true;
	if (!avc_decoder_materialize(ctx->decoder))
		return false;
	write_tiled(buffers, ctx->decoder, width, height);
	return true;
}

static int sceVideocodecDecode(u32 address, int type)
{
	context_t *ctx;
	const u8 *au;
	u32 au_address, out, result;
	int au_size, au_bytes, width, height;
	bool got_frame;

	if (!IsValidRange(address, 96))
		return hleLogError(LOG_ME, -1, "bad context pointer");
	if (type != 0 && type != 1)
		return hleLogError(LOG_ME, -1, "unknown type %d", type);
	/* Only Open and Init create contexts. Keying off whatever address Decode is handed would let
	 * a game that never opens one accumulate decoders that nothing ever deletes. */
	ctx = find_context(address);
	if (!ctx)
		return hleLogError(LOG_ME, -1, "decode on a context that was never opened");
	if (!ctx->decoder)
		ctx->decoder = avc_decoder_new();
	if (!ctx->decoder)
		return hleLogError(LOG_ME, -1, "no memory");

	au_address = ReadUnchecked_U32(address + CTX_AU_DATA);
	au_size    = (int)ReadUnchecked_U32(address + CTX_AU_SIZE);
	out        = ReadUnchecked_U32(address + CTX_OUT_INFO);
	WriteUnchecked_U32(0, address + CTX_STATUS);
	if (!IsValidRange(out, 108))
		return hleLogError(LOG_ME, -1, "bad output descriptor");

	au        = access_unit(au_address, au_size);
	au_bytes  = au ? au_size : 0;
	got_frame = au && avc_decoder_decode(ctx->decoder, au, au_bytes, type == 0);
	width     = got_frame ? avc_decoder_width(ctx->decoder) : 0;
	height    = got_frame ? avc_decoder_height(ctx->decoder) : 0;

	/* Only the type 1 path fills the descriptor in. For type 0 the YCbCr descriptor sits just
	 * 0x40 bytes after this one - mpeg.prx allocates them adjacently - so writing the type 1
	 * fields here scribbles over the buffer addresses the colour conversion is about to read. */
	if (type == 0)
	{
		bool published;

		WriteUnchecked_U32(width, out + 8);
		WriteUnchecked_U32(height, out + 12);
		WriteUnchecked_U32(1, out + 28);
		/* The frame isn't announced until the buffers holding it have been published. Saying "one image
		 * decoded" and then failing to allocate would have mpeg.prx convert from whatever the descriptor
		 * pointed at last. */
		published = got_frame && deliver_tiled(ctx, address, width, height);
		/* images decoded - mpeg.prx won't convert without this */
		WriteUnchecked_U32(published ? 1 : 0, out + 32);
		WriteUnchecked_U32(published ? 0 : 1, out + 36);
	}
	else
	{
		WriteUnchecked_U32(au_address, out + OUT_DATA);
		WriteUnchecked_U32(au_size, out + OUT_SIZE);
		WriteUnchecked_U32(0x40, out + OUT_UNK12);
		WriteUnchecked_U32(au_size, out + OUT_CONSUMED);
		WriteUnchecked_U32(width, out + OUT_WIDTH);
		WriteUnchecked_U32(height, out + OUT_HEIGHT);
		WriteUnchecked_U32(got_frame ? 2 : 1, out + OUT_FRAME_READY);
		WriteUnchecked_U32(1, out + OUT_UNK64);
		WriteUnchecked_U32((u32)-1, out + OUT_UNK72);
		WriteUnchecked_U32(ctx->frame_count * 0x64, out + OUT_TIMESTAMP);
		WriteUnchecked_U32(2997, out + OUT_FPS);
		if (got_frame)
		{
			WriteUnchecked_U32(width, out + OUT_WIDTH_Y);
			WriteUnchecked_U32(width / 2, out + OUT_WIDTH_CR);
			WriteUnchecked_U32(width / 2, out + OUT_WIDTH_CB);
		}
	}
	if (got_frame)
		ctx->frame_count++;

	result = hleLogDebug(LOG_ME, 0, "type %d, %d bytes -> %s %dx%d",
		type, au_bytes, got_frame ? "frame" : "no frame yet", width, height);
	/* The decode takes real time on the ME: about 3.4ms for a 480x272 frame on a PSP, measured as
	 * sceMpegAvcDecode (5.8ms) less sceMpegAvcCsc alone (2.4ms), in pspautotests
	 * video/mpeg/playertiming. Movie players that present every decoded frame after a single
	 * vblank wait rely on decode, colour conversion and blit adding up to more than a vblank.
	 * It takes as long when the decoder holds the picture back: the first sceMpegAvcDecode calls of
	 * a stream, which return none, took 4.2-5.4ms in video/mp4/mp4timing. Until a picture has told
	 * us the size, assume full screen. */
	if (au_bytes > 0)
	{
		const int w  = avc_decoder_width(ctx->decoder) > 0 ? avc_decoder_width(ctx->decoder) : 480;
		const int h  = avc_decoder_height(ctx->decoder) > 0 ? avc_decoder_height(ctx->decoder) : 272;
		const int us = MEScheduleJob(PowerScaleFromDefaultClock((int)((s64)3400 * w * h / (480 * 272))));

		if (us > 0)
			return hleDelayResult(result, "videocodec decode", us);
	}
	return result;
}

/* Returning immediately from Stop or Delete is not correct, because a game can be relying on a
 * thread of its own getting to run once more before it tears things down. Jak and Daxter deletes
 * its video_sound_thread straight after sceVideocodecDelete without waiting for it to exit, and
 * with no time passing here the audio thread never gets to deliver the wake that would let it exit
 * - so the delete fails with NOT_DORMANT and the thread lives on, reading a context the game has
 * already freed. One audio mix block is 64 samples at 44100Hz, about 1.45ms, which Delete's
 * measured time is well above. */

static int sceVideocodecStop(u32 address, int type)
{
	context_t *ctx = find_context(address);

	(void)type;
	if (ctx && ctx->decoder)
		avc_decoder_flush(ctx->decoder);
	return me_call(hleLogInfo(LOG_ME, 0), "videocodec stop", STOP_US);
}

static int sceVideocodecDelete(u32 address, int type)
{
	context_t *ctx = find_context(address);

	(void)type;
	if (ctx)
	{
		free_context(ctx);
		context_count--;
		memmove(ctx, ctx + 1, (contexts + context_count - ctx) * sizeof(*ctx));
	}
	return caller_wait(hleLogInfo(LOG_ME, 0), "videocodec delete", DELETE_US);
}

static int sceVideocodecGetVersion(u32 address, int type)
{
	(void)type;
	if (!IsValidRange(address, 96))
		return hleLogError(LOG_ME, -1, "bad context pointer");
	/* The value a real PSP returns, read with JpcspTrace. */
	WriteUnchecked_U32(0x78, address + CTX_VERSION);
	return me_call(hleLogInfo(LOG_ME, 0), "videocodec getversion", GET_VERSION_US);
}

static int sceVideocodecGetSEI(u32 address, int type)
{
	(void)address;
	(void)type;
	return hleLogWarning(LOG_ME, 0, "UNIMPL");
}

static int sceVideocodecScanHeader(u32 address, int type)
{
	(void)address;
	(void)type;
	return hleLogWarning(LOG_ME, 0, "UNIMPL");
}

static int sceVideocodecGetFrameCrop(u32 address, int type)
{
	(void)address;
	(void)type;
	return hleLogWarning(LOG_ME, 0, "UNIMPL");
}

static int sceVideocodecSetMemory(u32 address, int type)
{
	(void)address;
	(void)type;
	return hleLogDebug(LOG_ME, 0);
}

/* 0x893B32B1. mpeg.prx runs this from sceMpegCreate, only in mode 1 (the path where the game reads
 * raw YCbCr out rather than letting sceMpegbase convert to RGB). On hardware it writes back the
 * 0x28-byte output descriptor at ctx+0x10 and issues ME video op 0x6D68B223 to configure the codec.
 * Nothing we run reaches it, so it stays a stub - implement it if a mode-1 game needs it. */
static int sceVideocodecSetMode(u32 address, int type)
{
	(void)address;
	(void)type;
	return hleLogWarning(LOG_ME, 0, "UNIMPL");
}

/* 0xD95C24D5. Hands a decoded frame back to the caller as three planes, which is what
 * sceMpegAvcCopyYCbCr is built on - the videocodec-level counterpart of sceMpegBaseYCrCbCopy.
 * Games that want the raw YCbCr rather than letting sceMpegbase convert to RGB use this and nothing
 * else (Monster Hunter Portable 3rd calls it once per decoded frame and never calls a Csc).
 *
 * mpeg.prx builds the descriptor on its own stack (AvcCopyDeeper in mpeg.prx 2.60) and avcodec.prx
 * reads it back at 0x800015c4, which is where the layout below comes from:
 *
 *   0x00  width in pixels        0x04  height in pixels
 *   0x0c  the eight frame buffers, but ordered 0,2,4,6 then 1,3,5,7 rather than 0..7
 *   0x2c  destination Y, then Cb at +width*height and Cr a further width*height/4 on - so the
 *         three planes are contiguous, and the caller gets ordinary planar YUV420. */
static int sceVideocodecCopyYCbCr(u32 address, int type)
{
	const u8 *src[8];
	u8 *planes[3];
	u32 buffers[8], dst[3];
	int sizes[8];
	int width, height, i;

	(void)type;
	if (!IsValidRange(address, 0x38))
		return hleLogError(LOG_ME, -1, "bad descriptor pointer");
	width  = (int)ReadUnchecked_U32(address + 0x00);
	height = (int)ReadUnchecked_U32(address + 0x04);
	if (width <= 0 || height <= 0 || width > 1024 || height > 1024)
		return hleLogError(LOG_ME, -1, "unreasonable frame size %dx%d", width, height);

	/* Back into the order the rest of our code uses: four luma, then four chroma. */
	for (i = 0; i < 8; i++)
		buffers[i < 4 ? i * 2 : i * 2 - 7] = ReadUnchecked_U32(address + 0x0c + i * 4);
	if (!MpegBaseFrame(buffers, width, height, src, sizes))
		return hleLogError(LOG_ME, -1, "YCbCr buffers not readable");

	for (i = 0; i < 3; i++)
	{
		const u32 size = i == 0 ? (u32)(width * height) : (u32)((width >> 1) * (height >> 1));

		dst[i] = ReadUnchecked_U32(address + 0x2c + i * 4);
		if (!IsValidRange(dst[i], size))
			return hleLogError(LOG_ME, -1, "plane %d (%08x, %d bytes) not writable", i, dst[i], (int)size);
		PrepareVideoMemoryAccess(dst[i], size);
		planes[i] = GetPointerWriteUnchecked(dst[i]);
	}
	UntileYCbCr(planes[0], planes[1], planes[2], src, sizes, width, height);
	return hleLogDebug(LOG_ME, 0, "%dx%d -> %08x %08x %08x", width, height, dst[0], dst[1], dst[2]);
}

HLE_WRAP2(HLE_RET, sceVideocodecOpen, N, N)
HLE_WRAP2(HLE_RET, sceVideocodecGetEDRAM, N, N)
HLE_WRAP2(HLE_RET, sceVideocodecInit, N, N)
HLE_WRAP2(HLE_RET, sceVideocodecDecode, N, N)
HLE_WRAP1(HLE_RET, sceVideocodecReleaseEDRAM, N)
HLE_WRAP2(HLE_RET, sceVideocodecSetMemory, N, N)
HLE_WRAP2(HLE_RET, sceVideocodecScanHeader, N, N)
HLE_WRAP2(HLE_RET, sceVideocodecDelete, N, N)
HLE_WRAP2(HLE_RET, sceVideocodecStop, N, N)
HLE_WRAP2(HLE_RET, sceVideocodecGetFrameCrop, N, N)
HLE_WRAP2(HLE_RET, sceVideocodecGetVersion, N, N)
HLE_WRAP2(HLE_RET, sceVideocodecGetSEI, N, N)
HLE_WRAP2(HLE_RET, sceVideocodecSetMode, N, N)
HLE_WRAP2(HLE_RET, sceVideocodecCopyYCbCr, N, N)

static const HLEFunction sceVideocodec[] =
{
	{ 0xC01EC829, Wrap_sceVideocodecOpen,         "sceVideocodecOpen",         'i', "xi", 0, 0 },
	{ 0x2D31F5B1, Wrap_sceVideocodecGetEDRAM,     "sceVideocodecGetEDRAM",     'i', "xi", 0, 0 },
	{ 0x17099F0A, Wrap_sceVideocodecInit,         "sceVideocodecInit",         'i', "xi", 0, 0 },
	{ 0xDBA273FA, Wrap_sceVideocodecDecode,       "sceVideocodecDecode",       'i', "xi", 0, 0 },
	{ 0x4F160BF4, Wrap_sceVideocodecReleaseEDRAM, "sceVideocodecReleaseEDRAM", 'i', "x",  0, 0 },
	{ 0x745A7B7A, Wrap_sceVideocodecSetMemory,    "sceVideocodecSetMemory",    'i', "xi", 0, 0 },
	{ 0x2F385E7F, Wrap_sceVideocodecScanHeader,   "sceVideocodecScanHeader",   'i', "xi", 0, 0 },
	{ 0x307E6E1C, Wrap_sceVideocodecDelete,       "sceVideocodecDelete",       'i', "xi", 0, 0 },
	{ 0xA2F0564E, Wrap_sceVideocodecStop,         "sceVideocodecStop",         'i', "xi", 0, 0 },
	{ 0x17CF7D2C, Wrap_sceVideocodecGetFrameCrop, "sceVideocodecGetFrameCrop", 'i', "xi", 0, 0 },
	{ 0x26927D19, Wrap_sceVideocodecGetVersion,   "sceVideocodecGetVersion",   'i', "xi", 0, 0 },
	{ 0x627B7D42, Wrap_sceVideocodecGetSEI,       "sceVideocodecGetSEI",       'i', "xi", 0, 0 },
	{ 0x893B32B1, Wrap_sceVideocodecSetMode,      "sceVideocodecSetMode",      'i', "xi", 0, 0 },
	{ 0xD95C24D5, Wrap_sceVideocodecCopyYCbCr,    "sceVideocodecCopyYCbCr",    'i', "xi", 0, 0 }
};

void Register_sceVideocodec(void)
{
	RegisterHLEModule("sceVideocodec", ARRAY_SIZE(sceVideocodec), sceVideocodec);
}
