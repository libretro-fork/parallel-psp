/* The compiled vertex decoders against the steps, of every vertex type */

#include <retro_posix_source.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static int failures;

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

int main(void)
{
   static const u8 colors[] = { 0, 4, 5, 6, 7 };
   int kind, i, types = 0, compiled = 0;

   cpu_info_detect();
   if (!vertex_jit_init())
   {
      printf("vertextest: ok, nothing to compile with\n");
      return 0;
   }
   for (i = 0; i < 96; i++)
      gstate.boneMatrix[i] = small_float();
   for (i = 0; i < 8; i++)
      gstate_c.morphWeights[i] = (float)(next_random() & 0xFF) / 1024.0f;

   /* 0 is without weights or morph targets, 1 to 7 is with 2 to 8 of those, 8 to 31 with 1 to 8 weights of the three
    * types, 32 without transforms, 33 with 8-bit normals to floats, 34 with texture coordinates that aren't scaled,
    * and 35 with that and 3 morph targets. */
   for (kind = 0; kind < 36 && failures < 10; kind++)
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
      else if (kind >= 34)
         more = (u32)GE_TEXMAP_ENVIRONMENT_MAP << 24 | (kind == 35 ? 2u << 18 : 0);
      for (i = 0; i < 4 * 5 * 4 * 3; i++)
      {
         types++;
         compiled += test_type(more | (u32)(i & 3) | (u32)colors[(i >> 2) % 5] << 2 | (u32)(i / 20 % 4) << 5 | (u32)(i / 80 + 1) << 7, &options);
      }
   }
   /* Those with texture coordinates of the size of a byte have no step without transforms on ARM. */
   CHECK(compiled > types * 3 / 4);
   vertex_jit_free();
   printf("vertextest: %s, %d of %d types\n", failures ? "FAIL" : "ok", compiled, types);
   return failures ? 1 : 0;
}
