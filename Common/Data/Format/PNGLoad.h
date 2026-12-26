#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"

/* Larger ones aren't decoded. */
#define PNG_MAX_SIZE 8192

/* What a PNG file begins with: the IHDR chunk has to be the first one. Not for Apple's own kind (CgBI). */
typedef struct
{
	u32 magic;
	u32 ignore0;
	u32 ignore1;
	u32 ihdr_tag;
	u32 be_width;              /* big endian */
	u32 be_height;
	u8 bit_depth;              /* per channel, can be 1, 2, 4, 8, 16 */
	u8 color_type;             /* 0 = grayscale, 2 = rgb, 3 = palette index, 4 = gray+alpha, 6 = rgba */
} png_header_t;

#ifdef __cplusplus
extern "C" {
#endif

/* False if it is none, or too large. */
bool png_header_size(const png_header_t *header, int *width, int *height);

/* To RGBA, in memory to be freed. False if the file is damaged, or larger than the limits. */
bool pngLoadPtr(const u8 *file, size_t size, int *width, int *height, u8 **pixels, int max_width, int max_height);
/* The whole file, to be freed, or NULL. Pixels are RGBA with 4 bytes each, or RGB with 3. */
u8 *pngEncode(const void *pixels, int width, int height, int bytes_per_pixel, size_t *size);
bool pngSave(const char *path, const void *pixels, int width, int height, int bytes_per_pixel);

#ifdef __cplusplus
}
#endif
