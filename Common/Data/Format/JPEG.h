#pragma once

/* JPEG through libretro-common's rjpeg (formats/rjpeg.h, formats/rjpeg_encode.h), for
 * pictures held as RGB, three bytes a pixel. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The picture a JPEG holds, from malloc(): the caller free()s it. NULL for data rjpeg
 * does not decode. A grey picture comes out as RGB too. */
uint8_t *JpegDecodeRGB(const uint8_t *data, size_t size, int *width, int *height);

/* The most bytes JpegEncodeRGB() writes for a picture of this size. */
size_t JpegEncodeBound(int width, int height);

/* A baseline JPEG of the picture, its chroma halved both ways, at quality 1 to 100.
 * Returns the bytes written, 0 when capacity is too small. */
size_t JpegEncodeRGB(uint8_t *dest, size_t capacity, const uint8_t *rgb, int width, int height, int quality);

#ifdef __cplusplus
}
#endif
