/* For the renderers that are still C++: fills gpu_ops_t from a class. */

#pragma once

#include "Common/MemoryUtil.h"
#include "GPU/Common/ShaderCommon.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/GPUCommonHW.h"

struct GPUClass : public gpu_common_t {
	GPUClass(const GPUClass &) = delete;
	GPUClass &operator=(const GPUClass &) = delete;
	GPUClass(const gpu_ops_t *table, DrawContext *device) {
		gpu_common_init(this, table, device);
		gpu_hw_init(this);
	}
	~GPUClass() {
		gpu_hw_free(this);
		if (shaderManager_) {
			shaderManager_->ClearShaders();
			delete shaderManager_;
		}
		gpu_common_free(this);
	}

	void *operator new(size_t size) { return AllocateAlignedMemory(size, 16); }
	void operator delete(void *p) { FreeAlignedMemory(p); }

	u32 CheckGPUFeatures() const { return gpu_hw_features(draw); }
	void FinishInit() {}
	void Reapply() {}
	void EndHostFrame() {
		// Probably not necessary.
		if (draw)
			draw_invalidate(draw);
	}
	// To be called at the end of a renderer's own
	void DeviceLost() {
		fbm_device_lost(framebuffers);
		draw = nullptr;
		texture_cache_device_lost(textureCache);
		shaderManager_->DeviceLost();
		draw_engine_device_lost(drawEngine);
	}
	// To be called at the start of a renderer's own
	void DeviceRestore(DrawContext *device) {
		draw = device;
		displayResized = true;  // re-check display bounds.
		renderResized = true;
		fbm_device_restore(framebuffers, draw);
		texture_cache_device_restore(textureCache, draw);
		shaderManager_->DeviceRestore(draw);
		draw_engine_device_restore(drawEngine, draw);

		gstate_c_set_use_flags(ops->features(this));
		gpu_hw_update_commands();
	}

	ShaderManagerCommon *shaderManager_ = nullptr;
};

template <class T>
struct GPUOps {
	static T *self(gpu_common_t *g) { return static_cast<T *>(static_cast<GPUClass *>(g)); }

	static void destroy(gpu_common_t *g) { delete self(g); }
	static void finish_init(gpu_common_t *g) { self(g)->FinishInit(); }
	static void device_lost(gpu_common_t *g) { self(g)->DeviceLost(); }
	static void device_restore(gpu_common_t *g, DrawContext *device) { self(g)->DeviceRestore(device); }
	static u32 features(gpu_common_t *g) { return self(g)->CheckGPUFeatures(); }
	static void begin_frame(gpu_common_t *g) { self(g)->BeginHostFrame(); }
	static void end_frame(gpu_common_t *g) { self(g)->EndHostFrame(); }
	static void finish_deferred(gpu_common_t *g) { self(g)->FinishDeferred(); }
	static void reapply(gpu_common_t *g) { self(g)->Reapply(); }

	static const gpu_ops_t *Table() {
		static const gpu_ops_t table = {
			destroy, finish_init, device_lost, device_restore, features,
			begin_frame, end_frame, gpu_hw_continue_frame,
			gpu_hw_execute, gpu_hw_run, finish_deferred, gpu_hw_sync, nullptr, reapply, nullptr, nullptr,
			gpu_hw_set_display, gpu_hw_prepare_display, gpu_hw_show_display, gpu_hw_presented, gpu_hw_framebuffer_dirty,
			gpu_hw_invalidate, gpu_hw_memory_copy, gpu_hw_memory_set, gpu_hw_read_back, gpu_hw_write_color
		};
		return &table;
	}
};
