/* Copyright (c) 2013- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#pragma once

#include <boolean.h>
#include <retro_inline.h>

#include "ppsspp_config.h"

#include "Common/CommonTypes.h"
#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Keep this in 4 bits. */
enum {
	DEC_NONE = 0,
	DEC_FLOAT_1,
	DEC_FLOAT_2,
	DEC_FLOAT_3,
	DEC_FLOAT_4,
	DEC_S8_3,
	DEC_S16_3,
	DEC_U8_1,
	DEC_U8_2,
	DEC_U8_3,
	DEC_U8_4,
	DEC_U16_1,
	DEC_U16_2,
	DEC_U16_3,
	DEC_U16_4
};

/* DecVtxFormat - vertex formats for PC
 * Kind of like a D3D VertexDeclaration.
 * No morph support, that is taken care of by the VertexDecoder. */
typedef struct DecVtxFormat {
	u8 w0fmt, w0off; /* first 4 weights */
	u8 w1fmt, w1off; /* second 4 weights */
	u8 uvfmt, uvoff;
	u8 c0fmt, c0off; /* First color */
	u8 c1fmt, c1off;
	u8 nrmfmt, nrmoff;
	u8 posoff; /* The position is always DEC_FLOAT_3. */
	u8 stride;

	u32 id;
} DecVtxFormat;

void dec_vtx_format_from_id(DecVtxFormat *fmt, u32 id);

/* The smallest and largest of count indices */
void GetIndexBounds(const void *inds, int count, u32 vertType, u16 *indexLowerBound, u16 *indexUpperBound);

/* The index at a position, for a GE_VTYPE_IDX_*, or the position itself if there are none */
static INLINE u32 vertex_index(const void *indices, u32 vertType, u32 pos)
{
	switch (vertType & GE_VTYPE_IDX_MASK)
	{
	case GE_VTYPE_IDX_8BIT:
		return ((const u8 *)indices)[pos];
	case GE_VTYPE_IDX_16BIT:
		return ((const u16 *)indices)[pos];
	case GE_VTYPE_IDX_32BIT:
		/* The PSP supports 32-bit indices in name only: it ignores the upper 16 bits. */
		return ((const u32 *)indices)[pos] & 0xFFFF;
	default:
		return pos;
	}
}

typedef struct VertexDecoder VertexDecoder;
typedef void (*StepFunction)(const VertexDecoder *dec, const u8 *ptr, u8 *decoded);
typedef void (*JittedVertexDecoder)(const u8 *src, u8 *dst, int count, const UVScale *uvScaleOffset);

typedef struct VertexDecoderOptions {
	bool expand8BitNormalsToFloat;
} VertexDecoderOptions;

static INLINE u32 GetVertTypeID(u32 vertType, int uvGenMode)
{
	/* As the decoder depends on the UVGenMode when we use UV prescale, we simply mash it
	 * into the top of the verttype where there are unused bits. */
	return (vertType & 0xFFFFFF) | ((u32)uvGenMode << 24);
}

static INLINE GETexMapMode VertTypeIDUVGenMode(u32 vertType)
{
	return (GETexMapMode)((vertType >> 24) & 3);
}

struct VertexDecoder {
	JittedVertexDecoder jitted_;
	s32 jittedSize_;

	/* The decoding steps. Never more than 5 (weight, texcoord, color, normal, pos) */
	StepFunction steps_[5];
	int numSteps_;

	u32 fmt_;
	DecVtxFormat decFmt;

	bool throughmode;
	bool skinInDecode;
	/* Of a vertex of the PSP's. With morph and weights, this can be more than 256 bytes. */
	u16 size;
	u8 onesize_;

	u8 weightoff;
	u8 tcoff;
	u8 coloff;
	u8 nrmoff;
	u8 posoff;

	u8 tc;
	u8 col;
	u8 nrm;
	u8 pos;
	u8 weighttype;
	u8 idx;
	u8 morphcount;
	u8 nweights;

	u8 biggest; /* in practice, alignment. */
};

/* For a type with what GetVertTypeID() adds, compiled if jit is true. */
void vertex_decoder_set_type(VertexDecoder *dec, u32 fmt, const VertexDecoderOptions *options, bool jit);

/* WARNING: This may write up to a full extra vertex plus 16 bytes (in practice less, but let's define it that way to be future proof) extra bytes after
 * the end of the buffer, so make sure you have some extra space there (that you can safely overwrite after it).
 * In VulkanPushBuffer / GLPushBuffer, use the slack parameter. Why not 256, that should cover every case. */
void vertex_decoder_decode(const VertexDecoder *dec, u8 *decoded, const u8 *ptr, const UVScale *uv, int count);

/* 100 characters are enough. */
void vertex_decoder_describe(const VertexDecoder *dec, char *buf, size_t size);

/* What decodes a component if it isn't compiled */
#define VERTEX_STEPS(X) \
	X(WeightsU8Skin) \
	X(WeightsU16Skin) \
	X(WeightsFloatSkin) \
	X(TcU8ToFloat) \
	X(TcU16ToFloat) \
	X(TcU16DoubleToFloat) \
	X(TcU16ThroughToFloat) \
	X(TcU16ThroughDoubleToFloat) \
	X(TcFloat) \
	X(TcFloatThrough) \
	X(TcU8Prescale) \
	X(TcU16Prescale) \
	X(TcU16DoublePrescale) \
	X(TcFloatPrescale) \
	X(TcU8MorphToFloat) \
	X(TcU16MorphToFloat) \
	X(TcU16DoubleMorphToFloat) \
	X(TcFloatMorph) \
	X(TcU8PrescaleMorph) \
	X(TcU16PrescaleMorph) \
	X(TcU16DoublePrescaleMorph) \
	X(TcFloatPrescaleMorph) \
	X(ColorInvalid) \
	X(Color565) \
	X(Color5551) \
	X(Color4444) \
	X(Color8888) \
	X(Color565Morph) \
	X(Color5551Morph) \
	X(Color4444Morph) \
	X(Color8888Morph) \
	X(NormalS8) \
	X(NormalS8ToFloat) \
	X(NormalS16) \
	X(NormalFloat) \
	X(NormalS8Skin) \
	X(NormalS16Skin) \
	X(NormalFloatSkin) \
	X(NormalS8Morph) \
	X(NormalS16Morph) \
	X(NormalFloatMorph) \
	X(NormalS8MorphSkin) \
	X(NormalS16MorphSkin) \
	X(NormalFloatMorphSkin) \
	X(PosS8) \
	X(PosS16) \
	X(PosFloat) \
	X(PosS8Skin) \
	X(PosS16Skin) \
	X(PosFloatSkin) \
	X(PosInvalid) \
	X(PosS8Through) \
	X(PosS16Through) \
	X(PosFloatThrough) \
	X(PosS8Morph) \
	X(PosS16Morph) \
	X(PosFloatMorph) \
	X(PosS8MorphSkin) \
	X(PosS16MorphSkin) \
	X(PosFloatMorphSkin)

#define VERTEX_STEP(name) void Step_##name(const VertexDecoder *dec, const u8 *ptr, u8 *decoded);
VERTEX_STEPS(VERTEX_STEP)
#undef VERTEX_STEP

const char *vertex_step_name(StepFunction func);

/* The compiler for vertex decoders. Without one, vertex_jit_init() is false, as it is without memory.
 *
 * What it makes takes the arguments of a JittedVertexDecoder. On x86, src is in esi and dst in edi, which step
 * forwards by the two vertex sizes, and all movs are relative to them. That's it! */
bool vertex_jit_init(void);
void vertex_jit_free(void);
/* No decoder that was compiled may be used after that. */
void vertex_jit_clear(void);
size_t vertex_jit_space_left(void);
bool vertex_jit_has(const u8 *ptr);
JittedVertexDecoder vertex_jit_compile(const VertexDecoder *dec, s32 *jittedSize);

#ifdef __cplusplus
}
#endif
