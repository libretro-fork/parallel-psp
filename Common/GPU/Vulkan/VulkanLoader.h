/* Copyright (c) 2016- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */


/* Vulkan's functions, which the frontend's loader has: by libretro-common's wrapper, so the names in here are macros. */

#pragma once

#include <boolean.h>

/* Of VK_KHR_portability_subset */
#define VK_ENABLE_BETA_EXTENSIONS 1

#include <vulkan/vulkan_symbol_wrapper.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Which of these can be used */
typedef struct VulkanExtensions {
	bool KHR_get_physical_device_properties2;  /* of the instance */

	bool KHR_maintenance1;  /* required for KHR_create_renderpass2 */
	bool KHR_maintenance2;
	bool KHR_maintenance3;
	bool KHR_maintenance4;
	bool KHR_multiview;     /* required for KHR_create_renderpass2 */
	bool KHR_get_memory_requirements2;
	bool KHR_dedicated_allocation;
	bool KHR_create_renderpass2;
	bool KHR_depth_stencil_resolve;
	bool EXT_shader_stencil_export;
	bool ARM_rasterization_order_attachment_access;
	bool EXT_fragment_shader_interlock;
	bool EXT_provoking_vertex;
	bool EXT_scalar_block_layout;
} VulkanExtensions;

/* These come one after the other. False if there are functions missing that every Vulkan has. */
bool VulkanLoadGlobalFunctions(PFN_vkGetInstanceProcAddr get_instance_proc_addr);
bool VulkanLoadInstanceFunctions(VkInstance instance, const VulkanExtensions *extensions, uint32_t api_version);
/* Those of the device itself, which are faster */
bool VulkanLoadDeviceFunctions(VkDevice device, const VulkanExtensions *extensions, uint32_t api_version);

const char *VulkanResultToString(VkResult res);

#ifdef __cplusplus
}
#endif
