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

#include <array/rbuf.h>
#include <retro_miscellaneous.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "GPU/GLES/GPU_GLES.h"

#include "Common/Data/Convert/SmallDataConvert.h"
#include "Common/Data/Text/Translate.h"
#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/Math/matrix.h"
#include "Common/System/OSD.h"
#include "GPU/Common/FragmentShaderGenerator.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Common/TransformCommon.h"
#include "GPU/Common/VertexShaderGenerator.h"
#include "GPU/GPUState.h"
#include "GPU/Software/GEMath.h"

enum
{
	CODE_BUFFER_SIZE = 32768
};

/* ---- Programs ---- */

enum
{
	U_TEX,
	U_PAL,
	U_TESTTEX,
	U_FBOTEX,
	U_PROJ,
	U_XYWH,
	U_VPSCALE,
	U_VPOFFSET,
	U_RASTEROFFSET,
	U_MINZMAXZ,
	U_TEXENV,
	U_FOGCOLOR,
	U_FOGCOEF,
	U_ALPHACOLORREF,
	U_ALPHACOLORMASK,
	U_COLORWRITEMASK,
	U_STENCILREPLACEVALUE,
	U_BLENDFIXA,
	U_BLENDFIXB,
	U_FBOTEXSIZE,
	U_NAN,
	U_VIEW,
	U_WORLD,
	U_TEXMTX,
	U_AMBIENT,
	U_MATAMBIENTALPHA,
	U_MATDIFFUSE,
	U_MATSPECULAR,
	U_MATEMISSIVE,
	U_UVSCALEOFFSET,
	U_TEXCLAMP,
	U_TEXCLAMPOFF,
	U_TEXNOALPHAMUL,
	U_LIGHTCONTROL,
	U_DEPAL,
	U_MIPBIAS,
	/* One for each light */
	U_LIGHTPOS,
	U_LIGHTDIR = U_LIGHTPOS + 4,
	U_LIGHTATT = U_LIGHTDIR + 4,
	U_LIGHTANGLE_SPOTCOEF = U_LIGHTATT + 4, /* cone angle (cosine) (x), dropoff (y) */
	U_LIGHTAMBIENT = U_LIGHTANGLE_SPOTCOEF + 4,
	U_LIGHTDIFFUSE = U_LIGHTAMBIENT + 4,
	U_LIGHTSPECULAR = U_LIGHTDIFFUSE + 4,
	U_COUNT = U_LIGHTSPECULAR + 4
};

#define LIGHTS(name) \
	{ name "0", -1, false }, { name "1", -1, false }, { name "2", -1, false }, \
	{ \
		name "3", -1, false \
	}

/* In that order */
static const glr_uniform_t uniforms[] = {
	{ "tex", TEX_SLOT_PSP_TEXTURE, false },
	{ "pal", TEX_SLOT_CLUT, false },
	{ "testtex", TEX_SLOT_ALPHATEST, false },
	{ "fbotex", TEX_SLOT_SHADERBLEND_SRC, false },
	{ "u_proj", -1, false },
	{ "u_xywh", -1, false },
	{ "u_vpScale", -1, false },
	{ "u_vpOffset", -1, false },
	{ "u_rasterOffset", -1, false },
	{ "u_minZmaxZ", -1, false },
	{ "u_texenv", -1, false },
	{ "u_fogcolor", -1, false },
	{ "u_fogcoef", -1, false },
	{ "u_alphacolorref", -1, false },
	{ "u_alphacolormask", -1, false },
	{ "u_colorWriteMask", -1, false },
	{ "u_stencilReplaceValue", -1, false },
	{ "u_blendFixA", -1, false },
	{ "u_blendFixB", -1, false },
	{ "u_fbotexSize", -1, false },
	{ "u_NaN", -1, false },
	{ "u_view", -1, false },
	{ "u_world", -1, false },
	{ "u_texmtx", -1, false },
	{ "u_ambient", -1, false },
	{ "u_matambientalpha", -1, false },
	{ "u_matdiffuse", -1, false },
	{ "u_matspecular", -1, false },
	{ "u_matemissive", -1, false },
	{ "u_uvscaleoffset", -1, false },
	{ "u_texclamp", -1, false },
	{ "u_texclampoff", -1, false },
	{ "u_texNoAlphaMul", -1, false },
	{ "u_lightControl", -1, false },
	{ "u_depal_mask_shift_off_fmt", -1, false },
	{ "u_mipBias", -1, false },
	LIGHTS("u_lightpos"),
	LIGHTS("u_lightdir"),
	LIGHTS("u_lightatt"),
	LIGHTS("u_lightangle_spotCoef"),
	LIGHTS("u_lightambient"),
	LIGHTS("u_lightdiffuse"),
	LIGHTS("u_lightspecular")
};

typedef char uniforms_are_all_there[ARRAY_SIZE(uniforms) == U_COUNT ? 1 : -1];

/* The fog of transformed vertices is where the others have the normal. */
static const glr_semantic_t decoded_semantics[] = {
	{ ATTR_POSITION, "position" }, { ATTR_TEXCOORD, "texcoord" }, { ATTR_NORMAL, "normal" }, { ATTR_W1, "w1" },
	{ ATTR_W2, "w2" }, { ATTR_COLOR0, "color0" }, { ATTR_COLOR1, "color1" }
};
static const glr_semantic_t transformed_semantics[] = {
	{ ATTR_POSITION, "position" }, { ATTR_TEXCOORD, "texcoord" }, { ATTR_NORMAL, "fog" }, { ATTR_W1, "w1" },
	{ ATTR_W2, "w2" }, { ATTR_COLOR0, "color0" }, { ATTR_COLOR1, "color1" }
};

/* The render thread sets the locations when it links, and is the only one that looks at them: it does nothing for a uniform
 * that the shaders don't have. */
typedef struct gl_linked
{
	GLint locations[U_COUNT];
} gl_linked_t;

/* Adds it to the links. False if there is no memory */
static bool link_shaders(gl_shaders_t *s, VShaderID vsid, const gl_stage_t *vs, const gl_stage_t *fs)
{
	const size_t count = RBUF_LEN(s->links);
	const bool range = shader_id_bit(vsid, VS_BIT_VERTEX_RANGE_CULLING) && gstate_c_use(GPU_USE_CLIP_DISTANCE);
	glr_program_desc_t desc;
	gl_link_t link;

	link.vs = vs;
	link.fs = fs;
	link.dirty = DIRTY_ALL_UNIFORMS;
	link.linked = (gl_linked_t *)calloc(1, sizeof(gl_linked_t));
	if (!link.linked)
		return false;

	memset(&desc, 0, sizeof(desc));
	desc.vs = vs->shader;
	desc.fs = fs->shader;
	desc.semantics = vs->hardware ? decoded_semantics : transformed_semantics;
	desc.numSemantics = ARRAY_SIZE(decoded_semantics);
	desc.uniforms = uniforms;
	desc.numUniforms = U_COUNT;
	desc.locations = link.linked->locations;
	desc.owned = link.linked;
	desc.dualSource = gstate_c_use(GPU_USE_DUALSOURCE_BLEND);
	desc.clipDistances = range;
	if (!shader_id_bit(vsid, VS_BIT_IS_THROUGH) && gstate_c_use(GPU_USE_DEPTH_CLAMP))
		desc.clipDistances++;
	link.program = glr_create_program(s->render, &desc);
	if (!link.program)
		return false;

	RBUF_PUSH(s->links, link);
	if (RBUF_LEN(s->links) == count)
	{
		glr_delete(s->render, link.program);
		return false;
	}
	return true;
}

/* ---- Uniforms ---- */

static void set_color3(gl_render_manager_t *m, const GLint *location, u32 color)
{
	float f[4];

	Uint8x4ToFloat4(f, color);
	glr_uniform_f(m, location, 3, f);
}

static void set_color3_alpha(gl_render_manager_t *m, const GLint *location, u32 color, u8 alpha)
{
	float f[4];

	Uint8x3ToFloat4_AlphaUint8(f, color, alpha);
	glr_uniform_f(m, location, 4, f);
}

/* This passes colors unscaled (e.g. 0 - 255 not 0 - 1.) */
static void set_color3_alpha255(gl_render_manager_t *m, const GLint *location, u32 color, u8 alpha)
{
	const float scale = gl_extensions.gpuVendor == GPU_VENDOR_IMGTEC ? 1.0f / 255.0f : 1.0f;
	float f[4];

	f[0] = (float)(color & 0xFF) * scale;
	f[1] = (float)((color >> 8) & 0xFF) * scale;
	f[2] = (float)((color >> 16) & 0xFF) * scale;
	f[3] = (float)alpha * scale;
	glr_uniform_f(m, location, 4, f);
}

static void set_color3_extra(gl_render_manager_t *m, const GLint *location, u32 color, float extra)
{
	float f[4];

	f[0] = (color & 0xFF) / 255.0f;
	f[1] = ((color >> 8) & 0xFF) / 255.0f;
	f[2] = ((color >> 16) & 0xFF) / 255.0f;
	f[3] = extra;
	glr_uniform_f(m, location, 4, f);
}

static void set_float24x3(gl_render_manager_t *m, const GLint *location, const u32 *data, bool normalize)
{
	float f[4];

	if (normalize)
		ExpandFloat24x3ToFloat4AndNormalize(f, data);
	else
		ExpandFloat24x3ToFloat4(f, data);
	glr_uniform_f(m, location, 3, f);
}

static void set_float2(gl_render_manager_t *m, const GLint *location, float x, float y)
{
	float f[2];

	f[0] = x;
	f[1] = y;
	glr_uniform_f(m, location, 2, f);
}

static void set_float3(gl_render_manager_t *m, const GLint *location, float x, float y, float z)
{
	float f[3];

	f[0] = x;
	f[1] = y;
	f[2] = z;
	glr_uniform_f(m, location, 3, f);
}

static void set_matrix4x3(gl_render_manager_t *m, const GLint *location, const float *m4x3)
{
	float m4x4[16];

	matrix_43_to_34_transposed(m4x4, m4x3);
	m4x4[12] = 0.0f;
	m4x4[13] = 0.0f;
	m4x4[14] = 0.0f;
	m4x4[15] = 1.0f;
	glr_uniform_matrix(m, location, m4x4);
}

static void update_light(gl_render_manager_t *m, const GLint *at, int i)
{
	/* Prenormalize for cheaper calculations in shader */
	set_float24x3(m, &at[U_LIGHTPOS + i], &gstate.lpos[i * 3], gstate_is_directional_light(i));
	set_float24x3(m, &at[U_LIGHTDIR + i], &gstate.ldir[i * 3], true);
	set_float24x3(m, &at[U_LIGHTATT + i], &gstate.latt[i * 3], false);
	set_float2(m, &at[U_LIGHTANGLE_SPOTCOEF + i], getFloat24(gstate.lcutoff[i]), PSPLightExponent(getFloat24(gstate.lconv[i])));
	set_color3(m, &at[U_LIGHTAMBIENT + i], gstate.lcolor[i * 3]);
	set_color3(m, &at[U_LIGHTDIFFUSE + i], gstate.lcolor[i * 3 + 1]);
	set_color3(m, &at[U_LIGHTSPECULAR + i], gstate.lcolor[i * 3 + 2]);
}

static void update_lights(gl_render_manager_t *m, const GLint *at, u64 dirty)
{
	int i;

	if (dirty & DIRTY_LIGHT_CONTROL)
		glr_uniform_ui(m, &at[U_LIGHTCONTROL], PackLightControlBits());
	if (dirty & DIRTY_AMBIENT)
		set_color3_alpha(m, &at[U_AMBIENT], gstate.ambientcolor, gstate_ambient_a());
	if (dirty & DIRTY_MATAMBIENTALPHA)
		set_color3_alpha(m, &at[U_MATAMBIENTALPHA], gstate.materialambient, gstate_material_ambient_a());
	if (dirty & DIRTY_MATDIFFUSE)
		set_color3(m, &at[U_MATDIFFUSE], gstate.materialdiffuse);
	if (dirty & DIRTY_MATEMISSIVE)
		set_color3(m, &at[U_MATEMISSIVE], gstate.materialemissive);
	if (dirty & DIRTY_MATSPECULAR)
		set_color3_extra(m, &at[U_MATSPECULAR], gstate.materialspecular, PSPLightExponent(getFloat24(gstate.materialspecularcoef)));
	for (i = 0; i < 4; i++)
		if (dirty & ((u64)DIRTY_LIGHT0 << i))
			update_light(m, at, i);
}

static void update_transform(gl_render_manager_t *m, const GLint *at, u64 dirty)
{
	if (dirty & DIRTY_PROJMATRIX)
		glr_uniform_matrix(m, &at[U_PROJ], gstate.projMatrix);
	if (dirty & DIRTY_WORLDMATRIX)
		set_matrix4x3(m, &at[U_WORLD], gstate.worldMatrix);
	if (dirty & DIRTY_VIEWMATRIX)
		set_matrix4x3(m, &at[U_VIEW], gstate.viewMatrix);
	if (dirty & DIRTY_TEXMATRIX)
		set_matrix4x3(m, &at[U_TEXMTX], gstate.tgenMatrix);
	if (dirty & DIRTY_FRAMEBUFFER_DIM)
	{
		const u32 nan = 0x7FC00000;
		float f[4];

		f[0] = (float)gstate_c.curRTOffsetX;
		f[1] = (float)gstate_c.curRTOffsetY;
		f[2] = (float)(2.0 / gstate_c.curRTWidth); /* intentionally double precision here */
		f[3] = (float)(2.0 / gstate_c.curRTHeight);
		glr_uniform_f(m, &at[U_XYWH], 4, f);
		memcpy(f, &nan, sizeof(nan));
		glr_uniform_f(m, &at[U_NAN], 1, f);
	}
	if (dirty & DIRTY_RASTER_OFFSET)
	{
		set_float2(m, &at[U_RASTEROFFSET], gstate_offset_x(), gstate_offset_y());
		set_float2(m, &at[U_MINZMAXZ], (float)gstate_depth_range_min(), (float)gstate_depth_range_max());
	}
	if (dirty & DIRTY_VIEWPORT_UNIFORMS)
	{
		set_float3(m, &at[U_VPOFFSET], gstate_viewport_x_center(), gstate_viewport_y_center(), gstate_viewport_z_center());
		set_float3(m, &at[U_VPSCALE], gstate_viewport_x_scale(), gstate_viewport_y_scale(), gstate_viewport_z_scale());
	}
}

static void update_texture(gl_render_manager_t *m, const GLint *at, u64 dirty, bool pixelMapped)
{
	if (dirty & DIRTY_DEPAL)
		glr_uniform_ui(m, &at[U_DEPAL], PackDepalBits(pixelMapped));
	if (dirty & DIRTY_TEXENV)
		set_color3(m, &at[U_TEXENV], gstate.texenvcolor);
	if (dirty & DIRTY_TEX_ALPHA_MUL)
	{
		const bool alpha = gstate_is_texture_alpha_used() && !(gstate_c.textureSolidAlpha && gstate_texture_function() != GE_TEXFUNC_REPLACE);

		set_float2(m, &at[U_TEXNOALPHAMUL], alpha ? 0.0f : 1.0f, gstate_is_color_doubling_enabled() ? 2.0f : 1.0f);
	}
	if (dirty & DIRTY_UVSCALEOFFSET)
	{
		float f[4];

		UpdateUVScaleOff(f);
		glr_uniform_f(m, &at[U_UVSCALEOFFSET], 4, f);
	}
	if (dirty & DIRTY_TEXCLAMP)
	{
		float clamp[4];
		float offset[2];

		CalcTexClamp(clamp, offset);
		glr_uniform_f(m, &at[U_TEXCLAMP], 4, clamp);
		glr_uniform_f(m, &at[U_TEXCLAMPOFF], 2, offset);
	}
	if (dirty & DIRTY_MIPBIAS)
	{
		float bias = (float)gstate_tex_level_offset16() * (1.0f / 16.0f);

		bias = (bias + 0.5f) / (float)(gstate_texture_max_level() + 1);
		glr_uniform_f(m, &at[U_MIPBIAS], 1, &bias);
	}
}

static void update_fragment(gl_render_manager_t *m, const GLint *at, u64 dirty, bool bitwise)
{
	if (dirty & DIRTY_ALPHACOLORREF)
	{
		const u32 alpha = gstate_alpha_test_ref() & gstate_alpha_test_mask();

		if (bitwise)
			glr_uniform_ui(m, &at[U_ALPHACOLORREF], gstate_color_test_ref() | (alpha << 24));
		else
			set_color3_alpha255(m, &at[U_ALPHACOLORREF], gstate_color_test_ref(), (u8)alpha);
	}
	if (dirty & DIRTY_ALPHACOLORMASK)
		glr_uniform_ui(m, &at[U_ALPHACOLORMASK], gstate_color_test_mask() | ((u32)gstate_alpha_test_mask() << 24));
	if (dirty & DIRTY_COLORWRITEMASK)
		glr_uniform_ui(m, &at[U_COLORWRITEMASK], ~((gstate.pmska << 24) | (gstate.pmskc & 0xFFFFFF)));
	if (dirty & DIRTY_FOGCOLOR)
		set_color3(m, &at[U_FOGCOLOR], gstate.fogcolor);
	if (dirty & DIRTY_FOGCOEF)
	{
		float f[2];

		read_fog_coef(f);
		glr_uniform_f(m, &at[U_FOGCOEF], 2, f);
	}
	if (dirty & DIRTY_STENCILREPLACEVALUE)
	{
		const float f = (float)gstate_stencil_test_ref() * (1.0f / 255.0f);

		glr_uniform_f(m, &at[U_STENCILREPLACEVALUE], 1, &f);
	}
	if (dirty & DIRTY_SHADERBLEND)
	{
		set_color3(m, &at[U_BLENDFIXA], gstate_fix_a());
		set_color3(m, &at[U_BLENDFIXB], gstate_fix_b());
		set_float2(m, &at[U_FBOTEXSIZE], 1.0f / (float)gstate_c.curRTRenderWidth, 1.0f / (float)gstate_c.curRTRenderHeight);
	}
}

static void update_uniforms(gl_shaders_t *s, gl_link_t *link, bool pixelMapped)
{
	const u64 dirty = link->dirty & (link->vs->uniforms | link->fs->uniforms);
	const GLint *at = link->linked->locations;

	link->dirty = 0;
	if (!dirty)
		return;
	update_texture(s->render, at, dirty, pixelMapped);
	update_transform(s->render, at, dirty);
	update_fragment(s->render, at, dirty, s->draw->shaderLanguageDesc.bitwiseOps);
	update_lights(s->render, at, dirty);
}

/* ---- The shaders ---- */

static void delete_stages(gl_shaders_t *s, key_map_t *map)
{
	gl_stage_t *stage;
	u32 at = 0;

	while ((stage = (gl_stage_t *)key_map_next(map, &at)))
	{
		glr_delete(s->render, stage->shader);
		free(stage);
	}
	key_map_clear(map);
}

void gl_shaders_clear(gl_shaders_t *s)
{
	size_t i;

	for (i = 0; i < RBUF_LEN(s->links); i++)
		glr_delete(s->render, s->links[i].program);
	RBUF_CLEAR(s->links);
	delete_stages(s, &s->vertex);
	delete_stages(s, &s->fragment);
	s->last = -1;
	s->lastFSID = SHADER_ID_INVALID;
	s->lastVSID = SHADER_ID_INVALID;
	gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

void gl_shaders_device_lost(gl_shaders_t *s)
{
	gl_shaders_clear(s);
	s->render = NULL;
	s->draw = NULL;
}

void gl_shaders_device_restore(gl_shaders_t *s, DrawContext *draw)
{
	s->draw = draw;
	s->render = (gl_render_manager_t *)(uintptr_t)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER);
}

bool gl_shaders_init(gl_shaders_t *s, DrawContext *draw)
{
	key_map_init(&s->vertex, sizeof(VShaderID));
	key_map_init(&s->fragment, sizeof(FShaderID));
	s->last = -1;
	s->lastFSID = SHADER_ID_INVALID;
	s->lastVSID = SHADER_ID_INVALID;
	s->code = (char *)malloc(CODE_BUFFER_SIZE);
	gl_shaders_device_restore(s, draw);
	return s->code != NULL;
}

void gl_shaders_free(gl_shaders_t *s)
{
	gl_shaders_clear(s);
	key_map_free(&s->vertex);
	key_map_free(&s->fragment);
	RBUF_FREE(s->links);
	free(s->code);
}

/* From what is in the code buffer. NULL if there is no memory */
static gl_stage_t *new_stage(gl_shaders_t *s, GLuint type, u64 id, const char *desc)
{
	gl_stage_t *stage = (gl_stage_t *)calloc(1, sizeof(*stage));

	if (!stage)
		return NULL;
	stage->id = id;
	stage->shader = glr_create_shader(s->render, type, "", s->code, desc);
	if (stage->shader)
		return stage;
	free(stage);
	return NULL;
}

/* These two only fail if there is no code for the ID. Any actual failures driver-side happen later. */
static gl_stage_t *compile_fragment(gl_shaders_t *s, FShaderID id)
{
	uint64_t mask = 0;
	uint32_t flags;
	char desc[512];
	gl_stage_t *stage;
	const char *error = GenerateFragmentShader(id, s->code, &s->draw->shaderLanguageDesc, s->draw->bugs, &mask, &flags, false);

	if (error)
	{
		ERROR_LOG(LOG_G3D, "FS shader gen error: %s (GLES: %016llx)", error, (unsigned long long)id);
		return NULL;
	}
	DescribeFragmentShaderID(id, desc, sizeof(desc));
	stage = new_stage(s, GL_FRAGMENT_SHADER, id, desc);
	if (stage)
		stage->uniforms = mask;
	return stage;
}

static gl_stage_t *compile_vertex(gl_shaders_t *s, VShaderID id)
{
	uint64_t mask = 0;
	char desc[512];
	gl_stage_t *stage;
	const char *error;

	uint32_t attributes, flags;
	error = GenerateVertexShader(id, s->code, &s->draw->shaderLanguageDesc, s->draw->bugs, &attributes, &mask, &flags, false);

	if (error)
	{
		ERROR_LOG(LOG_G3D, "VS shader gen error: %s (GLES: %016llx)", error, (unsigned long long)id);
		return NULL;
	}
	DescribeVertexShaderID(id, desc, sizeof(desc));
	stage = new_stage(s, GL_VERTEX_SHADER, id, desc);
	if (stage)
	{
		stage->uniforms = mask;
		stage->hardware = shader_id_bit(id, VS_BIT_USE_HW_TRANSFORM);
	}
	return stage;
}

/* Failures are kept as well, so that they aren't tried again and again. */
static gl_stage_t *keep_stage(gl_shaders_t *s, key_map_t *map, u64 id, gl_stage_t *stage)
{
	if (key_map_add(map, &id, stage) || !stage)
		return stage;
	glr_delete(s->render, stage->shader);
	free(stage);
	return NULL;
}

const gl_stage_t *gl_shaders_apply_vertex(gl_shaders_t *s, bool useHWTransform, u32 vertexType, ClipInfoFlags clipInfoFlags)
{
	VShaderID id = s->lastVSID;
	gl_stage_t *vs;

	void **found;

	if (gstate_c_is_dirty(DIRTY_VERTEXSHADER_STATE))
	{
		gstate_c_clean(DIRTY_VERTEXSHADER_STATE);
		s->last = -1;
		id = ComputeVertexShaderID(vertexType, useHWTransform, clipInfoFlags);
	}
	s->sameVertex = s->last >= 0 && id == s->lastVSID;
	if (s->sameVertex)
		return s->links[s->last].vs;
	s->lastVSID = id;
	found = key_map_find(&s->vertex, &id);
	if (found)
		return (const gl_stage_t *)*found;

	vs = compile_vertex(s, id);
	if (!vs)
	{
		ERROR_LOG(LOG_G3D, "Vertex shader generation failed, falling back to software transform");
		osd_message(translate_graphics("hardware transform error - falling back to software", NULL), "");
		/* It stays under the ID that was asked for, so this isn't done over and over. */
		vs = compile_vertex(s, ComputeVertexShaderID(vertexType, false, clipInfoFlags));
		if (vs)
			vs->id = id;
	}
	return keep_stage(s, &s->vertex, id, vs);
}

static const gl_stage_t *fragment_stage(gl_shaders_t *s, FShaderID id)
{
	void **found = key_map_find(&s->fragment, &id);

	if (found)
		return (const gl_stage_t *)*found;
	return keep_stage(s, &s->fragment, id, compile_fragment(s, id));
}

/* The link of those two, which is made if it isn't there yet. -1 if that fails */
static int find_link(gl_shaders_t *s, const gl_stage_t *vs, const gl_stage_t *fs)
{
	const int count = (int)RBUF_LEN(s->links);
	const u64 dirty = s->switchDirty;
	int found = -1;
	int i;

	/* What became dirty while others were in use */
	for (i = 0; i < count; i++)
	{
		gl_link_t *link = &s->links[i];

		link->dirty |= dirty;
		if (link->vs == vs && link->fs == fs)
			found = i;
	}
	s->switchDirty = 0;
	if (found >= 0)
		return found;
	return link_shaders(s, s->lastVSID, vs, fs) ? count : -1;
}

bool gl_shaders_apply_fragment(gl_shaders_t *s, const gl_stage_t *vs, const ComputedPipelineState *pipelineState, ClipInfoFlags clipInfoFlags, bool pixelMapped)
{
	const u64 dirty = gstate_c_dirty_uniforms();
	FShaderID id = s->lastFSID;

	if (dirty)
	{
		if (s->last >= 0)
			s->links[s->last].dirty |= dirty;
		s->switchDirty |= dirty;
		gstate_c_clean_uniforms();
	}
	if (gstate_c_is_dirty(DIRTY_FRAGMENTSHADER_STATE))
	{
		s->last = -1;
		gstate_c_clean(DIRTY_FRAGMENTSHADER_STATE);
		id = ComputeFragmentShaderID(pipelineState, s->draw->bugs, clipInfoFlags);
	}
	if (s->last < 0 || !s->sameVertex || id != s->lastFSID)
	{
		const gl_stage_t *fs = fragment_stage(s, id);

		s->lastFSID = id;
		s->last = fs ? find_link(s, vs, fs) : -1;
		if (s->last < 0)
			return false;
		glr_bind_program(s->render, s->links[s->last].program);
	}
	update_uniforms(s, &s->links[s->last], pixelMapped);
	return true;
}

/* ---- The shaders of a game, kept by their IDs ----
 *
 * On next startup of the same game, we simply compile all the shaders from the start, so we don't have to compile them on
 * the fly later. Ideally we would store the actual compiled shaders rather than just their IDs, but OpenGL does not
 * support this, except for a few obscure vendor-specific extensions.
 *
 * If things like GPU supported features have changed since the last time, we discard the cache as sometimes these features
 * might have an effect on the ID bits. */

#define CACHE_HEADER_MAGIC 0x83277592
#define CACHE_VERSION 46
#define CACHE_MAX_COUNT 1000

typedef struct cache_header
{
	u32 magic;
	u32 version;
	u32 useFlags;
	u32 detectFlags;
	u32 numVertexShaders;
	u32 numFragmentShaders;
	u32 numLinkedPrograms;
} cache_header_t;

static u64 read_id(const u8 **at)
{
	u64 id;

	memcpy(&id, *at, sizeof(id));
	*at += sizeof(id);
	return id;
}

static gl_stage_t *known_stage(const key_map_t *map, u64 id)
{
	void **found = key_map_find(map, &id);

	return found ? (gl_stage_t *)*found : NULL;
}

/* All of a file, in the order that it has them */
static bool make_all(gl_shaders_t *s, const cache_header_t *header, const u8 *at)
{
	u32 i;

	for (i = 0; i < header->numVertexShaders; i++)
	{
		const u64 id = read_id(&at);

		if (key_map_find(&s->vertex, &id))
			continue;
		if (shader_id_bit(id, VS_BIT_IS_THROUGH) && shader_id_bit(id, VS_BIT_USE_HW_TRANSFORM))
		{
			ERROR_LOG(LOG_G3D, "Corrupt shader cache: Both IS_THROUGH and USE_HW_TRANSFORM set.");
			return false;
		}
		/* We can't safely create the fallback shaders here without trying to deduce the vertex type from the ID. */
		if (!keep_stage(s, &s->vertex, id, compile_vertex(s, id)))
		{
			ERROR_LOG(LOG_G3D, "Failed to compile a vertex shader loading from cache. Skipping rest of shader cache.");
			return false;
		}
	}
	for (i = 0; i < header->numFragmentShaders; i++)
	{
		const u64 id = read_id(&at);

		if (key_map_find(&s->fragment, &id))
			continue;
		if (!keep_stage(s, &s->fragment, id, compile_fragment(s, id)))
		{
			ERROR_LOG(LOG_G3D, "Failed to compile a fragment shader loading from cache. Skipping rest of shader cache.");
			return false;
		}
	}
	for (i = 0; i < header->numLinkedPrograms; i++)
	{
		const u64 vsid = read_id(&at);
		const gl_stage_t *vs = known_stage(&s->vertex, vsid);
		const gl_stage_t *fs = known_stage(&s->fragment, read_id(&at));

		if (vs && fs && !link_shaders(s, vsid, vs, fs))
			return false;
	}
	NOTICE_LOG(LOG_G3D, "Precompile: %d programs (%d vertex, %d fragment)", (int)header->numLinkedPrograms, (int)header->numVertexShaders, (int)header->numFragmentShaders);
	return true;
}

bool gl_shaders_load(gl_shaders_t *s, const char *path)
{
	cache_header_t header;
	void *data = NULL;
	int64_t size = 0;
	bool ok = false;

	if (!path_is_valid(path) || !filestream_read_file(path, &data, &size))
		return false;
	if (size >= (int64_t)sizeof(header))
	{
		memcpy(&header, data, sizeof(header));
		ok = header.magic == CACHE_HEADER_MAGIC && header.version == CACHE_VERSION && header.useFlags == gstate_c_use_flags();
	}
	/* Also make sure the size makes sense, in case there's corruption. */
	if (ok && (header.numVertexShaders > CACHE_MAX_COUNT || header.numFragmentShaders > CACHE_MAX_COUNT || header.numLinkedPrograms > CACHE_MAX_COUNT || size != (int64_t)(sizeof(header) + (header.numVertexShaders + header.numFragmentShaders + header.numLinkedPrograms * 2) * sizeof(u64))))
	{
		ERROR_LOG(LOG_G3D, "Corrupt shader cache file, aborting.");
		ok = false;
	}
	if (ok)
		ok = make_all(s, &header, (const u8 *)data + sizeof(header));
	free(data);
	return ok;
}

static u8 *write_id(u8 *to, u64 id)
{
	memcpy(to, &id, sizeof(id));
	return to + sizeof(id);
}

static u32 write_stages(const key_map_t *map, u8 **to)
{
	const gl_stage_t *stage;
	u32 at = 0, count = 0;

	while ((stage = (const gl_stage_t *)key_map_next(map, &at)))
	{
		*to = write_id(*to, stage->id);
		count++;
	}
	return count;
}

void gl_shaders_save(const gl_shaders_t *s, const char *path)
{
	const size_t links = RBUF_LEN(s->links);
	cache_header_t header;
	size_t i;

	u8 *data, *to;

	if (!links)
		return;
	data = (u8 *)malloc(sizeof(header) + (s->vertex.count + s->fragment.count + links * 2) * sizeof(u64));
	if (!data)
		return;
	INFO_LOG(LOG_G3D, "Saving the shader cache to '%s'", path);
	to = data + sizeof(header);
	header.magic = CACHE_HEADER_MAGIC;
	header.version = CACHE_VERSION;
	header.useFlags = gstate_c_use_flags();
	header.detectFlags = 0;
	header.numVertexShaders = write_stages(&s->vertex, &to);
	header.numFragmentShaders = write_stages(&s->fragment, &to);
	header.numLinkedPrograms = (u32)links;
	memcpy(data, &header, sizeof(header));
	for (i = 0; i < links; i++)
	{
		to = write_id(to, s->links[i].vs->id);
		to = write_id(to, s->links[i].fs->id);
	}
	filestream_write_file(path, data, to - data);
	free(data);
}
