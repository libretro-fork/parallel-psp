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

#pragma once

#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/GPU/OpenGL/GLCommon.h"
#include "Common/GPU/OpenGL/GLRenderManager.h"
#include "Common/GPU/thin3d.h"
#include "GPU/Common/TextureRecycler.h"
#include "GPU/GPUState.h"
#include "GPU/Common/TextureCacheClass.h"

struct VirtualFramebuffer;
class ShaderManagerGLES;
class DrawEngineGLES;

class TextureCacheGLES : public TextureCacheClass {
public:
	TextureCacheGLES(DrawContext *draw, draw2d_t *draw2D);
	~TextureCacheGLES();

	void SetDrawEngine(DrawEngineGLES *td) {
		drawEngine_ = td;
	}

	void ForgetLastTexture() {
		lastBoundTexture_ = nullptr;
	}

	void OnStartFrame();
	void OnDeviceLost();
	void OnDeviceRestore();

	void BindTexture(TexCacheEntry *entry);

	void Unbind();
	void ReleaseTexture(TexCacheEntry *entry, bool reuse);

	void BindAsClutTexture(DrawTexture *tex, bool smooth);
	void *GetNativeTextureView(const TexCacheEntry *entry) const;

	void ApplySamplerByKey(const SamplerCacheKey &key);
	static DataFormat GetDestFormat(GETextureFormat format, GEPaletteFormat clutFormat) ;

	void BuildTexture(TexCacheEntry *const entry);

	GLRenderManager *render_;

	GLRTexture *lastBoundTexture_ = nullptr;

	// Single-level textures that were dropped, to upload into again: see TextureRecycler.h.
	TextureRecycler<GLRTexture> recycled_;

	DrawEngineGLES *drawEngine_;

	enum { INVALID_TEX = -1 };
};
