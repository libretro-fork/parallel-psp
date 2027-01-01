/* Copyright (c) 2016- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

#include <retro_posix_source.h>

#include <stdlib.h>

#include "Common/GPU/Vulkan/VulkanLoader.h"
#include "Common/GPU/Vulkan/VulkanContext.h"
#include "Common/GPU/Vulkan/VulkanRenderManager.h"
#include "Common/GPU/thin3d_create.h"
#include "Common/LogC.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "GPU/GPUC.h"
#include "GPU/GPUCommon.h"
#include "GPU/Common/temporal_upscaler.h"

#include "libretro/LibretroGraphicsContext.h"
#include "libretro/LibretroVulkanPresentation.h"
#include <libretro_vulkan.h>

/* Made in create_device(), which the frontend calls before the context's reset */
static VulkanContext *vk;
static lrvk_presentation_t *presentation;

static void free_vulkan(void)
{
	vulkan_free(vk);
	free(vk);
	vk = NULL;
}

/* ---- The device ---- */

/* extensions, features and wrapper are the frontend's. */
static bool make_device(struct retro_vulkan_context *context, VkInstance instance, VkPhysicalDevice physical, PFN_vkGetInstanceProcAddr get_instance_proc_addr,
	const char **extensions, unsigned num_extensions, const VkPhysicalDeviceFeatures *features, retro_vulkan_create_device_wrapper_t wrapper, void *opaque)
{
	if (!VulkanLoadGlobalFunctions(get_instance_proc_addr))
	{
		ERROR_LOG(LOG_G3D, "Failed to resolve Vulkan functions from libretro-provided get_instance_proc_addr");
		return false;
	}
	vk = (VulkanContext *)calloc(1, sizeof(*vk));
	if (!vk)
		return false;
	if (!vulkan_init(vk, instance) || !vulkan_create_device(vk, physical, extensions, num_extensions, features, wrapper, opaque))
	{
		free_vulkan();
		return false;
	}
	/* The frontend gets the device below, and is the one that destroys it. */
	vk->keep_device = true;

	context->gpu = vk->gpu;
	context->device = vk->device;
	context->queue = vk->queue;
	context->queue_family_index = vk->queue_family;
	context->presentation_queue = vk->queue;
	context->presentation_queue_family_index = vk->queue_family;
	INFO_LOG(LOG_G3D, "libretro create_device: gpu=%p device=%p queue=%p queue_family_index=%u",
		(void *)context->gpu, (void *)context->device, (void *)context->queue, context->queue_family_index);
	return true;
}

static bool create_device(struct retro_vulkan_context *context, VkInstance instance, VkPhysicalDevice physical, VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr,
	const char **extensions, unsigned num_extensions, const char **layers, unsigned num_layers, const VkPhysicalDeviceFeatures *features)
{
	return make_device(context, instance, physical, get_instance_proc_addr, extensions, num_extensions, features, NULL, NULL);
}

static bool create_device2(struct retro_vulkan_context *context, VkInstance instance, VkPhysicalDevice physical, VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr,
	retro_vulkan_create_device_wrapper_t wrapper, void *opaque)
{
	return make_device(context, instance, physical, get_instance_proc_addr, NULL, 0, NULL, wrapper, opaque);
}

static const VkApplicationInfo *get_application_info(void)
{
	static const VkApplicationInfo info =
	{
		VK_STRUCTURE_TYPE_APPLICATION_INFO,
		NULL,
		"PPSSPP",
		1,
		"PPSSPP",
		2,
		VK_API_VERSION_1_0
	};

	return &info;
}

/* ---- The context ---- */

static void create_draw(lr_video_t *v)
{
	vk->presentation = &presentation->base;
	v->draw = T3DCreateVulkanContext(vk, g_Config.iInflightFrames != 1);
	if (!v->draw)
		return;
	vkr_set_frames((vk_render_manager_t *)(uintptr_t)draw_native(v->draw, DRAW_NATIVE_RENDER_MANAGER), g_Config.iInflightFrames);
	draw_create_presets(v->draw);
}

static bool create_presentation(const struct retro_hw_render_interface_vulkan *iface)
{
	const int scale = g_Config.iInternalResolution;
	VkExtent2D extent;

	extent.width = scale * NATIVEWIDTH;
	extent.height = scale * (g_Config.bDisplayCropTo16x9 ? NATIVEHEIGHT - 2 : NATIVEHEIGHT);
	presentation = (lrvk_presentation_t *)calloc(1, sizeof(*presentation));
	if (presentation && lrvk_init(presentation, vk, iface, VK_FORMAT_B8G8R8A8_UNORM, extent))
		return true;
	ERROR_LOG(LOG_G3D, "Failed to create libretro Vulkan presentation images");
	free(presentation);
	presentation = NULL;
	return false;
}

static void context_reset(lr_video_t *v)
{
	const struct retro_hw_render_interface_vulkan *iface = NULL;
	const struct retro_hw_render_upscaler_interface *upscaler = NULL;

	lr_finish_held_frame();
	if (!lr_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void *)&iface) || !iface)
	{
		ERROR_LOG(LOG_G3D, "Failed to get HW rendering interface!");
		return;
	}
	if (iface->interface_version != RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION)
	{
		ERROR_LOG(LOG_G3D, "HW render interface mismatch, expected %u, got %u!", RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION, iface->interface_version);
		return;
	}
	if (!lr_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void *)&upscaler)
		|| !upscaler || upscaler->interface_version != RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION)
		upscaler = NULL;
	tu_set_interface(upscaler);

	INFO_LOG(LOG_G3D, "Context reset");
	if (gpu)
		gpu_device_lost();
	/* The context was kept (cache_context): what runs for the backbuffers that it has stops until the new ones come. */
	if (v->draw)
		draw_handle_event(v->draw, DRAW_EVENT_LOST_BACKBUFFER, -1, -1, NULL, NULL);
	else if (vk && create_presentation(iface))
		create_draw(v);
	if (!v->draw)
		return;
	draw_handle_event(v->draw, DRAW_EVENT_GOT_BACKBUFFER, g_CoreParameter.pixelWidth, g_CoreParameter.pixelHeight, NULL, NULL);
	if (gpu)
		gpu_device_restore(v->draw);
}

static void context_destroy(lr_video_t *v)
{
	INFO_LOG(LOG_G3D, "Context destroy");
	lr_finish_held_frame();
	INFO_LOG(LOG_G3D, "Vulkan: %lu runs kept their frame open for a pipeline that was being made", lr_frames_held);
	lr_frames_held = 0;
	if (vk)
	{
		vulkan_wait_idle(vk);
		if (gpu)
			gpu_device_lost();
	}
	/* The interface goes with the context. */
	tu_set_interface(NULL);
}

static void output_size(lr_video_t *v, int width, int height)
{
	if (presentation)
		lrvk_resize(presentation, width, height);
}

static void swap(lr_video_t *v)
{
	if (presentation)
		lrvk_wait(presentation);
	lr_video_show(v);
}

static void destroy(lr_video_t *v)
{
	if (vk)
	{
		if (v->draw)
			draw_handle_event(v->draw, DRAW_EVENT_LOST_BACKBUFFER, vulkan_backbuffer_width(vk), vulkan_backbuffer_height(vk), NULL, NULL);
		lr_video_drop_draw(v);
		vulkan_wait_idle(vk);
		if (presentation)
		{
			vk->presentation = NULL;
			lrvk_free(presentation, vk);
			free(presentation);
			presentation = NULL;
		}
		free_vulkan();
	}
	free(v);
}

lr_video_t *lr_vulkan_create(void)
{
	static const lr_video_ops_t ops = { destroy, swap, context_reset, context_destroy, output_size };
	static const struct retro_hw_render_context_negotiation_interface_vulkan negotiation =
	{
		RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN,
		RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN_VERSION,
		get_application_info,
		create_device,
		NULL,
		NULL,
		create_device2
	};
	/* A frontend from before version 2 rejects any other than 1, and would then make a device of its own. */
	static const struct retro_hw_render_context_negotiation_interface_vulkan negotiation_v1 =
	{
		RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN,
		1,
		get_application_info,
		create_device,
		NULL
	};
	struct retro_hw_render_context_negotiation_interface support;
	const struct retro_hw_render_upscaler_interface *upscaler = NULL;
	lr_video_t *v = (lr_video_t *)lr_video_alloc(sizeof(*v), &ops, RETRO_HW_CONTEXT_VULKAN, VK_MAKE_VERSION(1, 0, 18), 0, true);

	if (!v)
		return NULL;
	v->name = "Vulkan";
	v->gpuCore = GPUCORE_VULKAN;
	/* Beside SET_HW_RENDER this only tells the frontend to make the context for its temporal upscaler; the interface itself
	 * is asked for once the context is up. */
	lr_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void *)&upscaler);

	support.interface_type = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN;
	support.interface_version = 0;
	if (!lr_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &support))
		support.interface_version = 0;
	lr_environ(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, (void *)(support.interface_version >= 2 ? &negotiation : &negotiation_v1));
	g_Config.iGPUBackend = GPU_BACKEND_VULKAN;
	return v;
}
