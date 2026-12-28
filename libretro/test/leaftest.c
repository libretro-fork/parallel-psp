/* The modules that went from C++ to C89, held to what the C++ gave: every
 * digest here was made with both. */

#include <stdio.h>
#include <string.h>

#include "Common/Data/Convert/ColorConv.h"
#include "Common/Data/Format/SnappyDecode.h"
#include "Common/Data/Hash/CityHash64.h"
#include "Common/Data/Random/MersenneTwister.h"
#include "Common/LogC.h"
#include "Common/Serialize/Serializer.h"
#include "Core/ELF/PrxDecrypter.h"
#include "Core/FileSystems/tlzrc.h"
#include "Core/HLE/FuncHashes.h"
#include "Core/HW/SasReverb.h"
#include "Core/LoadStore.h"
#include "Core/Util/KL4E.h"
#include "ext/xbrz/xbrz.h"

/* Nothing is logged. */
void GenericLog(int type, int level, const char *file, int line,
      const char *fmt, ...)
{
   (void)type; (void)level; (void)file; (void)line; (void)fmt;
}

static uint32_t seed;
static int      failures;

static uint32_t next_random(void)
{
   seed = seed * 1664525u + 1013904223u;
   return seed ^ (seed >> 15);
}

static void check(const char *name, const void *data, size_t size,
      uint32_t hi, uint32_t lo)
{
   const uint64_t got = city_hash64(data, size);
   if ((uint32_t)(got >> 32) == hi && (uint32_t)got == lo)
      return;
   printf("FAIL: %s: %08x %08x\n", name, (unsigned)(got >> 32), (unsigned)got);
   failures++;
}

static void test_city(void)
{
   static uint8_t  data[300];
   static uint64_t hashes[300];
   size_t          i;
   seed = 1;
   for (i = 0; i < sizeof(data); i++)
      data[i] = (uint8_t)next_random();
   for (i = 0; i < 300; i++)
      hashes[i] = city_hash64(data, i);
   check("city_hash64", hashes, sizeof(hashes),
         0x92440e30U, 0x42ef1a13U);
}

static void test_xbrz(void)
{
   static uint32_t src[61 * 47];
   static uint32_t out[61 * 47 * 36];
   static const uint32_t want[5][2] = {
      { 0x60dfa5ffU, 0xf968b98eU },
      { 0x70a80556U, 0x975c13e3U },
      { 0xa1f47e3fU, 0xe7cda810U },
      { 0xb62c27a5U, 0xf0e1fb5dU },
      { 0xb005b3c7U, 0xc0049784U }
   };
   int             factor, i;
   uint32_t        palette[8];

   seed = 2;
   for (i = 0; i < 8; i++)
      palette[i] = next_random() | (i < 6 ? 0xff000000u : 0);
   for (i = 0; i < 61 * 47; i++)
   {
      const int x = i % 61 - 30;
      const int y = i / 61 - 23;
      src[i] = palette[(x * x + y * y) / 70 & 7];
   }
   for (factor = 2; factor <= 6; factor++)
   {
      const int rows = 47;
      /* In two parts, as threads would. */
      xbrz_scale(factor, src, out, 61, rows, 0, 20);
      xbrz_scale(factor, src, out, 61, rows, 20, rows);
      check("xbrz_scale", out, sizeof(uint32_t) * 61 * 47 * factor * factor,
            want[factor - 2][0], want[factor - 2][1]);
   }
}

static void test_colors(void)
{
   typedef void (*to16_t)(u16 *, const u32 *, u32);
   typedef void (*to32_t)(u32 *, const u16 *, u32);
   typedef void (*turn_t)(u16 *, const u16 *, u32);
   static const to16_t to16[] = {
      ConvertRGBA8888ToRGBA5551, ConvertRGBA8888ToRGB565,
      ConvertRGBA8888ToRGBA4444, ConvertBGRA8888ToRGBA5551,
      ConvertBGRA8888ToRGB565,   ConvertBGRA8888ToRGBA4444
   };
   static const to32_t to32[] = {
      ConvertRGB565ToRGBA8888, ConvertRGBA5551ToRGBA8888,
      ConvertRGBA4444ToRGBA8888, ConvertRGB565ToBGRA8888,
      ConvertRGBA5551ToBGRA8888, ConvertRGBA4444ToBGRA8888
   };
   static const turn_t turn[] = {
      ConvertRGBA4444ToABGR4444, ConvertRGBA5551ToABGR1555,
      ConvertRGB565ToBGR565, ConvertBGRA5551ToABGR1555
   };
   static uint32_t in[260];
   static uint32_t out[17][260];
   int             i, n, skew;

   seed = 3;
   for (i = 0; i < 260; i++)
      in[i] = next_random();

   /* A vector loop and the scalar one after it agree at any address. */
   for (skew = 0; skew < 4; skew++)
   {
      const int count = 247 + skew;
      memset(out, 0, sizeof(out));
      n = 0;
      for (i = 0; i < 6; i++)
         to16[i]((u16*)out[n++] + skew, in + skew, count);
      for (i = 0; i < 6; i++)
         to32[i](out[n++] + skew, (const u16*)in + skew, count);
      for (i = 0; i < 4; i++)
         turn[i]((u16*)out[n++] + skew, (const u16*)in + skew, count);
      ConvertBGRA8888ToRGBA8888(out[n++] + skew, in + skew, count);
      {
         static const uint32_t want[4][2] = {
            { 0xe1e7e14fU, 0x0cf92145U },
            { 0xbe4c1de4U, 0x007f3644U },
            { 0x7afe2978U, 0x4fc1d792U },
            { 0x902010d0U, 0x7e486755U }
         };
         check("ColorConv", out, sizeof(out), want[skew][0], want[skew][1]);
      }
   }
}

static void test_reverb(void)
{
   static sas_reverb_t  reverb;
   static int16_t       in[512];
   static int16_t       out[60][1024];
   static const uint32_t want[10][2] = {
      { 0xd7b447c8U, 0x97e15bb1U },
      { 0x9cb5b8b0U, 0x4b720467U },
      { 0xf5bdcb80U, 0xce411b06U },
      { 0xb0c3b432U, 0xe68986b8U },
      { 0x21676e81U, 0x81372550U },
      { 0x6c5ea213U, 0x4ab7d83aU },
      { 0x6be19216U, 0x3447e857U },
      { 0x4e8cfad7U, 0xc184ce8dU },
      { 0x4e8cfad7U, 0xc184ce8dU },
      { 0x12145a02U, 0x24b98278U }
   };
   int                  preset, grain, i;

   for (preset = -1; preset < 9; preset++)
   {
      seed = 4;
      sas_reverb_init(&reverb);
      sas_reverb_set_preset(&reverb, preset);
      sas_reverb_set_params(&reverb, 40, 90);
      for (grain = 0; grain < 60; grain++)
      {
         for (i = 0; i < 512; i++)
            in[i] = grain < 20 ? (int16_t)next_random() : 0;
         sas_reverb_process(&reverb, out[grain], in, 256, 0x7000, 0x5000);
      }
      check("sas_reverb_process", out, sizeof(out),
            want[preset + 1][0], want[preset + 1][1]);
   }
}

static void test_snappy(void)
{
   /* A literal, a copy that overlaps itself, and one with a long offset. */
   static const uint8_t block[] = {
      26, 3 << 2, 'a', 'b', 'c', 'd', (15 << 2) | 2, 4, 0,
      (5 << 2) | 2, 20, 0
   };
   uint8_t out[32];
   size_t  i;

   if (snappy_decode(out, sizeof(out), block, sizeof(block)) != 26
         || memcmp(out, "abcdabcdabcdabcdabcdabcdab", 26))
   {
      printf("FAIL: snappy_decode\n");
      failures++;
   }
   for (i = 0; i < sizeof(block); i++)
      if (snappy_decode(out, sizeof(out), block, i))
      {
         printf("FAIL: snappy_decode took %d bytes of a block\n", (int)i);
         failures++;
      }
   if (snappy_decode(out, 25, block, sizeof(block)))
   {
      printf("FAIL: snappy_decode wrote past its output\n");
      failures++;
   }
}

static void test_mt19937(void)
{
   /* The tenthousandth draw from 5489, which is what the generator is defined by. */
   static MersenneTwister mt;
   u32 last = 0;
   int i;

   mt_init(&mt, 5489);
   for (i = 0; i < 10000; i++)
      last = mt_next(&mt);
   if (last != 4123659995u || sizeof(mt) != 2500)
   {
      printf("FAIL: mt_next: %u\n", (unsigned)last);
      failures++;
   }
}

static void test_func_hashes(void)
{
   /* The first, the last, some the table used to have out of order, and what isn't in it. */
   static const struct
   {
      uint32_t hi, lo, size;
      const char *name;
   } want[] = {
      { 0x006b5700U, 0x08068310U, 184, "strtok_r" },
      { 0x0f1e7533U, 0xa546f6a1U, 228, "dl_write_bone_matrix_4" },
      { 0x505ad207U, 0x3e4381d7U, 428, "takuyo_2_download_frame" },
      { 0x9b76c7f2U, 0xa41aa805U, 1752, "marvelalliance1_copy" },
      { 0xa1c9b0a2U, 0xc71235bfU, 1752, "marvelalliance1_copy" },
      { 0xde4286b2U, 0xe7f6d3c1U, 304, "persona2_download_frame" },
      { 0xffc8f5f8U, 0xf946152cU, 192, "dl_write_light_color" },
      { 0xa1c9b0a2U, 0xc71235bfU, 0, NULL },
      { 0x006b5700U, 0x08068310U, 188, NULL },
      { 0xffffffffU, 0xffffffffU, 4, NULL },
      { 0, 0, 0, NULL }
   };
   size_t i;

   for (i = 0; i < sizeof(want) / sizeof(want[0]); i++)
   {
      const char *name = func_hash_name(((uint64_t)want[i].hi << 32) | want[i].lo, want[i].size);

      if (name ? !want[i].name || strcmp(name, want[i].name) : want[i].name != NULL)
      {
         printf("FAIL: func_hash_name %d: %s\n", (int)i, name ? name : "none");
         failures++;
      }
   }
}

/* Streams of anything: how far they get, and what comes out on the way. */
static void test_decompress(void)
{
   static uint8_t  in[512];
   static uint8_t  out[600];
   static uint64_t hashes[20000][2];
   int             i, k;
   seed = 11;
   for (i = 0; i < 20000; i++)
   {
      const int  size  = 1 + (int)(next_random() % 200);
      const int  room  = 1 + (int)(next_random() % 599);
      const bool kl3e  = (i & 1) != 0;
      int        result;
      for (k = 0; k < size; k++)
         in[k] = (uint8_t)next_random();
      if (i % 8)
         in[0] &= 0x1F;
      if (i % 32 == 7)
         in[1] = in[2] = 0;
      memset(out, 0, sizeof(out));
      result       = kl4e_decompress(out, room, in, size, NULL, kl3e);
      hashes[i][0] = city_hash64(out, sizeof(out)) + (uint32_t)result;
      memset(out, 0, sizeof(out));
      result       = lzrc_decompress(out, room, in, size);
      hashes[i][1] = city_hash64(out, sizeof(out)) + (uint32_t)result;
   }
   check("kl4e and lzrc", hashes, sizeof(hashes),
         0x5adaa4dbU, 0xa6c574b3U);
}

/* What a faulting instruction did, of any kind there is. */
static void test_load_store(void)
{
   static int      found[100000][3];
   load_store_t    info;
   int             i;
   seed = 12;
   for (i = 0; i < 100000; i++)
   {
      const uint32_t op = next_random();
      if (load_store_arm64(op, &info))
         found[i][0] = info.size * 2 + info.is_write;
      if (load_store_riscv(op, &info))
         found[i][1] = info.size * 2 + info.is_write + info.instruction_size * 256;
      if (load_store_loongarch(op, &info))
         found[i][2] = info.size * 2 + info.is_write;
   }
   check("load_store", found, sizeof(found),
         0x516d4ec8U, 0x6e1cff02U);
   if (  !load_store_arm64(0xF9400021U, &info) || info.size != 8 || info.is_write   /* ldr x1, [x1] */
      || !load_store_riscv(0x00112023U, &info) || info.size != 4 || !info.is_write  /* sw ra, 0(sp) */
      || !load_store_loongarch(0x29C00021U, &info) || info.size != 8 || !info.is_write /* st.d ra, ra, 0 */
      ||  load_store_arm64(0x8B010021U, &info))                                      /* add */
   {
      printf("FAIL: load_store\n");
      failures++;
   }
}

/* A header that is as it should be up to the KIRK block, in place: what is left of it is the
 * KIRK header with the module's behind it. */
static void test_prx(void)
{
   static uint8_t prx[0x400];
   static uint8_t copy[0x400];
   int            i, a, b;
   seed = 13;
   for (i = 0; i < (int)sizeof(prx); i++)
      prx[i] = (uint8_t)next_random();
   memcpy(copy, prx, sizeof(copy));
   a = pspDecryptPRX(prx, copy, sizeof(prx), NULL);
   b = pspDecryptPRX(prx, copy, 0x14F, NULL);
   if (a >= 0 || b != -1 || memcmp(prx, copy, sizeof(prx)) != 0)
   {
      printf("FAIL: pspDecryptPRX: %d %d\n", a, b);
      failures++;
   }
}

#define CHECK(what) \
   do { if (!(what)) { printf("leaftest: line %d: %s\n", __LINE__, #what); failures++; } } while (0)

/* What a state is made of, which old ones have to stay readable by */
static void do_state(PointerWrap *p, int version, int *a, u8 *b, char *text, size_t size, struct tm *t, int *count, u16 *list)
{
   const int found = state_section(p, "LongerThanSixteenBytes", 1, version);
   int i;

   if (!found)
      return;
   STATE_DO(p, *a);
   if (found >= 2)
      STATE_DO(p, *b);
   state_string(p, text, size);
   state_time(p, t);
   *count = state_count(p, *count, sizeof(*list));
   for (i = 0; i < *count; i++)
      STATE_DO(p, list[i]);
   state_section_end(p, "LongerThanSixteenBytes");
}

static void test_states(void)
{
   u8 file[256];
   u8 damaged[256];
   int a = 0x12345678, count = 3;
   u8 b = 0x9A;
   char text[8] = "ab";
   struct tm t, got;
   u16 list[4] = { 1, 2, 3, 4 };
   PointerWrap p;
   size_t size, i;
   static const u8 start[] = { 'L', 'o', 'n', 'g', 'e', 'r', 'T', 'h', 'a', 'n', 'S', 'i', 'x', 't', 'e', 'e', 2, 0, 0, 0,
      0x78, 0x56, 0x34, 0x12, 0x9A, 3, 0, 0, 0, 'a', 'b', 0, 0x74, 0x6D, 0x37, 0x13, 59, 0, 0, 0 };
   static const u8 end[] = { 3, 0, 0, 0, 1, 0, 2, 0, 3, 0, 0x42, 0, 0, 0 };

   memset(&t, 0, sizeof(t));
   t.tm_sec = 59;
   t.tm_year = 126;
   t.tm_isdst = 1;
   state_measure(&p);
   do_state(&p, 2, &a, &b, text, sizeof(text), &t, &count, list);
   size = state_offset(&p);
   CHECK(!state_failed(&p) && size == sizeof(start) + 8 * 4 + sizeof(end));
   state_write(&p, file, size);
   do_state(&p, 2, &a, &b, text, sizeof(text), &t, &count, list);
   CHECK(state_writing(&p) && state_remaining(&p) == 0);
   CHECK(!memcmp(file, start, sizeof(start)) && !memcmp(file + size - sizeof(end), end, sizeof(end)));
   /* Without room for all of it */
   memset(damaged, 0xAA, sizeof(damaged));
   state_write(&p, damaged, size - 1);
   do_state(&p, 2, &a, &b, text, sizeof(text), &t, &count, list);
   CHECK(state_failed(&p) && damaged[size - 1] == 0xAA);

   a = b = count = 0;
   text[0] = 0;
   memset(&got, 0xFF, sizeof(got));
   memset(list, 0, sizeof(list));
   state_read(&p, file, size);
   do_state(&p, 2, &a, &b, text, sizeof(text), &got, &count, list);
   CHECK(!state_failed(&p) && state_remaining(&p) == 0);
   CHECK(a == 0x12345678 && b == 0x9A && !strcmp(text, "ab") && count == 3 && list[2] == 3 && !memcmp(&t, &got, sizeof(t)));

   /* Text that doesn't fit is cut off. */
   state_read(&p, file, size);
   do_state(&p, 2, &a, &b, text, 2, &got, &count, list);
   CHECK(!state_failed(&p) && !strcmp(text, "a"));
   /* A newer one */
   state_read(&p, file, size);
   do_state(&p, 1, &a, &b, text, sizeof(text), &got, &count, list);
   CHECK(state_failed(&p) && !strcmp(p.section, "LongerThanSixteenBytes"));

   /* Cut short anywhere, and nothing behind it is read */
   for (i = 0; i < size; i++)
   {
      state_read(&p, file, i);
      do_state(&p, 2, &a, &b, text, sizeof(text), &got, &count, list);
      CHECK(state_failed(&p) && !state_loading(&p));
   }
   /* A count that can't be */
   memcpy(damaged, file, size);
   memset(damaged + size - sizeof(end), 0xFF, 4);
   state_read(&p, damaged, size);
   do_state(&p, 2, &a, &b, text, sizeof(text), &got, &count, list);
   CHECK(state_failed(&p) && count == 0);
}

int main(void)
{
   test_states();
   test_decompress();
   test_load_store();
   test_prx();
   test_city();
   test_xbrz();
   test_colors();
   test_reverb();
   test_snappy();
   test_mt19937();
   test_func_hashes();
   if (failures)
      return 1;
   printf("leaftest: the C89 modules give what the C++ ones gave\n");
   return 0;
}
