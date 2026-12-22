// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/Data/Collections/Hashmaps.h"
#include "GPU/GPU.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/D3D12/psp_d3d12_game.h"

class FramebufferManagerD3D12;
class DrawEngineD3D12;

// The PSP's textures as textures of the device core: decoded on the CPU into
// the command list's upload memory. Texture replacement packs go through the
// common plan; scaling in compute shaders is not carried over from Vulkan.
class TextureCacheD3D12 : public TextureCacheCommon {
public:
	TextureCacheD3D12(Draw::DrawContext *draw, Draw2D *draw2D);
	~TextureCacheD3D12();

	void SetFramebufferManager(FramebufferManagerD3D12 *fbManager);
	void SetDrawEngine(DrawEngineD3D12 *drawEngine) { drawEngine_ = drawEngine; }

	void ForgetLastTexture() override {}
	bool GetCurrentTextureDebug(GPUDebugBuffer &buffer, int level, bool *isFramebuffer) override;
	void DeviceLost() override;
	void DeviceRestore(Draw::DrawContext *draw) override;

	// What the draw binds: the texture of the last apply, a framebuffer's included.
	void GetHandles(pd3d12_texture_t **texture, unsigned *sampler) const {
		*texture = texture_;
		*sampler = sampler_;
	}
	void *GetNativeTextureView(const TexCacheEntry *entry, bool flat) const override { return entry->texturePtr; }

protected:
	void BindTexture(TexCacheEntry *entry) override;
	void Unbind() override;
	void ReleaseTexture(TexCacheEntry *entry, bool delete_them) override;
	void BindAsClutTexture(Draw::Texture *tex, bool smooth) override;
	void ApplySamplerByKey(const SamplerCacheKey &key) override;
	void BoundFramebufferTexture() override;
	void BuildTexture(TexCacheEntry *const entry) override;

private:
	unsigned GetDestFormat(GETextureFormat format, GEPaletteFormat clutFormat) const;

	pd3d12_t *device_;
	DrawEngineD3D12 *drawEngine_ = nullptr;
	DenseHashMap<SamplerCacheKey, unsigned> samplers_;
	pd3d12_texture_t *texture_ = nullptr;
	unsigned sampler_ = 0;
};
