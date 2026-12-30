#include <retro_posix_source.h>

#include <string.h>

#include "Common/Data/Convert/ColorConv.h"
#include "Common/GPU/DataFormat.h"
#include "Common/LogC.h"

size_t DataFormatSizeInBytes(DataFormat fmt)
{
	switch (fmt)
	{
		case DATA_FORMAT_R8_UNORM:
		case DATA_FORMAT_R4G4_UNORM_PACK8:
		case DATA_FORMAT_S8:
			return 1;
		case DATA_FORMAT_R8G8_UNORM:
		case DATA_FORMAT_R4G4B4A4_UNORM_PACK16:
		case DATA_FORMAT_B4G4R4A4_UNORM_PACK16:
		case DATA_FORMAT_A4R4G4B4_UNORM_PACK16:
		case DATA_FORMAT_R5G5B5A1_UNORM_PACK16:
		case DATA_FORMAT_B5G5R5A1_UNORM_PACK16:
		case DATA_FORMAT_R5G6B5_UNORM_PACK16:
		case DATA_FORMAT_B5G6R5_UNORM_PACK16:
		case DATA_FORMAT_A1R5G5B5_UNORM_PACK16:
		case DATA_FORMAT_R16_UNORM:
		case DATA_FORMAT_R16_FLOAT:
		case DATA_FORMAT_D16:
			return 2;
		case DATA_FORMAT_R8G8B8_UNORM:
		case DATA_FORMAT_D16_S8:
			return 3;
		case DATA_FORMAT_R8G8B8A8_UNORM:
		case DATA_FORMAT_R8G8B8A8_UNORM_SRGB:
		case DATA_FORMAT_B8G8R8A8_UNORM:
		case DATA_FORMAT_B8G8R8A8_UNORM_SRGB:
		case DATA_FORMAT_R8G8B8A8_SNORM:
		case DATA_FORMAT_R8G8B8A8_UINT:
		case DATA_FORMAT_R8G8B8A8_SINT:
		case DATA_FORMAT_R16G16_FLOAT:
		case DATA_FORMAT_R32_FLOAT:
		case DATA_FORMAT_D24_S8:
		case DATA_FORMAT_D32F:
			return 4;
		case DATA_FORMAT_D32F_S8:
			return 5;
		case DATA_FORMAT_R16G16B16A16_FLOAT:
		case DATA_FORMAT_R32G32_FLOAT:
			return 8;
		case DATA_FORMAT_R32G32B32_FLOAT:
			return 12;
		case DATA_FORMAT_R32G32B32A32_FLOAT:
			return 16;
		default:
			return 0;
	}
}

bool DataFormatIsBlockCompressed(DataFormat fmt, int *block_size)
{
	int size;

	switch (fmt)
	{
		case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK:
		case DATA_FORMAT_BC4_UNORM_BLOCK:
		case DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
			size = 8;
			break;
		case DATA_FORMAT_BC2_UNORM_BLOCK:
		case DATA_FORMAT_BC3_UNORM_BLOCK:
		case DATA_FORMAT_BC5_UNORM_BLOCK:
		case DATA_FORMAT_BC7_UNORM_BLOCK:
		case DATA_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
		case DATA_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
		case DATA_FORMAT_ASTC_4x4_UNORM_BLOCK:
			size = 16;
			break;
		default:
			size = 0;
			break;
	}
	if (block_size)
		*block_size = size;
	return size != 0;
}

static void copy_rows(u8 *dst, const u8 *src, u32 dst_stride, u32 src_stride, u32 width, u32 height, u32 bpp)
{
	u32 y;

	if (src == dst)
		return;
	for (y = 0; y < height; y++)
		memcpy(dst + (size_t)y * dst_stride * bpp, src + (size_t)y * src_stride * bpp, width * bpp);
}

/* What is between the rows stays as it is. Some games pack data into the cracks, like MotoGP. */
#define CONVERT_ROWS(convert, dst_t, dst_bpp) \
	do { \
		for (y = 0; y < height; y++) \
			convert((dst_t *)(dst + (size_t)y * dst_stride * dst_bpp), (const u32 *)src + (size_t)y * src_stride, width); \
	} while (0)

void ConvertFromRGBA8888(u8 *dst, const u8 *src, u32 dst_stride, u32 src_stride, u32 width, u32 height, DataFormat format)
{
	u32 y;

	switch (format)
	{
		case DATA_FORMAT_R8G8B8A8_UNORM:
			copy_rows(dst, src, dst_stride, src_stride, width, height, 4);
			break;
		case DATA_FORMAT_R8G8B8_UNORM:
			CONVERT_ROWS(ConvertRGBA8888ToRGB888, u8, 3);
			break;
		case DATA_FORMAT_R5G6B5_UNORM_PACK16:   /* BGR 565 */
			CONVERT_ROWS(ConvertRGBA8888ToRGB565, u16, 2);
			break;
		case DATA_FORMAT_A1R5G5B5_UNORM_PACK16: /* ABGR 1555 */
			CONVERT_ROWS(ConvertRGBA8888ToRGBA5551, u16, 2);
			break;
		case DATA_FORMAT_A4R4G4B4_UNORM_PACK16: /* ABGR 4444 */
			CONVERT_ROWS(ConvertRGBA8888ToRGBA4444, u16, 2);
			break;
		default:
			WARN_LOG(LOG_G3D, "Unable to convert from format: %d", (int)format);
			break;
	}
}

void ConvertFromBGRA8888(u8 *dst, const u8 *src, u32 dst_stride, u32 src_stride, u32 width, u32 height, DataFormat format)
{
	u32 y;

	switch (format)
	{
		case DATA_FORMAT_B8G8R8A8_UNORM:
			copy_rows(dst, src, dst_stride, src_stride, width, height, 4);
			break;
		case DATA_FORMAT_R8G8B8A8_UNORM:
			CONVERT_ROWS(ConvertBGRA8888ToRGBA8888, u32, 4);
			break;
		case DATA_FORMAT_R8G8B8_UNORM:
			CONVERT_ROWS(ConvertBGRA8888ToRGB888, u8, 3);
			break;
		case DATA_FORMAT_R5G6B5_UNORM_PACK16:   /* BGR 565 */
			CONVERT_ROWS(ConvertBGRA8888ToRGB565, u16, 2);
			break;
		case DATA_FORMAT_A1R5G5B5_UNORM_PACK16: /* ABGR 1555 */
			CONVERT_ROWS(ConvertBGRA8888ToRGBA5551, u16, 2);
			break;
		case DATA_FORMAT_A4R4G4B4_UNORM_PACK16: /* ABGR 4444 */
			CONVERT_ROWS(ConvertBGRA8888ToRGBA4444, u16, 2);
			break;
		default:
			WARN_LOG(LOG_G3D, "Unable to convert from format to BGRA: %d", (int)format);
			break;
	}
}

#define CONVERT_DEPTH(src_t, dst_t, value) \
	do { \
		for (y = 0; y < height; y++) \
		{ \
			const src_t *from = (const src_t *)src + (size_t)y * src_stride; \
			dst_t *to         = (dst_t *)dst + (size_t)y * dst_stride; \
			\
			for (x = 0; x < width; x++) \
				to[x] = (dst_t)(value); \
		} \
	} while (0)

void ConvertToD32F(u8 *dst, const u8 *src, u32 dst_stride, u32 src_stride, u32 width, u32 height, DataFormat format)
{
	u32 x, y;

	switch (format)
	{
		case DATA_FORMAT_D32F:
			copy_rows(dst, src, dst_stride, src_stride, width, height, 4);
			break;
		case DATA_FORMAT_D16:
			CONVERT_DEPTH(u16, float, from[x] / 65535.0f);
			break;
		case DATA_FORMAT_D24_S8:
			CONVERT_DEPTH(u32, float, (from[x] & 0x00FFFFFF) / 16777215.0f);
			break;
		default:
			ERROR_LOG(LOG_G3D, "Unsupported depth format %d", (int)format);
			break;
	}
}

void ConvertToD16(u8 *dst, const u8 *src, u32 dst_stride, u32 src_stride, u32 width, u32 height, DataFormat format)
{
	u32 x, y;

	switch (format)
	{
		case DATA_FORMAT_D32F:
			CONVERT_DEPTH(float, u16, from[x] * 65535.0f);
			break;
		case DATA_FORMAT_D16:
			copy_rows(dst, src, dst_stride, src_stride, width, height, 2);
			break;
		case DATA_FORMAT_D24_S8:
			CONVERT_DEPTH(u32, u16, (from[x] & 0x00FFFFFF) >> 8);
			break;
		default:
			ERROR_LOG(LOG_G3D, "Unsupported depth format %d", (int)format);
			break;
	}
}
