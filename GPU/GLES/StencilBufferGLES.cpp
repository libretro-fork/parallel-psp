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
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/GLES/FramebufferManagerGLES.h"

static constexpr const char * stencil_dl_fs = R"(
#ifdef GL_ES
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
#endif
#if __VERSION__ >= 130
#define varying in
#define texture2D texture
#define gl_FragColor fragColor0
out vec4 fragColor0;
#endif
varying vec2 v_texcoord;
lowp uniform usampler2D tex;
void main() {
  uint stencil = texture2D(tex, v_texcoord).r;
  float scaled = float(stencil) / 255.0;
  gl_FragColor = vec4(scaled, scaled, scaled, scaled);
}
)";

static constexpr const char * stencil_vs = R"(
#ifdef GL_ES
precision highp float;
#endif
#if __VERSION__ >= 130
#define attribute in
#define varying out
#endif
attribute vec2 a_position;
varying vec2 v_texcoord;
void main() {
  v_texcoord = a_position * 2.0;
  gl_Position = vec4(v_texcoord * 2.0 - vec2(1.0, 1.0), 0.0, 1.0);
}
)";

// Well, this is not depth, but it's depth/stencil related.
bool FramebufferManagerGLES::ReadbackStencilbuffer(DrawFramebuffer *fbo, int x, int y, int w, int h, uint8_t *pixels, int pixelsStride, DrawReadback mode) {

	if (!fbo) {
		ERROR_LOG_ONCE(vfbfbozero, Log::sceGe, "ReadbackStencilbufferSync: bad fbo");
		return false;
	}

	const bool useColorPath = gl_extensions.IsGLES;
	if (!useColorPath) {
		return draw_read_framebuffer(draw_, fbo, DRAW_ASPECT_STENCIL, x, y, w, h, DATA_FORMAT_S8, pixels, pixelsStride, DRAW_READBACK_BLOCK, "ReadbackStencilbufferSync");
	}

	// Unsupported below GLES 3.1 or without ARB_stencil_texturing.
	// OES_texture_stencil8 is related, but used to specify texture data.
	if ((gl_extensions.IsGLES && !gl_version_at_least(3, 1)) && !gl_extensions.ARB_stencil_texturing)
		return false;

	// Pixel size always 4 here because we always request RGBA back.
	const u32 bufSize = w * h * 4;
	if (!convBuf_ || convBufSize_ < bufSize) {
		delete[] convBuf_;
		convBuf_ = new u8[bufSize];
		convBufSize_ = bufSize;
	}

	if (!stencilReadbackPipeline_) {
		stencilReadbackPipeline_ = draw_create_fullscreen_pipeline(draw_, "stencil_dl", stencil_vs, stencil_dl_fs, nullptr, nullptr, 0xF);
		stencilReadbackSampler_ = draw_create_simple_sampler(draw_, DRAW_FILTER_NEAREST);
	}

	auto *blitFBO = GetTempFBO(TempFBO::Z_COPY, fbo->width, fbo->height);
	draw_bind_target(draw_, blitFBO, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, "ReadbackStencilbufferSync");
	DrawViewport viewport = { 0.0f, 0.0f, (float)fbo->width, (float)fbo->height, 0.0f, 1.0f };
	draw_set_viewport(draw_, &viewport);

	draw_bind_framebuffer_texture(draw_, fbo, TEX_SLOT_PSP_TEXTURE, DRAW_ASPECT_STENCIL, 0);
	draw_bind_sampler(draw_, TEX_SLOT_PSP_TEXTURE, stencilReadbackSampler_);

	// We must bind the program after starting the render pass.
	draw_set_scissor(draw_, x, y, w, h);
	draw_bind_pipeline(draw_, stencilReadbackPipeline_);

	draw_fullscreen(draw_);

	draw_read_framebuffer(draw_, blitFBO, DRAW_ASPECT_COLOR, x, y, w, h, DATA_FORMAT_R8G8B8A8_UNORM, convBuf_, w, mode, "ReadbackStencilbufferSync");

	textureCache_->ForgetLastTexture();

	// TODO: Use 1/4 width to write all values directly and skip CPU conversion?
	uint8_t *dest = pixels;
	const u32_le *packed32 = (u32_le *)convBuf_;
	for (int yp = 0; yp < h; ++yp) {
		for (int xp = 0; xp < w; ++xp) {
			dest[xp] = packed32[xp] & 0xFF;
		}
		dest += pixelsStride;
		packed32 += w;
	}

	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
	return true;
}
