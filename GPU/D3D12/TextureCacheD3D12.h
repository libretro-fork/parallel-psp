// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/Data/Collections/Hashmaps.h"
#include "GPU/GPU.h"
#include "GPU/Common/TextureCacheClass.h"
#include "GPU/D3D12/psp_d3d12_game.h"

class DrawEngineD3D12;

// The PSP's textures as textures of the device core: decoded on the CPU into
// the command list's upload memory. Texture replacement packs go through the
// common plan; scaling in compute shaders is not carried over from Vulkan.
class TextureCacheD3D12 : public TextureCacheClass {
public:
	TextureCacheD3D12(DrawContext *draw, draw2d_t *draw2D);
	~TextureCacheD3D12();

	void SetDrawEngine(DrawEngineD3D12 *drawEngine) { drawEngine_ = drawEngine; }

	void OnDeviceLost();
	void OnDeviceRestore();

	// What the draw binds: the texture of the last apply, a framebuffer's included.
	void GetHandles(pd3d12_texture_t **texture, unsigned *sampler) const {
		*texture = texture_;
		*sampler = sampler_;
	}
	void *GetNativeTextureView(const TexCacheEntry *entry) const { return entry->texture; }

	void BindTexture(TexCacheEntry *entry);
	void Unbind();
	void ReleaseTexture(TexCacheEntry *entry, bool reuse);
	void BindAsClutTexture(DrawTexture *tex, bool smooth);
	void ApplySamplerByKey(const SamplerCacheKey &key);
	void BoundFramebufferTexture();
	void BuildTexture(TexCacheEntry *const entry);

	unsigned GetDestFormat(GETextureFormat format, GEPaletteFormat clutFormat) const;

	pd3d12_t *device_;
	DrawEngineD3D12 *drawEngine_ = nullptr;
	DenseHashMap<SamplerCacheKey, unsigned> samplers_;
	pd3d12_texture_t *texture_ = nullptr;
	unsigned sampler_ = 0;
};
