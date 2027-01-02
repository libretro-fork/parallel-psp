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


/* The framebuffers the game draws to, as the GPU's own. Color and depth are tracked together, since the PSP's stencil
 * is its color's alpha. Two may be at one address if their formats differ: that with the highest colorBindSeq is valid.
 * Those with the same Z buffer copy it from each other. */

#pragma once

#include <array/rbuf.h>
#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Common/GPU/thin3d.h"
#include "Core/MemMapC.h"
#include "GPU/Common/Draw2D.h"
#include "GPU/Common/PresentationCommon.h"
#include "GPU/GPU.h"
#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"

enum {
	FB_USAGE_DISPLAYED_FRAMEBUFFER = 1,
	FB_USAGE_RENDER_COLOR = 2,
	FB_USAGE_TEXTURE = 4,
	FB_USAGE_CLUT = 8,
	FB_USAGE_DOWNLOAD = 16,
	FB_USAGE_DOWNLOAD_CLEAR = 32,
	FB_USAGE_BLUE_TO_ALPHA = 64,
	FB_USAGE_FIRST_FRAME_SAVED = 128,
	FB_USAGE_RENDER_DEPTH = 256,
	FB_USAGE_COLOR_MIXED_DEPTH = 512,
	FB_USAGE_INVALIDATE_DEPTH = 1024,   /* Its depth is to be cleared. */
	FB_USAGE_FIRST_FRAME_WAITS = 2048   /* Its first frame is saved once no draw is held back. */
};

/* A framebuffer on its way to guest memory. What isn't there yet is fetched when something touches it. */
#define FBM_READS 8

/* What is copied on from there, after it */
typedef struct
{
	u32 from;
	u32 to;
	u32 from_stride;
	u32 to_stride;
	u32 row_bytes;
	u32 rows;
} fbm_copy_t;

typedef struct
{
	struct framebuffer_manager *m;
	int read;                       /* 0 if there is none */
	u32 address;
	int width;
	int height;
	int stride;
	DataFormat format;
	fbm_copy_t copy;                /* of 0 rows if nothing is */
} fbm_read_t;

/* Of fbm_bind_as_texture() */
enum {
	BINDFBCOLOR_SKIP_COPY = 0,
	BINDFBCOLOR_MAY_COPY = 1,
	BINDFBCOLOR_MAY_COPY_WITH_UV = 3,   /* includes BINDFBCOLOR_MAY_COPY */
	BINDFBCOLOR_APPLY_TEX_OFFSET = 4,
	BINDFBCOLOR_UNCACHED = 16
};

/* What a temporary framebuffer is for */
typedef enum TempFBO {
	TEMP_FBO_DEPAL,
	TEMP_FBO_BLIT,
	TEMP_FBO_COPY,      /* of framebuffers, such as for blending in the shader */
	TEMP_FBO_Z_COPY,    /* for depth that is made color */
	TEMP_FBO_STENCIL    /* has a stencil buffer */
} TempFBO;

/* To the texture cache */
typedef enum FramebufferNotification {
	NOTIFY_FB_CREATED,
	NOTIFY_FB_UPDATED,
	NOTIFY_FB_DESTROYED
} FramebufferNotification;

struct draw_engine;
struct texture_cache;
struct framebuffer_manager;
struct tu_frame;

/* One that was drawn when a state was saved. Its picture went with the load. */
typedef struct LostFramebuffer {
	u32 addr;
	u32 stride;
	GEBufferFormat format;
	bool displayed;
	int age;            /* in pictures shown since */
} LostFramebuffer;

typedef struct VirtualFramebuffer {
	struct framebuffer_manager *videoOwner;
	bool videoCpuDirty;
	u32 fb_address;
	u32 z_address;      /* If 0, it's a "RAM" framebuffer. */
	u16 fb_stride;
	u16 z_stride;

	/* What the PSP thinks it is: they all are RGBA8888 here. It never changes. */
	GEBufferFormat fb_format;

	DrawFramebuffer *fbo;

	/* The size as detected, in PSP pixels */
	u16 width;
	u16 height;

	/* That of the buffer itself, in PSP pixels: at least width by height, which may grow to it without a new one */
	u16 bufferWidth;
	u16 bufferHeight;

	/* The buffer's by renderScaleFactor */
	u16 renderWidth;
	u16 renderHeight;

	/* What has been drawn to, coarsely, in PSP pixels */
	u16 drawnWidth;
	u16 drawnHeight;

	/* What can be read back for sure without writing over unrelated memory */
	u16 safeWidth;
	u16 safeHeight;

	u8 renderScaleFactor;

	u16 usageFlags;

	/* The size it seems to have now, and since which frame: only when that stays is it made smaller. */
	u16 newWidth;
	u16 newHeight;
	int lastFrameNewSize;

	/* Of downloads to a CLUT */
	u16 clutUpdatedBytes;

	/* All of it is in memory already. */
	bool memoryUpdated;

	bool dirtyAfterDisplay;
	bool reallyDirtyAfterDisplay;   /* takes frame skipping into account */

	/* Counted up with every bind: higher is newer, also within a frame. */
	int colorBindSeq;
	int depthBindSeq;

	/* Frames, mainly for finding out what isn't used anymore */
	int last_frame_used;
	int last_frame_render;
	int last_frame_displayed;
	int last_frame_clut;
	int last_frame_failed;
	int last_frame_depth_updated;   /* -1: never */
	int last_frame_depth_render;    /* -1: never */
} VirtualFramebuffer;

typedef struct DrawPixelsEntry {
	DrawTexture *tex;
	uint64_t contentsHash;
	int frameNumber;
} DrawPixelsEntry;

typedef struct TempFBOEntry {
	u64 key;
	DrawFramebuffer *fbo;
	int last_frame_used;
} TempFBOEntry;

/* A framebuffer to copy from */
typedef struct CopySource {
	VirtualFramebuffer *vfb;
	int seq;
	int xOffset;
	int yOffset;
} CopySource;

typedef struct framebuffer_manager {
	DrawContext *draw;
	struct texture_cache *textureCache;
	struct draw_engine *drawEngine;
	presentation_t presentation;
	draw2d_t draw2D;

	/* What is shown */
	u32 displayFramebufPtr;
	u32 displayStride;
	GEBufferFormat displayFormat;
	u32 prevDisplayFramebufPtr;
	VirtualFramebuffer *displayFramebuf;
	VirtualFramebuffer *prevDisplayFramebuf;
	VirtualFramebuffer *prevPrevDisplayFramebuf;

	VirtualFramebuffer *currentRenderVfb;
	/* A copy of it as it is, if there is one */
	DrawFramebuffer *currentFramebufferCopy;

	/* All of these are of array/rbuf.h. */
	VirtualFramebuffer **vfbs;
	VirtualFramebuffer **bvfbs;     /* those that downloads are made smaller with */
	DrawPixelsEntry *drawPixels;    /* textures of fbm_draw_pixels() */
	TempFBOEntry *tempFBOs;
	DrawFramebuffer **fbosToDelete;
	LostFramebuffer *lost;
	CopySource *sources;            /* only within a function */

	/* The end of the part of memory that may have framebuffers */
	u32 framebufColorRangeEnd;
	int bindSeq;
	int frameLastFramebufUsed;

	bool useBufferedRendering;
	bool gameUsesSequentialCopies;
	bool gl;                        /* the backbuffer is upside down */

	/* Repeated downloads of parts in a frame */
	int copyFrame;
	int copyCount;
	u32 copyAddress;

	int renderWidth;
	int renderHeight;
	int renderScaleFactor;
	int msaaLevel;
	int pixelWidth;
	int pixelHeight;
	int bloomHack;

	DrawPipeline *stencilWritePipeline;
	DrawSampler *stencilWriteSampler;
	DrawPipeline *depthReadbackPipeline;
	DrawSampler *depthReadbackSampler;
	u32 *depthReadback;             /* what is read before it is converted */
	u32 depthReadbackPixels;

	fbm_read_t reads[FBM_READS];
	fbm_copy_t copy;                /* for the next of them */
	int nextRead;                   /* the one that has been there for longest */
	/* By address: how often in a row the pixels were looked at right away, which is cheaper without all this */
	u8 eager[16];
} framebuffer_manager_t;

static INLINE int vfb_stride_in_bytes(const VirtualFramebuffer *vfb) { return vfb->fb_stride * BufferFormatBytesPerPixel(vfb->fb_format); }
static INLINE int vfb_width_in_bytes(const VirtualFramebuffer *vfb) { return vfb->width * BufferFormatBytesPerPixel(vfb->fb_format); }

static INLINE u32 vfb_address(const VirtualFramebuffer *vfb, RasterChannel channel) { return channel == RASTER_COLOR ? vfb->fb_address : vfb->z_address; }
static INLINE GEBufferFormat vfb_format(const VirtualFramebuffer *vfb, RasterChannel channel) { return channel == RASTER_COLOR ? vfb->fb_format : GE_FORMAT_DEPTH16; }
static INLINE int vfb_bind_seq(const VirtualFramebuffer *vfb, RasterChannel channel) { return channel == RASTER_COLOR ? vfb->colorBindSeq : vfb->depthBindSeq; }

/* From zeros. textureCache and drawEngine are to be set before fbm_start(). */
void fbm_init(framebuffer_manager_t *m, DrawContext *draw);
void fbm_start(framebuffer_manager_t *m, int msaaLevel);
void fbm_destroy(framebuffer_manager_t *m);
void fbm_device_lost(framebuffer_manager_t *m);
void fbm_device_restore(framebuffer_manager_t *m, DrawContext *draw);
void fbm_release_pipelines(framebuffer_manager_t *m);
void fbm_make_pipelines(framebuffer_manager_t *m);
void fbm_destroy_all(framebuffer_manager_t *m);

void fbm_begin_frame(framebuffer_manager_t *m);
void fbm_display_resized(framebuffer_manager_t *m);
void fbm_render_resized(framebuffer_manager_t *m, int msaaLevel);

/* The one that the state of the GE says. Use fbm_set_render_target(). */
VirtualFramebuffer *fbm_find_render_target(framebuffer_manager_t *m, u32 skipDrawReason);
/* On the first use of depth in a render pass */
void fbm_set_depth_buffer(framebuffer_manager_t *m, bool isClearingDepth);
/* Binds the current render target again, for after something else was. */
void fbm_rebind(framebuffer_manager_t *m, const char *tag);
void fbm_set_safe_size(framebuffer_manager_t *m, int w, int h);
/* The mode of depth changed: that of all is cleared. */
void fbm_clear_all_depth(framebuffer_manager_t *m);

void fbm_set_display(framebuffer_manager_t *m, u32 framebuf, u32 stride, GEBufferFormat format);
VirtualFramebuffer *fbm_display_vfb(framebuffer_manager_t *m);
void fbm_prepare_display(framebuffer_manager_t *m, bool reallyDirty);
void fbm_show_display(framebuffer_manager_t *m);
void fbm_set_lost(framebuffer_manager_t *m, const LostFramebuffer *lost, size_t count);

/* Copies and fills in memory. True, for the transfer: it is all done, and memory needn't be copied. */
/* Whether the memory is copied too, or will be */
bool fbm_memory_copy(framebuffer_manager_t *m, u32 src, u32 dst, int size, int flags, u32 skipDrawReason);
/* HasVideoMemory() for what isn't a framebuffer on its way there */
bool fbm_has_video(u32 address, u32 size);
bool fbm_block_transfer_before(framebuffer_manager_t *m, u32 dstBasePtr, int dstStride, int dstX, int dstY, u32 srcBasePtr, int srcStride, int srcX, int srcY, int w, int h, int bpp, u32 skipDrawReason);
void fbm_block_transfer_after(framebuffer_manager_t *m, u32 dstBasePtr, int dstStride, int dstX, int dstY, u32 srcBasePtr, int srcStride, int srcX, int srcY, int w, int h, int bpp, u32 skipDrawReason);

/* Memory was written: what is there is drawn. */
void fbm_update_from_memory(framebuffer_manager_t *m, u32 addr);
void fbm_wrote_pixels(framebuffer_manager_t *m, u32 addr, int size, int stride, GEBufferFormat fmt);
/* flags: WRITE_STENCIL_* */
bool fbm_write_stencil(framebuffer_manager_t *m, u32 addr, int flags);
void fbm_clear_memory(framebuffer_manager_t *m, int x1, int y1, int x2, int y2, u32 clearColor);
void fbm_download_for_clut(framebuffer_manager_t *m, u32 fb_address, u32 loadBytes);

/* A picture of a video that is on the GPU already. It goes to memory only when something reads it there. */
bool fbm_write_video(framebuffer_manager_t *m, u32 address, int stride, int width, int height, DrawTexture *texture);
/* The other way, if the CPU wrote to it */
void fbm_update_video(framebuffer_manager_t *m, VirtualFramebuffer *vfb);

/* flags: BINDFBCOLOR_* */
bool fbm_bind_as_texture(framebuffer_manager_t *m, int stage, VirtualFramebuffer *framebuffer, int flags, int layer);
/* That with the format, with what is there now, made if there is none */
VirtualFramebuffer *fbm_resolve_to_format(framebuffer_manager_t *m, VirtualFramebuffer *src, GEBufferFormat newFormat);
DrawFramebuffer *fbm_temp_fbo(framebuffer_manager_t *m, TempFBO reason, u16 w, u16 h);
/* In pixels as they are, without the scale. That only some shaders need. */
void fbm_blit_raster(framebuffer_manager_t *m,
	DrawFramebuffer *src, float srcX1, float srcY1, float srcX2, float srcY2,
	DrawFramebuffer *dest, float destX1, float destY1, float destX2, float destY2,
	bool linearFilter, int scaleFactor, const Draw2DPipeline *pipeline, const char *tag);

/* For the files of the manager */
void fbm_make_stencil_pipeline(framebuffer_manager_t *m);
void fbm_make_depth_pipeline(framebuffer_manager_t *m);
DrawTexture *fbm_pixel_texture(framebuffer_manager_t *m, const u8 *srcPixels, GEBufferFormat srcPixelFormat, int srcStride, int width, int height);
bool fbm_read_depth(framebuffer_manager_t *m, DrawFramebuffer *fbo, int x, int y, int w, int h, uint16_t *pixels, int pixelsStride, int destW, int destH, DrawReadback mode);

/* What the manager needs of the texture cache and the draw engine */
void texture_cache_forget_last(struct texture_cache *cache);
void texture_cache_framebuffer(struct texture_cache *cache, VirtualFramebuffer *framebuffer, FramebufferNotification msg);
void draw_engine_flush_depth(struct draw_engine *engine);
bool draw_engine_pending(const struct draw_engine *engine);
void draw_engine_flush(struct draw_engine *engine);
void draw_engine_motion_vectors(struct draw_engine *engine, DrawFramebuffer *fbo, const struct tu_frame *frame);

static INLINE VirtualFramebuffer *fbm_set_render_target(framebuffer_manager_t *m, bool framebufChanged, int skipDrawReason, bool *changed)
{
	VirtualFramebuffer *vfb = m->currentRenderVfb;

	if (framebufChanged || !vfb)
	{
		*changed = true;
		return fbm_find_render_target(m, skipDrawReason);
	}
	vfb->last_frame_render = gpuStats.totals.numFlips;
	vfb->dirtyAfterDisplay = true;
	if (!skipDrawReason)
		vfb->reallyDirtyAfterDisplay = true;
	*changed = false;
	return vfb;
}

/* Whether there may be a framebuffer's color */
static INLINE bool fbm_may_intersect(const framebuffer_manager_t *m, u32 start)
{
	start &= 0x3FFFFFFF;
	if (IsVRAMAddress(start))
		start &= 0x041FFFFF;
	return start >= PSP_GetVidMemBase() && start < m->framebufColorRangeEnd;
}

static INLINE void vfb_color_updated(VirtualFramebuffer *vfb, int skipDrawReason)
{
	vfb->memoryUpdated = false;
	vfb->clutUpdatedBytes = 0;
	vfb->dirtyAfterDisplay = true;
	vfb->drawnWidth = vfb->width;
	vfb->drawnHeight = vfb->height;
	if (!(skipDrawReason & SKIPDRAW_SKIPFRAME))
		vfb->reallyDirtyAfterDisplay = true;
}

static INLINE void fbm_color_updated(framebuffer_manager_t *m, int skipDrawReason)
{
	if (m->currentRenderVfb)
		vfb_color_updated(m->currentRenderVfb, skipDrawReason);
}

static INLINE int fbm_render_width(const framebuffer_manager_t *m) { return m->currentRenderVfb ? m->currentRenderVfb->renderWidth : 480; }
static INLINE int fbm_render_height(const framebuffer_manager_t *m) { return m->currentRenderVfb ? m->currentRenderVfb->renderHeight : 272; }
static INLINE int fbm_buffer_width(const framebuffer_manager_t *m) { return m->currentRenderVfb ? m->currentRenderVfb->bufferWidth : 480; }
static INLINE int fbm_buffer_height(const framebuffer_manager_t *m) { return m->currentRenderVfb ? m->currentRenderVfb->bufferHeight : 272; }
