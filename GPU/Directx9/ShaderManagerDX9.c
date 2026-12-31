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

#include "GPU/Directx9/GPU_DX9.h"

#include "Common/Data/Convert/SmallDataConvert.h"
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"
#include "GPU/GPUState.h"

/* Marks a vertex shader that tells the pixel shader where the target is under it. (IDs leave it free.) */
#define VS_KEY_SCREEN_VARYING ((VShaderID)1 << 63)

#define PIXEL_UNIFORMS (DIRTY_TEXENV | DIRTY_TEX_ALPHA_MUL | DIRTY_ALPHACOLORREF | DIRTY_ALPHACOLORMASK | DIRTY_FOGCOLOR | DIRTY_STENCILREPLACEVALUE | DIRTY_SHADERBLEND | DIRTY_TEXCLAMP | DIRTY_MIPBIAS | DIRTY_RASTER_OFFSET)

typedef char vertex_constant_layout[sizeof(UB_VS_FS_Base) == 27 * 16 ? 1 : -1];

void DescribeVertexShaderDX9(VShaderID id, d3d9sc_vertex_desc_t *desc)
{
	int i;

	memset(desc, 0, sizeof(*desc));
	desc->through = shader_id_bit(id, VS_BIT_IS_THROUGH);
	desc->transform = shader_id_bit(id, VS_BIT_USE_HW_TRANSFORM);
	desc->normal = shader_id_bit(id, VS_BIT_HAS_NORMAL);
	desc->texcoord = shader_id_bit(id, VS_BIT_HAS_TEXCOORD);
	desc->color = shader_id_bit(id, VS_BIT_HAS_COLOR);
	desc->secondary = shader_id_bit(id, VS_BIT_LMODE);
	desc->flip_normal = shader_id_bit(id, VS_BIT_NORM_REVERSE);
	desc->material_update = shader_id_bits(id, VS_BIT_MATERIAL_UPDATE, 3);
	desc->uv_mode = shader_id_bits(id, VS_BIT_UVGEN_MODE, 2);
	desc->uv_source = shader_id_bits(id, VS_BIT_UVPROJ_MODE, 2);
	desc->shade_light[0] = shader_id_bits(id, VS_BIT_LS0, 2);
	desc->shade_light[1] = shader_id_bits(id, VS_BIT_LS1, 2);
	desc->lighting = shader_id_bit(id, VS_BIT_LIGHTING_ENABLE);
	for (i = 0; i < 4; i++)
	{
		desc->light[i].enabled = shader_id_bit(id, VS_BIT_LIGHT0_ENABLE + i);
		desc->light[i].computation = shader_id_bits(id, VS_BIT_LIGHT0_COMP + 4 * i, 2);
		desc->light[i].type = shader_id_bits(id, VS_BIT_LIGHT0_TYPE + 4 * i, 2);
	}
	desc->range_cull = shader_id_bit(id, VS_BIT_VERTEX_RANGE_CULLING);
	desc->depth_clamp = shader_id_bit(id, VS_BIT_FS_DEPTH_CLAMP);
	desc->depth_varying = desc->depth_clamp || shader_id_bit(id, VS_BIT_FS_MINMAX_DISCARD);
}

void DescribeFragmentShaderDX9(FShaderID id, d3d9sc_pixel_desc_t *desc)
{
	memset(desc, 0, sizeof(*desc));
	desc->clear = shader_id_bit(id, FS_BIT_CLEARMODE);
	desc->texture = !shader_id_bit(id, FS_BIT_DO_TEXTURE) ? 0 : shader_id_bit(id, FS_BIT_3D_TEXTURE) ? 3 :
																									   2;
	desc->project = shader_id_bit(id, FS_BIT_DO_TEXTURE_PROJ);
	desc->function = shader_id_bits(id, FS_BIT_TEXFUNC, 3);
	desc->wrap = shader_id_bit(id, FS_BIT_SHADER_TEX_CLAMP);
	desc->clamp_s = shader_id_bit(id, FS_BIT_CLAMP_S);
	desc->clamp_t = shader_id_bit(id, FS_BIT_CLAMP_T);
	desc->secondary = shader_id_bit(id, FS_BIT_LMODE);
	desc->fog = shader_id_bit(id, FS_BIT_ENABLE_FOG);
	desc->alpha_test = shader_id_bit(id, FS_BIT_ALPHA_TEST);
	desc->alpha_func = shader_id_bits(id, FS_BIT_ALPHA_TEST_FUNC, 3);
	desc->alpha_zero = shader_id_bit(id, FS_BIT_ALPHA_AGAINST_ZERO);
	desc->color_test = shader_id_bit(id, FS_BIT_COLOR_TEST);
	desc->color_func = shader_id_bits(id, FS_BIT_COLOR_TEST_FUNC, 2);
	desc->color_zero = shader_id_bit(id, FS_BIT_COLOR_AGAINST_ZERO);
	desc->fail_to_zero = shader_id_bit(id, FS_BIT_TEST_DISCARD_TO_ZERO);
	desc->blend = shader_id_bits(id, FS_BIT_REPLACE_BLEND, 3);
	desc->blend_eq = shader_id_bits(id, FS_BIT_BLENDEQ, 3);
	desc->blend_a = shader_id_bits(id, FS_BIT_BLENDFUNC_A, 4);
	desc->blend_b = shader_id_bits(id, FS_BIT_BLENDFUNC_B, 4);
	desc->replace_alpha = shader_id_bits(id, FS_BIT_STENCIL_TO_ALPHA, 2) != REPLACE_ALPHA_NO;
	desc->stencil_value = shader_id_bits(id, FS_BIT_REPLACE_ALPHA_WITH_STENCIL_TYPE, 4);
	desc->logic = shader_id_bits(id, FS_BIT_SIMULATE_LOGIC_OP_TYPE, 2);
	desc->depth_test = shader_id_bit(id, FS_BIT_MINMAX_DISCARD);
	desc->depth_clamp = shader_id_bit(id, FS_BIT_DEPTH_CLAMP);
}

static void set_color(d3d9_shaders_t *s, int creg, u32 color)
{
	float f[4];

	Uint8x3ToFloat4(f, color);
	IDirect3DDevice9_SetPixelShaderConstantF(s->device, creg, f, 1);
}

static void set_floats(d3d9_shaders_t *s, int creg, float x, float y, float z, float w)
{
	float f[4];

	f[0] = x;
	f[1] = y;
	f[2] = z;
	f[3] = w;
	IDirect3DDevice9_SetPixelShaderConstantF(s->device, creg, f, 1);
}

static void update_pixel_uniforms(d3d9_shaders_t *s, u64 dirtyUniforms)
{
	if (dirtyUniforms & DIRTY_RASTER_OFFSET)
	{
		float range[4];

		d3d9sc_depth_range(range, gstate_depth_range_min(), gstate_depth_range_max());
		IDirect3DDevice9_SetPixelShaderConstantF(s->device, D3D9SC_PS_DEPTHRANGE, range, 1);
	}
	if (dirtyUniforms & DIRTY_TEXENV)
		set_color(s, D3D9SC_PS_TEXENV, gstate.texenvcolor);
	if (dirtyUniforms & DIRTY_ALPHACOLORREF)
	{
		const u32 ref = gstate_color_test_ref() & gstate_color_test_mask();

		set_floats(s, D3D9SC_PS_ALPHACOLORREF, (float)(ref & 0xFF), (float)((ref >> 8) & 0xFF), (float)((ref >> 16) & 0xFF), (float)(gstate_alpha_test_ref() & gstate_alpha_test_mask()));
	}
	if (dirtyUniforms & DIRTY_ALPHACOLORMASK)
	{
		float weights[D3D9SC_PS_ALPHAMASK_COUNT][4];

		d3d9sc_color_mask(weights, (gstate.colortestmask & 0xFFFFFF) | ((u32)gstate_alpha_test_mask() << 24));
		IDirect3DDevice9_SetPixelShaderConstantF(s->device, D3D9SC_PS_ALPHAMASK, &weights[0][0], D3D9SC_PS_ALPHAMASK_COUNT);
	}
	if (dirtyUniforms & DIRTY_FOGCOLOR)
		set_color(s, D3D9SC_PS_FOGCOLOR, gstate.fogcolor);
	if (dirtyUniforms & DIRTY_STENCILREPLACEVALUE)
		set_floats(s, D3D9SC_PS_STENCILREPLACE, (float)gstate_stencil_test_ref() * (1.0f / 255.0f), 0.0f, 0.0f, 0.0f);
	if (dirtyUniforms & DIRTY_TEX_ALPHA_MUL)
	{
		bool doTextureAlpha = gstate_is_texture_alpha_used();

		if (gstate_c.textureSolidAlpha && gstate_texture_function() != GE_TEXFUNC_REPLACE)
			doTextureAlpha = false;
		/* NOTE: Reversed value, more efficient in shader. */
		set_floats(s, D3D9SC_PS_TEXNOALPHAMUL, doTextureAlpha ? 0.0f : 1.0f, gstate_is_color_doubling_enabled() ? 2.0f : 1.0f, 0.0f, 0.0f);
	}
	if (dirtyUniforms & DIRTY_SHADERBLEND)
	{
		float w;
		float h;

		set_color(s, D3D9SC_PS_BLENDFIXA, gstate_fix_a());
		set_color(s, D3D9SC_PS_BLENDFIXB, gstate_fix_b());

		w = 1.0f / (float)gstate_c.curRTRenderWidth;
		h = 1.0f / (float)gstate_c.curRTRenderHeight;
		set_floats(s, D3D9SC_PS_FBOTEXSIZE, w, h, 0.5f * w, 0.5f * h);
	}
	if (dirtyUniforms & (DIRTY_TEXCLAMP | DIRTY_MIPBIAS))
	{
		float mipBias;
		float size[4], offset[2];

		CalcTexClamp(size, offset);

		/* NOTE: This equation needs some adjustment in D3D9. Can't get it to look completely smooth :( */
		mipBias = (float)gstate_tex_level_offset16() * (1.0 / 16.0f);
		mipBias = (mipBias + 0.25f) / (float)(gstate_texture_max_level() + 1);

		set_floats(s, D3D9SC_PS_TEXSIZEOFF, size[0], size[1], offset[1], offset[0]);
		set_floats(s, D3D9SC_PS_TEXCLAMP, size[2], size[3], 1.0f / size[1], 1.0f / size[0]);
		set_floats(s, D3D9SC_PS_MIPBIAS, mipBias, 0.0f, size[1] - size[3], size[0] - size[2]);
	}
}

static void update_vertex_uniforms(d3d9_shaders_t *s, u64 dirtyUniforms, bool pixelMapped)
{
	d3d9_uniforms_t *u = s->uniforms;

	if (dirtyUniforms & DIRTY_BASE_UNIFORMS)
	{
		BaseUpdateUniforms(&u->base, dirtyUniforms, pixelMapped);
		u->halfPixel[0] = -1.0f / gstate_c.curRTRenderWidth;
		u->halfPixel[1] = 1.0f / gstate_c.curRTRenderHeight;
		/* What the shaders would work out for every vertex, in the constants' free places. */
		u->halfPixel[2] = u->base.xywh[0] - u->base.rasterOffset[0];
		u->halfPixel[3] = u->base.xywh[1] - u->base.rasterOffset[1];
		u->base.padding4[0] = (u->base.minZmaxZ[0] + u->base.minZmaxZ[1]) * (0.5f / 65536.0f);
		IDirect3DDevice9_SetVertexShaderConstantF(s->device, 0, (const float *)&u->base, (sizeof(u->base) + sizeof(u->halfPixel)) / 16);
	}
	if (dirtyUniforms & DIRTY_LIGHT_UNIFORMS)
	{
		int i;

		LightUpdateUniforms(&u->lights, dirtyUniforms);
		/* Anything to the power of what is not over 0 is 1. */
		u->lights.materialSpecular[3] = MAX(u->lights.materialSpecular[3], 0.0f);
		u->lights.materialDiffuse[3] = u->lights.materialSpecular[3] == 0.0f ? 1.0f : 0.0f;
		for (i = 0; i < 4; i++)
		{
			float *spot = u->lights.lightAngle_SpotCoef[i];

			spot[1] = MAX(spot[1], 0.0f);
			spot[2] = spot[1] == 0.0f ? 1.0f : 0.0f;
		}
		IDirect3DDevice9_SetVertexShaderConstantF(s->device, D3D9SC_VS_AMBIENT, (const float *)&u->lights, sizeof(u->lights) / 16);
	}
}

static void clear(d3d9_shaders_t *s)
{
	void *shader;
	u32 i = 0;

	while ((shader = key_map_next(&s->fragment, &i)))
		IDirect3DPixelShader9_Release((IDirect3DPixelShader9 *)shader);
	i = 0;
	while ((shader = key_map_next(&s->vertex, &i)))
		IDirect3DVertexShader9_Release((IDirect3DVertexShader9 *)shader);
	key_map_clear(&s->fragment);
	key_map_clear(&s->vertex);
	d3d9_shaders_dirty(s);
}

bool d3d9_shaders_init(d3d9_shaders_t *s, DrawContext *draw)
{
	key_map_init(&s->vertex, sizeof(VShaderID));
	key_map_init(&s->fragment, sizeof(FShaderID));
	s->uniforms = (d3d9_uniforms_t *)AllocateAlignedMemory(sizeof(*s->uniforms), 16);
	if (!s->uniforms)
		return false;
	memset(s->uniforms, 0, sizeof(*s->uniforms));
	d3d9_shaders_device_restore(s, draw);
	return true;
}

void d3d9_shaders_free(d3d9_shaders_t *s)
{
	clear(s);
	key_map_free(&s->fragment);
	key_map_free(&s->vertex);
	FreeAlignedMemory(s->uniforms);
}

void d3d9_shaders_clear(d3d9_shaders_t *s)
{
	clear(s);
}

void d3d9_shaders_device_lost(d3d9_shaders_t *s)
{
	clear(s);
	s->draw = NULL;
	s->device = NULL;
}

void d3d9_shaders_device_restore(d3d9_shaders_t *s, DrawContext *draw)
{
	D3DCAPS9 caps;

	memset(&caps, 0, sizeof(caps));
	s->draw = draw;
	s->device = (IDirect3DDevice9 *)draw_native(draw, DRAW_NATIVE_DEVICE);
	IDirect3DDevice9_GetDeviceCaps(s->device, &caps);
	s->model = d3d9sc_pick_model(caps.VertexShaderVersion, caps.PixelShaderVersion);
	s->bgraColors = !(caps.DeclTypes & D3DDTCAPS_UBYTE4N);
	s->shortNormals = !(caps.DeclTypes & D3DDTCAPS_SHORT4N);
	d3d9_shaders_dirty(s);
}

void d3d9_shaders_dirty(d3d9_shaders_t *s)
{
	s->lastFSID = SHADER_ID_INVALID;
	s->lastVSID = SHADER_ID_INVALID;
	s->lastVertex = NULL;
	s->lastFragment = NULL;
	/* TODO: Probably not necessary to dirty uniforms here on DX9. */
	gstate_c_dirty(DIRTY_ALL_UNIFORMS | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

static IDirect3DVertexShader9 *vertex_shader(d3d9_shaders_t *s, VShaderID id, bool screenVarying)
{
	const VShaderID key = screenVarying ? id | VS_KEY_SCREEN_VARYING : id;
	IDirect3DVertexShader9 *vs;
	d3d9sc_vertex_desc_t desc;

	void **found = key_map_find(&s->vertex, &key);
	vs = NULL;
	if (found)
		return (IDirect3DVertexShader9 *)*found;
	DescribeVertexShaderDX9(id, &desc);
	desc.round_depth = gstate_c_use(GPU_ROUND_DEPTH_TO_16BIT);
	desc.depth_varying |= gstate_c_use(GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT);
	desc.screen_varying = screenVarying;
	desc.bgra = s->bgraColors;
	desc.short_normal = s->shortNormals;
	if (!d3d9sc_vertex(&s->code, s->model, &desc) || FAILED(IDirect3DDevice9_CreateVertexShader(s->device, (const DWORD *)s->code.words, &vs)))
	{
		ERROR_LOG(LOG_G3D, "D3D9 vertex shader %016llx failed", (unsigned long long)id);
		vs = NULL;
	}
	if (!key_map_add(&s->vertex, &key, vs) && vs)
	{
		IDirect3DVertexShader9_Release(vs);
		return NULL;
	}
	return vs;
}

static IDirect3DPixelShader9 *fragment_shader(d3d9_shaders_t *s, FShaderID id)
{
	IDirect3DPixelShader9 *fs;
	d3d9sc_pixel_desc_t desc;

	void **found = key_map_find(&s->fragment, &id);
	fs = NULL;
	if (found)
		return (IDirect3DPixelShader9 *)*found;
	DescribeFragmentShaderDX9(id, &desc);
	desc.round_depth = gstate_c_use(GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT);
	if (!d3d9sc_pixel(&s->code, s->model, &desc) || FAILED(IDirect3DDevice9_CreatePixelShader(s->device, (const DWORD *)s->code.words, &fs)))
	{
		ERROR_LOG(LOG_G3D, "D3D9 pixel shader %016llx failed", (unsigned long long)id);
		fs = NULL;
	}
	if (!key_map_add(&s->fragment, &id, fs) && fs)
	{
		IDirect3DPixelShader9_Release(fs);
		return NULL;
	}
	return fs;
}

bool d3d9_shaders_apply(d3d9_shaders_t *s, u32 vertexType, const ComputedPipelineState *pipelineState, bool useHWTransform, ClipInfoFlags clipInfoFlags, bool pixelMapped)
{
	VShaderID vsid = s->lastVSID;
	FShaderID fsid = s->lastFSID;
	uint64_t dirty;

	if (gstate_c_is_dirty(DIRTY_VERTEXSHADER_STATE))
	{
		gstate_c_clean(DIRTY_VERTEXSHADER_STATE);
		vsid = ComputeVertexShaderID(vertexType, useHWTransform, clipInfoFlags);
	}
	if (gstate_c_is_dirty(DIRTY_FRAGMENTSHADER_STATE))
	{
		gstate_c_clean(DIRTY_FRAGMENTSHADER_STATE);
		fsid = ComputeFragmentShaderID(pipelineState, s->draw->bugs, clipInfoFlags);
	}
	/* No need to look up the same shaders as last time. */
	if (!s->lastVertex || !s->lastFragment || vsid != s->lastVSID || fsid != s->lastFSID)
	{
		/* Shader model 2 has no pixel position to read the target with. */
		const bool screenVarying = s->model == D3D9SC_MODEL_2 && shader_id_bits(fsid, FS_BIT_REPLACE_BLEND, 3) == REPLACE_BLEND_READ_FRAMEBUFFER;

		s->lastVSID = vsid;
		s->lastFSID = fsid;
		s->lastVertex = vertex_shader(s, vsid, screenVarying);
		s->lastFragment = fragment_shader(s, fsid);
	}

	dirty = gstate_c_dirty_uniforms();
	if (dirty & PIXEL_UNIFORMS)
		update_pixel_uniforms(s, dirty);
	if (dirty & (DIRTY_BASE_UNIFORMS | DIRTY_LIGHT_UNIFORMS))
		update_vertex_uniforms(s, dirty, pixelMapped);
	gstate_c_clean_uniforms();

	if (!s->lastVertex || !s->lastFragment)
		return false;
	IDirect3DDevice9_SetPixelShader(s->device, s->lastFragment);
	IDirect3DDevice9_SetVertexShader(s->device, s->lastVertex);
	return true;
}
