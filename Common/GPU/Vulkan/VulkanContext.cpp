#define __STDC_LIMIT_MACROS

#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <iostream>

#include "Common/System/System.h"
#include "Common/Log.h"
#include "Common/GPU/Shader.h"
#include "Common/GPU/MiscTypes.h"
#include "Common/GPU/Vulkan/VulkanContext.h"
#include "Common/GPU/Vulkan/BuiltinVulkanShaders.h"
#include "Common/StringUtils.h"
#include <encodings/xxh3.h>
#include <encodings/xxh32.h>

VulkanContext::VulkanContext() {
	// Do nothing here.
}

// Those of the driver, not of its layers
static bool HasInstanceExtension(const char *name) {
	uint32_t count = 0;
	std::vector<VkExtensionProperties> extensions;
	VkResult res;
	do {
		res = vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
		if (res != VK_SUCCESS)
			return false;
		extensions.resize(count);
		res = vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data());
	} while (res == VK_INCOMPLETE);
	for (uint32_t i = 0; i < count && res == VK_SUCCESS; i++) {
		if (!strcmp(extensions[i].extensionName, name))
			return true;
	}
	return false;
}

VkResult VulkanContext::CreateInstanceExternal(VkInstance instance) {
	instance_ = instance;

	// Our code is fine with any version from 1.0 to 1.4, we don't know about higher versions.
	vulkanInstanceApiVersion_ = VK_API_VERSION_1_0;
	if (vkEnumerateInstanceVersion) {
		vkEnumerateInstanceVersion(&vulkanInstanceApiVersion_);
		vulkanInstanceApiVersion_ &= 0xFFFFF000;  // Remove patch version.
		vulkanInstanceApiVersion_ = std::min(VK_API_VERSION_1_4, vulkanInstanceApiVersion_);
		INFO_LOG(Log::G3D, "Detected Vulkan API version: %s", FormatAPIVersion(vulkanInstanceApiVersion_).c_str());
	}

	// vkGetPhysicalDeviceProperties2/Features2 are core as of Vulkan 1.1, so an instance of that can always use
	// them, even if its owner didn't enable the KHR extension.
	extensionsLookup_.KHR_get_physical_device_properties2 =
		vulkanInstanceApiVersion_ >= VK_API_VERSION_1_1 || HasInstanceExtension(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);

	if (!VulkanLoadInstanceFunctions(instance_, &extensionsLookup_, vulkanInstanceApiVersion_)) {
		init_error_ = "Vulkan functions of the instance are missing";
		instance_ = nullptr;
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	uint32_t gpu_count = 1;
	VkResult res = vkEnumeratePhysicalDevices(instance_, &gpu_count, nullptr);
	if (gpu_count <= 0) {
		ERROR_LOG(Log::G3D, "Vulkan driver found but no supported GPU is available");
		init_error_ = "No Vulkan physical devices found";
		instance_ = nullptr;
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	_dbg_assert_(gpu_count > 0);
	physical_devices_.resize(gpu_count);
	physicalDeviceProperties_.resize(gpu_count);
	res = vkEnumeratePhysicalDevices(instance_, &gpu_count, physical_devices_.data());
	if (res != VK_SUCCESS) {
		init_error_ = "Failed to enumerate physical devices";
		instance_ = nullptr;
		return res;
	}

	if (extensionsLookup_.KHR_get_physical_device_properties2 && vkGetPhysicalDeviceProperties2) {
		for (uint32_t i = 0; i < gpu_count; i++) {
			// Now, we need to do a special check for vkGetPhysicalDeviceProperties2. Unfortunately, it is not valid to call it
			// if the *device* is below 1.1.

			VkPhysicalDeviceProperties tempProps{};
			vkGetPhysicalDeviceProperties(physical_devices_[i], &tempProps);
			if (tempProps.apiVersion < VK_API_VERSION_1_1) {
				// This device is too old to support vkGetPhysicalDeviceProperties2, so we will just use the old function.
				vkGetPhysicalDeviceProperties(physical_devices_[i], &physicalDeviceProperties_[i].properties);
				continue;
			}

			VkPhysicalDeviceProperties2 props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
			VkPhysicalDevicePushDescriptorPropertiesKHR pushProps{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR};
			VkPhysicalDeviceExternalMemoryHostPropertiesEXT extHostMemProps{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
			VkPhysicalDeviceDepthStencilResolveProperties depthStencilResolveProps{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES};
			ChainStruct(props2, &pushProps);
			ChainStruct(props2, &extHostMemProps);
			ChainStruct(props2, &depthStencilResolveProps);
			vkGetPhysicalDeviceProperties2(physical_devices_[i], &props2);

			// Don't want bad pointers sitting around. Probably not really necessary.
			props2.pNext = nullptr;
			pushProps.pNext = nullptr;
			extHostMemProps.pNext = nullptr;
			depthStencilResolveProps.pNext = nullptr;
			physicalDeviceProperties_[i].properties = props2.properties;
			physicalDeviceProperties_[i].pushDescriptorProperties = pushProps;
			physicalDeviceProperties_[i].externalMemoryHostProperties = extHostMemProps;
			physicalDeviceProperties_[i].depthStencilResolve = depthStencilResolveProps;
		}
	} else {
		for (uint32_t i = 0; i < gpu_count; i++) {
			vkGetPhysicalDeviceProperties(physical_devices_[i], &physicalDeviceProperties_[i].properties);
		}
	}

	// Log the list of devices.
	INFO_LOG(Log::G3D, "%d Vulkan devices found:", (int)physicalDeviceProperties_.size());
	for (const auto &props : physicalDeviceProperties_) {
		INFO_LOG(Log::G3D, "%s (vendor: %08x)", props.properties.deviceName, props.properties.vendorID);
	}

	return VK_SUCCESS;
}

VulkanContext::~VulkanContext() {
	_dbg_assert_(instance_ == VK_NULL_HANDLE);
}

void VulkanContext::DestroyInstance() {

	instance_ = VK_NULL_HANDLE;
}

void VulkanContext::BeginFrame() {
	FrameData *frame = &frame_[curFrame_];
	// Process pending deletes.
	frame->deleteList.PerformDeletes(this, &heap_);
}

void VulkanContext::EndFrame() {
	frame_[curFrame_].deleteList.Take(globalDeleteList_);
	curFrame_++;
	if (curFrame_ >= inflightFrames_) {
		curFrame_ = 0;
	}
}

void VulkanContext::UpdateInflightFrames(int n) {
	_dbg_assert_(n >= 1 && n <= MAX_INFLIGHT_FRAMES);
	inflightFrames_ = n;
	if (curFrame_ >= inflightFrames_) {
		curFrame_ = 0;
	}
}

void VulkanContext::WaitUntilQueueIdle() {
	// Should almost never be used
	LockQueue();
	vkQueueWaitIdle(gfx_queue_);
	UnlockQueue();
}

bool VulkanContext::MemoryTypeFromProperties(uint32_t typeBits, VkFlags requirements_mask, uint32_t *typeIndex) {
	// Search memtypes to find first index with those properties
	for (uint32_t i = 0; i < 32; i++) {
		if ((typeBits & 1) == 1) {
			// Type is available, does it match user properties?
			if ((memory_properties_.memoryTypes[i].propertyFlags & requirements_mask) == requirements_mask) {
				*typeIndex = i;
				return true;
			}
		}
		typeBits >>= 1;
	}
	// No memory types matched, return failure
	return false;
}

VkResult VulkanContext::GetDeviceExtensionList(std::vector<VkExtensionProperties> *extensions) {
	VkResult res;
	do {
		uint32_t device_extension_count;
		res = vkEnumerateDeviceExtensionProperties(physical_devices_[physical_device_], nullptr, &device_extension_count, nullptr);
		if (res != VK_SUCCESS)
			return res;
		if (!device_extension_count)
			return VK_SUCCESS;
		extensions->resize(device_extension_count);
		res = vkEnumerateDeviceExtensionProperties(physical_devices_[physical_device_], nullptr, &device_extension_count, extensions->data());
	} while (res == VK_INCOMPLETE);
	return res;
}

int VulkanContext::GetBestPhysicalDevice() const {
	// Rules: Prefer discrete over embedded.
	// Prefer nVidia over Intel.

	int maxScore = -1;
	int best = -1;

	for (size_t i = 0; i < physical_devices_.size(); i++) {
		int score = 0;
		VkPhysicalDeviceProperties props;
		vkGetPhysicalDeviceProperties(physical_devices_[i], &props);
		switch (props.deviceType) {
		case VK_PHYSICAL_DEVICE_TYPE_CPU:
			score += 1;
			break;
		case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
			score += 2;
			break;
		case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
			score += 20;
			break;
		case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
			score += 10;
			break;
		default:
			break;
		}
		if (props.vendorID == VULKAN_VENDOR_AMD) {
			score += 5;
		} else if (props.vendorID == VULKAN_VENDOR_NVIDIA) {
			score += 5;
		}
		if (score > maxScore) {
			best = (int)i;
			maxScore = score;
		}
	}
	return best;
}

bool VulkanContext::EnableDeviceExtension(const char *extension, uint32_t coreVersion) {
	if (coreVersion != 0 && vulkanDeviceApiVersion_ >= coreVersion) {
		return true;
	}
	for (const char *alreadyEnabled : device_extensions_enabled_) {
		if (!strcmp(alreadyEnabled, extension)) {
			return true;
		}
	}
	for (auto &iter : device_extension_properties_) {
		if (!strcmp(iter.extensionName, extension)) {
			device_extensions_enabled_.push_back(extension);
			return true;
		}
	}
	return false;
}

VkResult VulkanContext::CreateDevice(int physical_device, const std::vector<const char *> &extraDeviceExtensions, const VkPhysicalDeviceFeatures *extraRequiredFeatures,
	VkDevice (*createDevice)(VkPhysicalDevice, void *, const VkDeviceCreateInfo *), void *createDeviceUser) {
	physical_device_ = physical_device;
	INFO_LOG(Log::G3D, "Chose physical device %d: %s", physical_device, physicalDeviceProperties_[physical_device].properties.deviceName);

	vulkanDeviceApiVersion_ = physicalDeviceProperties_[physical_device].properties.apiVersion;

	queue_count = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(physical_devices_[physical_device_], &queue_count, nullptr);
	_dbg_assert_(queue_count >= 1);

	queueFamilyProperties_.resize(queue_count);
	vkGetPhysicalDeviceQueueFamilyProperties(physical_devices_[physical_device_], &queue_count, queueFamilyProperties_.data());
	_dbg_assert_(queue_count >= 1);

	// Detect preferred depth/stencil formats, in this order. All supported devices will support at least one of these.
	static const VkFormat depthStencilFormats[] = {
		VK_FORMAT_D24_UNORM_S8_UINT,
		VK_FORMAT_D32_SFLOAT_S8_UINT,
		VK_FORMAT_D16_UNORM_S8_UINT,
	};

	deviceInfo_.preferredDepthStencilFormat = VK_FORMAT_UNDEFINED;
	for (size_t i = 0; i < ARRAY_SIZE(depthStencilFormats); i++) {
		VkFormatProperties props;
		vkGetPhysicalDeviceFormatProperties(physical_devices_[physical_device_], depthStencilFormats[i], &props);
		if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
			deviceInfo_.preferredDepthStencilFormat = depthStencilFormats[i];
			break;
		}
	}

	VkFormatProperties preferredProps;
	vkGetPhysicalDeviceFormatProperties(physical_devices_[physical_device_], deviceInfo_.preferredDepthStencilFormat, &preferredProps);
	if ((preferredProps.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) &&
		(preferredProps.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
		deviceInfo_.canBlitToPreferredDepthStencilFormat = true;
	}

	// The memory heap (VulkanHeap) chooses its memory types from these.
	vkGetPhysicalDeviceMemoryProperties(physical_devices_[physical_device_], &memory_properties_);
	DEBUG_LOG(Log::G3D, "Memory Types (%d):", memory_properties_.memoryTypeCount);
	for (int i = 0; i < (int)memory_properties_.memoryTypeCount; i++) {
		// Don't bother printing dummy memory types.
		if (!memory_properties_.memoryTypes[i].propertyFlags)
			continue;
		DEBUG_LOG(Log::G3D, "  %d: Heap %d; Flags: %s%s%s%s  ", i, memory_properties_.memoryTypes[i].heapIndex,
			(memory_properties_.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ? "DEVICE_LOCAL " : "",
			(memory_properties_.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) ? "HOST_VISIBLE " : "",
			(memory_properties_.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ? "HOST_CACHED " : "",
			(memory_properties_.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) ? "HOST_COHERENT " : "");
	}

	GetDeviceExtensionList(&device_extension_properties_);

	device_extensions_enabled_.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);

	// A host application (e.g. a libretro frontend) may require extra device extensions on top of what we'd
	// normally ask for.
	for (const char *extraExtension : extraDeviceExtensions) {
		EnableDeviceExtension(extraExtension, 0);
	}

	if (!init_error_.empty() || physical_device_ < 0) {
		ERROR_LOG(Log::G3D, "Vulkan init failed: %s", init_error_.c_str());
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	VkDeviceQueueCreateInfo queue_info{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
	float queue_priorities[1] = { 1.0f };
	queue_info.queueCount = 1;
	queue_info.pQueuePriorities = queue_priorities;
	bool found = false;
	for (int i = 0; i < (int)queue_count; i++) {
		if (queueFamilyProperties_[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
			queue_info.queueFamilyIndex = i;
			found = true;
			break;
		}
	}
	_dbg_assert_(found);

	// TODO: A lot of these are on by default in later Vulkan versions, should check for that, technically.
	extensionsLookup_.KHR_maintenance1 = EnableDeviceExtension(VK_KHR_MAINTENANCE1_EXTENSION_NAME, VK_API_VERSION_1_1);
	extensionsLookup_.KHR_maintenance2 = EnableDeviceExtension(VK_KHR_MAINTENANCE2_EXTENSION_NAME, VK_API_VERSION_1_1);
	extensionsLookup_.KHR_maintenance3 = EnableDeviceExtension(VK_KHR_MAINTENANCE3_EXTENSION_NAME, VK_API_VERSION_1_1);
	extensionsLookup_.KHR_maintenance4 = EnableDeviceExtension("VK_KHR_maintenance4", VK_API_VERSION_1_3);
	extensionsLookup_.KHR_multiview = EnableDeviceExtension(VK_KHR_MULTIVIEW_EXTENSION_NAME, VK_API_VERSION_1_1);

	extensionsLookup_.EXT_scalar_block_layout = EnableDeviceExtension(VK_EXT_SCALAR_BLOCK_LAYOUT_EXTENSION_NAME, VK_API_VERSION_1_2);

	if (EnableDeviceExtension(VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME, VK_API_VERSION_1_1)) {
		extensionsLookup_.KHR_get_memory_requirements2 = true;
		extensionsLookup_.KHR_dedicated_allocation = EnableDeviceExtension(VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME, VK_API_VERSION_1_1);
	}
	if (EnableDeviceExtension(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME, VK_API_VERSION_1_2)) {
		extensionsLookup_.KHR_create_renderpass2 = true;
		extensionsLookup_.KHR_depth_stencil_resolve = EnableDeviceExtension(VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME, VK_API_VERSION_1_2);
	}

	extensionsLookup_.EXT_shader_stencil_export = EnableDeviceExtension(VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME, 0);
	extensionsLookup_.EXT_fragment_shader_interlock = EnableDeviceExtension(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME, 0);
	extensionsLookup_.ARM_rasterization_order_attachment_access = EnableDeviceExtension(VK_ARM_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME, 0);

	extensionsLookup_.EXT_provoking_vertex = EnableDeviceExtension(VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME, 0);

	// Optional features
	if (extensionsLookup_.KHR_get_physical_device_properties2 && vkGetPhysicalDeviceFeatures2) {
		VkPhysicalDeviceFeatures2 features2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2_KHR };
		// Add to chain even if not supported, GetPhysicalDeviceFeatures is supposed to ignore unknown structs.
		VkPhysicalDeviceMultiviewFeatures multiViewFeatures{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES };
		VkPhysicalDeviceProvokingVertexFeaturesEXT provokingVertexFeatures{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT };
		VkPhysicalDeviceScalarBlockLayoutFeatures scalarBlockLayoutFeatures = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES};

		ChainStruct(features2, &multiViewFeatures);
		if (extensionsLookup_.EXT_provoking_vertex) {
			ChainStruct(features2, &provokingVertexFeatures);
		}
		if (extensionsLookup_.EXT_scalar_block_layout) {
			ChainStruct(features2, &scalarBlockLayoutFeatures);
		}
		vkGetPhysicalDeviceFeatures2(physical_devices_[physical_device_], &features2);
		deviceFeatures_.available.standard = features2.features;
		deviceFeatures_.available.multiview = multiViewFeatures;
		if (extensionsLookup_.EXT_scalar_block_layout) {
			deviceFeatures_.available.scalarBlockLayout = scalarBlockLayoutFeatures;
		}
		if (extensionsLookup_.EXT_provoking_vertex) {
			deviceFeatures_.available.provokingVertex = provokingVertexFeatures;
		}
	} else {
		vkGetPhysicalDeviceFeatures(physical_devices_[physical_device_], &deviceFeatures_.available.standard);
		deviceFeatures_.available.multiview = {};
	}

	deviceFeatures_.enabled = {};
	// Enable a few safe ones if they are available.
	deviceFeatures_.enabled.standard.dualSrcBlend = deviceFeatures_.available.standard.dualSrcBlend;
	deviceFeatures_.enabled.standard.logicOp = deviceFeatures_.available.standard.logicOp;
	deviceFeatures_.enabled.standard.depthClamp = deviceFeatures_.available.standard.depthClamp;
	deviceFeatures_.enabled.standard.depthBounds = deviceFeatures_.available.standard.depthBounds;
	deviceFeatures_.enabled.standard.samplerAnisotropy = deviceFeatures_.available.standard.samplerAnisotropy;
	deviceFeatures_.enabled.standard.shaderClipDistance = deviceFeatures_.available.standard.shaderClipDistance;
	deviceFeatures_.enabled.standard.shaderCullDistance = deviceFeatures_.available.standard.shaderCullDistance;
	deviceFeatures_.enabled.standard.sampleRateShading = deviceFeatures_.available.standard.sampleRateShading;

	// A host application (e.g. a libretro frontend) may require some additional features to be enabled.
	if (extraRequiredFeatures) {
		VkBool32 *enabled = (VkBool32 *)&deviceFeatures_.enabled.standard;
		const VkBool32 *required = (const VkBool32 *)extraRequiredFeatures;
		for (size_t i = 0; i < sizeof(VkPhysicalDeviceFeatures) / sizeof(VkBool32); i++) {
			if (required[i]) {
				enabled[i] = VK_TRUE;
			}
		}
	}

#ifdef _DEBUG
	// For debugging! Although, it might hide problems, so turning it off. Can be useful to rule out classes of issues.
	// deviceFeatures_.enabled.standard.robustBufferAccess = deviceFeatures_.available.standard.robustBufferAccess;
#endif

	deviceFeatures_.enabled.multiview = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES };
	if (extensionsLookup_.KHR_multiview) {
		deviceFeatures_.enabled.multiview.multiview = deviceFeatures_.available.multiview.multiview;
	}
	// Strangely, on Intel, it reports these as available even though the extension isn't in the list.
	deviceFeatures_.enabled.provokingVertex = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT };
	if (extensionsLookup_.EXT_provoking_vertex) {
		deviceFeatures_.enabled.provokingVertex.provokingVertexLast = true;
	}

	deviceFeatures_.enabled.scalarBlockLayout = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES};
	if (extensionsLookup_.EXT_scalar_block_layout) {
		deviceFeatures_.enabled.scalarBlockLayout.scalarBlockLayout = deviceFeatures_.available.scalarBlockLayout.scalarBlockLayout;
	}

	// deviceFeatures_.enabled.multiview.multiviewGeometryShader = deviceFeatures_.available.multiview.multiviewGeometryShader;

	VkPhysicalDeviceFeatures2 features2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };

	VkDeviceCreateInfo device_info{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
	device_info.queueCreateInfoCount = 1;
	device_info.pQueueCreateInfos = &queue_info;
	device_info.enabledLayerCount = 0;
	device_info.ppEnabledLayerNames = nullptr;
	device_info.enabledExtensionCount = (uint32_t)device_extensions_enabled_.size();
	device_info.ppEnabledExtensionNames = device_info.enabledExtensionCount ? device_extensions_enabled_.data() : nullptr;

	if (extensionsLookup_.KHR_get_physical_device_properties2) {
		device_info.pNext = &features2;
		features2.features = deviceFeatures_.enabled.standard;
		ChainStruct(features2, &deviceFeatures_.enabled.multiview);
		if (extensionsLookup_.EXT_provoking_vertex) {
			ChainStruct(features2, &deviceFeatures_.enabled.provokingVertex);
		}
		if (extensionsLookup_.EXT_scalar_block_layout) {
			ChainStruct(features2, &deviceFeatures_.enabled.scalarBlockLayout);
		}
	} else {
		device_info.pEnabledFeatures = &deviceFeatures_.enabled.standard;
	}

	VkResult res;
	if (createDevice) {
		device_ = createDevice(physical_devices_[physical_device_], createDeviceUser, &device_info);
		res = device_ ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
	} else {
		res = vkCreateDevice(physical_devices_[physical_device_], &device_info, nullptr, &device_);
	}
	if (res != VK_SUCCESS) {
		init_error_ = "Unable to create Vulkan device";
		ERROR_LOG(Log::G3D, "%s", init_error_.c_str());
		// Don't fall through - there's nothing below that makes sense without a device, and creating the
		// memory heap on a null one asserts. The caller falls back to another backend on failure.
		return res;
	}

	if (!VulkanLoadDeviceFunctions(device_, &extensionsLookup_, vulkanDeviceApiVersion_)) {
		init_error_ = "Vulkan functions of the device are missing";
		ERROR_LOG(Log::G3D, "%s", init_error_.c_str());
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	INFO_LOG(Log::G3D, "Vulkan Device created: %s", physicalDeviceProperties_[physical_device_].properties.deviceName);

	// Only the thread that records frames allocates and frees (the render thread hands readbacks to
	// it, deletes are queued), so the heap takes no locks.
	vk_heap_fns_t heapFns{};
	heapFns.allocate_memory = vkAllocateMemory;
	heapFns.free_memory = vkFreeMemory;
	heapFns.map_memory = vkMapMemory;
	heapFns.unmap_memory = vkUnmapMemory;
	heapFns.invalidate_ranges = vkInvalidateMappedMemoryRanges;
	heapFns.create_buffer = vkCreateBuffer;
	heapFns.destroy_buffer = vkDestroyBuffer;
	heapFns.create_image = vkCreateImage;
	heapFns.destroy_image = vkDestroyImage;
	heapFns.buffer_requirements = vkGetBufferMemoryRequirements;
	heapFns.image_requirements = vkGetImageMemoryRequirements;
	if (extensionsLookup_.KHR_dedicated_allocation) {
		heapFns.buffer_requirements2 = vkGetBufferMemoryRequirements2;
		heapFns.image_requirements2 = vkGetImageMemoryRequirements2;
	}
	heapFns.bind_buffer = vkBindBufferMemory;
	heapFns.bind_image = vkBindImageMemory;
	heapReady_ = vk_heap_init(&heap_, device_, &memory_properties_,
		physicalDeviceProperties_[physical_device_].properties.limits.nonCoherentAtomSize, &heapFns, 0) != 0;

	// Examine the physical device to figure out super rough performance grade.
	// Basically all we want to do is to identify low performance mobile devices
	// so we can make decisions on things like texture scaling strategy.
	auto &props = physicalDeviceProperties_[physical_device_].properties;
	switch (props.vendorID) {
	case VULKAN_VENDOR_AMD:
	case VULKAN_VENDOR_NVIDIA:
	case VULKAN_VENDOR_INTEL:
		devicePerfClass_ = PerfClass::FAST;
		break;

	case VULKAN_VENDOR_ARM:
		devicePerfClass_ = PerfClass::SLOW;
		{
			// Parse the device name as an ultra rough heuristic.
			int maliG = 0;
			if (sscanf(props.deviceName, "Mali-G%d", &maliG) == 1) {
				if (maliG >= 72) {
					devicePerfClass_ = PerfClass::FAST;
				}
			}
		}
		break;

	case VULKAN_VENDOR_QUALCOMM:
		devicePerfClass_ = PerfClass::SLOW;
#if PPSSPP_PLATFORM(ANDROID)
		// The roughest heuristic ever, this needs improvement.
		if (system_android_version() >= 30) {
			devicePerfClass_ = PerfClass::FAST;
		}
#elif PPSSPP_PLATFORM(WINDOWS)
		// All the modern Qualcomm PC laptops are fast enough to be called FAST.
		devicePerfClass_ = PerfClass::FAST;
#endif
		break;

	case VULKAN_VENDOR_IMGTEC:
	default:
		devicePerfClass_ = PerfClass::SLOW;
		break;
	}

	return res;
}

bool VulkanContext::ChooseGraphicsQueueWithoutSurface() {
	uint32_t graphicsQueueNodeIndex = UINT32_MAX;
	for (uint32_t i = 0; i < queue_count; i++) {
		if ((queueFamilyProperties_[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0) {
			graphicsQueueNodeIndex = i;
			break;
		}
	}
	if (graphicsQueueNodeIndex == UINT32_MAX) {
		ERROR_LOG(Log::G3D, "Could not find a graphics queue");
		return false;
	}
	graphics_queue_family_index_ = graphicsQueueNodeIndex;
	vkGetDeviceQueue(device_, graphics_queue_family_index_, 0, &gfx_queue_);
	return true;
}

VkFence VulkanContext::CreateFence(bool presignalled) {
	VkFence fence;
	VkFenceCreateInfo fenceInfo{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	fenceInfo.flags = presignalled ? VK_FENCE_CREATE_SIGNALED_BIT : 0;
	vkCreateFence(device_, &fenceInfo, NULL, &fence);
	return fence;
}

void VulkanContext::PerformPendingDeletes() {
	for (int i = 0; i < ARRAY_SIZE(frame_); i++) {
		frame_[i].deleteList.PerformDeletes(this, &heap_);
	}
	Delete().PerformDeletes(this, &heap_);
}

void VulkanContext::DestroyDevice() {

	INFO_LOG(Log::G3D, "VulkanContext::DestroyDevice (performing deletes)");
	PerformPendingDeletes();

	if (heapReady_) {
		vk_heap_shutdown(&heap_);
		heapReady_ = false;
	}

	if (ownsDevice_) {
		vkDestroyDevice(device_, nullptr);
	}
	device_ = nullptr;
}

bool VulkanContext::CreateShaderModule(const std::vector<uint32_t> &spirv, VkShaderModule *shaderModule) {
	VkShaderModuleCreateInfo sm{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	sm.pCode = spirv.data();
	sm.codeSize = spirv.size() * sizeof(uint32_t);
	return vkCreateShaderModule(device_, &sm, nullptr, shaderModule) == VK_SUCCESS;
}

// Compile a given string containing GLSL into SPV for use by VK
// Return value of false means an error was encountered.
// Bump when the shader bank format or specialization rules change.
static const uint32_t SPIRV_CACHE_VERSION = 3;
static const uint32_t SPIRV_CACHE_MAGIC = 0x43565053;  // "SPVC"
static const uint32_t SPIRV_MAGIC = 0x07230203;

struct SPIRVCacheHeader {
	uint32_t magic;
	uint32_t version;
	uint32_t count;
};

struct SPIRVCacheEntryHeader {
	uint32_t keyHash;
	uint32_t keyLength;
	uint32_t numWords;
	uint32_t checksum;
};

SPIRVCache g_spirvCache;

SPIRVCache::SPIRVCache() {
	retro_atomic_ptr_init(&table_, (void *)new Table());
}

SPIRVCache::~SPIRVCache() {
	pending_.Drain([](PendingEntry &&p) {
		delete p.entry;
	});
	FreeTable((Table *)retro_atomic_exchange_ptr(&table_, nullptr));
}

void SPIRVCache::FreeTable(Table *table) {
	if (!table) {
		return;
	}
	for (auto &iter : *table) {
		delete iter.second;
	}
	delete table;
}

const SPIRVCache::Table *SPIRVCache::Current() const {
	return (const Table *)retro_atomic_load_acquire_ptr(const_cast<retro_atomic_ptr_t *>(&table_));
}

void SPIRVCache::Publish(Table *table, std::vector<Entry *> &retired) {
	Table *old = (Table *)retro_atomic_exchange_ptr(&table_, (void *)table);
	gate_.Drain();
	for (Entry *entry : retired) {
		delete entry;
	}
	delete old;
}

void SPIRVCache::Merge() {
	if (pending_.Empty()) {
		return;
	}
	Table *table = new Table(*Current());
	std::vector<Entry *> retired;
	pending_.Drain([&](PendingEntry &&p) {
		Entry *&slot = (*table)[p.key];
		if (slot) {
			retired.push_back(slot);
		}
		slot = p.entry;
	});
	Publish(table, retired);
}

SPIRVCache::Key SPIRVCache::MakeKey(VkShaderStageFlagBits stage, GLSLVariant variant, const char *source) {
	const size_t length = strlen(source);
	const uint32_t seed = (SPIRV_CACHE_VERSION << 16) | ((uint32_t)stage << 4) | (uint32_t)variant;
	return Key{ xxh32(source, length, seed), (uint32_t)length };
}

bool SPIRVCache::Lookup(VkShaderStageFlagBits stage, GLSLVariant variant, const char *source, std::vector<uint32_t> *spirv) {
	const Key key = MakeKey(stage, variant, source);
	bool found = false;
	gate_.Enter();
	const Table *table = Current();
	auto iter = table->find(key);
	if (iter != table->end()) {
		retro_atomic_store_relaxed_int(&iter->second->used, 1);
		*spirv = iter->second->spirv;
		found = true;
	}
	gate_.Exit();
	return found;
}

void SPIRVCache::Insert(VkShaderStageFlagBits stage, GLSLVariant variant, const char *source, const std::vector<uint32_t> &spirv) {
	Entry *entry = new Entry();
	entry->spirv = spirv;
	retro_atomic_store_relaxed_int(&entry->used, 1);
	pending_.Push(PendingEntry{ MakeKey(stage, variant, source), entry });
}

void SPIRVCache::Clear() {
	pending_.Drain([](PendingEntry &&p) {
		delete p.entry;
	});
	std::vector<Entry *> retired;
	for (auto &iter : *Current()) {
		retired.push_back(iter.second);
	}
	Publish(new Table(), retired);
}

bool SPIRVCache::Read(FILE *f) {
	Clear();
	Table *table = new Table();
	const bool ok = ReadTable(f, table);
	std::vector<Entry *> retired;
	Publish(table, retired);
	return ok;
}

// A bad entry is dropped rather than failing the whole read: it's only a cache, and the shader
// gets compiled again. A truncated file keeps what came before the damage.
bool SPIRVCache::ReadTable(FILE *f, Table *table) {
	SPIRVCacheHeader header{};
	if (fread(&header, sizeof(header), 1, f) != 1 || header.magic != SPIRV_CACHE_MAGIC) {
		return false;
	}
	if (header.version != SPIRV_CACHE_VERSION) {
		INFO_LOG(Log::G3D, "SPIR-V cache version %d, expected %d - starting over", header.version, SPIRV_CACHE_VERSION);
		return false;
	}
	for (uint32_t i = 0; i < header.count; i++) {
		SPIRVCacheEntryHeader entryHeader{};
		if (fread(&entryHeader, sizeof(entryHeader), 1, f) != 1 || entryHeader.numWords == 0 || entryHeader.numWords > 1024 * 1024) {
			WARN_LOG(Log::G3D, "SPIR-V cache truncated or damaged after %d entries", i);
			return false;
		}
		std::vector<uint32_t> spirv(entryHeader.numWords);
		if (fread(spirv.data(), sizeof(uint32_t), spirv.size(), f) != spirv.size()) {
			WARN_LOG(Log::G3D, "SPIR-V cache truncated after %d entries", i);
			return false;
		}
		if (spirv[0] != SPIRV_MAGIC || (uint32_t)xxh3_64(spirv.data(), spirv.size() * sizeof(uint32_t), 0) != entryHeader.checksum) {
			WARN_LOG(Log::G3D, "Bad entry in SPIR-V cache, skipping");
			continue;
		}
		Entry *&slot = (*table)[Key{ entryHeader.keyHash, entryHeader.keyLength }];
		if (!slot) {
			slot = new Entry();
		}
		slot->spirv = std::move(spirv);
	}
	return true;
}

bool SPIRVCache::Write(FILE *f, bool onlyUsed) {
	Merge();
	const Table *table = Current();
	SPIRVCacheHeader header{ SPIRV_CACHE_MAGIC, SPIRV_CACHE_VERSION, 0 };
	for (const auto &[key, entry] : *table) {
		if (retro_atomic_load_relaxed_int(&entry->used) || !onlyUsed) {
			header.count++;
		}
	}
	bool ok = fwrite(&header, sizeof(header), 1, f) == 1;
	uint32_t written = 0;
	for (const auto &[key, entry] : *table) {
		if (!ok || written == header.count) {
			break;
		}
		if (!retro_atomic_load_relaxed_int(&entry->used) && onlyUsed) {
			continue;
		}
		SPIRVCacheEntryHeader entryHeader{};
		entryHeader.keyHash = key.hash;
		entryHeader.keyLength = key.length;
		entryHeader.numWords = (uint32_t)entry->spirv.size();
		entryHeader.checksum = (uint32_t)xxh3_64(entry->spirv.data(), entry->spirv.size() * sizeof(uint32_t), 0);
		ok = fwrite(&entryHeader, sizeof(entryHeader), 1, f) == 1 &&
			fwrite(entry->spirv.data(), sizeof(uint32_t), entry->spirv.size(), f) == entry->spirv.size();
		written++;
	}
	if (ok) {
		}
	return ok;
}

bool LookupBuiltinVulkanShader(VkShaderStageFlagBits stage, const char *source, std::vector<uint32_t> &spirv) {
	builtin_shader_match_t match;
	if (!builtin_shader_find(stage, source, &match))
		return false;
	spirv.resize(match.words + 1);
	if (!builtin_shader_read(&match, spirv.data()))
		return false;
	spirv.resize(match.words);
	return true;
}

bool GLSLtoSPV(const VkShaderStageFlagBits shader_type, const char *sourceCode, GLSLVariant variant,
			   std::vector<unsigned int> &spirv, std::string *errorMessage, SPIRVCache *cache) {
	errorMessage->clear();
	if (variant == GLSLVariant::VULKAN && LookupBuiltinVulkanShader(shader_type, sourceCode, spirv)) {
		return true;
	}
	if (cache && cache->Lookup(shader_type, variant, sourceCode, &spirv)) {
		return true;
	}

	*errorMessage = "Shader is not in the precompiled Vulkan bank. Custom texture shaders require an offline .spv sidecar.";
	return false;
}

// NOTE: Every vector in the class has to be listed both here and in PerformDeletes. If one is missing
// from Take, the objects in it linger on the global list until device teardown instead of being deleted
// a few frames later; if one is missing from PerformDeletes, they leak outright. Both are bugs.
void VulkanDeleteList::Collect() {
	pending_.Drain([this](Item &&item) {
		switch (item.kind) {
		case Kind::CMD_POOL: cmdPools_.push_back(FromBits<VkCommandPool>(item.handle)); break;
		case Kind::DESC_POOL: descPools_.push_back(FromBits<VkDescriptorPool>(item.handle)); break;
		case Kind::SHADER_MODULE: modules_.push_back(FromBits<VkShaderModule>(item.handle)); break;
		case Kind::BUFFER: buffers_.push_back(FromBits<VkBuffer>(item.handle)); break;
		case Kind::BUFFER_VIEW: bufferViews_.push_back(FromBits<VkBufferView>(item.handle)); break;
		case Kind::IMAGE_VIEW: imageViews_.push_back(FromBits<VkImageView>(item.handle)); break;
		case Kind::DEVICE_MEMORY: deviceMemory_.push_back(FromBits<VkDeviceMemory>(item.handle)); break;
		case Kind::SAMPLER: samplers_.push_back(FromBits<VkSampler>(item.handle)); break;
		case Kind::PIPELINE: pipelines_.push_back(FromBits<VkPipeline>(item.handle)); break;
		case Kind::PIPELINE_CACHE: pipelineCaches_.push_back(FromBits<VkPipelineCache>(item.handle)); break;
		case Kind::RENDER_PASS: renderPasses_.push_back(FromBits<VkRenderPass>(item.handle)); break;
		case Kind::FRAMEBUFFER: framebuffers_.push_back(FromBits<VkFramebuffer>(item.handle)); break;
		case Kind::PIPELINE_LAYOUT: pipelineLayouts_.push_back(FromBits<VkPipelineLayout>(item.handle)); break;
		case Kind::DESC_SET_LAYOUT: descSetLayouts_.push_back(FromBits<VkDescriptorSetLayout>(item.handle)); break;
		case Kind::QUERY_POOL: queryPools_.push_back(FromBits<VkQueryPool>(item.handle)); break;
		case Kind::BUFFER_ALLOC: buffersWithAllocs_.push_back(BufferWithAlloc{ FromBits<VkBuffer>(item.handle), item.alloc }); break;
		case Kind::IMAGE_ALLOC: imagesWithAllocs_.push_back(ImageWithAlloc{ FromBits<VkImage>(item.handle), item.alloc }); break;
		case Kind::CALLBACK_FN: callbacks_.push_back(std::move(item.callback)); break;
		}
	});
}

void VulkanDeleteList::Take(VulkanDeleteList &del) {
	del.Collect();
	_dbg_assert_(cmdPools_.empty());
	_dbg_assert_(descPools_.empty());
	_dbg_assert_(modules_.empty());
	_dbg_assert_(buffers_.empty());
	_dbg_assert_(bufferViews_.empty());
	_dbg_assert_(buffersWithAllocs_.empty());
	_dbg_assert_(imageViews_.empty());
	_dbg_assert_(imagesWithAllocs_.empty());
	_dbg_assert_(deviceMemory_.empty());
	_dbg_assert_(samplers_.empty());
	_dbg_assert_(pipelines_.empty());
	_dbg_assert_(pipelineCaches_.empty());
	_dbg_assert_(renderPasses_.empty());
	_dbg_assert_(framebuffers_.empty());
	_dbg_assert_(pipelineLayouts_.empty());
	_dbg_assert_(descSetLayouts_.empty());
	_dbg_assert_(queryPools_.empty());
	_dbg_assert_(callbacks_.empty());
	cmdPools_ = std::move(del.cmdPools_);
	descPools_ = std::move(del.descPools_);
	modules_ = std::move(del.modules_);
	buffers_ = std::move(del.buffers_);
	buffersWithAllocs_ = std::move(del.buffersWithAllocs_);
	bufferViews_ = std::move(del.bufferViews_);
	imageViews_ = std::move(del.imageViews_);
	imagesWithAllocs_ = std::move(del.imagesWithAllocs_);
	deviceMemory_ = std::move(del.deviceMemory_);
	samplers_ = std::move(del.samplers_);
	pipelines_ = std::move(del.pipelines_);
	pipelineCaches_ = std::move(del.pipelineCaches_);
	renderPasses_ = std::move(del.renderPasses_);
	framebuffers_ = std::move(del.framebuffers_);
	pipelineLayouts_ = std::move(del.pipelineLayouts_);
	descSetLayouts_ = std::move(del.descSetLayouts_);
	queryPools_ = std::move(del.queryPools_);
	callbacks_ = std::move(del.callbacks_);
	del.cmdPools_.clear();
	del.descPools_.clear();
	del.modules_.clear();
	del.buffers_.clear();
	del.buffersWithAllocs_.clear();
	del.bufferViews_.clear();
	del.imageViews_.clear();
	del.imagesWithAllocs_.clear();
	del.deviceMemory_.clear();
	del.samplers_.clear();
	del.pipelines_.clear();
	del.pipelineCaches_.clear();
	del.renderPasses_.clear();
	del.framebuffers_.clear();
	del.pipelineLayouts_.clear();
	del.descSetLayouts_.clear();
	del.queryPools_.clear();
	del.callbacks_.clear();
}

void VulkanDeleteList::PerformDeletes(VulkanContext *vulkan, vk_heap_t *heap) {
	// Drain into a local list before destroying anything - a callback is allowed to queue more deletes
	// (~VKFramebuffer does, via ~VKRFramebuffer), and we mustn't append to a vector we're iterating.
	// Anything queued back onto this list gets picked up by the next lap, so keep going until a lap
	// comes up empty. In the normal per-frame case that's a single extra lap, since callbacks queue
	// onto the global list rather than the frame's own list - the loop matters for
	// VulkanContext::PerformPendingDeletes(), which drains the global list itself just before the
	// device goes away, with no later pass to catch the stragglers.
	int deleteCount = 0;
	for (;;) {
		VulkanDeleteList taken;
		taken.Take(*this);
		int count = taken.PerformDeletesInternal(vulkan, heap);
		if (!count) {
			break;
		}
		deleteCount += count;
	}
	deleteCount_ = deleteCount;
}

// See the note on Take() - every vector in the class must be handled here too, or it leaks.
int VulkanDeleteList::PerformDeletesInternal(VulkanContext *vulkan, vk_heap_t *heap) {
	int deleteCount = 0;

	for (auto &callback : callbacks_) {
		callback(vulkan);
		deleteCount++;
	}
	callbacks_.clear();

	VkDevice device = vulkan->GetDevice();
	for (auto &cmdPool : cmdPools_) {
		vkDestroyCommandPool(device, cmdPool, nullptr);
		deleteCount++;
	}
	cmdPools_.clear();
	for (auto &descPool : descPools_) {
		vkDestroyDescriptorPool(device, descPool, nullptr);
		deleteCount++;
	}
	descPools_.clear();
	for (auto &module : modules_) {
		vkDestroyShaderModule(device, module, nullptr);
		deleteCount++;
	}
	modules_.clear();
	for (auto &buf : buffers_) {
		vkDestroyBuffer(device, buf, nullptr);
		deleteCount++;
	}
	buffers_.clear();
	for (auto &buf : buffersWithAllocs_) {
		vk_heap_destroy_buffer(heap, buf.buffer, &buf.alloc);
		deleteCount++;
	}
	buffersWithAllocs_.clear();
	for (auto &bufView : bufferViews_) {
		vkDestroyBufferView(device, bufView, nullptr);
		deleteCount++;
	}
	bufferViews_.clear();
	for (auto &imageWithAlloc : imagesWithAllocs_) {
		vk_heap_destroy_image(heap, imageWithAlloc.image, &imageWithAlloc.alloc);
		deleteCount++;
	}
	imagesWithAllocs_.clear();
	for (auto &imageView : imageViews_) {
		vkDestroyImageView(device, imageView, nullptr);
		deleteCount++;
	}
	imageViews_.clear();
	for (auto &mem : deviceMemory_) {
		vkFreeMemory(device, mem, nullptr);
		deleteCount++;
	}
	deviceMemory_.clear();
	for (auto &sampler : samplers_) {
		vkDestroySampler(device, sampler, nullptr);
		deleteCount++;
	}
	samplers_.clear();
	for (auto &pipeline : pipelines_) {
		vkDestroyPipeline(device, pipeline, nullptr);
		deleteCount++;
	}
	pipelines_.clear();
	for (auto &pcache : pipelineCaches_) {
		vkDestroyPipelineCache(device, pcache, nullptr);
		deleteCount++;
	}
	pipelineCaches_.clear();
	for (auto &renderPass : renderPasses_) {
		vkDestroyRenderPass(device, renderPass, nullptr);
		deleteCount++;
	}
	renderPasses_.clear();
	for (auto &framebuffer : framebuffers_) {
		vkDestroyFramebuffer(device, framebuffer, nullptr);
		deleteCount++;
	}
	framebuffers_.clear();
	for (auto &pipeLayout : pipelineLayouts_) {
		vkDestroyPipelineLayout(device, pipeLayout, nullptr);
		deleteCount++;
	}
	pipelineLayouts_.clear();
	for (auto &descSetLayout : descSetLayouts_) {
		vkDestroyDescriptorSetLayout(device, descSetLayout, nullptr);
		deleteCount++;
	}
	descSetLayouts_.clear();
	for (auto &queryPool : queryPools_) {
		vkDestroyQueryPool(device, queryPool, nullptr);
		deleteCount++;
	}
	queryPools_.clear();
	return deleteCount;
}

bool IsHashMaliDriverVersion(const VkPhysicalDeviceProperties &props) {
	// ARM used to put a hash in place of the driver version.
	// Now they only use major versions. We'll just make a bad heuristic.
	uint32_t major = VK_VERSION_MAJOR(props.driverVersion);
	uint32_t branch = VK_VERSION_PATCH(props.driverVersion);
	if (branch > 0)
		return true;
	if (branch > 100 || major > 100)
		return true;
	// Can (in theory) have false negatives!
	return false;
}

std::string FormatAPIVersion(u32 version) {
	return StringFromFormat("%d.%d.%d", VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version), VK_API_VERSION_PATCH(version));
}

// Mainly just the formats seen on gpuinfo.org for swapchains, as this function is only used for listing
// those in the UI. Also depth buffers that we used in one place.
// Might add more in the future if we find more uses for this.
const char *VulkanFormatToString(VkFormat format) {
	switch (format) {
	case VK_FORMAT_A1R5G5B5_UNORM_PACK16: return "A1R5G5B5_UNORM_PACK16";
	case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return "A2B10G10R10_UNORM_PACK32";
	case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return "A2R10G10B10_UNORM_PACK32";
	case VK_FORMAT_A8B8G8R8_SNORM_PACK32: return "A8B8G8R8_SNORM_PACK32";
	case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return "A8B8G8R8_SRGB_PACK32";
	case VK_FORMAT_A8B8G8R8_UNORM_PACK32: return "A8B8G8R8_UNORM_PACK32";
	case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return "B10G11R11_UFLOAT_PACK32";
	case VK_FORMAT_B4G4R4A4_UNORM_PACK16: return "B4G4R4A4_UNORM_PACK16";
	case VK_FORMAT_B5G5R5A1_UNORM_PACK16: return "B5G5R5A1_UNORM_PACK16";
	case VK_FORMAT_B5G6R5_UNORM_PACK16: return "B5G6R5_UNORM_PACK16";
	case VK_FORMAT_B8G8R8A8_SNORM: return "B8G8R8A8_SNORM";
	case VK_FORMAT_B8G8R8A8_SRGB: return "B8G8R8A8_SRGB";
	case VK_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
	case VK_FORMAT_R16G16B16A16_SFLOAT: return "R16G16B16A16_SFLOAT";
	case VK_FORMAT_R16G16B16A16_SNORM: return "R16G16B16A16_SNORM";
	case VK_FORMAT_R16G16B16A16_UNORM: return "R16G16B16A16_UNORM";
	case VK_FORMAT_R4G4B4A4_UNORM_PACK16: return "R4G4B4A4_UNORM_PACK16";
	case VK_FORMAT_R5G5B5A1_UNORM_PACK16: return "R5G5B5A1_UNORM_PACK16";
	case VK_FORMAT_R5G6B5_UNORM_PACK16: return "R5G6B5_UNORM_PACK16";
	case VK_FORMAT_R8G8B8A8_SNORM: return "R8G8B8A8_SNORM";
	case VK_FORMAT_R8G8B8A8_SRGB: return "R8G8B8A8_SRGB";
	case VK_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";

	case VK_FORMAT_D24_UNORM_S8_UINT: return "D24S8";
	case VK_FORMAT_D16_UNORM: return "D16";
	case VK_FORMAT_D16_UNORM_S8_UINT: return "D16S8";
	case VK_FORMAT_D32_SFLOAT: return "D32f";
	case VK_FORMAT_D32_SFLOAT_S8_UINT: return "D32fS8";
	case VK_FORMAT_S8_UINT: return "S8";
	case VK_FORMAT_UNDEFINED: return "UNDEFINED (BAD!)";

	default: return "(format not added to string list)";
	}
}
