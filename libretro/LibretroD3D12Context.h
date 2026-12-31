#pragma once

#include "libretro/LibretroGraphicsContext.h"

/* The frontend's Direct3D 12 device and queue (RETRO_HW_CONTEXT_D3D12), or on the
 * Nintendo Switch its deko3d device (RETRO_HW_CONTEXT_DEKO3D). The
 * frames are drawn into textures the device core (Common/GPU/D3D12/psp_d3d12.h)
 * keeps, one per sync index, and handed over through the libretro interface. */
class LibretroD3D12Context : public LibretroHWRenderContext {
public:
#ifdef HAVE_DEKO3D
   LibretroD3D12Context() : LibretroHWRenderContext(RETRO_HW_CONTEXT_DEKO3D, 1) {}
#else
   LibretroD3D12Context() : LibretroHWRenderContext(RETRO_HW_CONTEXT_D3D12, 12) {}
#endif
   bool InitAPI(void *wnd, std::string *deviceName, std::string *error_message) override;

   void SwapBuffers() override;
   void CreateDrawContext() override;
   void ContextReset() override;
   void ContextDestroy() override;
   void FrameBegin() override;
   void SetOutputSize(int width, int height) override;

   int GetGPUCore() override { return GPUCORE_DIRECTX12; }
#ifdef HAVE_DEKO3D
   const char *Ident() override { return "deko3d"; }
#else
   const char *Ident() override { return "DirectX 12"; }
#endif

private:
   /* The gpu that was told its device is lost, until it is restored. */
   struct gpu_common *lostGpu_ = nullptr;
   int width_ = 0;
   int height_ = 0;
   /* Frames the device had handed over at the last SwapBuffers. */
   unsigned framesShown_ = 0;
};
