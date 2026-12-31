/* For the backends of the draw engine that are still C++: fills draw_engine_ops_t from a class. */

#pragma once

#include "Common/Log.h"
#include "GPU/Common/DrawEngineCommon.h"

struct DrawEngineClass : public draw_engine_t {
	DrawEngineClass(const DrawEngineClass &) = delete;
	DrawEngineClass &operator=(const DrawEngineClass &) = delete;
	explicit DrawEngineClass(const draw_engine_ops_t *table) {
		ops = table;
		draw_engine_init(this);
	}
	~DrawEngineClass() {
		draw_engine_free(this);
	}

	void OnConfigChanged() {}
	void DrawMotionVectors(DrawFramebuffer *, const struct tu_frame &) {}
};

template <class T>
struct DrawEngineOps {
	static T *self(draw_engine_t *de) { return static_cast<T *>(static_cast<DrawEngineClass *>(de)); }

	static void flush(draw_engine_t *de) { self(de)->Flush(); }
	static void config_changed(draw_engine_t *de) { self(de)->OnConfigChanged(); }
	static void device_lost(draw_engine_t *de) { self(de)->DeviceLost(); }
	static void device_restore(draw_engine_t *de, DrawContext *draw) { self(de)->DeviceRestore(draw); }
	static void motion_vectors(draw_engine_t *de, DrawFramebuffer *fbo, const struct tu_frame *frame) { self(de)->DrawMotionVectors(fbo, *frame); }

	static const draw_engine_ops_t *Table() {
		static const draw_engine_ops_t table = { flush, nullptr, nullptr, config_changed, device_lost, device_restore, motion_vectors };
		return &table;
	}
};
