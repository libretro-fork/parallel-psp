/* The formats that pixels may have on the GPU, by any API. */

#pragma once

#include <stddef.h>

#include <boolean.h>

#include "Common/CommonTypes.h"

/* This takes a byte. In C only its type does. */
#ifdef __cplusplus
enum DataFormat : u8 {
#else
typedef u8 DataFormat;
enum {
#endif
	DATA_FORMAT_UNDEFINED,

	DATA_FORMAT_R8_UNORM,
	DATA_FORMAT_R8G8_UNORM,
	DATA_FORMAT_R8G8B8_UNORM,

	DATA_FORMAT_R8G8B8A8_UNORM,
	DATA_FORMAT_R8G8B8A8_UNORM_SRGB,
	DATA_FORMAT_B8G8R8A8_UNORM,  /* D3D style */
	DATA_FORMAT_B8G8R8A8_UNORM_SRGB,  /* D3D style */

	DATA_FORMAT_R8G8B8A8_SNORM,
	DATA_FORMAT_R8G8B8A8_UINT,
	DATA_FORMAT_R8G8B8A8_SINT,

	DATA_FORMAT_R4G4_UNORM_PACK8,
	DATA_FORMAT_A4R4G4B4_UNORM_PACK16,  /* A4 in the UPPER bit */
	DATA_FORMAT_B4G4R4A4_UNORM_PACK16,
	DATA_FORMAT_R4G4B4A4_UNORM_PACK16,
	DATA_FORMAT_R5G6B5_UNORM_PACK16,
	DATA_FORMAT_B5G6R5_UNORM_PACK16,
	DATA_FORMAT_R5G5B5A1_UNORM_PACK16,  /* A1 in the LOWER bit */
	DATA_FORMAT_B5G5R5A1_UNORM_PACK16,  /* A1 in the LOWER bit */
	DATA_FORMAT_A1R5G5B5_UNORM_PACK16,  /* A1 in the UPPER bit. */
	DATA_FORMAT_A1B5G5R5_UNORM_PACK16,  /* A1 in the UPPER bit. OpenGL-only. */

	DATA_FORMAT_R16_UNORM,

	DATA_FORMAT_R16_FLOAT,
	DATA_FORMAT_R16G16_FLOAT,
	DATA_FORMAT_R16G16B16A16_FLOAT,

	DATA_FORMAT_R32_FLOAT,
	DATA_FORMAT_R32G32_FLOAT,
	DATA_FORMAT_R32G32B32_FLOAT,
	DATA_FORMAT_R32G32B32A32_FLOAT,

	/* Block compression formats. These are modern names for DXT and friends, see
	 * https://msdn.microsoft.com/en-us/library/bb694531.aspx */
	DATA_FORMAT_BC1_RGBA_UNORM_BLOCK,  /* 64 bits per 4x4 block. Used by Basis, along with ETC2_R8G8B8_UNORM_BLOCK. */
	DATA_FORMAT_BC2_UNORM_BLOCK,  /* 4-bit straight alpha + DXT1 color. 128 bits per block. Usually not worth using */
	DATA_FORMAT_BC3_UNORM_BLOCK,  /* 3-bit alpha with 2 ref values (+ magic) + DXT1 color. 128 bits per block. */
	DATA_FORMAT_BC4_UNORM_BLOCK,  /* 1-channel, same storage as BC3 alpha. 64 bits per block. */
	DATA_FORMAT_BC5_UNORM_BLOCK,  /* 2-channel RG, each has same storage as BC3 alpha. 128 bits per block. */
	DATA_FORMAT_BC7_UNORM_BLOCK,  /* Highly advanced RGBA, very expensive to compress, very good quality. 128 bits per block. */

	/* Ericsson texture compression. */
	DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK,  /* Color-only, 64 bits per 4x4 block. */
	DATA_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK,  /* Color + alpha, 128 bits per 4x4 block. */
	DATA_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,  /* Color + alpha, 128 bits per 4x4 block. */

	/* This is the one ASTC format used by UASTC / basis Universal. */
	DATA_FORMAT_ASTC_4x4_UNORM_BLOCK,

	DATA_FORMAT_S8,
	DATA_FORMAT_D16,
	DATA_FORMAT_D16_S8,
	DATA_FORMAT_D24_S8,
	DATA_FORMAT_D32F,
	DATA_FORMAT_D32F_S8
};

#ifdef __cplusplus
extern "C" {
#endif

/* Of a pixel, 0 for blocks */
size_t DataFormatSizeInBytes(DataFormat fmt);
/* block_size gets the bytes of a block of 4x4 pixels, or 0, unless it is NULL. */
bool DataFormatIsBlockCompressed(DataFormat fmt, int *block_size);

/* These copy pixels to another format, with the strides in pixels: colors to format, and depth from it. */
void ConvertFromRGBA8888(u8 *dst, const u8 *src, u32 dst_stride, u32 src_stride, u32 width, u32 height, DataFormat format);
void ConvertFromBGRA8888(u8 *dst, const u8 *src, u32 dst_stride, u32 src_stride, u32 width, u32 height, DataFormat format);
void ConvertToD32F(u8 *dst, const u8 *src, u32 dst_stride, u32 src_stride, u32 width, u32 height, DataFormat format);
void ConvertToD16(u8 *dst, const u8 *src, u32 dst_stride, u32 src_stride, u32 width, u32 height, DataFormat format);

#ifdef __cplusplus
}
#endif
