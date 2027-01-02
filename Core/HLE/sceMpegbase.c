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

/* The Media Engine's colour space conversion, and the DMA that feeds it.
 *
 * mpeg.prx drives these directly, so they have to be real for the firmware module to run in place
 * of our sceMpeg HLE. */

#include <string.h>

#include "Core/HLE/HLEC.h"
#include "Core/HLE/MpegCscRow.h"
#include "Core/HLE/sceMpeg.h"
#include "Core/HLE/sceMpegbase.h"
#include "Core/HLE/scePower.h"
#include "Core/HLE/sceSas.h"
#include "Core/HLE/sceVideocodec.h"
#include "Core/HW/TiledVideoSurface.h"
#include "GPU/GPUC.h"

/* A frame's side at most, in pixels. */
#define MAX_SIDE 1024

/* Set by sceMpegBaseCscInit / sceMpegBaseCscSetPixelMode, and used when the caller passes 0. */
static int buffer_width = 512;
static int pixel_mode   = GE_CMODE_32BIT_ABGR8888;

void __MpegBaseInit(void)
{
	/* None of this survives a boot on hardware. */
	buffer_width = 512;
	pixel_mode   = GE_CMODE_32BIT_ABGR8888;
}

void __MpegBaseDoState(PointerWrap *p)
{
	const int version = state_section(p, "sceMpegbase", 0, 2);

	if (!version)
		return;
	/* The pixel mode decides both the colour packing and the bytes per pixel of the output, and a
	 * game sets it once per movie rather than per frame - so without it here, a state resumed
	 * mid-movie converted at the default until the next sceMpegBaseCscInit, which may never come. */
	STATE_DO(p, buffer_width);
	STATE_DO(p, pixel_mode);
	if (version < 2)
	{
		/* The gathered PES payloads, by address. They live in Media Engine memory now, which
		 * sceVideocodec saves. */
		int count = state_count(p, 0, 8);

		while (count-- > 0 && !state_failed(p))
		{
			state_skip(p, 4);
			state_skip(p, (size_t)state_count(p, 0, 1));
		}
	}
	state_section_end(p, "sceMpegbase");
}

/* p points to SceMpegLLI structures of video frame blocks. */
static u32 sceMpegBasePESpacketCopy(u32 p)
{
	const u32 lli_size = sizeof(SceMpegLLI);
	const SceMpegLLI *lli;
	u32 at;
	u32 first_dest = 0;
	int blocks     = 0;
	int copied     = 0;
	int i;

	for (at = p; (lli = GUEST_PTR(const SceMpegLLI, at)) != NULL; at += lli_size)
	{
		blocks++;
		if (lli->Next == 0)
			break;
	}
	MpegSetPmpVideoSource(p, blocks);

	/* The DMA copy. Each block specifies where in ME memory it lands. In some games that use very small
	 * reads, multiple of these blocks will form one video frame packet - so we can't just keep track of
	 * block addresses, we have to copy them to a simulated ME memory. */
	for (i = 0, at = p; i < blocks; i++, at += lli_size)
	{
		u8 *me;
		u32 src, dst;
		int size;

		lli = GUEST_PTR(const SceMpegLLI, at);
		if (!lli)
			break;
		src  = lli->pSrc;
		dst  = lli->pDst;
		size = lli->iSize;
		if (i == 0)
			first_dest = dst;
		/* The list is game-supplied, so check the span validity before taking a pointer to it. */
		if (size <= 0 || !IsValidRange(src, size))
			continue;
		PrepareVideoMemoryAccess(src, size);
		me = MEGetPointerRange(dst, size);
		if (me)
			memcpy(me, GetPointerUnchecked(src), size);
		else if (IsValidRange(dst, size))
			MemcpyGuestUnchecked(dst, src, size);
		else
		{
			WARN_LOG(LOG_Mpeg, "sceMpegBasePESpacketCopy: %d bytes to %08x went nowhere", size, dst);
			continue;
		}
		copied += size;
	}

	DEBUG_LOG(LOG_Mpeg, "sceMpegBasePESpacketCopy(%08x), %d block(s) -> %08x, %d bytes", p, blocks, first_dest, copied);
	return hleNoLog(0);
}

/* --- sceMpegbase colour conversion ---------------------------------------------------------
 *
 * mpeg.prx hands the ME's decoded output to these to be converted to RGB. The descriptor it
 * passes is 48 bytes, which matches the range mpegbase.prx bounds-checks before using it.
 *
 * mpeg.prx builds this on its own stack before each call (1.3 at 08805698, 1.8 at 08805898, the
 * same shape) from the eight buffer addresses sceVideocodec published and the dimensions from its
 * own context. mpegbase.prx reads the dimensions at 0x00/0x04 and the eight buffers at 0x10..0x2c.
 *
 * The buffers live either in Media Engine memory (a freshly decoded frame) or in the game's
 * memory (once sceMpegBaseYCrCbCopy has moved one out). */
typedef struct
{
	s32 height;        /* 0x00  in macroblocks */
	s32 width;         /* 0x04 */
	s32 unk08;
	s32 unk0c;
	u32 buffer[8];     /* 0x10  four luma, then four chroma */
} csc_t;
typedef char check_csc_size[sizeof(csc_t) == 0x30 ? 1 : -1];

/* Addresses in these descriptors are in Media Engine space. The exception is a frame that
 * sceMpegBaseYCrCbCopy has moved into game's memory, which is why there is a second look.
 * TODO: Although, this should really be revisited - the caller should know what space it's in. */
static const u8 *frame_pointer(u32 address, int size)
{
	const u8 *me = MEGetPointerRange(address, size);

	if (me)
		return me;
	if (!IsValidRange(address, size))
		return NULL;
	PrepareVideoMemoryAccess(address, size);
	return GetPointerUnchecked(address);
}

/* The ME doesn't write plain planar YCbCr. The layout below was established by analysing
 * sceMpegBaseYCrCbCopy output on a real PSP (documented in JPCSP's sceVideocodec), and it uses
 * all eight buffers in the descriptor:
 *
 *   The image is divided into vertical bands 32 pixels wide, each split into two 16-pixel halves.
 *   Luma is one byte per pixel, and which buffer a row lands in depends on whether it is even or
 *   odd:
 *     buffer0: left half,  even rows        buffer1: right half, even rows
 *     buffer2: left half,  odd rows         buffer3: right half, odd rows
 *   Within a buffer, rows are stored 16 bytes at a time, band by band, top to bottom.
 *
 *   Chroma is one (Cb,Cr) byte pair per 2x2 pixel square, so in chroma coordinates the bands are
 *   16 wide with 8-pixel halves, and the same even/odd split applies:
 *     buffer4: left half,  even chroma rows  buffer5: right half, even chroma rows
 *     buffer6: left half,  odd chroma rows   buffer7: right half, odd chroma rows */
void UntileYCbCr(u8 *luma, u8 *cb, u8 *cr, const u8 *const src[8], const int sizes[8], int width, int height)
{
	const int width2  = width >> 1;
	const int height2 = height >> 1;
	int b, x, y, k, at;

	for (b = 0; b < 4; b++)
	{
		if (!src[b])
			continue;
		at = 0;
		for (x = (b & 1) * 16; x < width; x += 32)
		{
			const int run = width - x < 16 ? width - x : 16;

			for (y = b >> 1; y < height; y += 2, at += 16)
				if (at + run <= sizes[b])
					memcpy(luma + (size_t)y * width + x, src[b] + at, run);
		}
	}
	for (b = 0; b < 4; b++)
	{
		if (!src[b + 4])
			continue;
		at = 0;
		for (x = (b & 1) * 8; x < width2; x += 16)
		{
			for (y = b >> 1; y < height2; y += 2, at += 16)
			{
				/* How many of the 8 fit both in the row and in what the buffer actually holds. */
				const int left = (sizes[b + 4] - at) >> 1;
				const int fits = width2 - x < 8 ? width2 - x : 8;
				const int run  = left < fits ? left : fits;
				const u8 *from = src[b + 4] + at;
				u8 *to_cb      = cb + (size_t)y * width2 + x;
				u8 *to_cr      = cr + (size_t)y * width2 + x;

				for (k = 0; k < run; k++)
				{
					to_cb[k] = from[k * 2];
					to_cr[k] = from[k * 2 + 1];
				}
			}
		}
	}
}

bool MpegBaseFrame(const u32 buffers[8], int width, int height, const u8 *src[8], int sizes[8])
{
	int i;

	VideocodecFrameBufferLayout(width, height, sizes, NULL);
	for (i = 0; i < 8; i++)
	{
		src[i] = NULL;
		if (sizes[i] <= 0)
			continue;
		src[i] = frame_pointer(buffers[i], sizes[i]);
		if (!src[i])
			return false;
	}
	return true;
}

static INLINE int clamp255(int v)
{
	return v < 0 ? 0 : v > 255 ? 255 : v;
}

/* Alpha comes out zero, not opaque. That is what the hardware does - our sceMpeg HLE masks it
 * off for the same reason, and names Sword Art Online as a game that depends on it, because it
 * doesn't clear the alpha in the buffer it hands over and expects the video to leave it clear.
 * Stored through memcpy: a destination in emulated memory need not be aligned. */
static INLINE void csc_pixel(u8 *out, int mode, int y, int cb, int cr)
{
	const int c = 298 * (y - 16) + 128;
	const int r = clamp255((c + 409 * (cr - 128)) >> 8);
	const int g = clamp255((c - 100 * (cb - 128) - 208 * (cr - 128)) >> 8);
	const int b = clamp255((c + 516 * (cb - 128)) >> 8);
	u32 p32;
	u16 p16;

	switch (mode)
	{
	case GE_CMODE_16BIT_BGR5650:
		p16 = (u16)(((b >> 3) << 11) | ((g >> 2) << 5) | (r >> 3));
		break;
	case GE_CMODE_16BIT_ABGR5551:
		p16 = (u16)(((b >> 3) << 10) | ((g >> 3) << 5) | (r >> 3));
		break;
	case GE_CMODE_16BIT_ABGR4444:
		p16 = (u16)(((b >> 4) << 8) | ((g >> 4) << 4) | (r >> 4));
		break;
	default:
		p32 = ((u32)b << 16) | (g << 8) | r;
		memcpy(out, &p32, 4);
		return;
	}
	memcpy(out, &p16, 2);
}

/* width pixels of a row, from x on in the planes' rows. */
static INLINE void csc_row_as(u8 *out, int mode, const u8 *luma, const u8 *cb, const u8 *cr, int x, int width)
{
	const int bpp = mode == GE_CMODE_32BIT_ABGR8888 ? 4 : 2;
	const int end = x + width;

	/* An odd left edge starts on the second pixel of a chroma sample. */
	if ((x & 1) && x < end)
	{
		csc_pixel(out, mode, luma[x], cb[x >> 1], cr[x >> 1]);
		out += bpp;
		x++;
	}
	/* The bulk 16 at a time, where SSE2 or NEON is there. */
	{
		const int done = MpegCscRow(out, mode, luma + x, cb + (x >> 1), cr + (x >> 1), end - x);

		out += done * bpp;
		x   += done;
	}
	for (; x < end; x++, out += bpp)
		csc_pixel(out, mode, luma[x], cb[x >> 1], cr[x >> 1]);
}

/* MpegCscRow's modes have the GE's numbers. */
static void csc_row(u8 *out, int mode, const u8 *luma, const u8 *cb, const u8 *cr, int x, int width)
{
	switch (mode)
	{
	case GE_CMODE_16BIT_BGR5650:
		csc_row_as(out, GE_CMODE_16BIT_BGR5650, luma, cb, cr, x, width);
		break;
	case GE_CMODE_16BIT_ABGR5551:
		csc_row_as(out, GE_CMODE_16BIT_ABGR5551, luma, cb, cr, x, width);
		break;
	case GE_CMODE_16BIT_ABGR4444:
		csc_row_as(out, GE_CMODE_16BIT_ABGR4444, luma, cb, cr, x, width);
		break;
	default:
		csc_row_as(out, GE_CMODE_32BIT_ABGR8888, luma, cb, cr, x, width);
		break;
	}
}

static size_t row_bytes(int stride, int mode)
{
	return (size_t)stride * (mode == GE_CMODE_16BIT_BGR5650 || mode == GE_CMODE_16BIT_ABGR5551
		|| mode == GE_CMODE_16BIT_ABGR4444 ? 2 : 4);
}

void MpegCscPlanes(u8 *dest, int stride, int mode, const u8 *luma, int luma_stride,
	const u8 *cb, const u8 *cr, int chroma_stride, int x, int y, int width, int height)
{
	const size_t pitch = row_bytes(stride, mode);
	int row;

	for (row = y; row < y + height; row++, dest += pitch)
		csc_row(dest, mode, luma + (size_t)row * luma_stride, cb + (size_t)(row >> 1) * chroma_stride,
			cr + (size_t)(row >> 1) * chroma_stride, x, width);
}

/* 8 (Cb, Cr) pairs. */
static INLINE void split_chroma(u8 *cb, u8 *cr, const u8 *from)
{
#if defined(MPEGCSC_SSE2)
	const __m128i pairs = _mm_loadu_si128((const __m128i *)from);
	const __m128i b     = _mm_and_si128(pairs, _mm_set1_epi16(0xFF));
	const __m128i r     = _mm_srli_epi16(pairs, 8);

	_mm_storel_epi64((__m128i *)cb, _mm_packus_epi16(b, b));
	_mm_storel_epi64((__m128i *)cr, _mm_packus_epi16(r, r));
#else
	int k;

	for (k = 0; k < 8; k++)
	{
		cb[k] = from[k * 2];
		cr[k] = from[k * 2 + 1];
	}
#endif
}

/* A row at a time is untangled, right before it is converted: whole bands of 32 pixels. */
void MpegCscTiled(u8 *dest, int stride, int mode, const u8 *const src[8], int frame_width,
	int frame_height, int x, int y, int width, int height)
{
	const size_t pitch       = row_bytes(stride, mode);
	const size_t luma_band   = (size_t)(frame_height >> 1) * 16;
	const size_t chroma_band = (size_t)(frame_height >> 2) * 16;
	const int first          = x & ~31;
	const int end            = x + width;
	u8 luma[MAX_SIDE + 16], cb[MAX_SIDE / 2 + 8], cr[MAX_SIDE / 2 + 8];
	int row, at;

	(void)frame_width;
	for (row = y; row < y + height; row++, dest += pitch)
	{
		const u8 *left  = src[(row & 1) << 1];
		const u8 *right = src[(row & 1) << 1 | 1];
		size_t from     = (first >> 5) * luma_band + (size_t)(row >> 1) * 16;

		for (at = first; at < end; at += 32, from += luma_band)
		{
			memcpy(luma + at, left + from, 16);
			/* The last band can be half a one. */
			if (at + 16 < end)
				memcpy(luma + at + 16, right + from, 16);
		}
		if (row == y || !(row & 1))
		{
			const int half = row >> 1;

			left  = src[4 | (half & 1) << 1];
			right = src[5 | (half & 1) << 1];
			from  = (first >> 5) * chroma_band + (size_t)(half >> 1) * 16;
			for (at = first >> 1; at < (end + 1) >> 1; at += 16, from += chroma_band)
			{
				split_chroma(cb + at, cr + at, left + from);
				if (at * 2 + 16 < end)
					split_chroma(cb + at + 8, cr + at + 8, right + from);
			}
		}
		csc_row(dest, mode, luma, cb, cr, x, width);
	}
}

/* This runs on the DMACPLUS and takes real time. A psmfplayer game blits the current video
 * frame every render frame while it waits for the next, so an instant return is a tight loop
 * that never yields and starves the audio thread that paces playback, and the A/V pipeline
 * deadlocks a few frames in (SOCOM: Tactical Strike hangs exactly here). Our sceMpeg HLE delays
 * sceMpegAvcCsc the same way. On a PSP, sceMpegAvcCsc of a 480x272 frame to 8888 takes 2.4ms
 * (pspautotests video/mpeg/playertiming). */
static int csc_delay(int width, int height)
{
	const int us = PowerScaleFromDefaultClock((int)((s64)2400 * width * height / (480 * 272)));

	return us > 1 ? us : 1;
}

/* The shared body of sceMpegBaseCscAvc and sceMpegBaseCscAvcRange - the former is just the
 * latter over the whole frame. */
static int csc_range(u32 dest_address, u32 csc_address, int stride, int x, int y, int range_width, int range_height)
{
	const csc_t *csc = GUEST_PTR(const csc_t, csc_address);
	const u8 *src[8];
	u32 buffers[8];
	int sizes[8];
	int width, height;
	u32 dest_size;

	if (!csc)
		return hleLogError(LOG_Mpeg, -1, "bad csc struct pointer");
	if (stride == 0)
		stride = buffer_width;
	memcpy(buffers, csc->buffer, sizeof(buffers));
	width  = (int)((u32)csc->width << 4);
	height = (int)((u32)csc->height << 4);
	if (width <= 0 || height <= 0 || width > MAX_SIDE || height > MAX_SIDE)
		return hleLogError(LOG_Mpeg, -1, "unreasonable frame size %dx%d", width, height);
	if (range_width <= 0 || range_height <= 0)
		return hleLogDebug(LOG_Mpeg, 0, "empty range");
	if (x < 0 || y < 0 || x >= width || y >= height || stride <= 0)
		return hleLogError(LOG_Mpeg, -1, "range outside the frame");
	if (range_width > width - x)
		range_width = width - x;
	if (range_height > height - y)
		range_height = height - y;
	/* The output buffer is sized from the stride below, so a row can't be wider than one. Every
	 * game seen so far passes a stride comfortably wider than the frame (512 for 480), but nothing
	 * guarantees it, and writing a wider row than we measured would run off the end of the buffer. */
	if (range_width > stride)
		range_width = stride;

	if (pixel_mode == GE_CMODE_32BIT_ABGR8888 && x == 0 && y == 0 && range_width == width && range_height == height)
	{
		gpu_video_t *video = tiled_video_find(buffers, width, height);

		if (video)
			__SasWaitForMix();
		if (video && gpu_video_write(video, dest_address, stride, width, height))
			return hleDelayResult(hleLogDebug(LOG_Mpeg, 0, "GPU %dx%d -> %08x", width, height, dest_address),
				"mpegbase csc", csc_delay(width, height));
	}

	if (!MpegBaseFrame(buffers, width, height, src, sizes))
		return hleLogError(LOG_Mpeg, -1, "YCbCr buffers not readable");

	dest_size = (u32)range_height * (u32)row_bytes(stride, pixel_mode);
	if ((u64)range_height * row_bytes(stride, pixel_mode) > 0x7FFFFFFF || !IsValidRange(dest_address, dest_size))
		return hleLogError(LOG_Mpeg, -1, "output buffer not writable");
	PrepareVideoMemoryAccess(dest_address, dest_size);
	MpegCscTiled(GetPointerWriteUnchecked(dest_address), stride, pixel_mode, src, width, height,
		x, y, range_width, range_height);
	/* The CPU just wrote a video frame into what is usually a display buffer. The hardware backends
	 * don't see that on their own, so without telling them the screen keeps showing the last frame
	 * the GE drew (the same notification our sceMpegAvcCsc HLE does). */
	gpu_wrote_pixels(dest_address, dest_size, stride, pixel_mode);
	return hleDelayResult(hleLogDebug(LOG_Mpeg, 0, "%dx%d at %d,%d -> %08x stride %d",
		range_width, range_height, x, y, dest_address, stride), "mpegbase csc", csc_delay(range_width, range_height));
}

static int sceMpegBaseCscInit(int width)
{
	buffer_width = width ? width : 512;
	return hleLogInfo(LOG_Mpeg, 0, "bufferWidth %d", width);
}

/* Sets the output pixel format for the conversions below. The official name isn't known - this one
 * says what it does. Inside mpegbase.prx it stores the value and hands it to the DMACPLUS colour
 * conversion hardware, and mpeg.prx gets it by indexing a table of {1, 2, 3, 0} with the pixel mode
 * the game passed to sceMpegAvcDecodeMode. So the numbering is its own, not the GE's. */
static int sceMpegBaseCscSetPixelMode(int mode)
{
	if (mode < 0 || mode > 3)
		return hleLogError(LOG_Mpeg, -1, "bad pixel mode %d", mode);
	pixel_mode = mode == 0 ? GE_CMODE_32BIT_ABGR8888 : GE_CMODE_16BIT_BGR5650 + mode - 1;
	return hleLogInfo(LOG_Mpeg, 0, "pixel mode %d -> GE mode %d", mode, pixel_mode);
}

static int sceMpegBaseCscAvc(u32 dest, u32 unknown, int stride, u32 csc)
{
	(void)unknown;
	/* The whole frame, and more than any can be: it is clamped to the real size. */
	return csc_range(dest, csc, stride, 0, 0, MAX_SIDE, MAX_SIDE);
}

static u32 sceMpegBaseCscAvcRange(u32 dest, u32 unknown, u32 range, int stride, u32 csc)
{
	(void)unknown;
	if (!IsValidRange(range, 16))
		return hleLogError(LOG_Mpeg, -1, "bad range pointer");
	/* Also in macroblocks. */
	return csc_range(dest, csc, stride,
		(int)(ReadUnchecked_U32(range + 0) << 4), (int)(ReadUnchecked_U32(range + 4) << 4),
		(int)(ReadUnchecked_U32(range + 8) << 4), (int)(ReadUnchecked_U32(range + 12) << 4));
}

/* Moves a decoded frame between two sets of buffers. Both arguments are descriptors; what gets
 * copied is the pixels they point at, not the descriptors.
 *
 * mpegbase.prx builds a DMA list over the eight buffers (080010f8 in mpegbase_260.prx): flag bit 0
 * selects buffers 0,1,4,5 and bit 1 selects 2,3,6,7, with the per-buffer sizes sceVideocodec lays
 * its frame out with. mpeg.prx always passes 3 (all eight). The source is the ME's frame; the
 * destination is wherever the caller wants it (for psmfplayer, a slot in its output pool). */
static int sceMpegBaseYCrCbCopy(u32 dst_address, u32 src_address, int flags)
{
	const csc_t *dst = GUEST_PTR(const csc_t, dst_address);
	const csc_t *src = GUEST_PTR(const csc_t, src_address);
	u32 from[8], to[8];
	int sizes[8];
	int width, height, i;
	int copied = 0;

	if (!dst || !src)
		return hleLogError(LOG_Mpeg, -1, "bad descriptor pointer");
	/* The destination descriptor carries the dimensions in macroblocks (as the colour conversion's
	 * does); the stack-built source descriptor states them in pixels, so read the destination. */
	width  = (int)((u32)dst->width << 4);
	height = (int)((u32)dst->height << 4);
	if (width <= 0 || height <= 0 || width > MAX_SIDE || height > MAX_SIDE)
		return hleLogError(LOG_Mpeg, -1, "unreasonable frame size %dx%d", width, height);
	memcpy(from, src->buffer, sizeof(from));
	memcpy(to, dst->buffer, sizeof(to));
	if ((flags & 3) == 3)
	{
		gpu_video_t *video = tiled_video_find(from, width, height);

		if (video && tiled_video_remember(video, to, width, height, false))
			return hleLogDebug(LOG_Mpeg, 0, "GPU YCbCr copy %dx%d", width, height);
	}
	VideocodecFrameBufferLayout(width, height, sizes, NULL);
	for (i = 0; i < 8; i++)
	{
		/* Buffers 0,1,4,5 go with bit 0 and 2,3,6,7 with bit 1 (the even and odd row halves of luma
		 * and chroma). */
		const int bit = (i & 3) < 2 ? 1 : 2;
		const u8 *pixels;

		if (!(flags & bit) || sizes[i] <= 0)
			continue;
		pixels = frame_pointer(from[i], sizes[i]);
		if (!pixels)
			return hleLogError(LOG_Mpeg, -1, "source buffer %d not readable", i);
		if (!IsValidRange(to[i], sizes[i]))
			return hleLogError(LOG_Mpeg, -1, "destination buffer %d (%08x, %d bytes) not writable", i, to[i], sizes[i]);
		MemcpyToGuestUnchecked(to[i], pixels, sizes[i]);
		copied += sizes[i];
	}
	return hleLogDebug(LOG_Mpeg, 0, "flags %d, %dx%d, %d bytes", flags, width, height, copied);
}

HLE_WRAP1(HLE_RET, sceMpegBasePESpacketCopy, N)
HLE_WRAP1(HLE_RET, sceMpegBaseCscInit, N)
HLE_WRAP1(HLE_RET, sceMpegBaseCscSetPixelMode, N)
HLE_WRAP4(HLE_RET, sceMpegBaseCscAvc, N, N, N, N)
HLE_WRAP5(HLE_RET, sceMpegBaseCscAvcRange, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceMpegBaseYCrCbCopy, N, N, N)

static const HLEFunction sceMpegbase[] =
{
	{ 0xBEA18F91, Wrap_sceMpegBasePESpacketCopy,   "sceMpegBasePESpacketCopy", 'x', "x",     0, 0 },
	{ 0x492B5E4B, Wrap_sceMpegBaseCscInit,         "sceMpegBaseCscInit",       'i', "i",     0, 0 },
	{ 0x0530BE4E, Wrap_sceMpegBaseCscSetPixelMode, "sceMpegbase_0530BE4E",     'i', "i",     0, 0 },
	{ 0x91929A21, Wrap_sceMpegBaseCscAvc,          "sceMpegBaseCscAvc",        'i', "xxix",  0, 0 },
	{ 0x304882E1, Wrap_sceMpegBaseCscAvcRange,     "sceMpegBaseCscAvcRange",   'x', "xxxix", 0, 0 },
	{ 0x7AC0321A, Wrap_sceMpegBaseYCrCbCopy,       "sceMpegBaseYCrCbCopy",     'i', "xxi",   0, 0 }
};

void Register_sceMpegbase(void)
{
	RegisterHLEModule("sceMpegbase", ARRAY_SIZE(sceMpegbase), sceMpegbase);
}
