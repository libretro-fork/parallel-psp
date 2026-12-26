#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <encodings/rzstd.h>
#include <retro_miscellaneous.h>

#include "Common/Data/Encoding/Inflate.h"
#include "Common/Data/Format/ZIMLoad.h"
#include "Common/File/VFS/AssetC.h"
#include "Common/LogC.h"

#define HEADER 16

/* Fills in the levels' sizes and returns how many there are, 0 if they are no good. */
static int read_levels(const u8 *zim, int *width, int *height, int *flags, size_t *sizes, size_t *total)
{
	int levels = 1;
	int bytes_per_pixel, smaller, i;

	memcpy(width, zim + 4, 4);
	memcpy(height, zim + 8, 4);
	memcpy(flags, zim + 12, 4);
	if (*width <= 0 || *height <= 0)
		return 0;
	switch (*flags & ZIM_FORMAT_MASK)
	{
		case ZIM_RGBA8888:
			bytes_per_pixel = 4;
			break;
		case ZIM_RGBA4444:
		case ZIM_RGB565:
			bytes_per_pixel = 2;
			break;
		default:
			return 0;
	}
	if (*flags & ZIM_HAS_MIPS)
	{
		for (smaller = MIN(*width, *height); smaller > 1; smaller >>= 1)
			levels++;
	}
	if (levels > ZIM_MAX_MIP_LEVELS)
		return 0;

	*total = 0;
	for (i = 0; i < levels; i++)
	{
		if (i > 0)
		{
			width[i]  = width[i - 1] / 2;
			height[i] = height[i - 1] / 2;
		}
		if ((size_t)width[i] > (size_t)LONG_MAX / 8 / height[i])
			return 0;
		sizes[i] = (size_t)width[i] * height[i] * bytes_per_pixel;
		*total  += sizes[i];
	}
	return *total <= LONG_MAX ? levels : 0;
}

int LoadZIMPtr(const u8 *zim, size_t size, int *width, int *height, int *flags, u8 **image)
{
	size_t sizes[ZIM_MAX_MIP_LEVELS];
	size_t total   = 0;
	size_t written = 0;
	bool ok;
	int levels, i;

	image[0] = NULL;
	if (size < HEADER || memcmp(zim, "ZIMG", 4) != 0)
	{
		ERROR_LOG(LOG_IO, "Not a ZIM file");
		return 0;
	}
	levels = read_levels(zim, width, height, flags, sizes, &total);
	if (!levels)
	{
		ERROR_LOG(LOG_IO, "A ZIM image that can't be: %i x %i, flags %x", *width, *height, *flags);
		return 0;
	}
	zim  += HEADER;
	size -= HEADER;
	image[0] = (u8 *)malloc(total);
	if (!image[0])
		return 0;
	for (i = 1; i < levels; i++)
		image[i] = image[i - 1] + sizes[i - 1];

	if (*flags & ZIM_ZLIB_COMPRESSED)
		ok = InflateBuffer(15, zim, size, image[0], total, NULL) == (int64_t)total;
	else if (*flags & ZIM_ZSTD_COMPRESSED)
		ok = rzstd_decode(image[0], total, zim, size, &written) == RZSTD_PROCESS_END && written == total;
	else
	{
		ok = size == total;
		if (ok)
			memcpy(image[0], zim, size);
	}
	if (!ok)
	{
		ERROR_LOG(LOG_IO, "The data of a ZIM image is damaged");
		free(image[0]);
		image[0] = NULL;
		return 0;
	}
	return levels;
}

int LoadZIM(const char *name, int *width, int *height, int *flags, u8 **image)
{
	size_t size;
	u8 *file = asset_read(name, &size);
	int levels;

	if (!file)
	{
		ERROR_LOG(LOG_IO, "Couldn't read %s", name);
		return 0;
	}
	levels = LoadZIMPtr(file, size, width, height, flags, image);
	asset_free(file);
	return levels;
}
