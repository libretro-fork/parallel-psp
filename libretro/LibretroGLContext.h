#pragma once

#include "Common/GPU/OpenGL/GLRenderManager.h"
#include "libretro/LibretroGraphicsContext.h"

class LibretroGLContext : public LibretroHWRenderContext {
public:
	// core: a core profile, else whatever the frontend has. OpenGL ES only knows the latter.
	explicit LibretroGLContext(bool core);

	bool NeedsSeparateEmuThread() const override { return true; }
	bool InitAPI(void *wnd, std::string *deviceName, std::string *error_message) override;
	void CreateDrawContext() override;
	void DestroyDrawContext() override;

	// The render thread uses the framebuffer, so it fetches it: on the emu thread when there's no
	// separate one, else at the start of each render thread pass.
	void SetRenderTarget() override;
	void ThreadStart() override { glr_thread_start(render_); }
	bool ThreadFrame() override;
	bool ThreadRunUntilPaused() override;
	void NotifyEmuThreadPaused() override { glr_notify_paused(render_); }
	void ThreadEnd() override { glr_thread_end(render_); }
	// Call from emu thread
	void NotifyEmuThreadExit() override { glr_notify_exit(render_); }

	int GetGPUCore() override { return GPUCORE_GLES; }
	const char *Ident() override { return core_ ? "OpenGL Core" : "OpenGL"; }

private:
	void UpdateDefaultFBO() { g_defaultFBO = hw_render_.get_current_framebuffer(); }

	gl_render_manager_t *render_ = nullptr;
	bool core_;
};
