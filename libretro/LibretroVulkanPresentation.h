/* Copyright (c) 2015- PPSSPP Project.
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

/* Frames for a frontend that takes the images themselves. It has the real presentation surface: this renders into images of
 * its own, one for each of its sync indices, and hands each that is finished over with set_image(). */

#pragma once

#include <boolean.h>
#include <retro_atomic.h>

#include "Common/GPU/Vulkan/VulkanContext.h"

#include <libretro_vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct lrvk_image
{
	VkImage image;
	VkDeviceMemory memory;
	struct retro_vulkan_image view;     /* what the frontend gets */
	int frames;                         /* that it is kept for, once it was given up */
} lrvk_image_t;

typedef struct lrvk_presentation
{
	vulkan_presentation_t base;         /* first */
	const struct retro_hw_render_interface_vulkan *vulkan;
	VkExtent2D wanted;
	u32 mask;                           /* of sync indices */
	lrvk_image_t images[VULKAN_IMAGES];
	/* Of a size or number given up, until the frames that may still read them (the frontend's last one, and what was
	 * recorded for them) have gone by. Of array/rbuf.h */
	lrvk_image_t *retired;
	/* While the render thread still has a frame to hand over */
	retro_atomic_int_t pending;
} lrvk_presentation_t;

/* From zeros. vulkan is the frontend's, and has to stay. False if there are no images: then there is nothing to free. */
bool lrvk_init(lrvk_presentation_t *p, VulkanContext *context, const struct retro_hw_render_interface_vulkan *vulkan, VkFormat format,
	VkExtent2D extent);
/* When the GPU is idle */
void lrvk_free(lrvk_presentation_t *p, VulkanContext *context);
/* The images are made anew at this size before the next frame is drawn. */
void lrvk_resize(lrvk_presentation_t *p, u32 width, u32 height);
/* Until the last frame is handed over */
void lrvk_wait(lrvk_presentation_t *p);

#ifdef __cplusplus
}
#endif
