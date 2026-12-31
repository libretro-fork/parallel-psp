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

#include <string.h>

#include "GPU/GLES/GPU_GLES.h"

#include "Common/MemoryUtil.h"
#include "Core/Config.h"
#include "GPU/GPUState.h"

static gl_render_manager_t *render_manager(DrawContext *draw)
{
	return (gl_render_manager_t *)(uintptr_t)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER);
}

static void delete_texture(void *user, void *texture)
{
	glr_delete(((gl_textures_t *)user)->render, texture);
}

/* ---- The device ---- */

static void device_lost(texture_cache_t *tc)
{
	gl_textures_t *t = (gl_textures_t *)tc;

	if (t->recycled.asked > 0)
		INFO_LOG(LOG_G3D, "%d single-level textures built, %d of them into the texture of a dropped one", t->recycled.asked, t->recycled.taken);
	if (t->render)
		texture_recycler_drop_all(&t->recycled);
	t->render = NULL;
}

static void device_restore(texture_cache_t *tc)
{
	((gl_textures_t *)tc)->render = render_manager(tc->draw);
}

static void destroy(texture_cache_t *tc)
{
	texture_cache_clear(tc, true);
	device_lost(tc);
	texture_cache_free(tc);
}

static void start_frame(texture_cache_t *tc)
{
	texture_recycler_next_frame(&((gl_textures_t *)tc)->recycled);
}

static void release(texture_cache_t *tc, TexCacheEntry *entry, bool reuse)
{
	gl_textures_t *t = (gl_textures_t *)tc;
	glr_texture_t *texture = (glr_texture_t *)entry->texture;

	entry->texture = NULL;
	if (!texture || !t->render)
		return;
	/* One with a single level is kept to be uploaded into again. Its GL object is specified anew by the upload. With mip
	 * levels, how many of them the next texture loads would have to match as well, so those go. */
	if (reuse && texture->numMips == 1 && texture->target == GL_TEXTURE_2D)
		texture_recycler_put(&t->recycled, texture, texture->w * texture->h * 4);
	else
		glr_delete(t->render, texture);
}

/* ---- Binding ---- */

static void bind(texture_cache_t *tc, TexCacheEntry *entry)
{
	gl_textures_t *t = (gl_textures_t *)tc;
	glr_texture_t *texture = entry ? (glr_texture_t *)entry->texture : NULL;

	if (entry && texture == t->lastBound)
		return;
	glr_bind_texture(t->render, TEX_SLOT_PSP_TEXTURE, texture);
	t->lastBound = texture;
}

static void unbind(texture_cache_t *tc)
{
	bind(tc, NULL);
}

static void forget_last(texture_cache_t *tc)
{
	((gl_textures_t *)tc)->lastBound = NULL;
}

static void apply_sampler(texture_cache_t *tc, const SamplerCacheKey *key)
{
	static const u16 min_filters[8] = {
		GL_NEAREST, GL_LINEAR, GL_NEAREST, GL_LINEAR,
		GL_NEAREST_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_NEAREST, GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR_MIPMAP_LINEAR
	};
	const int filter = ((key->flags & SAMPLER_MIP_ENABLE) ? 4 : 0) | ((key->flags & SAMPLER_MIP_LINEAR) ? 2 : 0) | ((key->flags & SAMPLER_MIN_LINEAR) ? 1 : 0);
	gl_render_manager_t *render = ((gl_textures_t *)tc)->render;

	if (gstate_c_use(GPU_USE_SAMPLER_LOD_CONTROL))
		glr_set_lod(render, TEX_SLOT_PSP_TEXTURE, key->minLevel / 256.0f, key->maxLevel / 256.0f, key->lodBias / 256.0f);

	/* 1.0 means no anisotropic filtering. The device maximum is seen to when it's run. */
	glr_set_sampler(render, TEX_SLOT_PSP_TEXTURE,
		(key->flags & SAMPLER_CLAMP_S) ? GL_CLAMP_TO_EDGE : GL_REPEAT, (key->flags & SAMPLER_CLAMP_T) ? GL_CLAMP_TO_EDGE : GL_REPEAT,
		(key->flags & SAMPLER_MAG_LINEAR) ? GL_LINEAR : GL_NEAREST, min_filters[filter],
		(key->flags & SAMPLER_ANISO) ? (float)(1 << g_Config.iAnisotropyLevel) : 1.0f);
}

static void bind_clut(texture_cache_t *tc, DrawTexture *texture, bool smooth)
{
	gl_render_manager_t *render = ((gl_textures_t *)tc)->render;
	const GLenum filter = smooth ? GL_LINEAR : GL_NEAREST;

	glr_bind_texture(render, TEX_SLOT_CLUT, (glr_texture_t *)(uintptr_t)draw_native_of(tc->draw, DRAW_NATIVE_TEXTURE_VIEW, texture));
	glr_set_sampler(render, TEX_SLOT_CLUT, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE, filter, filter, 0.0f);
}

static void *native_view(texture_cache_t *tc, const TexCacheEntry *entry)
{
	return entry->texture;
}

/* ---- Building ---- */

static DataFormat clut_format(GEPaletteFormat format)
{
	switch (format)
	{
	case GE_CMODE_16BIT_ABGR4444:
		return DATA_FORMAT_R4G4B4A4_UNORM_PACK16;
	case GE_CMODE_16BIT_ABGR5551:
		return DATA_FORMAT_R5G5B5A1_UNORM_PACK16;
	case GE_CMODE_16BIT_BGR5650:
		return DATA_FORMAT_R5G6B5_UNORM_PACK16;
	default:
		return DATA_FORMAT_R8G8B8A8_UNORM;
	}
}

static DataFormat dest_format(const BuildTexturePlan *plan, GETextureFormat format)
{
	if (plan->doReplace)
		return texture_replaced_format(plan->replaced);
	if (plan->scaleFactor > 1)
		return DATA_FORMAT_R8G8B8A8_UNORM;
	if (plan->decodeToClut8)
		return DATA_FORMAT_R8_UNORM;
	switch (format)
	{
	case GE_TFMT_CLUT4:
	case GE_TFMT_CLUT8:
	case GE_TFMT_CLUT16:
	case GE_TFMT_CLUT32:
		return clut_format(gstate_clut_palette_format());
	case GE_TFMT_4444:
		return DATA_FORMAT_R4G4B4A4_UNORM_PACK16;
	case GE_TFMT_5551:
		return DATA_FORMAT_R5G5B5A1_UNORM_PACK16;
	case GE_TFMT_5650:
		return DATA_FORMAT_R5G6B5_UNORM_PACK16;
	default:
		return DATA_FORMAT_R8G8B8A8_UNORM;
	}
}

static bool same_size(const void *wanted, const void *texture)
{
	const int *size = (const int *)wanted;
	const glr_texture_t *t = (const glr_texture_t *)texture;

	return t->w == size[0] && t->h == size[1];
}

static glr_texture_t *create_texture(gl_textures_t *t, const BuildTexturePlan *plan)
{
	int size[2];

	size[0] = plan->createW;
	size[1] = plan->createH;
	if (plan->doReplace)
	{
		size[0] = plan->replaced->levels[plan->baseLevelSrc].full_width;
		size[1] = plan->replaced->levels[plan->baseLevelSrc].full_height;
	}
	if (plan->depth > 1)
		return glr_create_texture(t->render, GL_TEXTURE_3D, size[0], size[1], plan->depth, 1);
	if (plan->levelsToCreate == 1)
	{
		glr_texture_t *kept = (glr_texture_t *)texture_recycler_take(&t->recycled, same_size, size);

		if (kept)
			return kept;
	}
	return glr_create_texture(t->render, GL_TEXTURE_2D, size[0], size[1], 1, plan->levelsToCreate);
}

/* GLES2 doesn't have support for a "Max lod" which is critical as PSP games often don't specify mips all the way down.
 * As a result, we either need to manually generate the bottom few levels or rely on OpenGL's autogen mipmaps instead,
 * which might not be as good quality as the game's own (might even be better in some cases though). */
static void limit_levels(const gl_textures_t *t, BuildTexturePlan *plan, TexCacheEntry *entry)
{
	/* Avoid PowerVR driver bug. Really! only seems to fail if height > width
	 * Otherwise it's ok to generate mipmaps beyond the loaded levels. */
	if (plan->levelsToLoad > 1 && (plan->w <= 1 || plan->h <= 1 || (plan->h > plan->w && (t->base.draw->bugs & GPU_BUG_PVR_GENMIPMAP_HEIGHT_GREATER))))
		plan->levelsToCreate = plan->levelsToLoad;

	/* If the mip chain is not full, we need to avoid creating mips at all, or generate them all - can't be incomplete on
	 * this hardware (strict OpenGL rules). */
	if (!gstate_c_use(GPU_USE_SAMPLER_LOD_CONTROL) && plan->levelsToCreate != plan->maxPossibleLevels)
	{
		plan->levelsToCreate = 1;
		plan->levelsToLoad = 1;
		entry->status |= TEX_STATUS_NO_MIPS;
	}
}

/* Decoded right into the memory that it is uploaded from */
static bool load_level(gl_textures_t *t, TexCacheEntry *entry, const BuildTexturePlan *plan, int level, DataFormat format)
{
	const int slices = plan->depth;
	int blockSize;
	size_t size;
	bool owned;
	u8 *data;

	int width, height, stride, i;
	blockSize = 0;

	texture_plan_level_size(plan, level, &width, &height);
	if (plan->doReplace && DataFormatIsBlockCompressed(format, &blockSize))
	{
		stride = width * 4;
		size = plan->replaced->levels[level].full_size;
	}
	else
	{
		stride = width * (int)DataFormatSizeInBytes(format);
		size = (size_t)stride * height;
	}
	data = glr_upload_memory(t->render, size * slices, &owned);
	if (!data)
	{
		ERROR_LOG(LOG_G3D, "Ran out of RAM trying to allocate a temporary texture upload buffer (%dx%dx%d)", width, height, slices);
		return false;
	}
	if (slices == 1)
		texture_cache_load_level(&t->base, entry, data, stride, plan, level == 0 ? plan->baseLevelSrc : level, format, TEX_DECODE_REVERSE_COLORS);
	else
	{
		/* Not all of them have to be there. */
		memset(data, 0, size * slices);
		for (i = 0; i < slices; i++)
			texture_cache_load_level(&t->base, entry, data + size * i, stride, plan, i, format, TEX_DECODE_REVERSE_COLORS);
	}
	glr_texture_image(t->render, (glr_texture_t *)entry->texture, level, width, height, slices, format, data, owned);
	return true;
}

static void build(texture_cache_t *tc, TexCacheEntry *entry)
{
	gl_textures_t *t = (gl_textures_t *)tc;
	BuildTexturePlan plan;
	DataFormat format;
	int i;

	memset(&plan, 0, sizeof(plan));
	if (!texture_cache_prepare_build(tc, &plan, entry))
		return;
	format = dest_format(&plan, (GETextureFormat)entry->format);
	entry->texture = create_texture(t, &plan);
	if (!entry->texture)
		return;
	if (plan.depth > 1)
	{
		/* It has to match the target of the texture even if we bail out below, or the shader gets generated with a 2D
		 * sampler for a 3D texture. */
		entry->status |= TEX_STATUS_IS_3D;
		plan.levelsToLoad = 1;
		plan.levelsToCreate = 1;
	}
	else
		limit_levels(t, &plan, entry);

	for (i = 0; i < plan.levelsToLoad; i++)
		if (!load_level(t, entry, &plan, i, format))
			return;
	glr_finish_texture(t->render, (glr_texture_t *)entry->texture, plan.levelsToLoad, plan.levelsToCreate > plan.levelsToLoad);
	if (plan.doReplace)
		tex_entry_set_solid(entry, plan.replaced->solid);
}

static const texture_cache_ops_t ops = {
	destroy, bind, unbind, build, release, apply_sampler, bind_clut, native_view,
	NULL, forget_last, start_frame, NULL, device_lost, device_restore
};

void gl_textures_init(gl_textures_t *t, DrawContext *draw, draw2d_t *draw2D)
{
	t->base.ops = &ops;
	texture_cache_init(&t->base, draw, draw2D);
	t->base.reverseColors = true;
	t->recycled.destroy = delete_texture;
	t->recycled.user = t;
	t->render = render_manager(draw);
}
