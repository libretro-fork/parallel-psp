/* For the backends of the texture cache that are still C++: fills texture_cache_ops_t from a class.
 * What a class doesn't have it gets from here. */

#pragma once

#include "Common/Log.h"
#include "GPU/Common/TextureCacheCommon.h"

struct TextureCacheClass : public texture_cache_t {
	TextureCacheClass(const TextureCacheClass &) = delete;
	TextureCacheClass &operator=(const TextureCacheClass &) = delete;
	TextureCacheClass(const texture_cache_ops_t *table, DrawContext *drawContext, draw2d_t *d2d) {
		ops = table;
		texture_cache_init(this, drawContext, d2d);
	}
	~TextureCacheClass() {
		texture_cache_free(this);
	}

	void ForgetLastTexture() {}
	void BoundFramebufferTexture() {}
	void OnStartFrame() {}
	void OnConfigChanged() {}
	void OnDeviceLost() {}
	void OnDeviceRestore() {}
};

template <class T>
struct TextureCacheOps {
	static T *self(texture_cache_t *tc) { return static_cast<T *>(static_cast<TextureCacheClass *>(tc)); }

	static void destroy(texture_cache_t *tc) { delete self(tc); }
	static void bind(texture_cache_t *tc, TexCacheEntry *entry) { self(tc)->BindTexture(entry); }
	static void unbind(texture_cache_t *tc) { self(tc)->Unbind(); }
	static void build(texture_cache_t *tc, TexCacheEntry *entry) { self(tc)->BuildTexture(entry); }
	static void release(texture_cache_t *tc, TexCacheEntry *entry, bool reuse) { self(tc)->ReleaseTexture(entry, reuse); }
	static void apply_sampler(texture_cache_t *tc, const SamplerCacheKey *key) { self(tc)->ApplySamplerByKey(*key); }
	static void bind_clut(texture_cache_t *tc, DrawTexture *texture, bool smooth) { self(tc)->BindAsClutTexture(texture, smooth); }
	static void *native_view(texture_cache_t *tc, const TexCacheEntry *entry) { return self(tc)->GetNativeTextureView(entry); }
	static void bound_framebuffer(texture_cache_t *tc) { self(tc)->BoundFramebufferTexture(); }
	static void forget_last(texture_cache_t *tc) { self(tc)->ForgetLastTexture(); }
	static void start_frame(texture_cache_t *tc) { self(tc)->OnStartFrame(); }
	static void config_changed(texture_cache_t *tc) { self(tc)->OnConfigChanged(); }
	static void device_lost(texture_cache_t *tc) { self(tc)->OnDeviceLost(); }
	static void device_restore(texture_cache_t *tc) { self(tc)->OnDeviceRestore(); }

	static const texture_cache_ops_t *Table() {
		static const texture_cache_ops_t table = {
			destroy, bind, unbind, build, release, apply_sampler, bind_clut, native_view,
			bound_framebuffer, forget_last, start_frame, config_changed, device_lost, device_restore
		};
		return &table;
	}
};
