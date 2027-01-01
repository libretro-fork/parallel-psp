/* GetIndexBounds against a plain loop: 8, 16 and 32-bit indices, every length up to a few
 * hundred at every alignment, values around the signed/unsigned edge the SIMD paths have to
 * get right. INDEXBOUNDS_BENCH=1 times it instead. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "Common/CPUDetect.h"
#include "Common/CommonFuncs.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/ge_constants.h"
#include "testutil.h"

static uint32_t rng_state = 2463534242u;
static uint32_t rng(void) { return test_random(&rng_state); }

static const u32 vtypes[3] = { GE_VTYPE_IDX_8BIT, GE_VTYPE_IDX_16BIT, GE_VTYPE_IDX_32BIT };
static const int sizes[3] = { 1, 2, 4 };

static void reference(const void *inds, int count, int size, u16 *lower, u16 *upper)
{
   u32 lo = size == 1 ? 0xFF : size == 2 ? 0xFFFF : 0x7FFFFFFF, hi = 0;
   int i;

   for (i = 0; i < count; i++)
   {
      const u32 v = size == 1 ? ((const u8 *)inds)[i] : size == 2 ? ((const u16 *)inds)[i] : (u16)((const u32 *)inds)[i];

      if (v > hi)
         hi = v;
      if (v < lo)
         lo = v;
   }
   *lower = (u16)lo;
   *upper = (u16)hi;
}

/* Values from one of several ranges: all of it, the top, the bottom, either side of 0x80/0x8000. */
static u32 value(int size, int mode)
{
   const u32 full = size == 1 ? 0xFF : 0xFFFF;
   const u32 mid = size == 1 ? 0x80 : 0x8000;

   switch (mode)
   {
      case 0:
         return rng() & full;
      case 1:
         return full - (rng() & 7);
      case 2:
         return rng() & 7;
      case 3:
         return mid - 4 + (rng() & 7);
      default:
         return (rng() & 1) ? 0 : full;
   }
}

static void put(u8 *p, int i, int size, u32 v)
{
   const u8 v8 = (u8)v;
   const u16 v16 = (u16)v;

   memcpy(p + i * size, size == 1 ? (const void *)&v8 : size == 2 ? (const void *)&v16 : (const void *)&v, size);
}

static void bench(void)
{
   enum { COUNT = 1536, REPS = 200000 };
   static u32 buf[4096];
   size_t i;
   int t, r, way;

   for (i = 0; i < ARRAY_SIZE(buf); i++)
      buf[i] = rng();
   for (t = 0; t < 2; t++)
   {
      double ns[2];
      unsigned sum = 0;

      for (way = 0; way < 2; way++)
      {
         const clock_t from = clock();

         for (r = 0; r < REPS; r++)
         {
            const u8 *inds = (const u8 *)buf + (r & 63) * 2;
            u16 lo, hi;

            if (way == 0)
               GetIndexBounds(inds, COUNT, vtypes[t], &lo, &hi);
            else
               reference(inds, COUNT, sizes[t], &lo, &hi);
            sum += lo + hi;
         }
         ns[way] = (double)(clock() - from) * 1e9 / CLOCKS_PER_SEC / REPS;
      }
      printf("indexboundstest bench: %d-bit, %d indices: %.1f ns, plain loop %.1f ns (%u)\n", sizes[t] * 8, COUNT,
            ns[0], ns[1], sum & 1);
   }
}

int main(void)
{
   static u32 buf[600 + 16];
   int failures = 0, t, count, offset, mode, i;
   long checks = 0;

   cpu_info_detect();
   if (getenv("INDEXBOUNDS_BENCH"))
   {
      bench();
      return 0;
   }
   for (t = 0; t < 3; t++)
      for (count = 0; count <= 520; count++)
         for (offset = 0; offset < 8; offset++)
            for (mode = 0; mode < 5; mode++)
            {
               u8 *p = (u8 *)buf + offset * sizes[t];
               u16 lo = 0x1234, hi = 0x5678, rlo, rhi;

               for (i = 0; i < count; i++)
                  put(p, i, sizes[t], value(sizes[t], mode));
               /* Put the extremes at the ends now and then: the tails are handled apart. */
               if (count > 0 && (rng() & 3) == 0)
                  put(p, count - 1, sizes[t], value(sizes[t], (rng() & 1) ? 1 : 2));
               GetIndexBounds(p, count, vtypes[t], &lo, &hi);
               reference(p, count, sizes[t], &rlo, &rhi);
               checks++;
               if (lo != rlo || hi != rhi)
                  if (failures++ < 5)
                     printf("FAIL: %d-bit, count %d, offset %d, mode %d: got %04x-%04x, want %04x-%04x\n",
                           sizes[t] * 8, count, offset, mode, lo, hi, rlo, rhi);
            }
   if (failures)
   {
      printf("indexboundstest: %d of %ld failed\n", failures, checks);
      return 1;
   }
   printf("indexboundstest: %ld index ranges match the plain loop\n", checks);
   return 0;
}
