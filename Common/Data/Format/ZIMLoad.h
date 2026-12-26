#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"

/* The core's own image format, with all of its mip levels: "ZIMG", the width, height and flags in 32 bits each, and the
 * data, compressed or not. */

enum
{
	ZIM_RGBA8888 = 0,          /* Assumed format if no other format is set */
	ZIM_RGBA4444 = 1,          /* GL_UNSIGNED_SHORT_4_4_4_4 */
	ZIM_RGB565 = 2,            /* GL_UNSIGNED_SHORT_5_6_5 */
	ZIM_FORMAT_MASK = 15,
	ZIM_HAS_MIPS = 16,         /* A full mip chain, in sequence. Always half sized. */
	ZIM_ZLIB_COMPRESSED = 256,
	ZIM_ZSTD_COMPRESSED = 4096
};

/* 4096x4096 at most */
#define ZIM_MAX_MIP_LEVELS 12

#ifdef __cplusplus
extern "C" {
#endif

/* Returns the number of levels, 0 if it can't be read. width, height and image have ZIM_MAX_MIP_LEVELS entries, of which
 * those of the levels are written. All of the levels are in image[0], which is to be freed. */
int LoadZIMPtr(const u8 *zim, size_t size, int *width, int *height, int *flags, u8 **image);
/* The same for one of the core's own files */
int LoadZIM(const char *name, int *width, int *height, int *flags, u8 **image);

#ifdef __cplusplus
}
#endif
