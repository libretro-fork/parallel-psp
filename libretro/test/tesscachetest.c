/* The tessellation cache hands back exactly what tessellating would give: Bezier and spline
 * patches drawn over several frames, through an engine that caches and one that can't (it doesn't
 * flush per curve), with every input the tessellation reads changed in turn - a control point,
 * the index buffer, the division, the primitive, the facing, lighting - and control points that
 * change every frame, which must stop the lookups after a while. */
#include <stdio.h>
#include <string.h>

#include "Common/CPUDetect.h"
#include "Core/Config.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/SplineCommon.h"
#include "GPU/Common/TransformCommon.h"
#include "GPU/GPU.h"
#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"
#include "testutil.h"

#define VTYPE (GE_VTYPE_TC_FLOAT | GE_VTYPE_COL_8888 | GE_VTYPE_POS_FLOAT)
#define MOST_POINTS 32
#define MOST_VARIANTS 12

/* An engine that keeps what it was given to draw last */
typedef struct capture_engine
{
   draw_engine_t engine;
   u16 *inds;
   SimpleVertex *verts;
   int num_inds, num_verts;
} capture_engine_t;

typedef struct in_vertex
{
   float u, v;
   u32 color;
   float x, y, z;
} in_vertex_t;

typedef struct test_curve
{
   bool spline, facing, lighting, indexed;
   int points_u, points_v, tess_u, tess_v, type_u, type_v;
   GEPatchPrimType prim;
   int num_points;
   in_vertex_t points[MOST_POINTS];
   u8 indices[MOST_POINTS];
} test_curve_t;

static capture_engine_t cached, plain;
static int failures;

static void forget(capture_engine_t *e)
{
   free(e->inds);
   free(e->verts);
   e->inds = NULL;
   e->verts = NULL;
   e->num_inds = e->num_verts = 0;
}

static void capture_flush(draw_engine_t *de) { (void)de; }

static void capture_submit(draw_engine_t *de, const void *verts, const void *inds, GEPrimitiveType prim, int count, u32 vtype, int *bytes_read)
{
   capture_engine_t *e = (capture_engine_t *)de;
   int i;

   (void)prim;
   (void)vtype;
   forget(e);
   e->num_inds = count;
   e->inds = (u16 *)test_alloc(count * sizeof(u16));
   memcpy(e->inds, inds, count * sizeof(u16));
   for (i = 0; i < count; i++)
      if (e->inds[i] >= e->num_verts)
         e->num_verts = e->inds[i] + 1;
   e->verts = (SimpleVertex *)test_alloc(e->num_verts * sizeof(SimpleVertex));
   memcpy(e->verts, verts, e->num_verts * sizeof(SimpleVertex));
   *bytes_read = 0;
}

static const draw_engine_ops_t capture_ops = { capture_flush, capture_submit };

static test_curve_t make_curve(bool spline, int pu, int pv, float seed)
{
   test_curve_t c;
   int u, v;

   memset(&c, 0, sizeof(c));
   c.spline = spline;
   c.points_u = pu;
   c.points_v = pv;
   c.tess_u = 6;
   c.tess_v = 5;
   c.type_v = 3;
   c.prim = GE_PATCHPRIM_TRIANGLES;
   for (v = 0; v < pv; v++)
      for (u = 0; u < pu; u++)
      {
         in_vertex_t *p = &c.points[c.num_points++];

         p->u = u * 0.25f;
         p->v = v * 0.25f;
         p->color = 0xFF000000u | (u * 40) << 16 | (v * 50) << 8 | (u ^ v) * 30;
         p->x = u * 10.0f + seed;
         p->y = v * 7.0f - seed * 0.5f;
         p->z = (float)((u * 3 + v * 5) % 7) + seed * 0.25f;
      }
   return c;
}

static void draw_curve(capture_engine_t *e, const test_curve_t *c)
{
   /* The decoder loads positions sixteen bytes at a time, as guest memory always allows. */
   const size_t size = c->num_points * sizeof(in_vertex_t);
   u8 *mem = (u8 *)test_alloc(size + 64);
   int bytes_read = 0;
   curve_t s;

   gstate.lightingEnable = ((u32)GE_CMD_LIGHTINGENABLE << 24) | (c->lighting ? 1 : 0);
   forget(e);
   memcpy(mem, c->points, size);
   memset(&s, 0, sizeof(s));
   s.spline = c->spline;
   s.tess_u = c->tess_u;
   s.tess_v = c->tess_v;
   s.type_u = c->spline ? c->type_u : 0;
   s.type_v = c->spline ? c->type_v : 0;
   s.num_points_u = c->points_u;
   s.num_points_v = c->points_v;
   s.num_patches_u = c->spline ? c->points_u - 3 : (c->points_u - 1) / 3;
   s.num_patches_v = c->spline ? c->points_v - 3 : (c->points_v - 1) / 3;
   s.prim = c->prim;
   s.patch_facing = c->facing;
   draw_engine_submit_curve(&e->engine, mem, c->indexed ? c->indices : NULL, &s,
         VTYPE | (c->indexed ? GE_VTYPE_IDX_8BIT : 0), &bytes_read);
   free(mem);
}

/* Draws the curve on both engines, checks they agree, and returns how many draws were cached. */
static int check(const test_curve_t *c, const char *what)
{
   const int before = gpuStats.perFrame.numCachedCurves;
   int hits;

   draw_curve(&cached, c);
   hits = gpuStats.perFrame.numCachedCurves - before;
   draw_curve(&plain, c);
   if (plain.num_inds == 0 || cached.num_inds != plain.num_inds || cached.num_verts != plain.num_verts ||
         memcmp(cached.inds, plain.inds, plain.num_inds * sizeof(u16)) ||
         memcmp(cached.verts, plain.verts, plain.num_verts * sizeof(SimpleVertex)))
      if (failures++ < 8)
         printf("FAIL %s (frame %d): %d/%d indices, %d/%d vertices\n", what, gpuStats.totals.numFlips,
               cached.num_inds, plain.num_inds, cached.num_verts, plain.num_verts);
   return hits;
}

static void next_frame(void) { gpuStats.totals.numFlips++; }

/* The curve with one input changed at a time */
static int make_variants(const test_curve_t *from, test_curve_t *to)
{
   int n, i;

   for (n = 0; n < MOST_VARIANTS; n++)
      to[n] = *from;
   n = 0;
   to[n++].points[5].z += 0.001f;
   to[n++].points[0].u += 0.5f;
   to[n++].points[3].color ^= 0x00010000;
   to[n++].tess_u++;
   to[n++].tess_v = 2;
   to[n++].prim = GE_PATCHPRIM_LINES;
   to[n++].facing = true;
   to[n++].lighting = true;
   /* Facing only flips normals, which only lighting asks for. */
   to[n].lighting = true;
   to[n++].facing = true;
   if (from->spline)
      to[n++].type_u = 1;
   /* The same points through an index buffer, the first two swapped. */
   to[n].indexed = true;
   for (i = 0; i < from->num_points; i++)
      to[n].indices[i] = (u8)(i < 2 ? 1 - i : i);
   to[n].points[0] = from->points[1];
   to[n++].points[1] = from->points[0];
   return n;
}

int main(void)
{
   static const char *names[] = { "bezier 4x4", "bezier 7x4", "spline 5x6" };
   static test_curve_t curves[3], variants[MOST_VARIANTS], moving;
   int early_hits = 0, still_hits = 0, frame, n, i, count;

   cpu_info_detect();
   g_Config.iSplineBezierQuality = 2;
   g_Config.bVertexDecoderJit = false;
   memset(&gpuStats, 0, sizeof(gpuStats));
   gstate.vertType = 0;
   cached.engine.ops = plain.engine.ops = &capture_ops;
   draw_engine_init(&cached.engine);
   draw_engine_init(&plain.engine);
   plain.engine.flushOnParams = false;
   curves[0] = make_curve(false, 4, 4, 0.0f);
   curves[1] = make_curve(false, 7, 4, 1.0f);
   curves[2] = make_curve(true, 5, 6, 2.0f);

   /* Each case: nothing cached in the first two frames, every draw cached after. */
   for (n = 0; n < 3; n++)
   {
      int hits = 0;

      for (frame = 0; frame < 4; frame++)
      {
         hits += check(&curves[n], names[n]);
         next_frame();
      }
      if (hits != 2)
      {
         printf("FAIL %s: %d of the four draws cached, want the last two\n", names[n], hits);
         failures++;
      }
   }

   /* Change one input at a time: what's drawn must follow it, never an entry for the old curve. */
   for (n = 0; n < 3; n++)
   {
      count = make_variants(&curves[n], variants);
      for (frame = 0; frame < 4; frame++)
      {
         for (i = 0; i < count; i++)
            check(&variants[i], names[n]);
         check(&curves[n], names[n]);
         next_frame();
      }
   }

   /* Control points that move every frame are never found, and after a while not looked for. */
   moving = make_curve(false, 4, 4, 0.0f);
   for (frame = 0; frame < 300; frame++)
   {
      moving.points[6].y = frame * 0.125f;
      for (i = 0; i < 20; i++)
      {
         moving.points[9].x = i * 0.5f;
         if (check(&moving, "moving") != 0)
         {
            printf("FAIL moving: a draw with new control points was cached\n");
            failures++;
         }
      }
      next_frame();
   }
   /* The cache now stands aside, so even a still curve isn't kept at first - until it tries again. */
   for (frame = 0; frame < 300; frame++)
   {
      const int hits = check(&curves[0], "still");

      if (frame < 8)
         early_hits += hits;
      still_hits += hits;
      next_frame();
   }
   if (early_hits != 0)
   {
      printf("FAIL moving: still looking curves up right after a long run of misses\n");
      failures++;
   }
   if (still_hits == 0)
   {
      printf("FAIL still: never cached once the moving curves stopped\n");
      failures++;
   }

   draw_engine_free(&cached.engine);
   draw_engine_free(&plain.engine);
   forget(&cached);
   forget(&plain);
   if (failures)
   {
      printf("tesscachetest: %d failed\n", failures);
      return 1;
   }
   printf("tesscachetest: cached curves match tessellation, inputs that change miss, moving curves bypass\n");
   return 0;
}
