/* The pieces that came from ext/ libraries and are now libretro-common's: hashing, JPEG,
 * and what the CPU can do. Exits nonzero if anything is wrong. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <encodings/xxh3.h>
#include <encodings/xxh32.h>
#include <encodings/xxh64.h>
#include <lrc_hash.h>

#include "ppsspp_config.h"
#include "Common/CPUDetect.h"
#include "Common/CommonFuncs.h"
#include "Common/CommonTypes.h"
#include "Common/Data/Format/JPEG.h"
#include "testutil.h"

#define U64(hi, lo) ((uint64_t)hi << 32 | lo)

static int fails;

static void check(bool ok, const char *what)
{
   if (!ok)
   {
      printf("FAIL: %s\n", what);
      fails++;
   }
}

/* Texture replacement packs and the caches on disk are keyed by these: they must stay the
 * values every other xxHash gives. */
static void test_hashes(void)
{
   uint8_t data[1024];
   xxh3_state_t state;
   int i;

   for (i = 0; i < (int)sizeof(data); i++)
      data[i] = (uint8_t)(i * 131 + 7);

   check(xxh32("", 0, 0) == 0x02CC5D05u, "xxh32 of nothing");
   check(xxh64("", 0, 0) == U64(0xEF46DB37u, 0x51D8E999u), "xxh64 of nothing");
   check(xxh3_64("", 0, 0) == U64(0x2D068005u, 0x38D394C2u), "xxh3 of nothing");
   check(xxh32(data, 1024, 0xC0108888u) == 0x37AC9C0Du, "xxh32 of 1024 bytes");
   check(xxh64(data, 1024, 0) == U64(0x5960AF0Cu, 0x625ACFB7u), "xxh64 of 1024 bytes");
   /* One length for each of XXH3's ways through: 0-16, 17-128, 129-240 and the long one. */
   check(xxh3_64(data, 13, 0) == U64(0x413D6B8Bu, 0x972B0623u), "xxh3 of 13 bytes");
   check(xxh3_64(data, 100, 0) == U64(0x5DA67EACu, 0x6D4093D5u), "xxh3 of 100 bytes");
   check(xxh3_64(data, 200, 0) == U64(0xC0FBC0F4u, 0xE181C826u), "xxh3 of 200 bytes");
   check(xxh3_64(data, 1024, 0) == U64(0x70BD377Du, 0x9574F4BBu), "xxh3 of 1024 bytes");

   /* In pieces it is the same hash. */
   xxh3_reset(&state, 0);
   xxh3_update(&state, data, 1);
   xxh3_update(&state, data + 1, 300);
   xxh3_update(&state, data + 301, 723);
   check(xxh3_digest(&state) == xxh3_64(data, 1024, 0), "xxh3 in pieces");
}

/* MD5, SHA-1 and SHA-256 of "abc" and of a million 'a's (RFC 1321, FIPS 180), whole and in
 * uneven pieces: sceMd5, sceKernelUtilsSha1* and sceSha256Digest stand on these. */
static void test_digests(void)
{
   enum { MILLION = 1000000 };
   static const u8 md5_abc[16] = { 0x90, 0x01, 0x50, 0x98, 0x3c, 0xd2, 0x4f, 0xb0, 0xd6, 0x96, 0x3f, 0x7d, 0x28, 0xe1, 0x7f, 0x72 };
   static const u8 sha1_abc[20] = { 0xa9, 0x99, 0x3e, 0x36, 0x47, 0x06, 0x81, 0x6a, 0xba, 0x3e, 0x25, 0x71, 0x78, 0x50, 0xc2, 0x6c, 0x9c, 0xd0, 0xd8, 0x9d };
   static const u8 sha256_abc[32] = { 0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
      0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad };
   static const u8 md5_million[16] = { 0x77, 0x07, 0xd6, 0xae, 0x4e, 0x02, 0x7c, 0x70, 0xee, 0xa2, 0xa9, 0x35, 0xc2, 0x29, 0x6f, 0x21 };
   static const u8 sha1_million[20] = { 0x34, 0xaa, 0x97, 0x3c, 0xd4, 0xc4, 0xda, 0xa4, 0xf6, 0x1e, 0xeb, 0x2b, 0xdb, 0xad, 0x27, 0x31, 0x65, 0x34, 0x01, 0x6f };
   static const u8 sha256_million[32] = { 0xcd, 0xc7, 0x6e, 0x5c, 0x99, 0x14, 0xfb, 0x92, 0x81, 0xa1, 0xc7, 0xe2, 0x84, 0xd7, 0x3e, 0x67,
      0xf1, 0x80, 0x9a, 0x48, 0xa4, 0x97, 0x20, 0x0e, 0x04, 0x6d, 0x39, 0xcc, 0xc7, 0x11, 0x2c, 0xd0 };
   struct sha256_state sha256;
   struct sha1_state sha1;
   MD5_CTX md5;
   u8 out[32];
   u8 *million = (u8 *)test_alloc(MILLION);
   size_t at, n, step = 1;

   memset(million, 'a', MILLION);
   MD5_Init(&md5);
   MD5_Update(&md5, "abc", 3);
   MD5_Final(out, &md5);
   check(!memcmp(out, md5_abc, 16), "MD5 of abc");
   SHA1Digest((const u8 *)"abc", 3, out);
   check(!memcmp(out, sha1_abc, 20), "SHA-1 of abc");
   sha256_stream_init(&sha256, 0);
   sha256_stream_update(&sha256, (const u8 *)"abc", 3);
   sha256_stream_final(&sha256, out);
   check(!memcmp(out, sha256_abc, 32), "SHA-256 of abc");

   MD5_Init(&md5);
   sha1_stream_init(&sha1);
   sha256_stream_init(&sha256, 0);
   for (at = 0; at < MILLION; at += n)
   {
      n = step < MILLION - at ? step : MILLION - at;
      MD5_Update(&md5, million + at, (unsigned long)n);
      sha1_stream_update(&sha1, million + at, n);
      sha256_stream_update(&sha256, million + at, n);
      step = step * 3 + 1;
   }
   MD5_Final(out, &md5);
   check(!memcmp(out, md5_million, 16), "MD5 in pieces");
   check(sha1_stream_final(&sha1, out) && !memcmp(out, sha1_million, 20), "SHA-1 in pieces");
   sha256_stream_final(&sha256, out);
   check(!memcmp(out, sha256_million, 32), "SHA-256 in pieces");
   free(million);
}

static double psnr(const uint8_t *a, const uint8_t *b, size_t n)
{
   double e = 0.0;
   size_t i;

   for (i = 0; i < n; i++)
   {
      const double d = (double)a[i] - (double)b[i];

      e += d * d;
   }
   e /= (double)n;
   return e == 0.0 ? 99.0 : 10.0 * log10(255.0 * 255.0 / e);
}

static void test_jpeg_size(int w, int h)
{
   const size_t raw = (size_t)w * h * 3, bound = JpegEncodeBound(w, h);
   uint8_t *rgb = (uint8_t *)test_alloc(raw), *out = (uint8_t *)test_alloc(bound + 16), *decoded;
   size_t size, refused;
   int x, y, i, dw = 0, dh = 0;
   bool guard = true;
   double quality;

   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
      {
         uint8_t *p = rgb + ((size_t)y * w + x) * 3;

         p[0] = (uint8_t)(x * 255 / (w > 1 ? w - 1 : 1));
         p[1] = (uint8_t)(y * 255 / (h > 1 ? h - 1 : 1));
         p[2] = (uint8_t)(128 + 60 * sin((x + y) * 0.05));
      }
   memset(out, 0xA5, bound + 16);
   size = JpegEncodeRGB(out, bound, rgb, w, h, 90);
   for (i = 0; i < 16; i++)
      guard = guard && out[bound + i] == 0xA5;
   decoded = size ? JpegDecodeRGB(out, size, &dw, &dh) : NULL;
   quality = decoded && dw == w && dh == h ? psnr(decoded, rgb, raw) : -1.0;
   /* A buffer too small is refused, not overrun. */
   refused = JpegEncodeRGB(out, size / 2, rgb, w, h, 90);
   if (!size || size > bound || !guard || quality <= 30.0 || refused)
   {
      printf("FAIL: JPEG %dx%d: %lu bytes of %lu, psnr %.1f, guard %d, half buffer gave %lu\n",
            w, h, (unsigned long)size, (unsigned long)bound, quality, guard, (unsigned long)refused);
      fails++;
   }
   free(decoded);
   free(rgb);
   free(out);
}

static void test_jpeg(void)
{
   static const int sizes[][2] = { { 480, 272 }, { 37, 19 }, { 1, 1 }, { 16, 16 }, { 17, 8 }, { 8, 17 }, { 640, 480 } };
   static uint8_t flat[64 * 64 * 3];
   uint8_t junk[64];
   uint8_t *decoded, *out;
   size_t size, cut;
   int i, w = 0, h = 0;

   for (i = 0; i < (int)ARRAY_SIZE(sizes); i++)
      test_jpeg_size(sizes[i][0], sizes[i][1]);

   /* Not a JPEG, nothing at all, and one cut short anywhere: refused or a picture, no crash. */
   memset(junk, 0x37, sizeof(junk));
   decoded = JpegDecodeRGB(junk, sizeof(junk), &w, &h);
   check(!decoded, "junk decoded as a JPEG");
   free(decoded);
   decoded = JpegDecodeRGB(junk, 0, &w, &h);
   check(!decoded, "nothing decoded as a JPEG");
   free(decoded);

   memset(flat, 90, sizeof(flat));
   out = (uint8_t *)test_alloc(JpegEncodeBound(64, 64));
   size = JpegEncodeRGB(out, JpegEncodeBound(64, 64), flat, 64, 64, 80);
   check(size > 0, "flat picture encoded");
   for (cut = 0; cut < size; cut += 7)
      free(JpegDecodeRGB(out, cut, &w, &h));
   free(out);
}

/* The JITs pick their instructions by these flags: one missing is slower code, one too many
 * is an illegal instruction. The compiler's own detection is the second opinion. */
static void test_cpu(void)
{
#if (PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)) && defined(__GNUC__)
   __builtin_cpu_init();
   cpu_info_detect();
#define SAME(flag, name) \
   if (!cpu_info.flag != !__builtin_cpu_supports(name)) \
   { \
      printf("FAIL: CPU %s: detected %d, compiler says %d\n", name, !!cpu_info.flag, !!__builtin_cpu_supports(name)); \
      fails++; \
   }
   SAME(bSSE3, "sse3")
   SAME(bSSSE3, "ssse3")
   SAME(bSSE4_1, "sse4.1")
   SAME(bAVX, "avx")
   SAME(bAVX2, "avx2")
   SAME(bBMI1, "bmi")
   SAME(bBMI2, "bmi2")
#if !defined(__clang__) && __GNUC__ >= 11
   SAME(bLZCNT, "lzcnt")
#endif
#undef SAME
#endif
}

int main(void)
{
   test_hashes();
   test_digests();
   test_jpeg();
   test_cpu();
   if (fails)
   {
      printf("extlibtest: %d wrong\n", fails);
      return 1;
   }
   printf("extlibtest: hashes, digests, JPEG and CPU flags OK\n");
   return 0;
}
