#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/GPU/thin3d_create.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "libretro/LibretroGLContext.h"

#ifdef USING_GLES2
static const retro_hw_context_type ANY_CONTEXT = RETRO_HW_CONTEXT_OPENGLES2;
#else
static const retro_hw_context_type ANY_CONTEXT = RETRO_HW_CONTEXT_OPENGL;
#endif

LibretroGLContext::LibretroGLContext(bool core)
	: LibretroHWRenderContext(core ? RETRO_HW_CONTEXT_OPENGL_CORE : ANY_CONTEXT, core ? 3 : 0, core ? 1 : 0), core_(core) {
	hw_render_.bottom_left_origin = true;
}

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
	// Apple's Core driver doesn't list ARB_framebuffer_object and ARB_vertex_array_object as
	// extensions: CheckGLExtensions() takes them as there if it knows of the core profile.
	if (core_)
		SetGLCoreContext(true);
	CheckGLExtensions();

	draw_ = T3DCreateGLContext();
	render_ = (gl_render_manager_t *)(uintptr_t)draw_native(draw_, DRAW_NATIVE_RENDER_MANAGER);
	glr_set_inflight_frames(render_, g_Config.iInflightFrames);
}

void LibretroGLContext::DestroyDrawContext() {
	LibretroHWRenderContext::DestroyDrawContext();
	render_ = nullptr;
}

void LibretroGLContext::SetRenderTarget() {
	if (!Libretro::useEmuThread)
		UpdateDefaultFBO();
}

bool LibretroGLContext::ThreadFrame() {
	UpdateDefaultFBO();
	return glr_thread_frame(render_);
}

bool LibretroGLContext::ThreadRunUntilPaused() {
	UpdateDefaultFBO();
	return glr_thread_run_until_paused(render_);
}
