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

#pragma once

/* The GE's registers and matrices, and what the core makes of them. GPU statistics are in GPU.h. */

#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/Serializer.h"
#include "GPU/GPU.h"
#include "GPU/ge_constants.h"
#include "GPU/Common/DirtyFlags.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GEState {
	GE_UNNAMED union {
		u32 cmdmem[256];
		GE_UNNAMED struct {
			u32 nop,
				vaddr,
				iaddr,
				pad00,
				prim,
				bezier,
				spline,
				boundBox,
				jump,
				bjump,
				call,
				ret,
				end,
				pad01,
				signal,
				finish,
				base,
				pad02,
				vertType,
				offsetAddr,
				origin,
				region1,
				region2,
				lightingEnable,
				lightEnable[4],
				depthClipEnable,
				cullfaceEnable,
				textureMapEnable, /* 0x1E GE_CMD_TEXTUREMAPENABLE */
				fogEnable,
				ditherEnable,
				alphaBlendEnable,
				alphaTestEnable,
				zTestEnable,
				stencilTestEnable,
				antiAliasEnable,
				patchCullEnable,
				colorTestEnable,
				logicOpEnable,
				pad03,
				boneMatrixNumber,
				boneMatrixData,
				morphwgt[8], /* dont use */
				pad04[2],
				patchdivision,
				patchprimitive,
				patchfacing,
				pad04_a,

				worldmtxnum, /* 0x3A */
				worldmtxdata, /* 0x3B */
				viewmtxnum, /* 0x3C */
				viewmtxdata, /* 0x3D */
				projmtxnum, /* 0x3E */
				projmtxdata, /* 0x3F */
				texmtxnum, /* 0x40 */
				texmtxdata, /* 0x41 */

				viewportxscale, /* 0x42 */
				viewportyscale, /* 0x43 */
				viewportzscale, /* 0x44 */
				viewportxcenter, /* 0x45 */
				viewportycenter, /* 0x46 */
				viewportzcenter, /* 0x47 */
				texscaleu, /* 0x48 */
				texscalev, /* 0x49 */
				texoffsetu, /* 0x4A */
				texoffsetv, /* 0x4B */
				offsetx, /* 0x4C */
				offsety, /* 0x4D */
				pad111[2],
				shademodel, /* 0x50 */
				reversenormals, /* 0x51 */
				pad222,
				materialupdate, /* 0x53 */
				materialemissive, /* 0x54 */
				materialambient, /* 0x55 */
				materialdiffuse, /* 0x56 */
				materialspecular, /* 0x57 */
				materialalpha, /* 0x58 */
				pad333[2],
				materialspecularcoef, /* 0x5B */
				ambientcolor, /* 0x5C */
				ambientalpha, /* 0x5D */
				lmode, /* 0x5E      GE_CMD_LIGHTMODE */
				ltype[4], /* 0x5F-0x62 GE_CMD_LIGHTTYPEx */
				lpos[12], /* 0x63-0x6E */
				ldir[12], /* 0x6F-0x7A */
				latt[12], /* 0x7B-0x86 */
				lconv[4], /* 0x87-0x8A */
				lcutoff[4], /* 0x8B-0x8E */
				lcolor[12], /* 0x8F-0x9A */
				cullmode, /* 0x9B */
				fbptr, /* 0x9C */
				fbwidth, /* 0x9D */
				zbptr, /* 0x9E */
				zbwidth, /* 0x9F */
				texaddr[8], /* 0xA0-0xA7 */
				texbufwidth[8], /* 0xA8-0xAF */
				clutaddr, /* 0xB0 */
				clutaddrupper, /* 0xB1 */
				transfersrc, /* 0xB2 */
				transfersrcw, /* 0xB3 */
				transferdst, /* 0xB4 */
				transferdstw, /* 0xB5 */
				padxxx[2],
				texsize[8], /* 0xB8-BF */
				texmapmode, /* 0xC0 */
				texshade, /* 0xC1 */
				texmode, /* 0xC2 GE_CMD_TEXMODE */
				texformat, /* 0xC3 */
				loadclut, /* 0xC4 */
				clutformat, /* 0xC5 */
				texfilter, /* 0xC6 */
				texwrap, /* 0xC7 */
				texlevel, /* 0xC8 */
				texfunc, /* 0xC9 */
				texenvcolor, /* 0xCA */
				texflush, /* 0xCB */
				texsync, /* 0xCC */
				fog1, /* 0xCD */
				fog2, /* 0xCE */
				fogcolor, /* 0xCF */
				texlodslope, /* 0xD0 */
				padxxxxxx, /* 0xD1 */
				framebufpixformat, /* 0xD2 */
				clearmode, /* 0xD3 GE_CMD_CLEARMODE */
				scissor1,
				scissor2,
				minz,
				maxz,
				colortest,
				colorref,
				colortestmask,
				alphatest,
				stenciltest,
				stencilop,
				ztestfunc,
				blend,
				blendfixa,
				blendfixb,
				dithmtx[4],
				lop, /* 0xE6 */
				zmsk,
				pmskc,
				pmska,
				transferstart,
				transfersrcpos,
				transferdstpos,
				pad99,
				transfersize, /* 0xEE */
				pad100, /* 0xEF */
				imm_vscx, /* 0xF0 */
				imm_vscy,
				imm_vscz,
				imm_vtcs,
				imm_vtct,
				imm_vtcq,
				imm_cv,
				imm_ap,
				imm_fc,
				imm_scv; /* 0xF9 */
				/* In the unlikely case we ever add anything else here, don't forget to update the padding on the next line! */
			u32 pad05[0xFF- 0xF9];
		};
	};

	/* These are not directly mapped, instead these are loaded one-by-one through special commands.
	 * However, these are actual state, and can be read back. */
	float worldMatrix[12]; /* 4x3 */
	float viewMatrix[12]; /* 4x3 */
	float projMatrix[16]; /* 4x4 */
	float tgenMatrix[12]; /* 4x3 */
	float boneMatrix[12 * 8]; /* Eight 4x3 bone matrices. */
} GEState;

extern GEState gstate;

/* We ignore the high bits of the framebuffer in gstate.fbwidth - even 0x08000000 renders to vRAM.
 * The top bits of mirroring are also not respected, so we mask them away. */
static INLINE u32 gstate_frame_buf_raw_address(void)
{
	return gstate.fbptr & 0x1FFFF0;
}

/* 0x44000000 is uncached VRAM. */
static INLINE u32 gstate_frame_buf_address(void)
{
	return 0x44000000 | gstate_frame_buf_raw_address();
}

static INLINE GEBufferFormat gstate_frame_buf_format(void)
{
	return (GEBufferFormat)(gstate.framebufpixformat & 3);
}

static INLINE int gstate_frame_buf_stride(void)
{
	return gstate.fbwidth&0x7FC;
}

static INLINE u32 gstate_depth_buf_raw_address(void)
{
	return gstate.zbptr & 0x1FFFF0;
}

static INLINE u32 gstate_depth_buf_address(void)
{
	return 0x44600000 | gstate_depth_buf_raw_address();
}

static INLINE int gstate_depth_buf_stride(void)
{
	return gstate.zbwidth&0x7FC;
}

/* Pixel Pipeline */
static INLINE bool gstate_is_mode_clear(void)
{
	return gstate.clearmode & 1;
}

static INLINE bool gstate_is_fog_enabled(void)
{
	return gstate.fogEnable & 1;
}

/* Cull */
static INLINE bool gstate_is_cull_enabled(void)
{
	return gstate.cullfaceEnable & 1;
}

static INLINE GECullMode gstate_cull_mode(void)
{
	return (GECullMode)(gstate.cullmode & 1);
}

/* Color Mask */
static INLINE bool gstate_is_clear_mode_color_mask(void)
{
	return (gstate.clearmode&0x100) != 0;
}

static INLINE bool gstate_is_clear_mode_alpha_mask(void)
{
	return (gstate.clearmode&0x200) != 0;
}

static INLINE bool gstate_is_clear_mode_depth_mask(void)
{
	return (gstate.clearmode&0x400) != 0;
}

/* Blend */
static INLINE GEBlendSrcFactor gstate_blend_func_a(void)
{
	return (GEBlendSrcFactor)(gstate.blend & 0xF);
}

static INLINE GEBlendDstFactor gstate_blend_func_b(void)
{
	return (GEBlendDstFactor)((gstate.blend >> 4) & 0xF);
}

static INLINE u32 gstate_fix_a(void)
{
	return gstate.blendfixa & 0xFFFFFF;
}

static INLINE u32 gstate_fix_b(void)
{
	return gstate.blendfixb & 0xFFFFFF;
}

static INLINE GEBlendMode gstate_blend_eq(void)
{
	return (GEBlendMode)((gstate.blend >> 8) & 0x7);
}

static INLINE bool gstate_is_alpha_blend_enabled(void)
{
	return gstate.alphaBlendEnable & 1;
}

/* AntiAlias */
static INLINE bool gstate_is_anti_alias_enabled(void)
{
	return gstate.antiAliasEnable & 1;
}

/* Dither */
static INLINE bool gstate_is_dither_enabled(void)
{
	return gstate.ditherEnable & 1;
}

static INLINE int gstate_dither_value(int x, int y)
{
	u8 raw = (gstate.dithmtx[y & 3] >> ((x & 3) * 4)) & 0xF;
	/* Apply sign extension to make 8-F negative, 0-7 positive. */
	return ((s8)(raw << 4)) >> 4;
}

/* Color Mask */
static INLINE u32 gstate_color_mask(void)
{
	return (gstate.pmskc & 0xFFFFFF) | ((gstate.pmska & 0xFF) << 24);
}

static INLINE u8 gstate_stencil_write_mask(void)
{
	return gstate.pmska & 0xFF;
}

static INLINE bool gstate_is_logic_op_enabled(void)
{
	return gstate.logicOpEnable & 1;
}

static INLINE GELogicOp gstate_logic_op(void)
{
	return (GELogicOp)(gstate.lop & 0xF);
}

/* Depth Test */
static INLINE bool gstate_is_depth_test_enabled(void)
{
	return gstate.zTestEnable & 1;
}

static INLINE bool gstate_is_depth_write_enabled(void)
{
	return !(gstate.zmsk & 1);
}

static INLINE GEComparison gstate_depth_test_function(void)
{
	return (GEComparison)(gstate.ztestfunc & 0x7);
}

static INLINE u16 gstate_depth_range_min(void)
{
	return gstate.minz & 0xFFFF;
}

static INLINE u16 gstate_depth_range_max(void)
{
	return gstate.maxz & 0xFFFF;
}

/* Stencil Test */
static INLINE bool gstate_is_stencil_test_enabled(void)
{
	return gstate.stencilTestEnable & 1;
}

static INLINE GEComparison gstate_stencil_test_function(void)
{
	return (GEComparison)(gstate.stenciltest & 0x7);
}

static INLINE int gstate_stencil_test_ref(void)
{
	return (gstate.stenciltest>>8) & 0xFF;
}

static INLINE int gstate_stencil_test_mask(void)
{
	return (gstate.stenciltest>>16) & 0xFF;
}

static INLINE GEStencilOp gstate_stencil_op_s_fail(void)
{
	return (GEStencilOp)(gstate.stencilop & 0x7);
}

static INLINE GEStencilOp gstate_stencil_op_z_fail(void)
{
	return (GEStencilOp)((gstate.stencilop>>8) & 0x7);
}

static INLINE GEStencilOp gstate_stencil_op_z_pass(void)
{
	return (GEStencilOp)((gstate.stencilop>>16) & 0x7);
}

/* Alpha Test */
static INLINE bool gstate_is_alpha_test_enabled(void)
{
	return gstate.alphaTestEnable & 1;
}

static INLINE GEComparison gstate_alpha_test_function(void)
{
	return (GEComparison)(gstate.alphatest & 0x7);
}

static INLINE int gstate_alpha_test_ref(void)
{
	return (gstate.alphatest >> 8) & 0xFF;
}

static INLINE int gstate_alpha_test_mask(void)
{
	return (gstate.alphatest >> 16) & 0xFF;
}

/* Color Test */
static INLINE bool gstate_is_color_test_enabled(void)
{
	return gstate.colorTestEnable & 1;
}

static INLINE GEComparison gstate_color_test_function(void)
{
	return (GEComparison)(gstate.colortest & 0x3);
}

static INLINE u32 gstate_color_test_ref(void)
{
	return gstate.colorref & 0xFFFFFF;
}

static INLINE u32 gstate_color_test_mask(void)
{
	return gstate.colortestmask & 0xFFFFFF;
}

/* Texturing
 * TODO: Verify gstate_texture_address() alignment? */
static INLINE u32 gstate_texture_address(int level)
{
	return (gstate.texaddr[level] & 0xFFFFF0) | ((gstate.texbufwidth[level] << 8) & 0x0F000000);
}

static INLINE int gstate_texture_width(int level)
{
	return 1 << (gstate.texsize[level] & 0xf);
}

static INLINE int gstate_texture_height(int level)
{
	return 1 << ((gstate.texsize[level] >> 8) & 0xf);
}

static INLINE u16 gstate_texture_dimension(int level)
{
	return  gstate.texsize[level] & 0xf0f;
}

static INLINE GETexLevelMode gstate_tex_level_mode(void)
{
	return (GETexLevelMode)(gstate.texlevel & 0x3);
}

static INLINE int gstate_tex_level_offset16(void)
{
	return (int)(s8)((gstate.texlevel >> 16) & 0xFF);
}

static INLINE bool gstate_is_texture_map_enabled(void)
{
	return gstate.textureMapEnable & 1;
}

static INLINE GETexFunc gstate_texture_function(void)
{
	return (GETexFunc)(gstate.texfunc & 0x7);
}

static INLINE bool gstate_is_color_doubling_enabled(void)
{
	return (gstate.texfunc & 0x10000) != 0;
}

static INLINE bool gstate_is_texture_alpha_used(void)
{
	return (gstate.texfunc & 0x100) != 0;
}

static INLINE GETextureFormat gstate_texture_format(void)
{
	return (GETextureFormat)(gstate.texformat & 0xF);
}

/* GE_TFMT_CLUT4 - GE_TFMT_CLUT32 are 0b1xx. */
static INLINE bool gstate_is_texture_format_indexed(void)
{
	return (gstate.texformat & 4) != 0;
}

static INLINE int gstate_texture_env_col_rgb(void)
{
	return gstate.texenvcolor & 0x00FFFFFF;
}

static INLINE u32 gstate_clut_address(void)
{
	return (gstate.clutaddr & 0x00FFFFF0) | ((gstate.clutaddrupper << 8) & 0x0F000000);
}

static INLINE int gstate_clut_load_blocks(void)
{
	/* The PSP only supports 0x3F, but Misshitsu no Sacrifice has extra color data (see #15727.)
	 * 0x40 would be 0, which would be a no-op, so we allow it. */
	if ((gstate.loadclut & 0x7F) == 0x40)
		return 0x40;
	return gstate.loadclut & 0x3F;
}

static INLINE int gstate_clut_load_bytes(void)
{
	return gstate_clut_load_blocks() * 32;
}

static INLINE GEPaletteFormat gstate_clut_palette_format(void)
{
	return (GEPaletteFormat)(gstate.clutformat & 3);
}

static INLINE int gstate_clut_index_shift(void)
{
	return (gstate.clutformat >> 2) & 0x1F;
}

static INLINE int gstate_clut_index_mask(void)
{
	return (gstate.clutformat >> 8) & 0xFF;
}

static INLINE int gstate_clut_index_start_pos(void)
{
	return ((gstate.clutformat >> 16) & 0x1F) << 4;
}

static INLINE u32 gstate_transform_clut_index(u32 index)
{
	/* We need to wrap any entries beyond the first 1024 bytes. */
	u32 mask = gstate_clut_palette_format() == GE_CMODE_32BIT_ABGR8888 ? 0xFF : 0x1FF;
	return ((index >> gstate_clut_index_shift()) & gstate_clut_index_mask()) | (gstate_clut_index_start_pos() & mask);
}

/* Meaning, no special mask, shift, or start pos. */
static INLINE bool gstate_is_clut_index_simple(void)
{
	return (gstate.clutformat & ~3) == 0xC500FF00;
}

static INLINE bool gstate_is_texture_swizzled(void)
{
	return gstate.texmode & 1;
}

static INLINE bool gstate_is_clut_shared_for_mipmaps(void)
{
	return (gstate.texmode & 0x100) == 0;
}

static INLINE bool gstate_is_mipmap_enabled(void)
{
	return (gstate.texfilter & 4) != 0;
}

static INLINE bool gstate_is_mipmap_filtering_enabled(void)
{
	return (gstate.texfilter & 2) != 0;
}

static INLINE bool gstate_is_minify_filtering_enabled(void)
{
	return (gstate.texfilter & 1) != 0;
}

static INLINE bool gstate_is_magnify_filtering_enabled(void)
{
	return (gstate.texfilter >> 8) & 1;
}

static INLINE int gstate_texture_max_level(void)
{
	return (gstate.texmode >> 16) & 0x7;
}

static INLINE float gstate_texture_lod_slope(void)
{
	return getFloat24(gstate.texlodslope);
}

/* Lighting */
static INLINE bool gstate_is_lighting_enabled(void)
{
	return gstate.lightingEnable & 1;
}

static INLINE bool gstate_is_light_chan_enabled(int chan)
{
	return gstate.lightEnable[chan] & 1;
}

static INLINE GELightComputation gstate_light_computation(int chan)
{
	return (GELightComputation)(gstate.ltype[chan] & 0x3);
}

static INLINE bool gstate_is_using_powered_diffuse_light(int chan)
{
	return gstate_light_computation(chan) == GE_LIGHTCOMP_ONLYPOWDIFFUSE;
}

static INLINE bool gstate_is_using_specular_light(int chan)
{
	return gstate_light_computation(chan) == GE_LIGHTCOMP_BOTH;
}

static INLINE bool gstate_is_using_secondary_color(void)
{
	return gstate.lmode & 1;
}

static INLINE GELightType gstate_light_type(int chan)
{
	return (GELightType)((gstate.ltype[chan] >> 8) & 3);
}

static INLINE bool gstate_is_directional_light(int chan)
{
	return gstate_light_type(chan) == GE_LIGHTTYPE_DIRECTIONAL;
}

static INLINE bool gstate_is_spot_light(int chan)
{
	return gstate_light_type(chan) >= GE_LIGHTTYPE_SPOT;
}

static INLINE GEShadeMode gstate_shade_mode(void)
{
	return (GEShadeMode)(gstate.shademodel & 1);
}

static INLINE unsigned int gstate_ambient_a(void)
{
	return gstate.ambientalpha&0xFF;
}

static INLINE unsigned int gstate_ambient_rgba(void)
{
	return (gstate.ambientcolor&0xFFFFFF) | ((gstate.ambientalpha&0xFF)<<24);
}

static INLINE unsigned int gstate_material_update(void)
{
	return gstate.materialupdate & 7;
}

static INLINE unsigned int gstate_material_ambient_r(void)
{
	return gstate.materialambient&0xFF;
}

static INLINE unsigned int gstate_material_ambient_g(void)
{
	return (gstate.materialambient>>8)&0xFF;
}

static INLINE unsigned int gstate_material_ambient_b(void)
{
	return (gstate.materialambient>>16)&0xFF;
}

static INLINE unsigned int gstate_material_ambient_a(void)
{
	return gstate.materialalpha&0xFF;
}

static INLINE unsigned int gstate_material_ambient_rgba(void)
{
	return (gstate.materialambient & 0x00FFFFFF) | (gstate.materialalpha << 24);
}

static INLINE unsigned int gstate_material_diffuse(void)
{
	return gstate.materialdiffuse & 0xffffff;
}

static INLINE unsigned int gstate_material_emissive(void)
{
	return gstate.materialemissive & 0xffffff;
}

static INLINE unsigned int gstate_material_specular(void)
{
	return gstate.materialspecular & 0xffffff;
}

static INLINE float gstate_material_specular_coef(void)
{
	return getFloat24(gstate.materialspecularcoef);
}

static INLINE unsigned int gstate_light_ambient_color(int chan)
{
	return gstate.lcolor[chan*3]&0xFFFFFF;
}

static INLINE unsigned int gstate_diffuse_color(int chan)
{
	return gstate.lcolor[1+chan*3]&0xFFFFFF;
}

static INLINE unsigned int gstate_specular_color(int chan)
{
	return gstate.lcolor[2+chan*3]&0xFFFFFF;
}

static INLINE int gstate_patch_division_u(void)
{
	return gstate.patchdivision & 0x7F;
}

static INLINE int gstate_patch_division_v(void)
{
	return (gstate.patchdivision >> 8) & 0x7F;
}

/* UV gen */
/* 2 bits */
static INLINE GETexMapMode gstate_uv_gen_mode(void)
{
	return (GETexMapMode)(gstate.texmapmode & 3);
}

/* 2 bits */
static INLINE GETexProjMapMode gstate_uv_proj_mode(void)
{
	return (GETexProjMapMode)((gstate.texmapmode >> 8) & 3);
}

/* 2 bits */
static INLINE int gstate_uvls0(void)
{
	return gstate.texshade & 0x3;
}

/* 2 bits */
static INLINE int gstate_uvls1(void)
{
	return (gstate.texshade >> 8) & 0x3;
}

static INLINE bool gstate_is_tex_coord_clamped_s(void)
{
	return gstate.texwrap & 1;
}

static INLINE bool gstate_is_tex_coord_clamped_t(void)
{
	return (gstate.texwrap >> 8) & 1;
}

static INLINE int gstate_scissor_x1(void)
{
	return gstate.scissor1 & 0x3FF;
}

static INLINE int gstate_scissor_y1(void)
{
	return (gstate.scissor1 >> 10) & 0x3FF;
}

static INLINE int gstate_scissor_x2(void)
{
	return gstate.scissor2 & 0x3FF;
}

static INLINE int gstate_scissor_y2(void)
{
	return (gstate.scissor2 >> 10) & 0x3FF;
}

/* When drawing, these registers do weird stuff. Must be set to 0 for normal behavior. */
static INLINE int gstate_region_rate_x(void)
{
	return 0x100 + (gstate.region1 & 0x3FF);
}

static INLINE int gstate_region_rate_y(void)
{
	return 0x100 + ((gstate.region1 >> 10) & 0x3FF);
}

/* gstate.However when testing for bbox culling, these do act like X1/X2. */
static INLINE int gstate_region_x1(void)
{
	return (gstate.region1 & 0x3FF);
}

static INLINE int gstate_region_y1(void)
{
	return (gstate.region1 >> 10) & 0x3FF;
}

static INLINE int gstate_region_x2(void)
{
	return (gstate.region2 & 0x3FF);
}

static INLINE int gstate_region_y2(void)
{
	return (gstate.region2 >> 10) & 0x3FF;
}

static INLINE bool gstate_is_depth_clip_enabled(void)
{
	return gstate.depthClipEnable & 1;
}

/* What the shaders and the code around them have to do about depth. Both assume non-through-mode. */
static INLINE bool gstate_needs_min_max_z(void)
{
	return gstate_depth_range_min() != 0 && gstate_depth_range_max() != 0xFFFF;
}

/* If depth clip is off, clamping does not happen, instead fragments are culled as normal. */
static INLINE bool gstate_needs_depth_clamp(void)
{
	return (gstate_depth_range_min() == 0 || gstate_depth_range_max() == 0xFFFF) && gstate_is_depth_clip_enabled();
}

/* Note that the X1/Y1/Z1 gstate.here does not mean the upper-left corner, but half the dimensions. X2/Y2/Z2 are the center. */
static INLINE float gstate_viewport_x_scale(void)
{
	return getFloat24(gstate.viewportxscale);
}

static INLINE float gstate_viewport_y_scale(void)
{
	return getFloat24(gstate.viewportyscale);
}

static INLINE float gstate_viewport_z_scale(void)
{
	return getFloat24(gstate.viewportzscale);
}

/* TODO: Rename to offset? */
static INLINE float gstate_viewport_x_center(void)
{
	return getFloat24(gstate.viewportxcenter);
}

static INLINE float gstate_viewport_y_center(void)
{
	return getFloat24(gstate.viewportycenter);
}

static INLINE float gstate_viewport_z_center(void)
{
	return getFloat24(gstate.viewportzcenter);
}

/* Fixed 12.4 point. */
static INLINE int gstate_offset_x16(void)
{
	return gstate.offsetx & 0xFFFF;
}

static INLINE int gstate_offset_y16(void)
{
	return gstate.offsety & 0xFFFF;
}

static INLINE float gstate_offset_x(void)
{
	return (float)gstate_offset_x16() / 16.0f;
}

static INLINE float gstate_offset_y(void)
{
	return (float)gstate_offset_y16() / 16.0f;
}

/* Vertex type */
static INLINE bool gstate_is_mode_through(void)
{
	return (gstate.vertType & GE_VTYPE_THROUGH) != 0;
}

static INLINE bool gstate_are_normals_reversed(void)
{
	return gstate.reversenormals & 1;
}

static INLINE int gstate_num_morph_weights(void)
{
	return ((gstate.vertType & GE_VTYPE_MORPHCOUNT_MASK) >> GE_VTYPE_MORPHCOUNT_SHIFT) + 1;
}

static INLINE GEPatchPrimType gstate_patch_primitive_type(void)
{
	return (GEPatchPrimType)(gstate.patchprimitive & 3);
}

/* Transfers */
static INLINE u32 gstate_transfer_src_address(void)
{
	return (gstate.transfersrc & 0xFFFFF0) | ((gstate.transfersrcw & 0xFF0000) << 8);
}

/* Bits 0xf800 are ignored, > 0x400 is treated as 0. */
static INLINE u32 gstate_transfer_src_stride(void)
{
	int stride = gstate.transfersrcw & 0x7F8;
	return stride > 0x400 ? 0 : stride;
}

static INLINE int gstate_transfer_src_x(void)
{
	return (gstate.transfersrcpos >> 0) & 0x3FF;
}

static INLINE int gstate_transfer_src_y(void)
{
	return (gstate.transfersrcpos >> 10) & 0x3FF;
}

static INLINE u32 gstate_transfer_dst_address(void)
{
	return (gstate.transferdst & 0xFFFFF0) | ((gstate.transferdstw & 0xFF0000) << 8);
}

/* Bits 0xf800 are ignored, > 0x400 is treated as 0. */
static INLINE u32 gstate_transfer_dst_stride(void)
{
	int stride = gstate.transferdstw & 0x7F8;
	return stride > 0x400 ? 0 : stride;
}

static INLINE int gstate_transfer_dst_x(void)
{
	return (gstate.transferdstpos >> 0) & 0x3FF;
}

static INLINE int gstate_transfer_dst_y(void)
{
	return (gstate.transferdstpos >> 10) & 0x3FF;
}

static INLINE int gstate_transfer_width(void)
{
	return ((gstate.transfersize >> 0) & 0x3FF) + 1;
}

static INLINE int gstate_transfer_height(void)
{
	return ((gstate.transfersize >> 10) & 0x3FF) + 1;
}

static INLINE int gstate_transfer_bpp(void)
{
	return (gstate.transferstart & 1) ? 4 : 2;
}

void gstate_fast_load_bone_matrix(u32 addr);
void gstate_reset(void);
/* The 512 words a game can save the state as */
void gstate_save(u32 *ptr);
void gstate_restore(const u32 *ptr);

bool vertTypeIsSkinningEnabled(u32 vertType);

static INLINE int vertTypeGetNumBoneWeights(u32 vertType)
{
	return 1 + ((vertType & GE_VTYPE_WEIGHTCOUNT_MASK) >> GE_VTYPE_WEIGHTCOUNT_SHIFT);
}

/* The rest is cached simplified/converted data for fast access.
 * Does not need to be saved when saving/restoring context.
 *
 * Lots of this, however, is actual emulator state which must be saved when savestating.
 * vertexAddr, indexAddr, offsetAddr for example. */

typedef struct UVScale {
	float uScale, vScale;
	float uOff, vOff;
} UVScale;

/* These flags are mainly to make sure that we make decisions on code path in a single
 * location. Sometimes we need to take things into account in multiple places, it helps
 * to centralize into flags like this. They're also fast to check since the cache line
 * will be hot.
 * NOTE: Do not forget to update the string array at the end of GPUState.cpp! */
#define GPU_USE_DUALSOURCE_BLEND (1U << 0)
#define GPU_USE_LIGHT_UBERSHADER (1U << 1)
#define GPU_USE_FRAGMENT_TEST_CACHE (1U << 2)
#define GPU_USE_VS_RANGE_CULLING (1U << 3)
#define GPU_USE_BLEND_MINMAX (1U << 4)
#define GPU_USE_LOGIC_OP (1U << 5)  /* Free bits: 6-7 */
#define GPU_USE_ANISOTROPY (1U << 8)
#define GPU_USE_CLEAR_RAM_HACK (1U << 9)  /* Free bit: 10-12 */
#define GPU_USE_16BIT_FORMATS (1U << 13)
#define GPU_USE_DEPTH_CLAMP (1U << 14)
#define GPU_USE_SAMPLER_LOD_CONTROL (1U << 15)
#define GPU_USE_DEPTH_TEXTURE (1U << 16)  /* Free bit: 17 */
/* Free bit: 18 */
#define GPU_USE_FRAMEBUFFER_ARRAYS (1U << 19)
#define GPU_USE_FRAMEBUFFER_FETCH (1U << 20)
#define GPU_USE_FULL_PRECISION_IN_FRAGMENT (1U << 21)  /* Required for the min-max/depthclamp in fragment shader stuff */
#define GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT (1U << 22)
#define GPU_ROUND_DEPTH_TO_16BIT (1U << 23)  /* Can be disabled either per game or if we use a real 16-bit depth buffer */
#define GPU_USE_CLIP_DISTANCE (1U << 24)
#define GPU_USE_CULL_DISTANCE (1U << 25)
#define GPU_USE_SHADER_BLENDING (1U << 26)  /* This is set to false when skip buffer effects is enabled and GPU_USE_FRAMEBUFFER_FETCH is not. */
#define GPU_USE_NONBUFFERED_FLIP (1U << 27)  /* We use a flip hack to pretend the coordinate system is right-side-up, except if buffered rendering is off. */
#define GPU_USE_PRE_ROTATION (1U << 28)
#define GPU_USE_SINGLE_PASS_STEREO (1U << 30)
#define GPU_USE_SIMPLE_STEREO_PERSPECTIVE (1U << 31)

typedef struct KnownVertexBounds {
	u16 minU;
	u16 minV;
	u16 maxU;
	u16 maxV;
} KnownVertexBounds;

typedef enum SubmitType {
	SUBMIT_DRAW,
	SUBMIT_BEZIER,
	SUBMIT_SPLINE
} SubmitType;

typedef struct GPUStateCache {
	u32 useFlags_;
	u32 vertexAddr;
	u32 indexAddr;
	u32 offsetAddr;

	uint64_t dirty;

	bool usingDepth; /* For deferred depth copies. */
	bool clearingDepth;

	bool textureSolidAlpha;
	bool vertexFullAlpha;

	/* The PSP CPU can only safely modify textures *between* syncs, so we can safely cache textures without
	 * rehashing until the next sync. So for each texture we keep track which sync index we actually updated
	 * it on. */
	int textureSyncTimeDomain;

	int skipDrawReason;

	bool needShaderTexClamp;
	bool textureIsArray;
	bool textureIsFramebuffer;
	bool textureIsVideo;
	bool useFlagsChanged;

	float morphWeights[8];

	u32 curTextureWidth;
	u32 curTextureHeight;
	u32 actualTextureHeight;
	/* Only applied when needShaderTexClamp = true. */
	int curTextureXOffset;
	int curTextureYOffset;
	bool curTextureIs3D;

	/* Cached 4x4 products of the matrices.
	 * Useful for culling and extracing the final Z from vertices (so we can check if clipping is needed).
	 * Most often, world changes the most.
	 * We recompute viewproj when view or proj changes, and worldviewproj when world, view, or proj changes. */
	float viewproj[16];
	float worldviewproj[16];
	float cullMatrix[16];
	bool viewportNearPlaneMatchesOutput;

	KnownVertexBounds vertBounds;

	GEBufferFormat framebufFormat;
	/* Some games use a very specific masking setup to draw into the alpha channel of a 4444 target using the blue channel of a 565 target.
	 * This is done because on PSP you can't write to destination alpha, other than stencil values, which can't be set from a texture.
	 * Examples of games that do this: Outrun, Split/Second.
	 * We detect this case and go into a special drawing mode. */
	bool blueToAlpha;

	/* DST squared, used in Brave Story */
	bool dstSquared;

	/* TODO: These should be accessed from the current VFB object directly. */
	u32 curRTWidth;
	u32 curRTHeight;
	u32 curRTRenderWidth;
	u32 curRTRenderHeight;

	int curRTOffsetX;
	int curRTOffsetY;

	/* Set if we are doing hardware bezier/spline. */
	SubmitType submitType;
	int spline_num_points_u;

	ShaderDepalMode shaderDepalMode;
	GEBufferFormat depalTextureFormat;
} GPUStateCache;

extern GPUStateCache gstate_c;

/* Return true if ANY of flags are true. */
static INLINE bool gstate_c_use(u32 flags)
{
	return (gstate_c.useFlags_ & flags) != 0;
}

static INLINE u64 gstate_c_dirty_uniforms(void)
{
	return gstate_c.dirty & DIRTY_ALL_UNIFORMS;
}

static INLINE void gstate_c_dirty(u64 what)
{
	gstate_c.dirty |= what;
}

static INLINE void gstate_c_clean_uniforms(void)
{
	gstate_c.dirty &= ~DIRTY_ALL_UNIFORMS;
}

static INLINE void gstate_c_clean(u64 what)
{
	gstate_c.dirty &= ~what;
}

static INLINE bool gstate_c_is_dirty(u64 what)
{
	return (gstate_c.dirty & what) != 0ULL;
}

static INLINE void gstate_c_advance_verts(u32 vertType, int count, int bytesRead)
{
	if ((vertType & GE_VTYPE_IDX_MASK) != GE_VTYPE_IDX_NONE) {
		const int indexShift = ((vertType & GE_VTYPE_IDX_MASK) >> GE_VTYPE_IDX_SHIFT) - 1;
		gstate_c.indexAddr += count << indexShift;
	} else {
		gstate_c.vertexAddr += bytesRead;
	}
}

static INLINE void gstate_c_set_texture_solid_alpha(bool solidAlpha)
{
	if (solidAlpha != gstate_c.textureSolidAlpha) {
		gstate_c.textureSolidAlpha = solidAlpha;
		gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE | DIRTY_TEX_ALPHA_MUL);
	}
}

static INLINE void gstate_c_set_need_shader_texclamp(bool need)
{
	if (need != gstate_c.needShaderTexClamp) {
		gstate_c.needShaderTexClamp = need;
		gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
		if (need)
			gstate_c_dirty(DIRTY_TEXCLAMP);
	}
}

static INLINE void gstate_c_set_texture_is3_d(bool is3D)
{
	if (is3D != gstate_c.curTextureIs3D) {
		gstate_c.curTextureIs3D = is3D;
		gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE | (is3D ? DIRTY_MIPBIAS : 0));
	}
}

static INLINE void gstate_c_set_texture_is_array(bool isArrayTexture)
{
	if (gstate_c.textureIsArray != isArrayTexture) {
		gstate_c.textureIsArray = isArrayTexture;
		gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
	}
}

static INLINE void gstate_c_set_texture_is_video(bool isVideo)
{
	gstate_c.textureIsVideo = isVideo;
}

static INLINE void gstate_c_set_texture_is_framebuffer(bool isFramebuffer)
{
	if (gstate_c.textureIsFramebuffer != isFramebuffer) {
		gstate_c.textureIsFramebuffer = isFramebuffer;
		gstate_c_dirty(DIRTY_UVSCALEOFFSET);
	} else if (isFramebuffer) {
		/* Always gstate_c.dirty if it's a framebuffer, since the uniform value depends both
		 * on the specified texture size and the bound texture size. Makes things easier.
		 * TODO: Look at this again later. */
		gstate_c_dirty(DIRTY_UVSCALEOFFSET);
	}
}

/* When checking for a single flag, use gstate_c_use()/UseAll(). */
static INLINE u32 gstate_c_use_flags(void)
{
	return gstate_c.useFlags_;
}

static INLINE void gstate_c_set_cur_rt_offset(int xoff, int yoff)
{
	if (xoff != gstate_c.curRTOffsetX || yoff != gstate_c.curRTOffsetY) {
		gstate_c.curRTOffsetX = xoff;
		gstate_c.curRTOffsetY = yoff;
		gstate_c_dirty(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_FRAMEBUFFER_DIM);
	}
}

static INLINE void gstate_c_set_shader_depal(ShaderDepalMode mode, GEBufferFormat texFormat)
{
	if (mode != gstate_c.shaderDepalMode || (mode != SHADER_DEPAL_OFF && texFormat != gstate_c.depalTextureFormat)) {
		gstate_c.shaderDepalMode = mode;
		gstate_c.depalTextureFormat = texFormat;
		gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
	}
}

static INLINE u32 gstate_c_relative_address(u32 data)
{
	u32 baseExtended = ((gstate.base & 0x000F0000) << 8) | data;
	return (gstate_c.offsetAddr + baseExtended) & 0x0FFFFFFF;
}

/* Whether they changed since useFlagsChanged was cleared */
bool gstate_c_set_use_flags(u32 newFlags);
void gstate_c_reset(void);
void gstate_c_do_state(PointerWrap *p);

#ifdef __cplusplus
}
#endif
