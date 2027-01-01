/* The software renderer's power-of-two scalings against the libm calls they stand in for: every
 * integer the GE reciprocal tables give at every exponent, and plane values at every shift a
 * triangle's UVs can need. Bit for bit, or the rendering would change. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "Common/CPUDetect.h"
#include "GPU/Software/GEMath.h"

int main(void)
{
   long bad = 0, checked = 0;
   uint64_t x = ((uint64_t)0x9E3779B9u << 32) | 0x7F4A7C15u;
   int k, shift, i;
   int32_t q;

   cpu_info_detect();
   /* GEScaleInt: q up to 2^17 (the tables' range, and some), k far into denormals and overflow. */
   for (k = -200; k <= 200; k++)
      for (q = 0; q <= (1 << 17) + 16; q++)
      {
         const float a = GEScaleInt(q, k), b = (float)ldexp((double)q, k);

         if (memcmp(&a, &b, sizeof(a)))
            bad++;
         checked++;
      }
   /* A plane value times 2^-shift: SharedShift keeps shift in about -120..160 for float24 UVs. */
   for (shift = -130; shift <= 170; shift++)
   {
      const double scale = ldexp(1.0, -shift);

      for (i = 0; i < 20000; i++)
      {
         int64_t v;
         double a, b;

         x ^= x << 13;
         x ^= x >> 7;
         x ^= x << 17;
         v = (int64_t)(x >> (i % 40));
         if (i & 1)
            v = (int64_t)(0 - (uint64_t)v);
         a = (double)v * scale;
         b = ldexp((double)v, -shift);
         if (memcmp(&a, &b, sizeof(a)))
            bad++;
         checked++;
      }
   }
   printf("swmathtest: %ld of %ld differ: %s\n", bad, checked, bad ? "FAIL" : "ok");
   return bad ? 1 : 0;
}
