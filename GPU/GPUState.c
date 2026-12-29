/* Copyright (c) 2012- PPSSPP Project.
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

#include <retro_posix_source.h>

#include <string.h>
#include <retro_miscellaneous.h>

#include "ppsspp_config.h"
#include "Common/LogC.h"
#include "Common/Math/SIMDHeaders.h"
#include "Core/MemMapC.h"
#include "GPU/GPUC.h"
#include "GPU/GPUState.h"

/* Aligned for the matrices in them */
MEM_ALIGNED16(GEState, gstate);
MEM_ALIGNED16(GPUStateCache, gstate_c);

/* For save state compatibility. */
static int savedContextVersion = 1;

typedef struct CmdRange {
	u8 start;
	u8 end;
} CmdRange;

static const CmdRange contextCmdRanges[] = {
	{0x00, 0x02},
	/* Skip: {0x03, 0x0F}, */
	{0x10, 0x10},
	/* Skip: {0x11, 0x11}, */
	{0x12, 0x28},
	/* Skip: {0x29, 0x2B}, */
	{0x2c, 0x33},
	/* Skip: {0x34, 0x35}, */
	{0x36, 0x38},
	/* Skip: {0x39, 0x41}, */
	{0x42, 0x4D},
	/* Skip: {0x4E, 0x4F}, */
	{0x50, 0x51},
	/* Skip: {0x52, 0x52}, */
	{0x53, 0x58},
	/* Skip: {0x59, 0x5A}, */
	{0x5B, 0xB5},
	/* Skip: {0xB6, 0xB7}, */
	{0xB8, 0xC3},
	/* Skip: {0xC4, 0xC4}, */
	{0xC5, 0xD0},
	/* Skip: {0xD1, 0xD1} */
	{0xD2, 0xE9},
	/* Skip: {0xEA, 0xEA}, */
	{0xEB, 0xEC},
	/* Skip: {0xED, 0xED}, */
	{0xEE, 0xEE},
	/* Skip: {0xEF, 0xEF}, */
	{0xF0, 0xF6},
	/* Skip: {0xF7, 0xF7}, */
	{0xF8, 0xF9},
	/* Skip: {0xFA, 0xFF}, */
};

static u32 *save_matrix(u32 *cmds, GEMatrixType type, int sz, int numcmd, int datacmd)
{
	/* The values the CPU sees, not the used ones, which may differ. gstate_restore() overwrites both. */
	const int count = type == GE_MTX_BONE0 ? 8 : 1;
	int i;

	for (i = 0; i < count; i++)
		if (!gpu_get_matrix_commands(type + i, cmds + 1 + i * 12, (u32)datacmd << 24))
			return cmds;
	*cmds = (u32)numcmd << 24;
	return cmds + 1 + sz;
}

static const u32 *load_matrix(const u32 *cmds, float *mtx, int sz)
{
	int i;

	/* Skip the reset. */
	cmds++;
	for (i = 0; i < sz; ++i)
		mtx[i] = getFloat24(*cmds++);
	return cmds;
}

void gstate_reset(void)
{
	u32 i;

	memset(&gstate, 0, sizeof(gstate));
	for (i = 0; i < 256; i++)
		gstate.cmdmem[i] = i << 24;

	/* Lighting is not enabled by default, matrices are zero initialized. */
	savedContextVersion = 1;

	gstate_c_dirty(DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_VIEW_PROJ_MATRIX | DIRTY_CULL_MATRIX);
}

void gstate_save(u32 *ptr)
{
	size_t i;
	int n;
	u32 *cmds;
	u8 *matrices;

	/* Not sure what the first 10 values are, exactly, but these seem right. */
	ptr[5] = gstate_c.vertexAddr;
	ptr[6] = gstate_c.indexAddr;
	ptr[7] = gstate_c.offsetAddr;

	/* Command values start 17 ints in. */
	cmds = ptr + 17;
	for (i = 0; i < ARRAY_SIZE(contextCmdRanges); ++i) {
		for (n = contextCmdRanges[i].start; n <= contextCmdRanges[i].end; ++n) {
			/* We'll run ReapplyGfxState after this to process dirtying. */
			*cmds++ = gstate.cmdmem[n];
		}
	}

	if (savedContextVersion == 0) {
		if (IsValidAddress(gstate_clut_address()))
			*cmds++ = gstate.loadclut;

		/* Seems like it actually writes commands to load the matrices and then reset the counts. */
		*cmds++ = gstate.boneMatrixNumber;
		*cmds++ = gstate.worldmtxnum;
		*cmds++ = gstate.viewmtxnum;
		*cmds++ = gstate.projmtxnum;
		*cmds++ = gstate.texmtxnum;

		matrices = (u8 *)cmds;
		memcpy(matrices, gstate.boneMatrix, sizeof(gstate.boneMatrix)); matrices += sizeof(gstate.boneMatrix);
		memcpy(matrices, gstate.worldMatrix, sizeof(gstate.worldMatrix)); matrices += sizeof(gstate.worldMatrix);
		memcpy(matrices, gstate.viewMatrix, sizeof(gstate.viewMatrix)); matrices += sizeof(gstate.viewMatrix);
		memcpy(matrices, gstate.projMatrix, sizeof(gstate.projMatrix)); matrices += sizeof(gstate.projMatrix);
		memcpy(matrices, gstate.tgenMatrix, sizeof(gstate.tgenMatrix)); matrices += sizeof(gstate.tgenMatrix);
	} else {
		cmds = save_matrix(cmds, GE_MTX_BONE0, ARRAY_SIZE(gstate.boneMatrix), GE_CMD_BONEMATRIXNUMBER, GE_CMD_BONEMATRIXDATA);
		cmds = save_matrix(cmds, GE_MTX_WORLD, ARRAY_SIZE(gstate.worldMatrix), GE_CMD_WORLDMATRIXNUMBER, GE_CMD_WORLDMATRIXDATA);
		cmds = save_matrix(cmds, GE_MTX_VIEW, ARRAY_SIZE(gstate.viewMatrix), GE_CMD_VIEWMATRIXNUMBER, GE_CMD_VIEWMATRIXDATA);
		cmds = save_matrix(cmds, GE_MTX_PROJECTION, ARRAY_SIZE(gstate.projMatrix), GE_CMD_PROJMATRIXNUMBER, GE_CMD_PROJMATRIXDATA);
		cmds = save_matrix(cmds, GE_MTX_TEXGEN, ARRAY_SIZE(gstate.tgenMatrix), GE_CMD_TGENMATRIXNUMBER, GE_CMD_TGENMATRIXDATA);

		*cmds++ = gstate.boneMatrixNumber & 0xFF00007F;
		*cmds++ = gstate.worldmtxnum & 0xFF00000F;
		*cmds++ = gstate.viewmtxnum & 0xFF00000F;
		*cmds++ = gstate.projmtxnum & 0xFF00000F;
		*cmds++ = gstate.texmtxnum & 0xFF00000F;
		*cmds++ = (u32)GE_CMD_END << 24;
	}
}

void gstate_fast_load_bone_matrix(u32 addr)
{
	const u32 *src = (const u32 *)GetPointerUnchecked(addr);
	u32 num = gstate.boneMatrixNumber;
	u32 *dst = (u32 *)(gstate.boneMatrix + (num & 0x7F));
	int i;

#if PPSSPP_ARCH(SSE2)
	for (i = 0; i < 12; i += 4)
		_mm_storeu_si128((__m128i *)(dst + i), _mm_slli_epi32(_mm_loadu_si128((const __m128i *)(src + i)), 8));
#elif PPSSPP_ARCH(ARM_NEON)
	for (i = 0; i < 12; i += 4)
		vst1q_u32(dst + i, vshlq_n_u32(vld1q_u32(src + i), 8));
#else
	for (i = 0; i < 12; i++)
		dst[i] = src[i] << 8;
#endif

	num += 12;
	gstate.boneMatrixNumber = (GE_CMD_BONEMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
}

void gstate_restore(const u32 *ptr)
{
	size_t i;
	int n;
	const u32 *cmds;
	const u8 *matrices;

	/* Not sure what the first 10 values are, exactly, but these seem right. */
	gstate_c.vertexAddr = ptr[5];
	gstate_c.indexAddr = ptr[6];
	gstate_c.offsetAddr = ptr[7];

	/* Command values start 17 ints in. */
	cmds = ptr + 17;
	for (i = 0; i < ARRAY_SIZE(contextCmdRanges); ++i) {
		for (n = contextCmdRanges[i].start; n <= contextCmdRanges[i].end; ++n) {
			gstate.cmdmem[n] = *cmds++;
		}
	}

	if (savedContextVersion == 0) {
		if (IsValidAddress(gstate_clut_address()))
			gstate.loadclut = *cmds++;
		gstate.boneMatrixNumber = *cmds++;
		gstate.worldmtxnum = *cmds++;
		gstate.viewmtxnum = *cmds++;
		gstate.projmtxnum = *cmds++;
		gstate.texmtxnum = *cmds++;

		matrices = (const u8 *)cmds;
		memcpy(gstate.boneMatrix, matrices, sizeof(gstate.boneMatrix)); matrices += sizeof(gstate.boneMatrix);
		memcpy(gstate.worldMatrix, matrices, sizeof(gstate.worldMatrix)); matrices += sizeof(gstate.worldMatrix);
		memcpy(gstate.viewMatrix, matrices, sizeof(gstate.viewMatrix)); matrices += sizeof(gstate.viewMatrix);
		memcpy(gstate.projMatrix, matrices, sizeof(gstate.projMatrix)); matrices += sizeof(gstate.projMatrix);
		memcpy(gstate.tgenMatrix, matrices, sizeof(gstate.tgenMatrix)); matrices += sizeof(gstate.tgenMatrix);
	} else {
		cmds = load_matrix(cmds, gstate.boneMatrix, ARRAY_SIZE(gstate.boneMatrix));
		cmds = load_matrix(cmds, gstate.worldMatrix, ARRAY_SIZE(gstate.worldMatrix));
		cmds = load_matrix(cmds, gstate.viewMatrix, ARRAY_SIZE(gstate.viewMatrix));
		cmds = load_matrix(cmds, gstate.projMatrix, ARRAY_SIZE(gstate.projMatrix));
		cmds = load_matrix(cmds, gstate.tgenMatrix, ARRAY_SIZE(gstate.tgenMatrix));

		gstate.boneMatrixNumber = (*cmds++) & 0xFF00007F;
		gstate.worldmtxnum = (*cmds++) & 0xFF00000F;
		gstate.viewmtxnum = (*cmds++) & 0xFF00000F;
		gstate.projmtxnum = (*cmds++) & 0xFF00000F;
		gstate.texmtxnum = (*cmds++) & 0xFF00000F;
	}

	gpu_reset_matrices();

	gstate_c_dirty(DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_VIEW_PROJ_MATRIX | DIRTY_CULL_MATRIX);
}

bool vertTypeIsSkinningEnabled(u32 vertType)
{
	return (vertType & GE_VTYPE_WEIGHT_MASK) != GE_VTYPE_WEIGHT_NONE;
}

typedef struct GPUStateCache_v0 {
	u32 vertexAddr;
	u32 indexAddr;

	u32 offsetAddr;

	bool textureChanged;
	bool textureSolidAlpha;
	bool vertexFullAlpha;
	bool framebufChanged;

	int skipDrawReason;

	UVScale uv;
	bool flipTexture;
} GPUStateCache_v0;

void gstate_c_reset(void)
{
	memset(&gstate_c, 0, sizeof(gstate_c));
}

void gstate_c_do_state(PointerWrap *p)
{
	const int s   = state_section(p, "GPUStateCache", 0, 5);
	/* What older versions had, or all of them have */
	bool legacy   = false;
	float unused  = 0.0f;

	if (!s)
	{
		/* Old state, this was not versioned. */
		GPUStateCache_v0 old;
		memset(&old, 0, sizeof(old));
		STATE_DO(p, old);

		gstate_c.vertexAddr        = old.vertexAddr;
		gstate_c.indexAddr         = old.indexAddr;
		gstate_c.offsetAddr        = old.offsetAddr;
		gstate_c.textureSolidAlpha = old.textureSolidAlpha;
		gstate_c.vertexFullAlpha   = old.vertexFullAlpha;
		gstate_c.skipDrawReason    = old.skipDrawReason;
		gstate_c_dirty(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);

		savedContextVersion = 0;
	}
	else
	{
		UVScale uv;

		STATE_DO(p, gstate_c.vertexAddr);
		STATE_DO(p, gstate_c.indexAddr);
		STATE_DO(p, gstate_c.offsetAddr);

		/* Whether the texture changed */
		STATE_DO(p, legacy);
		if (state_loading(p))
			gstate_c_dirty(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
		STATE_DO(p, gstate_c.textureSolidAlpha);
		STATE_DO(p, gstate_c.vertexFullAlpha);
		/* The framebuffer too */
		legacy = false;
		STATE_DO(p, legacy);

		STATE_DO(p, gstate_c.skipDrawReason);

		/* Remove these two in the next bump: the UV scale, and whether the texture is flipped. */
		memset(&uv, 0, sizeof(uv));
		STATE_DO(p, uv);
		legacy = false;
		STATE_DO(p, legacy);
	}

	/* needShaderTexClamp and bgraTexture don't need to be saved. */

	legacy = false;
	if (s >= 3)
		STATE_DO(p, legacy);

	if (s < 2)
	{
		/* Lights: position, direction, attenuation, three colors, angle and spot */
		float lights[6 * 12 + 2 * 4];
		memset(lights, 0, sizeof(lights));
		STATE_DO(p, lights);
	}

	STATE_DO(p, gstate_c.morphWeights);

	STATE_DO(p, gstate_c.curTextureWidth);
	STATE_DO(p, gstate_c.curTextureHeight);
	STATE_DO(p, gstate_c.actualTextureHeight);
	/* curTextureXOffset and curTextureYOffset don't need to be saved.  Well, the above don't either... */

	/* previously vpWidth, vpHeight. Remove in future versions. */
	STATE_DO(p, unused);
	STATE_DO(p, unused);

	/* The depth of the viewport */
	if (s == 4)
		STATE_DO(p, unused);

	STATE_DO(p, gstate_c.curRTWidth);
	STATE_DO(p, gstate_c.curRTHeight);

	/* curRTBufferWidth, curRTBufferHeight, and cutRTOffsetX don't need to be saved. */
	if (s < 5)
		savedContextVersion = 0;
	else
		STATE_DO(p, savedContextVersion);

	if (state_loading(p))
		gstate_c_dirty(DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_VIEW_PROJ_MATRIX | DIRTY_CULL_MATRIX);
	if (s)
		state_section_end(p, "GPUStateCache");
}

static const char *const g_gpuUseFlagNames[32] = {
	"GPU_USE_DUALSOURCE_BLEND",
	"GPU_USE_LIGHT_UBERSHADER",
	"GPU_USE_FRAGMENT_TEST_CACHE",
	"GPU_USE_VS_RANGE_CULLING",
	"GPU_USE_BLEND_MINMAX",
	"GPU_USE_LOGIC_OP",
	"N/A",
	"N/A",
	"GPU_USE_ANISOTROPY",
	"GPU_USE_CLEAR_RAM_HACK",
	"N/A",
	"N/A",
	"N/A",
	"GPU_USE_16BIT_FORMATS",
	"GPU_USE_DEPTH_CLAMP",
	"GPU_USE_TEXTURE_LOD_CONTROL",
	"GPU_USE_DEPTH_TEXTURE",
	"N/A",
	"N/A",
	"GPU_USE_FRAMEBUFFER_ARRAYS",
	"GPU_USE_FRAMEBUFFER_FETCH",
	"N/A",
	"GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT",
	"GPU_ROUND_DEPTH_TO_16BIT",
	"GPU_USE_CLIP_DISTANCE",
	"GPU_USE_CULL_DISTANCE",
	"GPU_USE_SHADER_BLENDING", /* bit 26 */
	"GPU_USE_NONBUFFERED_FLIP", /* bit 27 */
	"GPU_USE_PRE_ROTATION", /* bit 28 */
	"N/A",
	"GPU_USE_SINGLE_PASS_STEREO",
	"GPU_USE_SIMPLE_STEREO_PERSPECTIVE",
};

bool gstate_c_set_use_flags(const u32 newFlags)
{
	const u32 oldFlags = gstate_c.useFlags_;
	int i;

	if (newFlags != oldFlags)
	{
		if (oldFlags && newFlags)
		{
			INFO_LOG(LOG_G3D, "Shader useflags changed from %08x to %08x:", oldFlags, newFlags);
			for (i = 0; i < 32; i++)
				if (((oldFlags ^ newFlags) >> i) & 1)
					INFO_LOG(LOG_G3D, "%s changed from %d to %d", g_gpuUseFlagNames[i], (int)((oldFlags >> i) & 1), (int)((newFlags >> i) & 1));
			gstate_c.useFlagsChanged = true;
		}
		gstate_c.useFlags_ = newFlags;
	}
	return gstate_c.useFlagsChanged;
}
