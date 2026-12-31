/* Copyright (c) 2012- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */


/* What the renderers that use the host's GPU have in common */

#pragma once

#include "GPU/GPUCommon.h"

#ifdef __cplusplus
extern "C" {
#endif

/* After gpu_common_init() */
void gpu_hw_init(gpu_common_t *g);
/* The framebuffers and the texture cache go. Before gpu_common_free() */
void gpu_hw_free(gpu_common_t *g);
/* After a new device */
void gpu_hw_update_commands(void);

/* What every device has */
u32 gpu_hw_features(const DrawContext *draw);
/* What it needs after the renderer has added its own */
u32 gpu_hw_features_late(const DrawContext *draw, u32 features);

/* Where the shaders of the running game are kept. False if it has no ID. Makes the directory. */
bool gpu_hw_shader_cache_path(char *path, size_t size, const char *extension);

/* Changes of the settings and sizes. A renderer calls it first at the start of a frame. */
void gpu_hw_begin_frame(gpu_common_t *g);
void gpu_hw_check_depth_usage(gpu_common_t *g, VirtualFramebuffer *vfb);

/* All that is common to the renderers, except for the shaders: to be called at the end of a renderer's own, and after
 * its shaders have the new device */
void gpu_hw_device_lost(gpu_common_t *g);
void gpu_hw_device_restore(gpu_common_t *g, DrawContext *draw);

/* For gpu_ops_t */
void gpu_hw_end_frame(gpu_common_t *g);
void gpu_hw_continue_frame(gpu_common_t *g);
void gpu_hw_execute(gpu_common_t *g, u32 op, u32 diff);
void gpu_hw_run(gpu_common_t *g, DisplayList *list);
void gpu_hw_sync(gpu_common_t *g);
void gpu_hw_set_display(gpu_common_t *g, u32 address, u32 stride, GEBufferFormat format);
void gpu_hw_prepare_display(gpu_common_t *g);
void gpu_hw_show_display(gpu_common_t *g);
bool gpu_hw_presented(const gpu_common_t *g);
bool gpu_hw_framebuffer_dirty(gpu_common_t *g, bool really);
void gpu_hw_invalidate(gpu_common_t *g, u32 address, int size, GPUInvalidationType type);
bool gpu_hw_memory_copy(gpu_common_t *g, u32 dest, u32 src, int size, int flags);
bool gpu_hw_memory_set(gpu_common_t *g, u32 dest, u8 value, int size);
void gpu_hw_read_back(gpu_common_t *g, u32 address, int size);
void gpu_hw_write_color(gpu_common_t *g, u32 address, int size);

#ifdef __cplusplus
}
#endif
