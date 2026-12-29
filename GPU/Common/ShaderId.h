/* Copyright (c) 2012- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#pragma once

#include <stddef.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/Common/TransformedVertex.h"

#ifdef __cplusplus
extern "C" {
#endif

/* These IDs are stored in the OpenGL and Vulkan shader caches on disk. Changing the bit layout or meaning
 * requires bumping CACHE_VERSION in both ShaderManagerGLES.cpp and ShaderManagerVulkan.cpp. */

/* VS_BIT_LIGHT_UBERSHADER indicates that some groups of these will be
 * sent to the shader and processed there. This cuts down the number of shaders ("ubershader approach"). */
enum
{
	VS_BIT_IS_THROUGH = 0,
	VS_BIT_USE_HW_TRANSFORM = 1,
	VS_BIT_HAS_NORMAL = 2, /* conditioned on hw transform */
	VS_BIT_HAS_TEXCOORD = 3,
	VS_BIT_HAS_COLOR = 4,
	VS_BIT_LMODE = 5,
	VS_BIT_NORM_REVERSE = 6,
	VS_BIT_FLATSHADE = 7,
	VS_BIT_MATERIAL_UPDATE = 8, /* 3 bits */
	/* Free bit: 11 */
	VS_BIT_UVGEN_MODE = 12, /* 2 bits */
	VS_BIT_UVPROJ_MODE = 14, /* 2 bits */
	/* Free bits: 16-21 */
	VS_BIT_FS_MINMAX_DISCARD = 22, /* Do min/max and/or depth clamp in the fragment shader. It just means we need to forward Z and W to the fragment shader. */
	VS_BIT_FS_DEPTH_CLAMP = 23, /* Do depth clamp in the fragment shader. */
	VS_BIT_LIGHTING_ENABLE = 24,
	VS_BIT_LS0 = 25, /* 2 bits */
	VS_BIT_LS1 = 27, /* 2 bits */

	/* If this is set along with LIGHTING_ENABLE, all other lighting bits below
	 * are passed to the shader directly instead. */
	VS_BIT_LIGHT_UBERSHADER = 29,

	VS_BIT_LIGHT0_COMP = 30, /* 2 bits */
	VS_BIT_LIGHT0_TYPE = 32, /* 2 bits */
	VS_BIT_LIGHT1_COMP = 34, /* 2 bits */
	VS_BIT_LIGHT1_TYPE = 36, /* 2 bits */
	VS_BIT_LIGHT2_COMP = 38, /* 2 bits */
	VS_BIT_LIGHT2_TYPE = 40, /* 2 bits */
	VS_BIT_LIGHT3_COMP = 42, /* 2 bits */
	VS_BIT_LIGHT3_TYPE = 44, /* 2 bits */
	VS_BIT_LIGHT0_ENABLE = 46,
	VS_BIT_LIGHT1_ENABLE = 47,
	VS_BIT_LIGHT2_ENABLE = 48,
	VS_BIT_LIGHT3_ENABLE = 49,

	VS_BIT_VERTEX_RANGE_CULLING = 50,
	VS_BIT_SIMPLE_STEREO = 51
	/* bits 52-63 are free. */
};

/* TODO: See what we can free up. We're out of bits! */
enum
{
	FS_BIT_CLEARMODE = 0,
	FS_BIT_DO_TEXTURE = 1,
	FS_BIT_3D_TEXTURE = 2,
	FS_BIT_DO_TEXTURE_PROJ = 3,
	FS_BIT_TEXFUNC = 4, /* 3 bits */
	FS_BIT_LMODE = 7,
	FS_BIT_ENABLE_FOG = 8,
	FS_BIT_FLATSHADE = 9,
	FS_BIT_DEPTH_CLAMP = 10, /* These both are connected to VS_BIT_MINMAX_DISCARD_OR_DEPTH_CLAMP in the vertex shader. */
	FS_BIT_MINMAX_DISCARD = 11,
	FS_BIT_ALPHA_TEST = 12,
	FS_BIT_ALPHA_TEST_FUNC = 13, /* 3 bits */
	FS_BIT_ALPHA_AGAINST_ZERO = 16,
	FS_BIT_COLOR_TEST = 17,
	FS_BIT_COLOR_TEST_FUNC = 18, /* 2 bits */
	FS_BIT_COLOR_AGAINST_ZERO = 20,
	FS_BIT_SHADER_TEX_CLAMP = 21,
	FS_BIT_CLAMP_S = 22,
	FS_BIT_CLAMP_T = 23,
	FS_BIT_STENCIL_TO_ALPHA = 24, /* 2 bits */
	FS_BIT_REPLACE_ALPHA_WITH_STENCIL_TYPE = 26, /* 4 bits    (ReplaceAlphaType) */
	FS_BIT_SIMULATE_LOGIC_OP_TYPE = 30, /* 2 bits */
	FS_BIT_REPLACE_BLEND = 32, /* 3 bits  (ReplaceBlendType) */
	FS_BIT_BLENDEQ = 35, /* 3 bits */
	FS_BIT_BLENDFUNC_A = 38, /* 4 bits */
	FS_BIT_BLENDFUNC_B = 42, /* 4 bits */
	FS_BIT_TEST_DISCARD_TO_ZERO = 46,
	FS_BIT_NO_DEPTH_CANNOT_DISCARD_STENCIL = 47,
	FS_BIT_COLOR_WRITEMASK = 48,
	FS_BIT_REPLACE_LOGIC_OP = 49, /* 4 bits. GE_LOGIC_COPY means no-op/off. */
	FS_BIT_SHADER_DEPAL_MODE = 53, /* 2 bits (ShaderDepalMode) */
	FS_BIT_SHADER_DEPAL_FORMAT = 55, /* 3 bits (GEBufferFormat), connected to FS_BIT_SHADER_DEPAL_MODE */
	FS_BIT_STEREO = 58,
	FS_BIT_USE_FRAMEBUFFER_FETCH = 59,
	FS_BIT_DEPTH_TEST_NEVER = 60, /* Only used on Mali. Set when depth == NEVER. We forcibly avoid writing to depth in this case, since it crashes the driver. */
	FS_BIT_SAMPLE_ARRAY_TEXTURE = 61 /* For multiview, framebuffers are array textures and we need to sample the two layers correctly. */
	/* Free bits: 62-63 */
};

typedef uint64_t VShaderID;
typedef uint64_t FShaderID;

/* Not of any state */
#define SHADER_ID_INVALID (~(uint64_t)0)

static INLINE bool shader_id_bit(uint64_t id, int bit)
{
	return (id >> bit) & 1;
}

/* count must be 30 or smaller. */
static INLINE int shader_id_bits(uint64_t id, int bit, int count)
{
	return (int)(id >> bit) & ((1 << count) - 1);
}

static INLINE void shader_id_set_bit(uint64_t *id, int bit, bool value)
{
	const uint64_t mask = (uint64_t)1 << bit;

	*id = value ? *id | mask : *id & ~mask;
}

static INLINE void shader_id_set_bits(uint64_t *id, int bit, int count, int value)
{
	const uint64_t mask = ((uint64_t)1 << count) - 1;

	*id = (*id & ~(mask << bit)) | (((uint64_t)value & mask) << bit);
}

VShaderID ComputeVertexShaderID(u32 vertType, bool useHWTransform, ClipInfoFlags clipInfoFlags);
/* bugs is of GPU_BUG_x. */
FShaderID ComputeFragmentShaderID(const ComputedPipelineState *pipelineState, uint32_t bugs, ClipInfoFlags clipInfoFlags);

/* A line on what is in it, to get an overview of the current flora of shaders. 512 bytes are enough. */
void DescribeVertexShaderID(VShaderID id, char *buffer, size_t size);
void DescribeFragmentShaderID(FShaderID id, char *buffer, size_t size);

/* For sanity checking. */
bool FragmentIdNeedsFramebufferRead(FShaderID id);

#ifdef __cplusplus
}
#endif
