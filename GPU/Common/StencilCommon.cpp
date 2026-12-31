// Copyright (c) 2014- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#include "Common/GPU/Shader.h"
#include "Core/Config.h"
#include "GPU/Common/Draw2DShaders.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/TextureCacheCommon.h"

static u8 StencilBits5551(const u8 *ptr8, u32 numPixels) {
	const u32 *ptr = (const u32 *)ptr8;

	for (u32 i = 0; i < numPixels / 2; ++i) {
		if (ptr[i] & 0x80008000) {
			return 1;
		}
	}
	return 0;
}

static u8 StencilBits4444(const u8 *ptr8, u32 numPixels) {
	const u32 *ptr = (const u32 *)ptr8;
	u32 bits = 0;

	for (u32 i = 0; i < numPixels / 2; ++i) {
		bits |= ptr[i];
	}

	return ((bits >> 12) & 0xF) | (bits >> 28);
}

static u8 StencilBits8888(const u8 *ptr8, u32 numPixels) {
	const u32 *ptr = (const u32 *)ptr8;
	u32 bits = 0;

	for (u32 i = 0; i < numPixels; ++i) {
		bits |= ptr[i];
	}

	return bits >> 24;
}

static bool CheckStencilBits(const u8 *src, const VirtualFramebuffer *dstBuffer, int &values, u8 &usedBits) {
	switch (dstBuffer->fb_format) {
	case GE_FORMAT_565:
		// Well, this doesn't make much sense.
		return false;
	case GE_FORMAT_5551:
		usedBits = StencilBits5551(src, dstBuffer->fb_stride * dstBuffer->bufferHeight);
		values = 2;
		break;
	case GE_FORMAT_4444:
		usedBits = StencilBits4444(src, dstBuffer->fb_stride * dstBuffer->bufferHeight);
		values = 16;
		break;
	case GE_FORMAT_8888:
		usedBits = StencilBits8888(src, dstBuffer->fb_stride * dstBuffer->bufferHeight);
		values = 256;
		break;
	case GE_FORMAT_INVALID:
	case GE_FORMAT_DEPTH16:
	case GE_FORMAT_CLUT8:
		// Inconceivable.
		return false;
	}

	return true;
}

struct StencilUB {
	float stencilValue;
};

static const UniformDesc stencilUniforms[] = {
	{ "stencilValue", -1, 0, UNIFORM_FLOAT1, 0 },
};

static const UniformBufferDesc stencilUBDesc = { sizeof(StencilUB), stencilUniforms, 1 };

bool FramebufferManagerCommon::PerformWriteStencilFromMemory(u32 addr, int size, WriteStencil flags) {

	addr &= 0x3FFFFFFF;
	if (!MayIntersectFramebufferColor(addr)) {
		return false;
	}

	VirtualFramebuffer *dstBuffer = nullptr;
	for (size_t i = 0; i < vfbs_.size(); ++i) {
		VirtualFramebuffer *vfb = vfbs_[i];
		// TODO: Maybe we should broadcast to all?  Most of the time, there's only one.
		if (vfb->fb_address == addr && (!dstBuffer || dstBuffer->colorBindSeq < vfb->colorBindSeq)) {
			dstBuffer = vfb;
		}
	}
	if (!dstBuffer) {
		return false;
	}

	int values = 0;
	u8 usedBits = 0;
	bool useExportShader = draw_->caps.fragmentShaderStencilWriteSupported;

	const u8 *src = GetPointerOrException(addr);
	if (!src)
		return false;

	// Could skip this when doing useExportShader, but then we couldn't optimize usedBits == 0.
	if (!CheckStencilBits(src, dstBuffer, values, usedBits))
		return false;

	if (usedBits == 0) {
		if (flags & WriteStencil::STENCIL_IS_ZERO) {
			// Common when creating buffers, it's already 0.
			// We're done.
			return false;
		}

		// Otherwise, we can skip alpha in many cases, in which case we don't even use a shader.
		if (flags & WriteStencil::IGNORE_ALPHA) {
			if (dstBuffer->fbo) {
				draw_bind_target(draw_, dstBuffer->fbo, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, DRAW_LOAD_CLEAR, "WriteStencilFromMemory_Clear");
			}
			return true;
		}
	}

	textureCache_->ForgetLastTexture();

	if (!stencilWritePipeline_) {
		const ShaderLanguageDesc &shaderLanguageDesc = draw_->shaderLanguageDesc;

		char fsCode[READBACK_SHADER_SIZE];
		char vsCode[READBACK_SHADER_SIZE];
		GenerateStencilFs(fsCode, &shaderLanguageDesc, draw_->bugs, useExportShader);
		GenerateStencilVs(vsCode, &shaderLanguageDesc);

		DepthStencilStateDesc dsDesc{};
		dsDesc.stencilEnabled = true;
		dsDesc.stencil.compareOp = DRAW_CMP_ALWAYS;
		dsDesc.stencil.depthFailOp = DRAW_STENCIL_REPLACE;
		dsDesc.stencil.failOp = DRAW_STENCIL_REPLACE;
		dsDesc.stencil.passOp = DRAW_STENCIL_REPLACE;
		stencilWritePipeline_ = draw_create_fullscreen_pipeline(draw_, "stencil_upload", vsCode, fsCode, &stencilUBDesc, &dsDesc, 0x8);

		stencilWriteSampler_ = draw_create_simple_sampler(draw_, DRAW_FILTER_NEAREST);
	}

	// Fullscreen triangle coordinates.
	bool useBlit = draw_->caps.framebufferStencilBlitSupported;

	// Our fragment shader (and discard) is slow.  Since the source is 1x, we can stencil to 1x.
	// Then after we're done, we'll just blit it across and stretch it there. Not worth doing
	// if already at 1x size though, of course.
	if (dstBuffer->width == dstBuffer->renderWidth || !dstBuffer->fbo) {
		useBlit = false;
	}
	// The blit path doesn't set alpha, so we can't use it if that's needed.
	if (!(flags & WriteStencil::IGNORE_ALPHA)) {
		useBlit = false;
	}

	// Blitting to (or from) multisampled images is not allowed.
	if (dstBuffer->fbo && dstBuffer->fbo->multiSampleLevel != 0) {
		useBlit = false;
	}

	u16 w = useBlit ? dstBuffer->width : dstBuffer->renderWidth;
	u16 h = useBlit ? dstBuffer->height : dstBuffer->renderHeight;

	DrawFramebuffer *blitFBO = nullptr;
	if (useBlit) {
		blitFBO = GetTempFBO(TempFBO::STENCIL, w, h);
		draw_bind_target(draw_, blitFBO, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, DRAW_LOAD_CLEAR, "WriteStencilFromMemory_Blit");
	} else if (dstBuffer->fbo) {
		draw_bind_target(draw_, dstBuffer->fbo, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, DRAW_LOAD_CLEAR, "WriteStencilFromMemory_NoBlit");
	}

	DrawViewport viewport = { 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
	draw_set_viewport(draw_, &viewport);

	// TODO: Switch the format to a single channel format?
	DrawTexture *tex = MakePixelTexture(src, dstBuffer->fb_format, dstBuffer->fb_stride, dstBuffer->width, dstBuffer->height);
	if (!tex) {
		// Bad!
		return false;
	}

	draw_bind_texture(draw_, TEX_SLOT_PSP_TEXTURE, tex);
	draw_bind_sampler(draw_, TEX_SLOT_PSP_TEXTURE, stencilWriteSampler_);

	// We must bind the program after starting the render pass, and set the color mask after clearing.
	draw_set_scissor(draw_, 0, 0, w, h);
	draw_bind_pipeline(draw_, stencilWritePipeline_);

	if (useExportShader) {
		// We only need to do one pass if using an export shader.
		StencilUB ub{};
		draw_set_stencil(draw_, 0xFF, 0xFF, 0xFF);
		draw_set_uniforms(draw_, &ub, sizeof(ub));
		draw_fullscreen(draw_);
	} else {
		for (int i = 1; i < values; i += i) {
			if (!(usedBits & i)) {
				// It's already zero, let's skip it.
				continue;
			}
			StencilUB ub{};
			if (dstBuffer->fb_format == GE_FORMAT_4444) {
				draw_set_stencil(draw_, 0xFF, (i << 4) | i, 0xFF);
				ub.stencilValue = i * (16.0f / 255.0f);
			} else if (dstBuffer->fb_format == GE_FORMAT_5551) {
				draw_set_stencil(draw_, 0xFF, 0xFF, 0xFF);
				ub.stencilValue = i * (128.0f / 255.0f);
			} else {
				draw_set_stencil(draw_, 0xFF, i, 0xFF);
				ub.stencilValue = i * (1.0f / 255.0f);
			}
			draw_set_uniforms(draw_, &ub, sizeof(ub));
			draw_fullscreen(draw_);
		}
	}

	if (useBlit) {
		// Note that scissors don't affect blits on other APIs than OpenGL, so might want to try to get rid of this.
		draw_set_scissor(draw_, 0, 0, dstBuffer->renderWidth, dstBuffer->renderHeight);
		draw_blit_framebuffer(draw_, blitFBO, 0, 0, w, h, dstBuffer->fbo, 0, 0, dstBuffer->renderWidth, dstBuffer->renderHeight, DRAW_ASPECT_STENCIL, FB_BLIT_NEAREST, "WriteStencilFromMemory_Blit");
		RebindFramebuffer("RebindFramebuffer - Stencil");
	}

	draw_invalidate(draw_);
	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
	return true;
}
