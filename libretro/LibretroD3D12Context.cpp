#include "Common/Log.h"
#include "Core/Config.h"
#include "Core/Config.h"
#include "GPU/GPUC.h"
#include "GPU/GPUCommon.h"
#include "libretro/LibretroD3D12Context.h"
#include "Common/GPU/D3D12/psp_d3d12.h"
#include "GPU/Common/temporal_upscaler.h"

#ifdef HAVE_DEKO3D
#include "Common/GPU/Deko3D/psp_deko3d_library.h"
#define PSP_HW_INTERFACE_TYPE RETRO_HW_RENDER_INTERFACE_DEKO3D
#define PSP_HW_INTERFACE_VERSION RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION
#else
#include <libretro_d3d12.h>
#define PSP_HW_INTERFACE_TYPE RETRO_HW_RENDER_INTERFACE_D3D12
#define PSP_HW_INTERFACE_VERSION RETRO_HW_RENDER_INTERFACE_D3D12_VERSION

/* Alive until retro_deinit, as the frontend keeps the pointer. */
static const struct retro_hw_render_context_negotiation_interface_d3d12 d3d12_negotiation = {
   RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12,
   RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12_VERSION,
   RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2,
};
#endif

bool LibretroD3D12Context::InitAPI(void *wnd, std::string *deviceName, std::string *error_message) {
#ifdef HAVE_DEKO3D
   /* The library is the frontend's: one built without it is not asked. */
   if (!pdk3d_library_there() || !LibretroHWRenderContext::InitHW(false)) {
      return false;
   }
#else
   retro_hw_render_context_negotiation_interface probe;
   const retro_hw_render_upscaler_interface *upscaler = nullptr;
   if (!LibretroHWRenderContext::InitHW(false)) {
      return false;
   }
   /* Asked for beside SET_HW_RENDER: a frontend then knows this core feeds its
    * temporal upscaler; the interface itself is asked for once the context is up. */
   Libretro::environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void *)&upscaler);
   /* Ask for version 2 (the frame handed over with its fence); a frontend
    * that does not know the type answers 0 and hands out version 1. */
   probe.interface_type    = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12;
   probe.interface_version = 0;
   if (Libretro::environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &probe)
         && probe.interface_version >= 1) {
      Libretro::environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, (void *)&d3d12_negotiation);
   }
#endif
   g_Config.iGPUBackend = GPU_BACKEND_DIRECT3D12;
   return true;
}

/* The interface is fetched at every context reset: a frontend that rebuilt
 * its driver hands out another device, queue or version. */
void LibretroD3D12Context::CreateDrawContext() {
   const PD3D12_INTERFACE *iface = nullptr;
   if (!Libretro::environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void **)&iface) || !iface) {
      ERROR_LOG(Log::G3D, "Failed to get HW rendering interface!\n");
      return;
   }
   if (iface->interface_type != PSP_HW_INTERFACE_TYPE || iface->interface_version < PSP_HW_INTERFACE_VERSION) {
      ERROR_LOG(Log::G3D, "HW render interface is not " PD3D12_NAME " (type %d, version %u)!\n", (int)iface->interface_type, iface->interface_version);
      return;
   }
   draw_ = T3DCreateD3D12Context(iface);
   framesShown_ = 0;
}

void LibretroD3D12Context::ContextReset() {
   const retro_hw_render_upscaler_interface *upscaler = nullptr;
   INFO_LOG(Log::G3D, "Context reset");
   if (gpu && lostGpu_ != gpu) {
      gpu_device_lost();
      lostGpu_ = gpu;
   }
   /* Nothing made on the device of before is kept. */
   if (draw_) {
      DestroyDrawContext();
   }
   if (!Libretro::environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void *)&upscaler)
         || !upscaler || upscaler->interface_version != RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION) {
      upscaler = nullptr;
   }
   tu_set_interface(upscaler);
   CreateDrawContext();
   if (!draw_ || !draw_create_presets(draw_)) {
      ERROR_LOG(Log::G3D, "The " PD3D12_NAME " draw context could not be made\n");
      DestroyDrawContext();
      return;
   }
   width_  = g_CoreParameter.pixelWidth;
   height_ = g_CoreParameter.pixelHeight;
   GotBackbuffer();
   if (gpu && lostGpu_ == gpu) {
      gpu_device_restore(draw_);
   }
   lostGpu_ = nullptr;
}

void LibretroD3D12Context::ContextDestroy() {
   INFO_LOG(Log::G3D, "Context destroy");
   if (Libretro::runsBehind)
      INFO_LOG(Log::G3D, PD3D12_NAME ": %lu runs began no frame, the queue being behind", Libretro::runsBehind);
   Libretro::runsBehind = 0;
   if (gpu && lostGpu_ != gpu) {
      gpu_device_lost();
      lostGpu_ = gpu;
   }
   /* The frontend is done with the device: everything made on it goes now. */
   DestroyDrawContext();
   /* The upscaler's interface goes with the context. */
   tu_set_interface(nullptr);
}

/* The frames change size in place: the textures of the old size are let go
 * once the frontend is done with them, and its driver stays as it is. */
void LibretroD3D12Context::SetOutputSize(int width, int height) {
   if (draw_ && (width != width_ || height != height_)) {
      width_  = width;
      height_ = height;
      draw_handle_event(draw_, DRAW_EVENT_RESIZED, width, height, NULL, NULL);
   }
}

void LibretroD3D12Context::FrameBegin() {
   int w = g_CoreParameter.pixelWidth;
   int h = g_CoreParameter.pixelHeight;
   if (draw_ && (w != width_ || h != height_)) {
      width_  = w;
      height_ = h;
      draw_handle_event(draw_, DRAW_EVENT_RESIZED, w, h, NULL, NULL);
   }
}

void LibretroD3D12Context::SwapBuffers() {
   unsigned frames = framesShown_;
   if (draw_) {
      pd3d12_t *device = (pd3d12_t *)(uintptr_t)draw_native(draw_, DRAW_NATIVE_DEVICE_EX);
      frames = pd3d12_stats(device)->frames;
   }
   if (frames == framesShown_) {
      /* No frame was handed over: the frontend shows the last one again. */
      video_cb(nullptr, g_CoreParameter.pixelWidth, g_CoreParameter.pixelHeight, 0);
      return;
   }
   framesShown_ = frames;
   LibretroHWRenderContext::SwapBuffers();
}
