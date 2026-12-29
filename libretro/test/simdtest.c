/* Common/Math/simd.h, which has four implementations (SSE2, NEON, LSX and plain C) that nothing else holds
 * against each other: each operation here against the same thing done one lane at a time. A build for a CPU
 * tests the one it uses. */
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "Common/Math/simd.h"

static int failures;
static u32 seed = 1;

static u32 next(void)
{
   seed = seed * 1664525 + 1013904223;
   return seed ^ (seed >> 16);
}

static float next_float(void)
{
   return (float)((int)(next() % 20001) - 10000) * (1.0f / 64.0f);
}

static void check(const char *what, const float *got, const float *want, int count, float margin)
{
   int i;

   for (i = 0; i < count; i++)
   {
      if (got[i] == want[i] || fabs(got[i] - want[i]) <= margin * fabs(want[i]))
         continue;
      if (failures++ < 20)
         printf("FAIL %s: lane %d is %g, want %g\n", what, i, got[i], want[i]);
   }
}

static void check_f(const char *what, v4f got, const float *want, float margin)
{
   float v[4];

   v4f_store(v, got);
   check(what, v, want, 4, margin);
}

static void check_s(const char *what, v4s got, const s32 *want)
{
   s32 v[4];
   int i;

   v4s_store(v, got);
   for (i = 0; i < 4; i++)
      if (v[i] != want[i] && failures++ < 20)
         printf("FAIL %s: lane %d is %d, want %d\n", what, i, (int)v[i], (int)want[i]);
}

static void check_int(const char *what, int got, int want)
{
   if (got != want && failures++ < 20)
      printf("FAIL %s: %d, want %d\n", what, got, want);
}

#define EACH_F(name, expr, margin) \
   for (i = 0; i < 4; i++) \
      f[i] = expr; \
   check_f(#name, name, f, margin)
#define EACH_S(name, expr) \
   for (i = 0; i < 4; i++) \
      s[i] = expr; \
   check_s(#name, name, s)

static void test_floats(void)
{
   float a[4], b[4], c[4], d[4], f[4], m[17];
   u32 f24[4];
   s32 s[4];
   v4f va, vb, vc, vd;
   u32 rgba;
   int i, bits;

   for (i = 0; i < 4; i++)
   {
      a[i]   = next_float();
      b[i]   = next() % 8 ? next_float() : a[i];
      c[i]   = next_float();
      d[i]   = next_float();
      f24[i] = next() >> 8 & 0x3FFFFF;
   }
   for (i = 0; i < 17; i++)
      m[i] = next_float();
   va = v4f_load(a);
   vb = v4f_load(b);
   vc = v4f_load(c);
   vd = v4f_load(d);

   EACH_F(v4f_zero(), 0.0f, 0.0f);
   EACH_F(v4f_splat(a[1]), a[1], 0.0f);
   EACH_F(v4f_set(a[0], a[1], a[2], a[3]), a[i], 0.0f);
   EACH_F(v4f_add(va, vb), a[i] + b[i], 0.0f);
   EACH_F(v4f_sub(va, vb), a[i] - b[i], 0.0f);
   EACH_F(v4f_mul(va, vb), a[i] * b[i], 0.0f);
   EACH_F(v4f_scale(va, b[0]), a[i] * b[0], 0.0f);
   EACH_F(v4f_min(va, vb), a[i] < b[i] ? a[i] : b[i], 0.0f);
   EACH_F(v4f_max(va, vb), a[i] > b[i] ? a[i] : b[i], 0.0f);
   EACH_F(v4f_mul_lane(va, vb, 0), a[i] * b[0], 0.0f);
   EACH_F(v4f_mul_lane(va, vb, 1), a[i] * b[1], 0.0f);
   EACH_F(v4f_mul_lane(va, vb, 2), a[i] * b[2], 0.0f);
   EACH_F(v4f_splat_lane(va, 0), a[0], 0.0f);
   EACH_F(v4f_splat_lane(va, 2), a[2], 0.0f);
   EACH_F(v4f_splat_lane(va, 3), a[3], 0.0f);
   EACH_F(v4f_xxyy(va), a[i >> 1], 0.0f);
   EACH_F(v4f_with_lane3(va, vb), i < 3 ? a[i] : b[i], 0.0f);
   EACH_F(v4f_transform_43(va, m), a[0] * m[i] + a[1] * m[3 + i] + (a[2] * m[6 + i] + m[9 + i]), 0.01f);
   EACH_F(v4f_transform_33(va, m), a[0] * m[i] + a[1] * m[3 + i] + a[2] * m[6 + i], 0.01f);
   EACH_F(v4f_transform_44(va, m), a[0] * m[i] + a[1] * m[4 + i] + (a[2] * m[8 + i] + m[12 + i]), 0.01f);
   if (a[0] != 0.0f && a[1] != 0.0f && a[2] != 0.0f && a[3] != 0.0f)
   {
      EACH_F(v4f_recip(va), 1.0f / a[i], 1e-6f);
      EACH_F(v4f_recip_approx(va), 1.0f / a[i], 1e-3f);
   }

   for (i = 0; i < 4; i++)
   {
      const u32 raw = f24[i] << 8;
      memcpy(&f[i], &raw, sizeof(raw));
   }
   check_f("v4f_from_f24", v4f_from_f24(f24), f, 0.0f);

   f[0] = v4f_lane(va, 0);
   f[1] = v4f_lane(va, 1);
   f[2] = v4f_lane(va, 2);
   f[3] = v4f_lane3(va);
   check("v4f_lane", f, a, 4, 0.0f);
   f[3] = 7.0f;
   v4f_store3(f, vb);
   check("v4f_store3", f, b, 3, 0.0f);
   check_int("v4f_store3 writes a fourth", f[3] == 7.0f, 1);

   EACH_S(v4f_ge(va, vb), a[i] >= b[i] ? -1 : 0);
   EACH_S(v4f_lt(va, vb), a[i] < b[i] ? -1 : 0);
   EACH_S(v4s_from_v4f(va), (s32)a[i]);
   EACH_F(v4f_and(va, v4f_ge(va, vb)), a[i] >= b[i] ? a[i] : 0.0f, 0.0f);
   for (bits = 0, i = 0; i < 4; i++)
      bits |= (a[i] < 0.0f) << i;
   check_int("v4f_signs", v4f_signs(va), bits);

   rgba = next() ^ next() << 13;
   EACH_F(v4f_from_rgba(rgba), (rgba >> (8 * i) & 0xFF) * (1.0f / 255.0f), 0.0f);
   check_int("v4f_to_rgba", (int)v4f_to_rgba(v4f_from_rgba(rgba)), (int)rgba);
   check_int("v4f_to_rgba clamps", (int)v4f_to_rgba(v4f_set(-1.0f, 2.0f, 0.5001f, 1.0f)), (int)0xFF80FF00);

   v4f_transpose(&va, &vb, &vc, &vd);
   f[0] = a[0];
   f[1] = b[0];
   f[2] = c[0];
   f[3] = d[0];
   check_f("v4f_transpose", va, f, 0.0f);
   f[0] = a[1];
   f[1] = b[1];
   f[2] = c[1];
   f[3] = d[1];
   check_f("v4f_transpose", vb, f, 0.0f);
   f[0] = a[2];
   f[1] = b[2];
   f[2] = c[2];
   f[3] = d[2];
   check_f("v4f_transpose", vc, f, 0.0f);
   f[0] = a[3];
   f[1] = b[3];
   f[2] = c[3];
   f[3] = d[3];
   check_f("v4f_transpose", vd, f, 0.0f);
}

static void test_narrow(void)
{
   u8 bytes[8], out[8];
   s16 halves[4];
   s8 sbytes[8];
   float f[4];
   int i;

   for (i = 0; i < 8; i++)
   {
      bytes[i]  = (u8)next();
      sbytes[i] = (s8)bytes[i];
   }
   for (i = 0; i < 4; i++)
      halves[i] = (s16)next();
   EACH_F(v4f_from_u8(bytes), bytes[i], 0.0f);
   EACH_F(v4f_from_s8(sbytes), sbytes[i], 0.0f);
   EACH_F(v4f_from_s16(halves), halves[i], 0.0f);
   v4f_to_u8(out, v4f_set(-3.0f, bytes[1] + 0.75f, 300.0f, bytes[3]));
   check_int("v4f_to_u8", out[0] | out[1] << 8 | out[2] << 16 | (out[3] & 127) << 24, bytes[1] << 8 | 255 << 16 | (bytes[3] & 127) << 24);
}

static void test_ints(void)
{
   s32 a[4], b[4], s[4];
   v4s va, vb;
   u32 rgba;
   int i, bits, highest;

   for (i = 0; i < 4; i++)
   {
      a[i] = (s16)next();
      b[i] = next() % 8 ? (s32)(next() & 0x7FFF) : a[i];
   }
   va = v4s_load(a);
   vb = v4s_load(b);
   EACH_S(v4s_splat(a[2]), a[2]);
   EACH_S(v4s_set(a[0], a[1], a[2], a[3]), a[i]);
   EACH_S(v4s_add(va, vb), a[i] + b[i]);
   EACH_S(v4s_sub(va, vb), a[i] - b[i]);
   EACH_S(v4s_mul16(va, v4s_and(vb, v4s_splat(0x7FFF))), a[i] * (b[i] & 0x7FFF));
   EACH_S(v4s_and(va, vb), a[i] & b[i]);
   EACH_S(v4s_or(va, vb), a[i] | b[i]);
   EACH_S(v4s_eq(va, vb), a[i] == b[i] ? -1 : 0);
   EACH_S(v4s_gt(va, vb), a[i] > b[i] ? -1 : 0);
   EACH_S(v4s_min(va, vb), a[i] < b[i] ? a[i] : b[i]);
   EACH_S(v4s_max(va, vb), a[i] > b[i] ? a[i] : b[i]);
   EACH_S(v4s_shr(va, 3), a[i] >> 3);
   EACH_S(v4s_shl(va, 3), a[i] * 8);
   EACH_S(v4s_div_pow2(va, 4), a[i] / 16);
   EACH_S(v4s_splat_lane(va, 1), a[1]);
   EACH_S(v4s_with_lane3(va, vb), i < 3 ? a[i] : b[i]);
   check_int("v4s_lane", v4s_lane(va, 3), a[3]);
   for (bits = 0, highest = a[0], i = 0; i < 4; i++)
   {
      bits   |= (a[i] < 0) << i;
      highest = a[i] > highest ? a[i] : highest;
   }
   check_int("v4s_signs", v4s_signs(va), bits);
   check_int("v4s_highest", v4s_highest(va), highest);

   rgba = next() ^ next() << 13;
   EACH_S(v4s_from_rgba(rgba), (s32)(rgba >> (8 * i) & 0xFF));
   check_int("v4s_to_rgba", (int)v4s_to_rgba(v4s_from_rgba(rgba)), (int)rgba);
   check_int("v4s_to_rgba clamps", (int)v4s_to_rgba(v4s_set(-5, 300, 7, 255)), (int)0xFF07FF00);
}

int main(void)
{
   int i;

   for (i = 0; i < 20000; i++)
   {
      test_floats();
      test_narrow();
      test_ints();
   }
   if (failures)
   {
      printf("simdtest: %d failed\n", failures);
      return 1;
   }
   printf("simdtest: every lane is right\n");
   return 0;
}
