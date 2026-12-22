/* Pixels a test host expects in the frame it showed last, for content whose
 * picture is known: "x,y,rrggbb;x,y,rrggbb;..." with y counted from the top.
 * libretro/test/data holds such content and its list. C89. */
#ifndef LIBRETRO_TEST_EXPECT_H
#define LIBRETRO_TEST_EXPECT_H

#include <stdio.h>
#include <stdlib.h>

/* How many of the pixels listed are not what the frame has, each named on
 * stderr when verbose; -1 when the list reaches outside the frame. The frame
 * is four bytes a pixel, pitch bytes a row, blue first when bgr, the bottom
 * row first when bottom_up. A channel may be off by 2. */
static int expect_pixels(const char *list, const unsigned char *frame, unsigned width, unsigned height,
      size_t pitch, int bgr, int bottom_up, int verbose)
{
   int wrong = 0;
   while (list && *list)
   {
      char *end;
      unsigned long x, y, rgb;
      const unsigned char *p;
      unsigned got[3], want[3];
      int i, off = 0;
      x = strtoul(list, &end, 10);
      if (*end != ',')
         break;
      y = strtoul(end + 1, &end, 10);
      if (*end != ',')
         break;
      rgb = strtoul(end + 1, &end, 16);
      list = *end == ';' ? end + 1 : end;
      if (x >= width || y >= height)
         return -1;
      p = frame + (size_t)(bottom_up ? height - 1 - y : y) * pitch + (size_t)x * 4;
      got[0] = p[bgr ? 2 : 0];
      got[1] = p[1];
      got[2] = p[bgr ? 0 : 2];
      want[0] = (unsigned)(rgb >> 16) & 0xFF;
      want[1] = (unsigned)(rgb >> 8) & 0xFF;
      want[2] = (unsigned)rgb & 0xFF;
      for (i = 0; i < 3; i++)
         if ((got[i] > want[i] ? got[i] - want[i] : want[i] - got[i]) > 2)
            off = 1;
      if (off)
      {
         wrong++;
         if (verbose)
            fprintf(stderr, "expected %02x%02x%02x at %lu,%lu, shown %02x%02x%02x\n",
                  want[0], want[1], want[2], x, y, got[0], got[1], got[2]);
      }
   }
   return wrong;
}

#endif
