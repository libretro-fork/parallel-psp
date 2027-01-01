/* The compiled vertex decoders against the steps, of every vertex type, and both against vertices that are known */

#include <retro_posix_source.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ppsspp_config.h"

#if PPSSPP_ARCH(AMD64) && defined(__linux__)
#include <sys/mman.h>
#endif

#include "Common/CPUDetect.h"
#include "Common/LogC.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/GPUState.h"

#define VERTICES 5
/* The largest is of 8 weights and 8 morph targets, and a decoder may write a vertex too many. */
#define SRC_SIZE (VERTICES * 8 * 80 + 16)
#define DST_SIZE ((VERTICES + 1) * 64 + 16)

GEState gstate;
GPUStateCache gstate_c;
bool g_DoubleTextureCoordinates;

static int failures, types, compiled;

#define CHECK(what) \
   do { if (!(what)) { printf("%s: line %d: %s\n", __FILE__, __LINE__, #what); failures++; } } while (0)

void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }

static u32 random_state = 1;
static u32 next_random(void)
{
   random_state ^= random_state << 13;
   random_state ^= random_state >> 17;
   random_state ^= random_state << 5;
   return random_state;
}

static union { double align; u8 b[SRC_SIZE]; } src;
static union { double align; u8 b[DST_SIZE]; } want, got;

static float small_float(void)
{
   return (float)((int)(next_random() & 0xFFFF) - 32768) / 4096.0f;
}

/* A component of a vertex: its bytes, of a type as in a vertex type's fields */
static void fill(u8 *at, int type, int count)
{
   int i;

   for (i = 0; i < count; i++)
   {
      const u32 r = next_random();
      const float f = small_float();

      if (type == 1)
         at[i] = (u8)r;
      else if (type == 2)
         memcpy(at + i * 2, &r, 2);
      else if (type == 3)
         memcpy(at + i * 4, &f, 4);
   }
}

static void fill_vertices(const VertexDecoder *dec)
{
   int i;

   memset(src.b, 0, sizeof(src.b));
   for (i = 0; i < VERTICES * dec->morphcount; i++)
   {
      u8 *at = src.b + i * dec->onesize_;

      fill(at + dec->weightoff, dec->weighttype, dec->nweights);
      fill(at + dec->tcoff, dec->tc, 2);
      if (dec->col)
         fill(at + dec->coloff, 1, dec->col == 7 ? 4 : 2);
      fill(at + dec->nrmoff, dec->nrm, 3);
      fill(at + dec->posoff, dec->pos, 3);
      /* Without transforms, Z is of 0 to 65535. */
      if (dec->throughmode && dec->pos == 3)
      {
         const float z = (float)(next_random() % 70000);
         memcpy(at + dec->posoff + 8, &z, 4);
      }
   }
}

/* The jit may add up in another order than the steps, or round once for a multiplication and an addition. */
static bool same_floats(const u8 *a, const u8 *b, int count)
{
   int i;

   for (i = 0; i < count; i++)
   {
      float x, y;

      memcpy(&x, a + i * 4, 4);
      memcpy(&y, b + i * 4, 4);
      if (!(fabsf(x - y) <= 0.0005f + fabsf(x) * 0.000001f))
         return false;
   }
   return true;
}

static bool same_vertices(const VertexDecoder *dec)
{
   const DecVtxFormat *fmt = &dec->decFmt;
   int i, k;

   for (i = 0; i < VERTICES; i++)
   {
      const u8 *a = want.b + i * fmt->stride, *b = got.b + i * fmt->stride;

      if (dec->tc && !same_floats(a + fmt->uvoff, b + fmt->uvoff, 2))
         return false;
      for (k = 0; k < 4 && dec->col; k++)
      {
         if (abs((int)a[fmt->c0off + k] - (int)b[fmt->c0off + k]) > (dec->morphcount > 1 ? 1 : 0))
            return false;
      }
      if (dec->nrm && (fmt->nrmfmt == DEC_FLOAT_3 ? !same_floats(a + fmt->nrmoff, b + fmt->nrmoff, 3) : memcmp(a + fmt->nrmoff, b + fmt->nrmoff, fmt->nrmfmt == DEC_S8_3 ? 3 : 6) != 0))
         return false;
      if (!same_floats(a + fmt->posoff, b + fmt->posoff, 3))
         return false;
   }
   return true;
}

static void start_state_bounds(void)
{
   static const KnownVertexBounds none = { 512, 512, 0, 0 };

   gstate_c.vertBounds = none;
}

static void start_state(void)
{
   start_state_bounds();
   gstate_c.vertexFullAlpha = true;
}

/* False if there is no code for it */
static bool test_type(u32 type, const VertexDecoderOptions *options)
{
   VertexDecoder steps, jit;
   UVScale uv;
   KnownVertexBounds bounds;
   bool full_alpha, good;

   if (vertex_jit_space_left() < 8192)
      vertex_jit_clear();
   vertex_decoder_set_type(&steps, type, options, false);
   steps.jitted_ = NULL;
   jit = steps;
   jit.jitted_ = vertex_jit_compile(&jit, &jit.jittedSize_);
   if (!jit.jitted_)
      return false;

   uv.uScale = small_float();
   uv.vScale = small_float();
   uv.uOff   = small_float();
   uv.vOff   = small_float();
   fill_vertices(&steps);
   memset(want.b, 0, sizeof(want.b));
   memset(got.b, 0, sizeof(got.b));
   start_state();
   vertex_decoder_decode(&steps, want.b, src.b, &uv, VERTICES);
   /* The code leaves the bounds of floats unknown. */
   if (steps.tc == 3)
      start_state_bounds();
   bounds     = gstate_c.vertBounds;
   full_alpha = gstate_c.vertexFullAlpha;
   start_state();
   vertex_decoder_decode(&jit, got.b, src.b, &uv, VERTICES);
   good = same_vertices(&steps) && !memcmp(&bounds, &gstate_c.vertBounds, sizeof(bounds)) && full_alpha == gstate_c.vertexFullAlpha;
   if (!good)
   {
      char what[256];
      int i;

      vertex_decoder_describe(&steps, what, sizeof(what));
      printf("other vertices of %s, alpha %d, not %d, bounds %d %d %d %d, not %d %d %d %d\n", what, gstate_c.vertexFullAlpha, full_alpha,
             gstate_c.vertBounds.minU, gstate_c.vertBounds.minV, gstate_c.vertBounds.maxU, gstate_c.vertBounds.maxV, bounds.minU, bounds.minV, bounds.maxU, bounds.maxV);
      for (i = 0; i < steps.decFmt.stride; i += 4)
      {
         u32 a, b;

         memcpy(&a, want.b + i, 4);
         memcpy(&b, got.b + i, 4);
         if (a != b)
            printf("   at %d %08x, not %08x\n", i, b, a);
      }
      CHECK(good);
   }
   return true;
}

static void put(u8 **at, const void *data, size_t size)
{
   memcpy(*at, data, size);
   *at += size;
}

/* Three numbers of a position or a normal, or two texture coordinates or weights, of a type as in a vertex type's fields */
static void put_numbers(u8 **at, int type, const float *v, int count, bool is_signed)
{
   int i;

   for (i = 0; i < count; i++)
   {
      const float limit = is_signed ? 1.0f : 2.0f;
      const s8 v8 = (s8)(int)(v[i] >= limit ? limit * 128 - 1 : v[i] * 128);
      const u16 v16 = (u16)(int)(v[i] >= limit ? limit * 32768 - 1 : v[i] * 32768);

      if (type == 1)
         put(at, &v8, 1);
      else if (type == 2)
         put(at, &v16, 2);
      else
         put(at, &v[i], 4);
   }
}

static bool has_floats(const u8 *at, float x, float y, float z, int count)
{
   float v[3];

   memcpy(v, at, count * sizeof(float));
   return fabs(v[0] - x) < 0.0000002 * (1 + fabs(x)) && fabs(v[1] - y) < 0.0000002 * (1 + fabs(y)) && (count < 3 || fabs(v[2] - z) < 0.0000002 * (1 + fabs(z)));
}

static void decode_one(VertexDecoder *dec, u32 type, bool jit)
{
   static const UVScale plain = { 1.0f, 1.0f, 0.0f, 0.0f };
   VertexDecoderOptions options;

   memset(&options, 0, sizeof(options));
   vertex_decoder_set_type(dec, type, &options, jit);
   if (!jit)
      dec->jitted_ = NULL;
   memset(got.b, 0, sizeof(got.b));
   start_state();
   vertex_decoder_decode(dec, got.b, src.b, &plain, 1);
}

/* What the PSP makes of numbers at the ends of their range, of colors, and of weights with two matrices */
static void test_known(bool jit)
{
   static const float ends[3] = { 1.0f, 0.0f, -1.0f }, weights[2] = { 1.5f, 0.5f }, uv[2] = { 1.0f, 0.5f };
   static const struct { u32 type; u16 bits; u8 rgba[4]; } colors[] =
   {
      { GE_VTYPE_COL_4444, 0x1234, { 0x44, 0x33, 0x22, 0x11 } },
      { GE_VTYPE_COL_4444, 0xFFFF, { 255, 255, 255, 255 } },
      { GE_VTYPE_COL_5551, 1 << 10 | 2 << 5 | 3, { 0x18, 0x10, 0x8, 0 } },
      { GE_VTYPE_COL_5551, 0xFFFF, { 255, 255, 255, 255 } },
      { GE_VTYPE_COL_565, 1 << 11 | 2 << 5 | 3, { 0x18, 0x8, 0x8, 255 } },
      { GE_VTYPE_COL_8888, 0x0201, { 1, 2, 3, 4 } },
      { GE_VTYPE_COL_8888, 0xFFFF, { 255, 255, 255, 255 } }
   };
   VertexDecoder dec;
   int size, through, i;
   u8 *at;

   for (size = 1; size <= 3; size++)
   {
      const float most = size == 1 ? 127.0f / 128.0f : size == 2 ? 32767.0f / 32768.0f : 1.0f;
      const float unit = size == 1 ? 128.0f : size == 2 ? 32768.0f : 1.0f;
      const DecVtxFormat *fmt = &dec.decFmt;

      for (through = 0; through < 2; through++)
      {
         /* Without transforms, positions of bytes are nothing, and texture coordinates of bytes as with them. */
         const float scale = through ? unit : 1.0f, tc_scale = size == 1 ? 1.0f : scale;
         const float z = !through ? -1.0f : size == 2 ? 32768.0f : 0.0f;

         at = src.b;
         put_numbers(&at, size, uv, 2, false);
         put_numbers(&at, size, ends, 3, true);
         put_numbers(&at, size, ends, 3, true);
         decode_one(&dec, (u32)size | (u32)size << 5 | (u32)size << 7 | (through ? GE_VTYPE_THROUGH : 0), jit);
         CHECK(has_floats(got.b + fmt->uvoff, tc_scale, tc_scale * 0.5f, 0.0f, 2));
         if (size == 3)
            CHECK(has_floats(got.b + fmt->nrmoff, 1.0f, 0.0f, -1.0f, 3));
         else
            CHECK(!memcmp(got.b + fmt->nrmoff, src.b + (size == 1 ? 2 : 4), size * 3));
         if (size == 1 && through)
            CHECK(has_floats(got.b + fmt->posoff, 0.0f, 0.0f, 0.0f, 3));
         else
            CHECK(has_floats(got.b + fmt->posoff, most * scale, 0.0f, z, 3));
      }

      memset(gstate.boneMatrix, 0, sizeof(gstate.boneMatrix));
      gstate.boneMatrix[0] = 2.0f;
      gstate.boneMatrix[4] = 1.0f;
      gstate.boneMatrix[8] = 5.0f;
      gstate.boneMatrix[12] = 1.0f;
      gstate.boneMatrix[16] = 2.0f;
      gstate.boneMatrix[20] = 5.0f;
      at = src.b;
      put_numbers(&at, size, weights, 2, false);
      put_numbers(&at, size, ends, 3, true);
      put_numbers(&at, size, ends, 3, true);
      decode_one(&dec, (u32)size << 5 | (u32)size << 7 | (u32)size << 9 | 1u << 14, jit);
      CHECK(has_floats(got.b + fmt->nrmoff, 3.5f * most, 0.0f, -10.0f, 3));
      CHECK(has_floats(got.b + fmt->posoff, 3.5f * most, 0.0f, -10.0f, 3));
   }
   for (i = 0; i < (int)(sizeof(colors) / sizeof(colors[0])); i++)
   {
      const u16 high = colors[i].bits == 0x0201 ? 0x0403 : colors[i].bits;

      at = src.b;
      put(&at, &colors[i].bits, 2);
      put(&at, &high, 2);
      put_numbers(&at, 3, ends, 3, true);
      decode_one(&dec, colors[i].type | GE_VTYPE_POS_FLOAT, jit);
      CHECK(!memcmp(got.b + dec.decFmt.c0off, colors[i].rgba, 4));
      CHECK(has_floats(got.b + dec.decFmt.posoff, 1.0f, 0.0f, -1.0f, 3));
      CHECK(gstate_c.vertexFullAlpha == (colors[i].rgba[3] == 255));
   }
}

/* Positions that aren't come out finite, in which way is up to the CPU. */
static void test_not_finite(bool jit)
{
   static const u32 bits[] = { 0x7FC00000, 0x7F800000, 0xFF800000 };
   static const float ends[3] = { 1.0f, 0.5f, -1.0f };
   VertexDecoder dec;
   int i, k;

   for (i = 0; i < 9; i++)
   {
      u8 *at = src.b;
      float v[3];

      put_numbers(&at, 3, ends, 3, true);
      memcpy(src.b + i / 3 * 4, &bits[i % 3], 4);
      decode_one(&dec, GE_VTYPE_POS_FLOAT, jit);
      memcpy(v, got.b + dec.decFmt.posoff, sizeof(v));
      for (k = 0; k < 3; k++)
         CHECK(v[k] - v[k] == 0.0f);
   }
}

static void test_all_types(void);

/* With the code too far from the constants to address them directly: every free piece of memory that is near is taken. */
static void test_far_away(void)
{
#if PPSSPP_ARCH(AMD64) && defined(__linux__)
   enum { PIECE = 0x40000, PIECES = 2 * (0x80000000u / PIECE + 64) };
   static bool taken[PIECES];
   u8 *first = (u8 *)(((uintptr_t)&failures & ~(uintptr_t)(PIECE - 1)) - (uintptr_t)PIECES / 2 * PIECE);
   VertexDecoder dec;
   const u8 *code;
   ptrdiff_t distance;
   int i;

   for (i = 0; i < PIECES; i++)
   {
      void *piece = mmap(first + (size_t)i * PIECE, PIECE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

      taken[i] = piece == first + (size_t)i * PIECE;
      if (!taken[i] && piece != MAP_FAILED)
         munmap(piece, PIECE);
   }
   CHECK(vertex_jit_init());
   decode_one(&dec, GE_VTYPE_COL_565 | GE_VTYPE_POS_FLOAT, true);
   memcpy(&code, &dec.jitted_, sizeof(code));
   distance = code - (const u8 *)&failures;
   CHECK(distance != (s32)distance);
   test_known(true);
   test_all_types();
   vertex_jit_free();
   for (i = 0; i < PIECES; i++)
      if (taken[i])
         munmap(first + (size_t)i * PIECE, PIECE);
#endif
}

static void test_all_types(void)
{
   static const u8 colors[] = { 0, 4, 5, 6, 7 };
   int kind, i;

   for (i = 0; i < 96; i++)
      gstate.boneMatrix[i] = small_float();
   for (i = 0; i < 8; i++)
      gstate_c.morphWeights[i] = (float)(next_random() & 0xFF) / 1024.0f;

   /* 0 is without weights or morph targets, 1 to 7 is with 2 to 8 of those, 8 to 31 with 1 to 8 weights of the three
    * types, 32 without transforms, 33 with 8-bit normals to floats, 34 with texture coordinates that aren't scaled,
    * 35 with that and 3 morph targets, and 36 with coordinates that are doubled. */
   for (kind = 0; kind < 37 && failures < 10; kind++)
   {
      VertexDecoderOptions options;
      u32 more = 0;

      memset(&options, 0, sizeof(options));
      if (kind >= 1 && kind < 8)
         more = (u32)kind << 18;
      else if (kind >= 8 && kind < 32)
         more = (u32)(kind / 8) << 9 | (u32)(kind & 7) << 14;
      else if (kind == 32)
         more = GE_VTYPE_THROUGH;
      else if (kind == 33)
         options.expand8BitNormalsToFloat = true;
      else if (kind == 34 || kind == 35)
         more = (u32)GE_TEXMAP_ENVIRONMENT_MAP << 24 | (kind == 35 ? 2u << 18 : 0);
      g_DoubleTextureCoordinates = kind == 36;
      for (i = 0; i < 4 * 5 * 4 * 3; i++)
      {
         types++;
         compiled += test_type(more | (u32)(i & 3) | (u32)colors[(i >> 2) % 5] << 2 | (u32)(i / 20 % 4) << 5 | (u32)(i / 80 + 1) << 7, &options);
      }
   }
   g_DoubleTextureCoordinates = false;
}

int main(void)
{
   bool can_compile;

   cpu_info_detect();
   test_known(false);
   test_not_finite(false);
   can_compile = vertex_jit_init();
   if (can_compile)
   {
      test_known(true);
      test_not_finite(true);
      test_all_types();
      /* Those with texture coordinates of the size of a byte have no step without transforms on ARM. */
      CHECK(compiled > types * 3 / 4);
      vertex_jit_free();
      test_far_away();
   }
   if (can_compile)
      printf("vertextest: %s, %d of %d types\n", failures ? "FAIL" : "ok", compiled, types);
   else
      printf("vertextest: %s, nothing to compile with\n", failures ? "FAIL" : "ok");
   return failures ? 1 : 0;
}
