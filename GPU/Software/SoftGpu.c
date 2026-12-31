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

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/Data/Convert/ColorConv.h"
#include "Common/LogC.h"
#include "Common/LogOnce.h"
#include "Common/MemoryUtil.h"
#include "Core/CompatFlags.h"
#include "Core/Config.h"
#include "Core/MemMapC.h"
#include "Core/System.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/PresentationCommon.h"
#include "GPU/Common/SplineCommon.h"
#include "GPU/Common/TextureDecoder.h"
#include "GPU/GPUCommon.h"
#include "GPU/Software/DrawPixel.h"
#include "GPU/Software/Rasterizer.h"
#include "GPU/Software/RasterizerRectangle.h"
#include "GPU/Software/Sampler.h"
#include "GPU/Software/SoftDirty.h"
#include "GPU/Software/SoftGpu.h"
#include "GPU/Software/TransformUnit.h"

#define FB_WIDTH 480
#define FB_HEIGHT 272

uint8_t clut[1024];
soft_buffer_t fb;
soft_buffer_t depthbuf;

typedef struct soft_draw_engine
{
	draw_engine_t engine;
	TransformUnit *transformUnit;
} soft_draw_engine_t;

typedef struct soft_gpu
{
	gpu_common_t base;
	soft_draw_engine_t drawEngine;
	struct presentation *presentation; /* NULL if the frontend takes the pictures out of memory */
	DrawTexture *fbTex;

	SoftDirty dirtyFlags;

	/* Where was drawn, by KB of VRAM, if frames are skipped; and the last of it that was marked */
	u8 vramDirty[2048];
	u32 lastDirtyAddr;
	u32 lastDirtySize;
	u8 lastDirtyValue;

	u32 displayFramebuf;
	u32 displayStride;
	GEBufferFormat displayFormat;
} soft_gpu_t;

/* Of vramDirty */
enum
{
	VRAM_CLEAR = 0,
	VRAM_DIRTY = 1,
	VRAM_REALLY_DIRTY = 2
};

static VertexDecoder *soft_decoder(soft_draw_engine_t *de, u32 vtype)
{
	return draw_engine_decoder(&de->engine, GetVertTypeID(vtype, gstate_uv_gen_mode()));
}

static void soft_flush(draw_engine_t *de)
{
	transform_unit_flush(((soft_draw_engine_t *)de)->transformUnit);
}

static void soft_submit(draw_engine_t *de, const void *verts, const void *inds, GEPrimitiveType prim, int vertexCount, u32 vertTypeID, int *bytesRead)
{
	soft_draw_engine_t *soft = (soft_draw_engine_t *)de;

	transform_unit_submit(soft->transformUnit, soft_decoder(soft, vertTypeID), verts, inds, prim, vertexCount, vertTypeID, bytesRead);
}

static void soft_submit_imm(draw_engine_t *de, GEPrimitiveType prim, const TransformedVertex *buffer, int vertexCount, int cullMode, bool continuation)
{
	TransformUnit *transformUnit = ((soft_draw_engine_t *)de)->transformUnit;
	uint32_t vertTypeID = GetVertTypeID(gstate.vertType | GE_VTYPE_POS_FLOAT, gstate_uv_gen_mode());
	const VertexDecoder *dec = soft_decoder((soft_draw_engine_t *)de, vertTypeID);

	int flipCull = cullMode != (int)gstate_cull_mode() ? 1 : 0;
	uint32_t xScale;
	uint32_t xCenter;
	uint32_t yScale;
	uint32_t yCenter;
	uint32_t zScale;
	uint32_t zCenter;
	int i;
	/* TODO: For now, just setting all dirty. */
	transform_unit_set_dirty(transformUnit, SOFT_DIRTY_EVERYTHING);
	gstate.cullmode ^= flipCull;

	/* TODO: This is a bit ugly.  Should bypass when clipping... */
	xScale = gstate.viewportxscale;
	xCenter = gstate.viewportxcenter;
	yScale = gstate.viewportyscale;
	yCenter = gstate.viewportycenter;
	zScale = gstate.viewportzscale;
	zCenter = gstate.viewportzcenter;

	/* Force scale to 1 and center to zero. */
	gstate.viewportxscale = (GE_CMD_VIEWPORTXSCALE << 24) | 0x3F8000;
	gstate.viewportxcenter = (GE_CMD_VIEWPORTXCENTER << 24) | 0x000000;
	gstate.viewportyscale = (GE_CMD_VIEWPORTYSCALE << 24) | 0x3F8000;
	gstate.viewportycenter = (GE_CMD_VIEWPORTYCENTER << 24) | 0x000000;
	/* Z we scale to 65535 for neg z clipping. */
	gstate.viewportzscale = (GE_CMD_VIEWPORTZSCALE << 24) | 0x477FFF;
	gstate.viewportzcenter = (GE_CMD_VIEWPORTZCENTER << 24) | 0x000000;

	/* Before we start, submit 0 prims to reset the prev prim type.
	 * Following submits will always be KEEP_PREVIOUS. */
	if (!continuation)
		transform_unit_submit(transformUnit, dec, NULL, NULL, prim, 0, vertTypeID, NULL);

	for (i = 0; i < vertexCount; i++)
	{
		ClipVertexData vert;

		memcpy(vert.clippos, buffer[i].pos, sizeof(vert.clippos));
		vert.v.tex[0] = buffer[i].u;
		vert.v.tex[1] = buffer[i].v;
		vert.v.tex[2] = buffer[i].uv_w;
		if (gstate_is_mode_through())
		{
			vert.v.tex[0] *= gstate_texture_width(0);
			vert.v.tex[1] *= gstate_texture_height(0);
		}
		else
		{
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
	/* TODO: Should really clear, but a bunch of values are forced so we this is safest. */
	transform_unit_set_dirty(transformUnit, SOFT_DIRTY_EVERYTHING);
}

static const draw_engine_ops_t soft_draw_ops = { soft_flush, soft_submit, soft_submit_imm, NULL, NULL, NULL, NULL };

static void soft_execute(gpu_common_t *g, u32 op, u32 diff);
static void soft_block_transfer(gpu_common_t *g, u32 op, u32 diff);
static void soft_prim(gpu_common_t *g, u32 op, u32 diff);
static void soft_bezier(gpu_common_t *g, u32 op, u32 diff);
static void soft_spline(gpu_common_t *g, u32 op, u32 diff);
static void soft_load_clut(gpu_common_t *g, u32 op, u32 diff);
static void soft_framebuf_ptr(gpu_common_t *g, u32 op, u32 diff);
static void soft_framebuf_format(gpu_common_t *g, u32 op, u32 diff);
static void soft_tex_flush(gpu_common_t *g, u32 op, u32 diff);
static void soft_zbuf_ptr(gpu_common_t *g, u32 op, u32 diff);
static void soft_vertex_type(gpu_common_t *g, u32 op, u32 diff);
static void soft_world_matrix_number(gpu_common_t *g, u32 op, u32 diff);
static void soft_view_matrix_number(gpu_common_t *g, u32 op, u32 diff);
static void soft_proj_matrix_number(gpu_common_t *g, u32 op, u32 diff);
static void soft_tgen_matrix_number(gpu_common_t *g, u32 op, u32 diff);
static void soft_bone_matrix_number(gpu_common_t *g, u32 op, u32 diff);
static void soft_world_matrix_data(gpu_common_t *g, u32 op, u32 diff);
static void soft_view_matrix_data(gpu_common_t *g, u32 op, u32 diff);
static void soft_proj_matrix_data(gpu_common_t *g, u32 op, u32 diff);
static void soft_tgen_matrix_data(gpu_common_t *g, u32 op, u32 diff);
static void soft_bone_matrix_data(gpu_common_t *g, u32 op, u32 diff);
static void soft_imm_vertex(gpu_common_t *g, u32 op, u32 diff);
static void soft_call(gpu_common_t *g, u32 op, u32 diff);

static void mark_dirty_rows(gpu_common_t *g, uint32_t addr, uint32_t stride, uint32_t height, GEBufferFormat fmt, u8 value);
static void mark_dirty(gpu_common_t *g, uint32_t addr, uint32_t bytes, u8 value);
static bool clear_dirty(gpu_common_t *g, uint32_t addr, uint32_t bytes, u8 value);

/* Software uses a different one, because dirty flags and execute funcs are a bit different. */
static const gpu_command_entry_t soft_commands[] = {
	{ GE_CMD_OFFSETADDR, FLAG_EXECUTE, 0, gpu_exec_offset_addr },
	{ GE_CMD_ORIGIN, FLAG_EXECUTE | FLAG_READS_PC, 0, gpu_exec_origin },
	{ GE_CMD_JUMP, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, gpu_exec_jump },
	{ GE_CMD_CALL, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, soft_call },
	{ GE_CMD_RET, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, gpu_exec_ret },
	{ GE_CMD_END, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, gpu_exec_end },
	{ GE_CMD_VADDR, FLAG_EXECUTE, 0, gpu_exec_vaddr },
	{ GE_CMD_IADDR, FLAG_EXECUTE, 0, gpu_exec_iaddr },
	{ GE_CMD_BJUMP, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, gpu_exec_bjump },
	{ GE_CMD_BOUNDINGBOX, FLAG_EXECUTE, 0, gpu_exec_bounding_box },

	{ GE_CMD_PRIM, FLAG_EXECUTE, 0, soft_prim },
	{ GE_CMD_BEZIER, FLAG_EXECUTE, 0, soft_bezier },
	{ GE_CMD_SPLINE, FLAG_EXECUTE, 0, soft_spline },

	/* Vertex type affects a number of things, mainly because of through. */
	{ GE_CMD_VERTEXTYPE, FLAG_EXECUTEONCHANGE, SOFT_DIRTY_TRANSFORM_BASIC, soft_vertex_type },

	{ GE_CMD_LOADCLUT, FLAG_EXECUTE, 0, soft_load_clut },

	/* These two are actually processed in CMD_END, no flush needed. */
	{ GE_CMD_SIGNAL, 0, 0, NULL },
	{ GE_CMD_FINISH, 0, 0, NULL },

	/* Changes that dirty the framebuffer or depthbuffer pointer/size. */
	{ GE_CMD_FRAMEBUFPTR, FLAG_EXECUTEONCHANGE, SOFT_DIRTY_BINNER_RANGE, soft_framebuf_ptr },
	{ GE_CMD_FRAMEBUFWIDTH, FLAG_EXECUTEONCHANGE, SOFT_DIRTY_BINNER_RANGE | SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED, soft_framebuf_ptr },
	{ GE_CMD_FRAMEBUFPIXFORMAT, FLAG_EXECUTEONCHANGE, SOFT_DIRTY_BINNER_RANGE | SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_STENCIL | SOFT_DIRTY_PIXEL_WRITEMASK, soft_framebuf_format },
	{ GE_CMD_ZBUFPTR, FLAG_EXECUTEONCHANGE, SOFT_DIRTY_BINNER_RANGE, soft_zbuf_ptr },
	{ GE_CMD_ZBUFWIDTH, FLAG_EXECUTEONCHANGE, SOFT_DIRTY_BINNER_RANGE | SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED, soft_zbuf_ptr },

	{ GE_CMD_FOGCOLOR, 0, SOFT_DIRTY_PIXEL_CACHED, NULL },
	{ GE_CMD_FOG1, 0, SOFT_DIRTY_TRANSFORM_FOG, NULL },
	{ GE_CMD_FOG2, 0, SOFT_DIRTY_TRANSFORM_FOG, NULL },

	{ GE_CMD_CLEARMODE, 0, SOFT_DIRTY_TRANSFORM_BASIC | SOFT_DIRTY_RAST_BASIC | SOFT_DIRTY_RAST_TEX | SOFT_DIRTY_SAMPLER_BASIC | SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_ALPHA | SOFT_DIRTY_PIXEL_STENCIL | SOFT_DIRTY_PIXEL_CACHED | SOFT_DIRTY_BINNER_RANGE | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXTUREMAPENABLE, 0, SOFT_DIRTY_SAMPLER_BASIC | SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_RAST_TEX | SOFT_DIRTY_TRANSFORM_BASIC | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_FOGENABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED | SOFT_DIRTY_TRANSFORM_BASIC | SOFT_DIRTY_TRANSFORM_FOG | SOFT_DIRTY_TRANSFORM_MATRIX, NULL },
	{ GE_CMD_TEXMODE, 0, SOFT_DIRTY_SAMPLER_BASIC | SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_RAST_TEX, NULL },
	/* Currently this doesn't affect any state, but maybe it should. */
	{ GE_CMD_TEXSHADELS, 0, SOFT_DIRTY_TRANSFORM_BASIC, NULL },
	{ GE_CMD_SHADEMODE, 0, SOFT_DIRTY_RAST_BASIC, NULL },
	{ GE_CMD_TEXFUNC, 0, SOFT_DIRTY_SAMPLER_BASIC, NULL },
	{ GE_CMD_COLORTEST, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED, NULL },
	{ GE_CMD_ALPHATESTENABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_ALPHA, NULL },
	{ GE_CMD_COLORTESTENABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED, NULL },
	{ GE_CMD_COLORTESTMASK, 0, SOFT_DIRTY_PIXEL_CACHED, NULL },

	{ GE_CMD_REVERSENORMAL, 0, SOFT_DIRTY_TRANSFORM_BASIC, NULL },
	{ GE_CMD_LIGHTINGENABLE, 0, SOFT_DIRTY_TRANSFORM_BASIC | SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 | SOFT_DIRTY_LIGHT_1 | SOFT_DIRTY_LIGHT_2 | SOFT_DIRTY_LIGHT_3, NULL },
	{ GE_CMD_LIGHTENABLE0, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LIGHTENABLE1, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LIGHTENABLE2, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LIGHTENABLE3, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_3, NULL },
	{ GE_CMD_LIGHTTYPE0, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LIGHTTYPE1, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LIGHTTYPE2, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LIGHTTYPE3, 0, SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_LIGHT_3, NULL },
	{ GE_CMD_MATERIALUPDATE, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL, NULL },

	{ GE_CMD_LIGHTMODE, 0, SOFT_DIRTY_LIGHT_BASIC, NULL },

	{ GE_CMD_TEXFILTER, 0, SOFT_DIRTY_SAMPLER_BASIC | SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_RAST_TEX, NULL },
	{ GE_CMD_TEXWRAP, 0, SOFT_DIRTY_SAMPLER_BASIC, NULL },

	{ GE_CMD_ALPHATEST, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_ALPHA, NULL },
	{ GE_CMD_COLORREF, 0, SOFT_DIRTY_PIXEL_CACHED, NULL },
	{ GE_CMD_TEXENVCOLOR, 0, SOFT_DIRTY_PIXEL_CACHED, NULL },

	/* Currently, this is not part of state, just read on vertex processing. */
	{ GE_CMD_CULL, 0, 0, NULL },
	{ GE_CMD_CULLFACEENABLE, 0, 0, NULL },

	{ GE_CMD_DITHERENABLE, 0, SOFT_DIRTY_PIXEL_BASIC, NULL },
	{ GE_CMD_STENCILOP, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_STENCIL, NULL },
	{ GE_CMD_STENCILTEST, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_STENCIL, NULL },
	{ GE_CMD_STENCILTESTENABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_STENCIL, NULL },
	{ GE_CMD_ALPHABLENDENABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_ALPHA, NULL },
	{ GE_CMD_BLENDMODE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_ALPHA, NULL },
	{ GE_CMD_BLENDFIXEDA, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_ALPHA | SOFT_DIRTY_PIXEL_CACHED, NULL },
	{ GE_CMD_BLENDFIXEDB, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_ALPHA | SOFT_DIRTY_PIXEL_CACHED, NULL },
	{ GE_CMD_MASKRGB, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_WRITEMASK, NULL },
	{ GE_CMD_MASKALPHA, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_WRITEMASK, NULL },
	{ GE_CMD_ZTEST, 0, SOFT_DIRTY_PIXEL_BASIC, NULL },
	{ GE_CMD_ZTESTENABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_BINNER_RANGE | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_ZWRITEDISABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_BINNER_RANGE | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_LOGICOP, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED, NULL },
	{ GE_CMD_LOGICOPENABLE, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED, NULL },

	{ GE_CMD_TEXMAPMODE, 0, SOFT_DIRTY_TRANSFORM_BASIC | SOFT_DIRTY_RAST_TEX, NULL },

	/* These are read on every draw, no need for dirtying or flushing. */
	{ GE_CMD_TEXSCALEU, 0, SOFT_DIRTY_TRANSFORM_BASIC, NULL },
	{ GE_CMD_TEXSCALEV, 0, SOFT_DIRTY_TRANSFORM_BASIC, NULL },
	{ GE_CMD_TEXOFFSETU, 0, SOFT_DIRTY_TRANSFORM_BASIC, NULL },
	{ GE_CMD_TEXOFFSETV, 0, SOFT_DIRTY_TRANSFORM_BASIC, NULL },

	{ GE_CMD_TEXSIZE0, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXSIZE1, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXSIZE2, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXSIZE3, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXSIZE4, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXSIZE5, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXSIZE6, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXSIZE7, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXFORMAT, 0, SOFT_DIRTY_SAMPLER_BASIC | SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXLEVEL, 0, SOFT_DIRTY_RAST_TEX, NULL },
	{ GE_CMD_TEXLODSLOPE, 0, SOFT_DIRTY_RAST_TEX, NULL },
	{ GE_CMD_TEXADDR0, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXADDR1, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXADDR2, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXADDR3, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXADDR4, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXADDR5, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXADDR6, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXADDR7, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXBUFWIDTH0, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXBUFWIDTH1, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXBUFWIDTH2, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXBUFWIDTH3, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXBUFWIDTH4, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXBUFWIDTH5, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXBUFWIDTH6, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },
	{ GE_CMD_TEXBUFWIDTH7, 0, SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_BINNER_OVERLAP, NULL },

	{ GE_CMD_CLUTADDR, 0, 0, NULL },
	{ GE_CMD_CLUTADDRUPPER, 0, 0, NULL },
	{ GE_CMD_CLUTFORMAT, 0, SOFT_DIRTY_SAMPLER_BASIC, NULL },

	/* Morph weights. TODO: Remove precomputation? */
	{ GE_CMD_MORPHWEIGHT0, FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },
	{ GE_CMD_MORPHWEIGHT1, FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },
	{ GE_CMD_MORPHWEIGHT2, FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },
	{ GE_CMD_MORPHWEIGHT3, FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },
	{ GE_CMD_MORPHWEIGHT4, FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },
	{ GE_CMD_MORPHWEIGHT5, FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },
	{ GE_CMD_MORPHWEIGHT6, FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },
	{ GE_CMD_MORPHWEIGHT7, FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },

	/* No state of flushing required for patch parameters, currently. */
	{ GE_CMD_PATCHDIVISION, 0, 0, NULL },
	{ GE_CMD_PATCHPRIMITIVE, 0, 0, NULL },
	{ GE_CMD_PATCHFACING, 0, 0, NULL },
	{ GE_CMD_PATCHCULLENABLE, 0, 0, NULL },

	/* Can probably ignore this one as we don't support AA lines. */
	{ GE_CMD_ANTIALIASENABLE, 0, SOFT_DIRTY_RAST_BASIC, NULL },

	/* Viewport and offset for positions. */
	{ GE_CMD_OFFSETX, 0, SOFT_DIRTY_RAST_OFFSET, NULL },
	{ GE_CMD_OFFSETY, 0, SOFT_DIRTY_RAST_OFFSET, NULL },
	{ GE_CMD_VIEWPORTXSCALE, 0, SOFT_DIRTY_TRANSFORM_VIEWPORT, NULL },
	{ GE_CMD_VIEWPORTYSCALE, 0, SOFT_DIRTY_TRANSFORM_VIEWPORT, NULL },
	{ GE_CMD_VIEWPORTXCENTER, 0, SOFT_DIRTY_TRANSFORM_VIEWPORT, NULL },
	{ GE_CMD_VIEWPORTYCENTER, 0, SOFT_DIRTY_TRANSFORM_VIEWPORT, NULL },
	{ GE_CMD_VIEWPORTZSCALE, 0, SOFT_DIRTY_TRANSFORM_VIEWPORT, NULL },
	{ GE_CMD_VIEWPORTZCENTER, 0, SOFT_DIRTY_TRANSFORM_VIEWPORT, NULL },
	{ GE_CMD_DEPTHCLIPENABLE, 0, SOFT_DIRTY_TRANSFORM_BASIC, NULL },

	/* Z clipping. */
	{ GE_CMD_MINZ, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED, NULL },
	{ GE_CMD_MAXZ, 0, SOFT_DIRTY_PIXEL_BASIC | SOFT_DIRTY_PIXEL_CACHED, NULL },

	/* Region doesn't seem to affect scissor or anything.
	 * As long as REGION1 is zero, REGION2 is effectively another scissor. */
	{ GE_CMD_REGION1, 0, SOFT_DIRTY_BINNER_RANGE, NULL },
	{ GE_CMD_REGION2, 0, SOFT_DIRTY_BINNER_RANGE, NULL },

	/* Scissor, only used by the binner. */
	{ GE_CMD_SCISSOR1, 0, SOFT_DIRTY_BINNER_RANGE, NULL },
	{ GE_CMD_SCISSOR2, 0, SOFT_DIRTY_BINNER_RANGE, NULL },

	/* Lighting base colors. */
	{ GE_CMD_AMBIENTCOLOR, 0, SOFT_DIRTY_LIGHT_MATERIAL, NULL },
	{ GE_CMD_AMBIENTALPHA, 0, SOFT_DIRTY_LIGHT_MATERIAL, NULL },
	{ GE_CMD_MATERIALDIFFUSE, 0, SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 | SOFT_DIRTY_LIGHT_1 | SOFT_DIRTY_LIGHT_2 | SOFT_DIRTY_LIGHT_3, NULL },
	/* Not currently state, but maybe should be. */
	{ GE_CMD_MATERIALEMISSIVE, 0, 0, NULL },
	{ GE_CMD_MATERIALAMBIENT, 0, SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 | SOFT_DIRTY_LIGHT_1 | SOFT_DIRTY_LIGHT_2 | SOFT_DIRTY_LIGHT_3, NULL },
	{ GE_CMD_MATERIALALPHA, 0, SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 | SOFT_DIRTY_LIGHT_1 | SOFT_DIRTY_LIGHT_2 | SOFT_DIRTY_LIGHT_3, NULL },
	{ GE_CMD_MATERIALSPECULAR, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 | SOFT_DIRTY_LIGHT_1 | SOFT_DIRTY_LIGHT_2 | SOFT_DIRTY_LIGHT_3, NULL },
	{ GE_CMD_MATERIALSPECULARCOEF, 0, SOFT_DIRTY_LIGHT_BASIC, NULL },

	{ GE_CMD_LX0, 0, SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LY0, 0, SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LZ0, 0, SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LX1, 0, SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LY1, 0, SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LZ1, 0, SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LX2, 0, SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LY2, 0, SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LZ2, 0, SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LX3, 0, SOFT_DIRTY_LIGHT_3, NULL },
	{ GE_CMD_LY3, 0, SOFT_DIRTY_LIGHT_3, NULL },
	{ GE_CMD_LZ3, 0, SOFT_DIRTY_LIGHT_3, NULL },

	{ GE_CMD_LDX0, 0, SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LDY0, 0, SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LDZ0, 0, SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LDX1, 0, SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LDY1, 0, SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LDZ1, 0, SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LDX2, 0, SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LDY2, 0, SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LDZ2, 0, SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LDX3, 0, SOFT_DIRTY_LIGHT_3, NULL },
	{ GE_CMD_LDY3, 0, SOFT_DIRTY_LIGHT_3, NULL },
	{ GE_CMD_LDZ3, 0, SOFT_DIRTY_LIGHT_3, NULL },

	{ GE_CMD_LKA0, 0, SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LKB0, 0, SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LKC0, 0, SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LKA1, 0, SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LKB1, 0, SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LKC1, 0, SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LKA2, 0, SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LKB2, 0, SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LKC2, 0, SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LKA3, 0, SOFT_DIRTY_LIGHT_3, NULL },
	{ GE_CMD_LKB3, 0, SOFT_DIRTY_LIGHT_3, NULL },
	{ GE_CMD_LKC3, 0, SOFT_DIRTY_LIGHT_3, NULL },

	{ GE_CMD_LKS0, 0, SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LKS1, 0, SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LKS2, 0, SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LKS3, 0, SOFT_DIRTY_LIGHT_3, NULL },

	{ GE_CMD_LKO0, 0, SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LKO1, 0, SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LKO2, 0, SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LKO3, 0, SOFT_DIRTY_LIGHT_3, NULL },

	/* Specific light colors. */
	{ GE_CMD_LAC0, 0, SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LDC0, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LSC0, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0, NULL },
	{ GE_CMD_LAC1, 0, SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LDC1, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LSC1, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_1, NULL },
	{ GE_CMD_LAC2, 0, SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LDC2, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LSC2, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_2, NULL },
	{ GE_CMD_LAC3, 0, SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_3, NULL },
	{ GE_CMD_LDC3, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_3, NULL },
	{ GE_CMD_LSC3, 0, SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_3, NULL },

	{ GE_CMD_TEXFLUSH, FLAG_EXECUTE, 0, soft_tex_flush },

	/* These are currently ignored, but might do flushing later. */
	{ GE_CMD_TEXSYNC, 0, 0, NULL },

	/* These are just nop or part of other later commands. */
	{ GE_CMD_NOP, 0, 0, NULL },
	{ GE_CMD_BASE, 0, 0, NULL },
	{ GE_CMD_TRANSFERSRC, 0, 0, NULL },
	{ GE_CMD_TRANSFERSRCW, 0, 0, NULL },
	{ GE_CMD_TRANSFERDST, 0, 0, NULL },
	{ GE_CMD_TRANSFERDSTW, 0, 0, NULL },
	{ GE_CMD_TRANSFERSRCPOS, 0, 0, NULL },
	{ GE_CMD_TRANSFERDSTPOS, 0, 0, NULL },
	{ GE_CMD_TRANSFERSIZE, 0, 0, NULL },

	/* This will flush if necessary. */
	{ GE_CMD_TRANSFERSTART, FLAG_EXECUTE | FLAG_READS_PC, 0, soft_block_transfer },

	/* We cache the dither matrix, but the values affect little. */
	{ GE_CMD_DITH0, 0, SOFT_DIRTY_PIXEL_DITHER, NULL },
	{ GE_CMD_DITH1, 0, SOFT_DIRTY_PIXEL_DITHER, NULL },
	{ GE_CMD_DITH2, 0, SOFT_DIRTY_PIXEL_DITHER, NULL },
	{ GE_CMD_DITH3, 0, SOFT_DIRTY_PIXEL_DITHER, NULL },

	{ GE_CMD_WORLDMATRIXNUMBER, FLAG_EXECUTE, 0, soft_world_matrix_number },
	{ GE_CMD_WORLDMATRIXDATA, FLAG_EXECUTE, 0, soft_world_matrix_data },
	{ GE_CMD_VIEWMATRIXNUMBER, FLAG_EXECUTE, 0, soft_view_matrix_number },
	{ GE_CMD_VIEWMATRIXDATA, FLAG_EXECUTE, 0, soft_view_matrix_data },
	{ GE_CMD_PROJMATRIXNUMBER, FLAG_EXECUTE, 0, soft_proj_matrix_number },
	{ GE_CMD_PROJMATRIXDATA, FLAG_EXECUTE, 0, soft_proj_matrix_data },
	/* Currently not state. */
	{ GE_CMD_TGENMATRIXNUMBER, FLAG_EXECUTE, 0, soft_tgen_matrix_number },
	{ GE_CMD_TGENMATRIXDATA, FLAG_EXECUTE, 0, soft_tgen_matrix_data },
	{ GE_CMD_BONEMATRIXNUMBER, FLAG_EXECUTE, 0, soft_bone_matrix_number },
	{ GE_CMD_BONEMATRIXDATA, FLAG_EXECUTE, 0, soft_bone_matrix_data },

	/* Vertex Screen/Texture/Color */
	{ GE_CMD_VSCX, 0, 0, NULL },
	{ GE_CMD_VSCY, 0, 0, NULL },
	{ GE_CMD_VSCZ, 0, 0, NULL },
	{ GE_CMD_VTCS, 0, 0, NULL },
	{ GE_CMD_VTCT, 0, 0, NULL },
	{ GE_CMD_VTCQ, 0, 0, NULL },
	{ GE_CMD_VCV, 0, 0, NULL },
	{ GE_CMD_VAP, FLAG_EXECUTE, 0, soft_imm_vertex },
	{ GE_CMD_VFC, 0, 0, NULL },
	{ GE_CMD_VSCV, 0, 0, NULL },

	/* "Missing" commands (gaps in the sequence) */
	{ GE_CMD_UNKNOWN_03, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_0D, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_11, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_29, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_34, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_35, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_39, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_4E, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_4F, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_52, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_59, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_5A, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_B6, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_B7, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_D1, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_ED, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_EF, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_FA, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_FB, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_FC, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_FD, FLAG_EXECUTE, 0, gpu_exec_unknown },
	{ GE_CMD_UNKNOWN_FE, FLAG_EXECUTE, 0, gpu_exec_unknown },
	/* Appears to be debugging related or something?  Hit a lot in GoW. */
	{ GE_CMD_NOP_FF, 0, 0, NULL },
};

static gpu_command_t commands[256];

static void soft_destroy(gpu_common_t *g)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	draw_drop(s->fbTex);
	if (s->presentation)
	{
		presentation_set_device(s->presentation, NULL);
		free(s->presentation);
	}
	draw_engine_free(&s->drawEngine.engine);
	transform_unit_free(s->drawEngine.transformUnit);
	sampler_jit_free();
	pixel_jit_free();
	gpu_common_free(g);
	FreeAlignedMemory(s);
}

static void soft_begin_frame(gpu_common_t *g)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	if (g->configChanged)
	{
		draw_engine_config_changed(g->drawEngine);
		g->configChanged = false;
	}
	if (!s->presentation)
		return;
	if (g->displayResized)
	{
		s->presentation->width = g_CoreParameter.pixelWidth;
		s->presentation->height = g_CoreParameter.pixelHeight;
		g->displayResized = false;
	}
	s->presentation->presented = false;
}

static void soft_end_frame(gpu_common_t *g)
{
	if (g->draw)
		draw_invalidate(g->draw);
}

/* What was drawn has to be in memory, before the game looks at it. */
static void soft_sync(gpu_common_t *g)
{
	transform_unit_flush(((soft_gpu_t *)g)->drawEngine.transformUnit);
}

static void soft_matrices_changed(gpu_common_t *g)
{
	((soft_gpu_t *)g)->dirtyFlags |= SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_RAST_TEX;
}

static void soft_render_resized(gpu_common_t *g)
{
	/* Force the render params to 480x272 so other things work. */
	g_CoreParameter.renderWidth = 480;
	g_CoreParameter.renderHeight = 272;
}

static bool soft_presented(const gpu_common_t *g)
{
	const soft_gpu_t *s = (const soft_gpu_t *)g;

	return s->presentation && s->presentation->presented;
}

static void soft_device_lost(gpu_common_t *g)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	if (s->presentation)
		presentation_set_device(s->presentation, NULL);
	g->draw = NULL;
	draw_drop(s->fbTex);
}

static void soft_device_restore(gpu_common_t *g, DrawContext *draw)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	g->draw = draw;
	if (s->presentation)
		presentation_set_device(s->presentation, g->draw);
}

static void soft_set_display(gpu_common_t *g, u32 framebuf, u32 stride, GEBufferFormat format)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	/* Seems like this can point into RAM, but should be VRAM if not in RAM. Zero turns the
	 * display off, as sceDisplaySetFrameBuf and the hardware backends have it. */
	if (framebuf == 0)
		s->displayFramebuf = 0;
	else
		s->displayFramebuf = (framebuf & 0xFF000000) == 0 ? 0x44000000 | framebuf : framebuf;
	s->displayStride = stride;
	s->displayFormat = format;
}

int g_DarkStalkerStretch;

/* With the DarkStalkers hack, the game's stretch blit is skipped and we present its 384x224 source image directly. */
static const u32 DS_SOURCE_ADDR = 0x04088000;

static bool DarkStalkersStretchActive(GEBufferFormat displayFormat)
{
	return psp_compat_flags()->DarkStalkersPresentHack && displayFormat == GE_FORMAT_5551 && g_DarkStalkerStretch != DS_STRETCH_OFF;
}

/* Does the stretch blit we skipped. */
static void WriteDarkStalkersDisplay(u8 *out, size_t pitch, int firstRow, int rows, int displayStride)
{
	const u16 *src = (const u16 *)GetPointerOrException(DS_SOURCE_ADDR);
	const int srcStride = displayStride == 0 ? 512 : displayStride;
	const int srcX = 64, srcY = 16, srcW = 384, srcH = 224;
	/* Same rectangles as the game's own blits (see RectangleFastPath). */
	const int dstX = g_DarkStalkerStretch == DS_STRETCH_NORMAL ? 48 : 0;
	const int dstW = g_DarkStalkerStretch == DS_STRETCH_NORMAL ? 384 : 480;
	int y;

	for (y = firstRow; y < firstRow + rows; ++y, out += pitch)
	{
		u32 *dst = (u32 *)out;
		float sy = MIN(MAX((y + 0.5f) * srcH / 272.0f - 0.5f, 0.0f), (float)(srcH - 1));
		int y0 = (int)sy;
		int y1 = MIN(y0 + 1, srcH - 1);
		float fy = sy - y0;
		const u16 *row0 = src + (srcY + y0) * srcStride + srcX;
		const u16 *row1 = src + (srcY + y1) * srcStride + srcX;
		int x;

		for (x = 0; x < 480; ++x)
		{
			float sx;
			int x0;
			int x1;
			float fx;
			u32 c00;
			u32 c01;
			u32 c10;
			u32 c11;
			u32 result;
			int shift;

			if (x < dstX || x >= dstX + dstW)
			{
				dst[x] = 0xFF000000;
				continue;
			}
			sx = MIN(MAX((x - dstX + 0.5f) * srcW / dstW - 0.5f, 0.0f), (float)(srcW - 1));
			x0 = (int)sx;
			x1 = MIN(x0 + 1, srcW - 1);
			fx = sx - x0;
			c00 = RGBA5551ToRGBA8888(row0[x0]);
			c01 = RGBA5551ToRGBA8888(row0[x1]);
			c10 = RGBA5551ToRGBA8888(row1[x0]);
			c11 = RGBA5551ToRGBA8888(row1[x1]);
			result = 0xFF000000;
			for (shift = 0; shift < 24; shift += 8)
			{
				float upper = ((c00 >> shift) & 0xFF) * (1.0f - fx) + ((c01 >> shift) & 0xFF) * fx;
				float lower = ((c10 >> shift) & 0xFF) * (1.0f - fx) + ((c11 >> shift) & 0xFF) * fx;

				result |= (u32)(upper * (1.0f - fy) + lower * fy + 0.5f) << shift;
			}
			/* (red and blue the other way around) */
			dst[x] = (result & 0xFF00FF00) | ((result >> 16) & 0xFF) | ((result & 0xFF) << 16);
		}
	}
}

typedef struct DisplayPicture
{
	int stride;
	GEBufferFormat format;
} DisplayPicture;

/* Right into where the texture goes.
 * TODO: This should probably be converted in a shader instead.. */
static bool ConvertDisplayPicture(void *user, u8 *dest, const u8 *data, u32 w, u32 h, u32 d, u32 byteStride, u32 sliceByteStride)
{
	const DisplayPicture *picture = (const DisplayPicture *)user;
	u32 y;

	for (y = 0; y < h; ++y)
	{
		u32 *line = (u32 *)(dest + y * byteStride);
		const u16 *source = (const u16 *)data + y * picture->stride;

		switch (picture->format)
		{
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

/* Copies RGBA8 data from RAM to the currently bound render target. */
static void present_vram(gpu_common_t *g, int srcwidth, int srcheight)
{
	soft_gpu_t *s = (soft_gpu_t *)g;
	float u0;
	float u1;
	float v0;
	float v1;
	TextureDesc desc;
	bool hasImage;
	const u8 *data;
	DisplayPicture picture;
	int outputFlags;

	if (!g->draw || !s->presentation)
		return;
	u0 = 0.0f;
	v0 = 0.0f;
	v1 = 1.0f;

	draw_drop(s->fbTex);

	/* For accuracy, try to handle 0 stride - sometimes used. */
	if (s->displayStride == 0)
	{
		srcheight = 1;
		u1 = 1.0f;
	}
	else
	{
		u1 = (float)srcwidth / s->displayStride;
	}

	memset(&desc, 0, sizeof(desc));
	desc.type = DRAW_TEX_LINEAR2D;
	desc.format = DATA_FORMAT_R8G8B8A8_UNORM;
	desc.depth = 1;
	desc.mipLevels = 1;
	desc.tag = "SoftGPU";
	hasImage = true;
	data = NULL;
	picture.stride = (int)s->displayStride;
	picture.format = s->displayFormat;

	outputFlags = 0;

	if (DarkStalkersStretchActive(s->displayFormat))
	{
		bool fillDesc;

		data = GetPointerWriteOrException(DS_SOURCE_ADDR);
		fillDesc = true;
		if (draw_format_support(g->draw, DATA_FORMAT_A1B5G5R5_UNORM_PACK16) & FMT_TEXTURE)
		{
			/* The perfect one. */
			desc.format = DATA_FORMAT_A1B5G5R5_UNORM_PACK16;
		}
		else if ((draw_format_support(g->draw, DATA_FORMAT_A1R5G5B5_UNORM_PACK16) & FMT_TEXTURE))
		{
			/* RB swapped, compensate with a shader. */
			desc.format = DATA_FORMAT_A1R5G5B5_UNORM_PACK16;
			outputFlags |= PRESENT_RB_SWIZZLE;
		}
		else
		{
			desc.width = srcwidth;
			desc.height = srcheight;
			desc.initDataCallback = ConvertDisplayPicture;
			fillDesc = false;
		}
		if (fillDesc)
		{
			desc.width = s->displayStride == 0 ? srcwidth : (int)s->displayStride;
			desc.height = srcheight;
		}
		u0 = 64.5f / (float)desc.width;
		u1 = 447.5f / (float)desc.width;
		v0 = 16.0f / (float)desc.height;
		v1 = 240.0f / (float)desc.height;
		if (g_DarkStalkerStretch == DS_STRETCH_NORMAL)
			outputFlags |= PRESENT_PILLARBOX;
	}
	else if (!IsValidAddress(s->displayFramebuf) || srcwidth == 0 || srcheight == 0)
	{
		hasImage = false;
		u1 = 1.0f;
	}
	else if (s->displayFormat == GE_FORMAT_8888)
	{
		data = GetPointerOrException(s->displayFramebuf);
		desc.width = s->displayStride == 0 ? srcwidth : (int)s->displayStride;
		desc.height = srcheight;
		desc.format = DATA_FORMAT_R8G8B8A8_UNORM;
	}
	else if (s->displayFormat == GE_FORMAT_5551)
	{
		bool fillDesc;

		data = GetPointerOrException(s->displayFramebuf);
		fillDesc = true;
		if (draw_format_support(g->draw, DATA_FORMAT_A1B5G5R5_UNORM_PACK16) & FMT_TEXTURE)
		{
			/* The perfect one. */
			desc.format = DATA_FORMAT_A1B5G5R5_UNORM_PACK16;
		}
		else if ((draw_format_support(g->draw, DATA_FORMAT_A1R5G5B5_UNORM_PACK16) & FMT_TEXTURE))
		{
			/* RB swapped, compensate with a shader. */
			desc.format = DATA_FORMAT_A1R5G5B5_UNORM_PACK16;
			outputFlags |= PRESENT_RB_SWIZZLE;
		}
		else
		{
			desc.width = srcwidth;
			desc.height = srcheight;
			desc.initDataCallback = ConvertDisplayPicture;
			u1 = 1.0f;
			fillDesc = false;
		}
		if (fillDesc)
		{
			desc.width = s->displayStride == 0 ? srcwidth : (int)s->displayStride;
			desc.height = srcheight;
		}
	}
	else
	{
		data = GetPointerOrException(s->displayFramebuf);
		desc.width = srcwidth;
		desc.height = srcheight;
		desc.initDataCallback = ConvertDisplayPicture;
		u1 = 1.0f;
	}
	if (!hasImage)
	{
		presentation_source_blank(s->presentation);
		s->presentation->presented = true;
		return;
	}

	desc.initDataUser = &picture;
	desc.initData = &data;
	desc.numInitData = 1;
	s->fbTex = draw_create_texture(g->draw, &desc);

	if (g_Config.iGPUBackend == GPU_BACKEND_OPENGL)
		outputFlags |= PRESENT_FLIPPED;

	if (!s->fbTex)
	{
		presentation_source_blank(s->presentation);
		return;
	}
	presentation_source_texture(s->presentation, s->fbTex);
	presentation_prepare(s->presentation, outputFlags, u0, v0, u1, v1);
}

static void soft_prepare_display(gpu_common_t *g)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	transform_unit_flush(s->drawEngine.transformUnit);
	/* The display always shows 480x272. */
	present_vram(g, FB_WIDTH, FB_HEIGHT);
}

static void soft_show_display(gpu_common_t *g)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	presentation_copy_to_output(s->presentation);
	mark_dirty_rows(g, s->displayFramebuf, s->displayStride, 272, s->displayFormat, VRAM_CLEAR);
}

static void mark_dirty_rows(gpu_common_t *g, uint32_t addr, uint32_t stride, uint32_t height, GEBufferFormat fmt, u8 value)
{
	uint32_t bytes = height * stride * (fmt == GE_FORMAT_8888 ? 4 : 2);

	mark_dirty(g, addr, bytes, value);
}

static void mark_dirty(gpu_common_t *g, uint32_t addr, uint32_t bytes, u8 value)
{
	soft_gpu_t *s = (soft_gpu_t *)g;
	uint32_t start;
	uint32_t end;
	uint32_t i;

	/* Only bother tracking if frameskipping. */
	if (g_Config.iFrameSkip == 0)
		return;
	if (!IsVRAMAddress(addr) || !IsVRAMAddress(addr + bytes - 1))
		return;
	if (s->lastDirtyAddr == addr && s->lastDirtySize == bytes && s->lastDirtyValue == value)
		return;

	start = ((addr - PSP_GetVidMemBase()) & 0x001FFFFF) >> 10;
	end = start + ((bytes + 1023) >> 10);
	if (end > sizeof(s->vramDirty))
		end = sizeof(s->vramDirty);
	if (value == VRAM_CLEAR || value == (VRAM_DIRTY | VRAM_REALLY_DIRTY))
		memset(s->vramDirty + start, value, end - start);
	else
		for (i = start; i < end; ++i)
			s->vramDirty[i] |= value;

	s->lastDirtyAddr = addr;
	s->lastDirtySize = bytes;
	s->lastDirtyValue = value;
}

static bool clear_dirty_rows(gpu_common_t *g, uint32_t addr, uint32_t stride, uint32_t height, GEBufferFormat fmt, u8 value)
{
	uint32_t bytes = height * stride * (fmt == GE_FORMAT_8888 ? 4 : 2);

	return clear_dirty(g, addr, bytes, value);
}

static bool clear_dirty(gpu_common_t *g, uint32_t addr, uint32_t bytes, u8 value)
{
	soft_gpu_t *s = (soft_gpu_t *)g;
	uint32_t start;
	uint32_t end;
	bool result;
	uint32_t i;

	if (!IsVRAMAddress(addr) || !IsVRAMAddress(addr + bytes - 1))
		return false;

	start = ((addr - PSP_GetVidMemBase()) & 0x001FFFFF) >> 10;
	end = start + ((bytes + 1023) >> 10);
	result = false;
	for (i = start; i < end; ++i)
	{
		if (s->vramDirty[i] & value)
		{
			result = true;
			s->vramDirty[i] &= ~value;
		}
	}

	s->lastDirtyAddr = 0;
	s->lastDirtySize = 0;

	return result;
}

static void soft_run(gpu_common_t *g, DisplayList *list)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	int dc = g->downcount;
	SoftDirty dirty = s->dirtyFlags;

	for (; dc > 0; --dc)
	{
		u32 op = ReadUnchecked_U32(list->pc);
		const u32 cmd = op >> 24;
		const gpu_command_t *info = &commands[cmd];
		const u32 diff = op ^ gstate.cmdmem[cmd];

		if (diff == 0)
		{
			if (info->flags & FLAG_EXECUTE)
			{
				g->downcount = dc;
				s->dirtyFlags = dirty;
				info->func(g, op, diff);
				dirty = s->dirtyFlags;
				dc = g->downcount;
			}
		}
		else
		{
			uint64_t flags = info->flags;

			gstate.cmdmem[cmd] = op;
			dirty |= (SoftDirty)(flags >> 8);
			if (flags & (FLAG_EXECUTE | FLAG_EXECUTEONCHANGE))
			{
				g->downcount = dc;
				s->dirtyFlags = dirty;
				info->func(g, op, diff);
				dirty = s->dirtyFlags;
				dc = g->downcount;
			}
		}
		list->pc += 4;
	}
	g->downcount = 0;
	s->dirtyFlags = dirty;
}

static void soft_execute(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	const u8 cmd = op >> 24;
	const gpu_command_t info = commands[cmd];

	if (diff == 0)
	{
		if (info.flags & FLAG_EXECUTE)
			info.func(g, op, diff);
	}
	else
	{
		s->dirtyFlags |= (SoftDirty)(info.flags >> 8);
		if (info.flags & (FLAG_EXECUTE | FLAG_EXECUTEONCHANGE))
			info.func(g, op, diff);
	}
}

static void soft_block_transfer(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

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

	/* Use height less one to account for width, which can be greater or less than stride. */
	const uint32_t src = srcBasePtr + (srcY * srcStride + srcX) * bpp;
	const uint32_t srcSize = (height - 1) * (srcStride + width) * bpp;
	const uint32_t dst = dstBasePtr + (dstY * dstStride + dstX) * bpp;
	const uint32_t dstSize = (height - 1) * (dstStride + width) * bpp;

	/* Need to flush both source and target, so we overwrite properly. */
	if (IsValidRange(src, srcSize) && IsValidRange(dst, dstSize))
	{
		transform_unit_flush_if_overlap(s->drawEngine.transformUnit, false, src, srcStride * bpp, width * bpp, height);
		transform_unit_flush_if_overlap(s->drawEngine.transformUnit, true, dst, dstStride * bpp, width * bpp, height);
	}
	else
	{
		transform_unit_flush(s->drawEngine.transformUnit);
	}

	gpu_block_transfer(g, gstate_c.skipDrawReason);

	/* Could theoretically dirty the framebuffer. */
	mark_dirty(g, dst, dstSize, VRAM_DIRTY | VRAM_REALLY_DIRTY);
}

static void soft_prim(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	u32 count = op & 0xFFFF;
	/* Upper bits are ignored. */
	GEPrimitiveType prim = (GEPrimitiveType)((op >> 16) & 7);
	const void *verts;
	const void *indices;
	u32 vertType;
	int bytesRead;
	u8 mark;

	if (count == 0)
		return;
	gpu_flush_imm(g);

	if (!IsValidAddress(gstate_c.vertexAddr))
	{
		ERROR_LOG(LOG_G3D, "Software: Bad vertex address %08x!", gstate_c.vertexAddr);
		return;
	}

	verts = GetPointerUnchecked(gstate_c.vertexAddr);
	indices = NULL;

	vertType = gstate.vertType;
	if ((vertType & GE_VTYPE_IDX_MASK) != GE_VTYPE_IDX_NONE)
	{
		if (!IsValidAddress(gstate_c.indexAddr))
		{
			ERROR_LOG(LOG_G3D, "Software: Bad index address %08x!", gstate_c.indexAddr);
			return;
		}
		indices = GetPointerUnchecked(gstate_c.indexAddr);
	}

	g->cyclesExecuted += gpu_vertex_cost() * count;
	if (gstate_is_mode_through())
		g->cyclesExecuted += gpu_fill_cycles(g, prim, verts, indices, count, soft_decoder(&s->drawEngine, vertType), vertType);
	transform_unit_set_dirty(s->drawEngine.transformUnit, s->dirtyFlags);
	transform_unit_submit(s->drawEngine.transformUnit, soft_decoder(&s->drawEngine, vertType), verts, indices, prim, count, vertType, &bytesRead);
	s->dirtyFlags = transform_unit_get_dirty(s->drawEngine.transformUnit);

	mark = (gstate_c.skipDrawReason & SKIPDRAW_SKIPFRAME) != 0 ? VRAM_DIRTY : VRAM_DIRTY | VRAM_REALLY_DIRTY;
	mark_dirty_rows(g, gstate_frame_buf_address(), gstate_frame_buf_stride(), gstate_region_y2() + 1, gstate_frame_buf_format(), mark);

	/* After drawing, we advance the vertexAddr (when non indexed) or indexAddr (when indexed).
	 * Some games rely on this, they don't bother reloading VADDR and IADDR.
	 * The VADDR/IADDR registers are NOT updated. */
	gstate_c_advance_verts(vertType, count, bytesRead);
}

static void soft_bezier(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;
	const void *control_points;
	const void *indices;
	u32 vertType;
	curve_t curve;
	int bytesRead;
	u8 mark;
	int count;

	/* This also make skipping drawing very effective. */
	if (gstate_c.skipDrawReason & (SKIPDRAW_SKIPFRAME | SKIPDRAW_NON_DISPLAYED_FB))
	{
		/* TODO: Should this eat some cycles?  Probably yes.  Not sure if important. */
		return;
	}

	if (!IsValidAddress(gstate_c.vertexAddr))
	{
		ERROR_LOG(LOG_G3D, "Bad vertex address %08x!", gstate_c.vertexAddr);
		return;
	}

	control_points = GetPointerUnchecked(gstate_c.vertexAddr);
	indices = NULL;
	vertType = gstate.vertType;
	if ((vertType & GE_VTYPE_IDX_MASK) != GE_VTYPE_IDX_NONE)
	{
		if (!IsValidAddress(gstate_c.indexAddr))
		{
			ERROR_LOG(LOG_G3D, "Bad index address %08x!", gstate_c.indexAddr);
			return;
		}
		indices = GetPointerUnchecked(gstate_c.indexAddr);
	}

	if ((vertType & GE_VTYPE_MORPHCOUNT_MASK) || vertTypeIsSkinningEnabled(vertType))
		DEBUG_LOG(LOG_G3D, "Unusual bezier/spline vtype: %08x, morph: %d, bones: %d", vertType, (vertType & GE_VTYPE_MORPHCOUNT_MASK) >> GE_VTYPE_MORPHCOUNT_SHIFT, vertTypeGetNumBoneWeights(vertType));

	curve_init(&curve, op, false);
	curve.ge_exact = true;

	gpu_set_draw_type(g, DRAW_BEZIER, PatchPrimToPrim(curve.prim));

	bytesRead = 0;
	transform_unit_set_dirty(s->drawEngine.transformUnit, s->dirtyFlags);
	draw_engine_submit_curve(g->drawEngine, control_points, indices, &curve, gstate.vertType, &bytesRead);
	s->dirtyFlags = transform_unit_get_dirty(s->drawEngine.transformUnit);

	mark = (gstate_c.skipDrawReason & SKIPDRAW_SKIPFRAME) != 0 ? VRAM_DIRTY : VRAM_DIRTY | VRAM_REALLY_DIRTY;
	mark_dirty_rows(g, gstate_frame_buf_address(), gstate_frame_buf_stride(), gstate_region_y2() + 1, gstate_frame_buf_format(), mark);

	/* After drawing, we advance pointers - see soft_prim() which does the same. */
	count = curve.num_points_u * curve.num_points_v;
	gstate_c_advance_verts(vertType, count, bytesRead);
}

static void soft_spline(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;
	const void *control_points;
	const void *indices;
	u32 vertType;
	curve_t curve;
	int bytesRead;
	u8 mark;
	int count;

	/* This also make skipping drawing very effective. */
	if (gstate_c.skipDrawReason & (SKIPDRAW_SKIPFRAME | SKIPDRAW_NON_DISPLAYED_FB))
	{
		/* TODO: Should this eat some cycles?  Probably yes.  Not sure if important. */
		return;
	}

	if (!IsValidAddress(gstate_c.vertexAddr))
	{
		ERROR_LOG(LOG_G3D, "Bad vertex address %08x!", gstate_c.vertexAddr);
		return;
	}

	control_points = GetPointerUnchecked(gstate_c.vertexAddr);
	indices = NULL;
	vertType = gstate.vertType;
	if ((vertType & GE_VTYPE_IDX_MASK) != GE_VTYPE_IDX_NONE)
	{
		if (!IsValidAddress(gstate_c.indexAddr))
		{
			ERROR_LOG(LOG_G3D, "Bad index address %08x!", gstate_c.indexAddr);
			return;
		}
		indices = GetPointerUnchecked(gstate_c.indexAddr);
	}

	if ((vertType & GE_VTYPE_MORPHCOUNT_MASK) || vertTypeIsSkinningEnabled(vertType))
		DEBUG_LOG(LOG_G3D, "Unusual bezier/spline vtype: %08x, morph: %d, bones: %d", vertType, (vertType & GE_VTYPE_MORPHCOUNT_MASK) >> GE_VTYPE_MORPHCOUNT_SHIFT, vertTypeGetNumBoneWeights(vertType));

	curve_init(&curve, op, true);
	curve.ge_exact = true;

	gpu_set_draw_type(g, DRAW_SPLINE, PatchPrimToPrim(curve.prim));

	bytesRead = 0;
	transform_unit_set_dirty(s->drawEngine.transformUnit, s->dirtyFlags);
	draw_engine_submit_curve(g->drawEngine, control_points, indices, &curve, vertType, &bytesRead);
	s->dirtyFlags = transform_unit_get_dirty(s->drawEngine.transformUnit);

	mark = (gstate_c.skipDrawReason & SKIPDRAW_SKIPFRAME) != 0 ? VRAM_DIRTY : VRAM_DIRTY | VRAM_REALLY_DIRTY;
	mark_dirty_rows(g, gstate_frame_buf_address(), gstate_frame_buf_stride(), gstate_region_y2() + 1, gstate_frame_buf_format(), mark);

	/* After drawing, we advance pointers - see soft_prim() which does the same. */
	count = curve.num_points_u * curve.num_points_v;
	gstate_c_advance_verts(vertType, count, bytesRead);
}

static void soft_load_clut(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	u32 clutAddr = gstate_clut_address();
	/* Avoid the hack in getClutLoadBytes() to inaccurately allow more palette data. */
	u32 clutTotalBytes = (gstate_clut_load_blocks() & 0x3F) * 32;
	bool changed;

	if (clutTotalBytes > 1024)
		clutTotalBytes = 1024;

	/* Might be copying drawing into the CLUT, so flush. */
	transform_unit_flush_if_overlap(s->drawEngine.transformUnit, false, clutAddr, clutTotalBytes, clutTotalBytes, 1);

	changed = false;
	if (IsValidAddress(clutAddr))
	{
		u32 validSize = ClampValidSizeAt(clutAddr, clutTotalBytes);

		changed = memcmp(clut, GetPointerUnchecked(clutAddr), validSize) != 0;
		if (changed)
			MemcpyFromGuestUnchecked(clut, clutAddr, validSize);
		if (validSize < clutTotalBytes)
		{
			/* Zero out the parts that were outside valid memory. */
			memset((u8 *)clut + validSize, 0x00, clutTotalBytes - validSize);
			changed = true;
		}
	}
	else if (clutAddr != 0)
	{
		/* Some invalid addresses trigger a crash, others fill with zero.  We always fill zero. */
		DEBUG_LOG(LOG_G3D, "Software: Invalid CLUT address, filling with garbage instead of crashing");
		memset(clut, 0x00, clutTotalBytes);
		changed = true;
	}

	if (changed)
		transform_unit_notify_clut(s->drawEngine.transformUnit, clut);
	s->dirtyFlags |= SOFT_DIRTY_SAMPLER_CLUT;
}

static void soft_framebuf_ptr(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	/* We assume fb.data won't change while we're drawing. */
	if (diff)
	{
		transform_unit_flush(s->drawEngine.transformUnit);
		fb.data = GetPointerWriteUnchecked(gstate_frame_buf_address());
	}
}

static void soft_framebuf_format(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	/* We should flush, because ranges within bins may change. */
	if (diff)
		transform_unit_flush(s->drawEngine.transformUnit);
}

static void soft_tex_flush(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	transform_unit_notify_tex_flush(s->drawEngine.transformUnit);
}

static void soft_zbuf_ptr(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	/* We assume depthbuf.data won't change while we're drawing. */
	if (diff)
	{
		transform_unit_flush(s->drawEngine.transformUnit);
		/* For the pointer, ignore memory mirrors.  This also gives some buffer for draws that go outside.
		 * TODO: Confirm how wrapping is handled in drawing.  Adjust if we ever handle VRAM mirrors more accurately. */
		depthbuf.data = GetPointerWriteOrException(gstate_depth_buf_address() & 0x041FFFF0);
	}
}

static void soft_vertex_type(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	if ((diff & GE_VTYPE_THROUGH_MASK) != 0)
	{
		/* This affects a lot of things, but some don't matter if it's off - so defer to when it's back on. */
		s->dirtyFlags |= SOFT_DIRTY_RAST_BASIC | SOFT_DIRTY_PIXEL_BASIC;
		if ((op & GE_VTYPE_THROUGH_MASK) == 0)
		{
			s->dirtyFlags |= SOFT_DIRTY_TRANSFORM_MATRIX | SOFT_DIRTY_TRANSFORM_VIEWPORT | SOFT_DIRTY_TRANSFORM_FOG;
			s->dirtyFlags |= SOFT_DIRTY_LIGHT_BASIC | SOFT_DIRTY_LIGHT_MATERIAL | SOFT_DIRTY_LIGHT_0 | SOFT_DIRTY_LIGHT_1 | SOFT_DIRTY_LIGHT_2 | SOFT_DIRTY_LIGHT_3;
			s->dirtyFlags |= SOFT_DIRTY_PIXEL_CACHED;
		}
	}
}

static void soft_world_matrix_number(gpu_common_t *g, u32 op, u32 diff)
{
	/* Setting 0xFFFFF0 will reset to 0. */
	gstate.worldmtxnum = (GE_CMD_WORLDMATRIXNUMBER << 24) | (op & 0xF);
}

static void soft_view_matrix_number(gpu_common_t *g, u32 op, u32 diff)
{
	gstate.viewmtxnum = (GE_CMD_VIEWMATRIXNUMBER << 24) | (op & 0xF);
}

static void soft_proj_matrix_number(gpu_common_t *g, u32 op, u32 diff)
{
	gstate.projmtxnum = (GE_CMD_PROJMATRIXNUMBER << 24) | (op & 0xF);
}

static void soft_tgen_matrix_number(gpu_common_t *g, u32 op, u32 diff)
{
	gstate.texmtxnum = (GE_CMD_TGENMATRIXNUMBER << 24) | (op & 0xF);
}

static void soft_bone_matrix_number(gpu_common_t *g, u32 op, u32 diff)
{
	/* Setting any bits outside 0x7F are ignored and resets the internal counter. */
	gstate.boneMatrixNumber = (GE_CMD_BONEMATRIXNUMBER << 24) | (op & 0x7F);
}

static void soft_world_matrix_data(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	int num = gstate.worldmtxnum & 0x00FFFFFF;
	u32 *target;

	if (num < 12)
	{
		u32 *target = (u32 *)&gstate.worldMatrix[num];
		u32 newVal = op << 8;

		if (newVal != *target)
		{
			*target = newVal;
			s->dirtyFlags |= SOFT_DIRTY_TRANSFORM_MATRIX;
			gstate_c_dirty(DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_VIEW_PROJ_MATRIX | DIRTY_CULL_MATRIX);
		}
	}

	/* Also update the CPU visible values, which update differently. */
	target = &g->matrixVisible.all[12 * 8 + (num & 0xF)];
	*target = op & 0x00FFFFFF;

	num++;
	gstate.worldmtxnum = (GE_CMD_WORLDMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.worldmtxdata = GE_CMD_WORLDMATRIXDATA << 24;
}

static void soft_view_matrix_data(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	int num = gstate.viewmtxnum & 0x00FFFFFF;
	u32 *target;

	if (num < 12)
	{
		u32 *target = (u32 *)&gstate.viewMatrix[num];
		u32 newVal = op << 8;

		if (newVal != *target)
		{
			*target = newVal;
			s->dirtyFlags |= SOFT_DIRTY_TRANSFORM_MATRIX;
			gstate_c_dirty(DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_VIEW_PROJ_MATRIX | DIRTY_CULL_MATRIX);
		}
	}

	/* Also update the CPU visible values, which update differently. */
	target = &g->matrixVisible.all[12 * 8 + 12 + (num & 0xF)];
	*target = op & 0x00FFFFFF;

	num++;
	gstate.viewmtxnum = (GE_CMD_VIEWMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.viewmtxdata = GE_CMD_VIEWMATRIXDATA << 24;
}

static void soft_proj_matrix_data(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	int num = gstate.projmtxnum & 0x00FFFFFF;
	u32 *target;

	if (num < 16)
	{
		u32 *target = (u32 *)&gstate.projMatrix[num];
		u32 newVal = op << 8;

		if (newVal != *target)
		{
			*target = newVal;
			s->dirtyFlags |= SOFT_DIRTY_TRANSFORM_MATRIX;
			gstate_c_dirty(DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_VIEW_PROJ_MATRIX);
		}
	}

	/* Also update the CPU visible values, which update differently. */
	target = &g->matrixVisible.all[12 * 8 + 12 + 12 + (num & 0xF)];
	*target = op & 0x00FFFFFF;

	num++;
	gstate.projmtxnum = (GE_CMD_PROJMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.projmtxdata = GE_CMD_PROJMATRIXDATA << 24;
}

static void soft_tgen_matrix_data(gpu_common_t *g, u32 op, u32 diff)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	int num = gstate.texmtxnum & 0x00FFFFFF;

	if (num < 12)
	{
		u32 *target = (u32 *)&gstate.tgenMatrix[num];
		u32 newVal = op << 8;

		if (newVal != *target)
		{
			*target = newVal;
			/* This is mainly used in vertex read, but also affects if we enable texture projection. */
			s->dirtyFlags |= SOFT_DIRTY_RAST_TEX;
		}
	}

	/* Doesn't wrap to any other matrix. */
	if ((num & 0xF) < 12)
		g->matrixVisible.m.tgen[num & 0xF] = op & 0x00FFFFFF;

	num++;
	gstate.texmtxnum = (GE_CMD_TGENMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.texmtxdata = GE_CMD_TGENMATRIXDATA << 24;
}

static void soft_bone_matrix_data(gpu_common_t *g, u32 op, u32 diff)
{
	int num = gstate.boneMatrixNumber & 0x00FFFFFF;
	u32 *target;

	if (num < 96)
	{
		u32 *target = (u32 *)&gstate.boneMatrix[num];
		u32 newVal = op << 8;
		/* No dirtying, we read bone data during vertex read. */
		*target = newVal;
	}

	/* Also update the CPU visible values, which update differently. */
	target = &g->matrixVisible.all[(num & 0x7F)];
	*target = op & 0x00FFFFFF;

	num++;
	gstate.boneMatrixNumber = (GE_CMD_BONEMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.boneMatrixData = GE_CMD_BONEMATRIXDATA << 24;
}

static void soft_imm_vertex(gpu_common_t *g, u32 op, u32 diff)
{
	gpu_exec_imm_vertex(g, op, diff);
	/* We won't flush as often as hardware renderers, so we want to flush right away. */
	gpu_flush_imm(g);
}

static void soft_call(gpu_common_t *g, u32 op, u32 diff)
{
	const u32 target = gstate_c_relative_address(op & 0x00FFFFFC);
	u32 retval;

	if (!IsValidAddress(target))
	{
		ERROR_LOG(LOG_G3D, "CALL to illegal address %08x - ignoring! data=%06x", target, op & 0x00FFFFFF);
		if (g_Config.bIgnoreBadMemAccess)
			return;
		g->gpuState = GPUSTATE_ERROR;
		g->downcount = 0;
		return;
	}

	retval = g->currentList->pc + 4;
	if (g->currentList->stackptr == ARRAY_SIZE(g->currentList->stack))
	{
		ERROR_LOG(LOG_G3D, "CALL: Stack full!");
	}
	else
	{
		DisplayListStackEntry *stackEntry = &g->currentList->stack[g->currentList->stackptr++];

		stackEntry->pc = retval;
		stackEntry->offsetAddr = gstate_c.offsetAddr;
		/* The base address is NOT saved/restored for a regular call. */
		gpu_update_pc(g, g->currentList->pc, target - 4);
		g->currentList->pc = target - 4; /* pc will be increased after we return, counteract that */
	}
}

static void soft_finish_deferred(gpu_common_t *g)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	/* Need to flush before going back to CPU, so drawing is appropriately visible. Not at a stall: the list
	 * isn't done, and games that build theirs as they go (Wipeout Pure) stall a hundred times a frame. Syncs,
	 * the display, and memory copies, sets and transfers that overlap the queued drawing still flush. */
	if (g->gpuState == GPUSTATE_STALL)
		return;
	transform_unit_flush(s->drawEngine.transformUnit);
}

static bool soft_memory_copy(gpu_common_t *g, u32 dest, u32 src, int size, int flags)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	/* Drawing can still be queued after a list stalled (soft_finish_deferred()). */
	transform_unit_flush_if_overlap(s->drawEngine.transformUnit, false, src, size, size, 1);
	transform_unit_flush_if_overlap(s->drawEngine.transformUnit, true, dest, size, size, 1);
	/* Let's just be safe. */
	mark_dirty(g, dest, size, VRAM_DIRTY | VRAM_REALLY_DIRTY);
	return false;
}

static bool soft_memory_set(gpu_common_t *g, u32 dest, u8 v, int size)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	transform_unit_flush_if_overlap(s->drawEngine.transformUnit, true, dest, size, size, 1);
	/* Let's just be safe. */
	mark_dirty(g, dest, size, VRAM_DIRTY | VRAM_REALLY_DIRTY);
	return false;
}

static void soft_read_back(gpu_common_t *g, u32 dest, int size)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	transform_unit_flush_if_overlap(s->drawEngine.transformUnit, false, dest, size, size, 1);
}

static void soft_write_color(gpu_common_t *g, u32 dest, int size)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	transform_unit_flush_if_overlap(s->drawEngine.transformUnit, true, dest, size, size, 1);
}

void gpu_soft_write_display(gpu_common_t *g, u8 *dst, size_t pitch, int firstRow, int rows)
{
	soft_gpu_t *s = (soft_gpu_t *)g;
	int bpp;
	size_t srcPitch;
	bool valid;
	const u8 *src;
	int y;

	transform_unit_flush(s->drawEngine.transformUnit);
	if (IsValidAddress(s->displayFramebuf) && DarkStalkersStretchActive(s->displayFormat))
	{
		WriteDarkStalkersDisplay(dst, pitch, firstRow, rows, s->displayStride);
		return;
	}

	bpp = s->displayFormat == GE_FORMAT_8888 ? 4 : 2;
	srcPitch = (size_t)s->displayStride * bpp;
	valid = IsValidRange(s->displayFramebuf, (u32)(s->displayStride * (FB_HEIGHT - 1) + FB_WIDTH) * bpp);
	src = valid ? GetPointerUnchecked(s->displayFramebuf) + firstRow * srcPitch : NULL;
	for (y = 0; y < rows; y++, dst += pitch)
	{
		if (!valid)
		{
			memset(dst, 0, FB_WIDTH * sizeof(u32));
			continue;
		}
		switch (s->displayFormat)
		{
		case GE_FORMAT_565:
			ConvertRGB565ToBGRA8888((u32 *)dst, (const u16 *)src, FB_WIDTH);
			break;
		case GE_FORMAT_5551:
			ConvertRGBA5551ToBGRA8888((u32 *)dst, (const u16 *)src, FB_WIDTH);
			break;
		case GE_FORMAT_4444:
			ConvertRGBA4444ToBGRA8888((u32 *)dst, (const u16 *)src, FB_WIDTH);
			break;
		default:
			ConvertBGRA8888ToRGBA8888((u32 *)dst, (const u32 *)src, FB_WIDTH);
			break;
		}
		src += srcPitch;
	}
}

static bool soft_framebuffer_dirty(gpu_common_t *g, bool really)
{
	soft_gpu_t *s = (soft_gpu_t *)g;

	if (g_Config.iFrameSkip == 0)
		return true;
	return clear_dirty_rows(g, s->displayFramebuf, s->displayStride, 272, s->displayFormat, really ? VRAM_REALLY_DIRTY : VRAM_DIRTY);
}

static const gpu_ops_t soft_ops = {
	soft_destroy, NULL, soft_device_lost, soft_device_restore, NULL,
	soft_begin_frame, soft_end_frame, NULL,
	soft_execute, soft_run, soft_finish_deferred, soft_sync, soft_sync, NULL, soft_matrices_changed, soft_render_resized,
	soft_set_display, soft_prepare_display, soft_show_display, soft_presented, soft_framebuffer_dirty,
	NULL, soft_memory_copy, soft_memory_set, soft_read_back, soft_write_color
};

gpu_common_t *gpu_soft_create(DrawContext *draw)
{
	soft_gpu_t *s = (soft_gpu_t *)AllocateAlignedMemory(sizeof(soft_gpu_t), 16);
	gpu_common_t *g = &s->base;

	if (!s)
		return NULL;
	memset(s, 0, sizeof(*s));
	gpu_common_init(g, &soft_ops, draw);
	g->matricesVisible = true;
	/* No need to flush for simple parameter changes. */
	g->flushOnParams = false;

	fb.data = GetPointerWriteOrException(0x44000000); /* TODO: correct default address? */
	depthbuf.data = GetPointerWriteOrException(0x44000000); /* TODO: correct default address? */
	gpu_commands_init(commands, soft_commands, ARRAY_SIZE(soft_commands));

	s->dirtyFlags = SOFT_DIRTY_EVERYTHING;
	memset(s->vramDirty, VRAM_DIRTY | VRAM_REALLY_DIRTY, sizeof(s->vramDirty));
	/* TODO: Is there a default? */
	s->displayStride = 512;
	s->displayFormat = GE_FORMAT_8888;

	pixel_jit_init();
	sampler_jit_init();
	g->drawEngine = &s->drawEngine.engine;
	g->drawEngine->ops = &soft_draw_ops;
	draw_engine_init(g->drawEngine);
	g->drawEngine->flushOnParams = false;
	s->drawEngine.transformUnit = transform_unit_create();
	draw_engine_config_changed(g->drawEngine);

	/* Push the initial CLUT buffer in case it's all zero (we push only on change.) */
	transform_unit_notify_clut(s->drawEngine.transformUnit, clut);

	if (draw)
	{
		s->presentation = (presentation_t *)calloc(1, sizeof(presentation_t));
		presentation_set_device(s->presentation, draw);
		s->presentation->width = g_CoreParameter.pixelWidth;
		s->presentation->height = g_CoreParameter.pixelHeight;
	}
	g->configChanged = true;
	g->displayResized = true;
	return g;
}
