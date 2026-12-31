// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#include <algorithm>
#include <set>

#include "Common/GPU/OpenGL/GLFeatures.h"

#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"
#include "GPU/Common/TextureDecoder.h"
#include "Common/Data/Convert/ColorConv.h"
#include "Common/GPU/GraphicsContext.h"
#include "Common/LogOnce.h"
#include "Core/CompatFlags.h"
#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/System.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/MIPS.h"
#include "Common/GPU/thin3d.h"

#include "GPU/GPUCommon.h"
#include "GPU/Software/DrawPixel.h"
#include "GPU/Software/Rasterizer.h"
#include "GPU/Software/RasterizerRectangle.h"
#include "GPU/Software/Sampler.h"
#include "GPU/Software/SoftGpu.h"
#include "GPU/Software/TransformUnit.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/PresentationCommon.h"
#include "GPU/Common/SplineCommon.h"

constexpr int FB_WIDTH = 480;
constexpr int FB_HEIGHT = 272;

uint8_t clut[1024];
soft_buffer_t fb;
soft_buffer_t depthbuf;

struct SoftwareDrawEngine {
	draw_engine_t engine;
	TransformUnit *transformUnit;
};

static VertexDecoder *soft_decoder(SoftwareDrawEngine *de, u32 vtype) {
	return draw_engine_decoder(&de->engine, GetVertTypeID(vtype, gstate_uv_gen_mode()));
}

static void soft_flush(draw_engine_t *de) {
	transform_unit_flush(((SoftwareDrawEngine *)de)->transformUnit);
}

static void soft_submit(draw_engine_t *de, const void *verts, const void *inds, GEPrimitiveType prim, int vertexCount, u32 vertTypeID, int *bytesRead) {
	SoftwareDrawEngine *soft = (SoftwareDrawEngine *)de;
	transform_unit_submit(soft->transformUnit, soft_decoder(soft, vertTypeID), verts, inds, prim, vertexCount, vertTypeID, bytesRead);
}

static void soft_submit_imm(draw_engine_t *de, GEPrimitiveType prim, const TransformedVertex *buffer, int vertexCount, int cullMode, bool continuation) {
	TransformUnit *transformUnit = ((SoftwareDrawEngine *)de)->transformUnit;
	uint32_t vertTypeID = GetVertTypeID(gstate.vertType | GE_VTYPE_POS_FLOAT, gstate_uv_gen_mode());
	const VertexDecoder *dec = soft_decoder((SoftwareDrawEngine *)de, vertTypeID);

	int flipCull = cullMode != gstate_cull_mode() ? 1 : 0;
	// TODO: For now, just setting all dirty.
	transform_unit_set_dirty(transformUnit, SOFT_DIRTY_EVERYTHING);
	gstate.cullmode ^= flipCull;

	// TODO: This is a bit ugly.  Should bypass when clipping...
	uint32_t xScale = gstate.viewportxscale;
	uint32_t xCenter = gstate.viewportxcenter;
	uint32_t yScale = gstate.viewportyscale;
	uint32_t yCenter = gstate.viewportycenter;
	uint32_t zScale = gstate.viewportzscale;
	uint32_t zCenter = gstate.viewportzcenter;

	// Force scale to 1 and center to zero.
	gstate.viewportxscale = (GE_CMD_VIEWPORTXSCALE << 24) | 0x3F8000;
	gstate.viewportxcenter = (GE_CMD_VIEWPORTXCENTER << 24) | 0x000000;
	gstate.viewportyscale = (GE_CMD_VIEWPORTYSCALE << 24) | 0x3F8000;
	gstate.viewportycenter = (GE_CMD_VIEWPORTYCENTER << 24) | 0x000000;
	// Z we scale to 65535 for neg z clipping.
	gstate.viewportzscale = (GE_CMD_VIEWPORTZSCALE << 24) | 0x477FFF;
	gstate.viewportzcenter = (GE_CMD_VIEWPORTZCENTER << 24) | 0x000000;

	// Before we start, submit 0 prims to reset the prev prim type.
	// Following submits will always be KEEP_PREVIOUS.
	if (!continuation)
		transform_unit_submit(transformUnit, dec, nullptr, nullptr, prim, 0, vertTypeID, nullptr);

	for (int i = 0; i < vertexCount; i++) {
		ClipVertexData vert;
		memcpy(vert.clippos, buffer[i].pos, sizeof(vert.clippos));
		vert.v.tex[0] = buffer[i].u;
		vert.v.tex[1] = buffer[i].v;
		vert.v.tex[2] = buffer[i].uv_w;
		if (gstate_is_mode_through()) {
			vert.v.tex[0] *= gstate_texture_width(0);
			vert.v.tex[1] *= gstate_texture_height(0);
		} else {
			vert.clippos[2] *= 1.0f / 65535.0f;
		}
		vert.v.clipw = buffer[i].pos_w;
		vert.v.color0 = buffer[i].color0_32;
		vert.v.color1 = gstate_is_using_secondary_color() && !gstate_is_mode_through() ? buffer[i].color1_32 : 0;
		vert.v.fogdepth = buffer[i].fog;
		vert.v.screenpos.x = (int)(buffer[i].x * 16.0f);
		vert.v.screenpos.y = (int)(buffer[i].y * 16.0f);
		vert.v.screenpos.z = (u16)(u32)buffer[i].z;

		transform_unit_submit_imm(transformUnit, dec, &vert, vertTypeID);
	}

	gstate.viewportxscale = xScale;
	gstate.viewportxcenter = xCenter;
	gstate.viewportyscale = yScale;
	gstate.viewportycenter = yCenter;
	gstate.viewportzscale = zScale;
	gstate.viewportzcenter = zCenter;

	gstate.cullmode ^= flipCull;
	// TODO: Should really clear, but a bunch of values are forced so we this is safest.
	transform_unit_set_dirty(transformUnit, SOFT_DIRTY_EVERYTHING);
}

static const draw_engine_ops_t soft_draw_ops = { soft_flush, soft_submit, soft_submit_imm };

struct CommandInfo {
	uint64_t flags;
	SoftGPU::CmdFunc func;
};
static CommandInfo softgpuCmdInfo[256];

struct SoftwareCommandTableEntry {
	uint8_t cmd;
	uint8_t flags;
	SoftDirty dirty;
	SoftGPU::CmdFunc func;
};

// Software uses a different one, because dirty flags and execute funcs are a bit different.
const SoftwareCommandTableEntry softgpuCommandTable[] = {
	{ GE_CMD_OFFSETADDR, FLAG_EXECUTE, 0, &GPUCommon::Execute_OffsetAddr },
	{ GE_CMD_ORIGIN, FLAG_EXECUTE | FLAG_READS_PC, 0, &GPUCommon::Execute_Origin },
	{ GE_CMD_JUMP, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, &GPUCommon::Execute_Jump },
	{ GE_CMD_CALL, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, &SoftGPU::Execute_Call },
	{ GE_CMD_RET, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, &GPUCommon::Execute_Ret },
	{ GE_CMD_END, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, &GPUCommon::Execute_End },
	{ GE_CMD_VADDR, FLAG_EXECUTE, 0, &GPUCommon::Execute_Vaddr },
	{ GE_CMD_IADDR, FLAG_EXECUTE, 0, &GPUCommon::Execute_Iaddr },
	{ GE_CMD_BJUMP, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, &GPUCommon::Execute_BJump },
	{ GE_CMD_BOUNDINGBOX, FLAG_EXECUTE, 0, &SoftGPU::Execute_BoundingBox },

	{ GE_CMD_PRIM, FLAG_EXECUTE, 0, &SoftGPU::Execute_Prim },
	{ GE_CMD_BEZIER, FLAG_EXECUTE, 0, &SoftGPU::Execute_Bezier },
	{ GE_CMD_SPLINE, FLAG_EXECUTE, 0, &SoftGPU::Execute_Spline },

	// Vertex type affects a number of things, mainly because of through.
	{ GE_CMD_VERTEXTYPE, FLAG_EXECUTEONCHANGE, SOFT_DIRTY_TRANSFORM_BASIC, &SoftGPU::Execute_VertexType },

	{ GE_CMD_LOADCLUT, FLAG_EXECUTE, 0, &SoftGPU::Execute_LoadClut },

	// These two are actually processed in CMD_END, no flush needed.
	{ GE_CMD_SIGNAL },
	{ GE_CMD_FINISH },

	// Changes that dirty the framebuffer or depthbuffer pointer/size.
	{ GE_CMD_FRAMEBUFPTR, FLAG_EXECUTEONCHANGE, SOFT_DIRTY_BINNER_RANGE, &SoftGPU::Execute_FramebufPtr },
	{ GE_CMD_FRAMEBUFWIDTH, FLAG_EXECUTEONCHANGE, SOFT_DIRTY_BINNER_RANGE | SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED, &SoftGPU::Execute_FramebufPtr },
	{ GE_CMD_FRAMEBUFPIXFORMAT, FLAG_EXECUTEONCHANGE, SOFT_DIRTY_BINNER_RANGE | SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_STENCIL | SOFT_DIRTY_PIXEL_WRITEMASK, &SoftGPU::Execute_FramebufFormat },
	{ GE_CMD_ZBUFPTR, FLAG_EXECUTEONCHANGE, SOFT_DIRTY_BINNER_RANGE, &SoftGPU::Execute_ZbufPtr },
	{ GE_CMD_ZBUFWIDTH, FLAG_EXECUTEONCHANGE, SOFT_DIRTY_BINNER_RANGE | SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED, &SoftGPU::Execute_ZbufPtr },

	{ GE_CMD_FOGCOLOR, 0, SOFT_DIRTY_PIXEL_CACHED },
	{ GE_CMD_FOG1, 0, SOFT_DIRTY_TRANSFORM_FOG },
	{ GE_CMD_FOG2, 0, SOFT_DIRTY_TRANSFORM_FOG },

	{ GE_CMD_CLEARMODE, 0, SOFT_DIRTY_TRANSFORM_BASIC | SOFT_DIRTY_RAST_BASIC | SOFT_DIRTY_RAST_TEX | SOFT_DIRTY_SAMPLER_BASIC | SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_ALPHA | SOFT_DIRTY_PIXEL_STENCIL | SOFT_DIRTY_PIXEL_CACHED | SOFT_DIRTY_BINNER_RANGE | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXTUREMAPENABLE, 0, SOFT_DIRTY_SAMPLER_BASIC | SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_RAST_TEX | SOFT_DIRTY_TRANSFORM_BASIC | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_FOGENABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED | SOFT_DIRTY_TRANSFORM_BASIC | SOFT_DIRTY_TRANSFORM_FOG | SOFT_DIRTY_TRANSFORM_MATRIX },
	{ GE_CMD_TEXMODE, 0, SOFT_DIRTY_SAMPLER_BASIC | SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_RAST_TEX },
	// Currently this doesn't affect any state, but maybe it should.
	{ GE_CMD_TEXSHADELS, 0, SOFT_DIRTY_TRANSFORM_BASIC },
	{ GE_CMD_SHADEMODE, 0, SOFT_DIRTY_RAST_BASIC },
	{ GE_CMD_TEXFUNC, 0, SOFT_DIRTY_SAMPLER_BASIC },
	{ GE_CMD_COLORTEST, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED },
	{ GE_CMD_ALPHATESTENABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_ALPHA },
	{ GE_CMD_COLORTESTENABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED },
	{ GE_CMD_COLORTESTMASK, 0, SOFT_DIRTY_PIXEL_CACHED },

	{ GE_CMD_REVERSENORMAL, 0, SOFT_DIRTY_TRANSFORM_BASIC },
	{ GE_CMD_LIGHTINGENABLE, 0, SOFT_DIRTY_TRANSFORM_BASIC | SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 | SOFT_DIRTY_LIGHT_1 | SOFT_DIRTY_LIGHT_2 | SOFT_DIRTY_LIGHT_3 },
	{ GE_CMD_LIGHTENABLE0, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LIGHTENABLE1, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LIGHTENABLE2, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LIGHTENABLE3, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_3 },
	{ GE_CMD_LIGHTTYPE0, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LIGHTTYPE1, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LIGHTTYPE2, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LIGHTTYPE3, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_3 },
	{ GE_CMD_MATERIALUPDATE, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL },

	{ GE_CMD_LIGHTMODE, 0, SOFT_DIRTY_LIGHT_BASIC },

	{ GE_CMD_TEXFILTER, 0, SOFT_DIRTY_SAMPLER_BASIC | SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_RAST_TEX },
	{ GE_CMD_TEXWRAP, 0, SOFT_DIRTY_SAMPLER_BASIC },

	{ GE_CMD_ALPHATEST, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_ALPHA },
	{ GE_CMD_COLORREF, 0, SOFT_DIRTY_PIXEL_CACHED },
	{ GE_CMD_TEXENVCOLOR, 0, SOFT_DIRTY_PIXEL_CACHED },

	// Currently, this is not part of state, just read on vertex processing.
	{ GE_CMD_CULL },
	{ GE_CMD_CULLFACEENABLE },

	{ GE_CMD_DITHERENABLE, 0, SOFT_DIRTY_PIXEL_BASIC },
	{ GE_CMD_STENCILOP, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_STENCIL },
	{ GE_CMD_STENCILTEST, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_STENCIL },
	{ GE_CMD_STENCILTESTENABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_STENCIL },
	{ GE_CMD_ALPHABLENDENABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_ALPHA },
	{ GE_CMD_BLENDMODE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_ALPHA },
	{ GE_CMD_BLENDFIXEDA, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_ALPHA | SOFT_DIRTY_PIXEL_CACHED },
	{ GE_CMD_BLENDFIXEDB, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_ALPHA | SOFT_DIRTY_PIXEL_CACHED },
	{ GE_CMD_MASKRGB, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_WRITEMASK },
	{ GE_CMD_MASKALPHA, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_WRITEMASK },
	{ GE_CMD_ZTEST, 0, SOFT_DIRTY_PIXEL_BASIC },
	{ GE_CMD_ZTESTENABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_BINNER_RANGE | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_ZWRITEDISABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_BINNER_RANGE | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_LOGICOP, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED },
	{ GE_CMD_LOGICOPENABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED },

	{ GE_CMD_TEXMAPMODE, 0, SOFT_DIRTY_TRANSFORM_BASIC | SOFT_DIRTY_RAST_TEX },

	// These are read on every draw, no need for dirtying or flushing.
	{ GE_CMD_TEXSCALEU, 0, SOFT_DIRTY_TRANSFORM_BASIC },
	{ GE_CMD_TEXSCALEV, 0, SOFT_DIRTY_TRANSFORM_BASIC },
	{ GE_CMD_TEXOFFSETU, 0, SOFT_DIRTY_TRANSFORM_BASIC },
	{ GE_CMD_TEXOFFSETV, 0, SOFT_DIRTY_TRANSFORM_BASIC },

	{ GE_CMD_TEXSIZE0, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXSIZE1, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXSIZE2, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXSIZE3, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXSIZE4, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXSIZE5, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXSIZE6, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXSIZE7, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXFORMAT, 0, SOFT_DIRTY_SAMPLER_BASIC | SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXLEVEL, 0, SOFT_DIRTY_RAST_TEX },
	{ GE_CMD_TEXLODSLOPE, 0, SOFT_DIRTY_RAST_TEX },
	{ GE_CMD_TEXADDR0, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXADDR1, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXADDR2, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXADDR3, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXADDR4, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXADDR5, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXADDR6, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXADDR7, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXBUFWIDTH0, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXBUFWIDTH1, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXBUFWIDTH2, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXBUFWIDTH3, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXBUFWIDTH4, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXBUFWIDTH5, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXBUFWIDTH6, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },
	{ GE_CMD_TEXBUFWIDTH7, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP },

	{ GE_CMD_CLUTADDR },
	{ GE_CMD_CLUTADDRUPPER },
	{ GE_CMD_CLUTFORMAT, 0, SOFT_DIRTY_SAMPLER_BASIC },

	// Morph weights. TODO: Remove precomputation?
	{ GE_CMD_MORPHWEIGHT0, FLAG_EXECUTEONCHANGE, 0, &GPUCommon::Execute_MorphWeight },
	{ GE_CMD_MORPHWEIGHT1, FLAG_EXECUTEONCHANGE, 0, &GPUCommon::Execute_MorphWeight },
	{ GE_CMD_MORPHWEIGHT2, FLAG_EXECUTEONCHANGE, 0, &GPUCommon::Execute_MorphWeight },
	{ GE_CMD_MORPHWEIGHT3, FLAG_EXECUTEONCHANGE, 0, &GPUCommon::Execute_MorphWeight },
	{ GE_CMD_MORPHWEIGHT4, FLAG_EXECUTEONCHANGE, 0, &GPUCommon::Execute_MorphWeight },
	{ GE_CMD_MORPHWEIGHT5, FLAG_EXECUTEONCHANGE, 0, &GPUCommon::Execute_MorphWeight },
	{ GE_CMD_MORPHWEIGHT6, FLAG_EXECUTEONCHANGE, 0, &GPUCommon::Execute_MorphWeight },
	{ GE_CMD_MORPHWEIGHT7, FLAG_EXECUTEONCHANGE, 0, &GPUCommon::Execute_MorphWeight },

	// No state of flushing required for patch parameters, currently.
	{ GE_CMD_PATCHDIVISION },
	{ GE_CMD_PATCHPRIMITIVE },
	{ GE_CMD_PATCHFACING },
	{ GE_CMD_PATCHCULLENABLE },

	// Can probably ignore this one as we don't support AA lines.
	{ GE_CMD_ANTIALIASENABLE, 0, SOFT_DIRTY_RAST_BASIC },

	// Viewport and offset for positions.
	{ GE_CMD_OFFSETX, 0, SOFT_DIRTY_RAST_OFFSET },
	{ GE_CMD_OFFSETY, 0, SOFT_DIRTY_RAST_OFFSET },
	{ GE_CMD_VIEWPORTXSCALE, 0, SOFT_DIRTY_TRANSFORM_VIEWPORT },
	{ GE_CMD_VIEWPORTYSCALE, 0, SOFT_DIRTY_TRANSFORM_VIEWPORT },
	{ GE_CMD_VIEWPORTXCENTER, 0, SOFT_DIRTY_TRANSFORM_VIEWPORT },
	{ GE_CMD_VIEWPORTYCENTER, 0, SOFT_DIRTY_TRANSFORM_VIEWPORT },
	{ GE_CMD_VIEWPORTZSCALE, 0, SOFT_DIRTY_TRANSFORM_VIEWPORT },
	{ GE_CMD_VIEWPORTZCENTER, 0, SOFT_DIRTY_TRANSFORM_VIEWPORT },
	{ GE_CMD_DEPTHCLIPENABLE, 0, SOFT_DIRTY_TRANSFORM_BASIC },

	// Z clipping.
	{ GE_CMD_MINZ, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED },
	{ GE_CMD_MAXZ, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED },

	// Region doesn't seem to affect scissor or anything.
	// As long as REGION1 is zero, REGION2 is effectively another scissor.
	{ GE_CMD_REGION1, 0, SOFT_DIRTY_BINNER_RANGE },
	{ GE_CMD_REGION2, 0, SOFT_DIRTY_BINNER_RANGE },

	// Scissor, only used by the binner.
	{ GE_CMD_SCISSOR1, 0, SOFT_DIRTY_BINNER_RANGE },
	{ GE_CMD_SCISSOR2, 0, SOFT_DIRTY_BINNER_RANGE },

	// Lighting base colors.
	{ GE_CMD_AMBIENTCOLOR, 0, SOFT_DIRTY_LIGHT_MATERIAL },
	{ GE_CMD_AMBIENTALPHA, 0, SOFT_DIRTY_LIGHT_MATERIAL },
	{ GE_CMD_MATERIALDIFFUSE, 0, SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 | SOFT_DIRTY_LIGHT_1 | SOFT_DIRTY_LIGHT_2 | SOFT_DIRTY_LIGHT_3 },
	// Not currently state, but maybe should be.
	{ GE_CMD_MATERIALEMISSIVE, 0, 0 },
	{ GE_CMD_MATERIALAMBIENT, 0, SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 | SOFT_DIRTY_LIGHT_1 | SOFT_DIRTY_LIGHT_2 | SOFT_DIRTY_LIGHT_3 },
	{ GE_CMD_MATERIALALPHA, 0, SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 | SOFT_DIRTY_LIGHT_1 | SOFT_DIRTY_LIGHT_2 | SOFT_DIRTY_LIGHT_3 },
	{ GE_CMD_MATERIALSPECULAR, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 | SOFT_DIRTY_LIGHT_1 | SOFT_DIRTY_LIGHT_2 | SOFT_DIRTY_LIGHT_3 },
	{ GE_CMD_MATERIALSPECULARCOEF, 0, SOFT_DIRTY_LIGHT_BASIC },

	{ GE_CMD_LX0, 0, SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LY0, 0, SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LZ0, 0, SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LX1, 0, SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LY1, 0, SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LZ1, 0, SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LX2, 0, SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LY2, 0, SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LZ2, 0, SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LX3, 0, SOFT_DIRTY_LIGHT_3 },
	{ GE_CMD_LY3, 0, SOFT_DIRTY_LIGHT_3 },
	{ GE_CMD_LZ3, 0, SOFT_DIRTY_LIGHT_3 },

	{ GE_CMD_LDX0, 0, SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LDY0, 0, SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LDZ0, 0, SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LDX1, 0, SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LDY1, 0, SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LDZ1, 0, SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LDX2, 0, SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LDY2, 0, SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LDZ2, 0, SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LDX3, 0, SOFT_DIRTY_LIGHT_3 },
	{ GE_CMD_LDY3, 0, SOFT_DIRTY_LIGHT_3 },
	{ GE_CMD_LDZ3, 0, SOFT_DIRTY_LIGHT_3 },

	{ GE_CMD_LKA0, 0, SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LKB0, 0, SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LKC0, 0, SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LKA1, 0, SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LKB1, 0, SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LKC1, 0, SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LKA2, 0, SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LKB2, 0, SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LKC2, 0, SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LKA3, 0, SOFT_DIRTY_LIGHT_3 },
	{ GE_CMD_LKB3, 0, SOFT_DIRTY_LIGHT_3 },
	{ GE_CMD_LKC3, 0, SOFT_DIRTY_LIGHT_3 },

	{ GE_CMD_LKS0, 0, SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LKS1, 0, SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LKS2, 0, SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LKS3, 0, SOFT_DIRTY_LIGHT_3 },

	{ GE_CMD_LKO0, 0, SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LKO1, 0, SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LKO2, 0, SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LKO3, 0, SOFT_DIRTY_LIGHT_3 },

	// Specific light colors.
	{ GE_CMD_LAC0, 0, SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LDC0, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LSC0, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 },
	{ GE_CMD_LAC1, 0, SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LDC1, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LSC1, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_1 },
	{ GE_CMD_LAC2, 0, SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LDC2, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LSC2, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_2 },
	{ GE_CMD_LAC3, 0, SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_3 },
	{ GE_CMD_LDC3, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_3 },
	{ GE_CMD_LSC3, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_3 },

	{ GE_CMD_TEXFLUSH, FLAG_EXECUTE, 0, &SoftGPU::Execute_TexFlush },

	// These are currently ignored, but might do flushing later.
	{ GE_CMD_TEXSYNC },

	// These are just nop or part of other later commands.
	{ GE_CMD_NOP },
	{ GE_CMD_BASE },
	{ GE_CMD_TRANSFERSRC },
	{ GE_CMD_TRANSFERSRCW },
	{ GE_CMD_TRANSFERDST },
	{ GE_CMD_TRANSFERDSTW },
	{ GE_CMD_TRANSFERSRCPOS },
	{ GE_CMD_TRANSFERDSTPOS },
	{ GE_CMD_TRANSFERSIZE },

	// This will flush if necessary.
	{ GE_CMD_TRANSFERSTART, FLAG_EXECUTE | FLAG_READS_PC, 0, &SoftGPU::Execute_BlockTransferStart },

	// We cache the dither matrix, but the values affect little.
	{ GE_CMD_DITH0, 0, SOFT_DIRTY_PIXEL_DITHER },
	{ GE_CMD_DITH1, 0, SOFT_DIRTY_PIXEL_DITHER },
	{ GE_CMD_DITH2, 0, SOFT_DIRTY_PIXEL_DITHER },
	{ GE_CMD_DITH3, 0, SOFT_DIRTY_PIXEL_DITHER },

	{ GE_CMD_WORLDMATRIXNUMBER, FLAG_EXECUTE, 0, &SoftGPU::Execute_WorldMtxNum },
	{ GE_CMD_WORLDMATRIXDATA, FLAG_EXECUTE, 0, &SoftGPU::Execute_WorldMtxData },
	{ GE_CMD_VIEWMATRIXNUMBER, FLAG_EXECUTE, 0, &SoftGPU::Execute_ViewMtxNum },
	{ GE_CMD_VIEWMATRIXDATA, FLAG_EXECUTE, 0, &SoftGPU::Execute_ViewMtxData },
	{ GE_CMD_PROJMATRIXNUMBER, FLAG_EXECUTE, 0, &SoftGPU::Execute_ProjMtxNum },
	{ GE_CMD_PROJMATRIXDATA, FLAG_EXECUTE, 0, &SoftGPU::Execute_ProjMtxData },
	// Currently not state.
	{ GE_CMD_TGENMATRIXNUMBER, FLAG_EXECUTE, 0, &SoftGPU::Execute_TgenMtxNum },
	{ GE_CMD_TGENMATRIXDATA, FLAG_EXECUTE, 0, &SoftGPU::Execute_TgenMtxData },
	{ GE_CMD_BONEMATRIXNUMBER, FLAG_EXECUTE, 0, &SoftGPU::Execute_BoneMtxNum },
	{ GE_CMD_BONEMATRIXDATA, FLAG_EXECUTE, 0, &SoftGPU::Execute_BoneMtxData },

	// Vertex Screen/Texture/Color
	{ GE_CMD_VSCX },
	{ GE_CMD_VSCY },
	{ GE_CMD_VSCZ },
	{ GE_CMD_VTCS },
	{ GE_CMD_VTCT },
	{ GE_CMD_VTCQ },
	{ GE_CMD_VCV },
	{ GE_CMD_VAP, FLAG_EXECUTE, 0, &SoftGPU::Execute_ImmVertexAlphaPrim },
	{ GE_CMD_VFC },
	{ GE_CMD_VSCV },

	// "Missing" commands (gaps in the sequence)
	{ GE_CMD_UNKNOWN_03, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_0D, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_11, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_29, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_34, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_35, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_39, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_4E, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_4F, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_52, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_59, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_5A, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_B6, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_B7, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_D1, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_ED, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_EF, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_FA, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_FB, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_FC, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_FD, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	{ GE_CMD_UNKNOWN_FE, FLAG_EXECUTE, 0, &GPUCommon::Execute_Unknown },
	// Appears to be debugging related or something?  Hit a lot in GoW.
	{ GE_CMD_NOP_FF },
};

SoftGPU::SoftGPU(GraphicsContext *gfxCtx, DrawContext *draw)
	: GPUCommon(gfxCtx, draw)
{
	fb.data = GetPointerWriteOrException(0x44000000); // TODO: correct default address?
	depthbuf.data = GetPointerWriteOrException(0x44000000); // TODO: correct default address?

	memset(softgpuCmdInfo, 0, sizeof(softgpuCmdInfo));

	// Convert the command table to a faster format, and check for dupes.
	std::set<u8> dupeCheck;
	for (size_t i = 0; i < ARRAY_SIZE(softgpuCommandTable); i++) {
		const u8 cmd = softgpuCommandTable[i].cmd;
		if (dupeCheck.find(cmd) != dupeCheck.end()) {
			ERROR_LOG(Log::G3D, "Command table Dupe: %02x (%i)", (int)cmd, (int)cmd);
		} else {
			dupeCheck.insert(cmd);
		}
		softgpuCmdInfo[cmd].flags |= (uint64_t)softgpuCommandTable[i].flags | ((uint64_t)softgpuCommandTable[i].dirty << 8);
		softgpuCmdInfo[cmd].func = softgpuCommandTable[i].func;
		if ((softgpuCmdInfo[cmd].flags & (FLAG_EXECUTE | FLAG_EXECUTEONCHANGE)) && !softgpuCmdInfo[cmd].func) {
			// Can't have FLAG_EXECUTE commands without a function pointer to execute.
			ERROR_LOG(Log::G3D, "Command %02x is flagged to execute and has no function", cmd);
		}
	}
	// Find commands missing from the table.
	for (int i = 0; i < 0xEF; i++) {
		if (dupeCheck.find((u8)i) == dupeCheck.end()) {
			ERROR_LOG(Log::G3D, "Command missing from table: %02x (%i)", i, i);
		}
	}

	memset(vramDirty_, (uint8_t)(SoftGPUVRAMDirty::DIRTY | SoftGPUVRAMDirty::REALLY_DIRTY), sizeof(vramDirty_));
	// TODO: Is there a default?
	displayFramebuf_ = 0;
	displayStride_ = 512;
	displayFormat_ = GE_FORMAT_8888;

	pixel_jit_init();
	sampler_jit_init();
	drawEngine_ = new SoftwareDrawEngine();
	drawEngineCommon_ = &drawEngine_->engine;
	drawEngineCommon_->ops = &soft_draw_ops;
	draw_engine_init(drawEngineCommon_);
	drawEngineCommon_->flushOnParams = false;
	drawEngine_->transformUnit = transform_unit_create();
	draw_engine_config_changed(drawEngineCommon_);

	// Push the initial CLUT buffer in case it's all zero (we push only on change.)
	transform_unit_notify_clut(drawEngine_->transformUnit, clut);

	// No need to flush for simple parameter changes.
	flushOnParams_ = false;

	if (gfxCtx && draw) {
		presentation_ = (presentation_t *)calloc(1, sizeof(presentation_t));
		presentation_set_device(presentation_, draw_);
		presentation_->width = g_CoreParameter.pixelWidth;
		presentation_->height = g_CoreParameter.pixelHeight;
	}

	NotifyConfigChanged();
	NotifyDisplayResized();
	// NotifyRenderResized();  // hopefully not needed here.
}

void SoftGPU::DeviceLost() {
	if (presentation_)
		presentation_set_device(presentation_, nullptr);
	draw_ = nullptr;
	draw_drop(fbTex);
}

void SoftGPU::DeviceRestore(DrawContext *draw) {
	draw_ = draw;
	if (presentation_)
		presentation_set_device(presentation_, draw_);
}

SoftGPU::~SoftGPU() {
	draw_drop(fbTex);

	if (presentation_) {
		presentation_set_device(presentation_, nullptr);
		free(presentation_);
	}
	draw_engine_free(&drawEngine_->engine);
	transform_unit_free(drawEngine_->transformUnit);
	delete drawEngine_;

	sampler_jit_free();
	pixel_jit_free();
}

void SoftGPU::SetDisplayFramebuffer(u32 framebuf, u32 stride, GEBufferFormat format) {
	// Seems like this can point into RAM, but should be VRAM if not in RAM. Zero turns the
	// display off, as sceDisplaySetFrameBuf and the hardware backends have it.
	if (framebuf == 0)
		displayFramebuf_ = 0;
	else
		displayFramebuf_ = (framebuf & 0xFF000000) == 0 ? 0x44000000 | framebuf : framebuf;
	displayStride_ = stride;
	displayFormat_ = format;

}

int g_DarkStalkerStretch;

// With the DarkStalkers hack, the game's stretch blit is skipped and we present its 384x224 source image directly.
static const u32 DS_SOURCE_ADDR = 0x04088000;

static bool DarkStalkersStretchActive(GEBufferFormat displayFormat) {
	return psp_compat_flags()->DarkStalkersPresentHack && displayFormat == GE_FORMAT_5551 && g_DarkStalkerStretch != DS_STRETCH_OFF;
}

// Does the stretch blit we skipped.
static void WriteDarkStalkersDisplay(u8 *out, size_t pitch, int firstRow, int rows, int displayStride) {
	const u16 *src = (const u16 *)GetPointerOrException(DS_SOURCE_ADDR);
	const int srcStride = displayStride == 0 ? 512 : displayStride;
	const int srcX = 64, srcY = 16, srcW = 384, srcH = 224;
	// Same rectangles as the game's own blits (see RectangleFastPath).
	const int dstX = g_DarkStalkerStretch == DS_STRETCH_NORMAL ? 48 : 0;
	const int dstW = g_DarkStalkerStretch == DS_STRETCH_NORMAL ? 384 : 480;

	for (int y = firstRow; y < firstRow + rows; ++y, out += pitch) {
		u32 *dst = (u32 *)out;
		float sy = std::clamp((y + 0.5f) * srcH / 272.0f - 0.5f, 0.0f, (float)(srcH - 1));
		int y0 = (int)sy;
		int y1 = std::min(y0 + 1, srcH - 1);
		float fy = sy - y0;
		const u16 *row0 = src + (srcY + y0) * srcStride + srcX;
		const u16 *row1 = src + (srcY + y1) * srcStride + srcX;
		for (int x = 0; x < 480; ++x) {
			if (x < dstX || x >= dstX + dstW) {
				dst[x] = 0xFF000000;
				continue;
			}
			float sx = std::clamp((x - dstX + 0.5f) * srcW / dstW - 0.5f, 0.0f, (float)(srcW - 1));
			int x0 = (int)sx;
			int x1 = std::min(x0 + 1, srcW - 1);
			float fx = sx - x0;
			const u32 c00 = RGBA5551ToRGBA8888(row0[x0]);
			const u32 c01 = RGBA5551ToRGBA8888(row0[x1]);
			const u32 c10 = RGBA5551ToRGBA8888(row1[x0]);
			const u32 c11 = RGBA5551ToRGBA8888(row1[x1]);
			u32 result = 0xFF000000;
			for (int shift = 0; shift < 24; shift += 8) {
				float top = ((c00 >> shift) & 0xFF) * (1.0f - fx) + ((c01 >> shift) & 0xFF) * fx;
				float bottom = ((c10 >> shift) & 0xFF) * (1.0f - fx) + ((c11 >> shift) & 0xFF) * fx;
				result |= (u32)(top * (1.0f - fy) + bottom * fy + 0.5f) << shift;
			}
			// (red and blue the other way around)
			dst[x] = (result & 0xFF00FF00) | ((result >> 16) & 0xFF) | ((result & 0xFF) << 16);
		}
	}
}

struct DisplayPicture {
	int stride;
	GEBufferFormat format;
};

// Right into where the texture goes.
// TODO: This should probably be converted in a shader instead..
static bool ConvertDisplayPicture(void *user, u8 *dest, const u8 *data, u32 w, u32 h, u32 d, u32 byteStride, u32 sliceByteStride) {
	const DisplayPicture *picture = (const DisplayPicture *)user;
	for (u32 y = 0; y < h; ++y) {
		u32 *line = (u32 *)(dest + y * byteStride);
		const u16 *source = (const u16 *)data + y * picture->stride;
		switch (picture->format) {
		case GE_FORMAT_565:
			ConvertRGB565ToRGBA8888(line, source, w);
			break;
		case GE_FORMAT_5551:
			ConvertRGBA5551ToRGBA8888(line, source, w);
			break;
		case GE_FORMAT_4444:
			ConvertRGBA4444ToRGBA8888(line, source, w);
			break;
		default:
			memset(line, 0, w * 4);
			break;
		}
	}
	return true;
}

// Copies RGBA8 data from RAM to the currently bound render target.
void SoftGPU::CopyToCurrentFboFromDisplayRam(int srcwidth, int srcheight) {
	if (!draw_ || !presentation_)
		return;
	float u0 = 0.0f;
	float u1;
	float v0 = 0.0f;
	float v1 = 1.0f;

	draw_drop(fbTex);

	// For accuracy, try to handle 0 stride - sometimes used.
	if (displayStride_ == 0) {
		srcheight = 1;
		u1 = 1.0f;
	} else {
		u1 = (float)srcwidth / displayStride_;
	}

	TextureDesc desc{};
	desc.type = DRAW_TEX_LINEAR2D;
	desc.format = DATA_FORMAT_R8G8B8A8_UNORM;
	desc.depth = 1;
	desc.mipLevels = 1;
	desc.tag = "SoftGPU";
	bool hasImage = true;
	const u8 *data = nullptr;
	DisplayPicture picture = { (int)displayStride_, displayFormat_ };

	int outputFlags = 0;

	if (DarkStalkersStretchActive(displayFormat_)) {
		data = GetPointerWriteOrException(DS_SOURCE_ADDR);
		bool fillDesc = true;
		if (draw_format_support(draw_, DATA_FORMAT_A1B5G5R5_UNORM_PACK16) & FMT_TEXTURE) {
			// The perfect one.
			desc.format = DATA_FORMAT_A1B5G5R5_UNORM_PACK16;
		} else if ((draw_format_support(draw_, DATA_FORMAT_A1R5G5B5_UNORM_PACK16) & FMT_TEXTURE)) {
			// RB swapped, compensate with a shader.
			desc.format = DATA_FORMAT_A1R5G5B5_UNORM_PACK16;
			outputFlags |= PRESENT_RB_SWIZZLE;
		} else {
			desc.width = srcwidth;
			desc.height = srcheight;
			desc.initDataCallback = ConvertDisplayPicture;
			fillDesc = false;
		}
		if (fillDesc) {
			desc.width = displayStride_ == 0 ? srcwidth : displayStride_;
			desc.height = srcheight;
		}
		u0 = 64.5f / (float)desc.width;
		u1 = 447.5f / (float)desc.width;
		v0 = 16.0f / (float)desc.height;
		v1 = 240.0f / (float)desc.height;
		if (g_DarkStalkerStretch == DS_STRETCH_NORMAL) {
			outputFlags |= PRESENT_PILLARBOX;
		}
	} else if (!IsValidAddress(displayFramebuf_) || srcwidth == 0 || srcheight == 0) {
		hasImage = false;
		u1 = 1.0f;
	} else if (displayFormat_ == GE_FORMAT_8888) {
		data = GetPointerOrException(displayFramebuf_);
		desc.width = displayStride_ == 0 ? srcwidth : displayStride_;
		desc.height = srcheight;
		desc.format = DATA_FORMAT_R8G8B8A8_UNORM;
	} else if (displayFormat_ == GE_FORMAT_5551) {
		data = GetPointerOrException(displayFramebuf_);
		bool fillDesc = true;
		if (draw_format_support(draw_, DATA_FORMAT_A1B5G5R5_UNORM_PACK16) & FMT_TEXTURE) {
			// The perfect one.
			desc.format = DATA_FORMAT_A1B5G5R5_UNORM_PACK16;
		} else if ((draw_format_support(draw_, DATA_FORMAT_A1R5G5B5_UNORM_PACK16) & FMT_TEXTURE)) {
			// RB swapped, compensate with a shader.
			desc.format = DATA_FORMAT_A1R5G5B5_UNORM_PACK16;
			outputFlags |= PRESENT_RB_SWIZZLE;
		} else {
			desc.width = srcwidth;
			desc.height = srcheight;
			desc.initDataCallback = ConvertDisplayPicture;
			u1 = 1.0f;
			fillDesc = false;
		}
		if (fillDesc) {
			desc.width = displayStride_ == 0 ? srcwidth : displayStride_;
			desc.height = srcheight;
		}
	} else {
		data = GetPointerOrException(displayFramebuf_);
		desc.width = srcwidth;
		desc.height = srcheight;
		desc.initDataCallback = ConvertDisplayPicture;
		u1 = 1.0f;
	}
	if (!hasImage) {
		presentation_source_blank(presentation_);
		presentation_->presented = true;
		return;
	}

	desc.initDataUser = &picture;
	desc.initData = &data;
	desc.numInitData = 1;
	fbTex = draw_create_texture(draw_, &desc);

	if (g_Config.iGPUBackend == GPU_BACKEND_OPENGL) {
		outputFlags |= PRESENT_FLIPPED;
	}

	if (!fbTex) {
		presentation_source_blank(presentation_);
		return;
	}
	presentation_source_texture(presentation_, fbTex);
	presentation_prepare(presentation_, outputFlags, u0, v0, u1, v1);
}

void SoftGPU::PrepareCopyDisplayToOutput() {
	transform_unit_flush(drawEngine_->transformUnit);
	// The display always shows 480x272.
	CopyToCurrentFboFromDisplayRam(FB_WIDTH, FB_HEIGHT);
}

void SoftGPU::CopyDisplayToOutput() {
	presentation_copy_to_output(presentation_);
	MarkDirty(displayFramebuf_, displayStride_, 272, displayFormat_, SoftGPUVRAMDirty::CLEAR);
}

void SoftGPU::BeginHostFrame() {
	GPUCommon::BeginHostFrame();
	if (presentation_) {
		presentation_->presented = false;
	}
}

bool SoftGPU::PresentedThisFrame() const {
	return presentation_ ? presentation_->presented : false;
}

void SoftGPU::MarkDirty(uint32_t addr, uint32_t stride, uint32_t height, GEBufferFormat fmt, SoftGPUVRAMDirty value) {
	uint32_t bytes = height * stride * (fmt == GE_FORMAT_8888 ? 4 : 2);
	MarkDirty(addr, bytes, value);
}

void SoftGPU::MarkDirty(uint32_t addr, uint32_t bytes, SoftGPUVRAMDirty value) {
	// Only bother tracking if frameskipping.
	if (g_Config.iFrameSkip == 0)
		return;
	if (!IsVRAMAddress(addr) || !IsVRAMAddress(addr + bytes - 1))
		return;
	if (lastDirtyAddr_ == addr && lastDirtySize_ == bytes && lastDirtyValue_ == value)
		return;

	uint32_t start = ((addr - PSP_GetVidMemBase()) & 0x001FFFFF) >> 10;
	uint32_t end = start + ((bytes + 1023) >> 10);
	if (end > sizeof(vramDirty_)) {
		end = sizeof(vramDirty_);
	}
	if (value == SoftGPUVRAMDirty::CLEAR || value == (SoftGPUVRAMDirty::DIRTY | SoftGPUVRAMDirty::REALLY_DIRTY)) {
		memset(vramDirty_ + start, (uint8_t)value, end - start);
	} else {
		for (uint32_t i = start; i < end; ++i) {
			vramDirty_[i] |= (uint8_t)value;
		}
	}

	lastDirtyAddr_ = addr;
	lastDirtySize_ = bytes;
	lastDirtyValue_ = value;
}

bool SoftGPU::ClearDirty(uint32_t addr, uint32_t stride, uint32_t height, GEBufferFormat fmt, SoftGPUVRAMDirty value) {
	uint32_t bytes = height * stride * (fmt == GE_FORMAT_8888 ? 4 : 2);
	return ClearDirty(addr, bytes, value);
}

bool SoftGPU::ClearDirty(uint32_t addr, uint32_t bytes, SoftGPUVRAMDirty value) {
	if (!IsVRAMAddress(addr) || !IsVRAMAddress(addr + bytes - 1))
		return false;

	uint32_t start = ((addr - PSP_GetVidMemBase()) & 0x001FFFFF) >> 10;
	uint32_t end = start + ((bytes + 1023) >> 10);
	bool result = false;
	for (uint32_t i = start; i < end; ++i) {
		if (vramDirty_[i] & (uint8_t)value) {
			result = true;
			vramDirty_[i] &= ~(uint8_t)value;
		}
	}

	lastDirtyAddr_ = 0;
	lastDirtySize_ = 0;

	return result;
}

void SoftGPU::NotifyRenderResized() {
	// Force the render params to 480x272 so other things work.
	g_CoreParameter.renderWidth = 480;
	g_CoreParameter.renderHeight = 272;
}

void SoftGPU::NotifyDisplayResized() {
	displayResized_ = true;
}

void SoftGPU::CheckDisplayResized() {
	if (displayResized_ && presentation_) {
		presentation_->width = g_CoreParameter.pixelWidth;
		presentation_->height = g_CoreParameter.pixelHeight;
		displayResized_ = false;
	}
}

void SoftGPU::CheckConfigChanged() {
	if (configChanged_) {
		draw_engine_config_changed(drawEngineCommon_);
		configChanged_ = false;
	}
}

void SoftGPU::FastRunLoop(DisplayList &list) {
	const auto *cmdInfo = softgpuCmdInfo;
	int dc = downcount;
	SoftDirty dirty = dirtyFlags_;
	for (; dc > 0; --dc) {
		u32 op = ReadUnchecked_U32(list.pc);
		const u32 cmd = op >> 24;
		const auto &info = cmdInfo[cmd];
		const u32 diff = op ^ gstate.cmdmem[cmd];
		if (diff == 0) {
			if (info.flags & FLAG_EXECUTE) {
				downcount = dc;
				dirtyFlags_ = dirty;
				(this->*info.func)(op, diff);
				dirty = dirtyFlags_;
				dc = downcount;
			}
		} else {
			uint64_t flags = info.flags;
			gstate.cmdmem[cmd] = op;
			dirty |= (SoftDirty)(flags >> 8);
			if (flags & (FLAG_EXECUTE | FLAG_EXECUTEONCHANGE)) {
				downcount = dc;
				dirtyFlags_ = dirty;
				(this->*info.func)(op, diff);
				dirty = dirtyFlags_;
				dc = downcount;
			}
		}
		list.pc += 4;
	}
	downcount = 0;
	dirtyFlags_ = dirty;
}

void SoftGPU::ExecuteOp(u32 op, u32 diff) {
	const u8 cmd = op >> 24;
	const auto info = softgpuCmdInfo[cmd];
	if (diff == 0) {
		if (info.flags & FLAG_EXECUTE)
			(this->*info.func)(op, diff);
	} else {
		dirtyFlags_ |= (SoftDirty)(info.flags >> 8);
		if (info.flags & (FLAG_EXECUTE | FLAG_EXECUTEONCHANGE))
			(this->*info.func)(op, diff);
	}
}

void SoftGPU::Execute_BlockTransferStart(u32 op, u32 diff) {
	u32 srcBasePtr = gstate_transfer_src_address();
	u32 srcStride = gstate_transfer_src_stride();

	u32 dstBasePtr = gstate_transfer_dst_address();
	u32 dstStride = gstate_transfer_dst_stride();

	int srcX = gstate_transfer_src_x();
	int srcY = gstate_transfer_src_y();

	int dstX = gstate_transfer_dst_x();
	int dstY = gstate_transfer_dst_y();

	int width = gstate_transfer_width();
	int height = gstate_transfer_height();

	int bpp = gstate_transfer_bpp();

	// Use height less one to account for width, which can be greater or less than stride.
	const uint32_t src = srcBasePtr + (srcY * srcStride + srcX) * bpp;
	const uint32_t srcSize = (height - 1) * (srcStride + width) * bpp;
	const uint32_t dst = dstBasePtr + (dstY * dstStride + dstX) * bpp;
	const uint32_t dstSize = (height - 1) * (dstStride + width) * bpp;

	// Need to flush both source and target, so we overwrite properly.
	if (IsValidRange(src, srcSize) && IsValidRange(dst, dstSize)) {
		transform_unit_flush_if_overlap(drawEngine_->transformUnit, false, src, srcStride * bpp, width * bpp, height);
		transform_unit_flush_if_overlap(drawEngine_->transformUnit, true, dst, dstStride * bpp, width * bpp, height);
	} else {
		transform_unit_flush(drawEngine_->transformUnit);
	}

	DoBlockTransfer(gstate_c.skipDrawReason);

	// Could theoretically dirty the framebuffer.
	MarkDirty(dst, dstSize, SoftGPUVRAMDirty::DIRTY | SoftGPUVRAMDirty::REALLY_DIRTY);
}

void SoftGPU::Execute_Prim(u32 op, u32 diff) {
	u32 count = op & 0xFFFF;
	// Upper bits are ignored.
	GEPrimitiveType prim = static_cast<GEPrimitiveType>((op >> 16) & 7);
	if (count == 0)
		return;
	FlushImm();

	if (!IsValidAddress(gstate_c.vertexAddr)) {
		ERROR_LOG(Log::G3D, "Software: Bad vertex address %08x!", gstate_c.vertexAddr);
		return;
	}

	const void *verts = GetPointerUnchecked(gstate_c.vertexAddr);
	const void *indices = NULL;

	const u32 vertType = gstate.vertType;
	if ((vertType & GE_VTYPE_IDX_MASK) != GE_VTYPE_IDX_NONE) {
		if (!IsValidAddress(gstate_c.indexAddr)) {
			ERROR_LOG(Log::G3D, "Software: Bad index address %08x!", gstate_c.indexAddr);
			return;
		}
		indices = GetPointerUnchecked(gstate_c.indexAddr);
	}

	cyclesExecuted += EstimatePerVertexCost() * count;
	if (gstate_is_mode_through()) {
		cyclesExecuted += EstimateFillCycles(prim, verts, indices, count, soft_decoder(drawEngine_, vertType), vertType);
	}
	int bytesRead;
	transform_unit_set_dirty(drawEngine_->transformUnit, dirtyFlags_);
	transform_unit_submit(drawEngine_->transformUnit, soft_decoder(drawEngine_, vertType), verts, indices, prim, count, vertType, &bytesRead);
	dirtyFlags_ = transform_unit_get_dirty(drawEngine_->transformUnit);

	SoftGPUVRAMDirty mark = (gstate_c.skipDrawReason & SKIPDRAW_SKIPFRAME) != 0 ? SoftGPUVRAMDirty::DIRTY : SoftGPUVRAMDirty::DIRTY | SoftGPUVRAMDirty::REALLY_DIRTY;
	MarkDirty(gstate_frame_buf_address(), gstate_frame_buf_stride(), gstate_region_y2() + 1, gstate_frame_buf_format(), mark);

	// After drawing, we advance the vertexAddr (when non indexed) or indexAddr (when indexed).
	// Some games rely on this, they don't bother reloading VADDR and IADDR.
	// The VADDR/IADDR registers are NOT updated.
	gstate_c_advance_verts(vertType, count, bytesRead);
}

void SoftGPU::Execute_Bezier(u32 op, u32 diff) {
	// This also make skipping drawing very effective.
	if (gstate_c.skipDrawReason & (SKIPDRAW_SKIPFRAME | SKIPDRAW_NON_DISPLAYED_FB)) {
		// TODO: Should this eat some cycles?  Probably yes.  Not sure if important.
		return;
	}

	if (!IsValidAddress(gstate_c.vertexAddr)) {
		ERROR_LOG(Log::G3D, "Bad vertex address %08x!", gstate_c.vertexAddr);
		return;
	}

	const void *control_points = GetPointerUnchecked(gstate_c.vertexAddr);
	const void *indices = NULL;
	const u32 vertType = gstate.vertType;
	if ((vertType & GE_VTYPE_IDX_MASK) != GE_VTYPE_IDX_NONE) {
		if (!IsValidAddress(gstate_c.indexAddr)) {
			ERROR_LOG(Log::G3D, "Bad index address %08x!", gstate_c.indexAddr);
			return;
		}
		indices = GetPointerUnchecked(gstate_c.indexAddr);
	}

	if ((vertType & GE_VTYPE_MORPHCOUNT_MASK) || vertTypeIsSkinningEnabled(vertType)) {
		DEBUG_LOG(Log::G3D, "Unusual bezier/spline vtype: %08x, morph: %d, bones: %d", vertType, (vertType & GE_VTYPE_MORPHCOUNT_MASK) >> GE_VTYPE_MORPHCOUNT_SHIFT, vertTypeGetNumBoneWeights(vertType));
	}

	curve_t curve;
	curve_init(&curve, op, false);
	curve.ge_exact = true;

	SetDrawType(DRAW_BEZIER, PatchPrimToPrim(curve.prim));

	int bytesRead = 0;
	transform_unit_set_dirty(drawEngine_->transformUnit, dirtyFlags_);
	draw_engine_submit_curve(drawEngineCommon_, control_points, indices, &curve, gstate.vertType, &bytesRead);
	dirtyFlags_ = transform_unit_get_dirty(drawEngine_->transformUnit);

	SoftGPUVRAMDirty mark = (gstate_c.skipDrawReason & SKIPDRAW_SKIPFRAME) != 0 ? SoftGPUVRAMDirty::DIRTY : SoftGPUVRAMDirty::DIRTY | SoftGPUVRAMDirty::REALLY_DIRTY;
	MarkDirty(gstate_frame_buf_address(), gstate_frame_buf_stride(), gstate_region_y2() + 1, gstate_frame_buf_format(), mark);

	// After drawing, we advance pointers - see Execute_Prim which does the same.
	int count = curve.num_points_u * curve.num_points_v;
	gstate_c_advance_verts(vertType, count, bytesRead);
}

void SoftGPU::Execute_Spline(u32 op, u32 diff) {
	// This also make skipping drawing very effective.
	if (gstate_c.skipDrawReason & (SKIPDRAW_SKIPFRAME | SKIPDRAW_NON_DISPLAYED_FB)) {
		// TODO: Should this eat some cycles?  Probably yes.  Not sure if important.
		return;
	}

	if (!IsValidAddress(gstate_c.vertexAddr)) {
		ERROR_LOG(Log::G3D, "Bad vertex address %08x!", gstate_c.vertexAddr);
		return;
	}

	const void *control_points = GetPointerUnchecked(gstate_c.vertexAddr);
	const void *indices = NULL;
	const u32 vertType = gstate.vertType;
	if ((vertType & GE_VTYPE_IDX_MASK) != GE_VTYPE_IDX_NONE) {
		if (!IsValidAddress(gstate_c.indexAddr)) {
			ERROR_LOG(Log::G3D, "Bad index address %08x!", gstate_c.indexAddr);
			return;
		}
		indices = GetPointerUnchecked(gstate_c.indexAddr);
	}

	if ((vertType & GE_VTYPE_MORPHCOUNT_MASK) || vertTypeIsSkinningEnabled(vertType)) {
		DEBUG_LOG(Log::G3D, "Unusual bezier/spline vtype: %08x, morph: %d, bones: %d", vertType, (vertType & GE_VTYPE_MORPHCOUNT_MASK) >> GE_VTYPE_MORPHCOUNT_SHIFT, vertTypeGetNumBoneWeights(vertType));
	}

	curve_t curve;
	curve_init(&curve, op, true);
	curve.ge_exact = true;

	SetDrawType(DRAW_SPLINE, PatchPrimToPrim(curve.prim));

	int bytesRead = 0;
	transform_unit_set_dirty(drawEngine_->transformUnit, dirtyFlags_);
	draw_engine_submit_curve(drawEngineCommon_, control_points, indices, &curve, vertType, &bytesRead);
	dirtyFlags_ = transform_unit_get_dirty(drawEngine_->transformUnit);

	SoftGPUVRAMDirty mark = (gstate_c.skipDrawReason & SKIPDRAW_SKIPFRAME) != 0 ? SoftGPUVRAMDirty::DIRTY : SoftGPUVRAMDirty::DIRTY | SoftGPUVRAMDirty::REALLY_DIRTY;
	MarkDirty(gstate_frame_buf_address(), gstate_frame_buf_stride(), gstate_region_y2() + 1, gstate_frame_buf_format(), mark);

	// After drawing, we advance pointers - see Execute_Prim which does the same.
	int count = curve.num_points_u * curve.num_points_v;
	gstate_c_advance_verts(vertType, count, bytesRead);
}

void SoftGPU::Execute_LoadClut(u32 op, u32 diff) {
	u32 clutAddr = gstate_clut_address();
	// Avoid the hack in getClutLoadBytes() to inaccurately allow more palette data.
	u32 clutTotalBytes = (gstate_clut_load_blocks() & 0x3F) * 32;
	if (clutTotalBytes > 1024)
		clutTotalBytes = 1024;

	// Might be copying drawing into the CLUT, so flush.
	transform_unit_flush_if_overlap(drawEngine_->transformUnit, false, clutAddr, clutTotalBytes, clutTotalBytes, 1);

	bool changed = false;
	if (IsValidAddress(clutAddr)) {
		u32 validSize = ClampValidSizeAt(clutAddr, clutTotalBytes);
		changed = memcmp(clut, GetPointerUnchecked(clutAddr), validSize) != 0;
		if (changed)
			MemcpyFromGuestUnchecked(clut, clutAddr, validSize);
		if (validSize < clutTotalBytes) {
			// Zero out the parts that were outside valid memory.
			memset((u8 *)clut + validSize, 0x00, clutTotalBytes - validSize);
			changed = true;
		}
	} else if (clutAddr != 0) {
		// Some invalid addresses trigger a crash, others fill with zero.  We always fill zero.
		DEBUG_LOG(Log::G3D, "Software: Invalid CLUT address, filling with garbage instead of crashing");
		memset(clut, 0x00, clutTotalBytes);
		changed = true;
	}

	if (changed)
		transform_unit_notify_clut(drawEngine_->transformUnit, clut);
	dirtyFlags_ |= SOFT_DIRTY_SAMPLER_CLUT;
}

void SoftGPU::Execute_FramebufPtr(u32 op, u32 diff) {
	// We assume fb.data won't change while we're drawing.
	if (diff) {
		transform_unit_flush(drawEngine_->transformUnit);
		fb.data = GetPointerWriteUnchecked(gstate_frame_buf_address());
	}
}

void SoftGPU::Execute_FramebufFormat(u32 op, u32 diff) {
	// We should flush, because ranges within bins may change.
	if (diff)
		transform_unit_flush(drawEngine_->transformUnit);
}

void SoftGPU::Execute_TexFlush(u32 op, u32 diff) {
	transform_unit_notify_tex_flush(drawEngine_->transformUnit);
}

void SoftGPU::Execute_ZbufPtr(u32 op, u32 diff) {
	// We assume depthbuf.data won't change while we're drawing.
	if (diff) {
		transform_unit_flush(drawEngine_->transformUnit);
		// For the pointer, ignore memory mirrors.  This also gives some buffer for draws that go outside.
		// TODO: Confirm how wrapping is handled in drawing.  Adjust if we ever handle VRAM mirrors more accurately.
		depthbuf.data = GetPointerWriteOrException(gstate_depth_buf_address() & 0x041FFFF0);
	}
}

void SoftGPU::Execute_VertexType(u32 op, u32 diff) {
	if ((diff & GE_VTYPE_THROUGH_MASK) != 0) {
		// This affects a lot of things, but some don't matter if it's off - so defer to when it's back on.
		dirtyFlags_ |= SOFT_DIRTY_RAST_BASIC | SOFT_DIRTY_PIXEL_BASIC;
		if ((op & GE_VTYPE_THROUGH_MASK) == 0) {
			dirtyFlags_ |= SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_TRANSFORM_VIEWPORT | SOFT_DIRTY_TRANSFORM_FOG;
			dirtyFlags_ |= SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 | SOFT_DIRTY_LIGHT_1 | SOFT_DIRTY_LIGHT_2 | SOFT_DIRTY_LIGHT_3;
			dirtyFlags_ |= SOFT_DIRTY_PIXEL_CACHED;
		}
	}
}

void SoftGPU::Execute_WorldMtxNum(u32 op, u32 diff) {
	// Setting 0xFFFFF0 will reset to 0.
	gstate.worldmtxnum = (GE_CMD_WORLDMATRIXNUMBER << 24) | (op & 0xF);
}

void SoftGPU::Execute_ViewMtxNum(u32 op, u32 diff) {
	gstate.viewmtxnum = (GE_CMD_VIEWMATRIXNUMBER << 24) | (op & 0xF);
}

void SoftGPU::Execute_ProjMtxNum(u32 op, u32 diff) {
	gstate.projmtxnum = (GE_CMD_PROJMATRIXNUMBER << 24) | (op & 0xF);
}

void SoftGPU::Execute_TgenMtxNum(u32 op, u32 diff) {
	gstate.texmtxnum = (GE_CMD_TGENMATRIXNUMBER << 24) | (op & 0xF);
}

void SoftGPU::Execute_BoneMtxNum(u32 op, u32 diff) {
	// Setting any bits outside 0x7F are ignored and resets the internal counter.
	gstate.boneMatrixNumber = (GE_CMD_BONEMATRIXNUMBER << 24) | (op & 0x7F);
}

void SoftGPU::Execute_WorldMtxData(u32 op, u32 diff) {
	int num = gstate.worldmtxnum & 0x00FFFFFF;
	if (num < 12) {
		u32 *target = (u32 *)&gstate.worldMatrix[num];
		u32 newVal = op << 8;
		if (newVal != *target) {
			*target = newVal;
			dirtyFlags_ |= SOFT_DIRTY_TRANSFORM_MATRIX;
			gstate_c_dirty(DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_VIEW_PROJ_MATRIX | DIRTY_CULL_MATRIX);
		}
	}

	// Also update the CPU visible values, which update differently.
	u32 *target = &matrixVisible.all[12 * 8 + (num & 0xF)];
	*target = op & 0x00FFFFFF;

	num++;
	gstate.worldmtxnum = (GE_CMD_WORLDMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.worldmtxdata = GE_CMD_WORLDMATRIXDATA << 24;
}

void SoftGPU::Execute_ViewMtxData(u32 op, u32 diff) {
	int num = gstate.viewmtxnum & 0x00FFFFFF;
	if (num < 12) {
		u32 *target = (u32 *)&gstate.viewMatrix[num];
		u32 newVal = op << 8;
		if (newVal != *target) {
			*target = newVal;
			dirtyFlags_ |= SOFT_DIRTY_TRANSFORM_MATRIX;
			gstate_c_dirty(DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_VIEW_PROJ_MATRIX | DIRTY_CULL_MATRIX);
		}
	}

	// Also update the CPU visible values, which update differently.
	u32 *target = &matrixVisible.all[12 * 8 + 12 + (num & 0xF)];
	*target = op & 0x00FFFFFF;

	num++;
	gstate.viewmtxnum = (GE_CMD_VIEWMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.viewmtxdata = GE_CMD_VIEWMATRIXDATA << 24;
}

void SoftGPU::Execute_ProjMtxData(u32 op, u32 diff) {
	int num = gstate.projmtxnum & 0x00FFFFFF;
	if (num < 16) {
		u32 *target = (u32 *)&gstate.projMatrix[num];
		u32 newVal = op << 8;
		if (newVal != *target) {
			*target = newVal;
			dirtyFlags_ |= SOFT_DIRTY_TRANSFORM_MATRIX;
			gstate_c_dirty(DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_VIEW_PROJ_MATRIX);
		}
	}

	// Also update the CPU visible values, which update differently.
	u32 *target = &matrixVisible.all[12 * 8 + 12 + 12 + (num & 0xF)];
	*target = op & 0x00FFFFFF;

	num++;
	gstate.projmtxnum = (GE_CMD_PROJMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.projmtxdata = GE_CMD_PROJMATRIXDATA << 24;
}

void SoftGPU::Execute_TgenMtxData(u32 op, u32 diff) {
	int num = gstate.texmtxnum & 0x00FFFFFF;
	if (num < 12) {
		u32 *target = (u32 *)&gstate.tgenMatrix[num];
		u32 newVal = op << 8;
		if (newVal != *target) {
			*target = newVal;
			// This is mainly used in vertex read, but also affects if we enable texture projection.
			dirtyFlags_ |= SOFT_DIRTY_RAST_TEX;
		}
	}

	// Doesn't wrap to any other matrix.
	if ((num & 0xF) < 12) {
		matrixVisible.tgen[num & 0xF] = op & 0x00FFFFFF;
	}

	num++;
	gstate.texmtxnum = (GE_CMD_TGENMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.texmtxdata = GE_CMD_TGENMATRIXDATA << 24;
}

void SoftGPU::Execute_BoneMtxData(u32 op, u32 diff) {
	int num = gstate.boneMatrixNumber & 0x00FFFFFF;

	if (num < 96) {
		u32 *target = (u32 *)&gstate.boneMatrix[num];
		u32 newVal = op << 8;
		// No dirtying, we read bone data during vertex read.
		*target = newVal;
	}

	// Also update the CPU visible values, which update differently.
	u32 *target = &matrixVisible.all[(num & 0x7F)];
	*target = op & 0x00FFFFFF;

	num++;
	gstate.boneMatrixNumber = (GE_CMD_BONEMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.boneMatrixData  = GE_CMD_BONEMATRIXDATA << 24;
}

static void CopyMatrix24(u32_le *result, const u32 *mtx, u32 count, u32 cmdbits) {
	for (u32 i = 0; i < count; ++i) {
		result[i] = mtx[i] | cmdbits;
	}
}

bool SoftGPU::GetMatrix24(GEMatrixType type, u32_le *result, u32 cmdbits) {
	switch (type) {
	case GE_MTX_BONE0:
	case GE_MTX_BONE1:
	case GE_MTX_BONE2:
	case GE_MTX_BONE3:
	case GE_MTX_BONE4:
	case GE_MTX_BONE5:
	case GE_MTX_BONE6:
	case GE_MTX_BONE7:
		CopyMatrix24(result, matrixVisible.bone + (type - GE_MTX_BONE0) * 12, 12, cmdbits);
		break;
	case GE_MTX_TEXGEN:
		CopyMatrix24(result, matrixVisible.tgen, 12, cmdbits);
		break;
	case GE_MTX_WORLD:
		CopyMatrix24(result, matrixVisible.world, 12, cmdbits);
		break;
	case GE_MTX_VIEW:
		CopyMatrix24(result, matrixVisible.view, 12, cmdbits);
		break;
	case GE_MTX_PROJECTION:
		CopyMatrix24(result, matrixVisible.proj, 16, cmdbits);
		break;
	default:
		return false;
	}
	return true;
}

void SoftGPU::ResetMatrices() {
	GPUCommon::ResetMatrices();
	dirtyFlags_ |= SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_RAST_TEX;
}

void SoftGPU::Execute_ImmVertexAlphaPrim(u32 op, u32 diff) {
	GPUCommon::Execute_ImmVertexAlphaPrim(op, diff);
	// We won't flush as often as hardware renderers, so we want to flush right away.
	FlushImm();
}

void SoftGPU::Execute_Call(u32 op, u32 diff) {
	const u32 target = gstate_c_relative_address(op & 0x00FFFFFC);
	if (!IsValidAddress(target)) {
		ERROR_LOG(Log::G3D, "CALL to illegal address %08x - ignoring! data=%06x", target, op & 0x00FFFFFF);
		if (g_Config.bIgnoreBadMemAccess) {
			return;
		}
		gpuState = GPUSTATE_ERROR;
		downcount = 0;
		return;
	}

	const u32 retval = currentList->pc + 4;
	if (currentList->stackptr == ARRAY_SIZE(currentList->stack)) {
		ERROR_LOG(Log::G3D, "CALL: Stack full!");
	} else {
		auto &stackEntry = currentList->stack[currentList->stackptr++];
		stackEntry.pc = retval;
		stackEntry.offsetAddr = gstate_c.offsetAddr;
		// The base address is NOT saved/restored for a regular call.
		UpdatePC(currentList->pc, target - 4);
		currentList->pc = target - 4;	// pc will be increased after we return, counteract that
	}
}

void SoftGPU::FinishDeferred() {
	// Need to flush before going back to CPU, so drawing is appropriately visible. Not at a stall: the list
	// isn't done, and games that build theirs as they go (Wipeout Pure) stall a hundred times a frame. Syncs,
	// the display, and memory copies, sets and transfers that overlap the queued drawing still flush.
	if (gpuState == GPUSTATE_STALL)
		return;
	transform_unit_flush(drawEngine_->transformUnit);
}

void SoftGPU::FlushPendingDrawing() {
	transform_unit_flush(drawEngine_->transformUnit);
}

int SoftGPU::ListSync(int listid, int mode) {
	// Take this as a cue that we need to finish drawing.
	transform_unit_flush(drawEngine_->transformUnit);
	return GPUCommon::ListSync(listid, mode);
}

u32 SoftGPU::DrawSync(int mode) {
	// Take this as a cue that we need to finish drawing.
	transform_unit_flush(drawEngine_->transformUnit);
	return GPUCommon::DrawSync(mode);
}

void SoftGPU::InvalidateCache(u32 addr, int size, GPUInvalidationType type)
{
	// Nothing to invalidate.
}

void SoftGPU::PerformWriteFormattedFromMemory(u32 addr, int size, int width, GEBufferFormat format)
{
	// Nothing to update, but remember it for EstimateFillCycles.
	NoteVideoRange(addr, (u32)size);
}

bool SoftGPU::PerformMemoryCopy(u32 dest, u32 src, int size, int flags) {
	// Drawing can still be queued after a list stalled (FinishDeferred).
	transform_unit_flush_if_overlap(drawEngine_->transformUnit, false, src, size, size, 1);
	transform_unit_flush_if_overlap(drawEngine_->transformUnit, true, dest, size, size, 1);
	InvalidateCache(dest, size, GPU_INVALIDATE_HINT);
	// Let's just be safe.
	MarkDirty(dest, size, SoftGPUVRAMDirty::DIRTY | SoftGPUVRAMDirty::REALLY_DIRTY);
	return false;
}

bool SoftGPU::PerformMemorySet(u32 dest, u8 v, int size)
{
	transform_unit_flush_if_overlap(drawEngine_->transformUnit, true, dest, size, size, 1);
	InvalidateCache(dest, size, GPU_INVALIDATE_HINT);
	// Let's just be safe.
	MarkDirty(dest, size, SoftGPUVRAMDirty::DIRTY | SoftGPUVRAMDirty::REALLY_DIRTY);
	return false;
}

bool SoftGPU::PerformReadbackToMemory(u32 dest, int size)
{
	transform_unit_flush_if_overlap(drawEngine_->transformUnit, false, dest, size, size, 1);
	InvalidateCache(dest, size, GPU_INVALIDATE_HINT);
	return false;
}

bool SoftGPU::PerformWriteColorFromMemory(u32 dest, int size)
{
	transform_unit_flush_if_overlap(drawEngine_->transformUnit, true, dest, size, size, 1);
	InvalidateCache(dest, size, GPU_INVALIDATE_HINT);
	return false;
}

bool SoftGPU::PerformWriteStencilFromMemory(u32 dest, int size, int flags)
{
	return false;
}

bool SoftGPU::FramebufferDirty() {
	if (g_Config.iFrameSkip != 0) {
		return ClearDirty(displayFramebuf_, displayStride_, 272, displayFormat_, SoftGPUVRAMDirty::DIRTY);
	}
	return true;
}

bool SoftGPU::FramebufferReallyDirty() {
	if (g_Config.iFrameSkip != 0) {
		return ClearDirty(displayFramebuf_, displayStride_, 272, displayFormat_, SoftGPUVRAMDirty::REALLY_DIRTY);
	}
	return true;
}

void SoftGPU::WriteDisplay(u8 *dst, size_t pitch, int firstRow, int rows) {
	transform_unit_flush(drawEngine_->transformUnit);
	if (IsValidAddress(displayFramebuf_) && DarkStalkersStretchActive(displayFormat_)) {
		WriteDarkStalkersDisplay(dst, pitch, firstRow, rows, displayStride_);
		return;
	}

	const int bpp = displayFormat_ == GE_FORMAT_8888 ? 4 : 2;
	const size_t srcPitch = (size_t)displayStride_ * bpp;
	const bool valid = IsValidRange(displayFramebuf_, (u32)(displayStride_ * (FB_HEIGHT - 1) + FB_WIDTH) * bpp);
	const u8 *src = valid ? GetPointerUnchecked(displayFramebuf_) + firstRow * srcPitch : nullptr;
	for (int y = 0; y < rows; y++, dst += pitch) {
		if (!valid) {
			memset(dst, 0, FB_WIDTH * sizeof(u32));
			continue;
		}
		switch (displayFormat_) {
		case GE_FORMAT_565: ConvertRGB565ToBGRA8888((u32 *)dst, (const u16 *)src, FB_WIDTH); break;
		case GE_FORMAT_5551: ConvertRGBA5551ToBGRA8888((u32 *)dst, (const u16 *)src, FB_WIDTH); break;
		case GE_FORMAT_4444: ConvertRGBA4444ToBGRA8888((u32 *)dst, (const u16 *)src, FB_WIDTH); break;
		default: ConvertBGRA8888ToRGBA8888((u32 *)dst, (const u32 *)src, FB_WIDTH); break;
		}
		src += srcPitch;
	}
}

