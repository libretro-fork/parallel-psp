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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <array/rbuf.h>
#include <retro_miscellaneous.h>

#include "GPU/Vulkan/GPU_Vulkan.h"

#include "Common/Data/Text/Translate.h"
#include "Common/LogOnce.h"
#include "Common/System/OSD.h"
#include "Core/Config.h"
#include "GPU/GPUState.h"

/* The PSP's formats, if there are 16-bit ones */
enum
{
	FMT_4444 = VK_FORMAT_B4G4R4A4_UNORM_PACK16,
	FMT_1555 = VK_FORMAT_A1R5G5B5_UNORM_PACK16,
	FMT_565 = VK_FORMAT_R5G6B5_UNORM_PACK16,
	FMT_8888 = VK_FORMAT_R8G8B8A8_UNORM,
	FMT_CLUT8 = VK_FORMAT_R8_UNORM
};

static const VkComponentMapping swizzle_4444 = { VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B };
static const VkComponentMapping swizzle_1555 = { VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_A };
static const VkComponentMapping swizzle_565 = { VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_IDENTITY };

/* ---- The device ---- */

static void delete_texture(void *user, void *texture)
{
	(void)user;
	vulkan_texture_free((VulkanTexture *)texture);
	free(texture);
}

static void unbind(texture_cache_t *tc)
{
	vk_textures_t *t = (vk_textures_t *)tc;

	t->view = VK_NULL_HANDLE;
	t->sampler = VK_NULL_HANDLE;
}

static void device_lost(texture_cache_t *tc)
{
	vk_textures_t *t = (vk_textures_t *)tc;
	size_t i;

	if (t->recycled.asked > 0)
		INFO_LOG(LOG_G3D, "%d textures built, %d of them into the image of a dropped one", t->recycled.asked, t->recycled.taken);
	texture_recycler_drop_all(&t->recycled);
	for (i = 0; i < RBUF_LEN(t->sampler_list); i++)
		vulkan_delete_sampler(t->vulkan, &t->sampler_list[i]);
	RBUF_CLEAR(t->sampler_list);
	key_map_clear(&t->samplers);
	vk_scaler_device_lost(&t->scaler);
	unbind(tc);
	t->vulkan = NULL;
}

/* A scaler that was changed is there at once, and not when the first texture needs it. */
static void config_changed(texture_cache_t *tc)
{
	vk_textures_t *t = (vk_textures_t *)tc;

	if (t->vulkan && vk_scaler_choose(&t->scaler, t->vulkan))
		tc->shaderScaleFactor = t->scaler.scale;
}

static void device_restore(texture_cache_t *tc)
{
	((vk_textures_t *)tc)->vulkan = (VulkanContext *)(uintptr_t)draw_native(tc->draw, DRAW_NATIVE_CONTEXT);
	config_changed(tc);
}

static void release(texture_cache_t *tc, TexCacheEntry *entry, bool reuse)
{
	vk_textures_t *t = (vk_textures_t *)tc;
	VulkanTexture *texture = (VulkanTexture *)entry->texture;

	entry->texture = NULL;
	if (!texture)
		return;
	/* An estimate is enough: the budget only keeps the holder from holding much. */
	if (tc->draw)
		texture_recycler_put(&t->recycled, texture, texture->width * texture->height * texture->depth * (texture->levels > 1 ? 6 : 4));
	else
		delete_texture(NULL, texture);
}

static void destroy(texture_cache_t *tc)
{
	vk_textures_t *t = (vk_textures_t *)tc;

	texture_cache_clear(tc, true);
	device_lost(tc);
	key_map_free(&t->samplers);
	RBUF_FREE(t->sampler_list);
	texture_cache_free(tc);
}

static void start_frame(texture_cache_t *tc)
{
	vk_textures_t *t = (vk_textures_t *)tc;

	texture_recycler_next_frame(&t->recycled);
	vk_scaler_begin_frame(&t->scaler);
}

/* ---- Binding ---- */

static void bind(texture_cache_t *tc, TexCacheEntry *entry)
{
	vk_textures_t *t = (vk_textures_t *)tc;

	if (!entry || !entry->texture)
	{
		unbind(tc);
		return;
	}
	vk_draw_engine_set_palette(t->engine, VK_NULL_HANDLE, false);
	t->view = ((const VulkanTexture *)entry->texture)->view;
}

static void bound_framebuffer(texture_cache_t *tc)
{
	((vk_textures_t *)tc)->view = (VkImageView)draw_native(tc->draw, DRAW_NATIVE_BOUND_TEXTURE0_IMAGEVIEW);
}

static void bind_clut(texture_cache_t *tc, DrawTexture *texture, bool smooth)
{
	vk_draw_engine_set_palette(((vk_textures_t *)tc)->engine, (VkImageView)draw_native_of(tc->draw, DRAW_NATIVE_TEXTURE_VIEW, texture), smooth);
}

static void *native_view(texture_cache_t *tc, const TexCacheEntry *entry)
{
	(void)tc;
	return &((VulkanTexture *)entry->texture)->array_view;
}

static VkSampler create_sampler(const VulkanContext *vulkan, const SamplerCacheKey *key)
{
	VkSamplerCreateInfo info;
	VkSampler sampler;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	info.addressModeU = (key->flags & SAMPLER_CLAMP_S) ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
	info.addressModeV = (key->flags & SAMPLER_CLAMP_T) ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
	/* W addressing is irrelevant for 2d textures, but Mali recommends that all clamp modes are the same if possible so just
	 * copy from U. */
	info.addressModeW = (key->flags & SAMPLER_3D) ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : info.addressModeU;
	info.compareOp = VK_COMPARE_OP_ALWAYS;
	info.magFilter = (key->flags & SAMPLER_MAG_LINEAR) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
	info.minFilter = (key->flags & SAMPLER_MIN_LINEAR) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
	info.mipmapMode = (key->flags & SAMPLER_MIP_LINEAR) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
	/* Docs say the min of this value and the supported max are used. */
	info.anisotropyEnable = (key->flags & SAMPLER_ANISO) ? VK_TRUE : VK_FALSE;
	info.maxAnisotropy = (key->flags & SAMPLER_ANISO) ? (float)(1 << key->anisoLevel) : 1.0f;
	/* No max level needed. Better for performance on some archs like ARM Mali. */
	info.maxLod = key->maxLevel == 9 * 256 ? VK_LOD_CLAMP_NONE : (float)key->maxLevel * (1.0f / 256.0f);
	info.minLod = (float)key->minLevel * (1.0f / 256.0f);
	info.mipLodBias = (float)key->lodBias * (1.0f / 256.0f);
	return vkCreateSampler(vulkan->device, &info, NULL, &sampler) == VK_SUCCESS ? sampler : VK_NULL_HANDLE;
}

static void apply_sampler(texture_cache_t *tc, const SamplerCacheKey *key)
{
	vk_textures_t *t = (vk_textures_t *)tc;
	const size_t count = RBUF_LEN(t->sampler_list);

	void **found = key_map_find(&t->samplers, key);

	if (found)
	{
		t->sampler = t->sampler_list[(uintptr_t)*found - 1];
		return;
	}
	t->sampler = VK_NULL_HANDLE;
	if (!RBUF_TRYFIT(t->sampler_list, count + 1) || !key_map_add(&t->samplers, key, (void *)(uintptr_t)(count + 1)))
		return;
	t->sampler = create_sampler(t->vulkan, key);
	RBUF_PUSH(t->sampler_list, t->sampler);
}

/* ---- Building ---- */

static VkFormat clut_format(GEPaletteFormat format)
{
	switch (format)
	{
	case GE_CMODE_16BIT_ABGR4444:
		return (VkFormat)FMT_4444;
	case GE_CMODE_16BIT_ABGR5551:
		return (VkFormat)FMT_1555;
	case GE_CMODE_16BIT_BGR5650:
		return (VkFormat)FMT_565;
	default:
		return (VkFormat)FMT_8888;
	}
}

static VkFormat psp_format(GETextureFormat format)
{
	if (!gstate_c_use(GPU_USE_16BIT_FORMATS))
		return (VkFormat)FMT_8888;
	switch (format)
	{
	case GE_TFMT_CLUT4:
	case GE_TFMT_CLUT8:
	case GE_TFMT_CLUT16:
	case GE_TFMT_CLUT32:
		return clut_format(gstate_clut_palette_format());
	case GE_TFMT_4444:
		return (VkFormat)FMT_4444;
	case GE_TFMT_5551:
		return (VkFormat)FMT_1555;
	case GE_TFMT_5650:
		return (VkFormat)FMT_565;
	default:
		return (VkFormat)FMT_8888;
	}
}

static VkFormat replaced_format(DataFormat format)
{
	switch (format)
	{
	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK:
		return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
	case DATA_FORMAT_BC2_UNORM_BLOCK:
		return VK_FORMAT_BC2_UNORM_BLOCK;
	case DATA_FORMAT_BC3_UNORM_BLOCK:
		return VK_FORMAT_BC3_UNORM_BLOCK;
	case DATA_FORMAT_BC4_UNORM_BLOCK:
		return VK_FORMAT_BC4_UNORM_BLOCK;
	case DATA_FORMAT_BC5_UNORM_BLOCK:
		return VK_FORMAT_BC5_UNORM_BLOCK;
	case DATA_FORMAT_BC7_UNORM_BLOCK:
		return VK_FORMAT_BC7_UNORM_BLOCK;
	case DATA_FORMAT_ASTC_4x4_UNORM_BLOCK:
		return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
	case DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
		return VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
	case DATA_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
		return VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK;
	case DATA_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
		return VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
	default:
		return (VkFormat)FMT_8888;
	}
}

static const VkComponentMapping *swizzle_of(VkFormat format)
{
	switch ((int)format)
	{
	case FMT_4444:
		return &swizzle_4444;
	case FMT_1555:
		return &swizzle_1555;
	case FMT_565:
		return &swizzle_565;
	default:
		return NULL;
	}
}

static int pixel_size(VkFormat format)
{
	return (int)format == FMT_8888 ? 4 : (int)format == FMT_CLUT8 ? 1 :
																	2;
}

/* A texture on its way */
typedef struct build
{
	vk_textures_t *t;
	TexCacheEntry *entry;
	BuildTexturePlan plan;
	VkCommandBuffer cmd;
	VkFormat format; /* that it is decoded to */
	VkFormat image_format; /* A replacement may have another one. */
	bool compute; /* Scaled by the GPU */
	VulkanTexture *texture;
	vk_copy_batch_t copies;
} build_t;

static bool matches(const void *wanted, const void *texture)
{
	return vulkan_texture_matches((const VulkanTexture *)texture, (const vk_texture_desc_t *)wanted);
}

static bool create(build_t *b)
{
	const BuildTexturePlan *plan = &b->plan;
	VulkanTexture *texture = NULL;
	vk_texture_desc_t desc;
	char tag[32];

	desc.width = plan->createW;
	desc.height = plan->createH;
	desc.depth = plan->depth;
	desc.levels = plan->levelsToCreate;
	desc.format = b->image_format;
	desc.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | (b->compute ? VK_IMAGE_USAGE_STORAGE_BIT : 0);
	desc.swizzle = swizzle_of(b->image_format);

	/* An image a dropped texture left behind does as well as a new one, when it is the same in every respect: no image, view or
	 * memory to make on the draw path. */
	if (!b->compute)
		texture = (VulkanTexture *)texture_recycler_take(&b->t->recycled, matches, &desc);
	if (texture)
	{
		vulkan_texture_begin_update(texture, b->cmd, desc.levels);
		b->texture = texture;
		return true;
	}

	snprintf(tag, sizeof(tag), "tex_%08x", b->entry->addr);
	texture = (VulkanTexture *)calloc(1, sizeof(*texture));
	if (texture && !vulkan_texture_create(texture, b->t->vulkan, &desc, b->compute ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, b->cmd, tag))
	{
		free(texture);
		texture = NULL;
	}
	b->texture = texture;
	return texture != NULL;
}

/* When there is no memory for it */
static bool create_smaller(build_t *b)
{
	BuildTexturePlan *plan = &b->plan;

	WARN_LOG(LOG_G3D, "Texture cache ran out of GPU memory; decimating");
	texture_recycler_drop_all(&b->t->recycled);
	texture_cache_relieve(&b->t->base, b->entry);
	/* TODO: We should stall the GPU here and wipe things out of memory. As is, it will almost definitely fail the second time,
	 * but next frame it may recover. These messages are not really accurate. */
	if (plan->scaleFactor > 1)
		osd_message(translate_error("Warning: Video memory FULL, reducing upscaling and switching to slow caching mode"), "");
	else
		osd_message(translate_error("Warning: Video memory FULL, switching to slow caching mode"), "");

	/* As the PSP has it */
	plan->replaced = NULL;
	plan->doReplace = false;
	plan->createW /= plan->scaleFactor;
	plan->createH /= plan->scaleFactor;
	plan->scaleFactor = 1;
	b->image_format = b->format;
	b->compute = false;
	return create(b);
}

/* Decoded as it is, and then scaled */
static void scale_level(build_t *b, int level, int width, int height)
{
	vk_textures_t *t = b->t;
	vk_scaler_job_t job;
	VkImageView view;
	u8 *data;
	int stride;

	job.cmd = b->cmd;
	job.push = t->engine->push;
	job.width = gstate_texture_width(level);
	job.height = gstate_texture_height(level);
	stride = job.width * pixel_size(b->format);
	job.size = stride * job.height;
	job.to_width = width;
	job.to_height = height;
	data = vk_push_alloc(job.push, job.size, MAX(16, (u32)t->vulkan->props.limits.minStorageBufferOffsetAlignment), &job.from, &job.offset);
	view = data ? vulkan_texture_level_view(b->texture, level) : VK_NULL_HANDLE;
	if (data)
		texture_cache_decode_scaled(&t->base, b->entry, data, stride, level == 0 ? b->plan.baseLevelSrc : level, 1, TEX_DECODE_EXPAND32);
	job.to = view;
	if (!view || !vk_scaler_run(&t->scaler, &job))
	{
		/* Nothing was written to this level. Clear it rather than leave garbage in it. */
		VkImageSubresourceRange range;
		VkClearColorValue clear;
		VkMemoryBarrier barrier;

		WARN_LOG_ONCE(vkscalefail, LOG_G3D, "Hardware texture scaling failed, clearing the texture");
		memset(&clear, 0, sizeof(clear));
		range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		range.baseMipLevel = level;
		range.levelCount = 1;
		range.baseArrayLayer = 0;
		range.layerCount = 1;
		vkCmdClearColorImage(b->cmd, b->texture->image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &range);
		/* The barrier at the end of the upload waits on compute, so order the clear before that. */
		memset(&barrier, 0, sizeof(barrier));
		barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		vkCmdPipelineBarrier(b->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
	}
	vulkan_delete_image_view(t->vulkan, &view);
}

/* Right into the memory that it is copied from, to avoid reading back from VRAM (very, very expensive). level is the slice of a 3D
 * texture. */
static void upload_level(build_t *b, int level, int width, int height)
{
	vk_textures_t *t = b->t;
	const BuildTexturePlan *plan = &b->plan;
	const VkPhysicalDeviceLimits *limits = &t->vulkan->props.limits;
	const int bpp = pixel_size(b->image_format);
	/* It is a power of two. NVIDIA reports a min alignment of 1 for the other but that can't be healthy... let's align by 16 as a
	 * minimum. */
	const int pitch = MAX(4, (int)limits->optimalBufferCopyRowPitchAlignment);
	const int stride = (width * bpp + pitch - 1) & ~(pitch - 1);
	const u32 alignment = MAX(16, (u32)limits->optimalBufferCopyOffsetAlignment);
	const bool is3d = plan->depth > 1;
	const int source = level == 0 && !is3d ? plan->baseLevelSrc : level;
	int pixels = stride / bpp;
	u32 size = stride * height;
	int block = 0;
	VkBuffer buffer;
	u32 offset;
	u8 *data;

	if (plan->doReplace && DataFormatIsBlockCompressed(texture_replaced_format(plan->replaced), &block))
	{
		size = plan->replaced->levels[plan->baseLevelSrc + level].full_size;
		pixels = (width + 3) & ~3;
	}
	data = vk_push_alloc(t->engine->push, size, alignment, &buffer, &offset);
	if (!data)
		return;
	if (plan->doReplace)
	{
		if (!replaced_texture_copy(plan->replaced, plan->baseLevelSrc + level, data, stride))
			WARN_LOG(LOG_G3D, "Failed to copy replaced texture level");
		t->base.replacementBytesThisFrame += size;
	}
	else
		texture_cache_decode_scaled(&t->base, b->entry, data, stride, source, plan->scaleFactor, (int)b->image_format == FMT_8888 ? TEX_DECODE_EXPAND32 : 0);
	vk_copy_add(&b->copies, b->cmd, b->texture, is3d ? 0 : level, width, height, is3d ? level : 0, buffer, offset, pixels);
}

static void fill(build_t *b)
{
	const BuildTexturePlan *plan = &b->plan;
	const int count = plan->depth > 1 ? plan->depth : plan->levelsToLoad;
	VkPipelineStageFlags stage = b->compute ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT;
	VkImageLayout layout = b->compute ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

	int width, height, i;

	for (i = 0; i < count; i++)
	{
		texture_plan_level_size(plan, i, &width, &height);
		if (b->compute)
			scale_level(b, i, width, height);
		else
			upload_level(b, i, width, height);
	}
	vk_copy_finish(&b->copies, b->cmd, b->texture);

	if (plan->levelsToLoad < plan->levelsToCreate)
	{
		vulkan_texture_generate_mips(b->texture, b->cmd, plan->levelsToLoad, b->compute);
		layout = VK_IMAGE_LAYOUT_GENERAL;
		stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
	}
	vulkan_texture_finish(b->texture, b->cmd, stage, layout);
}

static void choose_format(build_t *b)
{
	BuildTexturePlan *plan = &b->plan;

	b->format = psp_format((GETextureFormat)b->entry->format);
	/* Whether hardware or software scaling, this is the dest format. */
	if (plan->scaleFactor > 1)
		b->format = (VkFormat)FMT_8888;
	else if (plan->decodeToClut8)
		b->format = (VkFormat)FMT_CLUT8;

	/* We don't generate mipmaps for 512x512 textures because they're almost exclusively used for menu backgrounds and similar,
	 * which don't really need it. Also, if using replacements, check that we really can generate mips for this format - that's
	 * not possible for compressed ones. */
	if (g_Config.iTexFiltering == TEX_FILTER_AUTO_MAX_QUALITY && plan->w <= 256 && plan->h <= 256 && (!plan->doReplace || texture_replaced_format(plan->replaced) == DATA_FORMAT_R8G8B8A8_UNORM))
	{
		/* They are made by blits, from a format that can be. TODO: Should check against levelsToLoad, no? */
		if (plan->maxPossibleLevels > plan->levelsToCreate)
			b->format = (VkFormat)FMT_8888;
		plan->levelsToCreate = plan->maxPossibleLevels;
	}
	b->image_format = plan->doReplace ? replaced_format(texture_replaced_format(plan->replaced)) : b->format;
}

static void build(texture_cache_t *tc, TexCacheEntry *entry)
{
	vk_textures_t *t = (vk_textures_t *)tc;
	build_t b;

	memset(&b, 0, sizeof(b));
	b.t = t;
	b.entry = entry;
	b.plan.hardwareScaling = t->scaler.passes > 0;
	b.plan.fastScaler = b.plan.hardwareScaling && t->vulkan->fast;
	if (!texture_cache_prepare_build(tc, &b.plan, entry))
	{
		/* We're screwed (invalid size or something, corrupt display list), let's just zap it. */
		release(tc, entry, false);
		return;
	}
	choose_format(&b);
	b.compute = (int)b.image_format == FMT_8888 && b.plan.scaleFactor > 1 && b.plan.hardwareScaling && !b.plan.doReplace;
	b.cmd = (VkCommandBuffer)(uintptr_t)draw_native(tc->draw, DRAW_NATIVE_INIT_COMMANDBUFFER);
	release(tc, entry, true);
	if (!b.cmd)
		return;
	if (!create(&b) && !create_smaller(&b))
	{
		ERROR_LOG(LOG_G3D, "Failed to create texture (%dx%d)", b.plan.w, b.plan.h);
		return;
	}
	entry->texture = b.texture;
	fill(&b);
	if (b.plan.depth > 1)
		entry->status |= TEX_STATUS_IS_3D;
	if (b.plan.doReplace)
		tex_entry_set_solid(entry, b.plan.replaced->solid);
}

static const texture_cache_ops_t ops = {
	destroy, bind, unbind, build, release, apply_sampler, bind_clut, native_view,
	bound_framebuffer, NULL, start_frame, config_changed, device_lost, device_restore
};

void vk_textures_init(vk_textures_t *t, DrawContext *draw, draw2d_t *draw2D)
{
	t->base.ops = &ops;
	texture_cache_init(&t->base, draw, draw2D);
	key_map_init(&t->samplers, sizeof(SamplerCacheKey));
	t->recycled.destroy = delete_texture;
	device_restore(&t->base);
}
