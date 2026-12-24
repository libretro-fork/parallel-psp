/****************************************************************************
 * This file is part of the HqMAME project. It is distributed under         *
 * GNU General Public License: http://www.gnu.org/licenses/gpl.html         *
 * Copyright (C) Zenju (zenju AT gmx DOT de) - All Rights Reserved          *
 *                                                                          *
 * Additionally and as a special exception, the author gives permission     *
 * to link the code of this program with the MAME library (or with modified *
 * versions of MAME that use the same license as MAME), and distribute      *
 * linked combinations including the two. You must obey the GNU General     *
 * Public License in all respects for all of the code used other than MAME. *
 * If you modify this file, you may extend this exception to your version   *
 * of the file, but you are not obligated to do so. If you do not wish to   *
 * do so, delete this exception statement from your version.                *
 ****************************************************************************/

/* C89 version of xBRZ 1.x. The pictures are the original's, bit for bit.
 * Its 64 MB table of color distances is gone: a distance is computed, and one
 * that the next pixel needs again is kept. */

#include <math.h>
#include <stddef.h>
#include <string.h>

#include <retro_inline.h>

#include "xbrz.h"

#define XBRZ_EQUAL_TOLERANCE    30.0
#define XBRZ_DOMINANT_THRESHOLD 3.6
#define XBRZ_STEEP_THRESHOLD    2.2

/* ITU-R BT.2020 */
#define K_B     0.0593
#define K_R     0.2627
#define K_G     (1 - K_B - K_R)
#define SCALE_B (0.5 / (1 - K_B))
#define SCALE_R (0.5 / (1 - K_R))

enum { BLEND_NONE = 0, BLEND_NORMAL, BLEND_DOMINANT };

enum
{
   XBRZ_SHALLOW = 0,
   XBRZ_STEEP,
   XBRZ_BOTH,
   XBRZ_DIAGONAL,
   XBRZ_CORNER
};

#define PIX_R(p) ((int)((p) & 0xff))
#define PIX_G(p) ((int)(((p) >> 8) & 0xff))
#define PIX_B(p) ((int)(((p) >> 16) & 0xff))
#define PIX_A(p) ((int)((p) >> 24))

/* The original halves each difference to index its table, and stores floats. */
#define DIFF_STEP(a, b) ((((a) - (b) + 255) / 2) * 2 - 255)

static double pix_dist(uint32_t p, uint32_t q)
{
   const int    r  = DIFF_STEP(PIX_R(p), PIX_R(q));
   const int    g  = DIFF_STEP(PIX_G(p), PIX_G(q));
   const int    b  = DIFF_STEP(PIX_B(p), PIX_B(q));
   const double y  = K_R * r + K_G * g + K_B * b;
   const double cb = SCALE_B * (b - y);
   const double cr = SCALE_R * (r - y);
   const double d  = (double)(float)sqrt(y * y + cb * cb + cr * cr);
   const double pa = PIX_A(p) / 255.0;
   const double qa = PIX_A(q) / 255.0;

   if (pa < qa)
      return pa * d + 255 * (qa - pa);
   return qa * d + 255 * (pa - qa);
}

#define PIX_EQ(p, q) (pix_dist(p, q) < XBRZ_EQUAL_TOLERANCE)

/* The color between two colors that each have an alpha, m / n of the front. */
static INLINE uint32_t pix_gradient(uint32_t front, uint32_t back,
      unsigned m, unsigned n)
{
   const unsigned wf = (unsigned)PIX_A(front) * m;
   const unsigned wb = (unsigned)PIX_A(back) * (n - m);
   const unsigned w  = wf + wb;

   if (!w)
      return 0;
   return ((uint32_t)(w / n) << 24)
      | ((uint32_t)((PIX_B(front) * wf + PIX_B(back) * wb) / w) << 16)
      | ((uint32_t)((PIX_G(front) * wf + PIX_G(back) * wb) / w) << 8)
      |  (uint32_t)((PIX_R(front) * wf + PIX_R(back) * wb) / w);
}

/* A pixel's block is reached through the address of its row 0, column 0 and
 * the steps to the next row and column, all as the rotation has them. */
#define REF(i, j)        (o[(i) * di + (j) * dj])
#define GRAD(i, j, m, n) (REF(i, j) = pix_gradient(col, REF(i, j), m, n))
#define FULL(i, j)       (REF(i, j) = col)

static void blend2(uint32_t *o, ptrdiff_t di, ptrdiff_t dj, uint32_t col, int shape)
{
   switch (shape)
   {
      case XBRZ_SHALLOW:
         GRAD(1, 0, 1, 4);
         GRAD(1, 1, 3, 4);
         break;
      case XBRZ_STEEP:
         GRAD(0, 1, 1, 4);
         GRAD(1, 1, 3, 4);
         break;
      case XBRZ_BOTH:
         GRAD(1, 0, 1, 4);
         GRAD(0, 1, 1, 4);
         GRAD(1, 1, 5, 6);
         break;
      case XBRZ_DIAGONAL:
         GRAD(1, 1, 1, 2);
         break;
      case XBRZ_CORNER:
         GRAD(1, 1, 21, 100);
         break;
   }
}

static void blend3(uint32_t *o, ptrdiff_t di, ptrdiff_t dj, uint32_t col, int shape)
{
   switch (shape)
   {
      case XBRZ_SHALLOW:
         GRAD(2, 0, 1, 4);
         GRAD(1, 2, 1, 4);
         GRAD(2, 1, 3, 4);
         FULL(2, 2);
         break;
      case XBRZ_STEEP:
         GRAD(0, 2, 1, 4);
         GRAD(2, 1, 1, 4);
         GRAD(1, 2, 3, 4);
         FULL(2, 2);
         break;
      case XBRZ_BOTH:
         GRAD(2, 0, 1, 4);
         GRAD(0, 2, 1, 4);
         GRAD(2, 1, 3, 4);
         GRAD(1, 2, 3, 4);
         FULL(2, 2);
         break;
      case XBRZ_DIAGONAL:
         GRAD(1, 2, 1, 8);
         GRAD(2, 1, 1, 8);
         GRAD(2, 2, 7, 8);
         break;
      case XBRZ_CORNER:
         GRAD(2, 2, 45, 100);
         break;
   }
}

static void blend4(uint32_t *o, ptrdiff_t di, ptrdiff_t dj, uint32_t col, int shape)
{
   switch (shape)
   {
      case XBRZ_SHALLOW:
         GRAD(3, 0, 1, 4);
         GRAD(2, 2, 1, 4);
         GRAD(3, 1, 3, 4);
         GRAD(2, 3, 3, 4);
         FULL(3, 2);
         FULL(3, 3);
         break;
      case XBRZ_STEEP:
         GRAD(0, 3, 1, 4);
         GRAD(2, 2, 1, 4);
         GRAD(1, 3, 3, 4);
         GRAD(3, 2, 3, 4);
         FULL(2, 3);
         FULL(3, 3);
         break;
      case XBRZ_BOTH:
         GRAD(3, 1, 3, 4);
         GRAD(1, 3, 3, 4);
         GRAD(3, 0, 1, 4);
         GRAD(0, 3, 1, 4);
         GRAD(2, 2, 1, 3);
         FULL(3, 3);
         FULL(3, 2);
         FULL(2, 3);
         break;
      case XBRZ_DIAGONAL:
         GRAD(3, 2, 1, 2);
         GRAD(2, 3, 1, 2);
         FULL(3, 3);
         break;
      case XBRZ_CORNER:
         GRAD(3, 3, 68, 100);
         GRAD(3, 2, 9, 100);
         GRAD(2, 3, 9, 100);
         break;
   }
}

static void blend5(uint32_t *o, ptrdiff_t di, ptrdiff_t dj, uint32_t col, int shape)
{
   switch (shape)
   {
      case XBRZ_SHALLOW:
         GRAD(4, 0, 1, 4);
         GRAD(3, 2, 1, 4);
         GRAD(2, 4, 1, 4);
         GRAD(4, 1, 3, 4);
         GRAD(3, 3, 3, 4);
         FULL(4, 2);
         FULL(4, 3);
         FULL(4, 4);
         FULL(3, 4);
         break;
      case XBRZ_STEEP:
         GRAD(0, 4, 1, 4);
         GRAD(2, 3, 1, 4);
         GRAD(4, 2, 1, 4);
         GRAD(1, 4, 3, 4);
         GRAD(3, 3, 3, 4);
         FULL(2, 4);
         FULL(3, 4);
         FULL(4, 4);
         FULL(4, 3);
         break;
      case XBRZ_BOTH:
         GRAD(0, 4, 1, 4);
         GRAD(2, 3, 1, 4);
         GRAD(1, 4, 3, 4);
         GRAD(4, 0, 1, 4);
         GRAD(3, 2, 1, 4);
         GRAD(4, 1, 3, 4);
         GRAD(3, 3, 2, 3);
         FULL(2, 4);
         FULL(3, 4);
         FULL(4, 4);
         FULL(4, 2);
         FULL(4, 3);
         break;
      case XBRZ_DIAGONAL:
         GRAD(4, 2, 1, 8);
         GRAD(3, 3, 1, 8);
         GRAD(2, 4, 1, 8);
         GRAD(4, 3, 7, 8);
         GRAD(3, 4, 7, 8);
         FULL(4, 4);
         break;
      case XBRZ_CORNER:
         GRAD(4, 4, 86, 100);
         GRAD(4, 3, 23, 100);
         GRAD(3, 4, 23, 100);
         break;
   }
}

static void blend6(uint32_t *o, ptrdiff_t di, ptrdiff_t dj, uint32_t col, int shape)
{
   switch (shape)
   {
      case XBRZ_SHALLOW:
         GRAD(5, 0, 1, 4);
         GRAD(4, 2, 1, 4);
         GRAD(3, 4, 1, 4);
         GRAD(5, 1, 3, 4);
         GRAD(4, 3, 3, 4);
         GRAD(3, 5, 3, 4);
         FULL(5, 2);
         FULL(5, 3);
         FULL(5, 4);
         FULL(5, 5);
         FULL(4, 4);
         FULL(4, 5);
         break;
      case XBRZ_STEEP:
         GRAD(0, 5, 1, 4);
         GRAD(2, 4, 1, 4);
         GRAD(4, 3, 1, 4);
         GRAD(1, 5, 3, 4);
         GRAD(3, 4, 3, 4);
         GRAD(5, 3, 3, 4);
         FULL(2, 5);
         FULL(3, 5);
         FULL(4, 5);
         FULL(5, 5);
         FULL(4, 4);
         FULL(5, 4);
         break;
      case XBRZ_BOTH:
         GRAD(0, 5, 1, 4);
         GRAD(2, 4, 1, 4);
         GRAD(1, 5, 3, 4);
         GRAD(3, 4, 3, 4);
         GRAD(5, 0, 1, 4);
         GRAD(4, 2, 1, 4);
         GRAD(5, 1, 3, 4);
         GRAD(4, 3, 3, 4);
         FULL(2, 5);
         FULL(3, 5);
         FULL(4, 5);
         FULL(5, 5);
         FULL(4, 4);
         FULL(5, 4);
         FULL(5, 2);
         FULL(5, 3);
         break;
      case XBRZ_DIAGONAL:
         GRAD(5, 3, 1, 2);
         GRAD(4, 4, 1, 2);
         GRAD(3, 5, 1, 2);
         FULL(4, 5);
         FULL(5, 5);
         FULL(5, 4);
         break;
      case XBRZ_CORNER:
         GRAD(5, 5, 97, 100);
         GRAD(4, 5, 42, 100);
         GRAD(5, 4, 42, 100);
         GRAD(5, 3, 6, 100);
         GRAD(3, 5, 6, 100);
         break;
   }
}
#undef REF
#undef GRAD
#undef FULL

typedef void (*xbrz_blend_t)(uint32_t *o, ptrdiff_t di, ptrdiff_t dj,
      uint32_t col, int shape);

static const xbrz_blend_t xbrz_blends[5] = {
   blend2, blend3, blend4, blend5, blend6
};

/* Distances along the diagonals of the square whose top left is (x, y):
 * from bottom left to top right, and from top left to bottom right. Each of
 * three rows of squares keeps the last ones, for the next pixel to use. */
typedef struct
{
   const uint32_t *top;
   const uint32_t *bottom;
   double          up[4];
   double          down[4];
   int             up_x[4];
   int             down_x[4];
} xbrz_squares_t;

static void squares_init(xbrz_squares_t *s, const uint32_t *top,
      const uint32_t *bottom)
{
   int i;
   s->top    = top;
   s->bottom = bottom;
   for (i = 0; i < 4; i++)
      s->up_x[i] = s->down_x[i] = -2;
}

#define CLAMP_X(x, last) ((x) < 0 ? 0 : (x) > (last) ? (last) : (x))

static INLINE double squares_up(xbrz_squares_t *s, int x, int last)
{
   const int slot = x & 3;
   if (s->up_x[slot] != x)
   {
      s->up_x[slot] = x;
      s->up[slot]   = pix_dist(s->bottom[CLAMP_X(x, last)],
            s->top[CLAMP_X(x + 1, last)]);
   }
   return s->up[slot];
}

static INLINE double squares_down(xbrz_squares_t *s, int x, int last)
{
   const int slot = x & 3;
   if (s->down_x[slot] != x)
   {
      s->down_x[slot] = x;
      s->down[slot]   = pix_dist(s->top[CLAMP_X(x, last)],
            s->bottom[CLAMP_X(x + 1, last)]);
   }
   return s->down[slot];
}

/* How each corner around the middle of the square at x is to be blended, two
 * bits each: top left (F), top right (G), bottom left (J), bottom right (K). */
#define CORNER_F(c) ((c) & 3)
#define CORNER_G(c) (((c) >> 2) & 3)
#define CORNER_J(c) (((c) >> 4) & 3)
#define CORNER_K(c) (((c) >> 6) & 3)

static unsigned corners(xbrz_squares_t sq[3], int x, int last)
{
   const int      x1 = CLAMP_X(x + 1, last);
   const uint32_t f  = sq[1].top[x];
   const uint32_t g  = sq[1].top[x1];
   const uint32_t j  = sq[1].bottom[x];
   const uint32_t k  = sq[1].bottom[x1];
   unsigned       r  = 0;
   double         jg, fk;

   if ((f == g && j == k) || (f == j && g == k))
      return 0;

   jg = squares_up(&sq[1], x - 1, last) + squares_up(&sq[0], x, last)
      + squares_up(&sq[2], x, last) + squares_up(&sq[1], x + 1, last)
      + 4 * squares_up(&sq[1], x, last);
   fk = squares_down(&sq[1], x - 1, last) + squares_down(&sq[2], x, last)
      + squares_down(&sq[0], x, last) + squares_down(&sq[1], x + 1, last)
      + 4 * squares_down(&sq[1], x, last);

   if (jg < fk)
   {
      const unsigned blend = XBRZ_DOMINANT_THRESHOLD * jg < fk
         ? BLEND_DOMINANT : BLEND_NORMAL;
      if (f != g && f != j)
         r |= blend;
      if (k != j && k != g)
         r |= blend << 6;
   }
   else if (fk < jg)
   {
      const unsigned blend = XBRZ_DOMINANT_THRESHOLD * fk < jg
         ? BLEND_DOMINANT : BLEND_NORMAL;
      if (j != f && j != k)
         r |= blend << 4;
      if (g != f && g != k)
         r |= blend << 2;
   }
   return r;
}

/* Blends the bottom right corner of a pixel turned by a quarter `turn` times.
 * near8 has its neighbours clockwise from the top left, twice. */
static void blend_corner(uint32_t e, const uint32_t *near8, unsigned blend,
      uint32_t *o, ptrdiff_t di, ptrdiff_t dj, xbrz_blend_t draw)
{
   /* a b c
    * d e f
    * g h i  */
   const uint32_t b     = near8[1];
   const uint32_t c     = near8[2];
   const uint32_t f     = near8[3];
   const uint32_t i     = near8[4];
   const uint32_t h     = near8[5];
   const uint32_t g     = near8[6];
   const uint32_t d     = near8[7];
   const unsigned own   = (blend >> 4) & 3;
   const uint32_t col   = pix_dist(e, f) <= pix_dist(e, h) ? f : h;
   int            shape = XBRZ_CORNER;
   int            line  = 1;

   if (own < BLEND_DOMINANT)
   {
      /* No second blending in an adjacent rotation: insular pixels, eyes. */
      if (((blend >> 2) & 3) != BLEND_NONE && !PIX_EQ(e, g))
         line = 0;
      else if (((blend >> 6) & 3) != BLEND_NONE && !PIX_EQ(e, c))
         line = 0;
      /* L shapes have their corner blended only. */
      else if (!PIX_EQ(e, i) && PIX_EQ(g, h) && PIX_EQ(h, i)
            && PIX_EQ(i, f) && PIX_EQ(f, c))
         line = 0;
   }

   if (line)
   {
      const double fg      = pix_dist(f, g);
      const double hc      = pix_dist(h, c);
      const int    shallow = XBRZ_STEEP_THRESHOLD * fg <= hc
         && e != g && d != g;
      const int    steep   = XBRZ_STEEP_THRESHOLD * hc <= fg
         && e != c && b != c;

      if (shallow)
         shape = steep ? XBRZ_BOTH : XBRZ_SHALLOW;
      else
         shape = steep ? XBRZ_STEEP : XBRZ_DIAGONAL;
   }
   draw(o, di, dj, col, shape);
}

#define ROW(y) (src + (ptrdiff_t)width * CLAMP_X(y, height - 1))

void xbrz_scale(int factor, const uint32_t *src, uint32_t *trg,
      int width, int height, int y_first, int y_last)
{
   const int       last  = width - 1;
   const ptrdiff_t pitch = (ptrdiff_t)width * factor;
   xbrz_blend_t    draw;
   xbrz_squares_t  sq[3];
   uint8_t        *pre;
   int             x, y, i;

   if (y_first < 0)
      y_first = 0;
   if (y_last > height)
      y_last = height;
   if (y_first >= y_last || width <= 0 || factor < 2 || factor > 6)
      return;
   draw = xbrz_blends[factor - 2];

   /* What a row finds out about the corners of the next one stays in the last
    * bytes of these rows' own output, which are written last. */
   pre = (uint8_t*)(trg + pitch * factor * y_last) - width;
   memset(pre, 0, width);

   if (y_first > 0)
   {
      y = y_first - 1;
      for (i = 0; i < 3; i++)
         squares_init(&sq[i], ROW(y + i - 1), ROW(y + i));
      for (x = 0; x < width; x++)
      {
         const unsigned c = corners(sq, x, last);
         pre[x] |= CORNER_J(c) << 2;
         if (x < last)
            pre[x + 1] |= CORNER_K(c);
      }
   }

   for (y = y_first; y < y_last; y++)
   {
      const uint32_t *above = ROW(y - 1);
      const uint32_t *row   = ROW(y);
      const uint32_t *below = ROW(y + 1);
      uint32_t       *out   = trg + pitch * factor * y;
      unsigned        next  = 0;

      for (i = 0; i < 3; i++)
         squares_init(&sq[i], ROW(y + i - 1), ROW(y + i));

      for (x = 0; x < width; x++, out += factor)
      {
         const uint32_t e     = row[x];
         const unsigned c     = corners(sq, x, last);
         unsigned       blend = pre[x] | (CORNER_F(c) << 4);
         uint32_t      *line  = out;
         int            j;

         pre[x] = (uint8_t)(next | (CORNER_J(c) << 2));
         next   = CORNER_K(c);
         if (x < last)
            pre[x + 1] |= CORNER_G(c) << 6;

         /* After the corners: this may write over `pre`. */
         for (i = 0; i < factor; i++, line += pitch)
            for (j = 0; j < factor; j++)
               line[j] = e;

         if (blend)
         {
            const int       x0 = CLAMP_X(x - 1, last);
            const int       x1 = CLAMP_X(x + 1, last);
            const ptrdiff_t n  = factor - 1;
            uint32_t        around[16];

            around[0] = above[x0];
            around[1] = above[x];
            around[2] = above[x1];
            around[3] = row[x1];
            around[4] = below[x1];
            around[5] = below[x];
            around[6] = below[x0];
            around[7] = row[x0];
            memcpy(around + 8, around, 8 * sizeof(around[0]));

            if ((blend >> 4) & 3)
               blend_corner(e, around, blend, out, pitch, 1, draw);
            blend = ((blend << 2) | (blend >> 6)) & 0xff;
            if ((blend >> 4) & 3)
               blend_corner(e, around + 6, blend, out + n * pitch,
                     1, -pitch, draw);
            blend = ((blend << 2) | (blend >> 6)) & 0xff;
            if ((blend >> 4) & 3)
               blend_corner(e, around + 4, blend, out + n * pitch + n,
                     -pitch, -1, draw);
            blend = ((blend << 2) | (blend >> 6)) & 0xff;
            if ((blend >> 4) & 3)
               blend_corner(e, around + 2, blend, out + n, -1, pitch, draw);
         }
      }
   }
}
