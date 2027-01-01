/* Copyright (c) 2012- PPSSPP Project.
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 */

/* media_engine_write_rows against a scalar reference: every pixel mode,
 * clipped and offset ranges, destination lines narrower than the frame and
 * heights that are not a multiple of the 8-row swizzle block. Guard bytes
 * around each destination catch any write past what the caller owns.
 * Then PSMF headers that promise more streams and entry points than there is memory. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/scePsmf.h"
#include "Core/HW/MediaEngine.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemMapC.h"
#include "Core/System.h"
#include "GPU/ge_constants.h"
#include "testutil.h"

#define GUARD 64
#define GUARD_BYTE 0xA5

static int failures;
#define CHECK(c, what) do { if (!(c)) { failures++; printf("FAIL: "); printf what; printf("\n"); } } while (0)

/* What is asked for: lines of frame_width, the source's size, and the part of it */
typedef struct rows
{
   int mode;
   bool swizzle;
   int frame_width, src_w, src_h;
   int x, y, w, h;
} rows_t;

static const char *describe(const rows_t *r)
{
   static char text[128];

   sprintf(text, "mode %d swz %d fw %d (%d,%d %dx%d)", r->mode, r->swizzle, r->frame_width, r->x, r->y, r->w, r->h);
   return text;
}

static int write_rows(unsigned char *dest, const rows_t *r, const unsigned char *src)
{
   return media_engine_write_rows(dest, r->swizzle, r->frame_width, r->mode, src, r->src_w, r->src_h, r->x, r->y, r->w, r->h);
}

/* What a PSP video row write produces: the source pixel with alpha cleared. */
static void ref_pixel(unsigned char *d, const unsigned char *s, int mode)
{
   d[0] = s[0];
   d[1] = s[1];
   if (mode == GE_CMODE_16BIT_ABGR5551)
      d[1] &= 0x7F;
   else if (mode == GE_CMODE_16BIT_ABGR4444)
      d[1] &= 0x0F;
   else if (mode == GE_CMODE_32BIT_ABGR8888)
   {
      d[2] = s[2];
      d[3] = 0;
   }
}

/* Rows into blocks of 16 bytes by 8 */
static void swizzle(const unsigned char *src, unsigned char *dest, int bxc, int byc, int pitch)
{
   int bx, by, n;

   for (by = 0; by < byc; by++)
      for (bx = 0; bx < bxc; bx++)
         for (n = 0; n < 8; n++, dest += 16)
            memcpy(dest, src + (by * 8 + n) * pitch + bx * 16, 16);
}

static void run_case(const rows_t *r)
{
   const int bpp = r->mode == GE_CMODE_32BIT_ABGR8888 ? 4 : 2;
   const int line = r->frame_width * bpp;
   /* The caller owns line * h bytes; a swizzled write covers whole 8-row blocks. */
   const int rows = r->swizzle ? (r->h + 7) / 8 * 8 : r->h;
   const size_t owned = (size_t)line * rows, src_size = (size_t)r->src_w * r->src_h * bpp;
   unsigned char *src = (unsigned char *)test_alloc(src_size);
   /* The destination is exactly what the caller owns, with guards either side. */
   unsigned char *buf = (unsigned char *)test_alloc(owned + 2 * GUARD), *dest = buf + GUARD;
   unsigned char *linear = (unsigned char *)test_alloc(owned), *expect = (unsigned char *)test_alloc(owned);
   bool outside = false;
   int cw = r->w, ch = r->h, i, c, ret;
   size_t n;

   for (n = 0; n < src_size; n++)
      src[n] = (unsigned char)(n * 131 + 7);
   memset(buf, GUARD_BYTE, owned + 2 * GUARD);

   ret = write_rows(dest, r, src);
   CHECK(ret == line * r->h, ("%s: returned %d, want %d", describe(r), ret, line * r->h));
   for (i = 0; i < GUARD; i++)
      if (buf[i] != GUARD_BYTE || dest[owned + i] != GUARD_BYTE)
         outside = true;
   CHECK(!outside, ("%s: wrote outside the destination", describe(r)));

   /* Clip exactly as the PSP rect rules say, independently of the code under test. */
   if (cw > r->src_w - r->x)
      cw = r->src_w - r->x;
   if (ch > r->src_h - r->y)
      ch = r->src_h - r->y;
   if (cw > r->frame_width)
      cw = r->frame_width;
   if (r->x < 0 || r->y < 0 || cw < 0 || ch < 0)
      cw = ch = 0;

   /* Linear expectation: written pixels, untouched bytes elsewhere (zero in the swizzle temp). */
   memset(linear, r->swizzle ? 0 : GUARD_BYTE, owned);
   memset(expect, GUARD_BYTE, owned);
   for (i = 0; i < ch; i++)
      for (c = 0; c < cw; c++)
         ref_pixel(linear + (size_t)i * line + (size_t)c * bpp,
               src + ((size_t)(r->y + i) * r->src_w + (r->x + c)) * bpp, r->mode);
   if (!r->swizzle)
      memcpy(expect, linear, owned);
   else if (cw > 0 && ch > 0)
      /* Only the clipped rows' blocks are written; an empty clip writes nothing. */
      swizzle(linear, expect, line / 16, (ch + 7) / 8, line);
   CHECK(!memcmp(expect, dest, owned), ("%s: pixels differ from the reference", describe(r)));
   free(src);
   free(buf);
   free(linear);
   free(expect);
}

static u32 call(u32 nid, u32 a0, u32 a1)
{
   const HLEFunction *func = GetSyscallFunctionData(hle_syscall_op("scePsmf", nid), 0);

   currentMIPS->r[MIPS_REG_A0] = a0;
   currentMIPS->r[MIPS_REG_A1] = a1;
   func->func();
   return currentMIPS->r[MIPS_REG_V0];
}

/* A movie's header in the last size bytes of RAM, with one video stream and its entry points at
 * ep_offset, saying it has streams and ep_count of them. */
static void run_header(u32 size, int streams, u32 ep_offset, u32 ep_count, u32 want, u32 want_streams, u32 want_ep)
{
   static const u32 fields[4] = { 0x464D5350, 0x35313030, 0x00080000, 0x00100000 };
   const u32 psmf = 0x08900000, header = 0x08000000 + g_MemorySize - size;
   unsigned char *data = GetPointerWriteUnchecked(header);
   u32 got, got_streams, got_ep;
   int i;

   memset(data, 0, size);
   memcpy(data, fields, size < 16 ? size : 16);
   if (size >= 0x82)
   {
      data[0x80] = (unsigned char)(streams >> 8);
      data[0x81] = (unsigned char)streams;
   }
   if (size >= 0x92)
   {
      data[0x82] = 0xE0;
      for (i = 0; i < 4; i++)
      {
         data[0x86 + i] = (unsigned char)(ep_offset >> (24 - i * 8));
         data[0x8A + i] = (unsigned char)(ep_count >> (24 - i * 8));
      }
      data[0x8E] = 480 / 16;
      data[0x8F] = 272 / 16;
   }
   got = call(0xC22C8327, psmf, header);
   CHECK(got == want, ("header of %u bytes: %08x, want %08x", size, got, want));
   if (got != 0)
      return;
   got_streams = call(0xEAED89CD, psmf, 0);
   got_ep = call(0x7491C438, psmf, 0);
   CHECK(got_streams == want_streams, ("header of %u bytes: %u streams, want %u", size, got_streams, want_streams));
   CHECK(got_ep == want_ep, ("header of %u bytes: %u entry points, want %u", size, got_ep, want_ep));
}

static void run_headers(void)
{
   g_MemorySize = RAM_NORMAL_SIZE;
   if (!mem_map_init(false))
   {
      CHECK(false, ("no guest memory"));
      return;
   }
   currentMIPS = &mipsr4k;
   Register_scePsmf();
   __PsmfInit();
   run_header(0x800, 1, 0x100, 5, 0, 1, 5);
   /* Cut off: what there is room for. */
   run_header(0x800, 1, 0x100, 0x20000000, 0, 1, (0x800 - 0x100) / 10);
   run_header(0x800, 1, 0xFFFFFFF0, 5, 0, 1, 0);
   run_header(0x92 + 16, 0xFFFF, 0x92, 1, 0, 2, 1);
   run_header(0x82, 3, 0, 0, 0, 0, 0);
   /* Not even the fixed part. */
   run_header(0x40, 0, 0, 0, SCE_KERNEL_ERROR_ILLEGAL_ADDRESS, 0, 0);
   __PsmfShutdown();
   mem_map_shutdown();
}

int main(void)
{
   static const int modes[] =
   {
      GE_CMODE_16BIT_BGR5650, GE_CMODE_16BIT_ABGR5551,
      GE_CMODE_16BIT_ABGR4444, GE_CMODE_32BIT_ABGR8888
   };
   static const struct { int frame_width, src_h, x, y, w, h; } parts[] =
   {
      /* The usual video: 480x272 into 512-wide lines. */
      { 512, 272, 0, 0, 480, 272 },
      /* Ranges inside the frame, odd heights included. */
      { 512, 272, 16, 8, 64, 64 },
      { 512, 272, 3, 5, 77, 13 },
      { 256, 272, 100, 200, 120, 100 },
      /* Lines narrower than the frame. */
      { 256, 272, 0, 0, 480, 272 },
      { 128, 270, 0, 0, 480, 270 },
      /* Origins past the frame edge write nothing. */
      { 512, 272, 500, 0, 16, 16 },
      { 512, 272, 0, 300, 16, 16 },
      { 512, 272, -4, 0, 16, 16 },
      /* Empty requests. */
      { 512, 272, 0, 0, 0, 0 }
   };
   int m, s, i;

   for (m = 0; m < 4; m++)
      for (s = 0; s < 2; s++)
         for (i = 0; i < (int)ARRAY_SIZE(parts); i++)
         {
            rows_t r;

            r.mode = modes[m];
            r.swizzle = s != 0;
            r.frame_width = parts[i].frame_width;
            r.src_w = 480;
            r.src_h = parts[i].src_h;
            r.x = parts[i].x;
            r.y = parts[i].y;
            r.w = parts[i].w;
            r.h = parts[i].h;
            run_case(&r);
         }
   run_headers();
   if (failures)
   {
      printf("mediatest: %d failures\n", failures);
      return 1;
   }
   printf("mediatest: all video row writes match the reference, and broken headers stay inside memory\n");
   return 0;
}
