// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstring>

#include "Common/Log.h"
#include "Common/GPU/thin3d.h"
#include "GPU/ge_constants.h"
#include "GPU/GPUState.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/D3D12/TextureCacheD3D12.h"
#include "GPU/D3D12/FramebufferManagerD3D12.h"
#include "GPU/D3D12/DrawEngineD3D12.h"

// DXGI_FORMAT
static constexpr unsigned FMT_RGBA8 = 28;
static constexpr unsigned FMT_R8 = 61;
static constexpr unsigned FMT_B5G6R5 = 85;
static constexpr unsigned FMT_B5G5R5A1 = 86;
static constexpr unsigned FMT_B4G4R4A4 = 115;
// D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(2, 1, 0, 3)
static constexpr unsigned MAPPING_BGRA = 2 | (1 << 3) | (0 << 6) | (3 << 9) | (1 << 12);

static Draw::DataFormat FromDXGI(unsigned fmt) {
	switch (fmt) {
	case FMT_B4G4R4A4: return Draw::DataFormat::A4R4G4B4_UNORM_PACK16;
	case FMT_B5G5R5A1: return Draw::DataFormat::A1R5G5B5_UNORM_PACK16;
	case FMT_B5G6R5: return Draw::DataFormat::R5G6B5_UNORM_PACK16;
	case FMT_R8: return Draw::DataFormat::R8_UNORM;
	default: return Draw::DataFormat::R8G8B8A8_UNORM;
	}
}

static unsigned ToDXGI(Draw::DataFormat fmt) {
	switch (fmt) {
	case Draw::DataFormat::BC1_RGBA_UNORM_BLOCK: return 71;
	case Draw::DataFormat::BC2_UNORM_BLOCK: return 74;
	case Draw::DataFormat::BC3_UNORM_BLOCK: return 77;
	case Draw::DataFormat::BC4_UNORM_BLOCK: return 80;
	case Draw::DataFormat::BC5_UNORM_BLOCK: return 83;
	case Draw::DataFormat::BC7_UNORM_BLOCK: return 98;
	default: return FMT_RGBA8;
	}
}

TextureCacheD3D12::TextureCacheD3D12(Draw::DrawContext *draw, Draw2D *draw2D)
	: TextureCacheCommon(draw, draw2D), samplers_(16) {
	device_ = (pd3d12_t *)draw->GetNativeObject(Draw::NativeObject::DEVICE_EX);
}

TextureCacheD3D12::~TextureCacheD3D12() {
	Clear(true);
}

void TextureCacheD3D12::DeviceLost() {
	TextureCacheCommon::DeviceLost();
	samplers_.Clear();
	texture_ = nullptr;
	sampler_ = 0;
	draw_ = nullptr;
	device_ = nullptr;
}

void TextureCacheD3D12::DeviceRestore(Draw::DrawContext *draw) {
	device_ = (pd3d12_t *)draw->GetNativeObject(Draw::NativeObject::DEVICE_EX);
	TextureCacheCommon::DeviceRestore(draw);
}

void TextureCacheD3D12::SetFramebufferManager(FramebufferManagerD3D12 *fbManager) {
	framebufferManager_ = fbManager;
}

void TextureCacheD3D12::ReleaseTexture(TexCacheEntry *entry, bool delete_them) {
	pd3d12_texture_t *texture = (pd3d12_texture_t *)entry->texturePtr;
	if (!texture)
		return;
	if (texture_ == texture)
		texture_ = nullptr;
	// (bound again from here before the next draw that samples)
	gstate_c.Dirty(DIRTY_TEXTURE_IMAGE);
	if (drawEngine_)
		drawEngine_->DirtyAllUBOs();
	if (device_)
		pd3d12_texture_release(device_, texture);
	entry->texturePtr = nullptr;
}

void TextureCacheD3D12::BindTexture(TexCacheEntry *entry) {
	if (!entry) {
		Unbind();
		return;
	}
	drawEngine_->SetDepalTexture(nullptr, false);
	texture_ = (pd3d12_texture_t *)entry->texturePtr;
}

void TextureCacheD3D12::Unbind() {
	texture_ = nullptr;
	sampler_ = 0;
}

void TextureCacheD3D12::BoundFramebufferTexture() {
	texture_ = (pd3d12_texture_t *)draw_->GetNativeObject(Draw::NativeObject::BOUND_TEXTURE0_IMAGEVIEW);
}

void TextureCacheD3D12::BindAsClutTexture(Draw::Texture *tex, bool smooth) {
	drawEngine_->SetDepalTexture((pd3d12_texture_t *)draw_->GetNativeObject(Draw::NativeObject::TEXTURE_VIEW, tex), smooth);
}

void TextureCacheD3D12::ApplySamplerByKey(const SamplerCacheKey &key) {
	unsigned id;
	if (samplers_.Get(key, &id)) {
		sampler_ = id;
		return;
	}
	// As GPU/Vulkan/TextureCacheVulkan.cpp's SamplerCache makes them.
	pd3d12_sampler_desc_t samp{};
	if (key.aniso) {
		samp.filter = 0x55;  // D3D12_FILTER_ANISOTROPIC
		samp.aniso = (uint8_t)(1 << key.anisoLevel);
	} else {
		samp.filter = (uint8_t)((key.minFilt ? 0x10 : 0) | (key.magFilt ? 0x4 : 0) | (key.mipFilt ? 0x1 : 0));
	}
	// D3D12_TEXTURE_ADDRESS_MODE: wrap 1, clamp 3.
	samp.address[0] = key.sClamp ? 3 : 1;
	samp.address[1] = key.tClamp ? 3 : 1;
	samp.address[2] = key.texture3d ? 3 : samp.address[0];
	samp.max_lod = key.maxLevel == 9 * 256 ? 1000.0f : (float)(int32_t)key.maxLevel * (1.0f / 256.0f);
	samp.min_lod = (float)(int32_t)key.minLevel * (1.0f / 256.0f);
	samp.lod_bias = (float)(int32_t)key.lodBias * (1.0f / 256.0f);
	id = pd3d12_sampler(device_, &samp);
	samplers_.Insert(key, id);
	sampler_ = id;
}

void TextureCacheD3D12::BuildTexture(TexCacheEntry *const entry) {
	BuildTexturePlan plan;
	if (!PrepareBuildTexture(plan, entry))
		return;

	unsigned dstFmt = GetDestFormat(GETextureFormat(entry->format), gstate.getClutPaletteFormat());
	if (plan.doReplace) {
		dstFmt = ToDXGI(plan.replaced->Format());
	} else if (plan.scaleFactor > 1 || plan.saveTexture) {
		dstFmt = FMT_RGBA8;
	} else if (plan.decodeToClut8) {
		dstFmt = FMT_R8;
	}

	int tw, th;
	plan.GetMipSize(0, &tw, &th);
	tw = std::min(tw, 16384);
	th = std::min(th, 16384);
	bool compressed = plan.doReplace && Draw::DataFormatIsBlockCompressed(plan.replaced->Format(), nullptr);
	if (compressed) {
		tw = (tw + 3) & ~3;
		th = (th + 3) & ~3;
	}
	int levels = plan.depth == 1 ? std::min(plan.levelsToCreate, plan.levelsToLoad) : 1;

	pd3d12_texture_desc_t desc{};
	desc.width = tw;
	desc.height = th;
	desc.depth = plan.depth;
	desc.mips = levels;
	desc.format = dstFmt;
	// The resource of a texture the cache dropped does for the next of the same shape: a palette
	// or texture that changes every frame makes none.
	desc.flags = plan.depth > 1 ? PD3D12_TEX_3D : PD3D12_TEX_RECYCLE;
	// The PSP's 16-bit texels have red in the low bits and Direct3D's blue: read swapped.
	if (dstFmt == FMT_B4G4R4A4 || dstFmt == FMT_B5G5R5A1 || dstFmt == FMT_B5G6R5)
		desc.mapping = MAPPING_BGRA;
	pd3d12_texture_t *texture = pd3d12_texture_create(device_, &desc);
	if (!texture) {
		ERROR_LOG(Log::G3D, "D3D12: no %dx%d texture", tw, th);
		return;
	}

	// Decoded straight into the command list's upload memory.
	Draw::DataFormat texFmt = FromDXGI(dstFmt);
	if (plan.depth == 1) {
		for (int i = 0; i < levels; i++) {
			int srcLevel = i == 0 ? plan.baseLevelSrc : i;
			int mipWidth, mipHeight;
			plan.GetMipSize(i, &mipWidth, &mipHeight);
			if (compressed) {
				mipWidth = (mipWidth + 3) & ~3;
				mipHeight = (mipHeight + 3) & ~3;
			}
			unsigned rowPitch = 0;
			u8 *data = (u8 *)pd3d12_texture_write(device_, texture, i, 0, 0, 0, mipWidth, mipHeight, 1, &rowPitch, nullptr);
			if (!data)
				break;
			LoadTextureLevel(*entry, data, 0, rowPitch, plan, srcLevel, texFmt, TexDecodeFlags{});
		}
	} else {
		unsigned rowPitch = 0, slicePitch = 0;
		u8 *data = (u8 *)pd3d12_texture_write(device_, texture, 0, 0, 0, 0, tw, th, plan.depth, &rowPitch, &slicePitch);
		for (int i = 0; data && i < plan.depth; i++)
			LoadTextureLevel(*entry, data + (size_t)slicePitch * i, 0, rowPitch, plan, i, texFmt, TexDecodeFlags{});
	}

	entry->texturePtr = texture;
	if (plan.depth > 1)
		entry->status |= TexStatus::IS_3D;
	if (levels == 1)
		entry->status |= TexStatus::NO_MIPS;
	else
		entry->status &= ~TexStatus::NO_MIPS;
	if (plan.doReplace)
		entry->SetAlphaStatus(plan.replaced->AlphaStatus());
}

unsigned TextureCacheD3D12::GetDestFormat(GETextureFormat format, GEPaletteFormat clutFormat) const {
	if (!gstate_c.Use(GPU_USE_16BIT_FORMATS))
		return FMT_RGBA8;
	switch (format) {
	case GE_TFMT_CLUT4:
	case GE_TFMT_CLUT8:
	case GE_TFMT_CLUT16:
	case GE_TFMT_CLUT32:
		switch (clutFormat) {
		case GE_CMODE_16BIT_ABGR4444: return FMT_B4G4R4A4;
		case GE_CMODE_16BIT_ABGR5551: return FMT_B5G5R5A1;
		case GE_CMODE_16BIT_BGR5650: return FMT_B5G6R5;
		default: return FMT_RGBA8;
		}
	case GE_TFMT_4444: return FMT_B4G4R4A4;
	case GE_TFMT_5551: return FMT_B5G5R5A1;
	case GE_TFMT_5650: return FMT_B5G6R5;
	default: return FMT_RGBA8;
	}
}

bool TextureCacheD3D12::GetCurrentTextureDebug(GPUDebugBuffer &buffer, int level, bool *isFramebuffer) {
	TextureApplyResult textureResult = ApplyTexture(false);
	if (textureResult.framebuffer) {
		*isFramebuffer = true;
		return GetFramebufferTextureDebug(textureResult.framebuffer, textureResult.framebufferTextureChannel, buffer);
	}
	const TexCacheEntry *entry = textureResult.texCacheEntry;
	pd3d12_texture_t *texture = entry ? (pd3d12_texture_t *)entry->texturePtr : nullptr;
	// (level 0 of an 8888 texture: what the device core reads back)
	unsigned w, h;
	if (!texture || level != 0 || GetDestFormat(GETextureFormat(entry->format), gstate.getClutPaletteFormat()) != FMT_RGBA8)
		return false;
	pd3d12_texture_size(texture, &w, &h);
	buffer.Allocate(w, h, GPU_DBG_FORMAT_8888);
	*isFramebuffer = false;
	return pd3d12_texture_read(device_, texture, 0, 0, 0, w, h, buffer.GetData(), w * 4);
}
