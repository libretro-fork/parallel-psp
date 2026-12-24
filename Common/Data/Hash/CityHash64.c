/*
 * Copyright (c) 2011 Google, Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 *
 *
 * C89 version of CityHash64 1.1. Words are read as little endian. */

#include <string.h>

#include <retro_endianness.h>
#include <retro_inline.h>

#include "Common/Data/Hash/CityHash64.h"

#define U64(hi, lo) (((uint64_t)(hi) << 32) | (uint64_t)(lo))
#define K0 U64(0xc3a5c85cU, 0x97cb3127U)
#define K1 U64(0xb492b66fU, 0xbe98f273U)
#define K2 U64(0x9ae16a3bU, 0x2f90404fU)

#define ROTATE(v, n)  (((v) >> (n)) | ((v) << (64 - (n))))
#define SHIFT_MIX(v)  ((v) ^ ((v) >> 47))

static INLINE uint64_t fetch64(const uint8_t *p)
{
   uint64_t v;
   memcpy(&v, p, sizeof(v));
   return retro_le_to_cpu64(v);
}

static INLINE uint32_t fetch32(const uint8_t *p)
{
   uint32_t v;
   memcpy(&v, p, sizeof(v));
   return retro_le_to_cpu32(v);
}

static INLINE uint64_t hash16(uint64_t u, uint64_t v, uint64_t mul)
{
   uint64_t a = (u ^ v) * mul;
   uint64_t b;
   a ^= a >> 47;
   b  = (v ^ a) * mul;
   b ^= b >> 47;
   return b * mul;
}

#define HASH_MUL U64(0x9ddfea08U, 0xeb382d69U)

static uint64_t hash_0_to_16(const uint8_t *s, size_t len)
{
   if (len >= 8)
   {
      const uint64_t mul = K2 + len * 2;
      const uint64_t a   = fetch64(s) + K2;
      const uint64_t b   = fetch64(s + len - 8);
      const uint64_t c   = ROTATE(b, 37) * mul + a;
      const uint64_t d   = (ROTATE(a, 25) + b) * mul;
      return hash16(c, d, mul);
   }
   if (len >= 4)
   {
      const uint64_t a = fetch32(s);
      return hash16(len + (a << 3), fetch32(s + len - 4), K2 + len * 2);
   }
   if (len > 0)
   {
      const uint32_t y = (uint32_t)s[0] + ((uint32_t)s[len >> 1] << 8);
      const uint32_t z = (uint32_t)len + ((uint32_t)s[len - 1] << 2);
      const uint64_t v = (y * K2) ^ (z * K0);
      return SHIFT_MIX(v) * K2;
   }
   return K2;
}

static uint64_t hash_17_to_32(const uint8_t *s, size_t len)
{
   const uint64_t mul = K2 + len * 2;
   const uint64_t a   = fetch64(s) * K1;
   const uint64_t b   = fetch64(s + 8);
   const uint64_t c   = fetch64(s + len - 8) * mul;
   const uint64_t d   = fetch64(s + len - 16) * K2;
   const uint64_t ab  = a + b;
   const uint64_t bk  = b + K2;
   return hash16(ROTATE(ab, 43) + ROTATE(c, 30) + d,
         a + ROTATE(bk, 18) + c, mul);
}

static uint64_t hash_33_to_64(const uint8_t *s, size_t len)
{
   const uint64_t mul = K2 + len * 2;
   uint64_t       a   = fetch64(s) * K2;
   uint64_t       b   = fetch64(s + 8);
   const uint64_t c   = fetch64(s + len - 24);
   const uint64_t d   = fetch64(s + len - 32);
   const uint64_t e   = fetch64(s + 16) * K2;
   const uint64_t f   = fetch64(s + 24) * 9;
   const uint64_t g   = fetch64(s + len - 8);
   const uint64_t h   = fetch64(s + len - 16) * mul;
   const uint64_t ag  = a + g;
   const uint64_t ef  = e + f;
   const uint64_t u   = ROTATE(ag, 43) + (ROTATE(b, 30) + c) * 9;
   const uint64_t v   = (ag ^ d) + f + 1;
   const uint64_t w   = SWAP64((u + v) * mul) + h;
   const uint64_t x   = ROTATE(ef, 42) + c;
   const uint64_t y   = (SWAP64((v + w) * mul) + g) * mul;
   const uint64_t z   = ef + c;

   a = SWAP64((x + z) * mul + y) + b;
   b = (z + a) * mul + d + h;
   b = SHIFT_MIX(b) * mul;
   return b + x;
}

/* Two words from the 32 bytes at s and two seeds. */
static INLINE void weak_hash32(uint64_t out[2], const uint8_t *s,
      uint64_t a, uint64_t b)
{
   const uint64_t z = fetch64(s + 24);
   uint64_t       c;

   a     += fetch64(s);
   b     += a + z;
   b      = ROTATE(b, 21);
   c      = a;
   a     += fetch64(s + 8);
   a     += fetch64(s + 16);
   b     += ROTATE(a, 44);
   out[0] = a + z;
   out[1] = b + c;
}

uint64_t city_hash64(const void *data, size_t len)
{
   const uint8_t *s = (const uint8_t*)data;
   uint64_t       x, y, z, t;
   uint64_t       v[2];
   uint64_t       w[2];

   if (len <= 16)
      return hash_0_to_16(s, len);
   if (len <= 32)
      return hash_17_to_32(s, len);
   if (len <= 64)
      return hash_33_to_64(s, len);

   /* The end first, and then 64 bytes at a time from the start. */
   x   = fetch64(s + len - 40);
   y   = fetch64(s + len - 16) + fetch64(s + len - 56);
   z   = hash16(fetch64(s + len - 48) + len, fetch64(s + len - 24), HASH_MUL);
   weak_hash32(v, s + len - 64, len, z);
   weak_hash32(w, s + len - 32, y + K1, x);
   x   = x * K1 + fetch64(s);
   len = (len - 1) & ~(size_t)63;

   do
   {
      t    = x + y + v[0] + fetch64(s + 8);
      x    = ROTATE(t, 37) * K1;
      t    = y + v[1] + fetch64(s + 48);
      y    = ROTATE(t, 42) * K1;
      x   ^= w[1];
      y   += v[0] + fetch64(s + 40);
      t    = z + w[0];
      z    = ROTATE(t, 33) * K1;
      weak_hash32(v, s, v[1] * K1, x + w[0]);
      weak_hash32(w, s + 32, z + w[1], y + fetch64(s + 16));
      t    = z;
      z    = x;
      x    = t;
      s   += 64;
      len -= 64;
   } while (len);

   return hash16(hash16(v[0], w[0], HASH_MUL) + SHIFT_MIX(y) * K1 + z,
         hash16(v[1], w[1], HASH_MUL) + x, HASH_MUL);
}
