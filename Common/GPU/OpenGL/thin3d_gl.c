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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "ppsspp_config.h"

#include "Common/Data/Convert/ColorConv.h"
#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/GPU/OpenGL/GLRenderManager.h"
#include "Common/GPU/thin3d.h"
#include "Common/GPU/thin3d_create.h"
#include "Common/LogC.h"
#include "Common/System/System.h"

static const unsigned short compares[] = {
	GL_NEVER,
	GL_LESS,
	GL_EQUAL,
	GL_LEQUAL,
	GL_GREATER,
	GL_NOTEQUAL,
	GL_GEQUAL,
	GL_ALWAYS
};

static const unsigned short blend_equations[] = {
	GL_FUNC_ADD,
	GL_FUNC_SUBTRACT,
	GL_FUNC_REVERSE_SUBTRACT,
	GL_MIN,
	GL_MAX
};

static const unsigned short blend_factors[] = {
	GL_ZERO,
	GL_ONE,
	GL_SRC_COLOR,
	GL_ONE_MINUS_SRC_COLOR,
	GL_DST_COLOR,
	GL_ONE_MINUS_DST_COLOR,
	GL_SRC_ALPHA,
	GL_ONE_MINUS_SRC_ALPHA,
	GL_DST_ALPHA,
	GL_ONE_MINUS_DST_ALPHA,
	GL_CONSTANT_COLOR,
	GL_ONE_MINUS_CONSTANT_COLOR,
	GL_CONSTANT_ALPHA,
	GL_ONE_MINUS_CONSTANT_ALPHA,
#if !defined(USING_GLES2) /* TODO: Remove when we have better headers */
	GL_SRC1_COLOR,
	GL_ONE_MINUS_SRC1_COLOR,
	GL_SRC1_ALPHA,
	GL_ONE_MINUS_SRC1_ALPHA,
#elif !PPSSPP_PLATFORM(IOS)
	GL_SRC1_COLOR_EXT,
	GL_ONE_MINUS_SRC1_COLOR_EXT,
	GL_SRC1_ALPHA_EXT,
	GL_ONE_MINUS_SRC1_ALPHA_EXT,
#else
	GL_INVALID_ENUM,
	GL_INVALID_ENUM,
	GL_INVALID_ENUM,
	GL_INVALID_ENUM
#endif
};

static const unsigned short wraps[] = {
	GL_REPEAT,
	GL_MIRRORED_REPEAT,
	GL_CLAMP_TO_EDGE,
#if !defined(USING_GLES2)
	GL_CLAMP_TO_BORDER,
#else
	GL_CLAMP_TO_EDGE
#endif
};

static const unsigned short filters[] = {
	GL_NEAREST,
	GL_LINEAR
};

static const unsigned short mip_filters[2][2] = {
	/* Min nearest: */
	{ GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST_MIPMAP_LINEAR },
	/* Min linear: */
	{ GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_LINEAR }
};

static const unsigned short stencil_ops[8] = {
	GL_KEEP,
	GL_ZERO,
	GL_REPLACE,
	GL_INCR,
	GL_DECR,
	GL_INVERT,
	GL_INCR_WRAP,
	GL_DECR_WRAP
};

static const unsigned short primitives[] = {
	GL_POINTS,
	GL_LINES,
	GL_LINE_STRIP,
	GL_TRIANGLES,
	GL_TRIANGLE_STRIP,
	GL_TRIANGLE_FAN
};

/* ---- What it makes ---- */

typedef struct gl_context gl_context_t;

typedef struct gl_sampler
{
	DrawSampler base;
	u16 wrapS;
	u16 wrapT;
	u16 magFilter;
	u16 minFilter;
	u16 mipMinFilter;
} gl_sampler_t;

typedef struct gl_shader
{
	DrawShader base;
	gl_context_t *gl;
	glr_shader_t *shader;
} gl_shader_t;

typedef struct gl_pipeline
{
	DrawPipeline base;
	gl_context_t *gl;
	DrawShader *vs;
	DrawShader *fs;
	glr_input_layout_t *layout;
	glr_program_t *program;
	const UniformBufferDesc *uniforms; /* may be NULL */
	const GLint *locations; /* of those. The program has them. */
	GLenum primitive;

	bool blend;
	u8 colorMask;
	u16 blendColor;
	u16 blendAlpha;
	u16 srcColor;
	u16 srcAlpha;
	u16 dstColor;
	u16 dstAlpha;

	bool depthTest;
	bool depthWrite;
	u16 depthCompare;
	/* TODO: Two-sided. Although in practice, do we care? */
	bool stencil;
	u16 stencilCompare;
	u16 stencilFail;
	u16 stencilZFail;
	u16 stencilPass;
} gl_pipeline_t;

typedef struct gl_texture
{
	DrawTexture base;
	gl_context_t *gl;
	glr_texture_t *texture;
	int levels;
	bool generateMips;
} gl_texture_t;

typedef struct gl_framebuffer
{
	DrawFramebuffer base;
	gl_context_t *gl;
	glr_framebuffer_t *framebuffer;
} gl_framebuffer_t;

struct gl_context
{
	DrawContext base;
	gl_render_manager_t render;
	glr_push_buffer_t *vertices[GLR_FRAMES];
	/* Bound state. The textures may be those of framebuffers too. */
	DrawSampler *samplers[MAX_TEXTURE_SLOTS];
	const glr_texture_t *textures[MAX_TEXTURE_SLOTS];
	gl_pipeline_t *pipeline;
	u8 stencilRef;
	u8 stencilWriteMask;
	u8 stencilCompareMask;
};

#define SELF ((gl_context_t *)draw)

static int aspects_to_gl(int aspects)
{
	int mask = 0;

	if (aspects & DRAW_ASPECT_COLOR)
		mask |= GL_COLOR_BUFFER_BIT;
	if (aspects & DRAW_ASPECT_DEPTH)
		mask |= GL_DEPTH_BUFFER_BIT;
	if (aspects & DRAW_ASPECT_STENCIL)
		mask |= GL_STENCIL_BUFFER_BIT;
	return mask;
}

/* ---- Samplers and shaders ---- */

static void sampler_destroy(DrawObject *object)
{
	free(object);
}

static DrawSampler *create_sampler(DrawContext *draw, const SamplerStateDesc *desc)
{
	gl_sampler_t *s = (gl_sampler_t *)calloc(1, sizeof(*s));

	if (!s)
		return NULL;
	draw_object_init(&s->base.object, sampler_destroy);
	s->wrapS = wraps[desc->wrapU];
	s->wrapT = wraps[desc->wrapV];
	s->magFilter = filters[desc->magFilter];
	s->minFilter = filters[desc->minFilter];
	s->mipMinFilter = mip_filters[desc->minFilter][desc->mipFilter];
	return &s->base;
}

static void shader_destroy(DrawObject *object)
{
	gl_shader_t *s = (gl_shader_t *)object;

	glr_delete(&s->gl->render, s->shader);
	free(s);
}

static DrawShader *create_shader(DrawContext *draw, ShaderStage stage, ShaderLanguage language, const char *code, const char *tag)
{
	const bool fragment = stage == SHADER_STAGE_FRAGMENT;
	char prelude[128] = "";
	gl_shader_t *s;

	if (!fragment && stage != SHADER_STAGE_VERTEX)
		return NULL;
	s = (gl_shader_t *)calloc(1, sizeof(*s));
	if (!s)
		return NULL;
	draw_object_init(&s->base.object, shader_destroy);
	s->base.stage = stage;
	s->gl = SELF;
	if (!strstr(code, "#version"))
		gl_glsl_prelude(prelude, sizeof(prelude), fragment);
	s->shader = glr_create_shader(&SELF->render, fragment ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER, prelude, code, tag ? tag : "");
	if (!s->shader)
	{
		free(s);
		return NULL;
	}
	return &s->base;
}

/* ---- Pipelines ---- */

static void pipeline_destroy(DrawObject *object)
{
	gl_pipeline_t *p = (gl_pipeline_t *)object;

	draw_drop(p->vs);
	draw_drop(p->fs);
	glr_delete(&p->gl->render, p->layout);
	glr_delete(&p->gl->render, p->program);
	free(p);
}

/* TODO: This is only accurate if there's only one stream. But whatever, for now we never use multiple streams anyway. */
static glr_input_layout_t *create_layout(const InputLayoutDesc *desc)
{
	glr_attribute_t attributes[GLR_ATTRIBUTES];
	const int count = MIN(desc->numAttributes, GLR_ATTRIBUTES);
	int i;

	memset(attributes, 0, sizeof(attributes));
	for (i = 0; i < count; i++)
	{
		glr_attribute_t *a = &attributes[i];

		a->location = (u8)desc->attributes[i].location;
		a->offset = desc->attributes[i].offset;
		a->type = GL_FLOAT;
		switch (desc->attributes[i].format)
		{
		case DATA_FORMAT_R32G32_FLOAT:
			a->count = 2;
			break;
		case DATA_FORMAT_R32G32B32_FLOAT:
			a->count = 3;
			break;
		case DATA_FORMAT_R8G8B8A8_UNORM:
			a->count = 4;
			a->type = GL_UNSIGNED_BYTE;
			a->normalized = GL_TRUE;
			break;
		default:
			a->count = 4;
			break;
		}
	}
	return glr_create_input_layout(attributes, count, desc->stride);
}

/* The common vertex data. Shaders don't have to have it all. The last two are for postshaders. */
static const glr_semantic_t semantics[] = {
	{ SEM_POSITION, "Position" },
	{ SEM_COLOR0, "Color0" },
	{ SEM_COLOR1, "Color1" },
	{ SEM_TEXCOORD0, "TexCoord0" },
	{ SEM_NORMAL, "Normal" },
	{ SEM_TANGENT, "Tangent" },
	{ SEM_BINORMAL, "Binormal" },
	{ SEM_POSITION, "a_position" },
	{ SEM_TEXCOORD0, "a_texcoord0" }
};

/* First the samplers, then the uniforms */
static glr_program_t *create_program(gl_pipeline_t *p, const PipelineDesc *desc)
{
	int samplers;
	int count;
	glr_uniform_t *uniforms;
	glr_program_desc_t program;
	int i;
	static const char *const names[MAX_TEXTURE_SLOTS] = { "sampler0", "sampler1", "sampler2" };
	samplers = desc->numSamplers ? MIN(desc->numSamplers, MAX_TEXTURE_SLOTS) : MAX_TEXTURE_SLOTS;
	count = samplers + (desc->uniformDesc ? desc->uniformDesc->numUniforms : 0);
	uniforms = (glr_uniform_t *)calloc(count, sizeof(*uniforms) + sizeof(GLint));

	if (!uniforms)
		return NULL;
	for (i = 0; i < count; i++)
	{
		if (i >= samplers)
			uniforms[i].name = desc->uniformDesc->uniforms[i - samplers].name;
		else
			uniforms[i].name = desc->numSamplers ? desc->samplers[i].name : names[i];
		uniforms[i].slot = i < samplers ? i : -1;
		uniforms[i].required = i < samplers && desc->numSamplers;
	}
	memset(&program, 0, sizeof(program));
	program.vs = ((gl_shader_t *)desc->vs)->shader;
	program.fs = ((gl_shader_t *)desc->fs)->shader;
	program.semantics = semantics;
	program.numSemantics = ARRAY_SIZE(semantics);
	program.uniforms = uniforms;
	program.numUniforms = count;
	program.locations = (GLint *)(uniforms + count);
	program.owned = uniforms;
	p->locations = program.locations + samplers;
	return glr_create_program(&p->gl->render, &program);
}

static DrawPipeline *create_pipeline(DrawContext *draw, const PipelineDesc *desc, const char *tag)
{
	gl_pipeline_t *p;

	if (!desc->vs || !desc->fs)
	{
		ERROR_LOG(LOG_G3D, "Pipeline %s lacks a shader", tag ? tag : "no tag");
		return NULL;
	}
	p = (gl_pipeline_t *)calloc(1, sizeof(*p));
	if (!p)
		return NULL;
	draw_object_init(&p->base.object, pipeline_destroy);
	p->gl = SELF;
	p->vs = desc->vs;
	p->fs = desc->fs;
	draw_addref(p->vs);
	draw_addref(p->fs);
	p->uniforms = desc->uniformDesc;
	p->layout = create_layout(desc->inputLayout);
	p->program = create_program(p, desc);
	if (!p->layout || !p->program)
	{
		draw_release(&p->base);
		return NULL;
	}
	p->primitive = primitives[desc->prim];

	p->blend = desc->blend.enabled;
	p->colorMask = (u8)desc->blend.colorMask;
	p->blendColor = blend_equations[desc->blend.eqCol];
	p->blendAlpha = blend_equations[desc->blend.eqAlpha];
	p->srcColor = blend_factors[desc->blend.srcCol];
	p->srcAlpha = blend_factors[desc->blend.srcAlpha];
	p->dstColor = blend_factors[desc->blend.dstCol];
	p->dstAlpha = blend_factors[desc->blend.dstAlpha];

	p->depthTest = desc->depthStencil.depthTestEnabled;
	p->depthWrite = desc->depthStencil.depthWriteEnabled;
	p->depthCompare = compares[desc->depthStencil.depthCompare];
	p->stencil = desc->depthStencil.stencilEnabled;
	p->stencilCompare = compares[desc->depthStencil.stencil.compareOp];
	p->stencilFail = stencil_ops[desc->depthStencil.stencil.failOp];
	p->stencilZFail = stencil_ops[desc->depthStencil.stencil.depthFailOp];
	p->stencilPass = stencil_ops[desc->depthStencil.stencil.passOp];
	return &p->base;
}

/* ---- Textures ---- */

static GLenum type_to_target(DrawTextureType type)
{
	switch (type)
	{
#ifndef USING_GLES2
	case DRAW_TEX_LINEAR1D:
		return GL_TEXTURE_1D;
	case DRAW_TEX_ARRAY1D:
		return GL_TEXTURE_1D_ARRAY;
#endif
	case DRAW_TEX_LINEAR3D:
		return GL_TEXTURE_3D;
	case DRAW_TEX_CUBE:
		return GL_TEXTURE_CUBE_MAP;
	case DRAW_TEX_ARRAY2D:
		return GL_TEXTURE_2D_ARRAY;
	default:
		return GL_TEXTURE_2D;
	}
}

static void fill_level(gl_texture_t *t, int level, int width, int height, int depth, const u8 *data, TextureCallback callback, void *user)
{
	const u32 rowBytes = (u32)(width * DataFormatSizeInBytes(t->base.format));
	const size_t size = (size_t)rowBytes * height * depth;
	/* That one is emulated: very fast to convert. */
	const bool convert = t->base.format == DATA_FORMAT_A1R5G5B5_UNORM_PACK16;
	bool owned;
	u8 *memory = glr_upload_memory(&t->gl->render, size, &owned);

	if (!memory)
		return;
	if (callback && callback(user, memory, data, width, height, depth, rowBytes, rowBytes * height))
		data = memory;
	if (convert)
		ConvertBGRA5551ToABGR1555((u16 *)memory, (const u16 *)data, width * height * depth);
	else if (data != memory)
		memcpy(memory, data, size);
	glr_texture_image(&t->gl->render, t->texture, level, width, height, depth, convert ? DATA_FORMAT_R5G5B5A1_UNORM_PACK16 : t->base.format, memory, owned);
}

static void update_texture(DrawContext *draw, DrawTexture *texture, const u8 *const *data, int numLevels, TextureCallback callback, void *user)
{
	gl_texture_t *t = (gl_texture_t *)texture;
	int width = t->base.width, height = t->base.height, depth = t->base.depth;
	int i;

	for (i = 0; i < numLevels; i++)
	{
		fill_level(t, i, width, height, depth, data[i], callback, user);
		width = (width + 1) / 2;
		height = (height + 1) / 2;
		depth = (depth + 1) / 2;
	}
	if (!t->generateMips)
		t->levels = numLevels;
	glr_finish_texture(&t->gl->render, t->texture, t->levels, numLevels < t->levels);
}

static void texture_destroy(DrawObject *object)
{
	gl_texture_t *t = (gl_texture_t *)object;

	glr_delete(&t->gl->render, t->texture);
	free(t);
}

static DrawTexture *create_texture(DrawContext *draw, const TextureDesc *desc)
{
	gl_texture_t *t = (gl_texture_t *)calloc(1, sizeof(*t));

	if (!t)
		return NULL;
	draw_object_init(&t->base.object, texture_destroy);
	t->base.width = desc->width;
	t->base.height = desc->height;
	t->base.depth = desc->depth;
	t->base.format = desc->format;
	t->gl = SELF;
	t->levels = desc->mipLevels;
	t->generateMips = desc->generateMips;
	t->texture = glr_create_texture(&SELF->render, type_to_target(desc->type), desc->width, desc->height, 1, desc->mipLevels);
	if (!t->texture)
	{
		free(t);
		return NULL;
	}
	if (desc->numInitData)
		update_texture(draw, &t->base, desc->initData, desc->numInitData, desc->initDataCallback, desc->initDataUser);
	return &t->base;
}

/* ---- Framebuffers ---- */

/* NULL is the backbuffer. */
static glr_framebuffer_t *native(DrawFramebuffer *fbo)
{
	return fbo ? ((gl_framebuffer_t *)fbo)->framebuffer : NULL;
}

static void framebuffer_destroy(DrawObject *object)
{
	gl_framebuffer_t *fb = (gl_framebuffer_t *)object;

	glr_delete(&fb->gl->render, fb->framebuffer);
	free(fb);
}

/* TODO: Support multiview later. (It's our only use case for multi layers). */
static DrawFramebuffer *create_framebuffer(DrawContext *draw, const FramebufferDesc *desc)
{
	gl_framebuffer_t *fb = (gl_framebuffer_t *)calloc(1, sizeof(*fb));

	if (!fb)
		return NULL;
	draw_object_init(&fb->base.object, framebuffer_destroy);
	fb->base.width = desc->width;
	fb->base.height = desc->height;
	fb->gl = SELF;
	fb->framebuffer = glr_create_framebuffer(&SELF->render, desc->width, desc->height, desc->z_stencil);
	if (!fb->framebuffer)
	{
		free(fb);
		return NULL;
	}
	return &fb->base;
}

static void copy_framebuffer(DrawContext *draw, DrawFramebuffer *src, int x, int y, DrawFramebuffer *dst, int dstX, int dstY, int width, int height, int aspects, const char *tag)
{
	glr_rect_t rect;

	rect.x = x;
	rect.y = y;
	rect.w = width;
	rect.h = height;
	glr_copy_framebuffer(&SELF->render, native(src), &rect, native(dst), dstX, dstY, (aspects & DRAW_ASPECT_COLOR) ? GL_COLOR_BUFFER_BIT : aspects_to_gl(aspects), tag);
}

static bool blit_framebuffer(DrawContext *draw, DrawFramebuffer *src, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dst, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag)
{
	glr_rect_t from, to;

	from.x = srcX1;
	from.y = srcY1;
	from.w = srcX2 - srcX1;
	from.h = srcY2 - srcY1;
	to.x = dstX1;
	to.y = dstY1;
	to.w = dstX2 - dstX1;
	to.h = dstY2 - dstY1;
	glr_blit_framebuffer(&SELF->render, native(src), &from, native(dst), &to, aspects_to_gl(aspects), filter == FB_BLIT_LINEAR, tag);
	return true;
}

static bool read_framebuffer(DrawContext *draw, DrawFramebuffer *src, int aspects, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, DrawReadback mode, const char *tag)
{
	glr_rect_t rect;

	if (gl_extensions.IsGLES && !(aspects & DRAW_ASPECT_COLOR))
	{
		/* Can't readback depth or stencil on GLES. */
		return false;
	}
	rect.x = x;
	rect.y = y;
	rect.w = w;
	rect.h = h;
	return glr_read_framebuffer(&SELF->render, native(src), aspects_to_gl(aspects), &rect, format, (u8 *)pixels, pixelStride, mode, tag);
}

static int start_read(DrawContext *draw, DrawFramebuffer *src, int x, int y, int w, int h, const char *tag)
{
	glr_rect_t rect;

	rect.x = x;
	rect.y = y;
	rect.w = w;
	rect.h = h;
	return glr_start_read(&SELF->render, native(src), &rect, tag);
}

static bool read_done(DrawContext *draw, int read)
{
	return glr_read_done(&SELF->render, read);
}

static bool finish_read(DrawContext *draw, int read, DataFormat format, void *pixels, int pixelStride, bool *interrupted)
{
	return glr_finish_read(&SELF->render, read, format, (u8 *)pixels, pixelStride, interrupted);
}

static void framebuffer_size(DrawContext *draw, DrawFramebuffer *fbo, int *w, int *h)
{
	*w = fbo ? fbo->width : draw->targetWidth;
	*h = fbo ? fbo->height : draw->targetHeight;
}

static void bind_target(DrawContext *draw, DrawFramebuffer *fbo, const RenderPassInfo *rp, const char *tag)
{
	glr_bind_target(&SELF->render, native(fbo), rp, tag);
}

static void bind_framebuffer_texture(DrawContext *draw, DrawFramebuffer *fbo, int binding, int aspect, int layer)
{
	glr_framebuffer_t *fb = native(fbo);

	SELF->textures[binding] = (aspect & (DRAW_ASPECT_DEPTH | DRAW_ASPECT_STENCIL)) ? &fb->z_stencil_texture : &fb->color_texture;
	glr_bind_framebuffer(&SELF->render, fb, binding, aspects_to_gl(aspect));
}

/* ---- Drawing ---- */

static void bind_native_texture(DrawContext *draw, int slot, void *texture)
{
	SELF->textures[slot] = (const glr_texture_t *)texture;
	/* Without a step, it's only for Direct3D that nothing is to be bound. */
	glr_bind_texture(&SELF->render, slot, (glr_texture_t *)texture);
}

static void bind_texture(DrawContext *draw, int slot, DrawTexture *texture, bool vulkanArray)
{
	bind_native_texture(draw, slot, texture ? ((gl_texture_t *)texture)->texture : NULL);
}

static void bind_sampler(DrawContext *draw, int slot, DrawSampler *sampler)
{
	DrawSampler **bound = &SELF->samplers[slot];

	if (sampler)
		draw_addref(sampler);
	draw_drop(*bound);
	*bound = sampler;
}

static void apply_stencil(gl_context_t *gl)
{
	const gl_pipeline_t *p = gl->pipeline;

	glr_set_stencil(&gl->render, p->stencil, p->stencilCompare, gl->stencilRef, gl->stencilCompareMask, gl->stencilWriteMask, p->stencilFail, p->stencilZFail, p->stencilPass);
}

static void bind_pipeline(DrawContext *draw, DrawPipeline *pipeline)
{
	gl_render_manager_t *render = &SELF->render;
	gl_pipeline_t *p = (gl_pipeline_t *)pipeline;

	if (p)
		draw_addref(&p->base);
	if (SELF->pipeline)
		draw_release(&SELF->pipeline->base);
	SELF->pipeline = p;
	if (!p)
		return;
	if (p->blend)
		glr_set_blend(render, p->colorMask, p->srcColor, p->dstColor, p->srcAlpha, p->dstAlpha, p->blendColor, p->blendAlpha);
	else
		glr_set_no_blend(render, p->colorMask);
	glr_set_depth(render, p->depthTest, p->depthWrite, p->depthCompare);
	apply_stencil(SELF);
	glr_set_raster(render, false, GL_CCW, GL_BACK, false, false);
	glr_bind_program(render, p->program);
}

static void set_uniforms(DrawContext *draw, const void *ub, size_t size)
{
	const gl_pipeline_t *p = SELF->pipeline;
	const UniformBufferDesc *desc = p->uniforms;
	int i;

	if (!desc || desc->uniformBufferSize != size)
	{
		ERROR_LOG(LOG_G3D, "%d bytes of uniforms given, the pipeline takes %d", (int)size, desc ? (int)desc->uniformBufferSize : 0);
		return;
	}
	for (i = 0; i < desc->numUniforms; i++)
	{
		const float *data = (const float *)((const u8 *)ub + desc->uniforms[i].offset);

		if (desc->uniforms[i].type == UNIFORM_MATRIX4X4)
			glr_uniform_matrix(&SELF->render, &p->locations[i], data);
		else
			glr_uniform_f(&SELF->render, &p->locations[i], 1 + (int)desc->uniforms[i].type - (int)UNIFORM_FLOAT1, data);
	}
}

static void set_scissor(DrawContext *draw, int left, int top, int width, int height)
{
	glr_set_scissor(&SELF->render, left, top, width, height);
}

static void set_viewport(DrawContext *draw, const DrawViewport *viewport)
{
	glr_set_viewport(&SELF->render, viewport->TopLeftX, viewport->TopLeftY, viewport->Width, viewport->Height, viewport->MinDepth, viewport->MaxDepth);
}

static void set_stencil(DrawContext *draw, u8 refValue, u8 writeMask, u8 compareMask)
{
	SELF->stencilRef = refValue;
	SELF->stencilWriteMask = writeMask;
	SELF->stencilCompareMask = compareMask;
	if (SELF->pipeline)
		apply_stencil(SELF);
}

/* GL has the sampler in the texture. */
static void apply_samplers(gl_context_t *gl)
{
	int i;

	for (i = 0; i < MAX_TEXTURE_SLOTS; i++)
	{
		const gl_sampler_t *s = (const gl_sampler_t *)gl->samplers[i];
		const glr_texture_t *t = gl->textures[i];

		if (!t || !s)
			continue;
		glr_set_sampler(&gl->render, i, s->wrapS, s->wrapT, s->magFilter, t->numMips > 1 ? s->mipMinFilter : s->minFilter, 0.0f);
		glr_set_lod(&gl->render, i, 0.0f, (float)(t->numMips - 1), 0.0f);
	}
}

static void draw_vertices_now(DrawContext *draw, const void *vertices, int count)
{
	const gl_pipeline_t *p = SELF->pipeline;
	const u32 size = p->layout->stride * count;
	const glr_buffer_t *buffer;
	u32 offset;
	u8 *memory = glr_push(SELF->vertices[SELF->render.frame], size, 4, &buffer, &offset);

	if (!memory)
		return;
	memcpy(memory, vertices, size);
	apply_samplers(SELF);
	glr_draw(&SELF->render, p->layout, buffer, offset, p->primitive, count);
}

static void clear(DrawContext *draw, int aspects, u32 color, float depth, int stencil)
{
	glr_rect_t all;

	all.x = 0;
	all.y = 0;
	all.w = draw->targetWidth;
	all.h = draw->targetHeight;
	glr_clear(&SELF->render, color, depth, (u8)stencil, aspects_to_gl(aspects), 0xF, &all);
}

/* ---- Frames ---- */

static void begin_frame(DrawContext *draw)
{
	glr_begin_frame(&SELF->render);
	glr_push_begin(&SELF->render, SELF->vertices[SELF->render.frame]);
}

static void invalidate(DrawContext *draw)
{
	int i;

	for (i = 0; i < MAX_TEXTURE_SLOTS; i++)
	{
		SELF->textures[i] = NULL;
		draw_drop(SELF->samplers[i]);
	}
	bind_pipeline(draw, NULL);
}

static void end_frame(DrawContext *draw)
{
	glr_finish(&SELF->render);
	invalidate(draw);
}

static void present(DrawContext *draw)
{
	glr_present(&SELF->render);
	draw->frameCount++;
}

static void set_invalidation_callback(DrawContext *draw, InvalidationCallback callback, void *user)
{
	SELF->render.invalidated = callback;
	SELF->render.invalidatedUser = user;
}

static u64 native_object(DrawContext *draw, DrawNative what, void *object)
{
	switch (what)
	{
	case DRAW_NATIVE_RENDER_MANAGER:
		return (u64)(uintptr_t)&SELF->render;
	case DRAW_NATIVE_TEXTURE_VIEW: /* Gets the glr_texture_t */
		return (u64)(uintptr_t)((gl_texture_t *)object)->texture;
	default:
		return 0;
	}
}

static void handle_event(DrawContext *draw, DrawEvent event, int width, int height, void *param1, void *param2)
{
	if (event != DRAW_EVENT_RESIZED)
		return;
	SELF->render.runner.targetWidth = width;
	SELF->render.runner.targetHeight = height;
}

static u32 format_support(DrawContext *draw, DataFormat format)
{
	switch (format)
	{
	case DATA_FORMAT_R4G4B4A4_UNORM_PACK16:
	case DATA_FORMAT_R5G6B5_UNORM_PACK16:
	case DATA_FORMAT_R5G5B5A1_UNORM_PACK16:
		return FMT_RENDERTARGET | FMT_TEXTURE | FMT_AUTOGEN_MIPS; /* native support */
	case DATA_FORMAT_R8G8B8A8_UNORM:
		return FMT_RENDERTARGET | FMT_TEXTURE | FMT_INPUTLAYOUT | FMT_AUTOGEN_MIPS;
	case DATA_FORMAT_A1R5G5B5_UNORM_PACK16: /* emulated */
	case DATA_FORMAT_R8_UNORM:
		return FMT_TEXTURE;
	case DATA_FORMAT_R32_FLOAT:
	case DATA_FORMAT_R32G32_FLOAT:
	case DATA_FORMAT_R32G32B32_FLOAT:
	case DATA_FORMAT_R32G32B32A32_FLOAT:
		return FMT_INPUTLAYOUT;
	case DATA_FORMAT_R16_UNORM:
		return gl_extensions.IsGLES ? 0 : FMT_TEXTURE;
	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK:
	case DATA_FORMAT_BC2_UNORM_BLOCK:
	case DATA_FORMAT_BC3_UNORM_BLOCK:
		return gl_extensions.supportsBC123 ? FMT_TEXTURE : 0;
	case DATA_FORMAT_BC4_UNORM_BLOCK:
	case DATA_FORMAT_BC5_UNORM_BLOCK:
		return gl_extensions.supportsBC45 ? FMT_TEXTURE : 0;
	case DATA_FORMAT_BC7_UNORM_BLOCK:
		return gl_extensions.supportsBC7 ? FMT_TEXTURE : 0;
	case DATA_FORMAT_ASTC_4x4_UNORM_BLOCK:
		return gl_extensions.supportsASTC ? FMT_TEXTURE : 0;
	case DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
	case DATA_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
	case DATA_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
		return gl_extensions.supportsETC2 ? FMT_TEXTURE : 0;
	default:
		return 0;
	}
}

static void destroy(DrawContext *draw)
{
	int i;

	draw_destroy_presets(draw);
	invalidate(draw);
	for (i = 0; i < GLR_FRAMES; i++)
		glr_delete(&SELF->render, SELF->vertices[i]);
	glr_free(&SELF->render);
	free(draw);
}

static const draw_ops_t ops = {
	destroy, create_sampler, create_shader, create_pipeline, create_texture, create_framebuffer, format_support,
	update_texture, copy_framebuffer, blit_framebuffer, read_framebuffer, framebuffer_size, bind_target,
	bind_framebuffer_texture, bind_texture, bind_native_texture, bind_sampler, bind_pipeline, set_uniforms, set_scissor,
	set_viewport, set_stencil, draw_vertices_now, clear, begin_frame, end_frame, present, invalidate,
	set_invalidation_callback, native_object, handle_event,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	start_read, read_done, finish_read
};

/* ---- What the driver can do ---- */

static DrawVendor find_vendor(void)
{
	switch (gl_extensions.gpuVendor)
	{
	case GPU_VENDOR_AMD:
		return DRAW_VENDOR_AMD;
	case GPU_VENDOR_NVIDIA:
		return DRAW_VENDOR_NVIDIA;
	case GPU_VENDOR_ARM:
		return DRAW_VENDOR_ARM;
	case GPU_VENDOR_QUALCOMM:
		return DRAW_VENDOR_QUALCOMM;
	case GPU_VENDOR_BROADCOM:
		return DRAW_VENDOR_BROADCOM;
	case GPU_VENDOR_INTEL:
		return DRAW_VENDOR_INTEL;
	case GPU_VENDOR_IMGTEC:
		return DRAW_VENDOR_IMGTEC;
	case GPU_VENDOR_VIVANTE:
		return DRAW_VENDOR_VIVANTE;
	case GPU_VENDOR_APPLE:
		return DRAW_VENDOR_APPLE;
	case GPU_VENDOR_MESA:
		return DRAW_VENDOR_MESA;
	case GPU_VENDOR_UNKNOWN:
	default:
		return DRAW_VENDOR_UNKNOWN;
	}
}

static void find_caps(DeviceCaps *caps)
{
	if (gl_extensions.IsGLES)
	{
		if (gl_extensions.OES_packed_depth_stencil || gl_extensions.OES_depth24)
			caps->preferredDepthBufferFormat = DATA_FORMAT_D24_S8;
		else
			caps->preferredDepthBufferFormat = DATA_FORMAT_D16;
		if (gl_extensions.GLES3)
		{
			/* 30 is an ok value for the max since it's 2^31-1, which is the max value for a signed int. NVIDIA also reports this. */
			caps->samplerLodControl = true;
		}
		caps->texture3DSupported = gl_extensions.GLES3 || gl_extensions.OES_texture_3D;
		caps->textureDepthSupported = gl_extensions.GLES3 || gl_extensions.OES_depth_texture;
	}
	else
	{
		caps->fragmentShaderFullPrecisionFloat = true;
		caps->preferredDepthBufferFormat = DATA_FORMAT_D24_S8;
		caps->texture3DSupported = true;
		caps->textureDepthSupported = true;
		caps->samplerLodControl = true;
	}

	if (gl_extensions.precision[1][2] >= 23 && !(gl_extensions.bugs & BUG_PVR_SHADER_PRECISION_TERRIBLE))
		caps->fragmentShaderFullPrecisionFloat = true;

	caps->maxTextureSize = gl_extensions.maxTextureSize;
	caps->dualSourceBlend = gl_extensions.ARB_blend_func_extended || gl_extensions.EXT_blend_func_extended;
	caps->anisoSupported = gl_extensions.EXT_texture_filter_anisotropic;
	caps->framebufferCopySupported = gl_extensions.OES_copy_image || gl_extensions.NV_copy_image || gl_extensions.EXT_copy_image || gl_extensions.ARB_copy_image;
	caps->framebufferBlitSupported = gl_extensions.NV_framebuffer_blit || gl_extensions.ARB_framebuffer_object || gl_extensions.GLES3;
	caps->framebufferDepthBlitSupported = caps->framebufferBlitSupported;
	caps->framebufferStencilBlitSupported = caps->framebufferBlitSupported;
	caps->depthClampSupported = gl_extensions.ARB_depth_clamp || gl_extensions.EXT_depth_clamp;
	caps->blendMinMaxSupported = gl_extensions.EXT_blend_minmax;
	caps->multiSampleLevelsMask = 1; /* More could be supported with some work. */

	caps->maxClipDistances = gl_extensions.maxClipDistances;
	caps->maxCullDistances = gl_extensions.maxCullDistances;

	if (gl_extensions.IsGLES)
	{
		caps->fragmentShaderDepthWriteSupported = gl_extensions.GLES3;
		/* There's also GL_EXT_frag_depth but it's rare along with 2.0. Most chips that support it are simply 3.0 chips. */
	}
	else
	{
		caps->fragmentShaderDepthWriteSupported = true;
	}
	caps->fragmentShaderStencilWriteSupported = gl_extensions.ARB_shader_stencil_export;

	/* GLES has no support for logic framebuffer operations. There doesn't even seem to exist any such extensions. */
	caps->logicOpSupported = !gl_extensions.IsGLES;

	/* Always the case in GL (which is what we want for PSP flat shade). */
	caps->provokingVertexLast = true;

	/* Interesting potential hack for emulating GL_DEPTH_CLAMP (use a separate varying, force depth in fragment shader):
	 * This will induce a performance penalty on many architectures though so a blanket enable of this
	 * is probably not a good idea.
	 * https://stackoverflow.com/questions/5960757/how-to-emulate-gl-depth-clamp-nv */

	caps->vendor = find_vendor();
}

static void find_bugs(DrawContext *draw)
{
	const DrawVendor vendor = draw->caps.vendor;

	if (!gl_version_at_least(3, 0))
	{
		/* Don't use this extension on sub 3.0 OpenGL versions as it does not seem reliable. */
		draw->bugs |= GPU_BUG_DUAL_SOURCE_BLENDING_BROKEN;
	}

#if PPSSPP_ARCH(ARMV7)
	if (vendor == DRAW_VENDOR_BROADCOM)
		draw->bugs |= GPU_BUG_RASPBERRY_SHADER_COMP_HANG;
#endif

	/* Try to detect old Tegra chips by checking for sub 3.0 GL versions. Like Vivante and Broadcom,
	 * those can't handle NaN values in conditionals. */
	if (vendor == DRAW_VENDOR_VIVANTE ||
		vendor == DRAW_VENDOR_BROADCOM ||
		(vendor == DRAW_VENDOR_NVIDIA && !gl_version_at_least(3, 0)))
		draw->bugs |= GPU_BUG_BROKEN_NAN_IN_CONDITIONAL;

	if (vendor == DRAW_VENDOR_IMGTEC)
	{
		/* See https://github.com/hrydgard/ppsspp/commit/8974cd675e538f4445955e3eac572a9347d84232
		 * TODO: Should this workaround be removed for newer devices/drivers? */
		draw->bugs |= GPU_BUG_PVR_GENMIPMAP_HEIGHT_GREATER;
	}

	if (vendor == DRAW_VENDOR_QUALCOMM)
	{
#if PPSSPP_PLATFORM(ANDROID)
		/* The bug seems to affect Adreno 3xx and 5xx, and appeared in Android 8.0 Oreo, so API 26.
		 * See https://github.com/hrydgard/ppsspp/issues/16015#issuecomment-1328316080. */
		if (gl_extensions.modelNumber < 600 && system_android_version() >= 26)
			draw->bugs |= GPU_BUG_ADRENO_RESOURCE_DEADLOCK;
#endif
	}

#if PPSSPP_PLATFORM(IOS)
	/* For some reason, this bug does not appear on M1. */
	if (vendor == DRAW_VENDOR_APPLE)
		draw->bugs |= GPU_BUG_BROKEN_FLAT_IN_SHADER;
#endif
}

static void describe_language(ShaderLanguageDesc *lang)
{
	shader_language_init(lang, GLSL_1xx);

	lang->glslVersionNumber = gl_glsl_version();

	snprintf(lang->driverInfo, sizeof(lang->driverInfo),
		"%s - GLSL %d", gl_extensions.model, gl_glsl_version());
	/* Detect shader language features. */
	if (gl_extensions.IsGLES)
	{
		lang->gles = true;
		if (gl_extensions.GLES3)
		{
			lang->shaderLanguage = GLSL_3xx;
			lang->fragColor0 = "fragColor0";
			lang->texture = "texture";
			lang->texture3D = "texture";
			lang->glslES30 = true;
			lang->bitwiseOps = true;
			lang->texelFetch = "texelFetch";
			lang->varying_vs = "out";
			lang->varying_fs = "in";
			lang->attribute = "in";
		}
		else
		{
			lang->shaderLanguage = GLSL_1xx;
			if (gl_extensions.EXT_gpu_shader4)
			{
				lang->bitwiseOps = true;
				lang->texelFetch = "texelFetch2D";
			}
			if (gl_extensions.EXT_blend_func_extended)
			{
				/* Oldy moldy GLES, so use the fixed output name. */
				lang->fragColor1 = "gl_SecondaryFragColorEXT";
			}
		}
	}
	else
	{
		/* I don't know why we were checking for IsCoreContext here before. */
		if (gl_version_at_least(3, 3))
		{
			lang->shaderLanguage = GLSL_3xx;
			lang->fragColor0 = "fragColor0";
			lang->texture = "texture";
			lang->texture3D = "texture";
			lang->glslES30 = true;
			lang->bitwiseOps = true;
			lang->texelFetch = "texelFetch";
			lang->varying_vs = "out";
			lang->varying_fs = "in";
			lang->attribute = "in";
		}
		else if (gl_version_at_least(3, 0))
		{
			lang->shaderLanguage = GLSL_1xx;
			lang->fragColor0 = "fragColor0";
			lang->texture = "texture";
			lang->texture3D = "texture";
			lang->bitwiseOps = true;
			lang->texelFetch = "texelFetch";
			lang->varying_vs = "out";
			lang->varying_fs = "in";
			lang->attribute = "in";
		}
		else
		{
			/* This too... */
			lang->shaderLanguage = GLSL_1xx;
			if (gl_extensions.EXT_gpu_shader4)
			{
				/* Older macOS devices seem to have problems defining uint uniforms.
				 * Let's just assume OpenGL 3.0+ is required. */
				lang->bitwiseOps = gl_version_at_least(3, 0);
				lang->texelFetch = "texelFetch2D";
			}
		}
	}
}

static void find_framebuffer_fetch(DeviceCaps *caps, ShaderLanguageDesc *lang)
{
	/* NOTE: We only support framebuffer fetch on ES3 due to past issues.. */
	if (gl_extensions.IsGLES && gl_extensions.GLES3)
	{
		caps->framebufferFetchSupported = (gl_extensions.EXT_shader_framebuffer_fetch || gl_extensions.ARM_shader_framebuffer_fetch);

		if (gl_extensions.EXT_shader_framebuffer_fetch)
		{
			lang->framebufferFetchExtension = "#extension GL_EXT_shader_framebuffer_fetch : require";
			lang->lastFragData = "fragColor0";
		}
		else if (gl_extensions.ARM_shader_framebuffer_fetch)
		{
			lang->framebufferFetchExtension = "#extension GL_ARM_shader_framebuffer_fetch : require";
			lang->lastFragData = "gl_LastFragColorARM";
		}
	}
}

DrawContext *T3DCreateGLContext(void)
{
	gl_context_t *gl = (gl_context_t *)calloc(1, sizeof(*gl));
	DrawContext *draw;
	int i;

	if (!gl)
		return NULL;
	draw = &gl->base;
	draw->ops = &ops;
	find_caps(&draw->caps);
	find_bugs(draw);
	describe_language(&draw->shaderLanguageDesc);
	find_framebuffer_fetch(&draw->caps, &draw->shaderLanguageDesc);
	glr_init(&gl->render, &draw->caps);
	for (i = 0; i < GLR_FRAMES; i++)
	{
		gl->vertices[i] = glr_create_push_buffer(&gl->render, i, GL_ARRAY_BUFFER, 64 * 1024, 32);
		if (!gl->vertices[i])
		{
			destroy(draw);
			return NULL;
		}
	}
	return draw;
}
