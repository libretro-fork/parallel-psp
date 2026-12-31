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

#include <cstring>

#include "Common/Common.h"
#include "Common/Data/Convert/ColorConv.h"
#include "Common/MemoryUtil.h"
#include "Common/System/OSD.h"
#include "Common/GPU/OpenGL/GLRenderManager.h"

#include "Core/Config.h"

#include "GPU/ge_constants.h"
#include "GPU/GPUState.h"
#include "GPU/GPUDefinitions.h"
#include "GPU/GLES/TextureCacheGLES.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/TextureShaderCommon.h"
#include "GPU/Common/DrawEngineCommon.h"

TextureCacheGLES::TextureCacheGLES(DrawContext *draw, draw2d_t *draw2D)
	: TextureCacheClass(TextureCacheOps<TextureCacheGLES>::Table(), draw, draw2D) {
	reverseColors = true;
	render_ = (GLRenderManager *)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER);
}

TextureCacheGLES::~TextureCacheGLES() {
	texture_cache_clear(this, true);
	// Clear() left the single-level ones in the holder.
	if (render_)
		recycled_.DropAll([this](GLRTexture *gone) { render_->DeleteTexture(gone); });
}

void TextureCacheGLES::ReleaseTexture(TexCacheEntry *entry, bool reuse) {
	// Delete even when !reuse (device lost): the GLRTexture is a heap object that only the deleter
	// frees, and the deleter skips the GL calls itself once the context is gone.
	if (entry->texture && render_) {
		GLRTexture *tex = (GLRTexture *)entry->texture;
		// One with a single level is kept to be uploaded into again: see TextureRecycler.h. Its
		// GL object is specified anew by the upload. With mip levels, how many of them the next
		// texture loads would have to match as well, so those go.
		if (reuse && tex->numMips == 1 && tex->target == GL_TEXTURE_2D) {
			recycled_.Put(tex, tex->w * tex->h * 4, [this](GLRTexture *gone) { render_->DeleteTexture(gone); });
		} else {
			render_->DeleteTexture(tex);
		}
	}
	entry->texture = nullptr;
}

static DataFormat getClutDestFormat(GEPaletteFormat format) {
	switch (format) {
	case GE_CMODE_16BIT_ABGR4444:
		return DATA_FORMAT_R4G4B4A4_UNORM_PACK16;
	case GE_CMODE_16BIT_ABGR5551:
		return DATA_FORMAT_R5G5B5A1_UNORM_PACK16;
	case GE_CMODE_16BIT_BGR5650:
		return DATA_FORMAT_R5G6B5_UNORM_PACK16;
	case GE_CMODE_32BIT_ABGR8888:
		return DATA_FORMAT_R8G8B8A8_UNORM;
	}
	return DATA_FORMAT_UNDEFINED;
}

static constexpr GLuint MinFiltGL[8] = {
	GL_NEAREST,
	GL_LINEAR,
	GL_NEAREST,
	GL_LINEAR,
	GL_NEAREST_MIPMAP_NEAREST,
	GL_LINEAR_MIPMAP_NEAREST,
	GL_NEAREST_MIPMAP_LINEAR,
	GL_LINEAR_MIPMAP_LINEAR,
};

static constexpr GLuint MagFiltGL[2] = {
	GL_NEAREST,
	GL_LINEAR
};

void TextureCacheGLES::ApplySamplerByKey(const SamplerCacheKey &key) {
	if (gstate_c_use(GPU_USE_SAMPLER_LOD_CONTROL)) {
		float minLod = (float)key.minLevel / 256.0f;
		float maxLod = (float)key.maxLevel / 256.0f;
		float lodBias = (float)key.lodBias / 256.0f;
		render_->SetTextureLod(0, minLod, maxLod, lodBias);
	}

	// 1.0 means no anisotropic filtering. The queue runner clamps to the device maximum.
	float aniso = (key.flags & SAMPLER_ANISO) ? (float)(1 << g_Config.iAnisotropyLevel) : 1.0f;
	int minKey = (((key.flags & SAMPLER_MIP_ENABLE) != 0) << 2) | (((key.flags & SAMPLER_MIP_LINEAR) != 0) << 1) | (((key.flags & SAMPLER_MIN_LINEAR) != 0));
	render_->SetTextureSampler(0,
		(key.flags & SAMPLER_CLAMP_S) ? GL_CLAMP_TO_EDGE : GL_REPEAT, (key.flags & SAMPLER_CLAMP_T) ? GL_CLAMP_TO_EDGE : GL_REPEAT,
		(key.flags & SAMPLER_MAG_LINEAR) ? GL_LINEAR : GL_NEAREST, MinFiltGL[minKey], aniso);
}

void TextureCacheGLES::BindTexture(TexCacheEntry *entry) {
	if (!entry) {
		render_->BindTexture(0, nullptr);
		lastBoundTexture_ = nullptr;
		return;
	}
	if (entry->texture != lastBoundTexture_) {
		render_->BindTexture(0, (GLRTexture *)entry->texture);
		lastBoundTexture_ = (GLRTexture *)entry->texture;
	}
}

void TextureCacheGLES::Unbind() {
	render_->BindTexture(TEX_SLOT_PSP_TEXTURE, nullptr);
	ForgetLastTexture();
}

void TextureCacheGLES::BindAsClutTexture(DrawTexture *tex, bool smooth) {
	GLRTexture *glrTex = (GLRTexture *)draw_native_of(draw, DRAW_NATIVE_TEXTURE_VIEW, tex);
	render_->BindTexture(TEX_SLOT_CLUT, glrTex);
	render_->SetTextureSampler(TEX_SLOT_CLUT, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE, smooth ? GL_LINEAR : GL_NEAREST, smooth ? GL_LINEAR : GL_NEAREST, 0.0f);
}

void TextureCacheGLES::BuildTexture(TexCacheEntry *const entry) {
	BuildTexturePlan plan{};
	if (!texture_cache_prepare_build(this, &plan, entry)) {
		// We're screwed?
		return;
	}


	// GLES2 doesn't have support for a "Max lod" which is critical as PSP games often
	// don't specify mips all the way down. As a result, we either need to manually generate
	// the bottom few levels or rely on OpenGL's autogen mipmaps instead, which might not
	// be as good quality as the game's own (might even be better in some cases though).

	int tw = plan.createW;
	int th = plan.createH;

	DataFormat dstFmt = GetDestFormat(GETextureFormat(entry->format), gstate_clut_palette_format());
	if (plan.doReplace) {
		tw = plan.replaced->levels[plan.baseLevelSrc].full_width;
		th = plan.replaced->levels[plan.baseLevelSrc].full_height;
		dstFmt = texture_replaced_format(plan.replaced);
	} else if (plan.scaleFactor > 1) {
		dstFmt = DATA_FORMAT_R8G8B8A8_UNORM;
	} else if (plan.decodeToClut8) {
		dstFmt = DATA_FORMAT_R8_UNORM;
	}

	if (plan.depth == 1) {
		GLRTexture *kept = nullptr;
		if (plan.levelsToCreate == 1) {
			kept = recycled_.Take([&](const GLRTexture *tex) { return tex->w == tw && tex->h == th; });
		}
		entry->texture = kept ? kept : render_->CreateTexture(GL_TEXTURE_2D, tw, th, 1, plan.levelsToCreate);
	} else {
		_dbg_assert_(draw->caps.texture3DSupported);
		entry->texture = render_->CreateTexture(GL_TEXTURE_3D, tw, th, plan.depth, 1);
		// Set this together with creating the texture - it has to match the target of the object we
		// just created even if we bail out below, or the shader gets generated with a 2D sampler
		// for a 3D texture.
		entry->status |= TEX_STATUS_IS_3D;
	}

	// Apply some additional compatibility checks.
	if (plan.levelsToLoad > 1) {
		// Avoid PowerVR driver bug
		if (plan.w > 1 && plan.h > 1 && !(plan.h > plan.w && (draw->bugs & GPU_BUG_PVR_GENMIPMAP_HEIGHT_GREATER))) {  // Really! only seems to fail if height > width
			// It's ok to generate mipmaps beyond the loaded levels.
		} else {
			plan.levelsToCreate = plan.levelsToLoad;
		}
	} 

	if (!gstate_c_use(GPU_USE_SAMPLER_LOD_CONTROL)) {
		// If the mip chain is not full..
		if (plan.levelsToCreate != plan.maxPossibleLevels) {
			// We need to avoid creating mips at all, or generate them all - can't be incomplete
			// on this hardware (strict OpenGL rules).
			plan.levelsToCreate = 1;
			plan.levelsToLoad = 1;
			entry->status |= TEX_STATUS_NO_MIPS;
		}
	}

	if (plan.depth == 1) {
		for (int i = 0; i < plan.levelsToLoad; i++) {
			int srcLevel = i == 0 ? plan.baseLevelSrc : i;

			int mipWidth;
			int mipHeight;
			texture_plan_level_size(&plan, i, &mipWidth, &mipHeight);

			u8 *data = nullptr;
			int stride = 0;
			int dataSize;

			bool bc = false;

			if (plan.doReplace) {
				int blockSize = 0;
				if (DataFormatIsBlockCompressed(texture_replaced_format(plan.replaced), &blockSize)) {
					stride = mipWidth * 4;
					dataSize = plan.replaced->levels[i].full_size;
					bc = true;
				} else {
					int bpp = (int)DataFormatSizeInBytes(texture_replaced_format(plan.replaced));
					stride = mipWidth * bpp;
					dataSize = stride * mipHeight;
				}
			} else {
				int bpp = 0;
				if (plan.scaleFactor > 1) {
					bpp = 4;
				} else {
					bpp = (int)DataFormatSizeInBytes(dstFmt);
				}
				stride = mipWidth * bpp;
				dataSize = stride * mipHeight;
			}

			GLRAllocType allocType = GLRAllocType::FRAME;
			data = render_->AllocUploadData(dataSize);
			if (!data) {
				data = (u8 *)AllocateAlignedMemory(dataSize, 16);
				allocType = GLRAllocType::ALIGNED;
			}

			if (!data) {
				ERROR_LOG(Log::G3D, "Ran out of RAM trying to allocate a temporary texture upload buffer (%dx%d)", mipWidth, mipHeight);
				return;
			}

			texture_cache_load_level(this, entry, data, stride, &plan, srcLevel, dstFmt, TEX_DECODE_REVERSE_COLORS);

			// NOTE: TextureImage takes ownership of data, so we don't free it afterwards.
			render_->TextureImage((GLRTexture *)entry->texture, i, mipWidth, mipHeight, 1, dstFmt, data, allocType);
		}

		bool genMips = plan.levelsToCreate > plan.levelsToLoad;

		render_->FinalizeTexture((GLRTexture *)entry->texture, plan.levelsToLoad, genMips);
	} else {
		int bpp = (int)DataFormatSizeInBytes(dstFmt);
		int stride = bpp * (plan.w * plan.scaleFactor);
		int levelStride = stride * (plan.h * plan.scaleFactor);

		size_t dataSize = levelStride * plan.depth;
		GLRAllocType allocType = GLRAllocType::FRAME;
		u8 *data = render_->AllocUploadData(dataSize);
		if (!data) {
			data = (u8 *)AllocateAlignedMemory(dataSize, 16);
			allocType = GLRAllocType::ALIGNED;
		}
		if (!data) {
			ERROR_LOG(Log::G3D, "Ran out of RAM trying to allocate a temporary 3D texture upload buffer (%dx%dx%d)", plan.w, plan.h, plan.depth);
			return;
		}

		memset(data, 0, levelStride * plan.depth);
		u8 *p = data;

		for (int i = 0; i < plan.depth; i++) {
			texture_cache_load_level(this, entry, p, stride, &plan, i, dstFmt, TEX_DECODE_REVERSE_COLORS);
			p += levelStride;
		}

		render_->TextureImage((GLRTexture *)entry->texture, 0, plan.w * plan.scaleFactor, plan.h * plan.scaleFactor, plan.depth, dstFmt, data, allocType);

		render_->FinalizeTexture((GLRTexture *)entry->texture, 1, false);
	}

	if (plan.doReplace) {
		tex_entry_set_solid(entry, plan.replaced->solid);
	}
}

DataFormat TextureCacheGLES::GetDestFormat(GETextureFormat format, GEPaletteFormat clutFormat) {
	switch (format) {
	case GE_TFMT_CLUT4:
	case GE_TFMT_CLUT8:
	case GE_TFMT_CLUT16:
	case GE_TFMT_CLUT32:
		return getClutDestFormat(clutFormat);
	case GE_TFMT_4444:
		return DATA_FORMAT_R4G4B4A4_UNORM_PACK16;
	case GE_TFMT_5551:
		return DATA_FORMAT_R5G5B5A1_UNORM_PACK16;
	case GE_TFMT_5650:
		return DATA_FORMAT_R5G6B5_UNORM_PACK16;
	case GE_TFMT_8888:
	case GE_TFMT_DXT1:
	case GE_TFMT_DXT3:
	case GE_TFMT_DXT5:
	default:
		return DATA_FORMAT_R8G8B8A8_UNORM;
	}
}

void TextureCacheGLES::OnStartFrame() {
	recycled_.NextFrame();
	recycled_.DropOlderThan(recycled_.Frame() - recycled_.KEEP_FRAMES, [this](GLRTexture *gone) { render_->DeleteTexture(gone); });
}

void TextureCacheGLES::OnDeviceLost() {
	if (recycled_.Asked() > 0)
		INFO_LOG(Log::G3D, "%d single-level textures built, %d of them into the texture of a dropped one", recycled_.Asked(), recycled_.Taken());
	if (render_)
		recycled_.DropAll([this](GLRTexture *gone) { render_->DeleteTexture(gone); });
	render_ = nullptr;
}

void TextureCacheGLES::OnDeviceRestore() {
	render_ = (GLRenderManager *)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER);
}

void *TextureCacheGLES::GetNativeTextureView(const TexCacheEntry *entry) const {
	GLRTexture *tex = (GLRTexture *)entry->texture;
	return (void *)tex;
}
