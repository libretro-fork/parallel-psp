#pragma once

// What a backend's thin3d_x.cpp needs until it is C: its context and objects are C++ classes yet.
// The rest of the code only knows thin3d.h.

#include "Common/GPU/thin3d.h"

// T is counted, and starts with what thin3d.h has of it.
template <class T, class Base>
struct DrawClass : public Base {
	DrawClass() : Base() { draw_object_init(&this->object, &Destroy); }
	DrawClass(const DrawClass &) = delete;
	DrawClass &operator=(const DrawClass &) = delete;

	void AddRef() { draw_object_addref(&this->object); }
	bool Release() { return draw_object_release(&this->object); }

private:
	static void Destroy(DrawObject *object) { delete static_cast<T *>((DrawClass *)(Base *)object); }
};

template <class T>
struct AutoRef {
	AutoRef() {}
	AutoRef(const AutoRef<T> &p) = delete;
	~AutoRef() { draw_drop(ptr); }

	T *operator=(T *p) {
		if (p)
			draw_addref(p);
		draw_drop(ptr);
		ptr = p;
		return ptr;
	}
	AutoRef<T> &operator=(const AutoRef<T> &p) {
		*this = p.ptr;
		return *this;
	}
	T *operator->() const { return ptr; }
	operator T *() const { return ptr; }

	T *ptr = nullptr;
};

template <class T>
struct DrawContextOps {
	static T *self(DrawContext *draw) { return static_cast<T *>(draw); }

	static void destroy(DrawContext *d) { delete self(d); }
	static DrawSampler *create_sampler(DrawContext *d, const SamplerStateDesc *desc) { return self(d)->CreateSamplerState(*desc); }
	static DrawShader *create_shader(DrawContext *d, ShaderStage stage, ShaderLanguage language, const char *code, const char *tag) { return self(d)->CreateShaderModule(stage, language, (const uint8_t *)code, strlen(code), tag); }
	static DrawPipeline *create_pipeline(DrawContext *d, const PipelineDesc *desc, const char *tag) { return self(d)->CreateGraphicsPipeline(*desc, tag); }
	static DrawTexture *create_texture(DrawContext *d, const TextureDesc *desc) { return self(d)->CreateTexture(*desc); }
	static DrawFramebuffer *create_framebuffer(DrawContext *d, const FramebufferDesc *desc) { return self(d)->CreateFramebuffer(*desc); }
	static u32 format_support(DrawContext *d, DataFormat format) { return self(d)->GetDataFormatSupport(format); }
	static void update_texture(DrawContext *d, DrawTexture *texture, const u8 *const *data, int numLevels, TextureCallback callback, void *user) { self(d)->UpdateTextureLevels(texture, data, callback, user, numLevels); }
	static void copy_framebuffer(DrawContext *d, DrawFramebuffer *src, int x, int y, DrawFramebuffer *dst, int dstX, int dstY, int width, int height, int aspects, const char *tag) { self(d)->CopyFramebufferImage(src, x, y, dst, dstX, dstY, width, height, aspects, tag); }
	static bool blit_framebuffer(DrawContext *d, DrawFramebuffer *src, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dst, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag) { return self(d)->BlitFramebuffer(src, srcX1, srcY1, srcX2, srcY2, dst, dstX1, dstY1, dstX2, dstY2, aspects, filter, tag); }
	static bool read_framebuffer(DrawContext *d, DrawFramebuffer *src, int aspect, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, DrawReadback mode, const char *tag) { return self(d)->CopyFramebufferToMemory(src, aspect, x, y, w, h, format, pixels, pixelStride, mode, tag); }
	static void framebuffer_size(DrawContext *d, DrawFramebuffer *fbo, int *w, int *h) { self(d)->GetFramebufferDimensions(fbo, w, h); }
	static void bind_target(DrawContext *d, DrawFramebuffer *fbo, const RenderPassInfo *rp, const char *tag) { self(d)->BindFramebufferAsRenderTarget(fbo, *rp, tag); }
	static void bind_framebuffer_texture(DrawContext *d, DrawFramebuffer *fbo, int binding, int aspect, int layer) { self(d)->BindFramebufferAsTexture(fbo, binding, aspect, layer); }
	static void bind_texture(DrawContext *d, int slot, DrawTexture *texture, bool vulkanArray) { self(d)->BindTexture(slot, texture, vulkanArray); }
	static void bind_native_texture(DrawContext *d, int slot, void *texture) { self(d)->BindNativeTexture(slot, texture); }
	static void bind_sampler(DrawContext *d, int slot, DrawSampler *sampler) { self(d)->BindSamplerState(slot, sampler); }
	static void bind_pipeline(DrawContext *d, DrawPipeline *pipeline) { self(d)->BindPipeline(pipeline); }
	static void set_uniforms(DrawContext *d, const void *ub, size_t size) { self(d)->UpdateDynamicUniformBuffer(ub, size); }
	static void set_scissor(DrawContext *d, int left, int top, int width, int height) { self(d)->SetScissorRect(left, top, width, height); }
	static void set_viewport(DrawContext *d, const DrawViewport *viewport) { self(d)->SetViewport(*viewport); }
	static void set_stencil(DrawContext *d, u8 refValue, u8 writeMask, u8 compareMask) { self(d)->SetStencilParams(refValue, writeMask, compareMask); }
	static void draw(DrawContext *d, const void *vertices, int count) { self(d)->DrawUP(vertices, count); }
	static void clear(DrawContext *d, int aspects, u32 color, float depth, int stencil) { self(d)->Clear(aspects, color, depth, stencil); }
	static void begin_frame(DrawContext *d) { self(d)->BeginFrame(); }
	static void end_frame(DrawContext *d) { self(d)->EndFrame(); }
	static void present(DrawContext *d) { self(d)->Present(); }
	static void invalidate(DrawContext *d) { self(d)->Invalidate(); }
	static void set_invalidation_callback(DrawContext *d, InvalidationCallback callback, void *user) { self(d)->SetInvalidationCallback(callback, user); }
	static u64 native_object(DrawContext *d, DrawNative what, void *object) { return self(d)->GetNativeObject(what, object); }
	static void handle_event(DrawContext *d, DrawEvent event, int width, int height, void *param1, void *param2) { self(d)->HandleEvent(event, width, height, param1, param2); }

	static void Fill(draw_ops_t *ops) {
		ops->destroy = destroy;
		ops->create_sampler = create_sampler;
		ops->create_shader = create_shader;
		ops->create_pipeline = create_pipeline;
		ops->create_texture = create_texture;
		ops->create_framebuffer = create_framebuffer;
		ops->format_support = format_support;
		ops->update_texture = update_texture;
		ops->copy_framebuffer = copy_framebuffer;
		ops->blit_framebuffer = blit_framebuffer;
		ops->read_framebuffer = read_framebuffer;
		ops->framebuffer_size = framebuffer_size;
		ops->bind_target = bind_target;
		ops->bind_framebuffer_texture = bind_framebuffer_texture;
		ops->bind_texture = bind_texture;
		ops->bind_native_texture = bind_native_texture;
		ops->bind_sampler = bind_sampler;
		ops->bind_pipeline = bind_pipeline;
		ops->set_uniforms = set_uniforms;
		ops->set_scissor = set_scissor;
		ops->set_viewport = set_viewport;
		ops->set_stencil = set_stencil;
		ops->draw = draw;
		ops->clear = clear;
		ops->begin_frame = begin_frame;
		ops->end_frame = end_frame;
		ops->present = present;
		ops->invalidate = invalidate;
		ops->set_invalidation_callback = set_invalidation_callback;
		ops->native_object = native_object;
		ops->handle_event = handle_event;
	}
};
