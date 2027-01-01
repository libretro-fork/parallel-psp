#include <cstdlib>

#include "Common/GPU/Vulkan/VulkanLoader.h"
#include "Common/GPU/Vulkan/VulkanContext.h"
#include "Common/GPU/Vulkan/VulkanRenderManager.h"
#include "Common/Log.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "GPU/GPUCommon.h"
#include "GPU/Common/temporal_upscaler.h"

#include "libretro/LibretroVulkanContext.h"
#include "libretro/LibretroVulkanPresentation.h"
#include <libretro_vulkan.h>


static VulkanContext *vk;
static lrvk_presentation_t *presentation;

// Fetched in ContextReset(), consumed when CreateDrawContext() makes the presentation.
static retro_hw_render_interface_vulkan *hwRenderInterface;

static void FreeContext() {
	vulkan_free(vk);
	free(vk);
	vk = nullptr;
}

LibretroVulkanContext::LibretroVulkanContext()
	: LibretroHWRenderContext(RETRO_HW_CONTEXT_VULKAN, VK_MAKE_VERSION(1, 0, 18)) {}

void LibretroVulkanContext::SwapBuffers() {
	if (presentation)
		lrvk_wait(presentation);
	LibretroHWRenderContext::SwapBuffers();
}

// extensions, features and wrapper are the frontend's.
static bool create_device_internal(retro_vulkan_context *context, VkInstance instance, VkPhysicalDevice gpu, PFN_vkGetInstanceProcAddr get_instance_proc_addr, const char **extensions, unsigned num_extensions, const VkPhysicalDeviceFeatures *features, retro_vulkan_create_device_wrapper_t wrapper, void *opaque) {
	if (!VulkanLoadGlobalFunctions(get_instance_proc_addr)) {
		ERROR_LOG(Log::G3D, "Failed to resolve Vulkan functions from libretro-provided get_instance_proc_addr");
		return false;
	}
	vk = (VulkanContext *)calloc(1, sizeof(*vk));
	if (!vk)
		return false;
	if (!vulkan_init(vk, instance) || !vulkan_create_device(vk, gpu, extensions, num_extensions, features, wrapper, opaque)) {
		FreeContext();
		return false;
	}
	// The frontend gets the device below, and is the one that destroys it.
	vk->keep_device = true;

	context->gpu = vk->gpu;
	context->device = vk->device;
	context->queue = vk->queue;
	context->queue_family_index = vk->queue_family;
	context->presentation_queue = context->queue;
	context->presentation_queue_family_index = context->queue_family_index;
	INFO_LOG(Log::G3D, "libretro create_device: gpu=%p device=%p queue=%p queue_family_index=%u",
		(void *)context->gpu, (void *)context->device, (void *)context->queue, context->queue_family_index);
	return true;
}

static bool create_device(retro_vulkan_context *context, VkInstance instance, VkPhysicalDevice gpu, VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr, const char **extensions, unsigned num_extensions, const char **layers, unsigned num_layers, const VkPhysicalDeviceFeatures *features) {
	return create_device_internal(context, instance, gpu, get_instance_proc_addr, extensions, num_extensions, features, nullptr, nullptr);
}

static bool create_device2(retro_vulkan_context *context, VkInstance instance, VkPhysicalDevice gpu, VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr, retro_vulkan_create_device_wrapper_t wrapper, void *opaque) {
	return create_device_internal(context, instance, gpu, get_instance_proc_addr, nullptr, 0, nullptr, wrapper, opaque);
}

static const VkApplicationInfo *GetApplicationInfo(void) {
	static VkApplicationInfo app_info{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
	app_info.pApplicationName = "PPSSPP";
	app_info.applicationVersion = 1;
	app_info.pEngineName = "PPSSPP";
	app_info.engineVersion = 2;
	app_info.apiVersion = VK_API_VERSION_1_0;
	return &app_info;
}

bool LibretroVulkanContext::InitAPI(void *wnd, std::string *deviceName, std::string *error_message) {
	if (!LibretroHWRenderContext::InitHW(true)) {
		return false;
	}
	// Beside SET_HW_RENDER this only tells the frontend to make the context for its
	// temporal upscaler; the interface itself is asked for once the context is up.
	const retro_hw_render_upscaler_interface *upscaler = nullptr;
	Libretro::environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void *)&upscaler);

	static const struct retro_hw_render_context_negotiation_interface_vulkan iface = {
		RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN,
		RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN_VERSION,
		GetApplicationInfo,
		create_device,
		nullptr,
		nullptr,
		create_device2,
	};
	// A frontend that predates v2 rejects any version but 1, and would then make a device of its own.
	static const struct retro_hw_render_context_negotiation_interface_vulkan iface_v1 = {
		RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN,
		1,
		GetApplicationInfo,
		create_device,
		nullptr,
	};
	retro_hw_render_context_negotiation_interface support;
	support.interface_type = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN;
	support.interface_version = 0;
	if (!Libretro::environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &support))
		support.interface_version = 0;
	Libretro::environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE,
		(void *)(support.interface_version >= 2 ? &iface : &iface_v1));

	g_Config.iGPUBackend = GPU_BACKEND_VULKAN;
	return true;
}

void LibretroVulkanContext::ContextReset() {
   retro_hw_render_interface *iface;
   Libretro::FinishHeldFrame();
   if (!Libretro::environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void **)&iface) || !iface) {
      ERROR_LOG(Log::G3D, "Failed to get HW rendering interface!\n");
      return;
   }
   if (iface->interface_version != RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION) {
      ERROR_LOG(Log::G3D, "HW render interface mismatch, expected %u, got %u!\n", RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION, iface->interface_version);
      return;
   }
   hwRenderInterface = (retro_hw_render_interface_vulkan *)iface;

   const retro_hw_render_upscaler_interface *upscaler = nullptr;
   if (!Libretro::environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void *)&upscaler) ||
      !upscaler || upscaler->interface_version != RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION) {
      upscaler = nullptr;
   }
   tu_set_interface(upscaler);

   LibretroHWRenderContext::ContextReset();
}

void LibretroVulkanContext::ContextDestroy() {
   INFO_LOG(Log::G3D, "LibretroVulkanContext::ContextDestroy()");
   Libretro::FinishHeldFrame();
   INFO_LOG(Log::G3D, "Vulkan: %lu runs kept their frame open for a pipeline that was being made", Libretro::framesHeld);
   Libretro::framesHeld = 0;
   if (vk) {
      vulkan_wait_idle(vk);
      LibretroHWRenderContext::ContextDestroy();
   }
   // The interface goes with the context.
   tu_set_interface(nullptr);
}

void LibretroVulkanContext::SetOutputSize(int width, int height) {
   if (presentation)
      lrvk_resize(presentation, (uint32_t)width, (uint32_t)height);
}

void LibretroVulkanContext::CreateDrawContext() {
   int w = g_Config.iInternalResolution * NATIVEWIDTH;
   int h = g_Config.iInternalResolution * NATIVEHEIGHT;
   if (g_Config.bDisplayCropTo16x9) {
      h -= g_Config.iInternalResolution * 2;
   }

   presentation = (lrvk_presentation_t *)calloc(1, sizeof(*presentation));
   if (!presentation || !lrvk_init(presentation, vk, hwRenderInterface, VK_FORMAT_B8G8R8A8_UNORM, VkExtent2D{ (uint32_t)w, (uint32_t)h })) {
      ERROR_LOG(Log::G3D, "Failed to create libretro Vulkan presentation images");
      free(presentation);
      presentation = nullptr;
      return;
   }
   vk->presentation = &presentation->base;
   draw_ = T3DCreateVulkanContext(vk, g_Config.iInflightFrames != 1);
   if (draw_)
      vkr_set_frames((vk_render_manager_t *)(uintptr_t)draw_native(draw_, DRAW_NATIVE_RENDER_MANAGER), g_Config.iInflightFrames);
}

void LibretroVulkanContext::ShutdownAPI() {
   if (!vk) {
      return;
   }

   if (draw_)
      draw_handle_event(draw_, DRAW_EVENT_LOST_BACKBUFFER, vulkan_backbuffer_width(vk), vulkan_backbuffer_height(vk), NULL, NULL);

   LibretroHWRenderContext::ShutdownAPI();

   vulkan_wait_idle(vk);

   if (presentation) {
      vk->presentation = nullptr;
      lrvk_free(presentation, vk);
      free(presentation);
      presentation = nullptr;
   }
   FreeContext();
   hwRenderInterface = nullptr;

}
