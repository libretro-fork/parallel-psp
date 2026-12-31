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

#include "Common/GPU/Shader.h"
#include "GPU/Common/Draw2DShaders.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/ShaderBindings.h"

static u8 StencilBits5551(const u8 *ptr8, u32 numPixels)
{
	const u32 *ptr = (const u32 *)ptr8;
	u32 i;

	for (i = 0; i < numPixels / 2; ++i)
		if (ptr[i] & 0x80008000)
			return 1;
	return 0;
}

static u8 StencilBits4444(const u8 *ptr8, u32 numPixels)
{
	const u32 *ptr = (const u32 *)ptr8;
	u32 bits = 0;
	u32 i;

	for (i = 0; i < numPixels / 2; ++i)
		bits |= ptr[i];

	return ((bits >> 12) & 0xF) | (bits >> 28);
}

static u8 StencilBits8888(const u8 *ptr8, u32 numPixels)
{
	const u32 *ptr = (const u32 *)ptr8;
	u32 bits = 0;
	u32 i;

	for (i = 0; i < numPixels; ++i)
		bits |= ptr[i];

	return bits >> 24;
}

static bool CheckStencilBits(const u8 *src, const VirtualFramebuffer *dstBuffer, int *values, u8 *usedBits)
{
	switch (dstBuffer->fb_format)
	{
	case GE_FORMAT_5551:
		*usedBits = StencilBits5551(src, dstBuffer->fb_stride * dstBuffer->bufferHeight);
		*values = 2;
		break;
	case GE_FORMAT_4444:
		*usedBits = StencilBits4444(src, dstBuffer->fb_stride * dstBuffer->bufferHeight);
		*values = 16;
		break;
	case GE_FORMAT_8888:
		*usedBits = StencilBits8888(src, dstBuffer->fb_stride * dstBuffer->bufferHeight);
		*values = 256;
		break;
	default:
		/* Inconceivable. */
		return false;
	}

	return true;
}

static const UniformDesc stencilUniforms[] = {
	{ "stencilValue", -1, 0, UNIFORM_FLOAT1, 0 },
};

static const UniformBufferDesc stencilUBDesc = { sizeof(float), stencilUniforms, 1 };

void fbm_make_stencil_pipeline(framebuffer_manager_t *m)
{
	const ShaderLanguageDesc *language = &m->draw->shaderLanguageDesc;
	char fs[READBACK_SHADER_SIZE];
	char vs[READBACK_SHADER_SIZE];
	DepthStencilStateDesc desc;

	if (m->stencilWritePipeline)
		return;
	GenerateStencilFs(fs, language, m->draw->bugs, m->draw->caps.fragmentShaderStencilWriteSupported);
	GenerateStencilVs(vs, language);

	memset(&desc, 0, sizeof(desc));
	desc.stencilEnabled = true;
	desc.stencil.compareOp = DRAW_CMP_ALWAYS;
	desc.stencil.depthFailOp = DRAW_STENCIL_REPLACE;
	desc.stencil.failOp = DRAW_STENCIL_REPLACE;
	desc.stencil.passOp = DRAW_STENCIL_REPLACE;
	m->stencilWritePipeline = draw_create_fullscreen_pipeline(m->draw, "stencil_upload", vs, fs, &stencilUBDesc, &desc, 0x8);
	if (!m->stencilWriteSampler)
		m->stencilWriteSampler = draw_create_simple_sampler(m->draw, DRAW_FILTER_NEAREST);
}

bool fbm_write_stencil(framebuffer_manager_t *m, u32 addr, int flags)
{
	VirtualFramebuffer *dstBuffer;
	size_t i;
	int values;
	u8 usedBits;
	bool useExportShader;
	const u8 *src;
	bool useBlit;
	u16 w;
	u16 h;
	DrawFramebuffer *blitFBO;
	DrawViewport viewport;
	DrawTexture *tex;

	addr &= 0x3FFFFFFF;
	if (!fbm_may_intersect(m, addr))
		return false;

	dstBuffer = NULL;
	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *vfb = m->vfbs[i];

		if (vfb->fb_address == addr && (!dstBuffer || dstBuffer->colorBindSeq < vfb->colorBindSeq))
			dstBuffer = vfb;
	}
	if (!dstBuffer)
		return false;

	values = 0;
	usedBits = 0;
	useExportShader = m->draw->caps.fragmentShaderStencilWriteSupported;

	src = GetPointerOrException(addr);
	if (!src)
		return false;

	/* Could skip this when doing useExportShader, but then we couldn't optimize usedBits == 0. */
	if (!CheckStencilBits(src, dstBuffer, &values, &usedBits))
		return false;

	if (usedBits == 0)
	{
		if (flags & WRITE_STENCIL_IS_ZERO)
		{
			/* Common when creating buffers, it's already 0.
			 * We're done. */
			return false;
		}

		/* Otherwise, we can skip alpha in many cases, in which case we don't even use a shader. */
		if (flags & WRITE_STENCIL_IGNORE_ALPHA)
		{
			if (dstBuffer->fbo)
				draw_bind_target(m->draw, dstBuffer->fbo, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, DRAW_LOAD_CLEAR, "WriteStencilFromMemory_Clear");
			return true;
		}
	}

	texture_cache_forget_last(m->textureCache);

	fbm_make_stencil_pipeline(m);

	/* Fullscreen triangle coordinates. */
	useBlit = m->draw->caps.framebufferStencilBlitSupported;

	/* Our fragment shader (and discard) is slow.  Since the source is 1x, we can stencil to 1x.
	 * Then after we're done, we'll just blit it across and stretch it there. Not worth doing
	 * if already at 1x size though, of course. */
	if (dstBuffer->width == dstBuffer->renderWidth || !dstBuffer->fbo)
		useBlit = false;
	/* The blit path doesn't set alpha, so we can't use it if that's needed. */
	if (!(flags & WRITE_STENCIL_IGNORE_ALPHA))
		useBlit = false;

	/* Blitting to (or from) multisampled images is not allowed. */
	if (dstBuffer->fbo && dstBuffer->fbo->multiSampleLevel != 0)
		useBlit = false;

	w = useBlit ? dstBuffer->width : dstBuffer->renderWidth;
	h = useBlit ? dstBuffer->height : dstBuffer->renderHeight;

	blitFBO = NULL;
	if (useBlit)
	{
		blitFBO = fbm_temp_fbo(m, TEMP_FBO_STENCIL, w, h);
		draw_bind_target(m->draw, blitFBO, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, DRAW_LOAD_CLEAR, "WriteStencilFromMemory_Blit");
	}
	else if (dstBuffer->fbo)
	{
		draw_bind_target(m->draw, dstBuffer->fbo, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, DRAW_LOAD_CLEAR, "WriteStencilFromMemory_NoBlit");
	}

	memset(&viewport, 0, sizeof(viewport));
	viewport.Width = (float)w;
	viewport.Height = (float)h;
	viewport.MaxDepth = 1.0f;
	draw_set_viewport(m->draw, &viewport);

	tex = fbm_pixel_texture(m, src, dstBuffer->fb_format, dstBuffer->fb_stride, dstBuffer->width, dstBuffer->height);
	if (!tex)
	{
		/* Bad! */
		return false;
	}

	draw_bind_texture(m->draw, TEX_SLOT_PSP_TEXTURE, tex);
	draw_bind_sampler(m->draw, TEX_SLOT_PSP_TEXTURE, m->stencilWriteSampler);

	/* We must bind the program after starting the render pass, and set the color mask after clearing. */
	draw_set_scissor(m->draw, 0, 0, w, h);
	draw_bind_pipeline(m->draw, m->stencilWritePipeline);

	if (useExportShader)
	{
		/* We only need to do one pass if using an export shader. */
		const float value = 0.0f;

		draw_set_stencil(m->draw, 0xFF, 0xFF, 0xFF);
		draw_set_uniforms(m->draw, &value, sizeof(value));
		draw_fullscreen(m->draw);
	}
	else
	{
		int i;

		for (i = 1; i < values; i += i)
		{
			float value;

			if (!(usedBits & i))
			{
				/* It's already zero, let's skip it. */
				continue;
			}

			if (dstBuffer->fb_format == GE_FORMAT_4444)
			{
				draw_set_stencil(m->draw, 0xFF, (i << 4) | i, 0xFF);
				value = i * (16.0f / 255.0f);
			}
			else if (dstBuffer->fb_format == GE_FORMAT_5551)
			{
				draw_set_stencil(m->draw, 0xFF, 0xFF, 0xFF);
				value = i * (128.0f / 255.0f);
			}
			else
			{
				draw_set_stencil(m->draw, 0xFF, i, 0xFF);
				value = i * (1.0f / 255.0f);
			}
			draw_set_uniforms(m->draw, &value, sizeof(value));
			draw_fullscreen(m->draw);
		}
	}

	if (useBlit)
	{
		/* Note that scissors don't affect blits on other APIs than OpenGL, so might want to try to get rid of this. */
		draw_set_scissor(m->draw, 0, 0, dstBuffer->renderWidth, dstBuffer->renderHeight);
		draw_blit_framebuffer(m->draw, blitFBO, 0, 0, w, h, dstBuffer->fbo, 0, 0, dstBuffer->renderWidth, dstBuffer->renderHeight, DRAW_ASPECT_STENCIL, FB_BLIT_NEAREST, "WriteStencilFromMemory_Blit");
		fbm_rebind(m, "RebindFramebuffer - Stencil");
	}

	draw_invalidate(m->draw);
	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
	return true;
}
