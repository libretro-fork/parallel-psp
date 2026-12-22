#pragma once

#include "libretro/LibretroGraphicsContext.h"

/* The frontend's Direct3D 12 device and queue (RETRO_HW_CONTEXT_D3D12). The
 * frames are drawn into textures the device core (Common/GPU/D3D12/psp_d3d12.h)
 * keeps, one per sync index, and handed over through the libretro interface. */
class LibretroD3D12Context : public LibretroHWRenderContext {
public:
   LibretroD3D12Context() : LibretroHWRenderContext(RETRO_HW_CONTEXT_D3D12, 12) {}
   bool InitAPI(void *wnd, std::string *deviceName, std::string *error_message) override;

   void SwapBuffers() override;
   void CreateDrawContext() override;
   void ContextReset() override;
   void ContextDestroy() override;
   void FrameBegin() override;
   void SetOutputSize(int width, int height) override;

   GPUCore GetGPUCore() override { return GPUCORE_DIRECTX12; }
   const char *Ident() override { return "DirectX 12"; }

private:
   /* The gpu that was told its device is lost, until it is restored. */
   GPUCommon *lostGpu_ = nullptr;
   int width_ = 0;
   int height_ = 0;
   /* Frames the device had handed over at the last SwapBuffers. */
   unsigned framesShown_ = 0;
};
