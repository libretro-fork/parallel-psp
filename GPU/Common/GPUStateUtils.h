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

#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "GPU/ge_constants.h"
#include "GPU/GPUState.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum StencilValueType
{
	STENCIL_VALUE_UNIFORM,
	STENCIL_VALUE_ZERO,
	STENCIL_VALUE_ONE,
	STENCIL_VALUE_KEEP,
	STENCIL_VALUE_INVERT,
	STENCIL_VALUE_INCR_4BIT,
	STENCIL_VALUE_INCR_8BIT,
	STENCIL_VALUE_DECR_4BIT,
	STENCIL_VALUE_DECR_8BIT
} StencilValueType;

typedef enum ReplaceAlphaType
{
	REPLACE_ALPHA_NO = 0,
	REPLACE_ALPHA_YES = 1,
	REPLACE_ALPHA_DUALSOURCE = 2
} ReplaceAlphaType;

typedef enum ReplaceBlendType
{
	REPLACE_BLEND_NO, /* Blend function handled directly with blend states. */

	REPLACE_BLEND_STANDARD,

	/* SRC part of blend function handled in-shader. */
	REPLACE_BLEND_PRE_SRC,
	REPLACE_BLEND_PRE_SRC_2X_ALPHA,
	REPLACE_BLEND_2X_ALPHA,
	REPLACE_BLEND_2X_SRC,

	/* Full blend equation runs in shader.
	 * We might have to make a copy of the framebuffer target to read from. */
	REPLACE_BLEND_READ_FRAMEBUFFER,

	/* Color blend mode and color gets copied to alpha blend mode. */
	REPLACE_BLEND_BLUE_TO_ALPHA
} ReplaceBlendType;

typedef enum SimulateLogicOpType
{
	LOGICOPTYPE_NORMAL,
	LOGICOPTYPE_ONE,
	LOGICOPTYPE_INVERT
} SimulateLogicOpType;

bool IsAlphaTestTriviallyTrue(void);
bool IsColorTestAgainstZero(void);
bool IsColorTestTriviallyTrue(void);
bool IsAlphaTestAgainstZero(void);
bool NeedsTestDiscard(void);
bool IsDepthTestEffectivelyDisabled(void);
bool IsStencilTestOutputDisabled(void);

static INLINE bool CanForceBilinear(void)
{
	return ((!gstate_is_color_test_enabled() || IsColorTestTriviallyTrue()) && (!gstate_is_alpha_test_enabled() || IsAlphaTestTriviallyTrue()));
}

StencilValueType ReplaceAlphaWithStencilType(void);
ReplaceAlphaType ReplaceAlphaWithStencil(ReplaceBlendType replaceBlend);
ReplaceBlendType ReplaceBlendWithShader(GEBufferFormat bufferFormat);

/* This is for the fallback path if real logic ops are not available. */
SimulateLogicOpType SimulateLogicOpShaderTypeIfNeeded(void);

/* Common representation, should be able to set this directly with any modern API. */
typedef struct ViewportAndScissor
{
	int scissorX;
	int scissorY;
	int scissorW;
	int scissorH;
	float viewportX;
	float viewportY;
	float viewportW;
	float viewportH;
} ViewportAndScissor;

/* config is only used for non-buffered rendering. */
void ConvertViewportAndScissor(bool useBufferedRendering, float renderWidth, float renderHeight, int bufferWidth, int bufferHeight, ViewportAndScissor *out);

/* These are common to all modern APIs and can be easily converted with a lookup table. */
/* One of BLENDFACTOR_x */
typedef uint8_t GenericBlendFactor;

enum
{
	BLENDFACTOR_ZERO,
	BLENDFACTOR_ONE,
	BLENDFACTOR_SRC_COLOR,
	BLENDFACTOR_ONE_MINUS_SRC_COLOR,
	BLENDFACTOR_DST_COLOR,
	BLENDFACTOR_ONE_MINUS_DST_COLOR,
	BLENDFACTOR_SRC_ALPHA,
	BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
	BLENDFACTOR_DST_ALPHA,
	BLENDFACTOR_ONE_MINUS_DST_ALPHA,
	BLENDFACTOR_CONSTANT_COLOR,
	BLENDFACTOR_ONE_MINUS_CONSTANT_COLOR,
	BLENDFACTOR_CONSTANT_ALPHA,
	BLENDFACTOR_ONE_MINUS_CONSTANT_ALPHA,
	BLENDFACTOR_SRC1_COLOR,
	BLENDFACTOR_ONE_MINUS_SRC1_COLOR,
	BLENDFACTOR_SRC1_ALPHA,
	BLENDFACTOR_ONE_MINUS_SRC1_ALPHA,
	BLENDFACTOR_INVALID,
	BLENDFACTOR_COUNT
};

/* One of BLENDEQ_x */
typedef uint8_t GenericBlendEq;

enum
{
	BLENDEQ_ADD,
	BLENDEQ_SUBTRACT,
	BLENDEQ_REVERSE_SUBTRACT,
	BLENDEQ_MIN,
	BLENDEQ_MAX,
	BLENDEQ_COUNT
};

/* Computed blend setup, including shader stuff. */
typedef struct GenericBlendState
{
	bool applyFramebufferRead;
	bool dirtyShaderBlendFixValues;

	/* Shader generation state */
	ReplaceAlphaType replaceAlphaWithStencil;
	ReplaceBlendType replaceBlend;
	SimulateLogicOpType simulateLogicOpType;

	/* Resulting hardware blend state */
	bool blendEnabled;

	GenericBlendFactor srcColor;
	GenericBlendFactor dstColor;
	GenericBlendFactor srcAlpha;
	GenericBlendFactor dstAlpha;

	GenericBlendEq eqColor;
	GenericBlendEq eqAlpha;

	bool useBlendColor;
	u32 blendColor;
} GenericBlendState;

void ApplyStencilReplaceAndLogicOpIgnoreBlend(ReplaceAlphaType replaceAlphaWithStencil, GenericBlendState *blendState);

typedef struct GenericMaskState
{
	bool applyFramebufferRead;
	uint32_t uniformMask; /* For each bit, opposite to the PSP. */

	/* The hardware channel masks, 1 bit per color component. From bit 0, order is RGBA like in all APIs! */
	uint8_t channelMask;
} GenericMaskState;

typedef struct GenericStencilFuncState
{
	bool enabled;
	GEComparison testFunc;
	u8 testRef;
	u8 testMask;
	u8 writeMask;
	GEStencilOp sFail;
	GEStencilOp zFail;
	GEStencilOp zPass;
} GenericStencilFuncState;
void ConvertStencilFuncState(GenericStencilFuncState *stencilFuncState);

typedef struct GenericLogicState
{
	/* If set, logic op is applied in the shader INSTEAD of in hardware.
	 * In this case, simulateLogicOpType and all that should be off. */
	bool applyFramebufferRead;

	/* Hardware */
	bool logicOpEnabled;

	/* Hardware and shader generation */
	GELogicOp logicOp;
} GenericLogicState;

typedef struct ComputedPipelineState
{
	GenericBlendState blendState;
	GenericMaskState maskState;
	GenericLogicState logicState;
} ComputedPipelineState;

void ConvertPipelineState(ComputedPipelineState *state, bool shaderBitOpsSupported, bool fbReadAllowed);

static INLINE bool PipelineStateReadsFramebuffer(const ComputedPipelineState *state)
{
	/* If blending is off, its applyFramebufferRead can be false even after state propagation.
	 * So it's not enough to check just that one. */
	return state->blendState.applyFramebufferRead || state->maskState.applyFramebufferRead || state->logicState.applyFramebufferRead;
}

/* See issue #15898 */
bool SpongebobDepthInverseConditions(const GenericStencilFuncState *stencilState);

#ifdef __cplusplus
}
#endif
