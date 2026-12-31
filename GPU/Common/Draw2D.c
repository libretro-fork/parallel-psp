/* Copyright (c) 2014- PPSSPP Project.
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

#include <retro_miscellaneous.h>

#include "GPU/Common/Draw2D.h"
#include "GPU/GPUState.h"

/* Enough for a fragment shader here, in any language */
#define FS_SIZE 8192

typedef struct Draw2DUB {
	float texSizeX;
	float texSizeY;
	float scaleFactor;
	float pad;
	DepalUniforms palette;
} Draw2DUB;

static const UniformDesc draw2d_uniforms[] =
{
	{ "texSize", -1, 0, UNIFORM_FLOAT2, 0 },
	{ "scaleFactor", -1, 1, UNIFORM_FLOAT1, 8 },
	{ "u_channel", -1, 2, UNIFORM_FLOAT4, 16 },
	{ "u_values", -1, 3, UNIFORM_FLOAT4, 32 }
};

static const UniformBufferDesc draw2d_uniform_desc = { sizeof(Draw2DUB), draw2d_uniforms, ARRAY_SIZE(draw2d_uniforms) };

static void free_pipeline(Draw2DPipeline *pipeline)
{
	draw_drop(pipeline->pipeline);
	pipeline->failed = false;
}

static void free_pipelines(draw2d_t *d2d)
{
	int i;

	for (i = 0; i < DRAW2D_SHADERS; i++)
		free_pipeline(&d2d->pipelines[i]);
	for (i = 0; i < 16; i++)
		free_pipeline(&d2d->reinterpret[i / 4][i % 4]);
	for (i = 0; i < DEPAL_SHADERS; i++)
		free_pipeline(&d2d->palette[i]);
}

void draw2d_set_device(draw2d_t *d2d, DrawContext *draw)
{
	if (!draw)
	{
		free_pipelines(d2d);
		draw_drop(d2d->vs);
		draw_drop(d2d->linear);
		draw_drop(d2d->nearest);
	}
	d2d->draw = draw;
}

static void create_shared(draw2d_t *d2d)
{
	if (!d2d->vs)
	{
		char code[READBACK_SHADER_SIZE];
		shader_writer_t writer;

		shader_writer_init(&writer, code, &d2d->draw->shaderLanguageDesc, SHADER_STAGE_VERTEX, NULL, 0, 0);
		GenerateDraw2DVS(&writer);
		d2d->vs = draw_create_shader(d2d->draw, SHADER_STAGE_VERTEX, code, "draw2d_vs");
	}
	if (!d2d->linear)
		d2d->linear = draw_create_simple_sampler(d2d->draw, DRAW_FILTER_LINEAR);
	if (!d2d->nearest)
		d2d->nearest = draw_create_simple_sampler(d2d->draw, DRAW_FILTER_NEAREST);
}

static DrawShader *create_fs(draw2d_t *d2d, Draw2DPipelineInfo *info, draw2d_generate_t generate, const void *user)
{
	char *code = (char *)malloc(FS_SIZE);
	shader_writer_t writer;
	DrawShader *fs;

	if (!code)
		return NULL;
	shader_writer_init(&writer, code, &d2d->draw->shaderLanguageDesc, SHADER_STAGE_FRAGMENT, NULL, 0,
			gstate_c_use(GPU_USE_SINGLE_PASS_STEREO) ? SHADER_WRITER_FS_AUTO_STEREO : 0);
	generate(user, &writer, info);
	fs = draw_create_shader(d2d->draw, SHADER_STAGE_FRAGMENT, code, info->tag);
	free(code);
	return fs;
}

bool draw2d_create_pipeline(draw2d_t *d2d, Draw2DPipeline *pipeline, draw2d_generate_t generate, const void *user)
{
	/* The positions are in clip coordinates. */
	static const AttributeDesc attributes[] =
	{
		{ SEM_POSITION, DATA_FORMAT_R32G32_FLOAT, 0 },
		{ SEM_TEXCOORD0, DATA_FORMAT_R32G32_FLOAT, 8 }
	};
	static const InputLayoutDesc layout = { sizeof(Draw2DVertex), attributes, ARRAY_SIZE(attributes) };
	PipelineDesc desc;

	create_shared(d2d);
	memset(&pipeline->info, 0, sizeof(pipeline->info));
	memset(&desc, 0, sizeof(desc));
	desc.prim = DRAW_PRIM_TRIANGLE_STRIP;
	desc.vs = d2d->vs;
	desc.fs = create_fs(d2d, &pipeline->info, generate, user);
	desc.inputLayout = &layout;
	if (pipeline->info.writeChannel == RASTER_DEPTH)
	{
		desc.depthStencil.depthTestEnabled = true;
		desc.depthStencil.depthWriteEnabled = true;
		desc.depthStencil.depthCompare = DRAW_CMP_ALWAYS;
	}
	else
		desc.blend.colorMask = 0xF;
	desc.uniformDesc = &draw2d_uniform_desc;
	desc.samplers = pipeline->info.samplers;
	desc.numSamplers = pipeline->info.numSamplers;
	pipeline->pipeline = draw_create_pipeline(d2d->draw, &desc, pipeline->info.tag);
	draw_drop(desc.fs);
	pipeline->failed = !pipeline->pipeline;
	return !pipeline->failed;
}

static void generate_known(const void *user, shader_writer_t *writer, Draw2DPipelineInfo *info)
{
	switch (*(const Draw2DShader *)user)
	{
	case DRAW2D_COPY_COLOR:
		GenerateDraw2DCopyColorFs(writer, info);
		break;
	case DRAW2D_COPY_DEPTH:
		GenerateDraw2DCopyDepthFs(writer, info);
		break;
	case DRAW2D_ENCODE_R16_TO_DEPTH:
		GenerateDraw2DEncodeDepthFs(writer, info);
		break;
	case DRAW2D_565_TO_DEPTH:
		GenerateDraw2D565ToDepthFs(writer, info);
		break;
	case DRAW2D_565_TO_DEPTH_DESWIZZLE:
		GenerateDraw2D565ToDepthDeswizzleFs(writer, info);
		break;
	case DRAW2D_COPY_COLOR_RECT2LIN:
	case DRAW2D_SHADERS:
		GenerateDraw2DCopyColorRect2LinFs(writer, info);
		break;
	}
}

const Draw2DPipeline *draw2d_pipeline(draw2d_t *d2d, Draw2DShader shader)
{
	Draw2DPipeline *pipeline = &d2d->pipelines[shader];

	if (!pipeline->pipeline)
	{
		if (pipeline->failed)
			return NULL;
		if (shader != DRAW2D_COPY_COLOR && shader != DRAW2D_COPY_COLOR_RECT2LIN && !d2d->draw->caps.fragmentShaderDepthWriteSupported)
			return NULL;
		if (!draw2d_create_pipeline(d2d, pipeline, generate_known, &shader))
			return NULL;
	}
	return pipeline;
}

static void generate_reinterpret(const void *user, shader_writer_t *writer, Draw2DPipelineInfo *info)
{
	const GEBufferFormat *formats = (const GEBufferFormat *)user;

	GenerateReinterpretFragmentShader(writer, formats[0], formats[1], info);
}

const Draw2DPipeline *draw2d_reinterpret_pipeline(draw2d_t *d2d, GEBufferFormat from, GEBufferFormat to, float *scaleFactorX)
{
	const bool from16 = IsBufferFormat16Bit(from), to16 = IsBufferFormat16Bit(to);
	GEBufferFormat formats[2];
	Draw2DPipeline *pipeline;

	/* From 16 bits the shader makes one pixel of two; to 16 bits it takes the upper or the lower half,
	 * by the lowest bit of X. */
	*scaleFactorX = from16 == to16 ? 1.0f : from16 ? 0.5f : 2.0f;
	if (from == to)
		return draw2d_pipeline(d2d, DRAW2D_COPY_COLOR);

	pipeline = &d2d->reinterpret[from][to];
	formats[0] = from;
	formats[1] = to;
	if (!pipeline->pipeline && (pipeline->failed || !draw2d_create_pipeline(d2d, pipeline, generate_reinterpret, formats)))
		return NULL;
	return pipeline;
}

static void generate_depal(const void *user, shader_writer_t *writer, Draw2DPipelineInfo *info)
{
	static const SamplerDef samplers[2] =
	{
		{ 0, "tex", true },
		{ 1, "pal", false }
	};
	const DepalShader shader = *(const DepalShader *)user;

	GenerateDepalFs(writer, shader);
	info->tag         = "depal";
	info->readChannel = RASTER_COLOR;
	if (shader == DEPAL_DEPTH16 || shader == DEPAL_DEPTH16_SWIZZLED || shader == DEPAL_DEPTH_565 || shader == DEPAL_DEPTH_565_SWIZZLED)
		info->readChannel = RASTER_DEPTH;
	info->writeChannel = RASTER_COLOR;
	info->samplers     = samplers;
	info->numSamplers  = 2;
}

const Draw2DPipeline *draw2d_palette_pipeline(draw2d_t *d2d, const DepalConfig *config)
{
	const Draw2DPipeline *pipeline = &d2d->palette[depal_shader_choose(d2d->draw->shaderLanguageDesc.shaderLanguage, config, &d2d->paletteUniforms)];

	return pipeline->pipeline ? pipeline : NULL;
}

void draw2d_make_pipelines(draw2d_t *d2d)
{
	float scale;
	int i;

	if (!d2d->draw)
		return;
	for (i = 0; i < DRAW2D_SHADERS; i++)
		draw2d_pipeline(d2d, (Draw2DShader)i);
	for (i = 0; i < 16; i++)
		draw2d_reinterpret_pipeline(d2d, (GEBufferFormat)(i >> 2), (GEBufferFormat)(i & 3), &scale);
	for (i = 0; i < DEPAL_SHADERS; i++)
	{
		const DepalShader shader = (DepalShader)i;

		if (!d2d->palette[i].pipeline && !d2d->palette[i].failed && depal_shader_exists(d2d->draw->shaderLanguageDesc.shaderLanguage, shader))
			draw2d_create_pipeline(d2d, &d2d->palette[i], generate_depal, &shader);
	}
}

static void set_vertex(Draw2DVertex *vertex, float x, float y, float u, float v)
{
	vertex->x = x;
	vertex->y = y;
	vertex->u = u;
	vertex->v = v;
}

void draw2d_blit(draw2d_t *d2d, const Draw2DPipeline *pipeline, float srcX1, float srcY1, float srcX2, float srcY2, float dstX1, float dstY1, float dstX2, float dstY2, float srcWidth, float srcHeight, float dstWidth, float dstHeight, bool linear, int scaleFactor)
{
	const float dx = 1.0f / dstWidth, dy = 1.0f / dstHeight;
	const float sx = 1.0f / srcWidth, sy = 1.0f / srcHeight;
	const bool half = d2d->draw->caps.requiresHalfPixelOffset;
	const float offx = half ? -dx : 0.0f, offy = half ? -dy : 0.0f;
	const float left = -1.0f + 2.0f * dx * dstX1 + offx, right = -1.0f + 2.0f * dx * dstX2 + offx;
	const float upper = -(1.0f - 2.0f * dy * dstY1) + offy, lower = -(1.0f - 2.0f * dy * dstY2) + offy;
	Draw2DVertex vertices[4];

	set_vertex(&vertices[0], left, upper, sx * srcX1, sy * srcY1);
	set_vertex(&vertices[1], right, upper, sx * srcX2, sy * srcY1);
	set_vertex(&vertices[2], left, lower, sx * srcX1, sy * srcY2);
	set_vertex(&vertices[3], right, lower, sx * srcX2, sy * srcY2);
	draw2d_strip(d2d, NULL, vertices, 4, linear, pipeline, srcWidth, srcHeight, scaleFactor);
}

void draw2d_strip(draw2d_t *d2d, DrawTexture *tex, const Draw2DVertex *vertices, int count, bool linear, const Draw2DPipeline *pipeline, float texW, float texH, int scaleFactor)
{
	DrawContext *draw = d2d->draw;
	Draw2DUB ub;

	/* Depth that is filtered is wrong. */
	if (pipeline->info.writeChannel == RASTER_DEPTH)
		linear = false;

	memset(&ub, 0, sizeof(ub));
	ub.texSizeX = tex ? (float)tex->width : texW;
	ub.texSizeY = tex ? (float)tex->height : texH;
	ub.scaleFactor = (float)scaleFactor;
	ub.palette = d2d->paletteUniforms;

	draw_bind_pipeline(draw, pipeline->pipeline);
	draw_set_uniforms(draw, &ub, sizeof(ub));
	/* The shaders take an array in Vulkan, which this isn't. */
	if (tex)
		draw_bind_texture(draw, 0, tex);
	draw_bind_sampler(draw, 0, linear ? d2d->linear : d2d->nearest);
	draw_vertices(draw, vertices, count);
	draw_invalidate(draw);
	gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE | DIRTY_VERTEXSHADER_STATE);
}

DrawPipeline *draw_create_fullscreen_pipeline(DrawContext *draw, const char *tag, const char *vs, const char *fs, const UniformBufferDesc *uniforms, const DepthStencilStateDesc *depthStencil, int colorMask)
{
	static const AttributeDesc position = { SEM_POSITION, DATA_FORMAT_R32G32_FLOAT, 0 };
	static const InputLayoutDesc layout = { 8, &position, 1 };
	DrawPipeline *pipeline;
	PipelineDesc desc;

	memset(&desc, 0, sizeof(desc));
	desc.prim = DRAW_PRIM_TRIANGLE_LIST;
	desc.vs = draw_create_shader(draw, SHADER_STAGE_VERTEX, vs, tag);
	desc.fs = draw_create_shader(draw, SHADER_STAGE_FRAGMENT, fs, tag);
	desc.inputLayout = &layout;
	if (depthStencil)
		desc.depthStencil = *depthStencil;
	desc.blend.colorMask = colorMask;
	desc.uniformDesc = uniforms;
	pipeline = draw_create_pipeline(draw, &desc, tag);
	draw_drop(desc.vs);
	draw_drop(desc.fs);
	return pipeline;
}

void draw_fullscreen(DrawContext *draw)
{
	static const float positions[6] =
	{
		0.0f, 0.0f,
		1.0f, 0.0f,
		0.0f, 1.0f
	};

	draw_vertices(draw, positions, 3);
}
