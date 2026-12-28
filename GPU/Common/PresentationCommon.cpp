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
#include <cmath>
#include <set>
#include <cstdint>
#include <cstring>
#include "Common/GPU/thin3d.h"

#include "Common/Log.h"
#include "Core/Config.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "GPU/Common/PresentationCommon.h"
#include "GPU/GPUState.h"

struct Vertex {
	float x, y, z;
	float u, v;
	uint32_t rgba;
};

// Where the picture goes in the frontend's: as large as it fits, in the middle.
void CalculateDisplayOutputRect(FRect *rc, float pixelWidth, float pixelHeight) {
	const float origRatio = 480.0f / 272.0f;
	const float frameRatio = pixelWidth / pixelHeight;
	float outW = pixelWidth;
	float outH = pixelHeight;

	if (origRatio > frameRatio) {
		outH = pixelWidth / origRatio;
	} else {
		outW = pixelHeight * origRatio;
	}

	// Ye olde 1080p hack: If the display aspect ratio is 16:9, cut off one line from the top and bottom.
	if (g_Config.bDisplayCropTo16x9 && fabsf(frameRatio - 16.0f / 9.0f) < 0.0001f) {
		outW *= 272.0f / 270.0f;
		outH *= 272.0f / 270.0f;
	}

	rc->x = floorf(pixelWidth * 0.5f - outW * 0.5f);
	rc->y = floorf(pixelHeight * 0.5f - outH * 0.5f);
	rc->w = floorf(outW);
	rc->h = floorf(outH);
}

PresentationCommon::PresentationCommon(Draw::DrawContext *draw) : draw_(draw) {
	CreateDeviceObjects();
}

PresentationCommon::~PresentationCommon() {
	DestroyDeviceObjects();
}

void PresentationCommon::DeviceLost() {
	DestroyDeviceObjects();
	draw_ = nullptr;
}

void PresentationCommon::DeviceRestore(Draw::DrawContext *draw) {
	draw_ = draw;
	CreateDeviceObjects();
}

Draw::Pipeline *PresentationCommon::CreatePipeline(std::vector<Draw::ShaderModule *> shaders, const UniformBufferDesc *uniformDesc) const {
	using namespace Draw;

	Semantic pos = SEM_POSITION;
	Semantic tc = SEM_TEXCOORD0;
	// TODO: Maybe get rid of color0.
	InputLayoutDesc inputDesc = {
		sizeof(Vertex),
		{
			{ pos, DataFormat::R32G32B32_FLOAT, 0 },
			{ tc, DataFormat::R32G32_FLOAT, 12 },
			{ SEM_COLOR0, DataFormat::R8G8B8A8_UNORM, 20 },
		},
	};

	InputLayout *inputLayout = draw_->CreateInputLayout(inputDesc);
	DepthStencilState *depth = draw_->CreateDepthStencilState({ false, false, Comparison::LESS });
	BlendState *blendstateOff = draw_->CreateBlendState({ false, 0xF });
	RasterState *rasterNoCull = draw_->CreateRasterState({});

	PipelineDesc pipelineDesc{ Primitive::TRIANGLE_STRIP, shaders, inputLayout, depth, blendstateOff, rasterNoCull, uniformDesc };
	Pipeline *pipeline = draw_->CreateGraphicsPipeline(pipelineDesc, "presentation");

	inputLayout->Release();
	depth->Release();
	blendstateOff->Release();
	rasterNoCull->Release();

	return pipeline;
}

void PresentationCommon::CreateDeviceObjects() {
	using namespace Draw;

	// Still hitting this somehow!
	_dbg_assert_(vdata_ == nullptr);

	// TODO: Could probably just switch to DrawUP, it's supported well by all backends now.
	vdata_ = draw_->CreateBuffer(sizeof(Vertex) * 4, BufferUsageFlag::DYNAMIC | BufferUsageFlag::VERTEXDATA);
	vdataValid_ = false;

	samplerNearest_ = draw_->CreateSamplerState({ TextureFilter::NEAREST, TextureFilter::NEAREST, TextureFilter::NEAREST, 0.0f, TextureAddressMode::CLAMP_TO_EDGE, TextureAddressMode::CLAMP_TO_EDGE, TextureAddressMode::CLAMP_TO_EDGE });
	samplerLinear_ = draw_->CreateSamplerState({ TextureFilter::LINEAR, TextureFilter::LINEAR, TextureFilter::LINEAR, 0.0f, TextureAddressMode::CLAMP_TO_EDGE, TextureAddressMode::CLAMP_TO_EDGE, TextureAddressMode::CLAMP_TO_EDGE });

	texColor_ = CreatePipeline({ draw_->GetVshaderPreset(VS_TEXTURE_COLOR_2D), draw_->GetFshaderPreset(FS_TEXTURE_COLOR_2D) }, &vsTexColBufDesc);
	texColorRBSwizzle_ = CreatePipeline({ draw_->GetVshaderPreset(VS_TEXTURE_COLOR_2D), draw_->GetFshaderPreset(FS_TEXTURE_COLOR_2D_RB_SWIZZLE) }, &vsTexColBufDesc);

}

template <typename T>
static void DoRelease(T *&obj) {
	if (obj)
		obj->Release();
	obj = nullptr;
}

void PresentationCommon::DestroyDeviceObjects() {
	DoRelease(texColor_);
	DoRelease(texColorRBSwizzle_);
	DoRelease(samplerNearest_);
	DoRelease(samplerLinear_);
	DoRelease(vdata_);
	vdataValid_ = false;
	DoRelease(srcTexture_);
	DoRelease(srcFramebuffer_);

}

void PresentationCommon::SourceBlank() {
	DoRelease(srcTexture_);
	DoRelease(srcFramebuffer_);

	srcWidth_ = 0;
	srcHeight_ = 0;
}

// If texture == null, that means there's nothing to display, so we should show a black screen in CopyToOutput.
void PresentationCommon::SourceTexture(Draw::Texture *texture, int bufferWidth, int bufferHeight) {
	// AddRef before release and assign in case it's the same.
	texture->AddRef();

	DoRelease(srcTexture_);
	DoRelease(srcFramebuffer_);

	srcTexture_ = texture;
	srcWidth_ = bufferWidth;
	srcHeight_ = bufferHeight;
}

void PresentationCommon::SourceFramebuffer(Draw::Framebuffer *fb, int bufferWidth, int bufferHeight) {
	fb->AddRef();

	DoRelease(srcTexture_);
	DoRelease(srcFramebuffer_);

	srcFramebuffer_ = fb;
	srcWidth_ = bufferWidth;
	srcHeight_ = bufferHeight;
}

// Return value is if stereo binding succeeded.
void PresentationCommon::BindSource(int binding) {
	if (srcTexture_) {
		draw_->BindTexture(binding, srcTexture_);
	} else if (srcFramebuffer_) {
		draw_->BindFramebufferAsTexture(srcFramebuffer_, binding, Draw::Aspect::COLOR_BIT, 0);
	} else {
	}
}

void PresentationCommon::PrepareOutput(OutputFlags flags, float u0, float v0, float u1, float v1) {
	draw_->Invalidate(InvalidationFlags::CACHED_RENDER_STATE);

	outputFlags_ = flags;

	CalculateDisplayOutputRect(&rc_, (float)pixelWidth_, (float)pixelHeight_);

	if (!srcTexture_ && !srcFramebuffer_) {
		// Presenting blank. We still computed the output rectangle.
		return;
	}

	if (g_Config.iGPUBackend == GPU_BACKEND_DIRECT3D9) {
		rc_.x -= 0.5f;
		rc_.y -= 0.5f;
	}

	Vertex verts[4] = {
		{ rc_.x, rc_.y, 0, u0, v0, 0xFFFFFFFF }, // TL
		{ rc_.x + rc_.w, rc_.y, 0, u1, v0, 0xFFFFFFFF }, // TR
		{ rc_.x, rc_.y + rc_.h, 0, u0, v1, 0xFFFFFFFF }, // BL
		{ rc_.x + rc_.w, rc_.y + rc_.h, 0, u1, v1, 0xFFFFFFFF }, // BR
	};

	// Rescale X, Y to normalized coordinate system.
	float invDestW = 2.0f / pixelWidth_;
	float invDestH = 2.0f / pixelHeight_;
	for (int i = 0; i < 4; i++) {
		verts[i].x = verts[i].x * invDestW - 1.0f;
		verts[i].y = verts[i].y * invDestH - 1.0f;
	}

	if (flags & OutputFlags::PILLARBOX) {
		for (int i = 0; i < 4; i++) {
			// Looks about right.
			verts[i].x *= 0.75f;
		}
	}

	// Finally, we compensate the y vertex positions for the backbuffer for any flipping.
	if (flags & OutputFlags::BACKBUFFER_FLIPPED) {
		for (int i = 0; i < 4; i++) {
			verts[i].y = -verts[i].y;
		}
	}

	// Every backend keeps a buffer's contents after an update, so the same
	// layout as last time needs no copy or upload.
	static_assert(sizeof(verts) == sizeof(vdataContents_), "vdataContents_ holds the output quad");
	if (!vdataValid_ || memcmp(vdataContents_, verts, sizeof(verts)) != 0) {
		draw_->UpdateBuffer(vdata_, (const uint8_t *)verts, 0, sizeof(verts), Draw::UPDATE_DISCARD);
		memcpy(vdataContents_, verts, sizeof(verts));
		vdataValid_ = true;
	}
}

void PresentationCommon::CopyToOutput() {
	bool useNearest = outputFlags_ & OutputFlags::NEAREST;
	draw_->SetScissorRect(0, 0, pixelWidth_, pixelHeight_);

	if (!srcFramebuffer_ && !srcTexture_) {
		// Bound blank. We're done (although we could draw a black rectangle here).
		presentedThisFrame_ = true;
		return;
	}

	Draw::Pipeline *pipeline = (outputFlags_ & OutputFlags::RB_SWIZZLE) ? texColorRBSwizzle_ : texColor_;

	draw_->BindPipeline(pipeline);
	BindSource(0);
	Draw::VsTexColUB ub{};
	ub.WorldViewProj[0] = ub.WorldViewProj[5] = ub.WorldViewProj[10] = ub.WorldViewProj[15] = 1.0f;
	draw_->UpdateDynamicUniformBuffer(&ub, sizeof(ub));

	draw_->BindVertexBuffer(vdata_, 0);

	Draw::SamplerState *sampler = useNearest ? samplerNearest_ : samplerLinear_;
	draw_->BindSamplerStates(0, 1, &sampler);

	draw_->SetViewport(Draw::Viewport{ 0.0f, 0.0f, (float)pixelWidth_, (float)pixelHeight_, 0.0f, 1.0f });
	draw_->Draw(4, 0);

	DoRelease(srcFramebuffer_);
	DoRelease(srcTexture_);

	// Unbinds all textures and samplers too, needed since sometimes a MakePixelTexture is deleted etc.
	draw_->Invalidate(InvalidationFlags::CACHED_RENDER_STATE);

	presentedThisFrame_ = true;
}

void PresentationCommon::CalculateRenderResolution(int *width, int *height, int *scaleFactor) const {
	// In auto mode (zoom == 0), round up to an integer zoom factor for the render size.
	int zoom = g_Config.iInternalResolution;
	if (zoom == 0) {
		zoom = (g_CoreParameter.pixelWidth + 479) / 480;
	}
	if (zoom <= 1)
		zoom = 1;

	*width = 480 * zoom;
	*height = 272 * zoom;

	*scaleFactor = zoom;
}
