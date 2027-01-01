/* The software renderer's jitted pixel and sampler functions against the ones in C they stand in
 * for, called through the same function pointer types the rasterizer calls them through, so with
 * the compiler's own calling convention. Windows builds without __vectorcall (MinGW GCC) pass the
 * vector color argument by reference, and the jitted code read it from an XMM register that held
 * garbage: wrong colors and crashes in every game (libretro-fork/parallel-psp#1). The outputs
 * must match exactly for random function IDs, colors, textures and framebuffer contents. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "Common/CPUDetect.h"
#include "Core/Config.h"
#include "GPU/GPUState.h"
#include "GPU/Software/BinManager.h"
#include "GPU/Software/DrawPixel.h"
#include "GPU/Software/Rasterizer.h"
#include "GPU/Software/Sampler.h"
#include "testutil.h"

static int sampler_jitted, pixel_jitted;
static uint32_t rng_state = 0x2545F491u;
static uint32_t rng(void) { return test_random(&rng_state); }

static v4s random_color(void)
{
   const int r = rng() & 255, g = rng() & 255, b = rng() & 255, a = rng() & 255;

   return v4s_set(r, g, b, a);
}

/* A consistent ID, as compute_sampler_id() would make, for textures of up to 512 by 512 */
static void random_sampler(SamplerID *id, const u8 *clut, uint16_t *bufw)
{
   static const u8 bits[] = { 16, 16, 16, 32, 4, 8, 16, 32, 4, 8, 8 };
   bool dxt;
   int l;

   memset(id, 0, sizeof(*id));
   id->fullKey = rng();
   id->texfmt = rng() % 11;
   id->texFunc = rng() % 5;
   id->hasInvalidPtr = false;
   id->overReadSafe = false;
   id->linear = false;
   id->fetch = false;
   id->width0Shift = rng() % 10;
   id->height0Shift = rng() % 10;
   dxt = id->texfmt >= GE_TFMT_DXT1;
   if (id->texfmt < GE_TFMT_CLUT4 || dxt)
   {
      id->clutfmt = 0;
      id->hasClutMask = false;
      id->hasClutShift = false;
      id->hasClutOffset = false;
   }
   if (dxt)
      id->swizzle = false;
   if (!id->hasAnyMips || !(id->texfmt == GE_TFMT_CLUT4 || (id->texfmt == GE_TFMT_CLUT8 && id->clutfmt != GE_CMODE_32BIT_ABGR8888)))
      id->useSharedClut = true;
   id->cached.clut = clut;
   id->cached.texBlendColor = rng() & 0xFFFFFF;
   id->cached.clutFormat = id->clutfmt;
   if (id->hasClutShift)
      id->cached.clutFormat |= (rng() & 31) << 2;
   id->cached.clutFormat |= (id->hasClutMask ? rng() & 255 : 255) << 8;
   if (id->hasClutOffset)
      id->cached.clutFormat |= (rng() & 31) << 16;
   id->useStandardBufw = true;
   for (l = 0; l < 8; l++)
   {
      const int w = 1 << (id->width0Shift > (unsigned)l ? id->width0Shift - l : 0);
      const int h = 1 << (id->height0Shift > (unsigned)l ? id->height0Shift - l : 0);
      const int least = 128 / bits[id->texfmt];

      id->cached.sizes[l].w = w;
      id->cached.sizes[l].h = h;
      bufw[l] = w < least ? least : w;
      if (dxt && bufw[l] != w && (l == 0 || id->hasAnyMips))
         id->useStandardBufw = false;
   }
}

static sample_func_t sampler_of(const SamplerID *id, BinManager *binner, bool linear, bool jit)
{
   g_Config.bSoftwareRenderingJit = jit;
   return linear ? sampler_linear_func(id, binner) : sampler_nearest_func(id, binner);
}

/* Returns the number of IDs whose jitted function disagreed, or -1 when nothing was jitted. That's enough of them for
 * the jit to be cleared in between, as in a longer game. */
static int test_sampler(BinManager *binner)
{
   enum { LEVELS = 8, TEXBYTES = 512 * 512 * 4 };
   static u8 tex[LEVELS][TEXBYTES];
   static u8 clut[4096];
   const u8 *tptr[LEVELS];
   uint16_t bufw[LEVELS];
   int bad = 0, l, i, n, linear, k;

   for (l = 0; l < LEVELS; l++)
   {
      for (i = 0; i < TEXBYTES; i++)
         tex[l][i] = (u8)rng();
      tptr[l] = tex[l];
   }
   for (i = 0; i < (int)sizeof(clut); i++)
      clut[i] = (u8)rng();

   for (n = 0; n < 6000; n++)
   {
      SamplerID id;
      char desc[SOFT_DESC_SIZE];

      random_sampler(&id, clut, bufw);
      describe_sampler_id(&id, desc, sizeof(desc));
      for (linear = 0; linear < 2; linear++)
      {
         const sample_func_t j = sampler_of(&id, binner, linear != 0, true);
         const sample_func_t c = sampler_of(&id, binner, linear != 0, false);
         bool differs = false;

         if (j == c)
            continue;
         sampler_jitted++;
         for (k = 0; k < 16; k++)
         {
            const float s = (float)(int)(rng() & 0x3FFFF) / 65536.0f - 1.0f;
            const float t = (float)(int)(rng() & 0x3FFFF) / 65536.0f - 1.0f;
            const v4s prim = random_color();
            const int level = id.hasAnyMips ? rng() % 3 : 0, level_frac = id.hasAnyMips ? rng() & 15 : 0;
            int a[4], b[4];

            v4s_store(a, j(s, t, prim, tptr + level, bufw + level, level, level_frac, &id));
            v4s_store(b, c(s, t, prim, tptr + level, bufw + level, level, level_frac, &id));
            if (memcmp(a, b, sizeof(a)))
               differs = true;
         }
         if (differs && bad++ < 5)
            printf("  sampler %s %s differs\n", linear ? "linear" : "nearest", desc);
      }
   }
   return sampler_jitted ? bad : -1;
}

static int test_pixel(BinManager *binner)
{
   enum { W = 64, H = 4 };
   static u32 fb_jit[W * H], fb_c[W * H];
   static u16 zb_jit[W * H], zb_c[W * H];
   int bad = 0, n, i, k;

   for (n = 0; n < 2000; n++)
   {
      PixelFuncID id;
      pixel_func_t j, c;

      /* A random GE state, and the ID the renderer would draw it with. */
      for (i = 0; i < 256; i++)
         gstate.cmdmem[i] = ((u32)i << 24) | (rng() & 0xFFFFFF);
      gstate.cmdmem[GE_CMD_FRAMEBUFWIDTH] = ((u32)GE_CMD_FRAMEBUFWIDTH << 24) | W;
      gstate.cmdmem[GE_CMD_ZBUFWIDTH] = ((u32)GE_CMD_ZBUFWIDTH << 24) | W;
      compute_pixel_func_id(&id);

      g_Config.bSoftwareRenderingJit = true;
      j = pixel_func(&id, binner);
      c = pixel_func_generic(&id);
      if (j == c)
         continue;
      pixel_jitted++;

      for (i = 0; i < W * H; i++)
      {
         fb_jit[i] = fb_c[i] = rng();
         zb_jit[i] = zb_c[i] = (u16)rng();
      }
      for (k = 0; k < 32; k++)
      {
         const int x = rng() % W, y = rng() % H, z = rng() & 0xFFFF, fog = rng() & 255;
         const v4s color = random_color();

         fb.as32 = fb_jit;
         depthbuf.as16 = zb_jit;
         j(x, y, z, fog, color, &id);
         fb.as32 = fb_c;
         depthbuf.as16 = zb_c;
         c(x, y, z, fog, color, &id);
      }
      if ((memcmp(fb_jit, fb_c, sizeof(fb_jit)) || memcmp(zb_jit, zb_c, sizeof(zb_jit))) && bad++ < 5)
      {
         char desc[SOFT_DESC_SIZE];

         describe_pixel_func_id(&id, desc, sizeof(desc));
         printf("  pixel %s differs\n", desc);
      }
   }
   return pixel_jitted ? bad : -1;
}

int main(void)
{
   BinManager *binner;
   int sampler, pixel;
   bool ok;

   cpu_info_detect();
   pixel_jit_init();
   sampler_jit_init();
   binner = binner_create();

   sampler = test_sampler(binner);
   pixel = test_pixel(binner);
   ok = sampler <= 0 && pixel <= 0;
   printf("softjitabitest: sampler %d of %d differ, pixel %d of %d differ (-1: no jit here): %s\n",
         sampler, sampler_jitted, pixel, pixel_jitted, ok ? "ok" : "FAIL");

   binner_free(binner);
   sampler_jit_free();
   pixel_jit_free();
   return ok ? 0 : 1;
}
