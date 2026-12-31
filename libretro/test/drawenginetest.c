/* The draw engine, on a backend that only looks: what is collected into one flush, that no more is than there is
 * room for, and the vertices and indices that come out of it. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Core/Config.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/GPU.h"
#include "GPU/GPUState.h"

#define VTYPE (GE_VTYPE_COL_8888 | GE_VTYPE_POS_FLOAT | GE_VTYPE_THROUGH)

typedef struct in_vertex
{
   u32 color;
   float pos[3];
} in_vertex_t;

static int failures, flushes;
static int last_vertices, last_indices, last_draws, total_indices;
static GEPrimitiveType last_prim;
static bool last_indexed;
static u16 seen[64];
static u16 *own;

#define CHECK(x) do { if (!(x)) { printf("drawenginetest:%d: %s\n", __LINE__, #x); failures++; } } while (0)

static void flush(draw_engine_t *de)
{
   int max_index, i, bound;

   if (!de->numDrawVerts)
      return;
   flushes++;
   CHECK(de->numDrawVerts <= MAX_DEFERRED_DRAW_VERTS && de->numDrawInds <= MAX_DEFERRED_DRAW_INDS);
   CHECK(draw_engine_verts_to_decode(de) == de->numVertsToDecode && de->numVertsToDecode <= VERTEX_BUFFER_MAX);
   CHECK(de->vertexCountInDrawCalls <= VERTEX_BUFFER_MAX && de->expandedVertsInDrawCalls <= VERTEX_BUFFER_MAX);
   last_draws = de->numDrawInds;
   bound = draw_engine_index_bound(de);
   draw_engine_decode_verts(de, de->decoder, de->decoded);
   memset(own, 0xCD, bound * sizeof(u16) + 64);
   draw_engine_indices_to(de, own, &last_prim, &last_indices, &max_index, &last_indexed);
   for (i = 0; i < 32; i++)
      CHECK(own[bound + i] == 0xCDCD);
   last_vertices = de->numDecodedVerts;
   total_indices += last_indices;
   if (last_indexed)
   {
      CHECK(last_indices <= bound);
      for (i = 0; i < last_indices; i++)
         CHECK(own[i] < last_vertices);
      memcpy(seen, own, sizeof(seen));
   }
   draw_engine_drawn(de);
   CHECK(!draw_engine_pending(de));
}

static bool submit(draw_engine_t *de, const void *verts, const void *inds, GEPrimitiveType prim, int count)
{
   const u32 type = GetVertTypeID(VTYPE | (inds ? GE_VTYPE_IDX_16BIT : 0), 0);
   int bytes = 0;
   const bool any = draw_engine_submit(de, verts, inds, prim, count, draw_engine_decoder(de, type), type, true, &bytes, 0);

   CHECK(bytes == count * (int)sizeof(in_vertex_t));
   return any;
}

static void test_collect(draw_engine_t *de, const in_vertex_t *verts)
{
   static const u16 inds[2][6] = { { 4, 5, 6, 6, 5, 7 }, { 1, 2, 3, 9, 8, 7 } };
   static const u16 want[12] = { 3, 4, 5, 5, 4, 6, 0, 1, 2, 8, 7, 6 };

   /* Triangles without indices are drawn as they are. */
   CHECK(submit(de, verts, NULL, GE_PRIM_TRIANGLES, 6) && submit(de, verts + 6, NULL, GE_PRIM_TRIANGLES, 3));
   CHECK(flushes == 0 && draw_engine_pending(de));
   draw_engine_flush(de);
   CHECK(flushes == 1 && last_vertices == 9 && last_indices == 9 && !last_indexed && last_prim == GE_PRIM_TRIANGLES);

   /* Two strips are not, but become one draw. */
   submit(de, verts, NULL, GE_PRIM_TRIANGLE_STRIP, 4);
   submit(de, verts + 4, NULL, GE_PRIM_TRIANGLE_STRIP, 5);
   draw_engine_flush(de);
   CHECK(flushes == 2 && last_vertices == 9 && last_indices == 15 && last_indexed && last_prim == GE_PRIM_TRIANGLES);

   /* The same vertices with other indices are decoded once, from the first to the last that is used. */
   submit(de, verts, inds[0], GE_PRIM_TRIANGLES, 6);
   submit(de, verts, inds[1], GE_PRIM_TRIANGLES, 6);
   draw_engine_flush(de);
   CHECK(flushes == 3 && last_draws == 2 && last_vertices == 9 && last_indices == 12);
   CHECK(memcmp(seen, want, sizeof(want)) == 0);

   /* Lines and triangles don't go together; what is too short isn't drawn, nor what is left over. */
   submit(de, verts, NULL, GE_PRIM_TRIANGLES, 3);
   submit(de, verts, NULL, GE_PRIM_LINES, 2);
   CHECK(flushes == 4 && !submit(de, verts, NULL, GE_PRIM_LINES, 1) && !submit(de, verts, NULL, GE_PRIM_TRIANGLES, 2));
   draw_engine_flush(de);
   submit(de, verts, NULL, GE_PRIM_TRIANGLES, 8);
   draw_engine_flush(de);
   CHECK(last_vertices == 6);

   /* As the last one */
   submit(de, verts, NULL, GE_PRIM_KEEP_PREVIOUS, 3);
   draw_engine_flush(de);
   CHECK(last_vertices == 3 && last_prim == GE_PRIM_TRIANGLES);
}

static void test_extend(draw_engine_t *de, const in_vertex_t *verts)
{
   u32 list[4];
   int bytes = 0;

   list[0] = ((u32)GE_CMD_PRIM << 24) | (GE_PRIM_TRIANGLE_STRIP << 16) | 5;
   list[1] = ((u32)GE_CMD_PRIM << 24) | (GE_PRIM_TRIANGLES << 16) | 3;
   list[2] = ((u32)GE_CMD_PRIM << 24) | (GE_PRIM_LINES << 16) | 2;
   list[3] = 0;
   submit(de, verts, NULL, GE_PRIM_TRIANGLES, 6);
   CHECK(draw_engine_extend(de, list, list + 4, de->decoder, true, &bytes, true, 0) == 2);
   CHECK(bytes == 8 * (int)sizeof(in_vertex_t) && de->numDrawVerts == 1 && de->numDrawInds == 3);
   draw_engine_flush(de);
   CHECK(last_vertices == 14 && last_indices == 6 + 9 + 3);
}

static void test_limits(draw_engine_t *de, const in_vertex_t *verts)
{
   static const u16 sparse[3] = { 0, 40000, 1 };
   int i;

   flushes = 0;
   for (i = 0; i < MAX_DEFERRED_DRAW_VERTS * 2; i++)
      submit(de, verts + i * 3, NULL, GE_PRIM_TRIANGLES, 3);
   draw_engine_flush(de);
   CHECK(flushes == 2);
   flushes = 0;
   for (i = 0; i < 3; i++)
      submit(de, verts, NULL, GE_PRIM_TRIANGLES, 30000);
   draw_engine_flush(de);
   CHECK(flushes == 2);

   /* Few indices of vertices that are far from each other: two of these are too many to decode. */
   flushes = 0;
   submit(de, verts, sparse, GE_PRIM_TRIANGLES, 3);
   submit(de, verts + 1, sparse, GE_PRIM_TRIANGLES, 3);
   draw_engine_flush(de);
   CHECK(flushes == 2 && last_vertices == 40001);

   /* More points than can be made quads of in one flush go in parts, and all of them do. */
   flushes = 0;
   total_indices = 0;
   submit(de, verts, NULL, GE_PRIM_POINTS, 40000);
   draw_engine_flush(de);
   CHECK(flushes == 3 && total_indices == 40000);
   /* Parts of a strip share a vertex, so no line is lost. */
   flushes = 0;
   total_indices = 0;
   submit(de, verts, NULL, GE_PRIM_LINE_STRIP, 40000);
   draw_engine_flush(de);
   CHECK(flushes == 3 && total_indices == 39999 * 2);
}

static void test_decoders(draw_engine_t *de)
{
   static VertexDecoder *decoders[512];
   int i, j, same = 0;

   for (i = 0; i < 512; i++)
      decoders[i] = draw_engine_decoder(de, GetVertTypeID((i & 7) | ((i >> 3 & 7) << 2 & GE_VTYPE_COL_MASK) | GE_VTYPE_POS_FLOAT | (i >> 6) << 18, i & 1));
   for (i = 0; i < 512; i++)
      for (j = 0; j < i; j++)
         if (decoders[i] == decoders[j])
         {
            same++;
            CHECK(decoders[i]->fmt_ == decoders[j]->fmt_);
         }
         else
            CHECK(decoders[i]->fmt_ != decoders[j]->fmt_);
   CHECK(same > 0);
   for (i = 0; i < 512; i++)
      CHECK(draw_engine_decoder(de, decoders[i]->fmt_) == decoders[i]);
}

static void test_imm(draw_engine_t *de)
{
   TransformedVertex verts[2];

   memset(verts, 0, sizeof(verts));
   verts[1].pos[0] = 480.0f;
   verts[1].pos[1] = 272.0f;
   verts[1].color0_32 = 0x12345678;
   flushes = 0;
   gstate.vertType = 0;
   draw_engine_submit_imm(de, GE_PRIM_RECTANGLES, verts, 2, 0, false);
   CHECK(flushes == 1 && last_vertices == 2 && !gstate_is_mode_through());
}

int main(void)
{
   static const draw_engine_ops_t ops = { flush };
   static draw_engine_t engine;
   in_vertex_t *verts = (in_vertex_t *)calloc(VERTEX_BUFFER_MAX * 2, sizeof(in_vertex_t));

   own = (u16 *)malloc(DECODED_INDEX_BUFFER_SIZE);
   gstate.fbptr = 0x100000;
   gstate.shademodel = 1;
   engine.ops = &ops;
   draw_engine_init(&engine);
   draw_engine_config_changed(&engine);
   test_collect(&engine, verts);
   test_extend(&engine, verts);
   test_limits(&engine, verts);
   test_imm(&engine);
   test_decoders(&engine);
   draw_engine_config_changed(&engine);
   CHECK(!engine.decoder);
   test_decoders(&engine);
   draw_engine_free(&engine);
   free(verts);
   free(own);
   printf("drawenginetest: %s\n", failures ? "FAIL" : "ok");
   return failures != 0;
}
