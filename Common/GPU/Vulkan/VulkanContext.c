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

#include <retro_posix_source.h>

#include "ppsspp_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/GPU/Vulkan/VulkanContext.h"

#include "Common/GPU/Vulkan/BuiltinVulkanShaders.h"
#include "Common/LogC.h"
#include "Common/System/System.h"

/* ---- The instance ---- */

static bool has_instance_extension(const char *name)
{
	VkExtensionProperties *list;
	bool found = false;
	u32 count = 0;
	u32 i;

	if (vkEnumerateInstanceExtensionProperties(NULL, &count, NULL) != VK_SUCCESS || !count)
		return false;
	list = (VkExtensionProperties *)calloc(count, sizeof(*list));
	/* Fewer than there are is no error that matters. */
	if (!list || vkEnumerateInstanceExtensionProperties(NULL, &count, list) < 0)
		count = 0;
	for (i = 0; i < count && !found; i++)
		found = !strcmp(list[i].extensionName, name);
	free(list);
	return found;
}

bool vulkan_init(VulkanContext *vulkan, VkInstance instance)
{
	u32 i;

	mpsc_stack_init(&vulkan->deletions);
	retro_atomic_ptr_init(&vulkan->spare, NULL);
	vulkan->frames = VULKAN_FRAMES;

	/* This is fine with any version from 1.0 to 1.4, and doesn't know about higher ones. */
	vulkan->instance_version = VK_API_VERSION_1_0;
	if (vkEnumerateInstanceVersion)
	{
		vkEnumerateInstanceVersion(&vulkan->instance_version);
		vulkan->instance_version &= 0xfffff000; /* without the patch version */
		vulkan->instance_version = MIN(VK_API_VERSION_1_4, vulkan->instance_version);
		INFO_LOG(LOG_G3D, "Detected Vulkan API version: %u.%u", (unsigned)VK_API_VERSION_MAJOR(vulkan->instance_version),
			(unsigned)VK_API_VERSION_MINOR(vulkan->instance_version));
	}
	/* That is core as of Vulkan 1.1, so an instance of that can always use it, even if its owner didn't enable the
	 * extension. */
	vulkan->extensions.KHR_get_physical_device_properties2 = vulkan->instance_version >= VK_API_VERSION_1_1 || has_instance_extension(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
	if (!VulkanLoadInstanceFunctions(instance, &vulkan->extensions, vulkan->instance_version))
	{
		ERROR_LOG(LOG_G3D, "Vulkan functions of the instance are missing");
		return false;
	}

	if (vkEnumeratePhysicalDevices(instance, &vulkan->gpu_count, NULL) != VK_SUCCESS || !vulkan->gpu_count)
	{
		ERROR_LOG(LOG_G3D, "Vulkan driver found but no supported GPU is available");
		return false;
	}
	vulkan->gpus = (VkPhysicalDevice *)calloc(vulkan->gpu_count, sizeof(*vulkan->gpus));
	if (!vulkan->gpus || vkEnumeratePhysicalDevices(instance, &vulkan->gpu_count, vulkan->gpus) < 0)
	{
		ERROR_LOG(LOG_G3D, "Failed to enumerate physical devices");
		free(vulkan->gpus);
		vulkan->gpus = NULL;
		return false;
	}
	vulkan->instance = instance;

	INFO_LOG(LOG_G3D, "%u Vulkan devices found:", (unsigned)vulkan->gpu_count);
	for (i = 0; i < vulkan->gpu_count; i++)
	{
		VkPhysicalDeviceProperties props;

		vkGetPhysicalDeviceProperties(vulkan->gpus[i], &props);
		INFO_LOG(LOG_G3D, "%s (vendor: %08x)", props.deviceName, (unsigned)props.vendorID);
	}
	return true;
}

/* ---- The device ---- */

/* Prefers a discrete one */
static VkPhysicalDevice best_gpu(const VulkanContext *vulkan)
{
	VkPhysicalDevice best = vulkan->gpus[0];
	int most = -1;
	u32 i;

	for (i = 0; i < vulkan->gpu_count; i++)
	{
		VkPhysicalDeviceProperties props;
		int score = 0;

		vkGetPhysicalDeviceProperties(vulkan->gpus[i], &props);
		switch (props.deviceType)
		{
		case VK_PHYSICAL_DEVICE_TYPE_CPU:
			score = 1;
			break;
		case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
			score = 2;
			break;
		case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
			score = 20;
			break;
		case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
			score = 10;
			break;
		default:
			break;
		}
		if (props.vendorID == VULKAN_VENDOR_AMD || props.vendorID == VULKAN_VENDOR_NVIDIA)
			score += 5;
		if (score > most)
		{
			most = score;
			best = vulkan->gpus[i];
		}
	}
	return best;
}

static VkPhysicalDevice choose_gpu(const VulkanContext *vulkan, VkPhysicalDevice wanted)
{
	u32 i;

	if (wanted)
	{
		for (i = 0; i < vulkan->gpu_count; i++)
			if (vulkan->gpus[i] == wanted)
				return wanted;
		WARN_LOG(LOG_G3D, "The frontend's GPU is none of those found: choosing one");
	}
	return best_gpu(vulkan);
}

static void get_properties(VulkanContext *vulkan)
{
	VkPhysicalDeviceProperties2 all;

	vkGetPhysicalDeviceProperties(vulkan->gpu, &vulkan->props);
	/* It isn't valid to call the other one if the *device* is below 1.1. */
	if (!vulkan->extensions.KHR_get_physical_device_properties2 || !vkGetPhysicalDeviceProperties2 || vulkan->props.apiVersion < VK_API_VERSION_1_1)
		return;
	memset(&all, 0, sizeof(all));
	all.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	all.pNext = &vulkan->resolve;
	vulkan->resolve.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES;
	vkGetPhysicalDeviceProperties2(vulkan->gpu, &all);
	vulkan->resolve.pNext = NULL;
}

static bool choose_queue(VulkanContext *vulkan)
{
	VkQueueFamilyProperties *families;
	bool found = false;
	u32 count = 0;
	u32 i;

	vkGetPhysicalDeviceQueueFamilyProperties(vulkan->gpu, &count, NULL);
	families = (VkQueueFamilyProperties *)calloc(count ? count : 1, sizeof(*families));
	if (!families)
		return false;
	vkGetPhysicalDeviceQueueFamilyProperties(vulkan->gpu, &count, families);
	for (i = 0; i < count && !found; i++)
	{
		if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
		{
			vulkan->queue_family = i;
			vulkan->queue_flags = families[i].queueFlags;
			found = true;
		}
	}
	free(families);
	return found;
}

static void choose_depth_format(VulkanContext *vulkan)
{
	/* In this order. All supported devices will support at least one of these. */
	static const VkFormat formats[] = {
		VK_FORMAT_D24_UNORM_S8_UINT,
		VK_FORMAT_D32_SFLOAT_S8_UINT,
		VK_FORMAT_D16_UNORM_S8_UINT
	};
	const VkFormatFeatureFlags blit = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
	size_t i;

	vulkan->depth_format = VK_FORMAT_UNDEFINED;
	for (i = 0; i < ARRAY_SIZE(formats); i++)
	{
		VkFormatProperties props;

		vkGetPhysicalDeviceFormatProperties(vulkan->gpu, formats[i], &props);
		if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
		{
			vulkan->depth_format = formats[i];
			vulkan->depth_blit = (props.optimalTilingFeatures & blit) == blit;
			return;
		}
	}
}

typedef struct extension_list
{
	VkExtensionProperties *there;
	u32 there_count;
	u32 on_count;
	u32 version;

	const char **on;
} extension_list_t;

/* True if it is there. Since core, if not 0, it is without asking. But that is only so with an instance for that version, which
 * is up to the frontend, and its functions are missing with one for an older version: so this asks where it can. */
static bool enable(extension_list_t *list, const char *name, u32 core)
{
	u32 i;

	for (i = 0; i < list->on_count; i++)
		if (!strcmp(list->on[i], name))
			return true;
	for (i = 0; i < list->there_count; i++)
	{
		if (!strcmp(list->there[i].extensionName, name))
		{
			list->on[list->on_count++] = name;
			return true;
		}
	}
	return core && list->version >= core;
}

static bool list_extensions(const VulkanContext *vulkan, extension_list_t *list, u32 extra)
{
	u32 count = 0;

	memset(list, 0, sizeof(*list));
	list->version = vulkan->props.apiVersion;
	list->on = (const char **)calloc(extra + 32, sizeof(*list->on));
	if (!list->on)
		return false;
	if (vkEnumerateDeviceExtensionProperties(vulkan->gpu, NULL, &count, NULL) != VK_SUCCESS || !count)
		return true;
	list->there = (VkExtensionProperties *)calloc(count, sizeof(*list->there));
	if (!list->there)
		return false;
	if (vkEnumerateDeviceExtensionProperties(vulkan->gpu, NULL, &count, list->there) >= 0)
		list->there_count = count;
	return true;
}

static void choose_extensions(VulkanExtensions *x, extension_list_t *list)
{
	x->KHR_maintenance1 = enable(list, VK_KHR_MAINTENANCE1_EXTENSION_NAME, VK_API_VERSION_1_1);
	x->KHR_maintenance2 = enable(list, VK_KHR_MAINTENANCE2_EXTENSION_NAME, VK_API_VERSION_1_1);
	x->KHR_maintenance3 = enable(list, VK_KHR_MAINTENANCE3_EXTENSION_NAME, VK_API_VERSION_1_1);
	x->KHR_maintenance4 = enable(list, "VK_KHR_maintenance4", VK_API_VERSION_1_3);
	x->KHR_multiview = enable(list, VK_KHR_MULTIVIEW_EXTENSION_NAME, VK_API_VERSION_1_1);
	x->EXT_scalar_block_layout = enable(list, VK_EXT_SCALAR_BLOCK_LAYOUT_EXTENSION_NAME, VK_API_VERSION_1_2);
	if (enable(list, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME, VK_API_VERSION_1_1))
	{
		x->KHR_get_memory_requirements2 = true;
		x->KHR_dedicated_allocation = enable(list, VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME, VK_API_VERSION_1_1);
	}
	if (enable(list, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME, VK_API_VERSION_1_2))
	{
		x->KHR_create_renderpass2 = true;
		x->KHR_depth_stencil_resolve = enable(list, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME, VK_API_VERSION_1_2);
	}
	x->EXT_shader_stencil_export = enable(list, VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME, 0);
	x->EXT_fragment_shader_interlock = enable(list, VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME, 0);
	x->ARM_rasterization_order_attachment_access = enable(list, VK_ARM_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME, 0);
	x->EXT_provoking_vertex = enable(list, VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME, 0);
}

/* The feature structs, in one chain */
typedef struct feature_chain
{
	VkPhysicalDeviceFeatures2 all;
	VkPhysicalDeviceMultiviewFeatures multiview;
	VkPhysicalDeviceProvokingVertexFeaturesEXT provoking;
	VkPhysicalDeviceScalarBlockLayoutFeatures scalar;
} feature_chain_t;

static void link_features(feature_chain_t *f, const VulkanExtensions *x)
{
	void **next = &f->all.pNext;

	f->all.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	f->multiview.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES;
	f->provoking.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT;
	f->scalar.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES;
	*next = &f->multiview;
	next = &f->multiview.pNext;
	if (x->EXT_provoking_vertex)
	{
		*next = &f->provoking;
		next = &f->provoking.pNext;
	}
	if (x->EXT_scalar_block_layout)
		*next = &f->scalar;
}

/* Turns on a few safe ones if they are available, and those that are required. */
static void choose_features(VulkanContext *vulkan, feature_chain_t *on, const VkPhysicalDeviceFeatures *required)
{
	const VulkanExtensions *x = &vulkan->extensions;
	VkPhysicalDeviceFeatures *features = &vulkan->features;
	feature_chain_t there;

	memset(&there, 0, sizeof(there));
	link_features(&there, x);
	if (x->KHR_get_physical_device_properties2 && vkGetPhysicalDeviceFeatures2)
		vkGetPhysicalDeviceFeatures2(vulkan->gpu, &there.all);
	else
		vkGetPhysicalDeviceFeatures(vulkan->gpu, &there.all.features);

	memset(features, 0, sizeof(*features));
	features->dualSrcBlend = there.all.features.dualSrcBlend;
	features->logicOp = there.all.features.logicOp;
	features->depthClamp = there.all.features.depthClamp;
	features->depthBounds = there.all.features.depthBounds;
	features->samplerAnisotropy = there.all.features.samplerAnisotropy;
	features->shaderClipDistance = there.all.features.shaderClipDistance;
	features->shaderCullDistance = there.all.features.shaderCullDistance;
	features->sampleRateShading = there.all.features.sampleRateShading;
	if (required)
	{
		const VkBool32 *from = (const VkBool32 *)required;
		VkBool32 *to = (VkBool32 *)features;
		size_t i;

		for (i = 0; i < sizeof(*features) / sizeof(VkBool32); i++)
			if (from[i])
				to[i] = VK_TRUE;
	}

	memset(on, 0, sizeof(*on));
	link_features(on, x);
	on->all.features = *features;
	if (x->KHR_multiview)
		on->multiview.multiview = there.multiview.multiview;
	/* Strangely, on Intel, it reports these as available even though the extension isn't in the list. */
	vulkan->provoking_last = x->EXT_provoking_vertex;
	on->provoking.provokingVertexLast = x->EXT_provoking_vertex;
	on->scalar.scalarBlockLayout = there.scalar.scalarBlockLayout;
}

/* A super rough performance grade. Basically, all this wants to do is to tell low performance mobile devices, for
 * decisions on things like how to scale textures. */
static bool is_fast(const VkPhysicalDeviceProperties *props)
{
	int model;

	switch (props->vendorID)
	{
	case VULKAN_VENDOR_AMD:
	case VULKAN_VENDOR_NVIDIA:
	case VULKAN_VENDOR_INTEL:
		return true;
	case VULKAN_VENDOR_ARM:
		return sscanf(props->deviceName, "Mali-G%d", &model) == 1 && model >= 72;
	case VULKAN_VENDOR_QUALCOMM:
#if PPSSPP_PLATFORM(ANDROID)
		/* The roughest heuristic ever, this needs improvement. */
		return system_android_version() >= 30;
#elif PPSSPP_PLATFORM(WINDOWS)
		/* All the modern Qualcomm PC laptops are. */
		return true;
#else
		return false;
#endif
	default:
		return false;
	}
}

static bool start_heap(VulkanContext *vulkan)
{
	vk_heap_fns_t f;

	memset(&f, 0, sizeof(f));
	f.allocate_memory = vkAllocateMemory;
	f.free_memory = vkFreeMemory;
	f.map_memory = vkMapMemory;
	f.unmap_memory = vkUnmapMemory;
	f.invalidate_ranges = vkInvalidateMappedMemoryRanges;
	f.create_buffer = vkCreateBuffer;
	f.destroy_buffer = vkDestroyBuffer;
	f.create_image = vkCreateImage;
	f.destroy_image = vkDestroyImage;
	f.buffer_requirements = vkGetBufferMemoryRequirements;
	f.image_requirements = vkGetImageMemoryRequirements;
	if (vulkan->extensions.KHR_dedicated_allocation)
	{
		f.buffer_requirements2 = vkGetBufferMemoryRequirements2;
		f.image_requirements2 = vkGetImageMemoryRequirements2;
	}
	f.bind_buffer = vkBindBufferMemory;
	f.bind_image = vkBindImageMemory;
	return vk_heap_init(&vulkan->heap, vulkan->device, &vulkan->memory, vulkan->props.limits.nonCoherentAtomSize, &f, 0) != 0;
}

static bool make_device(VulkanContext *vulkan, const extension_list_t *list, const VkPhysicalDeviceFeatures *required,
	vulkan_create_device_t create, void *user)
{
	const float priority = 1.0f;
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo info;
	feature_chain_t features;

	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = vulkan->queue_family;
	queue.queueCount = 1;
	queue.pQueuePriorities = &priority;

	choose_features(vulkan, &features, required);

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	info.queueCreateInfoCount = 1;
	info.pQueueCreateInfos = &queue;
	info.enabledExtensionCount = list->on_count;
	info.ppEnabledExtensionNames = list->on_count ? list->on : NULL;
	if (vulkan->extensions.KHR_get_physical_device_properties2)
		info.pNext = &features.all;
	else
		info.pEnabledFeatures = &vulkan->features;

	if (create)
		vulkan->device = create(vulkan->gpu, user, &info);
	else if (vkCreateDevice(vulkan->gpu, &info, NULL, &vulkan->device) != VK_SUCCESS)
		vulkan->device = VK_NULL_HANDLE;
	return vulkan->device != VK_NULL_HANDLE;
}

bool vulkan_create_device(VulkanContext *vulkan, VkPhysicalDevice gpu, const char *const *extensions, u32 extension_count,
	const VkPhysicalDeviceFeatures *features, vulkan_create_device_t create, void *user)
{
	extension_list_t list;
	bool ok;
	u32 i;

	vulkan->gpu = choose_gpu(vulkan, gpu);
	get_properties(vulkan);
	INFO_LOG(LOG_G3D, "Chose physical device %s", vulkan->props.deviceName);
	vkGetPhysicalDeviceMemoryProperties(vulkan->gpu, &vulkan->memory);
	choose_depth_format(vulkan);
	if (!choose_queue(vulkan))
	{
		ERROR_LOG(LOG_G3D, "Could not find a graphics queue");
		return false;
	}

	ok = list_extensions(vulkan, &list, extension_count);
	if (ok)
	{
		list.on[list.on_count++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
		for (i = 0; i < extension_count; i++)
		{
			/* What the frontend does later may depend on it. */
			if (!enable(&list, extensions[i], 0))
				WARN_LOG(LOG_G3D, "Device extension '%s', which the frontend requires, is missing", extensions[i]);
		}
		choose_extensions(&vulkan->extensions, &list);
		ok = make_device(vulkan, &list, features, create, user);
	}
	free(list.there);
	free((void *)list.on);
	if (!ok)
	{
		ERROR_LOG(LOG_G3D, "Unable to create Vulkan device");
		return false;
	}
	if (!VulkanLoadDeviceFunctions(vulkan->device, &vulkan->extensions, vulkan->props.apiVersion))
	{
		ERROR_LOG(LOG_G3D, "Vulkan functions of the device are missing");
		return false;
	}
	vulkan->extensions.KHR_create_renderpass2 = vulkan->extensions.KHR_create_renderpass2 && vkCreateRenderPass2;
	INFO_LOG(LOG_G3D, "Vulkan device created");
	vulkan->heap_ready = start_heap(vulkan);
	vulkan->fast = is_fast(&vulkan->props);
	vkGetDeviceQueue(vulkan->device, vulkan->queue_family, 0, &vulkan->queue);
	return vulkan->heap_ready;
}

void vulkan_lock_queue(VulkanContext *vulkan)
{
	vulkan_presentation_t *p = vulkan->presentation;

	if (p && p->ops->lock_queue)
		p->ops->lock_queue(p);
}

void vulkan_unlock_queue(VulkanContext *vulkan)
{
	vulkan_presentation_t *p = vulkan->presentation;

	if (p && p->ops->unlock_queue)
		p->ops->unlock_queue(p);
}

void vulkan_wait_idle(VulkanContext *vulkan)
{
	vulkan_lock_queue(vulkan);
	vkQueueWaitIdle(vulkan->queue);
	vulkan_unlock_queue(vulkan);
}

bool vulkan_memory_type(const VulkanContext *vulkan, u32 types, VkMemoryPropertyFlags wanted, u32 *index)
{
	u32 i;

	for (i = 0; i < vulkan->memory.memoryTypeCount; i++)
	{
		if ((types >> i & 1) && (vulkan->memory.memoryTypes[i].propertyFlags & wanted) == wanted)
		{
			*index = i;
			return true;
		}
	}
	return false;
}

VkShaderModule vulkan_create_shader(VulkanContext *vulkan, VkShaderStageFlagBits stage, const char *source)
{
	VkShaderModule shader = VK_NULL_HANDLE;
	VkShaderModuleCreateInfo info;
	builtin_shader_match_t match;
	u32 *words;

	if (!builtin_shader_find(stage, source, &match))
		return VK_NULL_HANDLE;
	words = (u32 *)malloc((match.words + 1) * sizeof(*words));
	if (words && builtin_shader_read(&match, words))
	{
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
		info.pCode = words;
		info.codeSize = match.words * sizeof(*words);
		if (vkCreateShaderModule(vulkan->device, &info, NULL, &shader) != VK_SUCCESS)
			shader = VK_NULL_HANDLE;
	}
	free(words);
	return shader;
}

u32 vulkan_backbuffer_width(const VulkanContext *vulkan)
{
	return vulkan->presentation ? vulkan->presentation->extent.width : 0;
}

u32 vulkan_backbuffer_height(const VulkanContext *vulkan)
{
	return vulkan->presentation ? vulkan->presentation->extent.height : 0;
}

/* ---- Deleting ---- */

typedef enum deletion_kind
{
	DELETE_BY,
	DELETE_DESC_POOL,
	DELETE_SHADER,
	DELETE_IMAGE_VIEW,
	DELETE_SAMPLER,
	DELETE_PIPELINE,
	DELETE_PIPELINE_CACHE,
	DELETE_RENDER_PASS,
	DELETE_FRAMEBUFFER,
	DELETE_PIPELINE_LAYOUT,
	DELETE_DESC_LAYOUT,
	DELETE_BUFFER,
	DELETE_IMAGE
} deletion_kind_t;

struct vulkan_deletion
{
	mpsc_stack_node_t node; /* first */
	deletion_kind_t kind;

	union
	{
		VkShaderModule shader;
		VkImageView image_view;
		VkSampler sampler;
		VkPipeline pipeline;
		VkPipelineCache pipeline_cache;
		VkRenderPass render_pass;
		VkFramebuffer framebuffer;
		VkPipelineLayout pipeline_layout;
		VkDescriptorSetLayout desc_layout;
		VkDescriptorPool desc_pool;

		struct
		{
			vk_heap_alloc_t alloc;
			VkBuffer buffer;
		} buffer;
		struct
		{
			vk_heap_alloc_t alloc;
			VkImage image;
		} image;
		struct
		{
			void *arg;

			void (*func)(void *arg);
		} by;
	} u;
};

static void spare_chain(VulkanContext *vulkan, vulkan_deletion_t *first, vulkan_deletion_t *last)
{
	void *seen;

	do
	{
		seen = retro_atomic_load_acquire_ptr(&vulkan->spare);
		last->node.next = (mpsc_stack_node_t *)seen;
	} while (!retro_atomic_cas_ptr(&vulkan->spare, seen, (void *)first));
}

/* One that was used before, if there is. All of them are taken, and the rest is put back: who takes only the first
 * can't know that what comes after it is still that. */
static vulkan_deletion_t *new_deletion(VulkanContext *vulkan, deletion_kind_t kind)
{
	vulkan_deletion_t *d = (vulkan_deletion_t *)retro_atomic_exchange_ptr(&vulkan->spare, NULL);

	if (d)
	{
		vulkan_deletion_t *rest = (vulkan_deletion_t *)d->node.next;

		if (rest && !retro_atomic_cas_ptr(&vulkan->spare, NULL, (void *)rest))
		{
			vulkan_deletion_t *last = rest;

			while (last->node.next)
				last = (vulkan_deletion_t *)last->node.next;
			spare_chain(vulkan, rest, last);
		}
	}
	else
		d = (vulkan_deletion_t *)malloc(sizeof(*d));
	if (d)
		d->kind = kind;
	else
		ERROR_LOG(LOG_G3D, "No memory to delete something: it stays");
	return d;
}

#define DELETES(name, type, k, member) \
	void name(VulkanContext *vulkan, type *object) \
	{ \
		vulkan_deletion_t *d; \
\
		if (*object == VK_NULL_HANDLE) \
			return; \
		d = new_deletion(vulkan, k); \
		if (d) \
		{ \
			d->u.member = *object; \
			mpsc_stack_push(&vulkan->deletions, &d->node); \
		} \
		*object = VK_NULL_HANDLE; \
	}

DELETES(vulkan_delete_desc_pool, VkDescriptorPool, DELETE_DESC_POOL, desc_pool)
DELETES(vulkan_delete_shader, VkShaderModule, DELETE_SHADER, shader)
DELETES(vulkan_delete_image_view, VkImageView, DELETE_IMAGE_VIEW, image_view)
DELETES(vulkan_delete_sampler, VkSampler, DELETE_SAMPLER, sampler)
DELETES(vulkan_delete_pipeline, VkPipeline, DELETE_PIPELINE, pipeline)
DELETES(vulkan_delete_pipeline_cache, VkPipelineCache, DELETE_PIPELINE_CACHE, pipeline_cache)
DELETES(vulkan_delete_render_pass, VkRenderPass, DELETE_RENDER_PASS, render_pass)
DELETES(vulkan_delete_framebuffer, VkFramebuffer, DELETE_FRAMEBUFFER, framebuffer)
DELETES(vulkan_delete_pipeline_layout, VkPipelineLayout, DELETE_PIPELINE_LAYOUT, pipeline_layout)
DELETES(vulkan_delete_desc_layout, VkDescriptorSetLayout, DELETE_DESC_LAYOUT, desc_layout)

void vulkan_delete_buffer(VulkanContext *vulkan, VkBuffer *buffer, vk_heap_alloc_t *alloc)
{
	vulkan_deletion_t *d;

	if (*buffer == VK_NULL_HANDLE)
		return;
	d = new_deletion(vulkan, DELETE_BUFFER);
	if (d)
	{
		d->u.buffer.buffer = *buffer;
		d->u.buffer.alloc = *alloc;
		mpsc_stack_push(&vulkan->deletions, &d->node);
	}
	*buffer = VK_NULL_HANDLE;
	memset(alloc, 0, sizeof(*alloc));
}

void vulkan_delete_image(VulkanContext *vulkan, VkImage *image, vk_heap_alloc_t *alloc)
{
	vulkan_deletion_t *d;

	if (*image == VK_NULL_HANDLE)
		return;
	d = new_deletion(vulkan, DELETE_IMAGE);
	if (d)
	{
		d->u.image.image = *image;
		d->u.image.alloc = *alloc;
		mpsc_stack_push(&vulkan->deletions, &d->node);
	}
	*image = VK_NULL_HANDLE;
	memset(alloc, 0, sizeof(*alloc));
}

void vulkan_delete_by(VulkanContext *vulkan, void (*func)(void *arg), void *arg)
{
	vulkan_deletion_t *d = new_deletion(vulkan, DELETE_BY);

	if (d)
	{
		d->u.by.func = func;
		d->u.by.arg = arg;
		mpsc_stack_push(&vulkan->deletions, &d->node);
	}
}

static void perform(VulkanContext *vulkan, vulkan_deletion_t *d)
{
	VkDevice device = vulkan->device;

	switch (d->kind)
	{
	case DELETE_BY:
		break;
	case DELETE_DESC_POOL:
		vkDestroyDescriptorPool(device, d->u.desc_pool, NULL);
		break;
	case DELETE_SHADER:
		vkDestroyShaderModule(device, d->u.shader, NULL);
		break;
	case DELETE_IMAGE_VIEW:
		vkDestroyImageView(device, d->u.image_view, NULL);
		break;
	case DELETE_SAMPLER:
		vkDestroySampler(device, d->u.sampler, NULL);
		break;
	case DELETE_PIPELINE:
		vkDestroyPipeline(device, d->u.pipeline, NULL);
		break;
	case DELETE_PIPELINE_CACHE:
		vkDestroyPipelineCache(device, d->u.pipeline_cache, NULL);
		break;
	case DELETE_RENDER_PASS:
		vkDestroyRenderPass(device, d->u.render_pass, NULL);
		break;
	case DELETE_FRAMEBUFFER:
		vkDestroyFramebuffer(device, d->u.framebuffer, NULL);
		break;
	case DELETE_PIPELINE_LAYOUT:
		vkDestroyPipelineLayout(device, d->u.pipeline_layout, NULL);
		break;
	case DELETE_DESC_LAYOUT:
		vkDestroyDescriptorSetLayout(device, d->u.desc_layout, NULL);
		break;
	case DELETE_BUFFER:
		vk_heap_destroy_buffer(&vulkan->heap, d->u.buffer.buffer, &d->u.buffer.alloc);
		break;
	case DELETE_IMAGE:
		vk_heap_destroy_image(&vulkan->heap, d->u.image.image, &d->u.image.alloc);
		break;
	}
}

/* Views are deleted before what they are of, as their order is that in which they came. */
static void perform_list(VulkanContext *vulkan, vulkan_deletion_t *list)
{
	vulkan_deletion_t *last = NULL;
	vulkan_deletion_t *d;

	/* A call may have to wait for something that uses others of these. */
	for (d = list; d; d = (vulkan_deletion_t *)d->node.next)
		if (d->kind == DELETE_BY)
			d->u.by.func(d->u.by.arg);
	for (d = list; d; d = (vulkan_deletion_t *)d->node.next)
	{
		perform(vulkan, d);
		last = d;
	}
	if (last)
		spare_chain(vulkan, list, last);
}

/* All that is queued, the oldest first */
static vulkan_deletion_t *take_queued(VulkanContext *vulkan)
{
	return (vulkan_deletion_t *)mpsc_stack_reverse(mpsc_stack_drain(&vulkan->deletions));
}

void vulkan_delete_now(VulkanContext *vulkan)
{
	vulkan_deletion_t *list;
	int i;

	for (i = 0; i < VULKAN_FRAMES; i++)
	{
		list = vulkan->of_frame[i];
		vulkan->of_frame[i] = NULL;
		perform_list(vulkan, list);
	}
	/* Those may have deleted more, and so may these. */
	while ((list = take_queued(vulkan)) != NULL)
		perform_list(vulkan, list);
}

/* ---- Frames ---- */

void vulkan_begin_frame(VulkanContext *vulkan)
{
	vulkan_deletion_t *list = vulkan->of_frame[vulkan->frame];

	vulkan->of_frame[vulkan->frame] = NULL;
	perform_list(vulkan, list);
}

void vulkan_end_frame(VulkanContext *vulkan)
{
	vulkan_deletion_t *list = take_queued(vulkan);

	/* There is only something left if it wasn't begun. */
	if (vulkan->of_frame[vulkan->frame])
	{
		vulkan_deletion_t *last = vulkan->of_frame[vulkan->frame];

		while (last->node.next)
			last = (vulkan_deletion_t *)last->node.next;
		last->node.next = (mpsc_stack_node_t *)list;
	}
	else
		vulkan->of_frame[vulkan->frame] = list;
	vulkan->frame = vulkan->frame + 1 < vulkan->frames ? vulkan->frame + 1 : 0;
}

void vulkan_set_frames(VulkanContext *vulkan, int frames)
{
	vulkan->frames = frames;
	if (vulkan->frame >= frames)
		vulkan->frame = 0;
}

void vulkan_free(VulkanContext *vulkan)
{
	vulkan_deletion_t *d;

	if (vulkan->device)
	{
		if (vulkan->heap_ready)
		{
			vulkan_delete_now(vulkan);
			vk_heap_shutdown(&vulkan->heap);
		}
		if (!vulkan->keep_device)
			vkDestroyDevice(vulkan->device, NULL);
	}
	d = (vulkan_deletion_t *)retro_atomic_exchange_ptr(&vulkan->spare, NULL);
	while (d)
	{
		vulkan_deletion_t *next = (vulkan_deletion_t *)d->node.next;

		free(d);
		d = next;
	}
	free(vulkan->gpus);
	memset(vulkan, 0, sizeof(*vulkan));
}

/* ---- Names ---- */

bool vulkan_version_is_hash(const VkPhysicalDeviceProperties *props)
{
	/* Now they only use major versions. This can (in theory) miss one. */
	return VK_VERSION_PATCH(props->driverVersion) > 0 || VK_VERSION_MAJOR(props->driverVersion) > 100;
}

/* Of textures and depth buffers */
const char *vulkan_format_name(VkFormat format)
{
	switch (format)
	{
	case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
		return "A1R5G5B5_UNORM_PACK16";
	case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
		return "A8B8G8R8_UNORM_PACK32";
	case VK_FORMAT_B4G4R4A4_UNORM_PACK16:
		return "B4G4R4A4_UNORM_PACK16";
	case VK_FORMAT_B5G5R5A1_UNORM_PACK16:
		return "B5G5R5A1_UNORM_PACK16";
	case VK_FORMAT_B5G6R5_UNORM_PACK16:
		return "B5G6R5_UNORM_PACK16";
	case VK_FORMAT_B8G8R8A8_UNORM:
		return "B8G8R8A8_UNORM";
	case VK_FORMAT_R16G16B16A16_SFLOAT:
		return "R16G16B16A16_SFLOAT";
	case VK_FORMAT_R4G4B4A4_UNORM_PACK16:
		return "R4G4B4A4_UNORM_PACK16";
	case VK_FORMAT_R5G5B5A1_UNORM_PACK16:
		return "R5G5B5A1_UNORM_PACK16";
	case VK_FORMAT_R5G6B5_UNORM_PACK16:
		return "R5G6B5_UNORM_PACK16";
	case VK_FORMAT_R8G8B8A8_UNORM:
		return "R8G8B8A8_UNORM";
	case VK_FORMAT_R8_UNORM:
		return "R8_UNORM";
	case VK_FORMAT_D24_UNORM_S8_UINT:
		return "D24S8";
	case VK_FORMAT_D16_UNORM:
		return "D16";
	case VK_FORMAT_D16_UNORM_S8_UINT:
		return "D16S8";
	case VK_FORMAT_D32_SFLOAT:
		return "D32f";
	case VK_FORMAT_D32_SFLOAT_S8_UINT:
		return "D32fS8";
	case VK_FORMAT_UNDEFINED:
		return "UNDEFINED (BAD!)";
	default:
		return "(format not added to string list)";
	}
}
