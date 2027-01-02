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

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "ppsspp_config.h"
#include "Common/File/HostFile.h"
#include "Common/LogC.h"
#include "Common/LogOnce.h"
#include "Core/CompatFlags.h"
#include "Core/Config.h"
#include "Core/HW/VideoMemory.h"
#include "Core/MemMapC.h"
#include "Core/PSPLoaders.h"
#include "Core/System.h"
#include "Core/Util/PathC.h"
#include "GPU/Common/SplineCommon.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/GPUCommonHW.h"

static void exec_vertex_type(gpu_common_t *g, u32 op, u32 diff);
static void exec_prim(gpu_common_t *g, u32 op, u32 diff);
static void exec_bezier(gpu_common_t *g, u32 op, u32 diff);
static void exec_spline(gpu_common_t *g, u32 op, u32 diff);
static void exec_block_transfer(gpu_common_t *g, u32 op, u32 diff);
static void exec_tex_size(gpu_common_t *g, u32 op, u32 diff);
static void exec_tex_level(gpu_common_t *g, u32 op, u32 diff);
static void exec_load_clut(gpu_common_t *g, u32 op, u32 diff);
static void exec_world_matrix_number(gpu_common_t *g, u32 op, u32 diff);
static void exec_world_matrix_data(gpu_common_t *g, u32 op, u32 diff);
static void exec_view_matrix_number(gpu_common_t *g, u32 op, u32 diff);
static void exec_view_matrix_data(gpu_common_t *g, u32 op, u32 diff);
static void exec_proj_matrix_number(gpu_common_t *g, u32 op, u32 diff);
static void exec_proj_matrix_data(gpu_common_t *g, u32 op, u32 diff);
static void exec_tgen_matrix_number(gpu_common_t *g, u32 op, u32 diff);
static void exec_tgen_matrix_data(gpu_common_t *g, u32 op, u32 diff);
static void exec_bone_matrix_number(gpu_common_t *g, u32 op, u32 diff);
static void exec_bone_matrix_data(gpu_common_t *g, u32 op, u32 diff);
static void exec_tex_flush(gpu_common_t *g, u32 op, u32 diff);

static const gpu_command_entry_t hw_commands[] = {
	/* From Common. No flushing but definitely need execute. */
	{ GE_CMD_OFFSETADDR, FLAG_EXECUTE, 0, gpu_exec_offset_addr },
	{ GE_CMD_ORIGIN, FLAG_EXECUTE | FLAG_READS_PC, 0, gpu_exec_origin },
	{ GE_CMD_JUMP, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, gpu_exec_jump },
	{ GE_CMD_CALL, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, gpu_exec_call },
	{ GE_CMD_RET, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, gpu_exec_ret },
	{ GE_CMD_END, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, gpu_exec_end },
	{ GE_CMD_VADDR, FLAG_EXECUTE, 0, gpu_exec_vaddr },
	{ GE_CMD_IADDR, FLAG_EXECUTE, 0, gpu_exec_iaddr },
	{ GE_CMD_BJUMP, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, gpu_exec_bjump }, /* EXECUTE */
	{ GE_CMD_BOUNDINGBOX, FLAG_EXECUTE, 0, gpu_exec_bounding_box }, /* Shouldn't need to FLUSHBEFORE. */

	{ GE_CMD_PRIM, FLAG_EXECUTE, 0, exec_prim },
	{ GE_CMD_BEZIER, FLAG_EXECUTE, 0, exec_bezier },
	{ GE_CMD_SPLINE, FLAG_EXECUTE, 0, exec_spline },

	/* Changing the vertex type requires us to flush - except if we're soft skinning. So handled it in the execute function if needed. */
	{ GE_CMD_VERTEXTYPE, FLAG_EXECUTEONCHANGE, 0, exec_vertex_type },

	{ GE_CMD_LOADCLUT, FLAG_FLUSHBEFOREONCHANGE | FLAG_EXECUTE, 0, exec_load_clut },

	/* These two are actually processed in CMD_END. */
	{ GE_CMD_SIGNAL, 0, 0, NULL },
	{ GE_CMD_FINISH, 0, 0, NULL },

	/* Changes that dirty the framebuffer */
	{ GE_CMD_FRAMEBUFPTR, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAMEBUF | DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_FRAMEBUFWIDTH, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAMEBUF | DIRTY_TEXTURE_PARAMS | DIRTY_VIEWPORTSCISSOR_STATE, NULL },
	{ GE_CMD_FRAMEBUFPIXFORMAT, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAMEBUF | DIRTY_TEXTURE_PARAMS | DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_ZBUFPTR, FLAG_FLUSHBEFOREONCHANGE, 0, NULL },
	{ GE_CMD_ZBUFWIDTH, FLAG_FLUSHBEFOREONCHANGE, 0, NULL },

	{ GE_CMD_FOGCOLOR, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FOGCOLOR, NULL },
	{ GE_CMD_FOG1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FOGCOEF, NULL },
	{ GE_CMD_FOG2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FOGCOEF, NULL },

	/* These affect the fragment shader so need flushing. */
	{ GE_CMD_CLEARMODE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_TEXTUREMAPENABLE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_FOGENABLE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_TEXMODE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_TEXSHADELS, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE, NULL },
	/* Raster state for Direct3D 9, uncommon. */
	{ GE_CMD_SHADEMODE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE, NULL },
	{ GE_CMD_TEXFUNC, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAGMENTSHADER_STATE | DIRTY_TEX_ALPHA_MUL, NULL },
	{ GE_CMD_COLORTEST, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_ALPHATESTENABLE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_COLORTESTENABLE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_COLORTESTMASK, FLAG_FLUSHBEFOREONCHANGE, DIRTY_ALPHACOLORMASK | DIRTY_FRAGMENTSHADER_STATE, NULL },

	/* These change the vertex shader so need flushing. */
	{ GE_CMD_REVERSENORMAL, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE, NULL },
	{ GE_CMD_LIGHTINGENABLE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_LIGHTENABLE0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE, NULL },
	{ GE_CMD_LIGHTENABLE1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE, NULL },
	{ GE_CMD_LIGHTENABLE2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE, NULL },
	{ GE_CMD_LIGHTENABLE3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE, NULL },
	{ GE_CMD_LIGHTTYPE0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE | DIRTY_LIGHT0, NULL },
	{ GE_CMD_LIGHTTYPE1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE | DIRTY_LIGHT1, NULL },
	{ GE_CMD_LIGHTTYPE2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE | DIRTY_LIGHT2, NULL },
	{ GE_CMD_LIGHTTYPE3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE | DIRTY_LIGHT3, NULL },
	{ GE_CMD_MATERIALUPDATE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE, NULL },

	/* These change all shaders so need flushing. */
	{ GE_CMD_LIGHTMODE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },

	{ GE_CMD_TEXFILTER, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXWRAP, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS | DIRTY_FRAGMENTSHADER_STATE, NULL },

	/* Uniform changes. though the fragmentshader optimizes based on these sometimes. */
	{ GE_CMD_ALPHATEST, FLAG_FLUSHBEFOREONCHANGE, DIRTY_ALPHACOLORREF | DIRTY_ALPHACOLORMASK | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_COLORREF, FLAG_FLUSHBEFOREONCHANGE, DIRTY_ALPHACOLORREF | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_TEXENVCOLOR, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXENV, NULL },

	/* Simple render state changes. Handled in the StateMapping files. */
	{ GE_CMD_CULL, FLAG_FLUSHBEFOREONCHANGE, DIRTY_RASTER_STATE, NULL },
	{ GE_CMD_CULLFACEENABLE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_RASTER_STATE, NULL },
	{ GE_CMD_DITHERENABLE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_RASTER_STATE, NULL },
	{ GE_CMD_STENCILOP, FLAG_FLUSHBEFOREONCHANGE, DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_STENCILTEST, FLAG_FLUSHBEFOREONCHANGE, DIRTY_STENCILREPLACEVALUE | DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE, NULL },
	{ GE_CMD_STENCILTESTENABLE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_ALPHABLENDENABLE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_BLEND_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_BLENDMODE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_BLEND_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_BLENDFIXEDA, FLAG_FLUSHBEFOREONCHANGE, DIRTY_BLEND_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_BLENDFIXEDB, FLAG_FLUSHBEFOREONCHANGE, DIRTY_BLEND_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_MASKRGB, FLAG_FLUSHBEFOREONCHANGE, DIRTY_BLEND_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_COLORWRITEMASK, NULL },
	{ GE_CMD_MASKALPHA, FLAG_FLUSHBEFOREONCHANGE, DIRTY_BLEND_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_COLORWRITEMASK, NULL },
	{ GE_CMD_ZTEST, FLAG_FLUSHBEFOREONCHANGE, DIRTY_DEPTHSTENCIL_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_ZTESTENABLE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_DEPTHSTENCIL_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_ZWRITEDISABLE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_DEPTHSTENCIL_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_LOGICOP, FLAG_FLUSHBEFOREONCHANGE, DIRTY_BLEND_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_LOGICOPENABLE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_BLEND_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },

	{ GE_CMD_TEXMAPMODE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },

	/* These are read on every draw, no need for dirtying or flushing. */
	{ GE_CMD_TEXSCALEU, 0, 0, NULL },
	{ GE_CMD_TEXSCALEV, 0, 0, NULL },
	{ GE_CMD_TEXOFFSETU, 0, 0, NULL },
	{ GE_CMD_TEXOFFSETV, 0, 0, NULL },

	{ GE_CMD_TEXSIZE0, FLAG_FLUSHBEFOREONCHANGE | FLAG_EXECUTE, 0, exec_tex_size },
	{ GE_CMD_TEXSIZE1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXSIZE2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXSIZE3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXSIZE4, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXSIZE5, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXSIZE6, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXSIZE7, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXFORMAT, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_IMAGE, NULL },
	{ GE_CMD_TEXLEVEL, FLAG_EXECUTEONCHANGE, DIRTY_TEXTURE_PARAMS, exec_tex_level },
	{ GE_CMD_TEXLODSLOPE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXADDR0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_IMAGE, NULL },
	{ GE_CMD_TEXADDR1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXADDR2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXADDR3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXADDR4, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXADDR5, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXADDR6, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXADDR7, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXBUFWIDTH0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_IMAGE, NULL },
	{ GE_CMD_TEXBUFWIDTH1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXBUFWIDTH2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXBUFWIDTH3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXBUFWIDTH4, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXBUFWIDTH5, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXBUFWIDTH6, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },
	{ GE_CMD_TEXBUFWIDTH7, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS, NULL },

	/* These must flush on change, so that LoadClut doesn't have to always flush. */
	{ GE_CMD_CLUTADDR, FLAG_FLUSHBEFOREONCHANGE, 0, NULL },
	{ GE_CMD_CLUTADDRUPPER, FLAG_FLUSHBEFOREONCHANGE, 0, NULL },
	{ GE_CMD_CLUTFORMAT, FLAG_FLUSHBEFOREONCHANGE, DIRTY_TEXTURE_PARAMS | DIRTY_DEPAL, NULL },

	/* Morph weights. TODO: Remove precomputation? */
	{ GE_CMD_MORPHWEIGHT0, FLAG_FLUSHBEFOREONCHANGE | FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },
	{ GE_CMD_MORPHWEIGHT1, FLAG_FLUSHBEFOREONCHANGE | FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },
	{ GE_CMD_MORPHWEIGHT2, FLAG_FLUSHBEFOREONCHANGE | FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },
	{ GE_CMD_MORPHWEIGHT3, FLAG_FLUSHBEFOREONCHANGE | FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },
	{ GE_CMD_MORPHWEIGHT4, FLAG_FLUSHBEFOREONCHANGE | FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },
	{ GE_CMD_MORPHWEIGHT5, FLAG_FLUSHBEFOREONCHANGE | FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },
	{ GE_CMD_MORPHWEIGHT6, FLAG_FLUSHBEFOREONCHANGE | FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },
	{ GE_CMD_MORPHWEIGHT7, FLAG_FLUSHBEFOREONCHANGE | FLAG_EXECUTEONCHANGE, 0, gpu_exec_morph_weight },

	/* Control spline/bezier patches. Don't really require flushing as such, but meh. */
	{ GE_CMD_PATCHDIVISION, FLAG_FLUSHBEFOREONCHANGE, 0, NULL },
	{ GE_CMD_PATCHPRIMITIVE, FLAG_FLUSHBEFOREONCHANGE, 0, NULL },
	{ GE_CMD_PATCHFACING, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE, NULL },
	{ GE_CMD_PATCHCULLENABLE, FLAG_FLUSHBEFOREONCHANGE, 0, NULL },

	/* Can probably ignore this one as we don't support AA lines. */
	{ GE_CMD_ANTIALIASENABLE, FLAG_FLUSHBEFOREONCHANGE, 0, NULL },

	/* Viewport. */
	{ GE_CMD_OFFSETX, FLAG_FLUSHBEFOREONCHANGE, DIRTY_RASTER_OFFSET, NULL },
	{ GE_CMD_OFFSETY, FLAG_FLUSHBEFOREONCHANGE, DIRTY_RASTER_OFFSET, NULL },
	{ GE_CMD_VIEWPORTXSCALE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAMEBUF | DIRTY_TEXTURE_PARAMS | DIRTY_CULL_MATRIX | DIRTY_VIEWPORT_UNIFORMS | DIRTY_VIEWPORTSCISSOR_STATE, NULL }, /* GetFramebufferHeuristicInputs still uses viewport scale */
	{ GE_CMD_VIEWPORTYSCALE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAMEBUF | DIRTY_TEXTURE_PARAMS | DIRTY_CULL_MATRIX | DIRTY_VIEWPORT_UNIFORMS | DIRTY_VIEWPORTSCISSOR_STATE, NULL },
	{ GE_CMD_VIEWPORTXCENTER, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAMEBUF | DIRTY_TEXTURE_PARAMS | DIRTY_CULL_MATRIX | DIRTY_VIEWPORT_UNIFORMS, NULL },
	{ GE_CMD_VIEWPORTYCENTER, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAMEBUF | DIRTY_TEXTURE_PARAMS | DIRTY_CULL_MATRIX | DIRTY_VIEWPORT_UNIFORMS, NULL },
	{ GE_CMD_VIEWPORTZSCALE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAMEBUF | DIRTY_TEXTURE_PARAMS | DIRTY_CULL_MATRIX | DIRTY_VIEWPORT_UNIFORMS, NULL },
	{ GE_CMD_VIEWPORTZCENTER, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAMEBUF | DIRTY_TEXTURE_PARAMS | DIRTY_CULL_MATRIX | DIRTY_VIEWPORT_UNIFORMS, NULL },

	/* Z range and clipping */
	{ GE_CMD_DEPTHCLIPENABLE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE, NULL },
	{ GE_CMD_MINZ, FLAG_FLUSHBEFOREONCHANGE, DIRTY_RASTER_STATE | DIRTY_RASTER_OFFSET | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },
	{ GE_CMD_MAXZ, FLAG_FLUSHBEFOREONCHANGE, DIRTY_RASTER_STATE | DIRTY_RASTER_OFFSET | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE, NULL },

	/* Region */
	{ GE_CMD_REGION1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAMEBUF | DIRTY_TEXTURE_PARAMS | DIRTY_VIEWPORTSCISSOR_STATE, NULL },
	{ GE_CMD_REGION2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAMEBUF | DIRTY_TEXTURE_PARAMS | DIRTY_CULL_MATRIX | DIRTY_VIEWPORTSCISSOR_STATE, NULL },

	/* Scissor */
	{ GE_CMD_SCISSOR1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAMEBUF | DIRTY_TEXTURE_PARAMS | DIRTY_CULL_MATRIX | DIRTY_VIEWPORTSCISSOR_STATE, NULL },
	{ GE_CMD_SCISSOR2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_FRAMEBUF | DIRTY_TEXTURE_PARAMS | DIRTY_CULL_MATRIX | DIRTY_VIEWPORTSCISSOR_STATE, NULL },

	/* Lighting base colors */
	{ GE_CMD_AMBIENTCOLOR, FLAG_FLUSHBEFOREONCHANGE, DIRTY_AMBIENT, NULL },
	{ GE_CMD_AMBIENTALPHA, FLAG_FLUSHBEFOREONCHANGE, DIRTY_AMBIENT, NULL },
	{ GE_CMD_MATERIALDIFFUSE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_MATDIFFUSE, NULL },
	{ GE_CMD_MATERIALEMISSIVE, FLAG_FLUSHBEFOREONCHANGE, DIRTY_MATEMISSIVE, NULL },
	{ GE_CMD_MATERIALAMBIENT, FLAG_FLUSHBEFOREONCHANGE, DIRTY_MATAMBIENTALPHA, NULL },
	{ GE_CMD_MATERIALALPHA, FLAG_FLUSHBEFOREONCHANGE, DIRTY_MATAMBIENTALPHA, NULL },
	{ GE_CMD_MATERIALSPECULAR, FLAG_FLUSHBEFOREONCHANGE, DIRTY_MATSPECULAR, NULL },
	{ GE_CMD_MATERIALSPECULARCOEF, FLAG_FLUSHBEFOREONCHANGE, DIRTY_MATSPECULAR, NULL },

	/* Light parameters */
	{ GE_CMD_LX0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT0, NULL },
	{ GE_CMD_LY0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT0, NULL },
	{ GE_CMD_LZ0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT0, NULL },
	{ GE_CMD_LX1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT1, NULL },
	{ GE_CMD_LY1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT1, NULL },
	{ GE_CMD_LZ1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT1, NULL },
	{ GE_CMD_LX2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT2, NULL },
	{ GE_CMD_LY2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT2, NULL },
	{ GE_CMD_LZ2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT2, NULL },
	{ GE_CMD_LX3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT3, NULL },
	{ GE_CMD_LY3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT3, NULL },
	{ GE_CMD_LZ3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT3, NULL },

	{ GE_CMD_LDX0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT0, NULL },
	{ GE_CMD_LDY0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT0, NULL },
	{ GE_CMD_LDZ0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT0, NULL },
	{ GE_CMD_LDX1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT1, NULL },
	{ GE_CMD_LDY1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT1, NULL },
	{ GE_CMD_LDZ1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT1, NULL },
	{ GE_CMD_LDX2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT2, NULL },
	{ GE_CMD_LDY2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT2, NULL },
	{ GE_CMD_LDZ2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT2, NULL },
	{ GE_CMD_LDX3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT3, NULL },
	{ GE_CMD_LDY3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT3, NULL },
	{ GE_CMD_LDZ3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT3, NULL },

	{ GE_CMD_LKA0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT0, NULL },
	{ GE_CMD_LKB0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT0, NULL },
	{ GE_CMD_LKC0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT0, NULL },
	{ GE_CMD_LKA1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT1, NULL },
	{ GE_CMD_LKB1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT1, NULL },
	{ GE_CMD_LKC1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT1, NULL },
	{ GE_CMD_LKA2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT2, NULL },
	{ GE_CMD_LKB2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT2, NULL },
	{ GE_CMD_LKC2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT2, NULL },
	{ GE_CMD_LKA3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT3, NULL },
	{ GE_CMD_LKB3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT3, NULL },
	{ GE_CMD_LKC3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT3, NULL },

	{ GE_CMD_LKS0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT0, NULL },
	{ GE_CMD_LKS1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT1, NULL },
	{ GE_CMD_LKS2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT2, NULL },
	{ GE_CMD_LKS3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT3, NULL },

	{ GE_CMD_LKO0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT0, NULL },
	{ GE_CMD_LKO1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT1, NULL },
	{ GE_CMD_LKO2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT2, NULL },
	{ GE_CMD_LKO3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT3, NULL },

	{ GE_CMD_LAC0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT0, NULL },
	{ GE_CMD_LDC0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT0, NULL },
	{ GE_CMD_LSC0, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT0, NULL },
	{ GE_CMD_LAC1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT1, NULL },
	{ GE_CMD_LDC1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT1, NULL },
	{ GE_CMD_LSC1, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT1, NULL },
	{ GE_CMD_LAC2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT2, NULL },
	{ GE_CMD_LDC2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT2, NULL },
	{ GE_CMD_LSC2, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT2, NULL },
	{ GE_CMD_LAC3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT3, NULL },
	{ GE_CMD_LDC3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT3, NULL },
	{ GE_CMD_LSC3, FLAG_FLUSHBEFOREONCHANGE, DIRTY_LIGHT3, NULL },

	/* Ignored commands */
	{ GE_CMD_TEXFLUSH, FLAG_EXECUTE, 0, exec_tex_flush },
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
	{ GE_CMD_TRANSFERSTART, FLAG_EXECUTE | FLAG_READS_PC, 0, exec_block_transfer },

	/* We don't use the dither table. */
	{ GE_CMD_DITH0, 0, 0, NULL },
	{ GE_CMD_DITH1, 0, 0, NULL },
	{ GE_CMD_DITH2, 0, 0, NULL },
	{ GE_CMD_DITH3, 0, 0, NULL },

	/* These handle their own flushing. */
	{ GE_CMD_WORLDMATRIXNUMBER, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, exec_world_matrix_number },
	{ GE_CMD_WORLDMATRIXDATA, FLAG_EXECUTE, 0, exec_world_matrix_data },
	{ GE_CMD_VIEWMATRIXNUMBER, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, exec_view_matrix_number },
	{ GE_CMD_VIEWMATRIXDATA, FLAG_EXECUTE, 0, exec_view_matrix_data },
	{ GE_CMD_PROJMATRIXNUMBER, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, exec_proj_matrix_number },
	{ GE_CMD_PROJMATRIXDATA, FLAG_EXECUTE, 0, exec_proj_matrix_data },
	{ GE_CMD_TGENMATRIXNUMBER, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, exec_tgen_matrix_number },
	{ GE_CMD_TGENMATRIXDATA, FLAG_EXECUTE, 0, exec_tgen_matrix_data },
	{ GE_CMD_BONEMATRIXNUMBER, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, exec_bone_matrix_number },
	{ GE_CMD_BONEMATRIXDATA, FLAG_EXECUTE, 0, exec_bone_matrix_data },

	/* Vertex Screen/Texture/Color */
	{ GE_CMD_VSCX, 0, 0, NULL },
	{ GE_CMD_VSCY, 0, 0, NULL },
	{ GE_CMD_VSCZ, 0, 0, NULL },
	{ GE_CMD_VTCS, 0, 0, NULL },
	{ GE_CMD_VTCT, 0, 0, NULL },
	{ GE_CMD_VTCQ, 0, 0, NULL },
	{ GE_CMD_VCV, 0, 0, NULL },
	{ GE_CMD_VAP, FLAG_EXECUTE, 0, gpu_exec_imm_vertex },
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

static void set_dirty(int cmd, u64 dirty, u64 instead)
{
	/* Dirty flags are mashed into the regular flags by a left shift of 8. */
	commands[cmd].flags = (commands[cmd].flags & ~(instead << 8)) | (dirty << 8);
}

void gpu_hw_update_commands(void)
{
	/* With the light ubershader, lights are in uniforms. */
	const bool uber = gstate_c_use(GPU_USE_LIGHT_UBERSHADER);
	const u64 dirty = uber ? DIRTY_LIGHT_CONTROL : DIRTY_VERTEXSHADER_STATE;
	const u64 instead = uber ? DIRTY_VERTEXSHADER_STATE : DIRTY_LIGHT_CONTROL;
	int i;

	for (i = 0; i < 4; i++)
	{
		set_dirty(GE_CMD_LIGHTENABLE0 + i, dirty, instead);
		set_dirty(GE_CMD_LIGHTTYPE0 + i, dirty, instead);
	}
	set_dirty(GE_CMD_MATERIALUPDATE, dirty, instead);
}

static void update_msaa(gpu_common_t *g)
{
	const int level = g_Config.iMultiSampleLevel;

	g->msaaLevel = g->draw && (g->draw->caps.multiSampleLevelsMask & (1 << level)) ? level : 0;
}

void gpu_hw_init(gpu_common_t *g)
{
	gpu_commands_init(commands, hw_commands, ARRAY_SIZE(hw_commands));
	gpu_hw_update_commands();
	update_msaa(g);
}

void gpu_hw_free(gpu_common_t *g)
{
	/* Clear features so they're not visible in system info. */
	gstate_c_set_use_flags(0);

	if (g->framebuffers)
	{
		fbm_destroy_all(g->framebuffers);
		fbm_destroy(g->framebuffers);
	}
	if (g->textureCache)
		g->textureCache->ops->destroy(g->textureCache);
}

void gpu_hw_begin_frame(gpu_common_t *g)
{
	gpu_hw_update_commands();
	update_msaa(g);
	if (g->configChanged)
	{
		g->textureCache->clearNextFrame = true;
		gstate_c_set_use_flags(g->ops->features(g));
		draw_engine_config_changed(g->drawEngine);
		texture_cache_config_changed(g->textureCache);
		g->configChanged = false;
	}
	if (g->displayResized)
	{
		fbm_display_resized(g->framebuffers);
		g->displayResized = false;
	}
	if (g->renderResized)
	{
		fbm_render_resized(g->framebuffers, g->msaaLevel);
		g->renderResized = false;
	}
}

void gpu_hw_continue_frame(gpu_common_t *g)
{
	fbm_rebind(g->framebuffers, "ContinueHostFrame");
	gstate_c_dirty(DIRTY_ALL);
}

void gpu_hw_sync(gpu_common_t *g)
{
	draw_engine_flush_depth(g->drawEngine);
}

bool gpu_hw_shader_cache_path(char *path, size_t size, const char *extension)
{
	char directory[2048];
	const char *id = game_id();

	if (!id[0] || !psp_directory(CACHE_DIRECTORY, directory, sizeof(directory)))
		return false;
	host_make_dir(directory);
	return snprintf(path, size, "%s/%s.%s", directory, id, extension) < (int)size;
}

void gpu_hw_set_display(gpu_common_t *g, u32 framebuf, u32 stride, GEBufferFormat format)
{
	fbm_set_display(g->framebuffers, framebuf, stride, format);
}

void gpu_hw_prepare_display(gpu_common_t *g)
{
	draw_engine_flush_depth(g->drawEngine);
	/* Flush anything left over. */
	draw_engine_flush(g->drawEngine);

	/* after this, render pass is active. */
	fbm_prepare_display(g->framebuffers, g->curFramebufferDirty);
}

void gpu_hw_show_display(gpu_common_t *g)
{
	fbm_show_display(g->framebuffers);
	g->curFramebufferDirty = false;
}

bool gpu_hw_presented(const gpu_common_t *g)
{
	return g->framebuffers->presentation.presented;
}

u32 gpu_hw_features(const DrawContext *draw)
{
	u32 features = 0;

	if (draw->caps.logicOpSupported)
		features |= GPU_USE_LOGIC_OP;
	if (draw->caps.anisoSupported && g_Config.iAnisotropyLevel > 0)
		features |= GPU_USE_ANISOTROPY;
	if (draw->caps.dualSourceBlend)
	{
		if (!(draw->bugs & GPU_BUG_DUAL_SOURCE_BLENDING_BROKEN))
			features |= GPU_USE_DUALSOURCE_BLEND;
	}
	if (draw->caps.blendMinMaxSupported)
		features |= GPU_USE_BLEND_MINMAX;

	/* The next three (clipDistance, cullDistance, depthClamp) are the critical features that let us correctly emulate PSP behavior without fallbacks.
	 * This is except for the case of clipped polygons still reaching outside the guardband, where we still need to software-clip if detected. */
	if (draw->caps.maxClipDistances >= 3)
		features |= GPU_USE_CLIP_DISTANCE;

	if (draw->caps.maxCullDistances >= 1)
		features |= GPU_USE_CULL_DISTANCE;

	if (draw->caps.fragmentShaderFullPrecisionFloat)
		features |= GPU_USE_FULL_PRECISION_IN_FRAGMENT;

	if (draw->caps.depthClampSupported)
		features |= GPU_USE_DEPTH_CLAMP;

	if (draw->caps.textureDepthSupported)
		features |= GPU_USE_DEPTH_TEXTURE;

	if (draw->caps.samplerLodControl)
		features |= GPU_USE_SAMPLER_LOD_CONTROL;

	if (draw->caps.framebufferFetchSupported)
	{
		features |= GPU_USE_FRAMEBUFFER_FETCH;
		features |= GPU_USE_SHADER_BLENDING; /* doesn't matter if we are buffered or not here. */
	}
	else
	{
		if (!g_Config.bSkipBufferEffects)
			features |= GPU_USE_SHADER_BLENDING;
	}

	if (draw->shaderLanguageDesc.bitwiseOps)
		features |= GPU_USE_LIGHT_UBERSHADER;

	if (psp_compat_flags()->ClearToRAM)
		features |= GPU_USE_CLEAR_RAM_HACK;

	if (!psp_compat_flags()->DisableRangeCulling && !(draw->bugs & GPU_BUG_BROKEN_NAN_IN_CONDITIONAL))
		features |= GPU_USE_VS_RANGE_CULLING;

	return features;
}

u32 gpu_hw_features_late(const DrawContext *draw, u32 features)
{
	/* If we already have a 16-bit depth buffer, we don't need to round. */
	bool prefer16 = draw->caps.preferredDepthBufferFormat == DATA_FORMAT_D16;

	if (!prefer16)
	{
		if (psp_compat_flags()->PixelDepthRounding)
		{
			/* Use fragment rounding on where available otherwise. */
			features |= GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT;
		}
		else if (psp_compat_flags()->VertexDepthRounding)
		{
			features |= GPU_ROUND_DEPTH_TO_16BIT;
		}
	}
	return features;
}

void gpu_hw_check_depth_usage(gpu_common_t *g, VirtualFramebuffer *vfb)
{
	if (!gstate_c.usingDepth)
	{
		bool isReadingDepth = false;
		bool isClearingDepth = false;
		bool isWritingDepth = false;

		if (gstate_is_mode_clear())
		{
			isClearingDepth = gstate_is_clear_mode_depth_mask();
			isWritingDepth = isClearingDepth;
		}
		else if (gstate_is_depth_test_enabled())
		{
			isWritingDepth = gstate_is_depth_write_enabled();
			isReadingDepth = gstate_depth_test_function() > GE_COMP_ALWAYS;
		}

		if (isWritingDepth || isReadingDepth)
		{
			gstate_c.usingDepth = true;
			gstate_c.clearingDepth = isClearingDepth;
			vfb->last_frame_depth_render = gpuStats.totals.numFlips;
			if (isWritingDepth)
				vfb->last_frame_depth_updated = gpuStats.totals.numFlips;
			fbm_set_depth_buffer(g->framebuffers, isClearingDepth);
		}
	}
}

void gpu_hw_invalidate(gpu_common_t *g, u32 addr, int size, GPUInvalidationType type)
{
	if (size > 0)
		texture_cache_invalidate(g->textureCache, addr, size, type);

	if (type != GPU_INVALIDATE_ALL && fbm_may_intersect(g->framebuffers, addr))
	{
		/* Vempire invalidates (with writeback) after drawing, but before blitting.
		 * TODO: Investigate whether we can get this to work some other way. */
		if (type == GPU_INVALIDATE_SAFE)
			fbm_update_from_memory(g->framebuffers, addr);
	}
}

bool gpu_hw_framebuffer_dirty(gpu_common_t *g, bool really)
{
	VirtualFramebuffer *vfb = g->framebuffers ? fbm_display_vfb(g->framebuffers) : NULL;
	bool dirty;

	if (!vfb)
		return true;
	dirty = really ? vfb->reallyDirtyAfterDisplay : vfb->dirtyAfterDisplay;
	if (really)
		vfb->reallyDirtyAfterDisplay = false;
	else
		vfb->dirtyAfterDisplay = false;
	return dirty;
}

void gpu_hw_execute(gpu_common_t *g, u32 op, u32 diff)
{
	const u8 cmd = op >> 24;
	const gpu_command_t info = commands[cmd];
	const u8 cmdFlags = info.flags;

	if ((cmdFlags & FLAG_EXECUTE) || (diff && (cmdFlags & FLAG_EXECUTEONCHANGE)))
	{
		info.func(g, op, diff);
	}
	else if (diff)
	{
		uint64_t dirty = info.flags >> 8;

		if (dirty)
			gstate_c_dirty(dirty);
	}
}

void gpu_hw_run(gpu_common_t *g, DisplayList *list)
{
	int dc;

	if (!IsValidAddress(list->pc))
	{
		/* We're having some serious problems here, just bail and try to limp along and not crash the app. */
		g->downcount = 0;
		return;
	}

	dc = g->downcount;
	for (; dc > 0; --dc)
	{
		/* We know that display list PCs have the upper nibble == 0 - no need to mask the pointer */
		const u32 op = *(const u32 *)(g_memBase + list->pc);
		const u32 cmd = op >> 24;
		const gpu_command_t *info = &commands[cmd];
		const u32 diff = op ^ gstate.cmdmem[cmd];

		if (diff == 0)
		{
			if (info->flags & FLAG_EXECUTE)
			{
				g->downcount = dc;
				info->func(g, op, diff);
				dc = g->downcount;
			}
		}
		else
		{
			uint64_t flags = info->flags;

			if (flags & FLAG_FLUSHBEFOREONCHANGE)
				draw_engine_flush(g->drawEngine);
			gstate.cmdmem[cmd] = op;
			if (flags & (FLAG_EXECUTE | FLAG_EXECUTEONCHANGE))
			{
				g->downcount = dc;
				info->func(g, op, diff);
				dc = g->downcount;
			}
			else
			{
				uint64_t dirty = flags >> 8;

				if (dirty)
					gstate_c_dirty(dirty);
			}
		}
		list->pc += 4;
	}
	g->downcount = 0;
}

static void exec_vertex_type(gpu_common_t *g, u32 op, u32 diff)
{
	/* Don't flush when weight count changes. */
	if (diff & ~GE_VTYPE_WEIGHTCOUNT_MASK)
	{
		/* Restore and flush */
		gstate.vertType ^= diff;
		draw_engine_flush(g->drawEngine);
		gstate.vertType ^= diff;
		gstate_c_dirty(DIRTY_VERTEXSHADER_STATE);
	}

	if (diff & GE_VTYPE_THROUGH_MASK)
		gstate_c_dirty(DIRTY_RASTER_STATE | DIRTY_VERTEXSHADER_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

static void exec_prim(gpu_common_t *g, u32 op, u32 diff)
{
	GEPrimitiveType prim;
	bool blueToAlpha;
	bool changed;
	VirtualFramebuffer *vfb;
	u32 count;
	const void *verts;
	const void *inds;
	bool isTriangle;
	bool canExtend;
	GEVertexType vertexType;
	int cullMode;
	uint32_t vertTypeID;
	VertexDecoder *decoder;
	ClipInfoFlags flags;
	bool passCulling;
	int bytesRead;
	int totalVertCount;
	const u32 *start;
	const u32 *src;
	const u32 *stall;
	uint32_t vtypeCheckMask;
	int cmdCount;
	int cycles;
	/* This drives all drawing. All other state we just buffer up, then we apply it only
	 * when it's time to draw. As most PSP games set state redundantly ALL THE TIME, this is a huge optimization. */

	gpu_flush_imm(g);
	gpu_update_matrix_products();

	/* Upper bits are ignored. */
	prim = (GEPrimitiveType)((op >> 16) & 7);
	gpu_set_draw_type(g, DRAW_PRIM, prim);

	/* Discard AA lines as we can't do anything that makes sense with these anyway. The SW plugin might, though. */
	if (gstate_is_anti_alias_enabled())
	{
		/* Heuristic derived from discussions in #6483 and #12588.
		 * Discard AA lines in Persona 3 Portable, DOA Paradise and Summon Night 5, while still keeping AA lines in Echochrome. */
		if ((prim == GE_PRIM_LINE_STRIP || prim == GE_PRIM_LINES) && gstate_texture_function() == GE_TEXFUNC_REPLACE)
			return;
	}

	/* Update cached framebuffer format.
	 * We store it in the cache so it can be modified for blue-to-alpha, next. */
	gstate_c.framebufFormat = gstate_frame_buf_format();

	if (!IsValidAddress(gstate_c.vertexAddr))
	{
		ERROR_LOG(LOG_G3D, "Bad vertex address %08x!", gstate_c.vertexAddr);
		return;
	}

	/* See the documentation for gstate_c.blueToAlpha. */
	blueToAlpha = false;
	if (psp_compat_flags()->BlueToAlpha)
	{
		if (gstate_c.framebufFormat == GE_FORMAT_565 && gstate_color_mask() == 0x0FFFFF && !gstate_is_logic_op_enabled())
		{
			blueToAlpha = true;
			gstate_c.framebufFormat = GE_FORMAT_4444;
		}
		if (blueToAlpha != gstate_c.blueToAlpha)
		{
			gstate_c.blueToAlpha = blueToAlpha;
			gstate_c_dirty(DIRTY_FRAMEBUF | DIRTY_FRAGMENTSHADER_STATE | DIRTY_BLEND_STATE);
		}
	}

	if (psp_compat_flags()->SplitFramebufferMargin)
	{
		switch (gstate.vertType & 0xFFFFFF)
		{
		case 0x00800102: /* through, u16 uv, u16 pos (used for the framebuffer effect in-game) */
		case 0x0080011c: /* through, 8888 color, s16 pos (used for clearing in the margin of the title screen) */
		case 0x00000183: /* float uv, float pos (used for drawing in the margin of the title screen) */
			/* Need to re-check the framebuffer every one of these draws, to update the split if needed. */
			gstate_c_dirty(DIRTY_FRAMEBUF);
		}
	}

	/* This also makes skipping drawing very effective. */
	vfb = fbm_set_render_target(g->framebuffers, gstate_c_is_dirty(DIRTY_FRAMEBUF), gstate_c.skipDrawReason, &changed);
	if (blueToAlpha)
		vfb->usageFlags |= FB_USAGE_BLUE_TO_ALPHA;

	if (changed)
		draw_engine_flush_depth(g->drawEngine);

	if (gstate_c.dirty & DIRTY_VERTEXSHADER_STATE)
		g->vertexCost = gpu_vertex_cost();

	count = op & 0xFFFF;
	/* Must check this after SetRenderFrameBuffer so we know SKIPDRAW_NON_DISPLAYED_FB. */
	if (gstate_c.skipDrawReason & (SKIPDRAW_SKIPFRAME | SKIPDRAW_NON_DISPLAYED_FB))
	{
		/* Rough estimate, not sure what's correct. */
		g->cyclesExecuted += g->vertexCost * count;
		if (gstate_is_mode_clear())
			gpuStats.perFrame.numClears++;
		return;
	}

	gpu_hw_check_depth_usage(g, vfb);

	verts = GetPointerUnchecked(gstate_c.vertexAddr);
	inds = NULL;

	isTriangle = IsTrianglePrim(prim);

	canExtend = isTriangle;
	vertexType = (GEVertexType)gstate.vertType;
	if ((vertexType & GE_VTYPE_IDX_MASK) != GE_VTYPE_IDX_NONE)
	{
		u32 indexAddr = gstate_c.indexAddr;
		const int indexShift = ((vertexType & GE_VTYPE_IDX_MASK) >> GE_VTYPE_IDX_SHIFT) - 1;

		if (!IsValidRange(indexAddr, count << indexShift))
		{
			ERROR_LOG(LOG_G3D, "Bad index address %08x (%d)!", indexAddr, count);
			return;
		}
		inds = GetPointerUnchecked(indexAddr);
		canExtend = false;
	}

	/* cull mode */
	cullMode = gstate_cull_mode();

	vertTypeID = GetVertTypeID(vertexType, gstate_uv_gen_mode());
	decoder = draw_engine_decoder(g->drawEngine, vertTypeID);

	/* This is the check from #21678 for Evangelion JO.
	 * TODO: Make this less specific. */
	if (gstate_is_mode_through() && gstate_is_texture_map_enabled() && gstate_color_mask() != 0xFFFFFFFF &&
		gstate_scissor_x1() == 0 && gstate_scissor_y1() == 0 && IsVRAMAddress(gstate_frame_buf_address()))
	{
		int safeWidth;
		int safeHeight;
		/* First-frame readback can happen before queued draws reach backend transform. */
		if (bbox_through_size(prim, verts, inds, count, decoder, vertexType, &safeWidth, &safeHeight))
			fbm_set_safe_size(g->framebuffers, safeWidth, safeHeight);
	}

	/* Through mode early-out. Very beneficial for Fate Extra CCC (very beneficial there due to avoiding texture loads)
	 * Also we take the opportunity to check for flat draws, where we can detect sprites (to fix filter artifacts). */
	flags = 0;
	if (gstate_is_mode_through())
	{
		int bytesRead = 0;

		if (!bbox_visible_through(prim, verts, inds, count, decoder, vertexType, &bytesRead, &flags))
		{
			int cycles;

			gpuStats.perFrame.numCulledDraws++;
			cycles = g->vertexCost * count;
			gpuStats.perFrame.vertexGPUCycles += cycles;
			g->cyclesExecuted += cycles;
			/* We still have to advance vertex/index pointers! */
			gstate_c_advance_verts(vertexType, count, bytesRead);
			return;
		}
		g->cyclesExecuted += gpu_fill_cycles(g, prim, verts, inds, count, decoder, vertexType);
	}

#define MAX_CULL_CHECK_COUNT 2500

	/* For now, turn off culling on platforms where we don't have SIMD bounding box tests, like RISC-V. */
#if PPSSPP_ARCH(ARM_NEON) || PPSSPP_ARCH(SSE2)

#define PASSES_CULLING ((vertexType & (GE_VTYPE_THROUGH_MASK | GE_VTYPE_MORPHCOUNT_MASK | GE_VTYPE_WEIGHT_MASK)) || count > MAX_CULL_CHECK_COUNT)

#else

#define PASSES_CULLING true

#endif

	/* If certain conditions are true, do frustum culling. */
	passCulling = PASSES_CULLING;
	if (!passCulling)
	{
		/* Do software culling. */
		if (bbox_visible_fast(gstate_c.cullMatrix, verts, inds, count, decoder, vertexType, &flags))
			passCulling = true;
		else
			gpuStats.perFrame.numCulledDraws++;
	}

	bytesRead = 0;

	if (passCulling)
	{
		if (!draw_engine_submit(g->drawEngine, verts, inds, prim, count, decoder, vertTypeID, true, &bytesRead, flags))
			canExtend = false;
	}
	else
	{
		/* Still need to advance bytesRead. */
		draw_engine_skip(g->drawEngine, prim, count, decoder, &bytesRead);
		canExtend = false;
	}

	/* After drawing, we advance the vertexAddr (when non indexed) or indexAddr (when indexed).
	 * Some games rely on this, they don't bother reloading VADDR and IADDR.
	 * The VADDR/IADDR registers are NOT updated. */
	gstate_c_advance_verts(vertexType, count, bytesRead);

	totalVertCount = count;

	/* PRIMs are often followed by more PRIMs. Save some work and submit them immediately. */
	start = (const u32 *)GetPointerUnchecked(g->currentList->pc + 4);
	src = start;
	stall = g->currentList->stall ? (const u32 *)GetPointerUnchecked(g->currentList->stall) : 0;

	/* Optimized submission of sequences of PRIM. Allows us to avoid going through all the mess
	 * above for each one. This can be expanded to support additional games that intersperse
	 * PRIM commands with other commands. A special case is Earth Defence Force 2 that changes culling mode
	 * between each prim, we just change the triangle winding right here to still be able to join draw calls. */
	vtypeCheckMask = ~GE_VTYPE_WEIGHTCOUNT_MASK;

	while (src != stall)
	{
		uint32_t data = *src;

		switch (data >> 24)
		{
		case GE_CMD_PRIM:
		{
			GEPrimitiveType newPrim = (GEPrimitiveType)((data >> 16) & 7);
			bool clockwise;

			if (IsTrianglePrim(newPrim) != isTriangle)
				goto bail; /* Can't join over this boundary. Might as well exit and get this on the next time around. */
			/* TODO: more efficient updating of verts/inds */

			count = data & 0xFFFF;
			clockwise = !gstate_is_cull_enabled() || (int)gstate_cull_mode() == cullMode;
			if (canExtend)
			{
				/* Non-indexed draws can be cheaply merged if vertexAddr hasn't changed, that means the vertices
				 * are consecutive in memory. We also ignore culling here which is not ideal. */
				int commandsExecuted = draw_engine_extend(g->drawEngine, src, stall, decoder, clockwise, &bytesRead, isTriangle, flags);

				if (!commandsExecuted)
					goto bail;
				src += commandsExecuted - 1;
				gstate_c.vertexAddr += bytesRead;
				totalVertCount += count;
				break;
			}

			verts = GetPointerUnchecked(gstate_c.vertexAddr);
			inds = NULL;
			if ((vertexType & GE_VTYPE_IDX_MASK) != GE_VTYPE_IDX_NONE)
			{
				const u32 indexAddr = gstate_c.indexAddr;
				const int indexShift = ((vertexType & GE_VTYPE_IDX_MASK) >> GE_VTYPE_IDX_SHIFT) - 1;

				if (!IsValidRange(gstate_c.indexAddr, count << indexShift))
				{
					/* Bad index range. Let's give up the fast loop. */
					goto bail;
				}
				inds = GetPointerUnchecked(indexAddr);
			}
			else
			{
				/* We can extend again after submitting a normal draw. */
				canExtend = isTriangle;
			}

			passCulling = PASSES_CULLING;
			flags = 0;
			if (!passCulling)
			{
				/* Do software culling. */
				if (bbox_visible_fast(gstate_c.cullMatrix, verts, inds, count, decoder, vertexType, &flags))
					passCulling = true;
				else
					gpuStats.perFrame.numCulledDraws++;
			}
			if (passCulling)
			{
				if (vertexType & GE_VTYPE_THROUGH_MASK)
					g->cyclesExecuted += gpu_fill_cycles(g, newPrim, verts, inds, count, decoder, vertexType);
				if (!draw_engine_submit(g->drawEngine, verts, inds, newPrim, count, decoder, vertTypeID, clockwise, &bytesRead, flags))
					canExtend = false;
			}
			else
			{
				/* Still need to advance bytesRead. */
				draw_engine_skip(g->drawEngine, newPrim, count, decoder, &bytesRead);
				canExtend = false;
			}
			gstate_c_advance_verts(vertexType, count, bytesRead);
			totalVertCount += count;
			break;
		}
		case GE_CMD_VERTEXTYPE:
		{
			uint32_t diff = data ^ vertexType;
			/* don't mask upper bits, vertexType is unmasked */
			if (diff)
			{
				if (diff & vtypeCheckMask)
					goto bail;
				draw_engine_flush_skin(g->drawEngine);
				canExtend = false; /* TODO: Might support extending between some vertex types in the future. */
				vertexType = (GEVertexType)(data);
				vertTypeID = GetVertTypeID(vertexType, gstate_uv_gen_mode());
				decoder = draw_engine_decoder(g->drawEngine, vertTypeID);
			}
			break;
		}
		case GE_CMD_VADDR:
		{
			uint32_t newAddr;

			gstate.cmdmem[GE_CMD_VADDR] = data;
			newAddr = gstate_c_relative_address(data & 0x00FFFFFF);
			if (gstate_c.vertexAddr != newAddr)
			{
				canExtend = false;
				gstate_c.vertexAddr = newAddr;
			}
			break;
		}
		case GE_CMD_IADDR:
			gstate.cmdmem[GE_CMD_IADDR] = data;
			gstate_c.indexAddr = gstate_c_relative_address(data & 0x00FFFFFF);
			break;
		case GE_CMD_OFFSETADDR:
			gstate.cmdmem[GE_CMD_OFFSETADDR] = data;
			gstate_c.offsetAddr = data << 8;
			break;
		case GE_CMD_BASE:
			gstate.cmdmem[GE_CMD_BASE] = data;
			break;
		case GE_CMD_CULLFACEENABLE:
			/* Earth Defence Force 2 */
			if (gstate.cmdmem[GE_CMD_CULLFACEENABLE] != data)
				goto bail;
			break;
		case GE_CMD_CULL:
			/* flip face by indices for triangles */
			cullMode = data & 1;
			break;
		case GE_CMD_TEXFLUSH:
		case GE_CMD_NOP:
		case GE_CMD_NOP_FF:
			gstate.cmdmem[data >> 24] = data;
			break;
		case GE_CMD_BONEMATRIXNUMBER:
			gstate.cmdmem[GE_CMD_BONEMATRIXNUMBER] = data;
			break;
		case GE_CMD_TEXSCALEU:
			/* We don't "dirty-check" - we could avoid getFloat24 and setting canExtend=false, but usually
			 * when texscale commands are in line with the prims like this, they actually have an effect
			 * and requires us to stop extending strips anyway. */
			gstate.cmdmem[GE_CMD_TEXSCALEU] = data;
			canExtend = false;
			break;
		case GE_CMD_TEXSCALEV:
			gstate.cmdmem[GE_CMD_TEXSCALEV] = data;
			canExtend = false;
			break;
		case GE_CMD_TEXOFFSETU:
			gstate.cmdmem[GE_CMD_TEXOFFSETU] = data;
			canExtend = false;
			break;
		case GE_CMD_TEXOFFSETV:
			gstate.cmdmem[GE_CMD_TEXOFFSETV] = data;
			canExtend = false;
			break;
		case GE_CMD_TEXLEVEL:
			/* Same Gran Turismo hack as in exec_tex_level() */
			if ((data & 3) != GE_TEXLEVEL_MODE_AUTO && (0x00FF0000 & data) != 0)
				goto bail;
			gstate.cmdmem[GE_CMD_TEXLEVEL] = data;
			break;
		case GE_CMD_CALL:
		{
			/* A bone matrix probably. If not we bail. */
			const u32 target = gstate_c_relative_address(data & 0x00FFFFFC);

			if ((ReadUnchecked_U32(target) >> 24) == GE_CMD_BONEMATRIXDATA &&
				(ReadUnchecked_U32(target + 11 * 4) >> 24) == GE_CMD_BONEMATRIXDATA &&
				(ReadUnchecked_U32(target + 12 * 4) >> 24) == GE_CMD_RET &&
				(target > g->currentList->stall || target + 12 * 4 < g->currentList->stall) &&
				(gstate.boneMatrixNumber & 0x00FFFFFF) <= 96 - 12)
			{
				draw_engine_flush_skin(g->drawEngine);
				canExtend = false;
				gpu_load_bone_matrix(g, target);
			}
			else
			{
				goto bail;
			}
			break;
		}

		/* Keep going if these commands don't change state. */
		case GE_CMD_TEXBUFWIDTH0:
		case GE_CMD_TEXADDR0:
			if (data != gstate.cmdmem[data >> 24])
				goto bail;
			break;

		default:
			/* All other commands might need a flush or something, stop this inner loop. */
			goto bail;
		}
		src++;
	}

bail:
	draw_engine_flush_skin(g->drawEngine);
	gstate.cmdmem[GE_CMD_VERTEXTYPE] = vertexType;
	cmdCount = src - start;
	/* Skip over the commands we just read out manually. */
	if (cmdCount > 0)
	{
		gpu_update_pc(g, g->currentList->pc, g->currentList->pc + cmdCount * 4);
		g->currentList->pc += cmdCount * 4;
		/* flush back cull mode */
		if (cullMode != (int)gstate_cull_mode())
		{
			/* We rewrote everything to the old cull mode, so flush first. */
			draw_engine_flush(g->drawEngine);

			/* Now update things for next time. */
			gstate.cmdmem[GE_CMD_CULL] ^= 1;
			gstate_c_dirty(DIRTY_RASTER_STATE);
		}
	}

	cycles = g->vertexCost * totalVertCount;
	gpuStats.perFrame.vertexGPUCycles += cycles;

	if (!psp_compat_flags()->FastEmulatedGPU)
		g->cyclesExecuted += cycles;
}

static void exec_bezier(gpu_common_t *g, u32 op, u32 diff)
{
	bool changed;
	VirtualFramebuffer *vfb;
	const void *control_points;
	const void *indices;
	u32 vertType;
	curve_t curve;
	int bytesRead;
	int count;

	gpu_update_matrix_products();

	/* We don't dirty on normal changes anymore as we prescale, but it's needed for splines/bezier. */
	gstate_c.framebufFormat = gstate_frame_buf_format();

	/* This also make skipping drawing very effective. */
	vfb = fbm_set_render_target(g->framebuffers, gstate_c_is_dirty(DIRTY_FRAMEBUF), gstate_c.skipDrawReason, &changed);
	if (changed)
		draw_engine_flush_depth(g->drawEngine);
	if (gstate_c.skipDrawReason & (SKIPDRAW_SKIPFRAME | SKIPDRAW_NON_DISPLAYED_FB))
	{
		/* TODO: Should this eat some cycles?  Probably yes.  Not sure if important. */
		return;
	}

	gpu_hw_check_depth_usage(g, vfb);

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

	if (vertTypeIsSkinningEnabled(vertType))
		DEBUG_LOG(LOG_G3D, "Unusual bezier/spline vtype: %08x, morph: %d, bones: %d", vertType, (vertType & GE_VTYPE_MORPHCOUNT_MASK) >> GE_VTYPE_MORPHCOUNT_SHIFT, vertTypeGetNumBoneWeights(vertType));

	/* Can't flush after setting gstate_c.submitType below since it'll be a mess - it must be done already. */
	if (g->flushOnParams)
		draw_engine_flush(g->drawEngine);

	curve_init(&curve, op, false);

	gpu_set_draw_type(g, DRAW_BEZIER, PatchPrimToPrim(curve.prim));

	/* We need to dirty UVSCALEOFFSET here because we look at the submit type when setting that uniform. */
	gstate_c_dirty(DIRTY_RASTER_STATE | DIRTY_VERTEXSHADER_STATE | DIRTY_UVSCALEOFFSET);
	gstate_c.submitType = SUBMIT_BEZIER;

	bytesRead = 0;
	draw_engine_submit_curve(g->drawEngine, control_points, indices, &curve, gstate.vertType, &bytesRead);

	gstate_c_dirty(DIRTY_RASTER_STATE | DIRTY_VERTEXSHADER_STATE | DIRTY_UVSCALEOFFSET);
	gstate_c.submitType = SUBMIT_DRAW;

	/* After drawing, we advance pointers - see exec_prim() which does the same. */
	count = curve.num_points_u * curve.num_points_v;
	gstate_c_advance_verts(vertType, count, bytesRead);
}

static void exec_spline(gpu_common_t *g, u32 op, u32 diff)
{
	bool changed;
	VirtualFramebuffer *vfb;
	const void *control_points;
	const void *indices;
	u32 vertType;
	curve_t curve;
	int bytesRead;
	int count;

	gpu_update_matrix_products();

	/* We don't dirty on normal changes anymore as we prescale, but it's needed for splines/bezier. */
	gstate_c.framebufFormat = gstate_frame_buf_format();

	/* This also make skipping drawing very effective. */
	vfb = fbm_set_render_target(g->framebuffers, gstate_c_is_dirty(DIRTY_FRAMEBUF), gstate_c.skipDrawReason, &changed);
	if (changed)
		draw_engine_flush_depth(g->drawEngine);
	if (gstate_c.skipDrawReason & (SKIPDRAW_SKIPFRAME | SKIPDRAW_NON_DISPLAYED_FB))
	{
		/* TODO: Should this eat some cycles?  Probably yes.  Not sure if important. */
		return;
	}

	gpu_hw_check_depth_usage(g, vfb);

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

	if (vertTypeIsSkinningEnabled(vertType))
		WARN_LOG_ONCE(unusualcurve, LOG_G3D, "Unusual bezier/spline vtype: %08x, morph: %d, bones: %d", vertType, (vertType & GE_VTYPE_MORPHCOUNT_MASK) >> GE_VTYPE_MORPHCOUNT_SHIFT, vertTypeGetNumBoneWeights(vertType));

	/* Can't flush after setting gstate_c.submitType below since it'll be a mess - it must be done already. */
	if (g->flushOnParams)
		draw_engine_flush(g->drawEngine);

	curve_init(&curve, op, true);

	gpu_set_draw_type(g, DRAW_SPLINE, PatchPrimToPrim(curve.prim));

	/* We need to dirty UVSCALEOFFSET here because we look at the submit type when setting that uniform. */
	gstate_c_dirty(DIRTY_RASTER_STATE | DIRTY_VERTEXSHADER_STATE | DIRTY_UVSCALEOFFSET);
	gstate_c.submitType = SUBMIT_SPLINE;

	bytesRead = 0;
	draw_engine_submit_curve(g->drawEngine, control_points, indices, &curve, gstate.vertType, &bytesRead);

	gstate_c_dirty(DIRTY_RASTER_STATE | DIRTY_VERTEXSHADER_STATE | DIRTY_UVSCALEOFFSET);
	gstate_c.submitType = SUBMIT_DRAW;

	/* After drawing, we advance pointers - see exec_prim() which does the same. */
	count = curve.num_points_u * curve.num_points_v;
	gstate_c_advance_verts(vertType, count, bytesRead);
}

static void exec_block_transfer(gpu_common_t *g, u32 op, u32 diff)
{
	draw_engine_flush_depth(g->drawEngine);
	draw_engine_flush(g->drawEngine);

	gstate_c.framebufFormat = gstate_frame_buf_format();

	/* and take appropriate action. This is a block transfer between RAM and VRAM, or vice versa.
	 * Can we skip this on SkipDraw? */
	gpu_block_transfer(g, gstate_c.skipDrawReason);
}

static void exec_tex_size(gpu_common_t *g, u32 op, u32 diff)
{
	/* Render to texture may have overridden the width/height.
	 * Don't reset it unless the size is different / the texture has changed. */
	if (diff || gstate_c_is_dirty(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS))
	{
		gstate_c.curTextureWidth = gstate_texture_width(0);
		gstate_c.curTextureHeight = gstate_texture_height(0);
		/* We will need to reset the texture now. */
		gstate_c_dirty(DIRTY_TEXTURE_PARAMS);
	}
}

static void exec_tex_level(gpu_common_t *g, u32 op, u32 diff)
{
	/* TODO: If you change the rules here, don't forget to update the inner interpreter in exec_prim(). */
	if (diff == 0xFFFFFFFF)
		return;

	gstate.texlevel ^= diff;

	if (diff & 0xFF0000)
	{
		/* Piggyback on this flag for 3D textures. */
		gstate_c_dirty(DIRTY_MIPBIAS);
	}
	if (gstate_tex_level_mode() != GE_TEXLEVEL_MODE_AUTO && (0x00FF0000 & gstate.texlevel) != 0)
		draw_engine_flush(g->drawEngine);

	gstate.texlevel ^= diff;

	gstate_c_dirty(DIRTY_TEXTURE_PARAMS | DIRTY_FRAGMENTSHADER_STATE);
}

static void exec_load_clut(gpu_common_t *g, u32 op, u32 diff)
{
	gstate_c_dirty(DIRTY_TEXTURE_PARAMS);
	texture_cache_load_clut(g->textureCache, gstate_clut_address(), gstate_clut_load_bytes());
}

static void exec_world_matrix_number(gpu_common_t *g, u32 op, u32 diff)
{
	const u32 *src;
	u32 *dst;
	int end;
	int i;
	bool fastLoad;
	int count;

	if (!g->currentList)
	{
		gstate.worldmtxnum = (GE_CMD_WORLDMATRIXNUMBER << 24) | (op & 0xF);
		return;
	}

	/* This is almost always followed by GE_CMD_WORLDMATRIXDATA. */
	src = (const u32 *)GetPointerUnchecked(g->currentList->pc + 4);
	dst = (u32 *)(gstate.worldMatrix + (op & 0xF));
	end = 12 - (op & 0xF);
	i = 0;

	fastLoad = end > 0;
	/* Stalling in the middle of a matrix would be stupid, I doubt this check is necessary. */
	if (g->currentList->pc < g->currentList->stall && g->currentList->pc + end * 4 >= g->currentList->stall)
		fastLoad = false;

	if (fastLoad)
	{
		while ((src[i] >> 24) == GE_CMD_WORLDMATRIXDATA)
		{
			const u32 newVal = src[i] << 8;

			if (dst[i] != newVal)
			{
				draw_engine_flush(g->drawEngine);
				dst[i] = newVal;
				gstate_c_dirty(DIRTY_WORLDMATRIX | DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_CULL_MATRIX);
			}
			if (++i >= end)
				break;
		}
	}

	count = i;
	gstate.worldmtxnum = (GE_CMD_WORLDMATRIXNUMBER << 24) | ((op & 0xF) + count);

	/* Skip over the loaded data, it's done now. */
	gpu_update_pc(g, g->currentList->pc, g->currentList->pc + count * 4);
	g->currentList->pc += count * 4;
}

static void exec_world_matrix_data(gpu_common_t *g, u32 op, u32 diff)
{
	/* Note: it's uncommon to get here now, see above. */
	int num = gstate.worldmtxnum & 0x00FFFFFF;
	u32 newVal = op << 8;

	if (num < 12 && newVal != ((const u32 *)gstate.worldMatrix)[num])
	{
		draw_engine_flush(g->drawEngine);
		((u32 *)gstate.worldMatrix)[num] = newVal;
		gstate_c_dirty(DIRTY_WORLDMATRIX | DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_CULL_MATRIX);
	}
	num++;
	gstate.worldmtxnum = (GE_CMD_WORLDMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.worldmtxdata = GE_CMD_WORLDMATRIXDATA << 24;
}

static void exec_view_matrix_number(gpu_common_t *g, u32 op, u32 diff)
{
	const u32 *src;
	u32 *dst;
	int end;
	int i;
	bool fastLoad;
	int count;

	if (!g->currentList)
	{
		gstate.viewmtxnum = (GE_CMD_VIEWMATRIXNUMBER << 24) | (op & 0xF);
		return;
	}

	/* This is almost always followed by GE_CMD_VIEWMATRIXDATA. */
	src = (const u32 *)GetPointerUnchecked(g->currentList->pc + 4);
	dst = (u32 *)(gstate.viewMatrix + (op & 0xF));
	end = 12 - (op & 0xF);
	i = 0;

	fastLoad = end > 0;
	if (g->currentList->pc < g->currentList->stall && g->currentList->pc + end * 4 >= g->currentList->stall)
		fastLoad = false;

	if (fastLoad)
	{
		while ((src[i] >> 24) == GE_CMD_VIEWMATRIXDATA)
		{
			const u32 newVal = src[i] << 8;

			if (dst[i] != newVal)
			{
				draw_engine_flush(g->drawEngine);
				dst[i] = newVal;
				gstate_c_dirty(DIRTY_VIEWMATRIX | DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_VIEW_PROJ_MATRIX | DIRTY_CULL_MATRIX);
			}
			if (++i >= end)
				break;
		}
	}

	count = i;
	gstate.viewmtxnum = (GE_CMD_VIEWMATRIXNUMBER << 24) | ((op & 0xF) + count);

	/* Skip over the loaded data, it's done now. */
	gpu_update_pc(g, g->currentList->pc, g->currentList->pc + count * 4);
	g->currentList->pc += count * 4;
}

static void exec_view_matrix_data(gpu_common_t *g, u32 op, u32 diff)
{
	/* Note: it's uncommon to get here now, see above. */
	int num = gstate.viewmtxnum & 0x00FFFFFF;
	u32 newVal = op << 8;

	if (num < 12 && newVal != ((const u32 *)gstate.viewMatrix)[num])
	{
		draw_engine_flush(g->drawEngine);
		((u32 *)gstate.viewMatrix)[num] = newVal;
		gstate_c_dirty(DIRTY_VIEWMATRIX | DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_VIEW_PROJ_MATRIX | DIRTY_CULL_MATRIX);
	}
	num++;
	gstate.viewmtxnum = (GE_CMD_VIEWMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.viewmtxdata = GE_CMD_VIEWMATRIXDATA << 24;
}

static void exec_proj_matrix_number(gpu_common_t *g, u32 op, u32 diff)
{
	const u32 *src;
	u32 *dst;
	int end;
	int i;
	bool fastLoad;
	int count;

	if (!g->currentList)
	{
		gstate.projmtxnum = (GE_CMD_PROJMATRIXNUMBER << 24) | (op & 0xF);
		return;
	}

	/* This is almost always followed by GE_CMD_PROJMATRIXDATA. */
	src = (const u32 *)GetPointerUnchecked(g->currentList->pc + 4);
	dst = (u32 *)(gstate.projMatrix + (op & 0xF));
	end = 16 - (op & 0xF);
	i = 0;

	fastLoad = true;
	if (g->currentList->pc < g->currentList->stall && g->currentList->pc + end * 4 >= g->currentList->stall)
		fastLoad = false;

	if (fastLoad)
	{
		while ((src[i] >> 24) == GE_CMD_PROJMATRIXDATA)
		{
			const u32 newVal = src[i] << 8;

			if (dst[i] != newVal)
			{
				draw_engine_flush(g->drawEngine);
				dst[i] = newVal;
				gstate_c_dirty(DIRTY_PROJMATRIX | DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_VIEW_PROJ_MATRIX | DIRTY_CULL_MATRIX);
			}
			if (++i >= end)
				break;
		}
	}

	count = i;
	gstate.projmtxnum = (GE_CMD_PROJMATRIXNUMBER << 24) | ((op & 0xF) + count);

	/* Skip over the loaded data, it's done now. */
	gpu_update_pc(g, g->currentList->pc, g->currentList->pc + count * 4);
	g->currentList->pc += count * 4;
}

static void exec_proj_matrix_data(gpu_common_t *g, u32 op, u32 diff)
{
	/* Note: it's uncommon to get here now, see above. */
	int num = gstate.projmtxnum & 0x00FFFFFF;
	u32 newVal = op << 8;

	if (num < 16 && newVal != ((const u32 *)gstate.projMatrix)[num])
	{
		draw_engine_flush(g->drawEngine);
		((u32 *)gstate.projMatrix)[num] = newVal;
		gstate_c_dirty(DIRTY_PROJMATRIX | DIRTY_WORLD_VIEW_PROJ_MATRIX | DIRTY_VIEW_PROJ_MATRIX | DIRTY_CULL_MATRIX);
	}
	num++;
	if (num <= 16)
		gstate.projmtxnum = (GE_CMD_PROJMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.projmtxdata = GE_CMD_PROJMATRIXDATA << 24;
}

static void exec_tgen_matrix_number(gpu_common_t *g, u32 op, u32 diff)
{
	const u32 *src;
	u32 *dst;
	int end;
	int i;
	bool fastLoad;
	int count;

	if (!g->currentList)
	{
		gstate.texmtxnum = (GE_CMD_TGENMATRIXNUMBER << 24) | (op & 0xF);
		return;
	}

	/* This is almost always followed by GE_CMD_TGENMATRIXDATA. */
	src = (const u32 *)GetPointerUnchecked(g->currentList->pc + 4);
	dst = (u32 *)(gstate.tgenMatrix + (op & 0xF));
	end = 12 - (op & 0xF);
	i = 0;

	fastLoad = end > 0;
	if (g->currentList->pc < g->currentList->stall && g->currentList->pc + end * 4 >= g->currentList->stall)
		fastLoad = false;

	if (fastLoad)
	{
		while ((src[i] >> 24) == GE_CMD_TGENMATRIXDATA)
		{
			const u32 newVal = src[i] << 8;

			if (dst[i] != newVal)
			{
				draw_engine_flush(g->drawEngine);
				dst[i] = newVal;
				/* We check the matrix to see if we need projection. */
				gstate_c_dirty(DIRTY_TEXMATRIX | DIRTY_FRAGMENTSHADER_STATE);
			}
			if (++i >= end)
				break;
		}
	}

	count = i;
	gstate.texmtxnum = (GE_CMD_TGENMATRIXNUMBER << 24) | ((op & 0xF) + count);

	/* Skip over the loaded data, it's done now. */
	gpu_update_pc(g, g->currentList->pc, g->currentList->pc + count * 4);
	g->currentList->pc += count * 4;
}

static void exec_tgen_matrix_data(gpu_common_t *g, u32 op, u32 diff)
{
	/* Note: it's uncommon to get here now, see above. */
	int num = gstate.texmtxnum & 0x00FFFFFF;
	u32 newVal = op << 8;

	if (num < 12 && newVal != ((const u32 *)gstate.tgenMatrix)[num])
	{
		draw_engine_flush(g->drawEngine);
		((u32 *)gstate.tgenMatrix)[num] = newVal;
		gstate_c_dirty(DIRTY_TEXMATRIX | DIRTY_FRAGMENTSHADER_STATE); /* We check the matrix to see if we need projection */
	}
	num++;
	gstate.texmtxnum = (GE_CMD_TGENMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.texmtxdata = GE_CMD_TGENMATRIXDATA << 24;
}

static void exec_bone_matrix_number(gpu_common_t *g, u32 op, u32 diff)
{
	const u32 *src;
	u32 *dst;
	int end;
	int i;
	bool fastLoad;
	int count;

	if (!g->currentList)
	{
		gstate.boneMatrixNumber = (GE_CMD_BONEMATRIXNUMBER << 24) | (op & 0x7F);
		return;
	}

	/* This is almost always followed by GE_CMD_BONEMATRIXDATA. */
	src = (const u32 *)GetPointerUnchecked(g->currentList->pc + 4);
	dst = (u32 *)(gstate.boneMatrix + (op & 0x7F));
	end = 12 * 8 - (op & 0x7F);
	i = 0;

	fastLoad = end > 0;
	if (g->currentList->pc < g->currentList->stall && g->currentList->pc + end * 4 >= g->currentList->stall)
		fastLoad = false;

	if (fastLoad)
	{
		while ((src[i] >> 24) == GE_CMD_BONEMATRIXDATA)
		{
			dst[i] = src[i] << 8;
			if (++i >= end)
				break;
		}
	}

	count = i;
	gstate.boneMatrixNumber = (GE_CMD_BONEMATRIXNUMBER << 24) | ((op & 0x7F) + count);

	/* Skip over the loaded data, it's done now. */
	gpu_update_pc(g, g->currentList->pc, g->currentList->pc + count * 4);
	g->currentList->pc += count * 4;
}

static void exec_bone_matrix_data(gpu_common_t *g, u32 op, u32 diff)
{
	/* Note: it's uncommon to get here now, see above. */
	int num = gstate.boneMatrixNumber & 0x00FFFFFF;
	u32 newVal = op << 8;

	if (num < 96 && newVal != ((const u32 *)gstate.boneMatrix)[num])
	{
		/* Bone matrices should NOT flush, as we're always doing skinning in decode nowadays! */
		((u32 *)gstate.boneMatrix)[num] = newVal;
	}
	num++;
	gstate.boneMatrixNumber = (GE_CMD_BONEMATRIXNUMBER << 24) | (num & 0x00FFFFFF);
	gstate.boneMatrixData = GE_CMD_BONEMATRIXDATA << 24;
}

static void exec_tex_flush(gpu_common_t *g, u32 op, u32 diff)
{
	/* Games call this when they need the effect of drawing to be visible to texturing.
	 * And for a bunch of other reasons, but either way, this is what we need to do.
	 * It's possible we could also use this as a hint for the texture cache somehow. */
	g->framebuffers->currentFramebufferCopy = NULL;
}

bool gpu_hw_memory_copy(gpu_common_t *g, u32 dest, u32 src, int size, int flags)
{
	if (size > 0 && (fbm_has_video(src, size) || fbm_has_video(dest, size)))
	{
		ResolveVideoMemory(src, size);
		ResolveVideoMemory(dest, size);
		gpu_hw_invalidate(g, dest, size, GPU_INVALIDATE_HINT);
		return false;
	}
	if (size == 0)
		return false;

	/* If dest is not a valid address, just ignore. */
	if (!IsValidAddress(dest))
		return false;

	/* Check for invalid memory range. Should we reject? For now, let's clamp it. */
	if (ClampValidSizeAt(dest, size) < (u32)size)
	{
		ERROR_LOG_ONCE(invalidmemset, LOG_G3D, "PerformMemorySet with invalid range: %08x, size %d", dest, size);
		size = ClampValidSizeAt(dest, size);
	}

	/* Track stray copies of a framebuffer in RAM. MotoGP does this. */
	if (fbm_may_intersect(g->framebuffers, src) || fbm_may_intersect(g->framebuffers, dest))
	{
		const bool copied = fbm_memory_copy(g->framebuffers, src, dest, size, flags, gstate_c.skipDrawReason);

		/* We use matching values in PerformReadbackToMemory/PerformWriteColorFromMemory.
		 * Since they're identical we don't need to copy. */
		if (!copied && dest != src && IsValidRange(dest, size) && IsValidRange(src, size))
			memcpy(GetPointerWriteUnchecked(dest), GetPointerUnchecked(src), size);
		gpu_hw_invalidate(g, dest, size, GPU_INVALIDATE_HINT);
		return true;
	}

	gpu_hw_invalidate(g, dest, size, GPU_INVALIDATE_HINT);
	return false;
}

bool gpu_hw_memory_set(gpu_common_t *g, u32 dest, u8 v, int size)
{
	if (size == 0)
		return false;

	/* If dest is not a valid address, just ignore. */
	if (!IsValidAddress(dest))
		return false;

	/* Check for invalid memory range. Should we reject? For now, let's clamp it. */
	if (ClampValidSizeAt(dest, size) < (u32)size)
	{
		ERROR_LOG_ONCE(invalidmemset, LOG_G3D, "PerformMemorySet with invalid range: %08x, size %d", dest, size);
		size = ClampValidSizeAt(dest, size);
	}

	/* This may indicate a memset, usually to 0, of a framebuffer. */
	if (fbm_may_intersect(g->framebuffers, dest))
	{
		MemsetGuest(dest, v, size);
		fbm_memory_copy(g->framebuffers, dest, dest, size, GPU_COPY_MEMSET, gstate_c.skipDrawReason);
		gpu_hw_invalidate(g, dest, size, GPU_INVALIDATE_HINT);
		return true;
	}

	/* Or perhaps a texture, let's invalidate. */
	gpu_hw_invalidate(g, dest, size, GPU_INVALIDATE_HINT);
	return false;
}

void gpu_hw_read_back(gpu_common_t *g, u32 address, int size)
{
	if (IsVRAMAddress(address))
		gpu_hw_memory_copy(g, address, address, size, GPU_COPY_FORCE_DST_MATCH_MEM);
}

void gpu_hw_write_color(gpu_common_t *g, u32 address, int size)
{
	if (IsVRAMAddress(address))
		gpu_hw_memory_copy(g, address, address, size, GPU_COPY_FORCE_SRC_MATCH_MEM);
}

void gpu_hw_end_frame(gpu_common_t *g)
{
	/* Probably not necessary. */
	if (g->draw)
		draw_invalidate(g->draw);
}

void gpu_hw_device_lost(gpu_common_t *g)
{
	fbm_device_lost(g->framebuffers);
	g->draw = NULL;
	texture_cache_device_lost(g->textureCache);
	draw_engine_device_lost(g->drawEngine);
}

void gpu_hw_device_restore(gpu_common_t *g, DrawContext *draw)
{
	g->draw = draw;
	/* Look at the sizes again. */
	g->displayResized = true;
	g->renderResized = true;
	fbm_device_restore(g->framebuffers, draw);
	texture_cache_device_restore(g->textureCache, draw);
	draw_engine_device_restore(g->drawEngine, draw);

	gstate_c_set_use_flags(g->ops->features(g));
	gpu_hw_update_commands();
}
