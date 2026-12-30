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

#include <retro_posix_source.h>

#include <stdio.h>

#include "Common/CommonTypes.h"
#include "Common/GPU/Vulkan/VulkanLoader.h"
#include "Common/LogC.h"

/* What an extension had before it became a part of Vulkan. Some drivers only have the old name even then. */
#define LOAD_INSTANCE(name, core_version) \
	do { \
		name = NULL; \
		if (api_version >= core_version) \
			vulkan_symbol_wrapper_load_instance_symbol(instance, #name, (PFN_vkVoidFunction *)&name); \
		if (!name) \
			vulkan_symbol_wrapper_load_instance_symbol(instance, #name "KHR", (PFN_vkVoidFunction *)&name); \
	} while (0)
#define LOAD_DEVICE(name, core_version) \
	do { \
		name = NULL; \
		if (api_version >= core_version) \
			vulkan_symbol_wrapper_load_device_symbol(device, #name, (PFN_vkVoidFunction *)&name); \
		if (!name) \
			vulkan_symbol_wrapper_load_device_symbol(device, #name "KHR", (PFN_vkVoidFunction *)&name); \
	} while (0)

bool VulkanLoadGlobalFunctions(PFN_vkGetInstanceProcAddr get_instance_proc_addr)
{
	vulkan_symbol_wrapper_init(get_instance_proc_addr);
	return vulkan_symbol_wrapper_load_global_symbols();
}

bool VulkanLoadInstanceFunctions(VkInstance instance, const VulkanExtensions *extensions, uint32_t api_version)
{
	if (!vulkan_symbol_wrapper_load_core_symbols(instance))
		return false;
	if (extensions->KHR_get_physical_device_properties2)
	{
		LOAD_INSTANCE(vkGetPhysicalDeviceProperties2, VK_API_VERSION_1_1);
		LOAD_INSTANCE(vkGetPhysicalDeviceFeatures2, VK_API_VERSION_1_1);
	}
	return true;
}

bool VulkanLoadDeviceFunctions(VkDevice device, const VulkanExtensions *extensions, uint32_t api_version)
{
	if (!vulkan_symbol_wrapper_load_core_device_symbols(device))
		return false;
	if (extensions->KHR_dedicated_allocation)
	{
		LOAD_DEVICE(vkGetBufferMemoryRequirements2, VK_API_VERSION_1_1);
		LOAD_DEVICE(vkGetImageMemoryRequirements2, VK_API_VERSION_1_1);
	}
	if (extensions->KHR_create_renderpass2)
		LOAD_DEVICE(vkCreateRenderPass2, VK_API_VERSION_1_2);
	return true;
}

const char *VulkanResultToString(VkResult res)
{
	static const struct {
		VkResult res;
		const char *name;
	} names[] = {
		{ VK_NOT_READY, "VK_NOT_READY" },
		{ VK_TIMEOUT, "VK_TIMEOUT" },
		{ VK_EVENT_SET, "VK_EVENT_SET" },
		{ VK_EVENT_RESET, "VK_EVENT_RESET" },
		{ VK_INCOMPLETE, "VK_INCOMPLETE" },
		{ VK_ERROR_OUT_OF_HOST_MEMORY, "VK_ERROR_OUT_OF_HOST_MEMORY" },
		{ VK_ERROR_OUT_OF_DEVICE_MEMORY, "VK_ERROR_OUT_OF_DEVICE_MEMORY" },
		{ VK_ERROR_INITIALIZATION_FAILED, "VK_ERROR_INITIALIZATION_FAILED" },
		{ VK_ERROR_DEVICE_LOST, "VK_ERROR_DEVICE_LOST" },
		{ VK_ERROR_MEMORY_MAP_FAILED, "VK_ERROR_MEMORY_MAP_FAILED" },
		{ VK_ERROR_LAYER_NOT_PRESENT, "VK_ERROR_LAYER_NOT_PRESENT" },
		{ VK_ERROR_EXTENSION_NOT_PRESENT, "VK_ERROR_EXTENSION_NOT_PRESENT" },
		{ VK_ERROR_FEATURE_NOT_PRESENT, "VK_ERROR_FEATURE_NOT_PRESENT" },
		{ VK_ERROR_INCOMPATIBLE_DRIVER, "VK_ERROR_INCOMPATIBLE_DRIVER" },
		{ VK_ERROR_TOO_MANY_OBJECTS, "VK_ERROR_TOO_MANY_OBJECTS" },
		{ VK_ERROR_FORMAT_NOT_SUPPORTED, "VK_ERROR_FORMAT_NOT_SUPPORTED" },
		{ VK_ERROR_SURFACE_LOST_KHR, "VK_ERROR_SURFACE_LOST_KHR" },
		{ VK_SUBOPTIMAL_KHR, "VK_SUBOPTIMAL_KHR" },
		{ VK_ERROR_OUT_OF_DATE_KHR, "VK_ERROR_OUT_OF_DATE_KHR" },
		{ VK_ERROR_INCOMPATIBLE_DISPLAY_KHR, "VK_ERROR_INCOMPATIBLE_DISPLAY_KHR" },
		{ VK_ERROR_NATIVE_WINDOW_IN_USE_KHR, "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR" },
		{ VK_ERROR_OUT_OF_POOL_MEMORY, "VK_ERROR_OUT_OF_POOL_MEMORY_KHR" },
		{ VK_ERROR_INVALID_EXTERNAL_HANDLE, "VK_ERROR_INVALID_EXTERNAL_HANDLE_KHR" },
		{ VK_ERROR_FRAGMENTED_POOL, "VK_ERROR_FRAGMENTED_POOL" },
		{ VK_ERROR_UNKNOWN, "VK_ERROR_UNKNOWN (-13)" },
		{ VK_ERROR_FRAGMENTATION, "VK_ERROR_FRAGMENTATION" },
		{ VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS, "VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS" },
		{ VK_PIPELINE_COMPILE_REQUIRED, "VK_PIPELINE_COMPILE_REQUIRED" },
		{ VK_ERROR_VALIDATION_FAILED_EXT, "VK_ERROR_VALIDATION_FAILED_EXT" },
		{ VK_ERROR_INVALID_SHADER_NV, "VK_ERROR_INVALID_SHADER_NV" },
		{ VK_ERROR_INVALID_DRM_FORMAT_MODIFIER_PLANE_LAYOUT_EXT, "VK_ERROR_INVALID_DRM_FORMAT_MODIFIER_PLANE_LAYOUT_EXT" },
		{ VK_ERROR_NOT_PERMITTED_KHR, "VK_ERROR_NOT_PERMITTED_KHR" },
		{ VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT, "VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT" },
		{ VK_THREAD_IDLE_KHR, "VK_THREAD_IDLE_KHR" },
		{ VK_THREAD_DONE_KHR, "VK_THREAD_DONE_KHR" },
		{ VK_OPERATION_DEFERRED_KHR, "VK_OPERATION_DEFERRED_KHR" },
		{ VK_OPERATION_NOT_DEFERRED_KHR, "VK_OPERATION_NOT_DEFERRED_KHR" }
	};
	/* This isn't thread safe, but it should be rare, and at worst there is a jumble of two messages. */
	static char unknown[32];
	size_t i;

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		if (names[i].res == res)
			return names[i].name;
	snprintf(unknown, sizeof(unknown), "VK_ERROR_???: 0x%08x", (unsigned)res);
	return unknown;
}
