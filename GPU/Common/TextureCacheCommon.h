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


/* The game's textures as the GPU's own, kept as long as what they are made of in memory stays the same, and
 * framebuffers that are read as textures */

#pragma once

#include <array/rbuf.h>
#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Common/GPU/thin3d.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/TextureDecoder.h"
#include "GPU/Common/TextureReplacer.h"
#include "GPU/Common/TextureScaler.h"
#include "GPU/Common/TextureShaderCommon.h"
#include "GPU/GPU.h"
#include "GPU/ge_constants.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Of texture_cache_decode() */
enum {
	TEX_DECODE_EXPAND32 = 1,
	TEX_DECODE_REVERSE_COLORS = 2,
	TEX_DECODE_TO_CLUT8 = 4
};

/* What a sampler is made from. All of it is in the key, and there is no padding. */
typedef struct SamplerCacheKey {
	/* 8.8 fixed point */
	s16 maxLevel;
	s16 minLevel;
	s16 lodBias;
	u8 flags;       /* SAMPLER_* */
	u8 anisoLevel;  /* baked into the sampler, or a change wouldn't apply */
} SamplerCacheKey;

enum {
	SAMPLER_MIP_ENABLE = 1,
	SAMPLER_MIN_LINEAR = 2,
	SAMPLER_MIP_LINEAR = 4,
	SAMPLER_MAG_LINEAR = 8,
	SAMPLER_CLAMP_S = 16,
	SAMPLER_CLAMP_T = 32,
	SAMPLER_ANISO = 64,
	SAMPLER_3D = 128
};

/* Of a TexCacheEntry.
 * A replacement is looked for when a texture is built. While one is loading, TO_REPLACE is set, and the texture is
 * built again once it is there.
 * Of 512 rows only 272 are hashed at first, as mostly no more are used. A draw that reads below makes it all of them. */
enum {
	TEX_STATUS_VIDEO = 1 << 0,
	TEX_STATUS_ALPHA_SOLID = 1 << 2,            /* no alpha channel, or it is 1.0 everywhere */
	TEX_STATUS_MANY_CLUT_VARIANTS = 1 << 3,
	TEX_STATUS_RELIABLE = 1 << 4,               /* It never changes: the font of the dialogs. */
	TEX_STATUS_HASH_RECHECK = 1 << 6,           /* Something wrote near it. */
	TEX_STATUS_TO_SCALE = 1 << 7,
	TEX_STATUS_IS_SCALED_OR_REPLACED = 1 << 8,
	TEX_STATUS_TO_REPLACE = 1 << 9,
	TEX_STATUS_IS_3D = 1 << 10,
	TEX_STATUS_NO_MIPS = 1 << 11,               /* bad or unusable ones too */
	TEX_STATUS_FRAMEBUFFER_OVERLAP = 1 << 12,
	TEX_STATUS_IS_PPGE_ATLAS = 1 << 13,
	TEX_STATUS_CLUT8_INDEXED = 1 << 14,         /* It has indices, not colors. */
	TEX_STATUS_CLUT_GPU = 1 << 15               /* The palette is in a framebuffer. */
};

typedef struct TexCacheEntry {
	u16 status;     /* TEX_STATUS_* */
	u8 format;      /* GETextureFormat */
	u8 maxLevel;
	u32 addr;
	u16 dim;
	u16 bufw;
	u16 maxSeenV;
	u32 fullhash;
	u32 cluthash;
	int lastFrame;
	int lastSyncDomain;
	void *texture;  /* the backend's own */
	void *view;     /* the same, for Direct3D 11 */
	replaced_texture_t *replaced;
} TexCacheEntry;

typedef struct TexCacheNode {
	u64 key;
	TexCacheEntry *entry;
} TexCacheNode;

/* How a texture is to be made. The first two are for the backend to say. */
typedef struct BuildTexturePlan {
	bool hardwareScaling;
	bool fastScaler;

	/* Levels that aren't half of the one before: there are no mipmaps then. */
	bool badMipSizes;

	int levelsToLoad;       /* from memory or the replacement */
	int levelsToCreate;     /* The rest are to be made of those, or left out. */
	int maxPossibleLevels;
	int baseLevelSrc;       /* what level 0 is loaded from. If not 0, there is only this one. */

	int scaleFactor;

	/* Of level 0 in memory, and as it is made */
	int w;
	int h;
	int createW;
	int createH;
	int depth;              /* 1 if it isn't a 3D texture */

	replaced_texture_t *replaced;
	bool doReplace;         /* It is there, as checked once: it may change while it loads. */
	bool isVideo;
	bool decodeToClut8;
} BuildTexturePlan;

/* At most one of the pointers is set. */
typedef struct TextureApplyResult {
	TexCacheEntry *entry;
	VirtualFramebuffer *framebuffer;
	RasterChannel channel;  /* of the framebuffer */
} TextureApplyResult;

/* What a backend does. Those that may be NULL say so. */
typedef struct texture_cache_ops {
	void (*destroy)(struct texture_cache *tc);

	void (*bind)(struct texture_cache *tc, TexCacheEntry *entry);  /* NULL binds none. */
	void (*unbind)(struct texture_cache *tc);
	void (*build)(struct texture_cache *tc, TexCacheEntry *entry);
	/* reuse: The device is still there. */
	void (*release)(struct texture_cache *tc, TexCacheEntry *entry, bool reuse);
	void (*apply_sampler)(struct texture_cache *tc, const SamplerCacheKey *key);
	void (*bind_clut)(struct texture_cache *tc, DrawTexture *texture, bool smooth);
	/* For draw_bind_native_texture() */
	void *(*native_view)(struct texture_cache *tc, const TexCacheEntry *entry);

	/* May be NULL: after a framebuffer was bound as the texture */
	void (*bound_framebuffer)(struct texture_cache *tc);
	/* May be NULL: something else has been bound. */
	void (*forget_last)(struct texture_cache *tc);

	/* May be NULL. These are called last, after what is common to all. */
	void (*start_frame)(struct texture_cache *tc);
	void (*config_changed)(struct texture_cache *tc);
	void (*device_lost)(struct texture_cache *tc);
	void (*device_restore)(struct texture_cache *tc);
} texture_cache_ops_t;

/* Grows when more is needed, which loses what was in it. */
typedef struct tex_buffer {
	u32 *data;
	size_t count;
} tex_buffer_t;

typedef struct texture_cache {
	const texture_cache_ops_t *ops;
	DrawContext *draw;
	draw2d_t *draw2D;
	framebuffer_manager_t *framebuffers;
	texture_replacer_t *replacer;
	texture_scaler_t scaler;
	clut_cache_t clutTextures;

	/* Both are sorted by their keys, and of array/rbuf.h. */
	TexCacheNode *cache;            /* by address, and the palette's hash */
	TexCacheNode *second;           /* by hash: those that changed, in case they change back */
	/* Entries are made and dropped all the time, so they are kept. */
	TexCacheEntry **blocks;
	TexCacheEntry *unused;          /* linked by texture */

	bool clearNextFrame;
	bool reverseColors;             /* 16-bit colors have their channels the other way round (OpenGL). */
	int decimationCounter;
	int texelsScaledThisFrame;
	size_t replacementBytesThisFrame;
	int standardScaleFactor;
	int shaderScaleFactor;

	tex_buffer_t unswizzled;
	tex_buffer_t unscaled;

	/* The palette as loaded, converted where reverseColors says so, and that of them which is used */
	u32 *clutBufRaw;
	u32 *clutBufConverted;
	u32 *clutBuf;
	u32 *expandClut;                /* in 32 bits, for a decode */
	u32 clutHash;
	u32 clutLastFormat;
	u32 clutTotalBytes;
	u32 clutMaxBytes;
	/* Just alpha values in order, of one color (4444 only) */
	bool clutAlphaLinear;
	u16 clutAlphaLinearColor;

	/* A palette that is in a framebuffer: its address or 0xFFFFFFFF, and copies of it */
	u32 clutRenderAddress;
	u32 clutRenderOffset;
	GEBufferFormat clutRenderFormat;
	DrawFramebuffer *dynamicClutTemp;
	DrawFramebuffer *dynamicClutFbo;
} texture_cache_t;

/* From zeros. ops is to be set before anything else is called, and framebuffers too. */
void texture_cache_init(texture_cache_t *tc, DrawContext *draw, draw2d_t *draw2D);
/* After texture_cache_clear() */
void texture_cache_free(texture_cache_t *tc);
/* reuse: as of the backend's release */
void texture_cache_clear(texture_cache_t *tc, bool reuse);
void texture_cache_device_lost(texture_cache_t *tc);
void texture_cache_device_restore(texture_cache_t *tc, DrawContext *draw);
void texture_cache_config_changed(texture_cache_t *tc);
void texture_cache_start_frame(texture_cache_t *tc);

/* Finds or makes the texture that the state of the GE says, and binds it if asked to. */
TextureApplyResult texture_cache_apply(texture_cache_t *tc, bool bind);
/* After that */
void texture_cache_apply_sampler(texture_cache_t *tc, const TextureApplyResult *result, bool flatZ, bool pixelMapped);
/* The same for a draw: only if the texture or its parameters are dirty, and used. False if there is nothing to apply a
 * sampler for. software: with software transform */
bool texture_cache_apply_dirty(texture_cache_t *tc, bool software, TextureApplyResult *result);
void texture_cache_load_clut(texture_cache_t *tc, u32 clutAddr, u32 loadBytes);

/* Memory was written: textures that may be there are hashed again at their next use. */
void texture_cache_invalidate(texture_cache_t *tc, u32 addr, int size, GPUInvalidationType type);

/* For the backends. False if there is no such texture */
bool texture_cache_prepare_build(texture_cache_t *tc, BuildTexturePlan *plan, TexCacheEntry *entry);
void texture_plan_level_size(const BuildTexturePlan *plan, int level, int *w, int *h);
/* A level right into the texture's memory. stride is in bytes. */
void texture_cache_load_level(texture_cache_t *tc, TexCacheEntry *entry, u8 *data, int stride, const BuildTexturePlan *plan, int srcLevel, DataFormat dstFmt, int flags);
/* The same without a replacement */
void texture_cache_decode_scaled(texture_cache_t *tc, TexCacheEntry *entry, u8 *data, int stride, int srcLevel, int scaleFactor, int flags);
/* True if there is no alpha, or it is 1.0 everywhere */
bool texture_cache_decode(texture_cache_t *tc, u8 *out, int outPitch, GETextureFormat format, GEPaletteFormat clutformat, u32 texaddr, int level, int bufw, int flags);
/* Drops what wasn't used for longest, but not this one. */
void texture_cache_relieve(texture_cache_t *tc, const TexCacheEntry *except);
/* What the replacement is made of. It has to be active. */
DataFormat texture_replaced_format(const replaced_texture_t *texture);

static INLINE void tex_entry_set_solid(TexCacheEntry *entry, bool solid)
{
	if (solid)
		entry->status |= TEX_STATUS_ALPHA_SOLID;
	else
		entry->status &= ~TEX_STATUS_ALPHA_SOLID;
}

#ifdef __cplusplus
}
#endif
