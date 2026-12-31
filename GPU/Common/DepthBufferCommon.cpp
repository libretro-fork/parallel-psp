// Copyright (c) 2012- PPSSPP Project.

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

#include <algorithm>

#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/LogOnce.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/Common/Draw2DShaders.h"

struct DepthUB {
	float u_depthShift[4];
	float u_depthTo8[4];
};

static const UniformDesc depthUniformDescs[] = {
	{ "u_depthShift", -1, 0, UNIFORM_FLOAT4, 0 },
	{ "u_depthTo8", -1, 1, UNIFORM_FLOAT4, 16 },
};

static const UniformBufferDesc depthUBDesc = { sizeof(DepthUB), depthUniformDescs, 2 };

static bool SupportsDepthTexturing() {
	if (gl_extensions.IsGLES) {
		return gl_extensions.OES_packed_depth_stencil && (gl_extensions.OES_depth_texture || gl_extensions.GLES3);
	}
	return gl_extensions.ARB_texture_float;
}

bool FramebufferManagerCommon::ReadbackDepthbuffer(DrawFramebuffer *fbo, int x, int y, int w, int h, uint16_t *pixels, int pixelsStride, int destW, int destH, DrawReadback mode) {

	if (!fbo) {
		ERROR_LOG_ONCE(vfbfbozero, Log::sceGe, "ReadbackDepthbufferSync: bad fbo");
		return false;
	}
	// Old desktop GL can download depth, but not upload.
	if (gl_extensions.IsGLES && !SupportsDepthTexturing()) {
		return false;
	}

	// Nor can Direct3D 9 where a depth buffer is no texture: the game's own depth in memory stays.
	if (!gl_extensions.IsGLES && !draw_->caps.textureDepthSupported) {
		return false;
	}

	// Pixel size always 4 here because we always request float or RGBA.
	const u32 bufSize = destW * destH * 4;
	if (!convBuf_ || convBufSize_ < bufSize) {
		delete[] convBuf_;
		convBuf_ = new u8[bufSize];
		convBufSize_ = bufSize;
	}

	float scaleX = (float)destW / w;
	float scaleY = (float)destH / h;

	bool useColorPath = gl_extensions.IsGLES || scaleX != 1.0f || scaleY != 1.0f;
	bool format16Bit = false;

	if (useColorPath) {
		if (!depthReadbackPipeline_) {
			const ShaderLanguageDesc &shaderLanguageDesc = draw_->shaderLanguageDesc;
			char depth_dl_fs[READBACK_SHADER_SIZE];
			char depth_dl_vs[READBACK_SHADER_SIZE];
			shader_writer_t writer;
			shader_writer_init(&writer, depth_dl_fs, &shaderLanguageDesc, SHADER_STAGE_FRAGMENT, nullptr, 0, 0);
			GenerateDepthDownloadFs(&writer);
			shader_writer_init(&writer, depth_dl_vs, &shaderLanguageDesc, SHADER_STAGE_VERTEX, nullptr, 0, 0);
			GenerateDepthDownloadVs(&writer);
			depthReadbackPipeline_ = draw_create_fullscreen_pipeline(draw_, "depth_dl", depth_dl_vs, depth_dl_fs, &depthUBDesc, nullptr, 0xF);
			depthReadbackSampler_ = draw_create_simple_sampler(draw_, DRAW_FILTER_NEAREST);
		}

		auto *blitFBO = GetTempFBO(TempFBO::Z_COPY, fbo->width * scaleX, fbo->height * scaleY);
		draw_bind_target(draw_, blitFBO, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, "ReadbackDepthbufferSync");
		// The whole fbo is drawn, so the viewport has to cover all of it at the destination scale. Not just
		// destW x destH, which would squeeze it whenever the read rectangle is smaller than the fbo.
		DrawViewport viewport = { 0.0f, 0.0f, fbo->width * scaleX, fbo->height * scaleY, 0.0f, 1.0f };
		draw_set_viewport(draw_, &viewport);
		draw_set_scissor(draw_, 0, 0, fbo->width * scaleX, fbo->height * scaleY);

		draw_bind_framebuffer_texture(draw_, fbo, TEX_SLOT_PSP_TEXTURE, DRAW_ASPECT_DEPTH, 0);
		draw_bind_sampler(draw_, TEX_SLOT_PSP_TEXTURE, depthReadbackSampler_);

		// We must bind the program after starting the render pass.
		draw_bind_pipeline(draw_, depthReadbackPipeline_);

		DepthUB ub{};

		// These are for packing a float in u8x4 colors. We should support more suitable readback formats on APIs that can do it.
		static constexpr float shifts[] = { 16777215.0f, 16777215.0f / 256.0f, 16777215.0f / 65536.0f, 16777215.0f / 16777216.0f };
		memcpy(ub.u_depthShift, shifts, sizeof(shifts));
		static constexpr float to8[] = { 1.0f / 255.0f, 1.0f / 255.0f, 1.0f / 255.0f, 1.0f / 255.0f };
		memcpy(ub.u_depthTo8, to8, sizeof(to8));

		draw_set_uniforms(draw_, &ub, sizeof(ub));

		draw_fullscreen(draw_);

		draw_read_framebuffer(draw_, blitFBO, DRAW_ASPECT_COLOR, x * scaleX, y * scaleY, w * scaleX, h * scaleY, DATA_FORMAT_R8G8B8A8_UNORM, convBuf_, destW, mode, "ReadbackDepthbufferSync");

		textureCache_->ForgetLastTexture();
		// TODO: Use 4444 (or better, R16_UNORM) so we can copy lines directly (instead of 32 -> 16 on CPU)?
		format16Bit = true;
	} else {
		draw_read_framebuffer(draw_, fbo, DRAW_ASPECT_DEPTH, x, y, w, h, DATA_FORMAT_D32F, convBuf_, w, mode, "ReadbackDepthbufferSync");
		format16Bit = false;
	}

	// TODO: Move this conversion into the backends.
	if (format16Bit) {
		// In this case, we used the shader to apply depth scale factors.
		// This can be SSE'd or NEON'd very efficiently, though ideally we would avoid this conversion by using R16_UNORM for readback.
		uint16_t *dest = pixels;
		const u32_le *packed32 = (u32_le *)convBuf_;
		for (int yp = 0; yp < destH; ++yp) {
			for (int xp = 0; xp < destW; ++xp) {
				dest[xp] = packed32[xp] & 0xFFFF;
			}
			dest += pixelsStride;
			packed32 += destW;
		}
	} else {
		// TODO: Apply this in the shader?  May have precision issues if it becomes important to match.
		// We downloaded float values directly in this case.
		uint16_t *dest = pixels;
		const float *packedf = (float *)convBuf_;
		for (int yp = 0; yp < destH; ++yp) {
			for (int xp = 0; xp < destW; ++xp) {
				dest[xp] = (u16)std::clamp(65535.0f * packedf[xp], 0.0f, 65535.0f);
			}
			dest += pixelsStride;
			packedf += destW;
		}
	}

	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
	return true;
}
