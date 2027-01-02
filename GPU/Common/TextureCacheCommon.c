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

#include <stdlib.h>
#include <string.h>

#include <encodings/xxh32.h>
#include <encodings/xxh3.h>
#include <retro_math.h>
#include <retro_miscellaneous.h>

#include "Common/Data/Convert/ColorConv.h"
#include "Common/LogC.h"
#include "Common/LogOnce.h"
#include "Common/MemoryUtil.h"
#include "Core/CompatFlags.h"
#include "Core/Config.h"
#include "Core/HDRemaster.h"
#include "Core/HW/VideoMemory.h"
#include "Core/MemMapC.h"
#include "Core/Util/PPGeDraw.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/GPUC.h"
#include "GPU/GPUState.h"

/* How much of a replacement a frame may copy, whatever the host's speed */
#define REPLACEMENT_FRAME_BYTES (32 * 1024 * 1024)
#define TEXCACHE_MAX_TEXELS_SCALED (256 * 256)  /* per frame */
#define LARGEST_TEXTURE_SIZE (512 * 512 * 4)
#define MAX_SUBAREA_Y_OFFSET_SAFE 32
#define MAX_CLUT_OFFSET 4096
#define CLUT_BYTES 2048
#define ENTRIES_PER_BLOCK 64

/* Enough about a texture to match it to framebuffers */
typedef struct TextureDefinition {
	u32 addr;
	u16 bufw;
	u16 dim;
	GETextureFormat format;
} TextureDefinition;

typedef struct FramebufferMatchInfo {
	s16 xOffset;
	s16 yOffset;
	bool reinterpret;
	GEBufferFormat reinterpretTo;
} FramebufferMatchInfo;

typedef struct AttachCandidate {
	VirtualFramebuffer *fb;
	FramebufferMatchInfo match;
	RasterChannel channel;
	int relevancy;
} AttachCandidate;

static TextureApplyResult use_entry(texture_cache_t *tc, TexCacheEntry *entry, bool doBind);
static bool GetBestFramebufferCandidate(framebuffer_manager_t *fbm, const TextureDefinition *entry, AttachCandidate *bestCandidate);
static void decimate(texture_cache_t *tc, const TexCacheEntry *except, bool forcePressure);
static bool MatchFramebuffer(const TextureDefinition *entry, const VirtualFramebuffer *framebuffer, RasterChannel channel, bool useBufferedRendering, FramebufferMatchInfo *matchInfo);
static VirtualFramebuffer *set_framebuffer(texture_cache_t *tc, const AttachCandidate *candidate, RasterChannel *framebufferTextureChannel);
static void poll_replacement(texture_cache_t *tc, TexCacheEntry *entry, int *w, int *h, int *d);
static void convert_colors(void *dstBuf, const void *srcBuf, GETextureFormat fmt, int numPixels);
static bool decode_indexed(texture_cache_t *tc, u8 *out, int outPitch, int w, int h, int level, const u8 *texptr, int bytesPerIndex, int bufw, bool reverseColors, bool expandTo32Bit);
static const Draw2DPipeline *palette_pipeline(texture_cache_t *tc, GETextureFormat texFormat, GEBufferFormat bufferFormat, bool smoothed, u32 depthUpperBits)
{
	DepalConfig config;

	config.startPos = gstate_clut_index_start_pos();
	config.shift = gstate_clut_index_shift();
	config.mask = gstate_clut_index_mask();
	config.bufferFormat = bufferFormat;
	config.textureFormat = texFormat;
	config.smoothedDepal = smoothed;
	config.depthUpperBits = depthUpperBits;
	return draw2d_palette_pipeline(tc->draw2D, &config);
}

static void apply_framebuffer(texture_cache_t *tc, VirtualFramebuffer *framebuffer, GETextureFormat texFormat, RasterChannel channel);
static void apply_gpu_clut(texture_cache_t *tc, const TexCacheEntry *entry);

static int dim_width(u16 dim) { return 1 << (dim & 0xFF); }
static int dim_height(u16 dim) { return 1 << ((dim >> 8) & 0xFF); }

/* All of it in memory, not less as some places assume to be safe */
static u32 size_in_ram(const TexCacheEntry *entry)
{
	return (textureBitsPerPixel[entry->format] * entry->bufw * dim_height(entry->dim)) / 8;
}

/* An estimate of the GPU's memory. Replacements aren't taken into account. */
static u32 texture_bytes(const TexCacheEntry *entry)
{
	const bool half = entry->format == GE_TFMT_4444 || entry->format == GE_TFMT_5551 || entry->format == GE_TFMT_5650;

	return (half ? 2 : 4) << ((entry->dim & 0xF) + ((entry->dim >> 8) & 0xF));
}

static bool matches(const TexCacheEntry *entry, u16 dim, GETextureFormat format, u8 maxLevel)
{
	return entry->dim == dim && entry->format == format && entry->maxLevel == maxLevel;
}

static u64 cache_key(u32 addr, GETextureFormat format, u16 dim, u32 cluthash)
{
	const u64 key = ((u64)(addr & 0x3FFFFFFF) << 32) | dim;

	return IsClutFormat(format) ? key ^ cluthash : key;
}

/* The first that isn't less */
static size_t lower_bound(const TexCacheNode *nodes, u64 key)
{
	size_t first = 0;
	size_t count = RBUF_LEN(nodes);

	while (count)
	{
		const size_t half = count / 2;

		if (nodes[first + half].key < key)
		{
			first += half + 1;
			count -= half + 1;
		}
		else
			count = half;
	}
	return first;
}

/* -1 if there is none */
static int find(const TexCacheNode *nodes, u64 key)
{
	const size_t i = lower_bound(nodes, key);

	return i < RBUF_LEN(nodes) && nodes[i].key == key ? (int)i : -1;
}

static void insert(TexCacheNode **nodes, size_t at, u64 key, TexCacheEntry *entry)
{
	TexCacheNode *n = *nodes;
	const size_t count = RBUF_LEN(n);
	TexCacheNode node;

	node.key = key;
	node.entry = entry;
	RBUF_PUSH(n, node);
	*nodes = n;
	if (RBUF_LEN(n) == count)
		return;
	memmove(&n[at + 1], &n[at], (count - at) * sizeof(*n));
	n[at] = node;
}

static TexCacheEntry *new_entry(texture_cache_t *tc)
{
	TexCacheEntry *entry;

	if (!tc->unused)
	{
		TexCacheEntry *block = (TexCacheEntry *)calloc(ENTRIES_PER_BLOCK, sizeof(*block));
		int i;

		if (!block)
			return NULL;
		RBUF_PUSH(tc->blocks, block);
		for (i = 0; i < ENTRIES_PER_BLOCK; i++)
		{
			block[i].texture = tc->unused;
			tc->unused = &block[i];
		}
	}
	entry = tc->unused;
	tc->unused = (TexCacheEntry *)entry->texture;
	memset(entry, 0, sizeof(*entry));
	return entry;
}

static void drop_entry(texture_cache_t *tc, TexCacheEntry *entry, bool reuse)
{
	tc->ops->release(tc, entry, reuse);
	entry->texture = tc->unused;
	tc->unused = entry;
}

static void tex_buffer_fit(tex_buffer_t *buffer, size_t count)
{
	if (count <= buffer->count)
		return;
	FreeAlignedMemory(buffer->data);
	buffer->data = (u32 *)AllocateAlignedMemory(count * sizeof(u32), 16);
	buffer->count = buffer->data ? count : 0;
}

static bool is_fake_mipmap_change(void)
{
	return psp_compat_flags()->FakeMipmapChange && gstate_tex_level_mode() == GE_TEXLEVEL_MODE_CONST;
}

void texture_cache_forget_last(texture_cache_t *tc)
{
	if (tc->ops->forget_last)
		tc->ops->forget_last(tc);
}

void texture_plan_level_size(const BuildTexturePlan *plan, int level, int *w, int *h)
{
	if (plan->doReplace)
	{
		*w = plan->replaced->levels[level].full_width;
		*h = plan->replaced->levels[level].full_height;
		return;
	}
	/* The layers of a 3D texture are all of the same size. */
	*w = plan->depth == 1 ? plan->createW >> level : plan->createW;
	*h = plan->depth == 1 ? plan->createH >> level : plan->createH;
}

/* If a texture hasn't been seen for this many frames, get rid of it. */
#define TEXTURE_KILL_AGE 200
#define TEXTURE_SECOND_KILL_AGE 100
/* Used when there are multiple CLUT variants of a texture, to avoid blowing up memory. See #10418
 * We should change this to do shader-based palette expansion. */
#define TEXTURE_KILL_AGE_CLUT 6

#define TEXTURE_CLUT_VARIANTS_MIN 6

/* Try to be prime to other decimation intervals. */
#define TEXCACHE_DECIMATION_INTERVAL 13

#define TEXCACHE_MIN_PRESSURE 16 * 1024 * 1024 /* Total in VRAM */
#define TEXCACHE_SECOND_MIN_PRESSURE 4 * 1024 * 1024

static unsigned replacement_formats(DrawContext *draw)
{
	if (!draw) /* in tests */
		return 0;
	return (draw_format_support(draw, DATA_FORMAT_BC3_UNORM_BLOCK) ? REPLACED_HAS_BC123 : 0) |
		(draw_format_support(draw, DATA_FORMAT_BC7_UNORM_BLOCK) ? REPLACED_HAS_BC7 : 0) |
		(draw_format_support(draw, DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK) ? REPLACED_HAS_ETC2 : 0) |
		(draw_format_support(draw, DATA_FORMAT_ASTC_4x4_UNORM_BLOCK) ? REPLACED_HAS_ASTC : 0);
}

DataFormat texture_replaced_format(const replaced_texture_t *texture)
{
	switch (texture->format)
	{
	case REPLACED_BC1:
		return DATA_FORMAT_BC1_RGBA_UNORM_BLOCK;
	case REPLACED_BC2:
		return DATA_FORMAT_BC2_UNORM_BLOCK;
	case REPLACED_BC3:
		return DATA_FORMAT_BC3_UNORM_BLOCK;
	case REPLACED_BC7:
		return DATA_FORMAT_BC7_UNORM_BLOCK;
	case REPLACED_ETC2:
		return DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
	case REPLACED_ASTC:
		return DATA_FORMAT_ASTC_4x4_UNORM_BLOCK;
	default:
		return DATA_FORMAT_R8G8B8A8_UNORM;
	}
}

void texture_cache_init(texture_cache_t *tc, DrawContext *draw, draw2d_t *draw2D)
{
	const texture_cache_ops_t *ops = tc->ops;

	memset(tc, 0, sizeof(*tc));
	tc->ops = ops;
	tc->draw = draw;
	tc->draw2D = draw2D;
	tc->replacer = texture_replacer_new(replacement_formats(draw));
	tc->clutTextures.draw = draw;
	tc->decimationCounter = TEXCACHE_DECIMATION_INTERVAL;
	tc->clutLastFormat = 0xFFFFFFFF;
	tc->clutRenderAddress = 0xFFFFFFFF;

	/* A palette is 1 KB at most, although 2 KB are allowed in a hack. 1 KB of 16-bit colors are 2 KB in 32 bits.
	 * They are zeros, for games that don't load all of it. */
	tc->clutBufRaw = (u32 *)AllocateAlignedMemory(CLUT_BYTES * 3, 16);
	tc->clutBufConverted = tc->clutBufRaw + CLUT_BYTES / 4;
	tc->expandClut = tc->clutBufConverted + CLUT_BYTES / 4;
	memset(tc->clutBufRaw, 0, CLUT_BYTES * 3);
	tc->clutBuf = tc->clutBufConverted;
	tex_buffer_fit(&tc->unswizzled, 512 * 512);
}

void texture_cache_free(texture_cache_t *tc)
{
	size_t i;

	clut_cache_clear(&tc->clutTextures);
	FreeAlignedMemory(tc->clutBufRaw);
	FreeAlignedMemory(tc->unswizzled.data);
	FreeAlignedMemory(tc->unscaled.data);
	texture_scaler_free(&tc->scaler);
	texture_replacer_free(tc->replacer);
	for (i = 0; i < RBUF_LEN(tc->blocks); i++)
		free(tc->blocks[i]);
	RBUF_FREE(tc->blocks);
	RBUF_FREE(tc->cache);
	RBUF_FREE(tc->second);
}

void texture_cache_start_frame(texture_cache_t *tc)
{
	texture_cache_forget_last(tc);
	clut_cache_decimate(&tc->clutTextures);
	texture_replacer_new_frame(tc->replacer);
	tc->replacementBytesThisFrame = 0;

	gpuStats.perFrame.numVideoTextures = gpu_video_count();

	if (tc->texelsScaledThisFrame)
		VERBOSE_LOG(LOG_TexCache, "Scaled %d texels", tc->texelsScaledThisFrame);
	tc->texelsScaledThisFrame = 0;

	if (tc->clearNextFrame)
	{
		texture_cache_clear(tc, true);
		tc->clearNextFrame = false;
	}
	else
	{
		decimate(tc, NULL, false);
	}
	if (tc->ops->start_frame)
		tc->ops->start_frame(tc);
}

/* Produces a signed 1.23.8 value. */
static int TexLog2(float delta)
{
	int useful;

	union
	{
		u32 u;
		float f;
	} f;

	f.f = delta;
	/* Use the exponent as the tex level, and the top mantissa bits for a frac.
	 * We can't support more than 8 bits of frac, so truncate. */
	useful = (f.u >> 15) & 0xFFFF;
	/* Now offset so the exponent aligns with log2f (exp=127 is 0.) */
	return useful - 127 * 256;
}

static SamplerCacheKey texture_sampler(texture_cache_t *tc, int maxLevel, const TexCacheEntry *entry, bool flatZ, bool pixelMapped)
{
	bool canUseAniso;
	SamplerCacheKey key;
	int minFilt;
	GETexLevelMode mipMode;
	bool autoMip;
	float lodBias;
	bool noMip;
	TextureFiltering forceFiltering;
	bool useReplacerFiltering;

	memset(&key, 0, sizeof(key));

	minFilt = gstate.texfilter & 0x7;
	if (minFilt & 1)
		key.flags |= SAMPLER_MIN_LINEAR;
	if ((minFilt >> 2) & 1)
		key.flags |= SAMPLER_MIP_ENABLE;
	if ((minFilt >> 1) & 1)
		key.flags |= SAMPLER_MIP_LINEAR;
	if (gstate_is_magnify_filtering_enabled())
		key.flags |= SAMPLER_MAG_LINEAR;
	if (gstate_is_tex_coord_clamped_s())
		key.flags |= SAMPLER_CLAMP_S;
	if (gstate_is_tex_coord_clamped_t())
		key.flags |= SAMPLER_CLAMP_T;
	if (gstate_c.curTextureIs3D)
		key.flags |= SAMPLER_3D;

	/* Anisotropic filtering must stay off for CLUT8-indexed textures - what gets sampled there are
	 * palette indices that the shader depalettizes afterwards, and averaging indices gives garbage. */
	canUseAniso = gstate_c_use(GPU_USE_ANISOTROPY) && !flatZ &&
		!(entry && (entry->status & TEX_STATUS_CLUT8_INDEXED));

	mipMode = gstate_tex_level_mode();
	autoMip = mipMode == GE_TEXLEVEL_MODE_AUTO;

	lodBias = (float)gstate_tex_level_offset16() * (1.0f / 16.0f);
	if (mipMode == GE_TEXLEVEL_MODE_SLOPE)
		lodBias += 1.0f + TexLog2(gstate_texture_lod_slope()) * (1.0f / 256.0f);

	/* If mip level is forced to zero, disable mipmapping. */
	noMip = maxLevel == 0 || (!autoMip && lodBias <= 0.0f);
	if (noMip)
	{
		/* Enforce no mip filtering, for safety. */
		key.flags &= ~SAMPLER_MIP_ENABLE;
		key.flags &= ~SAMPLER_MIP_LINEAR;
		lodBias = 0.0f;
	}

	if (!(key.flags & SAMPLER_MIP_ENABLE))
	{
		key.maxLevel = 0;
		key.minLevel = 0;
		key.lodBias = 0;
		key.flags &= ~SAMPLER_MIP_LINEAR;
	}
	else
	{
		switch (mipMode)
		{
		case GE_TEXLEVEL_MODE_AUTO:
			key.maxLevel = maxLevel * 256;
			key.minLevel = 0;
			key.lodBias = (int)(lodBias * 256.0f);
			if (canUseAniso)
				key.flags |= SAMPLER_ANISO;
			break;
		case GE_TEXLEVEL_MODE_CONST:
		case GE_TEXLEVEL_MODE_UNKNOWN:
			key.maxLevel = (int)(lodBias * 256.0f);
			key.minLevel = (int)(lodBias * 256.0f);
			key.lodBias = 0;
			break;
		case GE_TEXLEVEL_MODE_SLOPE:
			/* It's incorrect to use the slope as a bias. Instead it should be passed
			 * into the shader directly as an explicit lod level, with the bias on top. For now, we just kill the
			 * lodBias in this mode, working around #9772. */
			key.maxLevel = maxLevel * 256;
			key.minLevel = 0;
			key.lodBias = 0;
			break;
		}
	}

	/* Video bilinear override */
	if (!(key.flags & SAMPLER_MAG_LINEAR) && entry != NULL && gpu_is_video(entry->addr))
	{
		/* Enforce bilinear filtering on magnification. */
		key.flags |= SAMPLER_MAG_LINEAR;
	}

	/* Filtering overrides from replacements or settings. */
	forceFiltering = TEX_FILTER_AUTO;
	useReplacerFiltering = false;
	if (entry && texture_replacer_enabled(tc->replacer) && entry->replaced)
	{
		/* If replacement textures have multiple mip levels, enforce mip filtering. */
		if (replaced_texture_state(entry->replaced) == REPLACEMENT_ACTIVE && entry->replaced->level_count > 1)
		{
			key.flags |= SAMPLER_MIP_ENABLE;
			key.flags |= SAMPLER_MIP_LINEAR;
			key.maxLevel = 9 * 256;
			if (canUseAniso)
				key.flags |= SAMPLER_ANISO;
		}
		if (entry->replaced->filter)
		{
			forceFiltering = (TextureFiltering)entry->replaced->filter;
			useReplacerFiltering = true;
		}
	}
	if (!useReplacerFiltering)
	{
		switch (g_Config.iTexFiltering)
		{
		case TEX_FILTER_AUTO:
			/* Follow what the game wants. We just do a single heuristic change to avoid bleeding of wacky color test colors
			 * in higher resolution (used by some games for sprites, and they accidentally have linear filter on). */
			if (gstate_is_mode_through() && g_Config.iInternalResolution != 1)
			{
				bool uglyColorTest = gstate_is_color_test_enabled() && !IsColorTestTriviallyTrue() && gstate_color_test_ref() != 0;

				if (uglyColorTest)
					forceFiltering = TEX_FILTER_FORCE_NEAREST;
			}
			if (pixelMapped)
				forceFiltering = TEX_FILTER_FORCE_NEAREST;
			break;
		case TEX_FILTER_FORCE_LINEAR:
			/* Override to linear filtering if there's no alpha or color testing going on. */
			if (CanForceBilinear())
				forceFiltering = TEX_FILTER_FORCE_LINEAR;
			break;
		case TEX_FILTER_FORCE_NEAREST:
			/* Just force to nearest without checks. Safe (but ugly). */
			forceFiltering = TEX_FILTER_FORCE_NEAREST;
			break;
		case TEX_FILTER_AUTO_MAX_QUALITY:
		default:
			forceFiltering = TEX_FILTER_AUTO_MAX_QUALITY;
			if (canUseAniso)
				key.flags |= SAMPLER_ANISO;
			if (gstate_is_mode_through() && g_Config.iInternalResolution != 1)
			{
				bool uglyColorTest = gstate_is_color_test_enabled() && !IsColorTestTriviallyTrue() && gstate_color_test_ref() != 0;

				if (uglyColorTest)
					forceFiltering = TEX_FILTER_FORCE_NEAREST;
			}
			if (pixelMapped)
				forceFiltering = TEX_FILTER_FORCE_NEAREST;
			break;
		}
	}

	switch (forceFiltering)
	{
	case TEX_FILTER_AUTO:
		break;
	case TEX_FILTER_FORCE_LINEAR:
		key.flags |= SAMPLER_MAG_LINEAR;
		key.flags |= SAMPLER_MIN_LINEAR;
		key.flags |= SAMPLER_MIP_LINEAR;
		break;
	case TEX_FILTER_FORCE_NEAREST:
		key.flags &= ~SAMPLER_MAG_LINEAR;
		key.flags &= ~SAMPLER_MIN_LINEAR;
		/* Anisotropic filtering is meaningless without minification filtering, and every path that
		 * forces nearest does so to keep the texels exact - so clear it here rather than at each
		 * of the places that can set forceFiltering to nearest. */
		key.flags &= ~SAMPLER_ANISO;
		break;
	case TEX_FILTER_AUTO_MAX_QUALITY:
		/* NOTE: We do not override magfilt here. If a game should have pixellated filtering,
		 * let it keep it. But we do enforce minification and mipmap filtering and max out the level.
		 * Later we'll also auto-generate any missing mipmaps. */
		key.flags |= SAMPLER_MIN_LINEAR;
		key.flags |= SAMPLER_MIP_LINEAR;
		key.maxLevel = 9 * 256;
		key.lodBias = 0;
		break;
	}

	if ((key.flags & SAMPLER_ANISO))
		key.anisoLevel = (uint8_t)g_Config.iAnisotropyLevel;
	return key;
}

static SamplerCacheKey framebuffer_sampler(u16 bufferWidth, u16 bufferHeight, bool pixelMapped)
{
	SamplerCacheKey key;
	int minFilt;
	int w;
	int h;

	memset(&key, 0, sizeof(key));

	if (gstate_is_magnify_filtering_enabled())
		key.flags |= SAMPLER_MAG_LINEAR;
	minFilt = gstate.texfilter & 0x7;
	if (minFilt & 1)
		key.flags |= SAMPLER_MIN_LINEAR;
	if (gstate_is_tex_coord_clamped_s())
		key.flags |= SAMPLER_CLAMP_S;
	if (gstate_is_tex_coord_clamped_t())
		key.flags |= SAMPLER_CLAMP_T;

	/* Filtering overrides from replacements or settings. */
	switch (g_Config.iTexFiltering)
	{
	case TEX_FILTER_AUTO:
	case TEX_FILTER_AUTO_MAX_QUALITY:
		if (pixelMapped)
		{
			key.flags &= ~SAMPLER_MAG_LINEAR;
			key.flags &= ~SAMPLER_MIN_LINEAR;
		}
		break;
	case TEX_FILTER_FORCE_LINEAR:
		key.flags |= SAMPLER_MAG_LINEAR;
		key.flags |= SAMPLER_MIN_LINEAR;
		break;
	case TEX_FILTER_FORCE_NEAREST:
		key.flags &= ~SAMPLER_MAG_LINEAR;
		key.flags &= ~SAMPLER_MIN_LINEAR;
		break;
	}

	/* Often the framebuffer will not match the texture size. We'll wrap/clamp in the shader in that case. */
	w = gstate_texture_width(0);
	h = gstate_texture_height(0);
	if (w != bufferWidth || h != bufferHeight)
	{
		/* Actually, maybe we should always do this? */
		key.flags |= SAMPLER_CLAMP_S;
		key.flags |= SAMPLER_CLAMP_T;
	}
	return key;
}

static u32 ComputeTextureHash(const texture_replacer_t *replacer, u32 addr, int bufw, int w, int h, bool swizzled, const TexCacheEntry *entry)
{
	const GETextureFormat format = (GETextureFormat)entry->format;
	/* Swizzled CLUT4 glyph atlases can fill below the visible UV range while remaining
	 * 512 pixels tall.  Hashing only maxSeenV rows misses those updates (#21980). */
	const u16 hashMaxSeenV = h == 512 && swizzled && format == GE_TFMT_CLUT4 ? 512 : entry->maxSeenV;
	u32 sizeInRAM;
	const u32 *checkp;

	if (texture_replacer_enabled(replacer))
		return texture_replacer_hash(replacer, addr, bufw, w, h, format, hashMaxSeenV);

	if (h == 512 && hashMaxSeenV < 512 && hashMaxSeenV != 0)
		h = (int)hashMaxSeenV;

	if (swizzled)
	{
		/* In swizzle mode, textures are stored in rectangular blocks with the height 8.
		 * That means that for a 64x4 texture, like in issue #9308, we would only hash half of the texture!
		 * In theory, we should make sure to only hash half of each block, but in reality it's not likely that
		 * games are using that memory for anything else. So we'll just make sure to compute the full size to hash.
		 * To do that, we just use the same calculation but round the height upwards to the nearest multiple of 8. */
		sizeInRAM = (textureBitsPerPixel[format] * bufw * ((h + 7) & ~7)) >> 3;
	}
	else
	{
		sizeInRAM = (textureBitsPerPixel[format] * bufw * h) >> 3;
	}
	checkp = (const u32 *)GetPointerOrException(addr);

	/* NOTE: I'm not sure we want to align-check the end, so can't use IsValidTextureAddress here.
	 * IsValidAddress on the end address alone isn't enough - the end can land in a different valid
	 * region than the start, e.g. a VRAM texture whose computed end reaches the base of RAM. */
	if (IsValidRange(addr, sizeInRAM))
	{
		gpuStats.perFrame.numTextureDataBytesHashed += sizeInRAM;

		/* XXH3 is faster than StableQuickTexHash on ARM64 and doesn't collide the way it did (#8249).
		 * Texture replacement keeps its own hash setting above, so this doesn't affect texture packs. */
		return (u32)xxh3_64(checkp, sizeInRAM, 0);
	}
	else
	{
		return 0;
	}
}

static void update_clut(texture_cache_t *tc)
{
	const GEPaletteFormat clutFormat = gstate_clut_palette_format();
	const u32 colorBytes = clutFormat == GE_CMODE_32BIT_ABGR8888 ? sizeof(u32) : sizeof(u16);
	/* Technically, these extra bytes weren't loaded, but hopefully it was loaded earlier.
	 * Hashing all of clutMaxBytes would often hash unrelated old entries, for small palettes. */
	const u32 clutExtendedBytes = MIN(tc->clutTotalBytes + gstate_clut_index_start_pos() * colorBytes, tc->clutMaxBytes);

	/* (Replacements are named with XXH32.) */
	if (texture_replacer_enabled(tc->replacer))
		tc->clutHash = xxh32(tc->clutBufRaw, clutExtendedBytes, 0xC0108888);
	else
		tc->clutHash = (u32)xxh3_64(tc->clutBufRaw, clutExtendedBytes, 0);
	tc->clutBuf = tc->clutBufRaw;
	if (tc->reverseColors && clutFormat != GE_CMODE_32BIT_ABGR8888)
	{
		convert_colors(tc->clutBufConverted, tc->clutBufRaw, (GETextureFormat)clutFormat, tc->clutMaxBytes / sizeof(u16));
		tc->clutBuf = tc->clutBufConverted;
	}

	/* Special optimization: fonts typically draw clut4 with just alpha values in a single color. */
	tc->clutAlphaLinear = clutFormat == GE_CMODE_16BIT_ABGR4444 && gstate_is_clut_index_simple();
	tc->clutAlphaLinearColor = 0;
	if (tc->clutAlphaLinear)
	{
		const u16 *clut = (const u16 *)tc->clutBuf;
		const int alphaShift = tc->reverseColors ? 0 : 12;
		int i;

		tc->clutAlphaLinearColor = clut[15] & ~(0xF << alphaShift);
		for (i = 0; i < 16; ++i)
		{
			if (clut[i] != (tc->clutAlphaLinearColor | (i << alphaShift)))
			{
				tc->clutAlphaLinear = false;
				break;
			}
		}
	}

	tc->clutLastFormat = gstate.clutformat;
}

static void update_max_seen_v(texture_cache_t *tc, TexCacheEntry *entry, bool throughMode)
{
	/* If the texture is >= 512 pixels tall... otherwise we don't bother. */
	if (entry->dim < 0x900)
		return;

	if (entry->cluthash != 0 && entry->maxSeenV == 0)
	{
		const u64 cachekeyMin = (u64)(entry->addr & 0x3FFFFFFF) << 32;
		const u64 cachekeyMax = cachekeyMin + (1ULL << 32);
		size_t i;

		for (i = lower_bound(tc->cache, cachekeyMin); i < RBUF_LEN(tc->cache) && tc->cache[i].key <= cachekeyMax; i++)
		{
			/* They should all be the same, just make sure we take any that has already increased.
			 * This is for a new texture. */
			if (tc->cache[i].entry->maxSeenV != 0)
			{
				entry->maxSeenV = tc->cache[i].entry->maxSeenV;
				break;
			}
		}
	}

	/* Texture scale/offset and gen modes don't apply in through.
	 * So we can optimize how much of the texture we look at. */
	if (throughMode)
	{
		if (entry->maxSeenV == 0 && gstate_c.vertBounds.maxV > 0)
		{
			/* Let's not hash less than 272, we might use more later and have to rehash.  272 is very common. */
			entry->maxSeenV = MAX((u16)272, gstate_c.vertBounds.maxV);
		}
		else if (gstate_c.vertBounds.maxV > entry->maxSeenV)
		{
			/* The max height changed, so we're better off hashing the entire thing. */
			entry->maxSeenV = 512;
		}
	}
	else
	{
		/* Otherwise, we need to reset to ensure we use the whole thing.
		 * Can't tell how much is used. */
		entry->maxSeenV = 512;
	}

	/* We need to keep all CLUT variants in sync so we detect changes properly. */
	if (entry->cluthash != 0)
	{
		const u64 cachekeyMin = (u64)(entry->addr & 0x3FFFFFFF) << 32;
		const u64 cachekeyMax = cachekeyMin + (1ULL << 32);
		size_t i;

		for (i = lower_bound(tc->cache, cachekeyMin); i < RBUF_LEN(tc->cache) && tc->cache[i].key <= cachekeyMax; i++)
			tc->cache[i].entry->maxSeenV = entry->maxSeenV;
	}
}

/* Not while the texture is being made */
static void prepare_levels(int max_level, GETextureFormat format)
{
	int i;

	for (i = 0; i <= max_level; i++)
	{
		const u32 address = gstate_texture_address(i);

		if (IsValidTextureAddress(address))
			PrepareVideoMemoryAccess(address, (textureBitsPerPixel[format] * GetTextureBufw(i, address, format) * ((gstate_texture_height(i) + 7) & ~7)) >> 3);
	}
}

TextureApplyResult texture_cache_apply(texture_cache_t *tc, bool doBind)
{
	TextureApplyResult result;
	TexCacheEntry *entry;
	int at;
	u8 level;
	u32 texaddr;
	u16 dim;
	int w;
	int h;
	GETextureFormat texFormat;
	bool hasClutGPU;
	bool clutInShader;
	u32 cluthash;
	u64 cachekey;
	int bufw;
	u8 maxLevel;
	bool swizzled;
	TextureDefinition def;
	AttachCandidate bestCandidate;
	bool isPPGE;
	bool isVideo;
	bool skipHash;

	memset(&result, 0, sizeof(result));
	level = 0;
	if (is_fake_mipmap_change())
		level = (u8)MAX(0, gstate_tex_level_offset16() / 16);
	texaddr = gstate_texture_address(level);
	if (!IsValidTextureAddress(texaddr))
	{
		/* Bind a null texture and return. */
		tc->ops->unbind(tc);
		gstate_c_set_texture_is_video(false);
		gstate_c_set_texture_is3_d(false);
		gstate_c_set_texture_is_array(false);
		gstate_c_set_texture_is_framebuffer(false);
		gstate_c_set_shader_depal(SHADER_DEPAL_OFF, GE_FORMAT_565);
		return result;
	}

	dim = gstate_texture_dimension(level);
	w = gstate_texture_width(level);
	h = gstate_texture_height(level);

	texFormat = gstate_texture_format();
	if (texFormat >= 11)
		texFormat = GE_TFMT_5650;

	hasClutGPU = false;
	clutInShader = false;
	if (gstate_is_texture_format_indexed())
	{
		/* Check if we should use dynamic CLUT in shader or some other tricks. */
		if (psp_compat_flags()->TextureCLUTInShader && !texture_replacer_enabled(tc->replacer) && (texFormat == GE_TFMT_CLUT8 || texFormat == GE_TFMT_CLUT4))
		{
			if (tc->clutLastFormat != gstate.clutformat)
			{
				/* We update here because the clut format can be specified after the load. */
				update_clut(tc);
			}
			/* Without a hash of the palette there is one texture for all of them. */
			cluthash = 0;
			clutInShader = true;
		}
		else if (tc->clutRenderAddress != 0xFFFFFFFF)
		{
			gstate_c.curTextureXOffset = 0.0f;
			gstate_c.curTextureYOffset = 0.0f;
			hasClutGPU = true;
			cluthash = 0; /* Or should we use some other marker value? */
		}
		else
		{
			if (tc->clutLastFormat != gstate.clutformat)
			{
				/* We update here because the clut format can be specified after the load. */
				update_clut(tc);
			}
			/* Ugh, this xors in the control bits of clutformat... silly. */
			cluthash = tc->clutHash ^ gstate.clutformat;
		}
	}
	else
	{
		cluthash = 0;
	}
	cachekey = cache_key(texaddr, texFormat, dim, cluthash);
	bufw = GetTextureBufw(0, texaddr, texFormat);
	maxLevel = gstate_texture_max_level();
	swizzled = gstate_is_texture_swizzled();

	at = find(tc->cache, cachekey);
	/* A GPU video write supersedes any cached RAM texture. Prefer the framebuffer
	 * match below without hashing or dereferencing protected guest memory. */
	if (at >= 0 && fbm_has_video(texaddr, 1))
	{
		drop_entry(tc, tc->cache[at].entry, true);
		RBUF_REMOVE(tc->cache, at);
		at = -1;
	}

	/* Note: It's necessary to reset needshadertexclamp, for otherwise DIRTY_TEXCLAMP won't get set later.
	 * Should probably revisit how this works.. */
	gstate_c_set_need_shader_texclamp(false);
	gstate_c.skipDrawReason &= ~SKIPDRAW_BAD_FB_TEXTURE;

	if (at >= 0)
	{
		bool match;
		const char *reason;

		entry = tc->cache[at].entry;

		/* Validate the texture still matches the cache entry. */
		match = matches(entry, dim, texFormat, maxLevel);
		reason = "(matches)";
		if (match == false)
			reason = "different params";

		/* Check for dynamic CLUT status */
		if (((entry->status & TEX_STATUS_CLUT_GPU) != 0) != hasClutGPU)
		{
			/* Need to recreate, suddenly a CLUT GPU texture was used without it, or vice versa.
			 * I think this can only happen on a clut hash collision with the marker value, so highly unlikely. */
			match = false;
			reason = "clutgpu";
		}

		/* Check for FBO changes. */
		if (entry->status & TEX_STATUS_FRAMEBUFFER_OVERLAP)
		{
			/* Fall through to the end where we'll delete the entry if there's a framebuffer. */
			entry->status &= ~TEX_STATUS_FRAMEBUFFER_OVERLAP;
			match = false;
			reason = "fboverlap";
		}

		if (match && (entry->status & TEX_STATUS_TO_SCALE) && (tc->standardScaleFactor > 1 || tc->shaderScaleFactor > 1) && tc->texelsScaledThisFrame < TEXCACHE_MAX_TEXELS_SCALED)
		{
			DEBUG_LOG(LOG_TexReplacement, "%08x: Reloading texture to do the scaling we skipped before", texaddr);
			match = false;
			reason = "scaling";
		}

		if (match && (entry->status & TEX_STATUS_TO_REPLACE) && tc->replacementBytesThisFrame < REPLACEMENT_FRAME_BYTES)
		{
			int w0 = gstate_texture_width(0);
			int h0 = gstate_texture_height(0);
			int d0 = 1;

			if (entry->replaced)
			{
				poll_replacement(tc, entry, &w0, &h0, &d0);
				/* This texture is pending a replacement load.
				 * So check the replacer if it's reached a conclusion. */
				switch (replaced_texture_state(entry->replaced))
				{
				case REPLACEMENT_NOT_FOUND:
					/* Didn't find a replacement, so stop looking. */
					DEBUG_LOG(LOG_TexReplacement, "No replacement for texture %dx%d", w0, h0);
					entry->status &= ~TEX_STATUS_TO_REPLACE;
					break;
				case REPLACEMENT_ACTIVE:
					/* There is now replacement data available!
					 * Just reload the texture to process the replacement. */
					match = false;
					reason = "replacing";
					break;
				default:
					/* We'll just wait for a result. */
					break;
				}
			}
		}

		if (match)
		{
			/* !!! Here we will do the check for "sync domain"
			 * NOTE: Reliable is just for the font texture now. */
			bool rehash = (entry->status & TEX_STATUS_RELIABLE) == 0;

			if (entry->lastSyncDomain == gstate_c.textureSyncTimeDomain)
			{
				/* The texture was last used in the same sync domain. */
				rehash = false;
			}
			else
			{
				entry->lastSyncDomain = gstate_c.textureSyncTimeDomain;
				/* We don't set rehash = true here, the declaration above did it properly. */
			}

			/* CLUT recheck was triggered by a "CLUT twin" (same address, different CLUT) needing a rehash. */
			if (entry->status & TEX_STATUS_HASH_RECHECK)
			{
				/* If it's reliable, we can skip the sync domain check, since it won't change under us. */
				rehash = true;
				entry->status &= ~(TEX_STATUS_HASH_RECHECK);
			}

			if (entry->status & TEX_STATUS_VIDEO)
			{
				/* These change every frame. */
				rehash = true;
			}

			VERBOSE_LOG(LOG_TexCache, "%08x: Texture found in cache. Rehash flag = %d", texaddr, (int)rehash);

			gstate_c.curTextureWidth = w;
			gstate_c.curTextureHeight = h;

			if (rehash)
			{
				bool isVideo;
				bool skipHash;
				int found;
				u32 newFullHash;
				/* Update in case any of these changed. */
				entry->bufw = bufw;
				if (entry->cluthash != cluthash)
					WARN_LOG(LOG_TexCache, "Mysterious cluthash miss: %08x vs %08x", entry->cluthash, cluthash);
				isVideo = gpu_is_video(entry->addr);
				if (isVideo)
					entry->status |= TEX_STATUS_VIDEO;
				else
					entry->status &= ~TEX_STATUS_VIDEO;

				/* OK, time to check the contentshash if needed. This might lead to us throwing it in the backoff cache. */
				update_max_seen_v(tc, entry, gstate_is_mode_through());
				/* A video texture is new every frame by definition, so hashing it only confirms what
				 * the VIDEO flag already said. */
				skipHash = isVideo;
				newFullHash = skipHash ? 0 : ComputeTextureHash(tc->replacer, entry->addr, entry->bufw, w, h, swizzled, entry);
				if (skipHash || newFullHash != entry->fullhash)
				{
					u64 secondKeyNew;
					/* The texture changed. Throw it in the secondary cache. Then we'll create a new entry later. */
					gpuStats.perFrame.numTexturesChanged++;
					if (!isVideo)
						DEBUG_LOG(LOG_TexCache, "%08x: Texture hash not matching: old %08x vs new %08x, reloading (%s) (w=%d h=%d maxSeenV=%d)", entry->addr, entry->fullhash, newFullHash, reason, w, h, entry->maxSeenV);
					/* Mark any textures with the same address but different clut.  They need rechecking. Though, I think this is actually
					 * not needed anymore with the sync domains... Anyway. */
					if (entry->cluthash != 0)
					{
						const u64 cachekeyMin = (u64)(entry->addr & 0x3FFFFFFF) << 32;
						const u64 cachekeyMax = cachekeyMin + (1ULL << 32);
						size_t i;

						for (i = lower_bound(tc->cache, cachekeyMin); i < RBUF_LEN(tc->cache) && tc->cache[i].key <= cachekeyMax; i++)
							if (tc->cache[i].entry->cluthash != entry->cluthash)
								tc->cache[i].entry->status |= TEX_STATUS_HASH_RECHECK;
					}

					/* The old one goes to the secondary cache, but a video's is dropped. */
					{
						const u64 secondKeyOld = (u64)entry->fullhash | ((u64)cluthash << 32);
						const size_t old = lower_bound(tc->second, secondKeyOld);

						if (isVideo || (old < RBUF_LEN(tc->second) && tc->second[old].key == secondKeyOld))
							drop_entry(tc, entry, true);
						else
							insert(&tc->second, old, secondKeyOld, entry);
						entry = NULL;
					}

					/* We have a new hash: look for that hash in the secondary cache. */
					secondKeyNew = (u64)newFullHash | ((u64)cluthash << 32);

					/* Now, look for the new hash in the secondary cache.
					 * If we find it, we can use that instead of building a new texture. We then pull it out from
					 * the secondary cache and move it to the main cache.
					 * Without a hash there is nothing to look up by, and a frame that will never recur has
					 * nothing to gain from the secondary cache anyway. */
					found = skipHash ? -1 : find(tc->second, secondKeyNew);
					if (found >= 0 && matches(tc->second[found].entry, dim, texFormat, maxLevel))
					{
						entry = tc->second[found].entry;
						RBUF_REMOVE(tc->second, found);
						tc->cache[at].entry = entry;
						entry->addr = texaddr;
						return use_entry(tc, entry, doBind);
					}
					RBUF_REMOVE(tc->cache, at);
				}
				else
				{
					/* The texture didn't change after checking the hash, so we can just use it as-is. */
					return use_entry(tc, entry, doBind);
				}
			}
			else
			{
				return use_entry(tc, entry, doBind);
			}
		}
		else
		{
			DEBUG_LOG(LOG_TexCache, "%08x: Texture was not a match (%s), recreating (%dx%d).", texaddr, reason, w, h);
			/* Wasn't a match even in format. Let's just delete it right away, since we know we need to rebuild it,
			 * and it's unlikely that putting it in the secondary cache will do us any good. We do that for things we rehash, though. */
			drop_entry(tc, entry, true);
			RBUF_REMOVE(tc->cache, at);
		}
	}

	/* No texture found when looking up the key, or changed (depending on entry).
	 * Check for framebuffers. */

	def.addr = texaddr;
	def.dim = dim;
	def.format = texFormat;
	def.bufw = bufw;

	isPPGE = IsPPGEAtlasFakeAddress(texaddr, NULL);

	if (!isPPGE && GetBestFramebufferCandidate(tc->framebuffers, &def, &bestCandidate))
	{
		RasterChannel channel;
		VirtualFramebuffer *framebuffer = set_framebuffer(tc, &bestCandidate, &channel);

		/* NOTE: These must all be set before apply_framebuffer() below. It both reads curTextureIs3D
		 * to decide whether shader depal is possible, and sets the shader depal mode itself - so setting the
		 * defaults afterwards would undo its work, breaking depal-from-framebuffer entirely. */
		gstate_c_set_texture_is_video(false);
		gstate_c_set_texture_is3_d(false);
		gstate_c_set_texture_is_array(framebuffer != NULL);
		gstate_c_set_shader_depal(SHADER_DEPAL_OFF, GE_FORMAT_565);

		texture_cache_forget_last(tc);
		if (framebuffer)
		{
			/* This also says whether it is solid. */
			if (doBind)
				apply_framebuffer(tc, framebuffer, gstate_texture_format(), channel);
			result.framebuffer = framebuffer;
			result.channel = channel;
		}
		else
		{
			/* Backends should handle this by binding a black texture with 0 alpha. */
			tc->ops->bind(tc, NULL);
		}
		return result;
	}

	/* Didn't match a framebuffer, keep going and create a brand new texture. */

	VERBOSE_LOG(LOG_TexCache, "No texture in cache for %08x, decoding...", texaddr);
	entry = new_entry(tc);
	if (!entry)
		return result;
	insert(&tc->cache, lower_bound(tc->cache, cachekey), cachekey, entry);
	if (isPPGE)
	{
		/* It's the builtin font texture. */
		entry->status |= TEX_STATUS_RELIABLE | TEX_STATUS_IS_PPGE_ATLAS;
	}

	if (hasClutGPU)
	{
		WARN_LOG_N_TIMES(clutUseRender, 5, LOG_TexCache, "Using texture with dynamic CLUT: texfmt=%d, clutfmt=%d", gstate_texture_format(), gstate_clut_palette_format());
		entry->status |= TEX_STATUS_CLUT_GPU | TEX_STATUS_CLUT8_INDEXED;
	}

	if (gstate_is_texture_format_indexed() && tc->clutRenderAddress == 0xFFFFFFFF)
	{
		const u64 cachekeyMin = (u64)(texaddr & 0x3FFFFFFF) << 32;
		const u64 cachekeyMax = cachekeyMin + (1ULL << 32);

		const int found = (int)(lower_bound(tc->cache, cachekeyMax + 1) - lower_bound(tc->cache, cachekeyMin));

		if (found >= TEXTURE_CLUT_VARIANTS_MIN)
		{
			size_t i;

			for (i = lower_bound(tc->cache, cachekeyMin); i < RBUF_LEN(tc->cache) && tc->cache[i].key <= cachekeyMax; i++)
				tc->cache[i].entry->status |= TEX_STATUS_MANY_CLUT_VARIANTS;

			entry->status |= TEX_STATUS_MANY_CLUT_VARIANTS;
		}
	}

	if (!isPPGE && IsVideoMemoryPending())
		prepare_levels(maxLevel, texFormat);

	/* We have to decode it, let's setup the cache entry first. */
	entry->addr = texaddr;
	entry->dim = dim;
	entry->format = texFormat;
	entry->maxLevel = maxLevel;
	entry->bufw = bufw;
	entry->cluthash = cluthash;
	if (clutInShader)
		entry->status |= TEX_STATUS_CLUT8_INDEXED;
	isVideo = gpu_is_video(entry->addr);
	if (isVideo)
		entry->status |= TEX_STATUS_VIDEO;

	gstate_c.curTextureWidth = w;
	gstate_c.curTextureHeight = h;
	update_max_seen_v(tc, entry, gstate_is_mode_through()); /* Critical to update this before hashing! As it's used to decide the hash range. */

	skipHash = isVideo;
	if (!(entry->status & TEX_STATUS_IS_PPGE_ATLAS) && !skipHash)
		entry->fullhash = ComputeTextureHash(tc->replacer, entry->addr, entry->bufw, w, h, swizzled, entry);

	VERBOSE_LOG(LOG_TexCache, "%08x: Creating new texture, hash %08x (maxSeenV=%d), w: %d h: %d, creating", texaddr, entry->fullhash, entry->maxSeenV, w, h);

	tc->ops->build(tc, entry);
	texture_cache_forget_last(tc);
	return use_entry(tc, entry, doBind);
}

static TextureApplyResult use_entry(texture_cache_t *tc, TexCacheEntry *entry, bool doBind)
{
	TextureApplyResult result;
	bool isVideo;

	memset(&result, 0, sizeof(result));

	isVideo = (entry->status & TEX_STATUS_VIDEO) != 0;
	gstate_c_set_texture_is_video(isVideo);
	if (isVideo)
	{
		/* Restrict sampling to the 480x272 frame (see CalcTexClamp), since with the forced linear
		 * filtering, whatever is next to it in memory bleeds in at the edges. */
		gstate_c.curTextureXOffset = 0;
		gstate_c.curTextureYOffset = 0;
		gstate_c_set_need_shader_texclamp(true);
	}
	gstate_c_set_texture_is_array(false); /* Ordinary 2D textures still aren't used by array view in VK. We probably might as well, though, at this point.. */
	gstate_c_set_texture_is_framebuffer(false);
	entry->lastFrame = gpuStats.totals.numFlips;
	if (entry->status & TEX_STATUS_CLUT_GPU)
	{

		/* Special process. */
		if (doBind)
			apply_gpu_clut(tc, entry);
		gstate_c_set_texture_solid_alpha(false);
		gstate_c_set_texture_is3_d(false);
		return result;
	}
	else
	{
		if (doBind)
			tc->ops->bind(tc, entry);
		gstate_c_set_texture_solid_alpha((entry->status & TEX_STATUS_ALPHA_SOLID) != 0);
		gstate_c_set_texture_is3_d((entry->status & TEX_STATUS_IS_3D) != 0);
		if (entry->status & TEX_STATUS_CLUT8_INDEXED)
		{
			const ClutTexture *clutTexture = clut_cache_get(&tc->clutTextures, gstate_clut_palette_format(), tc->clutHash, tc->clutBuf);

			tc->ops->bind_clut(tc, clutTexture ? clutTexture->texture : NULL, false);
			gstate_c_set_shader_depal(SHADER_DEPAL_NORMAL, GE_FORMAT_CLUT8);
		}
		else
		{
			gstate_c_set_shader_depal(SHADER_DEPAL_OFF, GE_FORMAT_INVALID);
		}
	}
	result.entry = entry;
	return result;
}

/* If there is only one, it is taken. Else what was bound last goes first, with some exceptions. */
static void consider(const framebuffer_manager_t *fbm, const TextureDefinition *entry, const AttachCandidate *candidate, AttachCandidate *best, AttachCandidate *first, int *count)
{
	int relevancy = vfb_bind_seq(candidate->fb, candidate->channel);

	if (!(*count)++)
		*first = *candidate;

	/* Add a small negative penalty if the texture is currently bound as a framebuffer, and offset is not zero.
	 * Should avoid problems when pingponging two nearby buffers, like in Wipeout Pure in #15927. */
	if (candidate->channel == RASTER_COLOR &&
		(candidate->match.yOffset != 0 || candidate->match.xOffset != 0) &&
		candidate->fb->fb_address == (gstate_frame_buf_raw_address() | 0x04000000))
		relevancy -= 2;

	if (candidate->fb->fb_address == entry->addr && psp_compat_flags()->BoostExactFramebufferMatch)
	{
		/* Perfect match, prefer this one heavily. Works around an overlapping framebuffer problem in Tales of Phantasia X: #21162 */
		relevancy += 3;
	}

	if (candidate->match.xOffset != 0 && psp_compat_flags()->DisallowFramebufferAtOffset)
		return;

	/* Avoid binding as texture the framebuffer we're rendering to.
	 * In Killzone, we split the framebuffer but the matching algorithm can still pick the wrong one,
	 * which this avoids completely. */
	if (psp_compat_flags()->SplitFramebufferMargin && candidate->fb == fbm->currentRenderVfb)
		return;

	if (relevancy > best->relevancy)
	{
		*best = *candidate;
		best->relevancy = relevancy;
	}
}

static bool GetBestFramebufferCandidate(framebuffer_manager_t *fbm, const TextureDefinition *entry, AttachCandidate *bestCandidate)
{
	AttachCandidate first;
	int count = 0;
	size_t i;

	gpuStats.perFrame.numFramebufferEvaluations++;
	memset(bestCandidate, 0, sizeof(*bestCandidate));
	memset(&first, 0, sizeof(first));
	bestCandidate->relevancy = -1;

	for (i = 0; i < RBUF_LEN(fbm->vfbs); i++)
	{
		int channel;

		for (channel = RASTER_COLOR; channel <= RASTER_DEPTH; channel++)
		{
			AttachCandidate candidate;

			memset(&candidate, 0, sizeof(candidate));
			candidate.fb = fbm->vfbs[i];
			candidate.channel = (RasterChannel)channel;
			if (MatchFramebuffer(entry, candidate.fb, candidate.channel, fbm->useBufferedRendering, &candidate.match))
				consider(fbm, entry, &candidate, bestCandidate, &first, &count);
		}
	}

	if (count == 1)
		*bestCandidate = first;
	if (count > 1 && bestCandidate->fb)
		WARN_LOG_N_TIMES(multifbcandidate, 5, LOG_TexCache, "%d framebuffers for the texture at %08x (%dx%d stride %d, %s), took the %s of %08x/%d (%s) +%dx%d",
			count, entry->addr, dim_width(entry->dim), dim_height(entry->dim), entry->bufw, GeTextureFormatToString(entry->format),
			RasterChannelToString(bestCandidate->channel), vfb_address(bestCandidate->fb, bestCandidate->channel), bestCandidate->fb->fb_stride, GeBufferFormatToString(bestCandidate->fb->fb_format),
			bestCandidate->match.xOffset, bestCandidate->match.yOffset);
	return bestCandidate->fb != NULL;
}

static s64 estimate(const TexCacheNode *nodes)
{
	s64 size = 0;
	size_t i;

	for (i = 0; i < RBUF_LEN(nodes); i++)
		size += texture_bytes(nodes[i].entry);
	return size;
}

/* Drops those that weren't used for so many frames. */
static void decimate_nodes(texture_cache_t *tc, TexCacheNode *nodes, const TexCacheEntry *except, int killAge, int killAgeVariants)
{
	size_t kept = 0;
	size_t i;

	for (i = 0; i < RBUF_LEN(nodes); i++)
	{
		TexCacheEntry *entry = nodes[i].entry;
		const int age = (entry->status & TEX_STATUS_MANY_CLUT_VARIANTS) ? killAgeVariants : killAge;

		if (entry != except && entry->lastFrame + age < gpuStats.totals.numFlips)
		{
			DEBUG_LOG(LOG_TexCache, "Decimating cached texture at %08x (hash: %08x)", entry->addr, entry->fullhash);
			drop_entry(tc, entry, true);
		}
		else
		{
			nodes[kept++] = nodes[i];
		}
	}
	RBUF_RESIZE(nodes, kept);
}

static void decimate(texture_cache_t *tc, const TexCacheEntry *except, bool forcePressure)
{
	if (--tc->decimationCounter > 0)
		return;
	tc->decimationCounter = TEXCACHE_DECIMATION_INTERVAL;

	if (forcePressure || estimate(tc->cache) >= TEXCACHE_MIN_PRESSURE)
	{
		texture_cache_forget_last(tc);
		decimate_nodes(tc, tc->cache, except, TEXTURE_KILL_AGE, TEXTURE_KILL_AGE_CLUT);
	}
	if (forcePressure || estimate(tc->second) >= TEXCACHE_SECOND_MIN_PRESSURE)
		decimate_nodes(tc, tc->second, except, TEXTURE_SECOND_KILL_AGE, TEXTURE_SECOND_KILL_AGE);
	texture_replacer_decimate(tc->replacer, forcePressure);
}

void texture_cache_relieve(texture_cache_t *tc, const TexCacheEntry *except)
{
	tc->decimationCounter = 0;
	decimate(tc, except, true);
}

void texture_cache_framebuffer(texture_cache_t *tc, VirtualFramebuffer *framebuffer, FramebufferNotification msg)
{
	const u32 fb_addr = framebuffer->fb_address;
	const u32 z_addr = framebuffer->z_address;

	const u32 fb_bpp = BufferFormatBytesPerPixel(framebuffer->fb_format);
	const u32 z_bpp = 2; /* No other format exists. */
	const u32 fb_stride = framebuffer->fb_stride;
	const u32 z_stride = framebuffer->z_stride;

	/* NOTE: Some games like Burnout massively misdetects the height of some framebuffers, leading to a lot of unnecessary invalidations.
	 * Let's only actually get rid of textures that cover the very start of the framebuffer. */
	const u32 fb_endAddr = fb_addr + fb_stride * MIN((int)framebuffer->height, 16) * fb_bpp;
	const u32 z_endAddr = z_addr + z_stride * MIN((int)framebuffer->height, 16) * z_bpp;

	switch (msg)
	{
	case NOTIFY_FB_CREATED:
	case NOTIFY_FB_UPDATED:
	{
		/* Try to match the new framebuffer to existing textures.
		 * Backwards from the "usual" texturing case so can't share a utility function. */

		u64 cacheKey = (u64)fb_addr << 32;
		/* If it has a clut, those are the low 32 bits, so it'll be inside this range.
		 * Also, if it's a subsample of the buffer, it'll also be within the FBO. */
		u64 cacheKeyEnd = (u64)fb_endAddr << 32;
		size_t i;

		/* Color - no need to look in the mirrors. */
		for (i = lower_bound(tc->cache, cacheKey); i < RBUF_LEN(tc->cache) && tc->cache[i].key <= cacheKeyEnd; i++)
		{
			tc->cache[i].entry->status |= TEX_STATUS_FRAMEBUFFER_OVERLAP;
			gpuStats.perFrame.numTextureInvalidationsByFramebuffer++;
		}

		if (z_stride != 0)
		{
			/* Depth. Just look at the range, but in each mirror (0x04200000 and 0x04600000).
			 * Games don't use 0x04400000 as far as I know - it has no swizzle effect so kinda useless. */
			cacheKey = (u64)z_addr << 32;
			cacheKeyEnd = (u64)z_endAddr << 32;
			for (i = lower_bound(tc->cache, cacheKey | 0x200000); i < RBUF_LEN(tc->cache) && tc->cache[i].key <= (cacheKeyEnd | 0x200000); i++)
			{
				tc->cache[i].entry->status |= TEX_STATUS_FRAMEBUFFER_OVERLAP;
				gpuStats.perFrame.numTextureInvalidationsByFramebuffer++;
			}
			for (i = lower_bound(tc->cache, cacheKey | 0x600000); i < RBUF_LEN(tc->cache) && tc->cache[i].key <= (cacheKeyEnd | 0x600000); i++)
			{
				tc->cache[i].entry->status |= TEX_STATUS_FRAMEBUFFER_OVERLAP;
				gpuStats.perFrame.numTextureInvalidationsByFramebuffer++;
			}
		}
		break;
	}
	default:
		break;
	}
}

static bool MatchFramebuffer(const TextureDefinition *entry, const VirtualFramebuffer *framebuffer, RasterChannel channel, bool useBufferedRendering, FramebufferMatchInfo *matchInfo)
{
	uint32_t fb_address = channel == RASTER_DEPTH ? framebuffer->z_address : framebuffer->fb_address;
	uint32_t fb_stride = channel == RASTER_DEPTH ? framebuffer->z_stride : framebuffer->fb_stride;
	GEBufferFormat fb_format = channel == RASTER_DEPTH ? GE_FORMAT_DEPTH16 : framebuffer->fb_format;
	uint32_t fb_stride_in_bytes;
	uint32_t tex_stride_in_bytes;
	u32 addr;
	u32 texaddr;
	bool texInVRAM;
	bool fbInVRAM;
	bool noOffset;
	bool exactMatch;
	u32 texWidth;
	u32 texHeight;
	u32 minSubareaHeight;

	if (channel == RASTER_DEPTH && (framebuffer->z_address == framebuffer->fb_address || framebuffer->z_address == 0))
	{
		/* Try to avoid silly matches to somewhat malformed buffers. */
		return false;
	}

	if (!fb_stride)
	{
		/* Hard to make decisions. */
		return false;
	}

	switch (entry->format)
	{
	case GE_TFMT_DXT1:
	case GE_TFMT_DXT3:
	case GE_TFMT_DXT5:
		return false;
	default:
		break;
	}

	fb_stride_in_bytes = fb_stride * BufferFormatBytesPerPixel(fb_format);
	tex_stride_in_bytes = entry->bufw * textureBitsPerPixel[entry->format] / 8; /* Note, we're looking up bits here so need to divide by 8. */

	addr = fb_address;
	texaddr = entry->addr;

	texInVRAM = IsVRAMAddress(texaddr);
	fbInVRAM = IsVRAMAddress(fb_address);

	if (texInVRAM != fbInVRAM)
	{
		/* Shortcut. Cannot possibly be a match. */
		return false;
	}

	if (texInVRAM)
	{
		const u32 mirrorMask = 0x041FFFFF;

		addr &= mirrorMask;
		texaddr &= mirrorMask;
	}

	noOffset = texaddr == addr;
	exactMatch = noOffset && entry->format < 4 && channel == RASTER_COLOR && fb_stride_in_bytes == tex_stride_in_bytes;

	texWidth = 1 << ((entry->dim >> 0) & 0xf);
	texHeight = 1 << ((entry->dim >> 8) & 0xf);

	/* 512 on a 272 framebuffer is sane, so let's be lenient. */
	minSubareaHeight = texHeight / 4;

	/* If they match "exactly", it's non-CLUT and from the top left. */
	if (exactMatch)
	{
		/* NOTE: This check is okay because the first texture formats are the same as the buffer formats. */
		if (IsTextureFormatBufferCompatible(entry->format))
		{
			if (TextureFormatMatchesBufferFormat(entry->format, fb_format) || (framebuffer->usageFlags & FB_USAGE_BLUE_TO_ALPHA))
			{
				return true;
			}
			else
			{
				WARN_LOG_ONCE(diffFormat1, LOG_G3D, "Found matching framebuffer with reinterpretable fb_format: %s != %s at %08x", GeTextureFormatToString(entry->format), GeBufferFormatToString(fb_format), fb_address);
				matchInfo->reinterpret = true;
				matchInfo->reinterpretTo = TextureFormatToBufferFormat(entry->format);
				return true;
			}
		}
		else
		{
			/* Format incompatible, ignoring without comment. (maybe some really gnarly hacks will end up here...) */
			return false;
		}
	}
	else if (!useBufferedRendering)
	{
		return false;
	}
	else
	{
		int texBitsPerPixel;
		int byteOffset;
		int xOffsetInBytes;
		int texWidthInBytes;
		/* Check works for D16 too.
		 * These are combinations that we have special-cased handling for. There are more
		 * ones possible, but rare - we'll add them as we find them used. */
		const bool matchingClutFormat =
			(fb_format == GE_FORMAT_DEPTH16 && entry->format == GE_TFMT_CLUT16) ||
			(fb_format == GE_FORMAT_DEPTH16 && entry->format == GE_TFMT_5650) ||
			(fb_format == GE_FORMAT_8888 && entry->format == GE_TFMT_CLUT32) ||
			(fb_format != GE_FORMAT_8888 && entry->format == GE_TFMT_CLUT16) ||
			(fb_format == GE_FORMAT_8888 && entry->format == GE_TFMT_CLUT8) ||
			(fb_format == GE_FORMAT_5551 && entry->format == GE_TFMT_CLUT8 && psp_compat_flags()->SOCOMClut8Replacement);

		/* (1 for what there isn't, to divide by) */
		texBitsPerPixel = MAX((int)textureBitsPerPixel[entry->format], 1);
		byteOffset = texaddr - addr;
		if (byteOffset > 0)
		{
			int texbpp = texBitsPerPixel;

			if (fb_format == GE_FORMAT_5551 && entry->format == GE_TFMT_CLUT8)
			{
				/* In this case we treat CLUT8 as if it were CLUT16, see issue #16210. So we need
				 * to compute the x offset appropriately. */
				texbpp = 16;
			}

			matchInfo->yOffset = byteOffset / fb_stride_in_bytes;
			matchInfo->xOffset = 8 * (byteOffset % fb_stride_in_bytes) / texbpp;
		}
		else if (byteOffset < 0)
		{
			int texelOffset = 8 * byteOffset / texBitsPerPixel;
			/* We don't support negative Y offsets, and negative X offsets are only for the Killzone workaround. */
			if (texelOffset < -(int)entry->bufw || !psp_compat_flags()->SplitFramebufferMargin)
				return false;
			matchInfo->xOffset = entry->bufw == 0 ? 0 : -(-texelOffset % (int)entry->bufw);
		}

		if (matchInfo->yOffset >= 512 && !psp_compat_flags()->AllowLargeFBTextureOffsets)
		{
			/* Reject unreasonably large y offsets. 512 is the largest texture size. */
			return false;
		}
		if (matchInfo->yOffset > 0 && matchInfo->yOffset + minSubareaHeight >= framebuffer->height)
		{
			/* Can't be inside the framebuffer. */
			return false;
		}

		/* Check if it's in bufferWidth (which might be higher than width and may indicate the framebuffer includes the data.)
		 * Do the computation in bytes so that it's valid even in case of weird reinterpret scenarios. */
		xOffsetInBytes = matchInfo->xOffset * 8 / texBitsPerPixel;
		texWidthInBytes = texWidth * 8 / texBitsPerPixel;
		if (xOffsetInBytes >= (int)(framebuffer->bufferWidth * BufferFormatBytesPerPixel(framebuffer->fb_format)) && xOffsetInBytes + texWidthInBytes <= (int)fb_stride_in_bytes)
		{
			/* This happens in Brave Story, see #10045 - the texture is in the space between strides, with matching stride. */
			return false;
		}

		/* Trying to play it safe.  Below 0x04110000 is almost always framebuffers. */
		if (matchInfo->yOffset > MAX_SUBAREA_Y_OFFSET_SAFE && addr > 0x04110000 && !psp_compat_flags()->AllowLargeFBTextureOffsets)
		{
			WARN_LOG_ONCE(subareaIgnored, LOG_TexCache, "Ignoring possible texturing from framebuffer at %08x +%dx%d / %dx%d", fb_address, matchInfo->xOffset, matchInfo->yOffset, framebuffer->width, framebuffer->height);
			return false;
		}

		/* Note the check for texHeight - we really don't care about a stride mismatch if texHeight == 1.
		 * This also takes care of the 4x1 texture check we used to have here for Burnout Dominator. */
		if (fb_stride_in_bytes != tex_stride_in_bytes && texHeight > 1)
		{
			/* Probably irrelevant. */
			return false;
		}

		/* Check for CLUT. The framebuffer is always RGB, but it can be interpreted as a CLUT texture.
		 * 3rd Birthday (and a bunch of other games) render to a 16 bit clut texture. */
		if (matchingClutFormat)
		{
			if (channel == RASTER_DEPTH && framebuffer->last_frame_depth_updated < 0)
			{
				/* Reject depth textures that have not been rendered to. See #15828
				 * We're right before the final check here, so we can bail. */
				return false;
			}
			else
			{
				if (!noOffset)
					WARN_LOG_ONCE(subareaClut, LOG_TexCache, "Matching framebuffer (%s) using %s with offset at %08x +%dx%d", RasterChannelToString(channel), GeTextureFormatToString(entry->format), fb_address, matchInfo->xOffset, matchInfo->yOffset);
				return true;
			}
		}
		else if (IsClutFormat((GETextureFormat)(entry->format)))
		{
			WARN_LOG_ONCE(nomatch_clut, LOG_TexCache, "%s texture format not matching framebuffer of format %s at %08x/%d", GeTextureFormatToString(entry->format), GeBufferFormatToString(fb_format), fb_address, fb_stride);
			/* Seen in Silent Hill: Shattered Memories (#6265). */
			if (entry->format == GE_TFMT_CLUT32 && fb_format != GE_FORMAT_8888)
			{
				matchInfo->reinterpret = true;
				matchInfo->reinterpretTo = GE_FORMAT_8888;
				return true;
			}
			return false;
		}
		else if (IsDXTFormat((GETextureFormat)(entry->format)))
		{
			WARN_LOG_ONCE(nomatch_dxt, LOG_TexCache, "%s texture format (DXT!) not matching framebuffer of format %s at %08x/%d", GeTextureFormatToString(entry->format), GeBufferFormatToString(fb_format), fb_address, fb_stride);
			return false;
		}

		/* This is either normal or we failed to generate a shader to depalettize */
		if ((int)fb_format == (int)entry->format || matchingClutFormat)
		{
			if ((int)fb_format != (int)entry->format)
			{
				WARN_LOG_ONCE(diffFormat2, LOG_TexCache, "Matching framebuffer with different formats %s != %s at %08x",
					GeTextureFormatToString(entry->format), GeBufferFormatToString(fb_format), fb_address);
				return true;
			}
			else
			{
				WARN_LOG_ONCE(subarea, LOG_TexCache, "Matching from framebuffer at %08x +%dx%d", fb_address, matchInfo->xOffset, matchInfo->yOffset);
				return true;
			}
		}
		else
		{
			WARN_LOG_ONCE(diffFormat2, LOG_TexCache, "Ignoring possible texturing from framebuffer at %08x with incompatible format %s != %s (+%dx%d)",
				fb_address, GeTextureFormatToString(entry->format), GeBufferFormatToString(fb_format), matchInfo->xOffset, matchInfo->yOffset);
			return false;
		}
	}
}

static VirtualFramebuffer *set_framebuffer(texture_cache_t *tc, const AttachCandidate *candidate, RasterChannel *framebufferTextureChannel)
{
	VirtualFramebuffer *framebuffer = candidate->fb;
	RasterChannel channel = candidate->channel;

	if (candidate->match.reinterpret)
		framebuffer = fbm_resolve_to_format(tc->framebuffers, candidate->fb, candidate->match.reinterpretTo);

	framebuffer->usageFlags |= FB_USAGE_TEXTURE;
	/* Keep the framebuffer alive. */
	framebuffer->last_frame_used = gpuStats.totals.numFlips;
	*framebufferTextureChannel = RASTER_COLOR;

	if (tc->framebuffers->useBufferedRendering)
	{
		const FramebufferMatchInfo fbInfo = candidate->match;
		/* Detect when we need to apply the horizontal texture swizzle. */
		u64 depthUpperBits = (channel == RASTER_DEPTH && framebuffer->fb_format == GE_FORMAT_8888) ? ((gstate_texture_address(0) & 0x600000) >> 20) : 0;
		bool needsDepthXSwizzle = depthUpperBits == 2;

		/* We need to force it, since we may have set it on a texture before attaching. */
		int texWidth = framebuffer->bufferWidth;
		int texHeight = framebuffer->bufferHeight;
		u32 texW;
		u32 texH;
		bool repeatInShader;
		bool needShaderTexClamp;

		if (candidate->channel == RASTER_COLOR && gstate_texture_format() == GE_TFMT_CLUT8 && framebuffer->fb_format == GE_FORMAT_5551 && psp_compat_flags()->SOCOMClut8Replacement)
		{
			/* See #16210. UV must be adjusted as if the texture was twice the width. */
			texWidth *= 2.0f;
		}

		if (needsDepthXSwizzle)
			texWidth = next_pow2(texWidth);

		gstate_c.curTextureWidth = texWidth;
		gstate_c.curTextureHeight = texHeight;
		gstate_c_set_texture_is_framebuffer(true);

		if ((gstate_c.curTextureXOffset == 0) != (fbInfo.xOffset == 0) || (gstate_c.curTextureYOffset == 0) != (fbInfo.yOffset == 0))
		{
			/* Hm, this seems a bit iffy. */
			gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
		}

		gstate_c.curTextureXOffset = fbInfo.xOffset;
		gstate_c.curTextureYOffset = fbInfo.yOffset;
		texW = (u32)gstate_texture_width(0);
		texH = (u32)gstate_texture_height(0);
		repeatInShader = tc->draw->caps.repeatNeedsPowerOfTwo &&
			((framebuffer->renderWidth & (framebuffer->renderWidth - 1)) != 0 || (framebuffer->renderHeight & (framebuffer->renderHeight - 1)) != 0);
		needShaderTexClamp = repeatInShader || gstate_c.curTextureWidth != texW || gstate_c.curTextureHeight != texH || gstate_c.curTextureXOffset != 0 || gstate_c.curTextureYOffset != 0;
		gstate_c_set_need_shader_texclamp(needShaderTexClamp);
		if (channel == RASTER_DEPTH)
			framebuffer->usageFlags |= FB_USAGE_COLOR_MIXED_DEPTH;

		if (channel == RASTER_DEPTH && !gstate_c_use(GPU_USE_DEPTH_TEXTURE))
		{
			WARN_LOG_ONCE(ndepthtex, LOG_TexCache, "Depth textures not supported, not binding");
			/* Flag to bind a null texture if we can't support depth textures.
			 * Should only happen on old OpenGL. */
			framebuffer = NULL;
		}
		else
		{
			*framebufferTextureChannel = channel;
		}
	}
	else
	{
		if (framebuffer->fbo)
		{
			draw_release(framebuffer->fbo);
			framebuffer->fbo = NULL;
		}
		tc->ops->unbind(tc);
		gstate_c_set_need_shader_texclamp(false);
		framebuffer = NULL;
	}
	return framebuffer;
}

void texture_cache_config_changed(texture_cache_t *tc)
{
	int scaleFactor = g_Config.iTexScalingLevel;

	/* Just in case, small display with auto resolution or something. */
	if (scaleFactor <= 0)
		scaleFactor = 1;

	tc->standardScaleFactor = scaleFactor;

	texture_replacer_config_changed(tc->replacer);
	if (tc->ops->config_changed)
		tc->ops->config_changed(tc);
}

void texture_cache_load_clut(texture_cache_t *tc, u32 clutAddr, u32 loadBytes)
{
	u32 bytes;

	if (loadBytes == 0)
	{
		/* Don't accidentally overwrite tc->clutTotalBytes with a zero. */
		return;
	}

	tc->clutTotalBytes = loadBytes;
	tc->clutRenderAddress = 0xFFFFFFFF;

	if (!IsValidCLUTAddress(clutAddr))
	{
		memset(tc->clutBufRaw, 0x00, loadBytes);
		/* Reload the clut next time (should we really do it in this case?) */
		tc->clutLastFormat = 0xFFFFFFFF;
		tc->clutMaxBytes = MAX(tc->clutMaxBytes, loadBytes);
		return;
	}

	if (IsVRAMAddress(clutAddr))
	{
		/* If we're loading the CLUT from VRAM, it might be directly from a framebuffer. This is used for some fancy effects. */

		/* Clear the uncached and mirror bits, etc. to match framebuffers. */
		const u32 clutLoadAddr = clutAddr & 0x041FFFFF;
		u32 bestClutAddress;
		VirtualFramebuffer *chosenFramebuffer;
		size_t i;

		tc->clutRenderOffset = MAX_CLUT_OFFSET;

		bestClutAddress = 0xFFFFFFFF;

		chosenFramebuffer = NULL;
		for (i = 0; i < RBUF_LEN(tc->framebuffers->vfbs); i++)
		{
			VirtualFramebuffer *framebuffer = tc->framebuffers->vfbs[i];
			u32 fb_address;
			u32 fb_bpp;
			int offset;
			bool matchRange;
			/* Let's not deal with divide by zero. */
			if (framebuffer->fb_stride == 0)
				continue;

			fb_address = framebuffer->fb_address;
			fb_bpp = BufferFormatBytesPerPixel(framebuffer->fb_format);
			offset = clutLoadAddr - fb_address;

			/* Is this inside the framebuffer at all? Note that we only check the first line here, this should
			 * be changed. */
			matchRange = offset >= 0 && offset < (int)(framebuffer->fb_stride * fb_bpp);
			if (matchRange)
			{
				/* And is it inside the rendered area?  Sometimes games pack data in the margin between width and stride.
				 * If the framebuffer width was detected as 512, we're gonna assume it's really 480. */
				int fbMatchWidth = framebuffer->width;
				int pixelOffsetX;
				bool inMargin;
				bool okAge;

				if (fbMatchWidth == 512)
					fbMatchWidth = 480;
				pixelOffsetX = ((offset / fb_bpp) % framebuffer->fb_stride);
				inMargin = pixelOffsetX >= fbMatchWidth && (pixelOffsetX + (loadBytes / fb_bpp) <= framebuffer->fb_stride);

				/* The offset check here means, in the context of the loop, that we'll pick
				 * the framebuffer with the smallest offset. This is yet another framebuffer matching
				 * loop with its own rules, eventually we'll probably want to do something
				 * more systematic. */
				okAge = !psp_compat_flags()->LoadCLUTFromCurrentFrameOnly || framebuffer->last_frame_render == gpuStats.totals.numFlips; /* Here we can try heuristics. */
				if (matchRange && !inMargin && offset < (int)tc->clutRenderOffset)
				{
					if (okAge)
					{
						WARN_LOG_N_TIMES(clutfb, 5, LOG_TexCache, "Detected LoadCLUT(%d bytes) from framebuffer %08x (%s), last render %d frames ago, byte offset %d, pixel offset %d",
							loadBytes, fb_address, GeBufferFormatToString(framebuffer->fb_format), gpuStats.totals.numFlips - framebuffer->last_frame_render, offset, offset / fb_bpp);
						framebuffer->last_frame_clut = gpuStats.totals.numFlips;
						/* Also mark used so it's not decimated. */
						framebuffer->last_frame_used = gpuStats.totals.numFlips;
						framebuffer->usageFlags |= FB_USAGE_CLUT;
						bestClutAddress = framebuffer->fb_address;
						tc->clutRenderOffset = (u32)offset;
						chosenFramebuffer = framebuffer;
						if (offset == 0)
						{
							/* Not gonna find a better match according to the smallest-offset rule, so we'll go with this one. */
							break;
						}
					}
					else
					{
						WARN_LOG(LOG_TexCache, "Ignoring CLUT load from %d frames old buffer at %08x", gpuStats.totals.numFlips - framebuffer->last_frame_render, fb_address);
					}
				}
			}
		}

		/* To turn off dynamic CLUT (for demonstration or testing purposes), add "false &&" to this check. */
		if (chosenFramebuffer && chosenFramebuffer->fbo)
		{
			u32 fb_bpp;
			int totalPixelsOffset;
			int clutYOffset;
			int clutXOffset;
			int scale;

			tc->clutRenderAddress = bestClutAddress;

			if (!tc->dynamicClutTemp)
			{
				FramebufferDesc desc;

				memset(&desc, 0, sizeof(desc));
				desc.width = 512;
				desc.height = 1;
				desc.depth = 1;
				desc.numLayers = 1;
				desc.multiSampleLevel = 0;
				desc.tag = "dynamic_clut";
				tc->dynamicClutFbo = draw_create_framebuffer(tc->draw, &desc);
				desc.tag = "dynamic_clut_temp";
				tc->dynamicClutTemp = draw_create_framebuffer(tc->draw, &desc);
			}

			/* We'll need to copy from the offset. */
			fb_bpp = BufferFormatBytesPerPixel(chosenFramebuffer->fb_format);
			totalPixelsOffset = tc->clutRenderOffset / fb_bpp;
			clutYOffset = totalPixelsOffset / chosenFramebuffer->fb_stride;
			clutXOffset = totalPixelsOffset % chosenFramebuffer->fb_stride;
			scale = chosenFramebuffer->renderScaleFactor;

			/* Copy the pixels to our temp clut, scaling down if needed and wrapping. */
			fbm_blit_raster(tc->framebuffers,
				chosenFramebuffer->fbo, clutXOffset * scale, clutYOffset * scale, (clutXOffset + 512.0f) * scale, (clutYOffset + 1.0f) * scale,
				tc->dynamicClutTemp, 0.0f, 0.0f, 512.0f, 1.0f,
				false, scale, draw2d_pipeline(tc->draw2D, DRAW2D_COPY_COLOR_RECT2LIN), "copy_clut_to_temp");

			fbm_rebind(tc->framebuffers, "after_copy_clut_to_temp");
			tc->clutRenderFormat = chosenFramebuffer->fb_format;
		}
	}

	/* It's possible for a game to load CLUT outside valid memory without crashing, should result in zeroes. */
	bytes = ClampValidSizeAt(clutAddr, loadBytes);
	if (tc->clutRenderAddress != 0xFFFFFFFF && psp_compat_flags()->AllowDownloadCLUT)
		fbm_download_for_clut(tc->framebuffers, tc->clutRenderAddress, tc->clutRenderOffset + bytes);
	MemcpyFromGuestUnchecked(tc->clutBufRaw, clutAddr, bytes);
	if (bytes < loadBytes)
		memset((u8 *)tc->clutBufRaw + bytes, 0x00, loadBytes - bytes);

	/* Reload the clut next time. */
	tc->clutLastFormat = 0xFFFFFFFF;
	tc->clutMaxBytes = MAX(tc->clutMaxBytes, loadBytes);
}

static replaced_texture_t *find_replacement(texture_cache_t *tc, TexCacheEntry *entry, int *w, int *h, int *d)
{
	replaced_texture_t *replaced;

	if (*d != 1)
	{
		/* We don't yet support replacing 3D textures. */
		return NULL;
	}

	/* Short circuit the non-enabled case.
	 * Otherwise, due to bReplaceTexturesAllowLate, we'll still spawn tasks looking for replacements
	 * that then won't be used. */
	if (!texture_replacer_enabled(tc->replacer))
		return NULL;

	if (entry->status & TEX_STATUS_VIDEO)
		return NULL;

	replaced = texture_replacer_find(tc->replacer, cache_key(entry->addr, entry->format, entry->dim, entry->cluthash), entry->fullhash, *w, *h);
	if (!replaced)
		return NULL;
	entry->replaced = replaced; /* we know it's non-null here. */
	poll_replacement(tc, entry, w, h, d);
	return replaced;
}

static void poll_replacement(texture_cache_t *tc, TexCacheEntry *entry, int *w, int *h, int *d)
{
	/* A texture that is still loading is picked up on a later frame. */
	if (replaced_texture_poll(entry->replaced, texture_replacer_frame(tc->replacer)))
	{
		if (replaced_texture_state(entry->replaced) == REPLACEMENT_ACTIVE)
		{
			*w = entry->replaced->levels[0].full_width;
			*h = entry->replaced->levels[0].full_height;
			/* Consider it already "scaled.". */
			entry->status |= TEX_STATUS_IS_SCALED_OR_REPLACED;
		}

		/* Remove the flag, even if it was invalid. */
		entry->status &= ~TEX_STATUS_TO_REPLACE;
	}

	switch (replaced_texture_state(entry->replaced))
	{
	case REPLACEMENT_UNLOADED:
	case REPLACEMENT_PENDING:
		/* Make sure we keep polling. */
		entry->status |= TEX_STATUS_TO_REPLACE;
		break;
	default:
		break;
	}
}

/* To the other order of channels, also in place */
static void convert_colors(void *dstBuf, const void *srcBuf, GETextureFormat fmt, int numPixels)
{
	switch (fmt)
	{
	case GE_TFMT_4444:
		ConvertRGBA4444ToABGR4444((u16 *)dstBuf, (const u16 *)srcBuf, numPixels);
		break;
		/* Final Fantasy 2 uses this heavily in animated textures. */
	case GE_TFMT_5551:
		ConvertRGBA5551ToABGR1555((u16 *)dstBuf, (const u16 *)srcBuf, numPixels);
		break;
	case GE_TFMT_5650:
		ConvertRGB565ToBGR565((u16 *)dstBuf, (const u16 *)srcBuf, numPixels);
		break;
	default:
		/* No need to convert RGBA8888, right order already */
		if (dstBuf != srcBuf)
			memcpy(dstBuf, srcBuf, numPixels * sizeof(u32));
		break;
	}
}

static void to_rgba8888(GETextureFormat format, u32 *dst, const u16 *src, u32 numPixels)
{
	switch (format)
	{
	case GE_TFMT_4444:
		ConvertRGBA4444ToRGBA8888(dst, src, numPixels);
		break;
	case GE_TFMT_5551:
		ConvertRGBA5551ToRGBA8888(dst, src, numPixels);
		break;
	case GE_TFMT_5650:
		ConvertRGB565ToRGBA8888(dst, src, numPixels);
		break;
	default:
		break;
	}
}

/* How much source a decode actually touches. Rows sit `stride` apart, but each row reads `width`
 * of them, and the two come from independent GE registers - so when width > stride the last row
 * reaches past the end of its own stride. Anything bounding the source has to take both into
 * account, or we read past what we checked. Texels for the linear formats, 4x4 blocks for DXT. */
static uint32_t SourceExtent(int width, int stride, int rows)
{
	uint32_t extra;

	if (rows <= 0)
		return 0;
	extra = width > stride ? (uint32_t)(width - stride) : 0;
	return (uint32_t)stride * (uint32_t)rows + extra;
}

/* By the bits that all texels have set */
static bool is_solid(u32 alphaSum, u32 fullAlphaMask)
{
	return fullAlphaMask != 0 && (alphaSum & fullAlphaMask) == fullAlphaMask;
}

static bool decode_dxt(int n, uint8_t *out, int outPitch, uint32_t texaddr, const uint8_t *texptr, int w, int h, int bufw)
{
	const size_t blockBytes = n == 1 ? sizeof(DXT1Block) : sizeof(DXT3Block);
	uint32_t *dst = (uint32_t *)out;
	int outPitch32 = outPitch / sizeof(uint32_t);

	/* Blocks are laid out in rows of bufw/4, but a row decodes w/4 of them - and when w > bufw
	 * that runs on into the next row's blocks, which is what the software sampler does too (see
	 * the DXT cases in Sampler.c). So don't stop at bufw, just make sure the check covers it. */
	const int blocksPerRow = MAX(bufw / 4, 1);
	const int blockRows = (h + 3) / 4;
	const int rowBlocks = (w + 3) / 4;
	const uint32_t neededBlocks = SourceExtent(rowBlocks, blocksPerRow, blockRows);
	bool solid;
	int y;

	if (!IsValidRange(texaddr, neededBlocks * blockBytes))
	{
		uint32_t limited;
		uint32_t availableBlocks;
		uint32_t lastRowBlocks;

		ERROR_LOG(LOG_TexCache, "DXT%d texture extends beyond valid RAM: %08x + %d x %d (w=%d)", n, texaddr, bufw, h, w);
		limited = ClampValidSizeAt(texaddr, neededBlocks * blockBytes);
		/* Drop block rows until the last one's blocks fit too. This might land on 0, but try to
		 * decode what we can (might even be how the PSP behaves.) */
		availableBlocks = (uint32_t)(limited / blockBytes);
		lastRowBlocks = MAX(rowBlocks, blocksPerRow);
		h = availableBlocks >= lastRowBlocks ? (int)((availableBlocks - lastRowBlocks) / blocksPerRow + 1) * 4 : 0;
	}

	solid = n == 1;
	for (y = 0; y < h; y += 4)
	{
		u32 blockIndex = (y / 4) * blocksPerRow;
		int blockHeight = MIN(h - y, 4);
		int x;

		for (x = 0; x < w; x += 4)
		{
			int blockWidth = MIN(w - x, 4);
			uint32_t *to = dst + outPitch32 * y + x;

			if (n == 1)
				solid &= DecodeDXT1Block(to, (const DXT1Block *)texptr + blockIndex, outPitch32, blockWidth, blockHeight) != 0;
			else if (n == 3)
				DecodeDXT3Block(to, (const DXT3Block *)texptr + blockIndex, outPitch32, blockWidth, blockHeight);
			else
				DecodeDXT5Block(to, (const DXT5Block *)texptr + blockIndex, outPitch32, blockWidth, blockHeight);
			blockIndex++;
		}
	}

	/* (The other formats are made for alpha, so they count as having it.) */
	return solid;
}

static u32 ClutFormatToFullAlpha(GEPaletteFormat fmt, bool reverseColors)
{
	switch (fmt)
	{
	case GE_CMODE_16BIT_ABGR4444:
		return reverseColors ? 0x000F : 0xF000;
	case GE_CMODE_16BIT_ABGR5551:
		return reverseColors ? 0x0001 : 0x8000;
	case GE_CMODE_32BIT_ABGR8888:
		return 0xFF000000;
	case GE_CMODE_16BIT_BGR5650:
		return 0;
	default:
		return 0;
	}
}

static u32 TfmtRawToFullAlpha(GETextureFormat fmt)
{
	switch (fmt)
	{
	case GE_TFMT_4444:
		return 0xF000;
	case GE_TFMT_5551:
		return 0x8000;
	case GE_TFMT_8888:
		return 0xFF000000;
	case GE_TFMT_5650:
		return 0;
	default:
		return 0;
	}
}

/* Used for converting CLUT4 to CLUT8.
 * Could SIMD or whatever, though will hardly be a bottleneck. */
static void Expand4To8Bits(u8 *dest, const u8 *src, int srcWidth)
{
	int i;

	for (i = 0; i < (srcWidth + 1) / 2; i++)
	{
		u8 lower = src[i] & 0xF;
		u8 upper = src[i] >> 4;

		dest[i * 2] = lower;
		dest[i * 2 + 1] = upper;
	}
}

/* A level's rows. Swizzled ones are unswizzled eight at a time, a band of blocks, which then stays in the
 * CPU's cache, rather than the whole level first. */
typedef struct TexRows
{
	const u8 *base;
	u32 rowBytes;
	u8 *band; /* NULL if there is nothing to do. */
	int bandY;
} TexRows;

static const u8 *row_at(TexRows *rows, int y)
{
	if (!rows->band)
		return rows->base + rows->rowBytes * y;
	if ((y & ~7) != rows->bandY)
	{
		rows->bandY = y & ~7;
		DoUnswizzleTex16(rows->base + rows->rowBytes * rows->bandY, (u32 *)rows->band, rows->rowBytes / 16, 1, rows->rowBytes);
	}
	return rows->band + rows->rowBytes * (y & 7);
}

/* bytesPerPixel is 0 for 4-bit indices. */
static TexRows rows_of(texture_cache_t *tc, const u8 *texptr, int w, int h, int bufw, int bytesPerPixel, bool swizzled)
{
	/* The band starts away from a page boundary, where outputs usually start too: loads a
	 * multiple of 4 KiB from recent stores stall on x86. */
	const size_t skew = 528;
	TexRows rows;

	rows.base = texptr;
	rows.rowBytes = bytesPerPixel == 0 ? bufw / 2 : bufw * bytesPerPixel;
	rows.band = NULL;
	rows.bandY = -1;
	if (!swizzled)
		return rows;
	if (w > bufw)
	{
		/* Rows wider than bufw read on into the next ones, so those still want the whole level.
		 * What the last ones read past the end is zeros. */
		const uint32_t texels = SourceExtent(w, bufw, (h + 7) & ~7);

		tex_buffer_fit(&tc->unswizzled, texels);
		memset(tc->unswizzled.data, 0, texels * sizeof(u32));
		DoUnswizzleTex16(texptr, tc->unswizzled.data, rows.rowBytes / 16, (h + 7) / 8, rows.rowBytes);
		rows.base = (const u8 *)tc->unswizzled.data;
		return rows;
	}
	tex_buffer_fit(&tc->unswizzled, skew + rows.rowBytes * 2);
	rows.band = (u8 *)(tc->unswizzled.data + skew);
	return rows;
}

bool texture_cache_decode(texture_cache_t *tc, u8 *out, int outPitch, GETextureFormat format, GEPaletteFormat clutformat, uint32_t texaddr, int level, int bufw, int flags)
{
	u32 alphaSum = 0xFFFFFFFF;
	u32 fullAlphaMask = 0x0;

	bool expandTo32bit = (flags & TEX_DECODE_EXPAND32) != 0;
	bool reverseColors = (flags & TEX_DECODE_REVERSE_COLORS) != 0;
	bool toClut8 = (flags & TEX_DECODE_TO_CLUT8) != 0;

	bool swizzled = gstate_is_texture_swizzled();
	int w;
	int h;
	u32 ppgeOffset;
	bool isPPGE;
	const u8 *texptr;
	int bpp;
	uint32_t bytesPerRow;
	uint32_t rowCount;
	uint32_t neededBytes;

	if ((texaddr & 0x00600000) != 0 && IsVRAMAddress(texaddr))
	{
		/* This means it's in a mirror, possibly a swizzled mirror.  Let's report. */
		WARN_LOG_ONCE(texmirror, LOG_TexCache, "Decoding texture from VRAM mirror at %08x swizzle=%d", texaddr, swizzled ? 1 : 0);
		if ((texaddr & 0x00200000) == 0x00200000)
		{
			/* Technically 2 and 6 are slightly different, but this is better than nothing probably.
			 * We should only see this with depth textures anyway which we don't support uploading (yet). */
			swizzled = !swizzled;
		}
		/* Note that (texaddr & 0x00600000) == 0x00600000 is very likely to be depth texturing. */
	}

	w = gstate_texture_width(level);
	h = gstate_texture_height(level);

	isPPGE = IsPPGEAtlasFakeAddress(texaddr, &ppgeOffset);

	texptr = isPPGE ? (PPGeAtlasGetData() + ppgeOffset) : GetPointerOrException(texaddr);

	/* Validate the texture data fits in mapped RAM, like the DXT path does.
	 * texaddr/bufw/w/h are all guest-controlled via the GE display list. */
	bpp = textureBitsPerPixel[format];
	bytesPerRow = (bpp * bufw) / 8;
	/* Swizzled textures are read in 8-row blocks, rounding the height up. */
	rowCount = swizzled ? ((h + 7) & ~7) : h;
	neededBytes = (bpp * SourceExtent(w, bufw, rowCount) + 7) / 8;
	if (bytesPerRow > 0 && !isPPGE && !IsValidRange(texaddr, neededBytes))
	{
		uint32_t limited;
		uint32_t availableTexels;
		uint32_t lastRowTexels;

		ERROR_LOG(LOG_TexCache, "Texture extends beyond valid RAM: %08x + %d x %d (w=%d)", texaddr, bufw, h, w);
		limited = ClampValidSizeAt(texaddr, neededBytes);
		/* Drop rows until the last one's w texels fit too, not just its bufw stride. */
		availableTexels = (limited * 8) / bpp;
		lastRowTexels = MAX(w, bufw);
		h = availableTexels >= lastRowTexels ? (int)((availableTexels - lastRowTexels) / bufw + 1) : 0;
		if (swizzled)
			h &= ~7;
	}

	switch (format)
	{
	case GE_TFMT_CLUT4:
	{
		const bool mipmapShareClut = gstate_is_clut_shared_for_mipmaps();
		const int clutSharingOffset = mipmapShareClut ? 0 : level * 16;

		TexRows rows = rows_of(tc, texptr, w, h, bufw, 0, swizzled);

		if (toClut8)
		{
			int y;
			/* We just need to expand from 4 to 8 bits. */
			for (y = 0; y < h; ++y)
				Expand4To8Bits((u8 *)out + outPitch * y, row_at(&rows, y), w);
			/* We can't know anything about alpha. */
			return false;
		}

		switch (clutformat)
		{
		case GE_CMODE_16BIT_BGR5650:
		case GE_CMODE_16BIT_ABGR5551:
		case GE_CMODE_16BIT_ABGR4444:
		{
			/* The w > 1 check is to not need a case that handles a single pixel
			 * in deindex4_row_ramp. */
			if (tc->clutAlphaLinear && mipmapShareClut && !expandTo32bit && w >= 4)
			{
				int y;
				/* We don't bother with fullalpha here (clutAlphaLinear)
				 * Here, reverseColors means the CLUT is already reversed. */
				for (y = 0; y < h; ++y)
					deindex4_row_ramp((u16 *)(out + outPitch * y), row_at(&rows, y), w, tc->clutAlphaLinearColor, !reverseColors);
			}
			else
			{
				/* Need to have the "un-reversed" (raw) CLUT here since we are using a generic conversion function. */
				if (expandTo32bit)
				{
					/* We simply expand the CLUT to 32-bit, then we deindex as usual. Probably the fastest way. */
					const u16 *clut = (const u16 *)(tc->clutBufRaw) + clutSharingOffset;
					const int clutStart = gstate_clut_index_start_pos();
					int y;

					if (gstate_clut_index_shift() == 0 || gstate_clut_index_mask() <= 16)
					{
						to_rgba8888((GETextureFormat)clutformat, tc->expandClut + clutStart, clut + clutStart, 16);
					}
					else
					{
						/* To be safe for shifts and wrap around, convert the entire CLUT. */
						to_rgba8888((GETextureFormat)clutformat, tc->expandClut, clut, 512);
					}
					fullAlphaMask = 0xFF000000;
					for (y = 0; y < h; ++y)
						deindex4_row32((u32 *)(out + outPitch * y), row_at(&rows, y), w, tc->expandClut, &alphaSum);
				}
				else
				{
					/* If we're reversing colors, the CLUT was already reversed, no special handling needed. */
					const u16 *clut = (const u16 *)(tc->clutBuf) + clutSharingOffset;
					int y;

					fullAlphaMask = ClutFormatToFullAlpha(clutformat, reverseColors);
					for (y = 0; y < h; ++y)
						deindex4_row16((u16 *)(out + outPitch * y), row_at(&rows, y), w, clut, &alphaSum);
				}
			}

			if (clutformat == GE_CMODE_16BIT_BGR5650)
			{
				/* Our formula at the end of the function can't handle this cast so we return early. */
				return true;
			}
		}
		break;

		case GE_CMODE_32BIT_ABGR8888:
		{
			const u32 *clut = (const u32 *)(tc->clutBuf) + clutSharingOffset;
			int y;

			fullAlphaMask = 0xFF000000;
			for (y = 0; y < h; ++y)
				deindex4_row32((u32 *)(out + outPitch * y), row_at(&rows, y), w, clut, &alphaSum);
		}
		break;

		default:
			ERROR_LOG(LOG_TexCache, "Unknown CLUT4 texture mode %d", gstate_clut_palette_format());
			return false;
		}
	}
	break;

	case GE_TFMT_CLUT8:
		if (toClut8)
		{
			TexRows rows = rows_of(tc, texptr, w, h, bufw, 1, gstate_is_texture_swizzled());
			int y;
			/* After deswizzling, we are in the correct format and can just copy. */
			for (y = 0; y < h; ++y)
				memcpy((u8 *)out + outPitch * y, row_at(&rows, y), w);
			/* We can't know anything about alpha. */
			return false;
		}
		return decode_indexed(tc, out, outPitch, w, h, level, texptr, 1, bufw, reverseColors, expandTo32bit);

	case GE_TFMT_CLUT16:
		return decode_indexed(tc, out, outPitch, w, h, level, texptr, 2, bufw, reverseColors, expandTo32bit);

	case GE_TFMT_CLUT32:
		return decode_indexed(tc, out, outPitch, w, h, level, texptr, 4, bufw, reverseColors, expandTo32bit);

	case GE_TFMT_4444:
	case GE_TFMT_5551:
	case GE_TFMT_5650:
	{
		TexRows rows = rows_of(tc, texptr, w, h, bufw, 2, swizzled);

		fullAlphaMask = TfmtRawToFullAlpha(format);
		if (expandTo32bit)
		{
			int y;
			/* This is OK even if reverseColors is on, because it expands to the 8888 format which is the same in reverse mode. */
			for (y = 0; y < h; ++y)
			{
				const u16 *row = (const u16 *)row_at(&rows, y);

				CheckMask16(row, w, &alphaSum);
				to_rgba8888(format, (u32 *)(out + outPitch * y), row, w);
			}
		}
		else if (reverseColors)
		{
			int y;
			/* Just check the input's alpha to reuse code. TODO: make a specialized ReverseColors that checks as we go. */
			for (y = 0; y < h; ++y)
			{
				const u8 *row = row_at(&rows, y);

				CheckMask16((const u16 *)row, w, &alphaSum);
				convert_colors(out + outPitch * y, row, format, w);
			}
		}
		else
		{
			int y;

			for (y = 0; y < h; ++y)
				CopyAndSumMask16((u16 *)(out + outPitch * y), (const u16 *)row_at(&rows, y), w, &alphaSum);
		}
	}
		if (format == GE_TFMT_5650)
			return true;
		break;

	case GE_TFMT_8888:
	{
		TexRows rows = rows_of(tc, texptr, w, h, bufw, 4, swizzled);

		fullAlphaMask = TfmtRawToFullAlpha(format);
		if (reverseColors)
		{
			int y;

			for (y = 0; y < h; ++y)
			{
				const u8 *row = row_at(&rows, y);

				CheckMask32((const u32 *)row, w, &alphaSum);
				convert_colors(out + outPitch * y, row, format, w);
			}
		}
		else
		{
			int y;

			for (y = 0; y < h; ++y)
				CopyAndSumMask32((u32 *)(out + outPitch * y), (const u32 *)row_at(&rows, y), w, &alphaSum);
		}
	}
	break;

	case GE_TFMT_DXT1:
		return decode_dxt(1, out, outPitch, texaddr, texptr, w, h, bufw);

	case GE_TFMT_DXT3:
		return decode_dxt(3, out, outPitch, texaddr, texptr, w, h, bufw);

	case GE_TFMT_DXT5:
		return decode_dxt(5, out, outPitch, texaddr, texptr, w, h, bufw);

	default:
		ERROR_LOG(LOG_TexCache, "Unknown Texture Format %d!!!", format);
		break;
	}

	return is_solid(alphaSum, fullAlphaMask);
}

static bool decode_indexed(texture_cache_t *tc, u8 *out, int outPitch, int w, int h, int level, const u8 *texptr, int bytesPerIndex, int bufw, bool reverseColors, bool expandTo32Bit)
{
	TexRows rows = rows_of(tc, texptr, w, h, bufw, bytesPerIndex, gstate_is_texture_swizzled());

	/* Misshitsu no Sacrifice has separate CLUT data, this is a hack to allow it.
	 * Normally separate CLUTs are not allowed for 8-bit or higher indices. */
	const bool mipmapShareClut = gstate_is_clut_shared_for_mipmaps() || gstate_clut_load_blocks() != 0x40;
	const int clutSharingOffset = mipmapShareClut ? 0 : (level & 1) * 256;

	GEPaletteFormat palFormat = (GEPaletteFormat)gstate_clut_palette_format();

	const u16 *clut16 = (const u16 *)tc->clutBuf + clutSharingOffset;
	const u32 *clut32 = (const u32 *)tc->clutBuf + clutSharingOffset;
	u32 alphaSum;
	u32 fullAlphaMask;

	if (expandTo32Bit && palFormat != GE_CMODE_32BIT_ABGR8888)
	{
		const u16 *clut16raw = (const u16 *)tc->clutBufRaw + clutSharingOffset;
		/* It's possible to access the latter half of the CLUT using the start pos. */
		const int clutStart = gstate_clut_index_start_pos();

		if (clutStart > 256)
		{
			/* Access wraps around when start + index goes over. */
			to_rgba8888((GETextureFormat)palFormat, tc->expandClut, clut16raw, 512);
		}
		else
		{
			to_rgba8888((GETextureFormat)palFormat, tc->expandClut + clutStart, clut16raw + clutStart, 256);
		}
		clut32 = tc->expandClut;
		palFormat = GE_CMODE_32BIT_ABGR8888;
	}

	alphaSum = 0xFFFFFFFF;
	fullAlphaMask = ClutFormatToFullAlpha(palFormat, reverseColors);

	switch (palFormat)
	{
	case GE_CMODE_16BIT_BGR5650:
	case GE_CMODE_16BIT_ABGR5551:
	case GE_CMODE_16BIT_ABGR4444:
	{
		int y;

		for (y = 0; y < h; ++y)
			deindex_row16((u16 *)(out + outPitch * y), row_at(&rows, y), bytesPerIndex, w, clut16, &alphaSum);
	}
	break;

	case GE_CMODE_32BIT_ABGR8888:
	{
		int y;

		for (y = 0; y < h; ++y)
			deindex_row32((u32 *)(out + outPitch * y), row_at(&rows, y), bytesPerIndex, w, clut32, &alphaSum);
	}
	break;

	default:
		ERROR_LOG(LOG_TexCache, "Unhandled clut texture mode %d!!!", gstate_clut_palette_format());
		break;
	}

	if (palFormat == GE_CMODE_16BIT_BGR5650)
		return true;
	else
		return is_solid(alphaSum, fullAlphaMask);
}

void texture_cache_apply_sampler(texture_cache_t *tc, const TextureApplyResult *result, bool flatZ, bool pixelMapped)
{
	SamplerCacheKey key;

	if (result->framebuffer)
		key = framebuffer_sampler(result->framebuffer->bufferWidth, result->framebuffer->bufferHeight, pixelMapped);
	else
		key = texture_sampler(tc, !result->entry || (result->entry->status & TEX_STATUS_NO_MIPS) ? 0 : result->entry->maxLevel, result->entry, flatZ, pixelMapped);
	tc->ops->apply_sampler(tc, &key);
}

/* Can we depalettize the bufferFormat as texFormat at all?
 * This refers to both in-fragment-shader depal and "traditional" depal through a separate pass. */
static bool CanDepalettizeBufferAs(GETextureFormat texFormat, GEBufferFormat bufferFormat)
{
	if (IsClutFormat(texFormat))
	{
		switch (bufferFormat)
		{
		case GE_FORMAT_4444:
		case GE_FORMAT_565:
		case GE_FORMAT_5551:
		case GE_FORMAT_DEPTH16:
			if (texFormat == GE_TFMT_CLUT16)
				return true;
			if (texFormat == GE_TFMT_CLUT8 && bufferFormat == GE_FORMAT_5551 && psp_compat_flags()->SOCOMClut8Replacement)
			{
				/* Wacky case from issue #16210 (SOCOM etc). */
				return true;
			}
			break;
		case GE_FORMAT_8888:
			if (texFormat == GE_TFMT_CLUT32 || texFormat == GE_TFMT_CLUT8)
			{
				/* clut8 takes a special depal mode. */
				return true;
			}
			break;
		default:
			return false;
		}
		WARN_LOG(LOG_TexCache, "Invalid CLUT/framebuffer combination: %s vs %s", GeTextureFormatToString(texFormat), GeBufferFormatToString(bufferFormat));
		return false;
	}
	else if (texFormat == GE_TFMT_5650 && bufferFormat == GE_FORMAT_DEPTH16)
	{
		/* We can also "depal" 565 format, this is used to read depth buffers as 565 on occasion (#15491). */
		return true;
	}
	return false;
}

/* If the palette is detected as a smooth ramp, we can interpolate for higher color precision.
 * But we only do it if the mask/shift exactly matches a color channel, else something different might be going
 * on and we definitely don't want to interpolate.
 * Great enhancement for Test Drive and Manhunt 2. */
static bool CanUseSmoothDepal(GEBufferFormat framebufferFormat, const ClutTexture *clutTexture)
{
	u32 i;

	if (!clutTexture)
		return false;
	for (i = 0; i < CLUT_MAX_RAMPS; i++)
	{
		if (gstate_clut_index_start_pos() == clutTexture->rampStarts[i] &&
			gstate_clut_index_mask() < clutTexture->rampLengths[i])
		{
			switch (framebufferFormat)
			{
			case GE_FORMAT_565:
				if (gstate_clut_index_shift() == 0 || gstate_clut_index_shift() == 11)
					return gstate_clut_index_mask() == 0x1F;
				else if (gstate_clut_index_shift() == 5)
					return gstate_clut_index_mask() == 0x3F;
				break;
			case GE_FORMAT_5551:
				if (gstate_clut_index_shift() == 0 || gstate_clut_index_shift() == 5 || gstate_clut_index_shift() == 10)
					return gstate_clut_index_mask() == 0x1F;
				break;
			default:
				/* No uses for the other formats yet, add if needed. */
				break;
			}
		}
	}
	return false;
}

static bool clut_is_solid(const texture_cache_t *tc, GEPaletteFormat format)
{
	const int colors = tc->clutMaxBytes / (format == GE_CMODE_32BIT_ABGR8888 ? 4 : 2);
	u32 alphaSum = 0xFFFFFFFF;

	if (format == GE_CMODE_16BIT_BGR5650)
		return true;
	if (format == GE_CMODE_32BIT_ABGR8888)
		CheckMask32(tc->clutBufRaw, colors, &alphaSum);
	else
		CheckMask16((const u16 *)tc->clutBufRaw, colors, &alphaSum);
	return is_solid(alphaSum, ClutFormatToFullAlpha(format, false));
}

static void apply_framebuffer(texture_cache_t *tc, VirtualFramebuffer *framebuffer, GETextureFormat texFormat, RasterChannel channel)
{
	const Draw2DPipeline *textureShader = NULL;

	const bool depth = channel == RASTER_DEPTH;
	const GEBufferFormat fbFormat = depth ? GE_FORMAT_DEPTH16 : framebuffer->fb_format;
	const bool need_depalettize = CanDepalettizeBufferAs(texFormat, fbFormat);
	const bool selfRender = tc->framebuffers->currentRenderVfb == framebuffer;
	GEPaletteFormat clutFormat;
	const ClutTexture *clutTexture;
	bool smoothedDepal;
	u32 depthUpperBits;

	/* Shader depal is not supported during 3D texturing or depth texturing, and requires 32-bit integer instructions in the shader. */
	bool useShaderDepal = !selfRender && !depth && tc->clutRenderAddress == 0xFFFFFFFF &&
		!gstate_c.curTextureIs3D &&
		tc->draw->shaderLanguageDesc.bitwiseOps &&
		!(texFormat == GE_TFMT_CLUT8 && fbFormat == GE_FORMAT_5551); /* socom */

	switch (tc->draw->shaderLanguageDesc.shaderLanguage)
	{
	case D3D9_TOKENS:
		useShaderDepal = false;
		break;
	case GLSL_1xx:
		/* Force off for now, in case <= GLSL 1.20 or GLES 2, which don't support switch-case. */
		useShaderDepal = false;
		break;
	default:
		break;
	}

	clutFormat = gstate_clut_palette_format();
	clutTexture = NULL;
	smoothedDepal = false;
	depthUpperBits = 0;

	if (need_depalettize)
	{
		if (tc->clutRenderAddress == 0xFFFFFFFF)
		{
			clutTexture = clut_cache_get(&tc->clutTextures, clutFormat, tc->clutHash, tc->clutBufRaw);
			smoothedDepal = CanUseSmoothDepal(fbFormat, clutTexture);
		}
		else
		{
			/* The CLUT texture is dynamic, it's the framebuffer pointed to by clutRenderAddress.
			 * Instead of texturing directly from that, we copy to a temporary CLUT texture. */
			GEBufferFormat expectedCLUTBufferFormat = (GEBufferFormat)clutFormat;

			/* OK, figure out what format we want our framebuffer in, so it can be reinterpreted if needed.
			 * If no reinterpretation is needed, we'll automatically just get a copy shader. */
			float scaleFactorX = 1.0f;
			const Draw2DPipeline *reinterpret = draw2d_reinterpret_pipeline(&tc->framebuffers->draw2D, tc->clutRenderFormat, expectedCLUTBufferFormat, &scaleFactorX);

			fbm_blit_raster(tc->framebuffers, tc->dynamicClutTemp, 0.0f, 0.0f, 512.0f, 1.0f, tc->dynamicClutFbo, 0.0f, 0.0f, scaleFactorX * 512.0f, 1.0f, false, 1.0f, reinterpret, "reinterpret_clut");
		}

		if (useShaderDepal)
		{
			SamplerCacheKey samplerKey;
			ShaderDepalMode mode;

			/* Very icky conflation here of native and thin3d rendering. This will need careful work per backend in BindAsClutTexture. */
			tc->ops->bind_clut(tc, clutTexture ? clutTexture->texture : NULL, smoothedDepal);

			fbm_bind_as_texture(tc->framebuffers, 0, framebuffer, BINDFBCOLOR_MAY_COPY_WITH_UV | BINDFBCOLOR_APPLY_TEX_OFFSET, DRAW_ALL_LAYERS);
			/* Vulkan needs to do some extra work here to pick out the native handle from Draw. */
			if (tc->ops->bound_framebuffer)
				tc->ops->bound_framebuffer(tc);

			samplerKey = framebuffer_sampler(framebuffer->bufferWidth, framebuffer->bufferHeight, false);
			samplerKey.flags &= ~(SAMPLER_MAG_LINEAR | SAMPLER_MIN_LINEAR);
			tc->ops->apply_sampler(tc, &samplerKey);

			mode = SHADER_DEPAL_NORMAL;
			if (texFormat == GE_TFMT_CLUT8 && fbFormat == GE_FORMAT_8888)
			{
				mode = SHADER_DEPAL_CLUT8_8888;
				smoothedDepal = false; /* just in case */
			}
			else if (smoothedDepal)
			{
				mode = SHADER_DEPAL_SMOOTHED;
			}

			gstate_c_dirty(DIRTY_DEPAL | DIRTY_FRAGMENTSHADER_STATE);
			gstate_c_set_shader_depal(mode, fbFormat);

			gstate_c_set_texture_solid_alpha(clut_is_solid(tc, clutFormat));

			draw_invalidate(tc->draw);
			return;
		}

		depthUpperBits = (depth && framebuffer->fb_format == GE_FORMAT_8888) ? ((gstate_texture_address(0) & 0x600000) >> 20) : 0;

		textureShader = palette_pipeline(tc, texFormat, fbFormat, smoothedDepal, depthUpperBits);
		gstate_c_set_shader_depal(SHADER_DEPAL_OFF, GE_FORMAT_565);
	}

	if (textureShader)
	{
		bool needsDepthXSwizzle = depthUpperBits == 2;

		int depalWidth = framebuffer->renderWidth;
		int texWidth = framebuffer->bufferWidth;
		const KnownVertexBounds *bounds;
		float u1;
		float v1;
		float u2;
		float v2;
		DrawFramebuffer *depalFBO;
		DrawViewport viewport;
		DrawSampler *nearest;
		DrawSampler *clutSampler;

		if (needsDepthXSwizzle)
		{
			texWidth = next_pow2(framebuffer->bufferWidth);
			depalWidth = texWidth * framebuffer->renderScaleFactor;
			gstate_c_dirty(DIRTY_UVSCALEOFFSET);
		}

		/* If min is not < max, then we don't have values (wasn't set during decode.) */
		bounds = &gstate_c.vertBounds;
		u1 = 0.0f;
		v1 = 0.0f;
		u2 = depalWidth;
		v2 = framebuffer->renderHeight;
		if (bounds->minV < bounds->maxV)
		{
			u1 = (bounds->minU + gstate_c.curTextureXOffset) * framebuffer->renderScaleFactor;
			v1 = (bounds->minV + gstate_c.curTextureYOffset) * framebuffer->renderScaleFactor;
			u2 = (bounds->maxU + gstate_c.curTextureXOffset) * framebuffer->renderScaleFactor;
			v2 = (bounds->maxV + gstate_c.curTextureYOffset) * framebuffer->renderScaleFactor;
			/* We need to reapply the texture next time since we cropped UV. */
			gstate_c_dirty(DIRTY_TEXTURE_PARAMS);
		}

		depalFBO = fbm_temp_fbo(tc->framebuffers, TEMP_FBO_DEPAL, depalWidth, framebuffer->renderHeight);
		draw_bind_texture(tc->draw, 0, NULL);
		draw_bind_texture(tc->draw, 1, NULL);
		draw_bind_target(tc->draw, depalFBO, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, "Depal");
		draw_invalidate_framebuffer(tc->draw, FB_INVALIDATION_STORE, DRAW_ASPECT_DEPTH | DRAW_ASPECT_STENCIL);
		draw_set_scissor(tc->draw, u1, v1, u2 - u1, v2 - v1);

		memset(&viewport, 0, sizeof(viewport));
		viewport.Width = (float)depalWidth;
		viewport.Height = (float)framebuffer->renderHeight;
		viewport.MaxDepth = 1.0f;
		draw_set_viewport(tc->draw, &viewport);

		draw_bind_framebuffer_texture(tc->draw, framebuffer->fbo, 0, depth ? DRAW_ASPECT_DEPTH : DRAW_ASPECT_COLOR, DRAW_ALL_LAYERS);
		if (tc->clutRenderAddress == 0xFFFFFFFF)
			draw_bind_texture(tc->draw, 1, clutTexture ? clutTexture->texture : NULL);
		else
			draw_bind_framebuffer_texture(tc->draw, tc->dynamicClutFbo, 1, DRAW_ASPECT_COLOR, 0);
		nearest = tc->draw2D->nearest;
		clutSampler = smoothedDepal ? tc->draw2D->linear : tc->draw2D->nearest;
		draw_bind_sampler(tc->draw, 0, nearest);
		draw_bind_sampler(tc->draw, 1, clutSampler);

		draw2d_blit(tc->draw2D, textureShader, u1, v1, u2, v2, u1, v1, u2, v2, framebuffer->renderWidth, framebuffer->renderHeight, depalWidth, framebuffer->renderHeight, false, framebuffer->renderScaleFactor);

		gpuStats.perFrame.numDepal++;

		gstate_c.curTextureWidth = texWidth;
		gstate_c_dirty(DIRTY_UVSCALEOFFSET);

		draw_bind_texture(tc->draw, 0, NULL);
		fbm_rebind(tc->framebuffers, "ApplyTextureFramebuffer");

		draw_bind_framebuffer_texture(tc->draw, depalFBO, 0, DRAW_ASPECT_COLOR, DRAW_ALL_LAYERS);
		if (tc->ops->bound_framebuffer)
			tc->ops->bound_framebuffer(tc);

		gstate_c_set_texture_solid_alpha(clut_is_solid(tc, clutFormat));

		draw_invalidate(tc->draw);
	}
	else
	{
		fbm_rebind(tc->framebuffers, "ApplyTextureFramebuffer");
		fbm_bind_as_texture(tc->framebuffers, 0, framebuffer, BINDFBCOLOR_MAY_COPY_WITH_UV | BINDFBCOLOR_APPLY_TEX_OFFSET, DRAW_ALL_LAYERS);
		if (tc->ops->bound_framebuffer)
			tc->ops->bound_framebuffer(tc);

		gstate_c_set_shader_depal(SHADER_DEPAL_OFF, GE_FORMAT_565);
		gstate_c_set_texture_solid_alpha(gstate_texture_format() == GE_TFMT_5650);
	}

	/* Since we've drawn using thin3d, might need these. */
	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
}

/* Applies depal to a normal (non-framebuffer) texture, pre-decoded to CLUT8 format. */
static void apply_gpu_clut(texture_cache_t *tc, const TexCacheEntry *entry)
{
	GEPaletteFormat clutFormat;
	GEBufferFormat expectedCLUTBufferFormat;
	float scaleFactorX;
	const Draw2DPipeline *reinterpret;
	const Draw2DPipeline *textureShader;
	int texWidth;
	int texHeight;
	const KnownVertexBounds *bounds;
	float u1;
	float v1;
	float u2;
	float v2;
	DrawFramebuffer *depalFBO;
	DrawViewport viewport;
	DrawSampler *nearest;
	DrawSampler *clutSampler;

	switch (entry->format)
	{
	case GE_TFMT_CLUT4:
	case GE_TFMT_CLUT8:
		break; /* These are OK */
	default:
		return;
	}

	clutFormat = gstate_clut_palette_format();
	/* The CLUT texture is dynamic, it's the framebuffer pointed to by clutRenderAddress.
	 * Instead of texturing directly from that, we copy to a temporary CLUT texture. */
	expectedCLUTBufferFormat = (GEBufferFormat)clutFormat; /* All entries from clutFormat correspond directly to buffer formats. */

	/* OK, figure out what format we want our framebuffer in, so it can be reinterpreted if needed.
	 * If no reinterpretation is needed, we'll automatically just get a copy shader. */
	scaleFactorX = 1.0f;
	reinterpret = draw2d_reinterpret_pipeline(&tc->framebuffers->draw2D, tc->clutRenderFormat, expectedCLUTBufferFormat, &scaleFactorX);
	fbm_blit_raster(tc->framebuffers,
		tc->dynamicClutTemp, 0.0f, 0.0f, 512.0f, 1.0f, tc->dynamicClutFbo, 0.0f, 0.0f, scaleFactorX * 512.0f, 1.0f, false, 1.0f, reinterpret, "reinterpret_clut");

	textureShader = palette_pipeline(tc, GE_TFMT_CLUT8, GE_FORMAT_CLUT8, false, 0);
	if (!textureShader)
		return;
	gstate_c_set_shader_depal(SHADER_DEPAL_OFF, GE_FORMAT_565);

	texWidth = gstate_texture_width(0);
	texHeight = gstate_texture_height(0);

	/* If min is not < max, then we don't have values (wasn't set during decode.) */
	bounds = &gstate_c.vertBounds;
	u1 = 0.0f;
	v1 = 0.0f;
	u2 = texWidth;
	v2 = texHeight;
	if (bounds->minV < bounds->maxV)
	{
		/* These are already in pixel coords! Doesn't seem like we should multiply by texwidth/height. */
		u1 = bounds->minU + gstate_c.curTextureXOffset;
		v1 = bounds->minV + gstate_c.curTextureYOffset;
		u2 = bounds->maxU + gstate_c.curTextureXOffset + 1.0f;
		v2 = bounds->maxV + gstate_c.curTextureYOffset + 1.0f;
		/* We need to reapply the texture next time since we cropped UV. */
		gstate_c_dirty(DIRTY_TEXTURE_PARAMS);
	}

	/* If it nearly covers, just make it cover. This fixes Ridge Racer where the UVs are slightly off and it causes a bright line on the lens flare. */
	if (u1 > 0 && u1 < 3)
		u1 = 0;
	if (v1 > 0 && v1 < 3)
		v1 = 0;

	depalFBO = fbm_temp_fbo(tc->framebuffers, TEMP_FBO_DEPAL, texWidth, texHeight);
	draw_bind_texture(tc->draw, 0, NULL);
	draw_bind_texture(tc->draw, 1, NULL);
	draw_bind_target(tc->draw, depalFBO, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, "Depal");
	draw_invalidate_framebuffer(tc->draw, FB_INVALIDATION_STORE, DRAW_ASPECT_DEPTH | DRAW_ASPECT_STENCIL);
	draw_set_scissor(tc->draw, u1, v1, u2 - u1, v2 - v1);

	memset(&viewport, 0, sizeof(viewport));
	viewport.Width = (float)texWidth;
	viewport.Height = (float)texHeight;
	viewport.MaxDepth = 1.0f;
	draw_set_viewport(tc->draw, &viewport);

	draw_bind_native_texture(tc->draw, 0, tc->ops->native_view(tc, entry));
	draw_bind_framebuffer_texture(tc->draw, tc->dynamicClutFbo, 1, DRAW_ASPECT_COLOR, 0);
	nearest = tc->draw2D->nearest;
	clutSampler = tc->draw2D->nearest;
	draw_bind_sampler(tc->draw, 0, nearest);
	draw_bind_sampler(tc->draw, 1, clutSampler);

	draw2d_blit(tc->draw2D, textureShader, u1, v1, u2, v2, u1, v1, u2, v2, texWidth, texHeight, texWidth, texHeight, false, 1);

	gpuStats.perFrame.numDepal++;

	gstate_c.curTextureWidth = texWidth;
	gstate_c_dirty(DIRTY_UVSCALEOFFSET);

	draw_bind_texture(tc->draw, 0, NULL);
	fbm_rebind(tc->framebuffers, "ApplyTextureFramebuffer");

	draw_bind_framebuffer_texture(tc->draw, depalFBO, 0, DRAW_ASPECT_COLOR, 0);
	if (tc->ops->bound_framebuffer)
		tc->ops->bound_framebuffer(tc);

	/* We don't know about alpha at all. */
	gstate_c_set_texture_solid_alpha(false);

	draw_invalidate(tc->draw);

	/* Since we've drawn using thin3d, might need these. */
	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
}

void texture_cache_device_lost(texture_cache_t *tc)
{
	texture_cache_clear(tc, false);
	clut_cache_set_device(&tc->clutTextures, NULL);
	if (tc->ops->device_lost)
		tc->ops->device_lost(tc);
	tc->draw = NULL;
}

void texture_cache_device_restore(texture_cache_t *tc, DrawContext *draw)
{
	tc->draw = draw;
	clut_cache_set_device(&tc->clutTextures, draw);
	if (tc->ops->device_restore)
		tc->ops->device_restore(tc);
}

void texture_cache_clear(texture_cache_t *tc, bool reuse)
{
	size_t i;

	for (i = 0; i < RBUF_LEN(tc->cache); i++)
		drop_entry(tc, tc->cache[i].entry, reuse);
	for (i = 0; i < RBUF_LEN(tc->second); i++)
		drop_entry(tc, tc->second[i].entry, reuse);
	RBUF_CLEAR(tc->cache);
	RBUF_CLEAR(tc->second);

	draw_drop(tc->dynamicClutFbo);
	draw_drop(tc->dynamicClutTemp);
	/* The dynamic CLUT lived in the framebuffers released above. Fall back to the RAM copy until the next load. */
	tc->clutRenderAddress = 0xFFFFFFFF;
}

/* One type of texture update can happen without the involvement of the CPU: Block transfers.
 * This is done for example for the text rendering in Gran Turismo, where it only uses a single letter
 * worth of texture memory, and for each letter drawn, it just replaces it and then draws. */
void texture_cache_invalidate(texture_cache_t *tc, u32 addr, int size, GPUInvalidationType type)
{
	u32 addr_end;
	u64 startKey;
	u64 endKey;
	size_t i;
	/* They could invalidate inside the texture, let's just give a bit of leeway. */

	addr &= 0x3FFFFFFF;
	addr_end = addr + size;

	if (type == GPU_INVALIDATE_ALL)
	{
		/* This is an active signal from the game that something in the texture cache may have changed. */
		gstate_c_dirty(DIRTY_TEXTURE_IMAGE);
	}
	else
	{
		/* Do a quick check to see if the current texture could potentially be in range. */
		const u32 currentAddr = gstate_texture_address(0);

		if (addr_end >= currentAddr && addr < currentAddr + LARGEST_TEXTURE_SIZE)
			gstate_c_dirty(DIRTY_TEXTURE_IMAGE);
	}

	startKey = (u64)(addr - LARGEST_TEXTURE_SIZE) << 32;
	endKey = (u64)(addr + size + LARGEST_TEXTURE_SIZE) << 32;
	if (endKey < startKey)
		endKey = (u64)-1;

	/* We just loop through all textures in range, and tell them to rehash. */
	for (i = lower_bound(tc->cache, startKey); i < RBUF_LEN(tc->cache) && tc->cache[i].key <= endKey; i++)
	{
		TexCacheEntry *entry = tc->cache[i].entry;
		u32 texAddr = entry->addr;
		/* Intentional underestimate here. */
		u32 texEnd = entry->addr + size_in_ram(entry) / 2;
		/* Quick check for overlap. Yes the check is right. */
		if (addr < texEnd && addr_end > texAddr)
			entry->status |= TEX_STATUS_HASH_RECHECK;
	}
}

bool texture_cache_prepare_build(texture_cache_t *tc, BuildTexturePlan *plan, TexCacheEntry *entry)
{
	int i;
	bool isFakeMipmapChange;
	bool isPPGETexture;
	bool canReplace;

	gpuStats.perFrame.numTexturesDecoded++;

	plan->badMipSizes = false;
	/* maxLevel here is the max level to upload. Not the count. */
	plan->levelsToLoad = entry->maxLevel + 1;
	for (i = 0; i < plan->levelsToLoad; i++)
	{
		/* If encountering levels pointing to nothing, adjust max level. */
		u32 levelTexaddr = gstate_texture_address(i);
		int tw;
		int th;

		if (!IsValidTextureAddress(levelTexaddr))
		{
			plan->levelsToLoad = i;
			break;
		}

		tw = gstate_texture_width(i);
		th = gstate_texture_height(i);

		/* Note: this has to happen before the size-1 break below, or a level like 1x256 under a
		 * 256x256 level 0 is accepted as a valid mip and then decoded into an allocation sized
		 * from the halved level-0 dimensions, overrunning it. */
		if (i > 0)
		{
			int lastW = gstate_texture_width(i - 1);
			int lastH = gstate_texture_height(i - 1);

			if (tw != 1 && tw != (lastW >> 1))
				plan->badMipSizes = true;
			else if (th != 1 && th != (lastH >> 1))
				plan->badMipSizes = true;
		}

		/* If size reaches 1, stop, and override maxlevel. */
		if (tw == 1 || th == 1)
		{
			plan->levelsToLoad = i + 1; /* next level is assumed to be invalid */
			break;
		}
	}

	plan->scaleFactor = tc->standardScaleFactor;
	plan->depth = 1;

	if (plan->hardwareScaling)
		plan->scaleFactor = tc->shaderScaleFactor;

	isFakeMipmapChange = false;
	if (plan->badMipSizes)
	{
		int tw;
		int th;
		bool pure3D;

		isFakeMipmapChange = is_fake_mipmap_change();

		/* Check for pure 3D texture. */
		tw = gstate_texture_width(0);
		th = gstate_texture_height(0);
		pure3D = true;
		for (i = 0; i < plan->levelsToLoad; i++)
		{
			if (gstate_texture_width(i) != tw || gstate_texture_height(i) != th)
			{
				pure3D = false;
				break;
			}
		}

		/* Check early for the degenerate case from Tactics Ogre (EN version, japanese is worse!). */
		if (pure3D && plan->levelsToLoad == 2 && gstate_texture_address(0) == gstate_texture_address(1))
		{
			/* Simply treat it as a regular 2D texture, no fake mipmaps or anything.
			 * levelsToLoad/Create gets set to 1 on the way out from the surrounding if. */
			isFakeMipmapChange = false;
			pure3D = false;
		}
		else if (isFakeMipmapChange)
		{
			/* We don't want to create a volume texture, if this is a "fake mipmap change".
			 * In practice due to the compat flag, the only time we end up here is in JP Tactics Ogre,
			 * or with OpenGL ES 2.0. */
			pure3D = false;
		}

		if (pure3D && tc->draw->caps.texture3DSupported)
		{
			plan->depth = plan->levelsToLoad;
			plan->scaleFactor = 1;
		}

		plan->levelsToLoad = 1;
		plan->levelsToCreate = 1;
	}

	/* We generate missing mipmaps from maxLevel+1 up to this level. maxLevel can get overwritten below
	 * such as when using replacement textures - but let's keep the same amount of levels for generation.
	 * Not all backends will generate mipmaps, and in GL we can't really control the number of levels. */
	plan->levelsToCreate = plan->levelsToLoad;

	plan->w = gstate_texture_width(0);
	plan->h = gstate_texture_height(0);

	isPPGETexture = entry->addr >= PSP_GetKernelMemoryBase() && entry->addr < PSP_GetKernelMemoryEnd();

	/* Don't scale the PPGe texture. */
	if (isPPGETexture)
	{
		plan->scaleFactor = 1;
	}
	else if (!g_DoubleTextureCoordinates)
	{
		/* Refuse to load invalid-ly sized textures, which can happen through display list corruption.
		 * However, turns out some games uses huge textures for font rendering for no apparent reason.
		 * These will only work correctly in the top 512x512 part. So, I've increased the threshold quite a bit.
		 * We probably should handle these differently, by clamping the texture size and texture coordinates, but meh. */
		if (plan->w > 2048 || plan->h > 2048)
		{
			/* Strangely, the homebrew "Kitten Cannon" hits this a bunch, with a clearly invalid 512x32768 texture.
			 * Some noise bit in the texture size command that we might just want to ignore. */
			ERROR_LOG(LOG_TexCache, "Bad texture dimensions: %dx%d", plan->w, plan->h);
			return false;
		}
	}

	if (psp_compat_flags()->ForceLowerResolutionForEffectsOn && gstate_frame_buf_stride() < 0x1E0)
	{
		/* A bit of an esoteric workaround - force off upscaling for static textures that participate directly in small-resolution framebuffer effects.
		 * This fixes the water in Outrun/DiRT 2 with upscaling enabled. */
		plan->scaleFactor = 1;
	}

	if (plan->scaleFactor != 1)
	{
		if (tc->texelsScaledThisFrame >= TEXCACHE_MAX_TEXELS_SCALED && !plan->fastScaler)
		{
			entry->status |= TEX_STATUS_TO_SCALE;
			plan->scaleFactor = 1;
		}
		else
		{
			entry->status &= ~TEX_STATUS_TO_SCALE;
			entry->status |= TEX_STATUS_IS_SCALED_OR_REPLACED;
			tc->texelsScaledThisFrame += plan->w * plan->h;
		}
	}

	plan->isVideo = gpu_is_video(entry->addr);

	if (plan->scaleFactor > 1)
	{
		plan->levelsToLoad = 1;

		if (plan->isVideo)
		{
			/* No upscaling for video textures. */
			plan->scaleFactor = 1;
			plan->levelsToCreate = 1;
		}
	}

	canReplace = !isPPGETexture;
	if (entry->status & TEX_STATUS_CLUT8_INDEXED)
	{
		plan->decodeToClut8 = true;
		/* We only support 1 mip level when doing CLUT on GPU for now.
		 * Supporting more would be possible, just not very interesting until we need it. */
		plan->levelsToCreate = 1;
		plan->levelsToLoad = 1;
		plan->maxPossibleLevels = 1;
		plan->scaleFactor = 1;
		canReplace = false;
	}
	else
	{
		plan->decodeToClut8 = false;
	}

	if (canReplace)
	{
		/* This is the "trigger point" for replacement. */
		plan->replaced = find_replacement(tc, entry, &plan->w, &plan->h, &plan->depth);
		plan->doReplace = plan->replaced && replaced_texture_state(plan->replaced) == REPLACEMENT_ACTIVE;
	}
	else
	{
		plan->replaced = NULL;
		plan->doReplace = false;
	}

	/* NOTE! Last chance to change scale factor here! */

	if (plan->doReplace)
	{
		/* We're replacing, so we won't scale. */
		plan->scaleFactor = 1;
		/* We're ignoring how many levels were specified - instead we just load all available from the replacer. */
		plan->levelsToLoad = plan->replaced->level_count;
		plan->levelsToCreate = plan->levelsToLoad; /* Or more, if we wanted to generate. */
		plan->badMipSizes = false;
		/* But, we still need to create the texture at a larger size. */
		plan->createW = plan->replaced->levels[0].full_width;
		plan->createH = plan->replaced->levels[0].full_height;
	}
	else
	{
		plan->createW = plan->w * plan->scaleFactor;
		plan->createH = plan->h * plan->scaleFactor;
	}

	/* Always load base level texture here */
	plan->baseLevelSrc = 0;
	if (isFakeMipmapChange)
	{
		/* NOTE: Since the level is not part of the cache key, we assume it never changes. */
		plan->baseLevelSrc = MAX(0, gstate_tex_level_offset16() / 16);
		/* Tactics Ogre: If this is an odd level and it has the same texture address the below even level,
		 * let's just say it's the even level for the purposes of replacement.
		 * I assume this is done to avoid blending between levels accidentally?
		 * The Japanese version of Tactics Ogre uses multiple of these "double" levels to fit more characters. */
		if ((plan->baseLevelSrc & 1) && gstate_texture_address(plan->baseLevelSrc) == gstate_texture_address(plan->baseLevelSrc & ~1))
			plan->baseLevelSrc &= ~1;
		plan->levelsToCreate = 1;
		plan->levelsToLoad = 1;
		/* Make sure we already decided not to do a 3D texture above. */
	}

	if (plan->isVideo || plan->depth != 1 || plan->decodeToClut8)
	{
		plan->levelsToLoad = 1;
		plan->maxPossibleLevels = 1;
	}
	else
	{
		plan->maxPossibleLevels = 1;
		while (MAX(plan->createW, plan->createH) >> plan->maxPossibleLevels)
			plan->maxPossibleLevels++;
	}

	if (plan->levelsToCreate == 1)
		entry->status |= TEX_STATUS_NO_MIPS;
	else
		entry->status &= ~TEX_STATUS_NO_MIPS;

	/* Will be filled in again during decode. */
	tex_entry_set_solid(entry, false);
	return true;
}

void texture_cache_decode_scaled(texture_cache_t *tc, TexCacheEntry *entry, u8 *data, int stride, int srcLevel, int scaleFactor, int flags)
{
	const int w = gstate_texture_width(srcLevel);
	const int h = gstate_texture_height(srcLevel);
	const u32 texaddr = gstate_texture_address(srcLevel);
	const GETextureFormat format = (GETextureFormat)entry->format;
	const int bufw = GetTextureBufw(srcLevel, texaddr, format);
	u32 *pixels = (u32 *)data;
	int pitch = stride;
	bool solid;

	if (scaleFactor > 1)
	{
		/* We want to end up with a neatly packed texture for scaling. */
		tex_buffer_fit(&tc->unscaled, MAX(bufw, w) * h);
		pixels = tc->unscaled.data;
		pitch = w * 4;
		flags |= TEX_DECODE_EXPAND32;
	}
	if (!gstate_c_use(GPU_USE_16BIT_FORMATS))
		flags |= TEX_DECODE_EXPAND32;
	if (entry->status & TEX_STATUS_CLUT8_INDEXED)
		flags |= TEX_DECODE_TO_CLUT8;

	solid = texture_cache_decode(tc, (u8 *)pixels, pitch, format, gstate_clut_palette_format(), texaddr, srcLevel, bufw, flags);
	/* For non-level zero, only set more restrictive. */
	if (!solid || srcLevel == 0)
		tex_entry_set_solid(entry, solid);
	if (scaleFactor > 1)
		texture_scaler_scale(&tc->scaler, data, stride, pixels, w, h, scaleFactor);
}

void texture_cache_load_level(texture_cache_t *tc, TexCacheEntry *entry, u8 *data, int stride, const BuildTexturePlan *plan, int srcLevel, DataFormat dstFmt, int flags)
{
	if (plan->doReplace)
	{
		replaced_texture_copy(plan->replaced, srcLevel, data, stride);
		tc->replacementBytesThisFrame += (size_t)stride * plan->replaced->levels[srcLevel].full_height;
		return;
	}
	if (dstFmt == DATA_FORMAT_R8G8B8A8_UNORM)
		flags |= TEX_DECODE_EXPAND32;
	texture_cache_decode_scaled(tc, entry, data, stride, srcLevel, plan->scaleFactor, flags);
}

bool texture_cache_apply_dirty(texture_cache_t *tc, bool software, TextureApplyResult *result)
{
	if (gstate_c_is_dirty(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS) && !gstate_is_mode_clear() && gstate_is_texture_map_enabled())
	{
		gstate_c_clean(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
		if (software)
			gstate_c.dstSquared = false;
		*result = texture_cache_apply(tc, true);
		return true;
	}
	/* This catches the case of clearing a texture. (#10957) */
	if (gstate_texture_address(0) == (gstate_frame_buf_raw_address() | 0x04000000))
		gstate_c_dirty(DIRTY_TEXTURE_IMAGE);
	return false;
}
