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

#include <retro_miscellaneous.h>

#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/LogC.h"
#include "Common/LogOnce.h"
#include "GPU/Common/Draw2DShaders.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/ShaderBindings.h"
#include "GPU/Common/GPUStateUtils.h"

typedef struct DepthUB
{
	float u_depthShift[4];
	float u_depthTo8[4];
} DepthUB;

static const UniformDesc depthUniformDescs[] = {
	{ "u_depthShift", -1, 0, UNIFORM_FLOAT4, 0 },
	{ "u_depthTo8", -1, 1, UNIFORM_FLOAT4, 16 },
};

static const UniformBufferDesc depthUBDesc = { sizeof(DepthUB), depthUniformDescs, 2 };

static bool can_read_depth(const framebuffer_manager_t *m)
{
	if (gl_extensions.IsGLES)
		return gl_extensions.OES_packed_depth_stencil && (gl_extensions.OES_depth_texture || gl_extensions.GLES3);
	/* Not Direct3D 9, where a depth buffer is no texture: the game's own depth in memory stays. */
	return m->draw->caps.textureDepthSupported;
}

void fbm_make_depth_pipeline(framebuffer_manager_t *m)
{
	const ShaderLanguageDesc *language = &m->draw->shaderLanguageDesc;
	char fs[READBACK_SHADER_SIZE];
	char vs[READBACK_SHADER_SIZE];
	shader_writer_t writer;

	if (m->depthReadbackPipeline || !can_read_depth(m))
		return;
	shader_writer_init(&writer, fs, language, SHADER_STAGE_FRAGMENT, NULL, 0, 0);
	GenerateDepthDownloadFs(&writer);
	shader_writer_init(&writer, vs, language, SHADER_STAGE_VERTEX, NULL, 0, 0);
	GenerateDepthDownloadVs(&writer);
	m->depthReadbackPipeline = draw_create_fullscreen_pipeline(m->draw, "depth_dl", vs, fs, &depthUBDesc, NULL, 0xF);
	if (!m->depthReadbackSampler)
		m->depthReadbackSampler = draw_create_simple_sampler(m->draw, DRAW_FILTER_NEAREST);
}

bool fbm_read_depth(framebuffer_manager_t *m, DrawFramebuffer *fbo, int x, int y, int w, int h, uint16_t *pixels, int pixelsStride, int destW, int destH, DrawReadback mode)
{
	float scaleX;
	float scaleY;
	bool useColorPath;

	if (!fbo)
	{
		ERROR_LOG_ONCE(vfbfbozero, LOG_sceGe, "ReadbackDepthbufferSync: bad fbo");
		return false;
	}
	if (!can_read_depth(m))
		return false;

	/* Float or RGBA: always 4 bytes a pixel */
	if (m->depthReadbackPixels < (u32)(destW * destH))
	{
		free(m->depthReadback);
		m->depthReadbackPixels = 0;
		m->depthReadback = (u32 *)malloc(destW * destH * sizeof(u32));
		if (!m->depthReadback)
			return false;
		m->depthReadbackPixels = destW * destH;
	}

	scaleX = (float)destW / w;
	scaleY = (float)destH / h;

	useColorPath = gl_extensions.IsGLES || scaleX != 1.0f || scaleY != 1.0f;
	if (useColorPath)
	{
		DrawFramebuffer *blitFBO;
		DrawViewport viewport;
		DepthUB ub;
		/* A float in four bytes of color */
		static const float shifts[] = { 16777215.0f, 16777215.0f / 256.0f, 16777215.0f / 65536.0f, 16777215.0f / 16777216.0f };
		int i;

		fbm_make_depth_pipeline(m);

		blitFBO = fbm_temp_fbo(m, TEMP_FBO_Z_COPY, fbo->width * scaleX, fbo->height * scaleY);
		draw_bind_target(m->draw, blitFBO, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, "ReadbackDepthbufferSync");
		/* The whole fbo is drawn, so the viewport has to cover all of it at the destination scale. Not just
		 * destW x destH, which would squeeze it whenever the read rectangle is smaller than the fbo. */
		memset(&viewport, 0, sizeof(viewport));
		viewport.Width = fbo->width * scaleX;
		viewport.Height = fbo->height * scaleY;
		viewport.MaxDepth = 1.0f;
		draw_set_viewport(m->draw, &viewport);
		draw_set_scissor(m->draw, 0, 0, fbo->width * scaleX, fbo->height * scaleY);

		draw_bind_framebuffer_texture(m->draw, fbo, TEX_SLOT_PSP_TEXTURE, DRAW_ASPECT_DEPTH, 0);
		draw_bind_sampler(m->draw, TEX_SLOT_PSP_TEXTURE, m->depthReadbackSampler);

		/* We must bind the program after starting the render pass. */
		draw_bind_pipeline(m->draw, m->depthReadbackPipeline);

		memcpy(ub.u_depthShift, shifts, sizeof(shifts));
		for (i = 0; i < 4; i++)
			ub.u_depthTo8[i] = 1.0f / 255.0f;

		draw_set_uniforms(m->draw, &ub, sizeof(ub));

		draw_fullscreen(m->draw);

		draw_read_framebuffer(m->draw, blitFBO, DRAW_ASPECT_COLOR, x * scaleX, y * scaleY, w * scaleX, h * scaleY, DATA_FORMAT_R8G8B8A8_UNORM, m->depthReadback, destW, mode, "ReadbackDepthbufferSync");

		texture_cache_forget_last(m->textureCache);
	}
	else
	{
		draw_read_framebuffer(m->draw, fbo, DRAW_ASPECT_DEPTH, x, y, w, h, DATA_FORMAT_D32F, m->depthReadback, w, mode, "ReadbackDepthbufferSync");
	}

	if (useColorPath)
	{
		/* In this case, we used the shader to apply depth scale factors.
		 * This can be SSE'd or NEON'd very efficiently, though ideally we would avoid this conversion by using R16_UNORM for readback. */
		uint16_t *dest = pixels;
		const u32 *packed32 = m->depthReadback;
		int yp;

		for (yp = 0; yp < destH; ++yp)
		{
			int xp;

			for (xp = 0; xp < destW; ++xp)
				dest[xp] = packed32[xp] & 0xFFFF;
			dest += pixelsStride;
			packed32 += destW;
		}
	}
	else
	{
		/* We downloaded float values directly in this case. */
		uint16_t *dest = pixels;
		const float *packedf = (const float *)m->depthReadback;
		int yp;

		for (yp = 0; yp < destH; ++yp)
		{
			int xp;

			for (xp = 0; xp < destW; ++xp)
				dest[xp] = (u16)MIN(MAX(65535.0f * packedf[xp], 0.0f), 65535.0f);
			dest += pixelsStride;
			packedf += destW;
		}
	}

	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
	return true;
}
