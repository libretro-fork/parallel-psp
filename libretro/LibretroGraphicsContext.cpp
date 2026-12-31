
#include "libretro/LibretroGraphicsContext.h"
#ifndef __SWITCH__
#include "libretro/LibretroGLContext.h"
#include "libretro/LibretroGLCoreContext.h"
#include "libretro/LibretroVulkanContext.h"
#endif
#ifdef HAVE_DEKO3D
#include "libretro/LibretroD3D12Context.h"
#endif
#ifdef _WIN32
#include "libretro/LibretroD3D11Context.h"
#include "libretro/LibretroD3D12Context.h"
#include "libretro/LibretroD3D9Context.h"
#endif

#include "Common/Log.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "GPU/GPUC.h"
#include "GPU/GPUCommon.h"
#include "GPU/Software/SoftGpu.h"

retro_video_refresh_t LibretroGraphicsContext::video_cb;

extern "C" {
   retro_hw_get_proc_address_t libretro_get_proc_address;
};

void retro_set_video_refresh(retro_video_refresh_t cb) { LibretroGraphicsContext::video_cb = cb; }
static void context_reset() {
	((LibretroHWRenderContext *)Libretro::ctx)->ContextReset();
	if (Libretro::ctx->GetDrawContext())
		Libretro::FinishBootForLink();
}
static void context_destroy() { ((LibretroHWRenderContext *)Libretro::ctx)->ContextDestroy(); }

bool LibretroHWRenderContext::InitHW(bool cache_context) {
	hw_render_.cache_context = cache_context;
	if (!Libretro::environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render_))
		return false;
	libretro_get_proc_address = hw_render_.get_proc_address;
	return true;
}

LibretroHWRenderContext::LibretroHWRenderContext(retro_hw_context_type context_type, unsigned version_major, unsigned version_minor) {
	hw_render_.context_type = context_type;
	hw_render_.version_major = version_major;
	hw_render_.version_minor = version_minor;
	hw_render_.context_reset = context_reset;
	hw_render_.context_destroy = context_destroy;
	hw_render_.depth = true;
}

void LibretroHWRenderContext::ContextReset() {
	INFO_LOG(Log::G3D, "Context reset");

	if (gpu && Libretro::useEmuThread) {
		Libretro::EmuThreadPause();
	}

	if (gpu) {
		gpu_device_lost();
	}

	if (!draw_) {
		CreateDrawContext();
		bool success = draw_create_presets(draw_);
	} else {
		// A context that was kept (Vulkan asks for cache_context): the backbuffers it has go
		// before the new ones come, and what runs for them stops until then.
		LostBackbuffer();
	}

	GotBackbuffer();

	if (gpu) {
		gpu_device_restore(draw_);
	}

	if (gpu && Libretro::useEmuThread) {
		Libretro::EmuThreadStart();
	}
}

void LibretroHWRenderContext::ContextDestroy() {
	INFO_LOG(Log::G3D, "Context destroy");

	if (Libretro::useEmuThread) {
		Libretro::EmuThreadStop();
	}

	if (gpu) {
		gpu_device_lost();
	}

	if (!hw_render_.cache_context && Libretro::useEmuThread && draw_ && Libretro::EmuThreadStateGet() != Libretro::EmuThreadState::PAUSED) {
		DestroyDrawContext();
	}

	if (!hw_render_.cache_context && !Libretro::useEmuThread) {
		ShutdownAPI();
	}
}

void LibretroGraphicsContext::GotBackbuffer() { draw_handle_event(draw_, DRAW_EVENT_GOT_BACKBUFFER, g_CoreParameter.pixelWidth, g_CoreParameter.pixelHeight, NULL, NULL); }

void LibretroGraphicsContext::LostBackbuffer() { draw_handle_event(draw_, DRAW_EVENT_LOST_BACKBUFFER, -1, -1, NULL, NULL); }

LibretroGraphicsContext *LibretroGraphicsContext::CreateGraphicsContext() {
	LibretroGraphicsContext *ctx;

	retro_hw_context_type preferred;
	if (!Libretro::environ_cb(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred))
		preferred = RETRO_HW_CONTEXT_DUMMY;

	if (Libretro::backend != RETRO_HW_CONTEXT_DUMMY)
		preferred = Libretro::backend;

   std::string errorMessage;
#ifndef __SWITCH__
#ifndef USING_GLES2
	if (preferred == RETRO_HW_CONTEXT_DUMMY || preferred == RETRO_HW_CONTEXT_OPENGL_CORE) {
		ctx = new LibretroGLCoreContext();

		if (ctx->InitAPI(nullptr, nullptr, &errorMessage)) {
			return ctx;
		}
      // Failed? Try next.
		delete ctx;
	}
#endif

	if (preferred == RETRO_HW_CONTEXT_DUMMY || preferred == RETRO_HW_CONTEXT_OPENGL || preferred == RETRO_HW_CONTEXT_OPENGLES3) {
		ctx = new LibretroGLContext();

		if (ctx->InitAPI(nullptr, nullptr, &errorMessage)) {
			return ctx;
		}

      // Failed? Try next.
      delete ctx;
	}

	if (preferred == RETRO_HW_CONTEXT_DUMMY || preferred == RETRO_HW_CONTEXT_VULKAN) {
		ctx = new LibretroVulkanContext();

		if (ctx->InitAPI(nullptr, nullptr, &errorMessage)) {
			return ctx;
		}

      // Failed? Try next.
      delete ctx;
	}
#endif

#ifdef HAVE_DEKO3D
	if (preferred == RETRO_HW_CONTEXT_DUMMY || preferred == RETRO_HW_CONTEXT_DEKO3D) {
		ctx = new LibretroD3D12Context();
		if (ctx->InitAPI(nullptr, nullptr, &errorMessage))
			return ctx;
		delete ctx;
	}
#endif

#ifdef _WIN32
	if (preferred == RETRO_HW_CONTEXT_D3D9) {
		ctx = new LibretroD3D9Context();
		if (ctx->InitAPI(nullptr, nullptr, &errorMessage))
			return ctx;
		delete ctx;
	}
	if (preferred == RETRO_HW_CONTEXT_D3D12) {
		ctx = new LibretroD3D12Context();
		if (ctx->InitAPI(nullptr, nullptr, &errorMessage))
			return ctx;
		delete ctx;
	}
	if (preferred == RETRO_HW_CONTEXT_DUMMY || preferred == RETRO_HW_CONTEXT_D3D11) {
		ctx = new LibretroD3D11Context();

		if (ctx->InitAPI(nullptr, nullptr, &errorMessage)) {
			return ctx;
		}

      // Failed? Try next.
		delete ctx;
	}
#endif

   // End of the line.
	ctx = new LibretroSoftwareContext();
	ctx->InitAPI(nullptr, nullptr, &errorMessage);
	return ctx;
}

void LibretroSoftwareContext::SwapBuffers() {
	u32 w = NATIVEWIDTH;
	u32 h = NATIVEHEIGHT;
	if (!gpu) {
		// Nothing rendered yet, dupe the previous frame.
		video_cb(NULL, w, h, w * sizeof(u32));
		return;
	}
	// 480x272 -> 480x270: skip the first row, drop the last.
	const u32 skip = g_Config.bDisplayCropTo16x9 ? 1 : 0;
	const u32 outH = h - 2 * skip;

	// Straight into the frontend's buffer when it lends one.
	retro_framebuffer fb{};
	fb.width = w;
	fb.height = outH;
	fb.access_flags = RETRO_MEMORY_ACCESS_WRITE;
	if (!Libretro::environ_cb(RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER, &fb) || !fb.data
		|| fb.format != RETRO_PIXEL_FORMAT_XRGB8888 || fb.width != w || fb.height != outH
		|| fb.pitch < w * sizeof(u32) || fb.pitch % sizeof(u32) != 0) {
		fb.data = pixels_;
		fb.pitch = w * sizeof(u32);
	}
	gpu_soft_write_display(gpu, (u8 *)fb.data, fb.pitch, skip, outH);
	video_cb(fb.data, w, outH, fb.pitch);
}
