#include <retro_posix_source.h>

#include <retro_miscellaneous.h>

#include "Common/GPU/thin3d.h"
#include "Common/LogC.h"

void draw_object_init(DrawObject *object, void (*destroy)(DrawObject *object))
{
	retro_atomic_int_init(&object->refs, 1);
	object->destroy = destroy;
}

void draw_object_addref(DrawObject *object)
{
	retro_atomic_fetch_add_int(&object->refs, 1);
}

bool draw_object_release(DrawObject *object)
{
	if (retro_atomic_fetch_sub_int(&object->refs, 1) != 1)
		return false;
	object->destroy(object);
	return true;
}

static const UniformDesc vsUniforms[] =
{
	{ "WorldViewProj", 0, -1, UNIFORM_MATRIX4X4, 0 },
	{ "TintSaturation", 4, -1, UNIFORM_FLOAT2, 64 }
};

const UniformBufferDesc vsTexColBufDesc = { sizeof(VsTexColUB), vsUniforms, ARRAY_SIZE(vsUniforms) };

DrawShader *draw_create_shader(DrawContext *draw, ShaderStage stage, const char *code, const char *tag)
{
	return draw->ops->create_shader(draw, stage, draw->shaderLanguageDesc.shaderLanguage, code, tag);
}

bool draw_create_presets(DrawContext *draw)
{
	const bool tint = !(draw->bugs & GPU_BUG_RASPBERRY_SHADER_COMP_HANG);
	char code[PRESET_SHADER_SIZE];
	int i;

	INFO_LOG(LOG_G3D, "Creating thin3d preset shaders...");
	for (i = 0; i < VS_MAX_PRESET; i++)
	{
		GeneratePresetVs(code, &draw->shaderLanguageDesc, (VertexShaderPreset)i, tint);
		draw->vsPresets[i] = draw_create_shader(draw, SHADER_STAGE_VERTEX, code, "thin3d");
		if (!draw->vsPresets[i])
		{
			WARN_LOG(LOG_G3D, "Failed to create vertex shader preset %d", i);
			return false;
		}
	}
	for (i = 0; i < FS_MAX_PRESET; i++)
	{
		GeneratePresetFs(code, &draw->shaderLanguageDesc, (FragmentShaderPreset)i);
		draw->fsPresets[i] = draw_create_shader(draw, SHADER_STAGE_FRAGMENT, code, "thin3d");
		if (!draw->fsPresets[i])
		{
			WARN_LOG(LOG_G3D, "Failed to create fragment shader preset %d", i);
			return false;
		}
	}
	return true;
}

void draw_destroy_presets(DrawContext *draw)
{
	int i;

	for (i = 0; i < VS_MAX_PRESET; i++)
		draw_drop(draw->vsPresets[i]);
	for (i = 0; i < FS_MAX_PRESET; i++)
		draw_drop(draw->fsPresets[i]);
}

void draw_destroy(DrawContext *draw)
{
	if (draw)
		draw->ops->destroy(draw);
}

DrawSampler *draw_create_simple_sampler(DrawContext *draw, DrawFilter filter)
{
	SamplerStateDesc desc;

	memset(&desc, 0, sizeof(desc));
	desc.magFilter = filter;
	desc.minFilter = filter;
	desc.mipFilter = filter;
	desc.wrapU = DRAW_WRAP_CLAMP_TO_EDGE;
	desc.wrapV = DRAW_WRAP_CLAMP_TO_EDGE;
	desc.wrapW = DRAW_WRAP_CLAMP_TO_EDGE;
	return draw_create_sampler(draw, &desc);
}

DrawFramebuffer *draw_new_framebuffer(DrawContext *draw, int width, int height, int layers, int multiSampleLevel, bool z_stencil, const char *tag)
{
	FramebufferDesc desc;

	desc.width = width;
	desc.height = height;
	desc.depth = 1;
	desc.numLayers = layers;
	desc.multiSampleLevel = multiSampleLevel;
	desc.z_stencil = z_stencil;
	desc.tag = tag;
	return draw_create_framebuffer(draw, &desc);
}

void draw_bind_target(DrawContext *draw, DrawFramebuffer *fbo, DrawLoad color, DrawLoad depth, DrawLoad stencil, const char *tag)
{
	RenderPassInfo info;

	info.color = color;
	info.depth = depth;
	info.stencil = stencil;
	info.clearColor = 0;
	info.clearDepth = 0.0f;
	info.clearStencil = 0;
	draw_bind_target_info(draw, fbo, &info, tag);
}

void draw_set_viewport_rect(DrawContext *draw, float x, float y, float w, float h)
{
	DrawViewport viewport;

	viewport.TopLeftX = x;
	viewport.TopLeftY = y;
	viewport.Width = w;
	viewport.Height = h;
	viewport.MinDepth = 0.0f;
	viewport.MaxDepth = 1.0f;
	draw_set_viewport(draw, &viewport);
}

void draw_stop_threads(DrawContext *draw)
{
	if (draw->ops->stop_threads)
		draw->ops->stop_threads(draw);
}

void draw_start_threads(DrawContext *draw)
{
	if (draw->ops->start_threads)
		draw->ops->start_threads(draw);
}

int draw_start_read(DrawContext *draw, DrawFramebuffer *src, int x, int y, int w, int h, const char *tag)
{
	return draw->ops->start_read && src ? draw->ops->start_read(draw, src, x, y, w, h, tag) : 0;
}

bool draw_read_done(DrawContext *draw, int read)
{
	return draw->ops->read_done(draw, read);
}

bool draw_finish_read(DrawContext *draw, int read, DataFormat format, void *pixels, int pixelStride, bool *interrupted)
{
	*interrupted = false;
	return draw->ops->finish_read(draw, read, format, pixels, pixelStride, interrupted);
}

bool draw_video_import_supported(DrawContext *draw)
{
	return draw->ops->video_import && draw->ops->video_import(draw);
}

bool draw_video_begin_access(DrawContext *draw)
{
	return draw->ops->video_begin_access && draw->ops->video_begin_access(draw);
}

void draw_video_end_access(DrawContext *draw, bool temporaryFrame)
{
	if (draw->ops->video_end_access)
		draw->ops->video_end_access(draw, temporaryFrame);
}

DrawTexture *draw_video_import_frame(DrawContext *draw, const struct video_hw_frame *frame)
{
	return draw->ops->video_import_frame ? draw->ops->video_import_frame(draw, frame) : NULL;
}

bool draw_video_read(DrawContext *draw, DrawTexture *texture, u8 *pixels, int stride)
{
	return draw->ops->video_read && draw->ops->video_read(draw, texture, pixels, stride);
}

bool draw_video_read_planes(DrawContext *draw, DrawTexture *texture, u8 *pixels, int stride)
{
	return draw->ops->video_read_planes && draw->ops->video_read_planes(draw, texture, pixels, stride);
}

bool draw_video_defer_close(DrawContext *draw, void (*close)(void *decoder), void *decoder)
{
	return draw->ops->video_defer_close && draw->ops->video_defer_close(draw, close, decoder);
}
