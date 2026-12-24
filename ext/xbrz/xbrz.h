/* xBRZ: "Scale by rules", a pixel art scaler by Zenju, 2x to 6x, for ARGB
 * pixels. See xbrz.c for the license. */

#ifndef XBRZ_H
#define XBRZ_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Scales rows [y_first, y_last) of src into trg, which has factor * width by
 * factor * height pixels. Threads may each take rows of their own. Nothing
 * is allocated, and no table is built. */
void xbrz_scale(int factor, const uint32_t *src, uint32_t *trg,
      int width, int height, int y_first, int y_last);

#ifdef __cplusplus
}
#endif

#endif
