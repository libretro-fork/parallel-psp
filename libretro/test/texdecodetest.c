/* The texture decoder on swizzled textures against the same textures unswizzled up front: every
 * format, CLUT format, decode flag, size and buffer width must decode to the same texels and
 * alpha. Then times decoding large swizzled textures (TEXDECODE_BENCH=1). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "Common/CPUDetect.h"
#include "Core/Config.h"
#include "Core/MemMapC.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/GPUState.h"
#include "testutil.h"

#define SWIZZLED 0x08800000
#define LINEAR 0x08C00000
#define OUT_SIZE (1024 * 1024 * 4)

static uint32_t rng_state = 0x9E3779B9u;
static uint32_t rng(void) { return test_random(&rng_state); }

static const int bits_per_texel[8] = { 16, 16, 16, 32, 4, 8, 16, 32 };

static texture_cache_ops_t ops;
static texture_cache_t cache;
static u8 *out_a, *out_b;
static u32 *unswizzled;
static long cases, bad;

static void release(texture_cache_t *tc, TexCacheEntry *entry, bool reuse)
{
   (void)tc;
   (void)entry;
   (void)reuse;
}

static void random_clut(void)
{
   int i;

   for (i = 0; i < 512; i++)
   {
      cache.clutBufRaw[i] = rng();
      cache.clutBufConverted[i] = rng();
   }
   cache.clutBuf = cache.clutBufConverted;
}

static void set_state(GETextureFormat fmt, GEPaletteFormat clut_fmt, int w_log, int h_log, int bufw, u32 addr, bool swizzled)
{
   gstate.texformat = ((u32)GE_CMD_TEXFORMAT << 24) | fmt;
   gstate.texmode = ((u32)GE_CMD_TEXMODE << 24) | (swizzled ? 1 : 0);
   gstate.texsize[0] = ((u32)GE_CMD_TEXSIZE0 << 24) | (h_log << 8) | w_log;
   gstate.texbufwidth[0] = ((u32)GE_CMD_TEXBUFWIDTH0 << 24) | ((addr >> 8) & 0x0F0000) | bufw;
   gstate.texaddr[0] = ((u32)GE_CMD_TEXADDR0 << 24) | (addr & 0xFFFFF0);
   gstate.clutformat = ((u32)GE_CMD_CLUTFORMAT << 24) | 0x00FF00 | clut_fmt;
}

static void test_case(GETextureFormat fmt, GEPaletteFormat clut_fmt, int flags, int w_log, int h_log, int bufw)
{
   const int w = 1 << w_log, h = 1 << h_log;
   const int row_bytes = bufw * bits_per_texel[fmt] / 8;
   const int rows = (h + 7) & ~7;
   const u32 bytes = row_bytes * rows;
   const bool wide = (flags & 1) || fmt == GE_TFMT_8888 || fmt == GE_TFMT_CLUT32 ||
         (fmt >= GE_TFMT_CLUT4 && clut_fmt == GE_CMODE_32BIT_ABGR8888);
   const int pitch = w * 4 + 16;
   const int row_out = (flags & 4) ? w : w * (wide ? 4 : 2);
   u8 *swz = GetPointerWriteUnchecked(SWIZZLED);
   bool same;
   u32 i;
   int y;

   for (i = 0; i < bytes; i++)
      swz[i] = (u8)rng();
   DoUnswizzleTex16(swz, unswizzled, row_bytes / 16, rows / 8, row_bytes);
   memcpy(GetPointerWriteUnchecked(LINEAR), unswizzled, bytes);
   random_clut();
   memset(out_a, 0xCD, (size_t)pitch * h);
   memset(out_b, 0xCD, (size_t)pitch * h);
   set_state(fmt, clut_fmt, w_log, h_log, bufw, SWIZZLED, true);
   same = texture_cache_decode(&cache, out_a, pitch, fmt, clut_fmt, SWIZZLED, 0, bufw, flags);
   set_state(fmt, clut_fmt, w_log, h_log, bufw, LINEAR, false);
   same = same == texture_cache_decode(&cache, out_b, pitch, fmt, clut_fmt, LINEAR, 0, bufw, flags);
   for (y = 0; y < h && same; y++)
      same = !memcmp(out_a + pitch * y, out_b + pitch * y, row_out);
   cases++;
   if (!same && bad++ < 8)
      printf("  differs: fmt %d clut %d flags %d %dx%d bufw %d\n", fmt, clut_fmt, flags, w, h, bufw);
}

static void test_format(int fmt, int clut_fmt, int flags)
{
   /* bufw in 16-byte steps, from the smallest that holds w up to a couple more. */
   const int step = 128 / bits_per_texel[fmt];
   int w_log, h_log, extra;

   for (w_log = 0; w_log <= 9; w_log++)
      for (h_log = 0; h_log <= 9; h_log += (h_log < 4 ? 1 : 2))
         for (extra = 0; extra < 3; extra++)
         {
            const int bufw = (((1 << w_log) + step - 1) / step) * step + extra * step * (1 + (int)(rng() % 3));

            if (bufw <= 2047)
               test_case((GETextureFormat)fmt, (GEPaletteFormat)clut_fmt, flags, w_log, h_log, bufw);
         }
}

static void bench(void)
{
   static const struct { GETextureFormat fmt; GEPaletteFormat clut; int flags; const char *name; } benches[] =
   {
      { GE_TFMT_8888, GE_CMODE_16BIT_BGR5650, 0, "8888" },
      { GE_TFMT_5551, GE_CMODE_16BIT_BGR5650, 0, "5551" },
      { GE_TFMT_5551, GE_CMODE_16BIT_BGR5650, TEX_DECODE_EXPAND32, "5551->8888" },
      { GE_TFMT_CLUT8, GE_CMODE_32BIT_ABGR8888, 0, "CLUT8/8888" },
      { GE_TFMT_CLUT4, GE_CMODE_32BIT_ABGR8888, 0, "CLUT4/8888" },
      { GE_TFMT_CLUT8, GE_CMODE_16BIT_ABGR5551, TEX_DECODE_TO_CLUT8, "CLUT8 indices" }
   };
   size_t b;
   int log, rep, i;

   for (b = 0; b < ARRAY_SIZE(benches); b++)
      for (log = 6; log <= 9; log++)
      {
         const int size = 1 << log;
         const int iters = (512 / size) * (512 / size) * 16;
         double best = 1e9;

         set_state(benches[b].fmt, benches[b].clut, log, log, size, SWIZZLED, true);
         for (rep = 0; rep < 9; rep++)
         {
            const clock_t from = clock();
            double ns;

            for (i = 0; i < iters; i++)
               texture_cache_decode(&cache, out_a, size * 4, benches[b].fmt, benches[b].clut, SWIZZLED, 0, size, benches[b].flags);
            ns = (double)(clock() - from) * 1e9 / CLOCKS_PER_SEC / ((double)iters * size * size);
            if (ns < best)
               best = ns;
         }
         printf("  %-14s %3dx%-3d %.3f ns/texel\n", benches[b].name, size, size, best);
      }
}

int main(void)
{
   int fmt, clut_fmt, flags;

   cpu_info_detect();
   g_MemorySize = RAM_NORMAL_SIZE;
   if (!mem_map_init(false))
   {
      printf("texdecodetest: no memory map: FAIL\n");
      return 1;
   }
   ops.release = release;
   cache.ops = &ops;
   texture_cache_init(&cache, NULL, NULL);
   out_a = (u8 *)test_alloc(OUT_SIZE);
   out_b = (u8 *)test_alloc(OUT_SIZE);
   unswizzled = (u32 *)test_alloc(OUT_SIZE);

   for (fmt = 0; fmt < 8; fmt++)
      for (clut_fmt = 0; clut_fmt < (fmt >= GE_TFMT_CLUT4 ? 4 : 1); clut_fmt++)
         for (flags = 0; flags < 8; flags++)
            if (!(flags & 4) || fmt == GE_TFMT_CLUT4 || fmt == GE_TFMT_CLUT8)
               test_format(fmt, clut_fmt, flags);
   printf("texdecodetest: %ld of %ld swizzled decodes differ: %s\n", bad, cases, bad ? "FAIL" : "ok");
   if (getenv("TEXDECODE_BENCH"))
      bench();

   free(out_a);
   free(out_b);
   free(unswizzled);
   mem_map_shutdown();
   return bad ? 1 : 0;
}
