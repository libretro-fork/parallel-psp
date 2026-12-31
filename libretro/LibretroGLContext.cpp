
#include "Common/Log.h"
#include "Core/Config.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "Common/GPU/OpenGL/GLFeatures.h"

#include "libretro/LibretroGLContext.h"

bool LibretroGLContext::InitAPI(void *wnd, std::string *deviceName, std::string *error_message) {
	if (!LibretroHWRenderContext::InitHW(false))
		return false;

	g_Config.iGPUBackend = GPU_BACKEND_OPENGL;
	return true;
}

void LibretroGLContext::CreateDrawContext() {

#ifndef USING_GLES2
    // Every entry point from the frontend's own loader, whatever window system it is on.
    GLResolveSymbols(libretro_get_proc_address);
#endif

    CheckGLExtensions();
    draw_ = T3DCreateGLContext();
    renderManager_ = (GLRenderManager *)draw_native(draw_, DRAW_NATIVE_RENDER_MANAGER);
    renderManager_->SetInflightFrames(g_Config.iInflightFrames);
}

void LibretroGLContext::DestroyDrawContext() {
	LibretroHWRenderContext::DestroyDrawContext();
	renderManager_ = nullptr;
}

void LibretroGLContext::NotifyEmuThreadExit() {
   renderManager_->NotifyEmuThreadExit();
}
