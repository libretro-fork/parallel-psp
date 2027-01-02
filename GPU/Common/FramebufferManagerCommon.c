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

#include <retro_posix_source.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include <encodings/xxh3.h>
#include <retro_miscellaneous.h>

#include "Common/Data/Convert/ColorConv.h"
#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/LogC.h"
#include "Common/LogOnce.h"
#include "Core/CompatFlags.h"
#include "Core/Config.h"
#include "Core/HW/VideoMemory.h"
#include "Core/System.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/Common/temporal_upscaler.h"
#include "GPU/GPUC.h"

/* Frames without use after which one goes, or loses a flag of its use */
#define FBO_OLD_AGE 5
#define FBO_OLD_USAGE_FLAG 15

#define MAX_FRAMEBUFFER_HEIGHT 512
#define FREQUENT_SEQUENTIAL_COPIES 3

/* What the GE's state says of the framebuffer, to guess its size from */
typedef struct FramebufferHeuristicParams {
	u32 fb_address;
	u32 z_address;
	u16 fb_stride;
	u16 z_stride;
	GEBufferFormat fb_format;
	bool isClearingDepth;
	bool isDrawing;
	bool isModeThrough;
	int viewportWidth;
	int viewportHeight;
	int regionWidth;
	int regionHeight;
	int scissorLeft;
	int scissorRight;
	int scissorBottom;
} FramebufferHeuristicParams;

/* Of a block transfer. x and w are in bytes: the formats needn't be the same. */
typedef struct BlockTransferRect {
	VirtualFramebuffer *vfb;
	RasterChannel channel;
	int x_bytes;
	int y;
	int w_bytes;
	int h;
} BlockTransferRect;

typedef struct PixelSource {
	const u8 *pixels;
	int stride;
	GEBufferFormat format;
	DataFormat texFormat;
} PixelSource;

static void copy_to_depth(framebuffer_manager_t *m, VirtualFramebuffer *dest);
static void copy_to_color(framebuffer_manager_t *m, VirtualFramebuffer *dst);
static void blit_depth(framebuffer_manager_t *m, VirtualFramebuffer *src, VirtualFramebuffer *dst, bool allowSizeMismatch);
static void render_target_created(framebuffer_manager_t *m, VirtualFramebuffer *vfb);
static void render_target_updated(VirtualFramebuffer *vfb);
static void download_on_switch(framebuffer_manager_t *m, VirtualFramebuffer *vfb);
static bool should_download_color(const VirtualFramebuffer *vfb);
static void render_target_switched(framebuffer_manager_t *m, VirtualFramebuffer *prevVfb, VirtualFramebuffer *vfb, bool isClearingDepth);
static void draw_pixels(framebuffer_manager_t *m, VirtualFramebuffer *vfb, int dstX, int dstY, const u8 *srcPixels, GEBufferFormat srcPixelFormat, int srcStride, int width, int height, RasterChannel channel, const char *tag);
static void copy_for_texture(framebuffer_manager_t *m, VirtualFramebuffer *dst, VirtualFramebuffer *src, int flags, int layer, bool *partial);
static void set_viewport(framebuffer_manager_t *m, int x, int y, int w, int h);
static void decimate(framebuffer_manager_t *m);
static int render_scale_for(framebuffer_manager_t *m, int width, int height);
static void resize_fbo(framebuffer_manager_t *m, VirtualFramebuffer *vfb, int w, int h, bool force, bool skipCopy);
static VirtualFramebuffer *create_ram_vfb(framebuffer_manager_t *m, uint32_t fbAddress, int width, int height, int stride, GEBufferFormat format, bool visibleWidthOnly);
static int readback_mode(void);
static void update_usage(framebuffer_manager_t *m, VirtualFramebuffer *vfb);
static void read_to_memory(framebuffer_manager_t *m, VirtualFramebuffer *vfb, int x, int y, int w, int h, RasterChannel channel, DrawReadback mode, const char *tag);
static void flush_before_copy(framebuffer_manager_t *m);
static void draw_active_texture(framebuffer_manager_t *m, float x, float y, float w, float h, float destW, float destH, float u0, float v0, float u1, float v1, bool linear, bool depth);
static void blit(framebuffer_manager_t *m, VirtualFramebuffer *dst, int dstX, int dstY, VirtualFramebuffer *src, int srcX, int srcY, int w, int h, int bpp, RasterChannel channel, const char *tag);
static int layers(void);
static void finish_reads(framebuffer_manager_t *m, bool wait);
static bool read_and_copy(framebuffer_manager_t *m, const fbm_copy_t *copy, VirtualFramebuffer *vfb, int x, int y, int w, int h, RasterChannel channel, const char *tag);

static VirtualFramebuffer *new_vfb(void)
{
	VirtualFramebuffer *vfb = (VirtualFramebuffer *)calloc(1, sizeof(*vfb));

	vfb->last_frame_depth_updated = -1;
	vfb->last_frame_depth_render = -1;
	return vfb;
}

static int vfb_byte_stride(const VirtualFramebuffer *vfb, RasterChannel channel)
{
	return channel == RASTER_COLOR ? vfb->fb_stride * (vfb->fb_format == GE_FORMAT_8888 ? 4 : 2) : vfb->z_stride * 2;
}

static int vfb_byte_size(const VirtualFramebuffer *vfb, RasterChannel channel)
{
	return vfb_byte_stride(vfb, channel) * vfb->height;
}

static int vfb_byte_width(const VirtualFramebuffer *vfb, RasterChannel channel)
{
	return vfb->width * (channel == RASTER_COLOR && vfb->fb_format == GE_FORMAT_8888 ? 4 : 2);
}

static u32 display_address(const VirtualFramebuffer *vfb)
{
	return vfb ? vfb->fb_address : 0;
}

/* Where possible it is not kept. */
static void discard_temp_vfb(framebuffer_manager_t *m, VirtualFramebuffer *vfb)
{
	if (!m->gl)
		return;
	if (gl_extensions.GLES3)
		draw_bind_target(m->draw, vfb->fbo, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, "UpdateDownloadTempBuffer");
	else if (gl_extensions.IsGLES)
	{
		draw_bind_target(m->draw, vfb->fbo, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, "UpdateDownloadTempBuffer");
		gstate_c_dirty(DIRTY_BLEND_STATE);
	}
}

static size_t FormatFramebufferName(const VirtualFramebuffer *vfb, char *tag, size_t len)
{
	return snprintf(tag, len, "FB_%08x_%08x_%dx%d_%s", vfb->fb_address, vfb->z_address, vfb->bufferWidth, vfb->bufferHeight, GeBufferFormatToString(vfb->fb_format));
}

void fbm_start(framebuffer_manager_t *m, int msaaLevel)
{
	/* We may need to override the render size if the shader is upscaling or SSAA. */
	fbm_display_resized(m);
	fbm_render_resized(m, msaaLevel);
	fbm_make_pipelines(m);
}

/* Not on the first draw that needs one */
void fbm_make_pipelines(framebuffer_manager_t *m)
{
	draw2d_make_pipelines(&m->draw2D);
	fbm_make_stencil_pipeline(m);
	fbm_make_depth_pipeline(m);
}

void fbm_init(framebuffer_manager_t *m, DrawContext *draw)
{
	memset(m, 0, sizeof(*m));
	m->draw = draw;
	m->draw2D.draw = draw;
	m->displayFormat = GE_FORMAT_565;
	m->renderScaleFactor = 1;
	presentation_set_device(&m->presentation, draw);
}

void fbm_destroy(framebuffer_manager_t *m)
{
	fbm_device_lost(m);
	RBUF_FREE(m->vfbs);
	RBUF_FREE(m->bvfbs);
	RBUF_FREE(m->drawPixels);
	RBUF_FREE(m->tempFBOs);
	RBUF_FREE(m->fbosToDelete);
	RBUF_FREE(m->lost);
	RBUF_FREE(m->sources);
	free(m->depthReadback);
	m->depthReadback = NULL;
	m->depthReadbackPixels = 0;
}

/* Returns true if we need to stop the render thread */
static bool update_render_size(framebuffer_manager_t *m, int msaaLevel)
{
	const bool newRender = m->renderWidth != g_CoreParameter.renderWidth || m->renderHeight != g_CoreParameter.renderHeight || m->msaaLevel != msaaLevel;

	int effectiveBloomHack = g_Config.iBloomHack;
	bool newBuffered;
	bool newSettings;

	if (psp_compat_flags()->ForceLowerResolutionForEffectsOn)
		effectiveBloomHack = 3;
	else if (psp_compat_flags()->ForceLowerResolutionForEffectsOff)
		effectiveBloomHack = 0;

	newBuffered = !g_Config.bSkipBufferEffects;
	newSettings = m->bloomHack != effectiveBloomHack || m->useBufferedRendering != newBuffered;

	m->renderWidth = g_CoreParameter.renderWidth;
	m->renderHeight = g_CoreParameter.renderHeight;
	m->renderScaleFactor = g_CoreParameter.renderScaleFactor;
	m->msaaLevel = msaaLevel;

	m->bloomHack = effectiveBloomHack;
	m->useBufferedRendering = newBuffered;

	/* Switching to buffered rendering must also recreate the framebuffers: the existing VFBs have no fbo,
	 * and nothing else gives them one. */
	return newRender || newSettings;
}

void fbm_begin_frame(framebuffer_manager_t *m)
{
	finish_reads(m, false);
	decimate(m);
	m->presentation.presented = false;
	m->currentRenderVfb = NULL;
}

void fbm_set_display(framebuffer_manager_t *m, u32 framebuf, u32 stride, GEBufferFormat format)
{
	m->displayFramebufPtr = framebuf & 0x3FFFFFFF;
	if (IsVRAMAddress(m->displayFramebufPtr))
		m->displayFramebufPtr = framebuf & 0x041FFFFF;
	m->displayStride = stride;
	m->displayFormat = format;
}

static VirtualFramebuffer *vfb_at(framebuffer_manager_t *m, u32 addr)
{
	VirtualFramebuffer *match;
	size_t i;

	addr &= 0x3FFFFFFF;
	if (IsVRAMAddress(addr))
		addr &= 0x041FFFFF;
	match = NULL;
	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *vfb = m->vfbs[i];

		if (vfb->fb_address == addr)
		{
			/* Could check w too but whatever (actually, might very well make sense to do so, depending on context). */
			if (!match || vfb->last_frame_render > match->last_frame_render)
				match = vfb;
		}
	}
	return match;
}

static VirtualFramebuffer *exact_vfb(framebuffer_manager_t *m, u32 addr, int stride, GEBufferFormat format)
{
	VirtualFramebuffer *newest;
	size_t i;

	addr &= 0x3FFFFFFF;
	if (IsVRAMAddress(addr))
		addr &= 0x041FFFFF;
	newest = NULL;
	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *vfb = m->vfbs[i];

		if (vfb->fb_address == addr && vfb->fb_stride == stride && vfb->fb_format == format)
		{
			if (newest)
			{
				if (vfb->colorBindSeq > newest->colorBindSeq)
					newest = vfb;
			}
			else
			{
				newest = vfb;
			}
		}
	}
	return newest;
}

static VirtualFramebuffer *resolve_vfb(framebuffer_manager_t *m, u32 addr, int stride, GEBufferFormat format)
{
	VirtualFramebuffer *newest;
	size_t i;

	addr &= 0x3FFFFFFF;
	if (IsVRAMAddress(addr))
		addr &= 0x041FFFFF;
	/* Find the newest one matching addr and stride. */
	newest = NULL;
	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *vfb = m->vfbs[i];

		if (vfb->fb_address == addr && vfb_stride_in_bytes(vfb) == stride * BufferFormatBytesPerPixel(format))
		{
			if (newest)
			{
				if (vfb->colorBindSeq > newest->colorBindSeq)
					newest = vfb;
			}
			else
			{
				newest = vfb;
			}
		}
	}

	if (newest && newest->fb_format != format)
	{
		WARN_LOG_ONCE(resolvevfb, LOG_G3D, "ResolveVFB: Resolving from %s to %s at %08x/%d", GeBufferFormatToString(newest->fb_format), GeBufferFormatToString(format), addr, stride);
		return fbm_resolve_to_format(m, newest, format);
	}

	return newest;
}

VirtualFramebuffer *fbm_display_vfb(framebuffer_manager_t *m)
{
	return exact_vfb(m, m->displayFramebufPtr, m->displayStride, m->displayFormat);
}

/* Heuristics to figure out the size of FBO to create. */
static void estimate_size(framebuffer_manager_t *m, u32 fb_address, int fb_stride, GEBufferFormat fb_format, int viewport_width, int viewport_height, int region_width, int region_height, int scissor_width, int scissor_height, int *out_width, int *out_height)
{
	int drawing_width;
	int drawing_height;
	bool margin;
	size_t i;

	/* Games don't always set any of these.  Take the greatest parameter that looks valid based on stride. */
	if (viewport_width > 4 && viewport_width <= fb_stride && viewport_height > 0)
	{
		drawing_width = viewport_width;
		drawing_height = viewport_height;
		/* Some games specify a viewport with 0.5, but don't have VRAM for 273.  480x272 is the buffer size. */
		if (viewport_width == 481 && region_width == 480 && viewport_height == 273 && region_height == 272)
		{
			drawing_width = 480;
			drawing_height = 272;
		}
		/* Sometimes region is set larger than the VRAM for the framebuffer.
		 * However, in one game it's correctly set as a larger height (see #7277) with the same width.
		 * A bit of a hack, but we try to handle that unusual case here. */
		if (region_width <= fb_stride && (region_width > drawing_width || (region_width == drawing_width && region_height > drawing_height)) && region_height <= MAX_FRAMEBUFFER_HEIGHT)
		{
			drawing_width = region_width;
			drawing_height = MAX(drawing_height, region_height);
		}
		/* Scissor is often set to a subsection of the framebuffer, so we pay the least attention to it. */
		if (scissor_width <= fb_stride && scissor_width > drawing_width && scissor_height <= MAX_FRAMEBUFFER_HEIGHT)
		{
			drawing_width = scissor_width;
			drawing_height = MAX(drawing_height, scissor_height);
		}
	}
	else
	{
		/* If viewport wasn't valid, let's just take the greatest anything regardless of stride. */
		drawing_width = MIN(MAX(region_width, scissor_width), fb_stride);
		drawing_height = MAX(region_height, scissor_height);
	}

	if (scissor_width == 481 && region_width == 480 && scissor_height == 273 && region_height == 272)
	{
		drawing_width = 480;
		drawing_height = 272;
	}

	/* Assume no buffer is > 512 tall, it couldn't be textured or displayed fully if so. */
	if (drawing_height >= MAX_FRAMEBUFFER_HEIGHT)
	{
		if (region_height < MAX_FRAMEBUFFER_HEIGHT)
			drawing_height = region_height;
		else if (scissor_height < MAX_FRAMEBUFFER_HEIGHT)
			drawing_height = scissor_height;
	}

	if (viewport_width != region_width)
	{
		/* The majority of the time, these are equal.  If not, let's check what we know. */
		u32 nearest_address = 0xFFFFFFFF;
		size_t i;
		u32 bpp;
		int avail_height;

		for (i = 0; i < RBUF_LEN(m->vfbs); i++)
		{
			VirtualFramebuffer *vfb = m->vfbs[i];
			const u32 other_address = vfb->fb_address;

			if (other_address > fb_address && other_address < nearest_address)
				nearest_address = other_address;
		}

		/* Unless the game is using overlapping buffers, the next buffer should be far enough away.
		 * This catches some cases where we can know this.
		 * Hmm.  The problem is that we could only catch it for the first of two buffers... */
		bpp = BufferFormatBytesPerPixel(fb_format);
		avail_height = (nearest_address - fb_address) / (fb_stride * bpp);
		if (avail_height < drawing_height && avail_height == region_height)
		{
			drawing_width = MIN(region_width, fb_stride);
			drawing_height = avail_height;
		}

		/* Some games draw buffers interleaved, with a high stride/region/scissor but default viewport. */
		if (fb_stride == 1024 && region_width == 1024 && scissor_width == 1024)
			drawing_width = 1024;
	}

	margin = false;
	/* Let's check if we're in a stride gap of a full-size framebuffer. */
	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *vfb = m->vfbs[i];
		int vfb_stride_in_bytes;
		int stride_in_bytes;

		if (fb_address == vfb->fb_address)
			continue;
		if (vfb->fb_stride != 512)
			continue;

		vfb_stride_in_bytes = BufferFormatBytesPerPixel(vfb->fb_format) * vfb->fb_stride;
		stride_in_bytes = BufferFormatBytesPerPixel(fb_format) * fb_stride;
		if (stride_in_bytes != vfb_stride_in_bytes)
		{
			/* Mismatching stride in bytes, not interesting */
			continue;
		}

		if (fb_address > vfb->fb_address && fb_address < vfb->fb_address + vfb_stride_in_bytes)
		{
			/* Candidate! */
			if (vfb->height == drawing_height)
			{
				/* Might have a margin texture! Fix the drawing width if it's too large. */
				int width_in_bytes = vfb->fb_address + vfb_stride_in_bytes - fb_address;
				int width_in_pixels = width_in_bytes / BufferFormatBytesPerPixel(fb_format);

				/* Final check */
				if (width_in_pixels <= 32)
				{
					drawing_width = MIN(drawing_width, width_in_pixels);
					margin = true;
					/* Don't really need to keep looking. */
					break;
				}
			}
		}
	}

	VERBOSE_LOG(LOG_G3D, "Est: %08x V: %ix%i, R: %ix%i, S: %ix%i, STR: %i, THR:%i, Z:%08x = %ix%i %s", fb_address, viewport_width, viewport_height, region_width, region_height, scissor_width, scissor_height, fb_stride, gstate_is_mode_through(), gstate_is_depth_write_enabled() ? gstate_depth_buf_address() : 0, drawing_width, drawing_height, margin ? " (margin!)" : "");
	*out_width = drawing_width;
	*out_height = drawing_height;
}

static void get_inputs(FramebufferHeuristicParams *params)
{
	float vpx;
	float vpy;
	/* This is only for rendering, so it's VRAM. */
	params->fb_address = gstate_frame_buf_raw_address() | 0x04000000;
	params->fb_stride = gstate_frame_buf_stride();

	params->z_address = gstate_depth_buf_raw_address() | 0x04000000;
	params->z_stride = gstate_depth_buf_stride();

	if (params->z_address == params->fb_address)
	{
		/* Probably indicates that the game doesn't care about Z for this VFB.
		 * Let's avoid matching it for Z copies and other shenanigans. */
		params->z_address = 0;
		params->z_stride = 0;
	}

	params->fb_format = gstate_c.framebufFormat;

	params->isClearingDepth = gstate_is_mode_clear() && gstate_is_clear_mode_depth_mask();
	params->isDrawing = !gstate_is_mode_clear() || !gstate_is_clear_mode_color_mask() || !gstate_is_clear_mode_alpha_mask();
	params->isModeThrough = gstate_is_mode_through();

	/* Viewport-X1 and Y1 are not the upper left corner, but half the width/height. A bit confusing. */
	vpx = gstate_viewport_x_scale();
	vpy = gstate_viewport_y_scale();

	/* Work around problem in F1 Grand Prix, where it draws in through mode with a bogus viewport.
	 * We set bad values to 0 which causes the framebuffer size heuristic to rely on the other parameters instead. */
	if (vpx != vpx || vpx > 10000000.0f)
		vpx = 0.0f;
	if (vpy != vpy || vpy > 10000000.0f)
		vpy = 0.0f;
	params->viewportWidth = (int)(fabsf(vpx) * 2.0f);
	params->viewportHeight = (int)(fabsf(vpy) * 2.0f);
	params->regionWidth = gstate_region_x2() + 1;
	params->regionHeight = gstate_region_y2() + 1;

	params->scissorLeft = gstate_scissor_x1();
	params->scissorRight = gstate_scissor_x2() + 1;
	params->scissorBottom = gstate_scissor_y2() + 1;

	if (gstate_region_rate_x() != 0x100 || gstate_region_rate_y() != 0x100)
		WARN_LOG_ONCE(regionRate, LOG_G3D, "Drawing region rate add non-zero: %04x, %04x of %04x, %04x", gstate_region_rate_x(), gstate_region_rate_y(), gstate_region_x2(), gstate_region_y2());
}

static void split_killzone_margin(FramebufferHeuristicParams *params, int *drawing_width)
{
	/* Detect whether we're rendering to the margin. */
	bool margin;

	if ((params->scissorRight - params->scissorLeft) == 32)
	{
		/* Title screen has this easy case. It also uses non-through verts, so lucky for us that we have this. */
		margin = true;
	}
	else if (params->scissorRight == 480)
	{
		margin = false;
	}
	else
	{
		/* Go deep, look at the vertices. Killzone-specific, of course. */
		margin = false;
		if ((gstate.vertType & 0xFFFFFF) == 0x00800102)
		{
			/* through, u16, s16 */
			u16 *vdata = (u16 *)GetPointerUnchecked(gstate_c.vertexAddr);
			int v0PosU = vdata[0];
			int v0PosX = vdata[2];

			if (v0PosX >= 480 && v0PosU < 480)
			{
				/* Texturing from surface, writing to margin */
				margin = true;
			}
		}

	}

	if (margin)
	{
		gstate_c_set_cur_rt_offset(-480, 0);
		/* Modify the fb_address and z_address too to avoid matching below. */
		params->fb_address += 480 * 4;
		params->z_address += 480 * 2;
		*drawing_width = 32;
	}
	else
	{
		gstate_c_set_cur_rt_offset(0, 0);
		*drawing_width = 480;
	}
}

VirtualFramebuffer *fbm_find_render_target(framebuffer_manager_t *m, u32 skipDrawReason)
{
	FramebufferHeuristicParams params;
	int drawing_width;
	int drawing_height;
	VirtualFramebuffer *vfb;
	VirtualFramebuffer *normal_vfb;
	int y_offset;
	VirtualFramebuffer *large_offset_vfb;
	size_t i;

	get_inputs(&params);

	gstate_c_clean(DIRTY_FRAMEBUF);

	/* Collect all parameters. This whole function has really become a cesspool of heuristics...
	 * but it appears that's what it takes, unless we emulate VRAM layout more accurately somehow. */

	/* As there are no clear "framebuffer width" and "framebuffer height" registers,
	 * we need to infer the size of the current framebuffer somehow. */
	estimate_size(m, params.fb_address, MAX(params.fb_stride, (u16)4), params.fb_format, params.viewportWidth, params.viewportHeight, params.regionWidth, params.regionHeight, params.scissorRight, params.scissorBottom, &drawing_width, &drawing_height);

	if (params.fb_address == params.z_address)
	{
		/* Most likely Z will not be used in this pass, as that would wreak havoc (undefined behavior for sure)
		 * We probably don't need to do anything about that, but let's log it. */
		WARN_LOG_ONCE(color_equal_z, LOG_G3D, "Framebuffer bound with color addr == z addr, likely will not use Z in this pass: %08x", params.fb_address);
	}

	/* Compatibility hack for Killzone, see issue #6207. */
	if (psp_compat_flags()->SplitFramebufferMargin && params.fb_format == GE_FORMAT_8888)
		split_killzone_margin(&params, &drawing_width);
	else
		gstate_c_set_cur_rt_offset(0, 0);

	/* Find a matching framebuffer. */
	normal_vfb = NULL;
	large_offset_vfb = NULL;

	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *v = m->vfbs[i];
		const u32 bpp = BufferFormatBytesPerPixel(v->fb_format);

		if (params.fb_address == v->fb_address && params.fb_format == v->fb_format && params.fb_stride == v->fb_stride)
		{
			if (!normal_vfb)
				normal_vfb = v;
		}
		else if (!psp_compat_flags()->DisallowFramebufferAtOffset && !psp_compat_flags()->SplitFramebufferMargin &&
			v->fb_stride == params.fb_stride && v->fb_format == params.fb_format)
		{
			u32 v_fb_first_line_end_ptr = v->fb_address + v->fb_stride * bpp;

			if (!normal_vfb && params.fb_address > v->fb_address && params.fb_address < v_fb_first_line_end_ptr)
			{
				const int x_offset = (params.fb_address - v->fb_address) / bpp;

				if (x_offset < params.fb_stride && v->height >= drawing_height)
				{
					/* Pretty certainly a pure render-to-X-offset. */
					WARN_LOG_ONCE(renderoffset, LOG_FrameBuf, "Rendering to framebuffer offset at %08x +%dx%d (stride %d)", v->fb_address, x_offset, 0, v->fb_stride);
					normal_vfb = v;
					gstate_c_set_cur_rt_offset(x_offset, 0);
					normal_vfb->width = MAX((int)normal_vfb->width, x_offset + drawing_width);
					/* To prevent the newSize code from being confused. */
					drawing_width += x_offset;
					break;
				}
			}
			else if (psp_compat_flags()->FramebufferAllowLargeVerticalOffset &&
				params.fb_address > v->fb_address && v->fb_stride > 0 && (params.fb_address - v->fb_address) % vfb_stride_in_bytes(v) == 0 &&
				params.fb_address != 0x04088000 && v->fb_address != 0x04000000)
			{
				/* Heuristic to avoid merging the main framebuffers. */

				/* Breath of Fire III relies on this to render the second framebuffer inside the first one. */

				y_offset = (params.fb_address - v->fb_address) / vfb_stride_in_bytes(v);
				if (y_offset <= v->bufferHeight)
				{
					/* note: v->height is misdetected as 256 instead of 272 here in tokimeki. Note that 272 is just the height of the upper part, it's supersampling vertically. */
					large_offset_vfb = v;
					break;
				}
			}
		}
	}

	vfb = NULL;

	if (large_offset_vfb)
	{
		/* These are prioritized over normal VFBs matches, to ensure things work even if the higher-address one
		 * is created first. Only enabled under compat flag. */
		vfb = large_offset_vfb;
		WARN_LOG_ONCE(tokimeki, LOG_FrameBuf, "Detected FBO at Y offset %d of %08x: %08x", y_offset, large_offset_vfb->fb_address, params.fb_address);
		gstate_c_set_cur_rt_offset(0, y_offset);
		vfb->height = MAX((int)vfb->height, y_offset + drawing_height);
		drawing_height += y_offset;
	}
	else if (normal_vfb)
	{
		vfb = normal_vfb;
		if (vfb->z_address == 0 && vfb->z_stride == 0 && params.z_stride != 0)
		{
			/* Got one that was created by create_ram_vfb(). Since it has no depth buffer,
			 * we just recreate it immediately. */
			resize_fbo(m, vfb, vfb->width, vfb->height, true, false);
		}

		/* Keep track, but this isn't really used. */
		vfb->z_stride = params.z_stride;
		/* Heuristic: In throughmode, a higher height could be used.  Let's avoid shrinking the buffer. */
		if (params.isModeThrough && (int)vfb->width <= params.fb_stride)
		{
			vfb->width = MAX((int)vfb->width, drawing_width);
			vfb->height = MAX((int)vfb->height, drawing_height);
		}
		else
		{
			vfb->width = drawing_width;
			vfb->height = drawing_height;
		}
	}

	if (vfb)
	{
		bool resized = false;

		if ((drawing_width != vfb->bufferWidth || drawing_height != vfb->bufferHeight))
		{
			/* Even if it's not newly wrong, if this is larger we need to resize up. */
			if (vfb->width > vfb->bufferWidth || vfb->height > vfb->bufferHeight)
			{
				resize_fbo(m, vfb, vfb->width, vfb->height, false, false);
				resized = true;
			}
			else if (vfb->newWidth != drawing_width || vfb->newHeight != drawing_height)
			{
				/* If it's newly wrong, or changing every frame, just keep track. */
				vfb->newWidth = drawing_width;
				vfb->newHeight = drawing_height;
				vfb->lastFrameNewSize = gpuStats.totals.numFlips;
			}
			else if (vfb->lastFrameNewSize + FBO_OLD_AGE < gpuStats.totals.numFlips)
			{
				/* Okay, it's changed for a while (and stayed that way.)  Let's start over.
				 * But only if we really need to, to avoid blinking. */
				bool needsRecreate = vfb->bufferWidth > params.fb_stride;

				needsRecreate = needsRecreate || vfb->newWidth > vfb->bufferWidth || vfb->newWidth * 2 < vfb->bufferWidth;
				needsRecreate = needsRecreate || vfb->newHeight > vfb->bufferHeight || vfb->newHeight * 2 < vfb->bufferHeight;

				/* Whether we resize or not, change the size parameters so we stop detecting a resize.
				 * It might be larger if all drawing has been in throughmode. */
				vfb->width = drawing_width;
				vfb->height = drawing_height;

				if (needsRecreate)
				{
					resize_fbo(m, vfb, vfb->width, vfb->height, true, false);
					resized = true;
					/* Let's discard this information, might be wrong now. */
					vfb->safeWidth = 0;
					vfb->safeHeight = 0;
				}
			}
		}
		else
		{
			/* It's not different, let's keep track of that too. */
			vfb->lastFrameNewSize = gpuStats.totals.numFlips;
		}

		if (!resized && vfb->renderScaleFactor == 1 && render_scale_for(m, vfb->width, vfb->height) != 1 && !should_download_color(vfb))
		{
			/* Might be time to change this framebuffer - have we used depth? */
			if ((vfb->usageFlags & FB_USAGE_COLOR_MIXED_DEPTH) && !psp_compat_flags()->ForceLowerResolutionForEffectsOn)
				resize_fbo(m, vfb, vfb->width, vfb->height, true, false);
		}
	}

	/* None found? Create one. */
	if (!vfb)
	{
		u32 colorByteSize;
		VirtualFramebuffer *previousRenderVfb;

		gstate_c.usingDepth = false; /* reset depth buffer tracking */

		vfb = new_vfb();
		vfb->fb_address = params.fb_address;
		vfb->fb_stride = params.fb_stride;
		vfb->z_address = params.z_address;
		vfb->z_stride = params.z_stride;

		/* The other width/height parameters are set in ResizeFramebufFBO below. */
		vfb->width = drawing_width;
		vfb->height = drawing_height;
		vfb->newWidth = drawing_width;
		vfb->newHeight = drawing_height;
		vfb->lastFrameNewSize = gpuStats.totals.numFlips;
		vfb->fb_format = params.fb_format;
		vfb->usageFlags = FB_USAGE_RENDER_COLOR;

		colorByteSize = vfb_byte_size(vfb, RASTER_COLOR);
		if (IsVRAMAddress(params.fb_address) && params.fb_address + colorByteSize > m->framebufColorRangeEnd)
			m->framebufColorRangeEnd = params.fb_address + colorByteSize;

		/* This is where we actually create the framebuffer. The true is "force".
		 * resize_fbo(m) makes this framebuffer current, so save first-frame
		 * data from the previous render target before the switch. */
		previousRenderVfb = m->currentRenderVfb;
		if (m->useBufferedRendering && previousRenderVfb)
			download_on_switch(m, previousRenderVfb);
		resize_fbo(m, vfb, drawing_width, drawing_height, true, false);
		render_target_created(m, vfb);

		/* Note that we do not even think about depth right now. That'll be handled
		 * on the first depth access, which will call fbm_set_depth_buffer(). */

		copy_to_color(m, vfb);
		vfb_color_updated(vfb, skipDrawReason);

		INFO_LOG(LOG_FrameBuf, "Creating FBO for %08x (z: %08x) : %d x %d x %s", vfb->fb_address, vfb->z_address, vfb->width, vfb->height, GeBufferFormatToString(vfb->fb_format));

		vfb->last_frame_render = gpuStats.totals.numFlips;
		m->frameLastFramebufUsed = gpuStats.totals.numFlips;
		RBUF_PUSH(m->vfbs, vfb);
		m->currentRenderVfb = vfb;

		/* Assume that if we're clearing right when switching to a new framebuffer, we don't need to upload. */
		if (m->useBufferedRendering && params.isDrawing && vfb->fb_stride > 0)
		{
			gpu_write_color(params.fb_address, colorByteSize);
			/* Alpha was already done by PerformWriteColorFromMemory. */
			fbm_write_stencil(m, params.fb_address, WRITE_STENCIL_IS_ZERO | WRITE_STENCIL_IGNORE_ALPHA);
		}

		m->currentFramebufferCopy = NULL;

		/* We already have it! */
	}
	else if (vfb != m->currentRenderVfb)
	{
		VirtualFramebuffer *prev;
		/* Use it as a render target. */
		DEBUG_LOG(LOG_FrameBuf, "Switching render target to FBO for %08x: %d x %d x %d ", vfb->fb_address, vfb->width, vfb->height, vfb->fb_format);
		vfb->usageFlags |= FB_USAGE_RENDER_COLOR;
		vfb->last_frame_render = gpuStats.totals.numFlips;
		m->frameLastFramebufUsed = gpuStats.totals.numFlips;
		vfb->dirtyAfterDisplay = true;
		if ((skipDrawReason & SKIPDRAW_SKIPFRAME) == 0)
			vfb->reallyDirtyAfterDisplay = true;

		prev = m->currentRenderVfb;
		m->currentRenderVfb = vfb;
		render_target_switched(m, prev, vfb, params.isClearingDepth);
		copy_to_color(m, vfb);
		gstate_c.usingDepth = false; /* reset depth buffer tracking */

		m->currentFramebufferCopy = NULL;
	}
	else
	{
		/* Something changed, but we still got the same framebuffer we were already rendering to.
		 * Might not be a lot to do here, we check in render_target_updated(). */
		vfb->last_frame_render = gpuStats.totals.numFlips;
		m->frameLastFramebufUsed = gpuStats.totals.numFlips;
		vfb->dirtyAfterDisplay = true;
		if ((skipDrawReason & SKIPDRAW_SKIPFRAME) == 0)
			vfb->reallyDirtyAfterDisplay = true;
		render_target_updated(vfb);
	}

	vfb->colorBindSeq = m->bindSeq++;

	ResolveVideoMemoryOwner(vfb);
	fbm_update_video(m, vfb);
	gstate_c.curRTWidth = vfb->width;
	gstate_c.curRTHeight = vfb->height;
	gstate_c.curRTRenderWidth = vfb->renderWidth;
	gstate_c.curRTRenderHeight = vfb->renderHeight;
	return vfb;
}

/* Called on the first use of depth in a render pass. */
void fbm_set_depth_buffer(framebuffer_manager_t *m, bool isClearingDepth)
{
	bool newlyUsingDepth;
	uint32_t boundDepthBuffer;
	uint32_t boundDepthStride;

	if (!m->currentRenderVfb)
		return;

	/* First time use of this framebuffer's depth buffer. */
	newlyUsingDepth = (m->currentRenderVfb->usageFlags & FB_USAGE_RENDER_DEPTH) == 0;
	m->currentRenderVfb->usageFlags |= FB_USAGE_RENDER_DEPTH;

	boundDepthBuffer = gstate_depth_buf_raw_address() | 0x04000000;
	boundDepthStride = gstate_depth_buf_stride();
	if (m->currentRenderVfb->z_address != boundDepthBuffer || m->currentRenderVfb->z_stride != boundDepthStride)
	{
		if (m->currentRenderVfb->fb_address == boundDepthBuffer)
		{
			/* Disallow setting depth buffer to the same address as the color buffer, usually means it's not used. */
			WARN_LOG_N_TIMES(z_reassign, 5, LOG_FrameBuf, "Ignoring color matching depth buffer at %08x", boundDepthBuffer);
			boundDepthBuffer = 0;
			boundDepthStride = 0;
		}
		WARN_LOG_N_TIMES(z_reassign, 5, LOG_FrameBuf, "Framebuffer at %08x/%d has switched associated depth buffer from %08x to %08x, updating.",
			m->currentRenderVfb->fb_address, m->currentRenderVfb->fb_stride, m->currentRenderVfb->z_address, boundDepthBuffer);

		/* Technically, here we should copy away the depth buffer to another framebuffer that uses that z_address, or maybe
		 * even write it back to RAM. However, this is rare. Silent Hill is one example, see #16126. */
		m->currentRenderVfb->z_address = boundDepthBuffer;
		/* Update the stride in case it changed. */
		m->currentRenderVfb->z_stride = boundDepthStride;
	}

	/* If this first draw call is anything other than a clear, "resolve" the depth buffer,
	 * by copying from any overlapping buffers with fresher content. */
	if (!isClearingDepth && m->useBufferedRendering)
	{
		copy_to_depth(m, m->currentRenderVfb);

		/* Need to upload the first line of depth buffers, for Burnout Dominator lens flares. See issue #11100 and comments to #16081.
		 * Might make this more generic and upload the whole depth buffer if we find it's needed for something. */
		if (newlyUsingDepth && m->draw->caps.fragmentShaderDepthWriteSupported)
		{
			/* Sanity check the depth buffer pointer. */
			if (IsValidRange(m->currentRenderVfb->z_address, m->currentRenderVfb->width * 2))
			{
				const u16 *src = (const u16 *)GetPointerUnchecked(m->currentRenderVfb->z_address);

				draw_pixels(m, m->currentRenderVfb, 0, 0, (const u8 *)src, GE_FORMAT_DEPTH16, m->currentRenderVfb->z_stride, m->currentRenderVfb->width, m->currentRenderVfb->height, RASTER_DEPTH, "Depth Upload");
			}
		}
	}

	m->currentRenderVfb->depthBindSeq = m->bindSeq++;
}

/* Not sure if it's more profitable to always do these copies with raster (which may screw up early-Z due to explicit depth buffer write)
 * or to use image copies when possible (which may make it easier for the driver to preserve early-Z, but on the other hand, will cost additional memory
 * bandwidth on tilers due to the load operation, which we might otherwise be able to skip). */
static void copy_to_depth(framebuffer_manager_t *m, VirtualFramebuffer *dest)
{
	VirtualFramebuffer *source = NULL;
	RasterChannel channel = RASTER_COLOR;
	int newest = 0;
	size_t i;

	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *src = m->vfbs[i];
		RasterChannel src_channel;

		if (src == dest)
			continue;
		if (src->fb_address == dest->z_address && src->fb_stride == dest->z_stride && src->fb_format == GE_FORMAT_565)
			src_channel = RASTER_COLOR;
		else if (src->z_address == dest->z_address && src->z_stride == dest->z_stride)
			src_channel = RASTER_DEPTH;
		else
			continue;
		if (vfb_bind_seq(src, src_channel) > dest->depthBindSeq && (!source || vfb_bind_seq(src, src_channel) >= newest))
		{
			source = src;
			channel = src_channel;
			newest = vfb_bind_seq(src, src_channel);
		}
	}

	if (source)
		draw_invalidate(m->draw);
	if (source && channel == RASTER_DEPTH)
	{
		blit_depth(m, source, dest, false);
		gpuStats.perFrame.numDepthCopies++;
		dest->last_frame_depth_updated = gpuStats.totals.numFlips;
	}
	else if (source && m->draw->caps.fragmentShaderDepthWriteSupported)
	{
		/* Tracking the depth swizzle state across multiple copies is not easy. */
		const Draw2DShader shader = psp_compat_flags()->DeswizzleDepth ? DRAW2D_565_TO_DEPTH_DESWIZZLE : DRAW2D_565_TO_DEPTH;

		gpuStats.perFrame.numReinterpretCopies++;
		source->usageFlags |= FB_USAGE_COLOR_MIXED_DEPTH;
		dest->usageFlags |= FB_USAGE_COLOR_MIXED_DEPTH;
		fbm_blit_raster(m, source->fbo, 0.0f, 0.0f, source->renderWidth, source->renderHeight,
			dest->fbo, 0.0f, 0.0f, source->renderWidth, source->renderHeight,
			false, dest->renderScaleFactor, draw2d_pipeline(&m->draw2D, shader), "565_to_depth");
	}

	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
}

static const char *reinterpretStrings[4][4] = {
	{
		"self_reinterpret_565",
		"reinterpret_565_to_5551",
		"reinterpret_565_to_4444",
		"reinterpret_565_to_8888",
	},
	{
		"reinterpret_5551_to_565",
		"self_reinterpret_5551",
		"reinterpret_5551_to_4444",
		"reinterpret_5551_to_8888",
	},
	{
		"reinterpret_4444_to_565",
		"reinterpret_4444_to_5551",
		"self_reinterpret_4444",
		"reinterpret_4444_to_8888",
	},
	{
		"reinterpret_8888_to_565",
		"reinterpret_8888_to_5551",
		"reinterpret_8888_to_4444",
		"self_reinterpret_8888",
	},
};

/* In the order of their binds */
static void add_source(framebuffer_manager_t *m, VirtualFramebuffer *vfb, int xOffset, int yOffset)
{
	CopySource source;
	size_t i;

	source.vfb = vfb;
	source.seq = vfb->colorBindSeq;
	source.xOffset = xOffset;
	source.yOffset = yOffset;
	i = RBUF_LEN(m->sources);
	RBUF_PUSH(m->sources, source);
	if (RBUF_LEN(m->sources) == i)
		return;
	for (; i > 0 && m->sources[i - 1].seq > source.seq; i--)
		m->sources[i] = m->sources[i - 1];
	m->sources[i] = source;
}

/* Call this after the target has been bound for rendering. For color, raster is probably always going to win over blits/copies. */
static void copy_to_color(framebuffer_manager_t *m, VirtualFramebuffer *dst)
{
	size_t i;
	bool tookActions;

	if (!m->useBufferedRendering)
		return;

	RBUF_CLEAR(m->sources);
	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *src = m->vfbs[i];

		/* Discard old and equal potential inputs. */
		if (src == dst || src->colorBindSeq < dst->colorBindSeq)
			continue;

		if (src->fb_address == dst->fb_address && src->fb_stride == dst->fb_stride)
		{
			/* Another render target at the exact same location but gotta be a different format or a different stride, otherwise
			 * it would be the same, and should have been detected in fbm_find_render_target(). */
			if (src->fb_format != dst->fb_format)
			{
				/* This will result in reinterpret later, if both formats are 16-bit. */
				add_source(m, src, 0, 0);
			}
			else
			{
				/* This shouldn't happen anymore. I think when it happened last, we still had
				 * lax stride checking when video was incoming, and a resize happened causing a duplicate. */
			}
		}
		else if (src->fb_stride == dst->fb_stride && src->fb_format == dst->fb_format)
		{
			u32 bytesPerPixel = BufferFormatBytesPerPixel(src->fb_format);

			u32 strideInBytes = src->fb_stride * bytesPerPixel; /* Same for both src and dest */

			u32 srcColorStart = src->fb_address;

			u32 dstColorStart = dst->fb_address;

			/* Initially we'll only allow pure horizontal and vertical overlap,
			 * to reduce the risk for false positives. We can allow diagonal overlap too if needed
			 * in the future. */

			/* Check for potential vertical overlap, like in Juiced 2. */
			int xOffset = 0;
			int yOffset = 0;

			if ((dstColorStart - srcColorStart) % strideInBytes == 0 && psp_compat_flags()->AllowLargeFBTextureOffsets)
			{
				/* Buffers are aligned. */
				yOffset = ((int)dstColorStart - (int)srcColorStart) / strideInBytes;
				if (yOffset <= -(int)src->height)
				{
					/* Not overlapping */
					continue;
				}
				else if (yOffset >= dst->height)
				{
					/* Not overlapping */
					continue;
				}
			}
			else
			{
				/* Buffers not stride-aligned - ignoring for now.
				 * This is where we'll add the horizontal offset for GoW. */
				continue;
			}
			add_source(m, src, xOffset, yOffset);
		}
		else if (src->fb_address == dst->fb_address && vfb_stride_in_bytes(src) == vfb_stride_in_bytes(dst))
		{
			if (src->fb_stride == dst->fb_stride * 2)
			{
				/* Reinterpret from 16-bit to 32-bit. */
				add_source(m, src, 0, 0);
			}
			else if (src->fb_stride * 2 == dst->fb_stride)
			{
				/* Reinterpret from 32-bit to 16-bit. */
				add_source(m, src, 0, 0);
			}
			else
			{
				/* 16-to-16 reinterpret, should have been caught above already. */
			}
		}
	}

	draw_invalidate(m->draw);

	tookActions = false;

	for (i = 0; i < RBUF_LEN(m->sources); i++)
	{
		const CopySource *source = &m->sources[i];
		VirtualFramebuffer *src = source->vfb;

		/* Copy a rectangle from the original to the new buffer.
		 * Yes, we mean to look at src->width/height for the dest rectangle. */

		int srcWidth = src->width * src->renderScaleFactor;
		int srcHeight = src->height * src->renderScaleFactor;
		int dstWidth = src->width * dst->renderScaleFactor;
		int dstHeight = src->height * dst->renderScaleFactor;

		int dstX1 = -source->xOffset * dst->renderScaleFactor;
		int dstY1 = -source->yOffset * dst->renderScaleFactor;
		int dstX2 = dstX1 + dstWidth;
		int dstY2 = dstY1 + dstHeight;

		const Draw2DPipeline *pipeline = NULL;
		const char *pass_name = "N/A";
		float scaleFactorX = 1.0f;

		if (src->fb_format == dst->fb_format)
		{
			gpuStats.perFrame.numColorCopies++;
			pipeline = draw2d_pipeline(&m->draw2D, DRAW2D_COPY_COLOR);
			pass_name = "copy_color";
		}
		else
		{
			if (psp_compat_flags()->BlueToAlpha)
				WARN_LOG_ONCE(bta, LOG_FrameBuf, "WARNING: Reinterpret encountered with BlueToAlpha on");

			/* Reinterpret! */
			WARN_LOG_N_TIMES(reint, 5, LOG_FrameBuf, "Reinterpret detected from %08x_%s to %08x_%s",
				src->fb_address, GeBufferFormatToString(src->fb_format),
				dst->fb_address, GeBufferFormatToString(dst->fb_format));

			pipeline = draw2d_reinterpret_pipeline(&m->draw2D, src->fb_format, dst->fb_format, &scaleFactorX);
			dstX1 *= scaleFactorX;
			dstX2 *= scaleFactorX;

			pass_name = reinterpretStrings[(int)src->fb_format][(int)dst->fb_format];

			gpuStats.perFrame.numReinterpretCopies++;
		}

		if (pipeline)
		{
			tookActions = true;
			/* OK we have the pipeline, now just do the blit. */
			fbm_blit_raster(m, src->fbo, 0.0f, 0.0f, srcWidth, srcHeight,
				dst->fbo, dstX1, dstY1, dstX2, dstY2, false, dst->renderScaleFactor, pipeline, pass_name);
		}

		if (scaleFactorX == 1.0f && dst->z_address == src->z_address && dst->z_stride == src->z_stride)
		{
			/* We should also copy the depth buffer in this case! */
			blit_depth(m, src, dst, true);
		}
	}

	if (m->currentRenderVfb && dst != m->currentRenderVfb && tookActions)
	{
		/* Will probably just change the name of the current renderpass, since one was started by the reinterpret itself. */
		draw_bind_target(m->draw, m->currentRenderVfb->fbo, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, "After Reinterpret");
	}

	gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
	texture_cache_forget_last(m->textureCache);
}

static void destroy_vfb(framebuffer_manager_t *m, VirtualFramebuffer *v)
{
	if (!ResolveVideoMemoryOwner(v))
	{
		ERROR_LOG(LOG_FrameBuf, "Could not preserve video buffer %08x during destruction", v->fb_address);
		DiscardVideoMemoryOwner(v);
	}
	/* Notify the texture cache of both the color and depth buffers. */
	texture_cache_framebuffer(m->textureCache, v, NOTIFY_FB_DESTROYED);
	if (v->fbo)
	{
		draw_release(v->fbo);
		v->fbo = NULL;
	}

	/* Wipe some pointers */
	m->currentFramebufferCopy = NULL;
	if (m->currentRenderVfb == v)
		m->currentRenderVfb = NULL;
	if (m->displayFramebuf == v)
		m->displayFramebuf = NULL;
	if (m->prevDisplayFramebuf == v)
		m->prevDisplayFramebuf = NULL;
	if (m->prevPrevDisplayFramebuf == v)
		m->prevPrevDisplayFramebuf = NULL;

	free(v);
}

static void blit_depth(framebuffer_manager_t *m, VirtualFramebuffer *src, VirtualFramebuffer *dst, bool allowSizeMismatch)
{
	/* Check that the depth address is even the same before actually blitting. */
	bool matchingDepthBuffer = src->z_address == dst->z_address && src->z_stride != 0 && dst->z_stride != 0;
	bool matchingSize = (src->width == dst->width || (src->width == 512 && dst->width == 480) || (src->width == 480 && dst->width == 512)) && src->height == dst->height;
	bool hasNewerDepth;
	bool useCopy;
	bool useBlit;
	bool useRaster;
	int w;
	int h;

	if (!matchingDepthBuffer || (!matchingSize && !allowSizeMismatch))
		return;

	/* Copy depth value from the previously bound framebuffer to the current one. */
	hasNewerDepth = src->last_frame_depth_render != 0 && src->last_frame_depth_render >= dst->last_frame_depth_updated;
	if (!src->fbo || !dst->fbo || !m->useBufferedRendering || !hasNewerDepth)
	{
		/* If depth wasn't updated, then we're at least "two degrees" away from the data.
		 * This is an optimization: it probably doesn't need to be copied in this case. */
		return;
	}

	useCopy = m->draw->caps.framebufferSeparateDepthCopySupported || (!m->draw->caps.framebufferDepthBlitSupported && m->draw->caps.framebufferCopySupported);
	useBlit = m->draw->caps.framebufferDepthBlitSupported;

	useRaster = m->draw->caps.fragmentShaderDepthWriteSupported && m->draw->caps.textureDepthSupported;

	if (src->fbo->multiSampleLevel > 0 && dst->fbo->multiSampleLevel > 0)
	{
		/* If multisampling, we want to copy depth properly so we get all the samples, to avoid aliased edges.
		 * Can be seen in the fire in Jeanne D'arc, for example. */
		if (useRaster && useCopy)
			useRaster = false;
	}

	w = MIN(src->renderWidth, dst->renderWidth);
	h = MIN(src->renderHeight, dst->renderHeight);

	/* Some GPUs can copy depth but only if stencil gets to come along for the ride. We only want to use this if there is no blit functionality. */
	if (useRaster)
	{
		fbm_blit_raster(m, src->fbo, 0, 0, w, h, dst->fbo, 0, 0, w, h, false, dst->renderScaleFactor, draw2d_pipeline(&m->draw2D, DRAW2D_COPY_DEPTH), "BlitDepthRaster");
	}
	else if (useCopy)
	{
		draw_copy_framebuffer(m->draw, src->fbo, 0, 0, dst->fbo, 0, 0, w, h, DRAW_ASPECT_DEPTH, "CopyFramebufferDepth");
		fbm_rebind(m, "After blit_depth");
	}
	else if (useBlit)
	{
		/* We'll accept whether we get a separate depth blit or not... */
		draw_blit_framebuffer(m->draw, src->fbo, 0, 0, w, h, dst->fbo, 0, 0, w, h, DRAW_ASPECT_DEPTH, FB_BLIT_NEAREST, "blit_depth");
		fbm_rebind(m, "After blit_depth");
	}

	draw_invalidate(m->draw);
}

static void render_target_created(framebuffer_manager_t *m, VirtualFramebuffer *vfb)
{
	if (!m->useBufferedRendering)
	{
		/* Let's ignore rendering to targets that have not (yet) been displayed. */
		gstate_c.skipDrawReason |= SKIPDRAW_NON_DISPLAYED_FB;
	}

	texture_cache_framebuffer(m->textureCache, vfb, NOTIFY_FB_CREATED);

	render_target_updated(vfb);
}

static void render_target_updated(VirtualFramebuffer *vfb)
{
	if (gstate_c.curRTWidth != vfb->width || gstate_c.curRTHeight != vfb->height)
		gstate_c_dirty(DIRTY_FRAMEBUFFER_DIM | DIRTY_VIEWPORTSCISSOR_STATE);
	if (gstate_c.curRTRenderWidth != vfb->renderWidth || gstate_c.curRTRenderHeight != vfb->renderHeight)
	{
		gstate_c_dirty(DIRTY_PROJMATRIX);
		gstate_c_dirty(DIRTY_FRAMEBUFFER_DIM);
	}
}

static void download_on_switch(framebuffer_manager_t *m, VirtualFramebuffer *vfb)
{
	if (vfb && vfb->safeWidth > 0 && vfb->safeHeight > 0 && !(vfb->usageFlags & FB_USAGE_FIRST_FRAME_SAVED) && !vfb->memoryUpdated)
	{
		/* Some games will draw to some memory once, and use it as a render-to-texture later.
		 * To support this, we save the first frame to memory when we have a safe w/h.
		 * Saving each frame would be slow. */

		if (readback_mode() == READBACK_ALL && !psp_compat_flags()->DisableFirstFrameReadback)
		{
			if (draw_draws_held(m->draw))
			{
				/* The read would wait for a pipeline state that is being made. It is not
				 * the frame's last word anyway: decimate(m) saves it once nothing is held. */
				vfb->usageFlags |= FB_USAGE_FIRST_FRAME_WAITS;
				return;
			}
			vfb->usageFlags &= ~FB_USAGE_FIRST_FRAME_WAITS;
			read_to_memory(m, vfb, 0, 0, vfb->safeWidth, vfb->safeHeight, RASTER_COLOR, DRAW_READBACK_BLOCK, "FirstFrame");
			vfb->usageFlags = (vfb->usageFlags | FB_USAGE_DOWNLOAD | FB_USAGE_FIRST_FRAME_SAVED) & ~FB_USAGE_DOWNLOAD_CLEAR;
			vfb->safeWidth = 0;
			vfb->safeHeight = 0;
		}
	}
}

static bool should_download_color(const VirtualFramebuffer *vfb)
{
	if (psp_compat_flags()->ForceEnableGPUReadback)
		return true;
	/* Dangan Ronpa hack */
	return psp_compat_flags()->Force04154000Download && vfb->fb_address == 0x04154000;
}

static bool should_download_depth(const VirtualFramebuffer *vfb)
{
	/* Download depth buffer if compat flag set (previously used for Syphon Filter lens flares, now used for nothing) */
	if (!psp_compat_flags()->ReadbackDepth || readback_mode() != READBACK_ALL)
		return false;
	return (vfb->usageFlags & FB_USAGE_RENDER_DEPTH) != 0 && vfb->width >= 480 && vfb->height >= 272;
}

static void render_target_switched(framebuffer_manager_t *m, VirtualFramebuffer *prevVfb, VirtualFramebuffer *vfb, bool isClearingDepth)
{
	if (prevVfb)
	{
		if (should_download_color(prevVfb) && !prevVfb->memoryUpdated)
		{
			/* NOTE: This path is ONLY for the Dangan Ronpa hack, see ShouldDownloadFramebufferColor */
			read_to_memory(m, prevVfb, 0, 0, prevVfb->width, prevVfb->height, RASTER_COLOR, DRAW_READBACK_OLD_DATA_OK, "CompatColor");
			prevVfb->usageFlags = (prevVfb->usageFlags | FB_USAGE_DOWNLOAD | FB_USAGE_FIRST_FRAME_SAVED) & ~FB_USAGE_DOWNLOAD_CLEAR;
		}
		else
		{
			download_on_switch(m, prevVfb);
		}

		if (should_download_depth(prevVfb))
			read_to_memory(m, prevVfb, 0, 0, prevVfb->width, prevVfb->height, RASTER_DEPTH, DRAW_READBACK_BLOCK, "CompatDepth");
	}

	texture_cache_forget_last(m->textureCache);

	if (m->useBufferedRendering)
	{
		if (vfb->fbo)
		{
			RenderPassInfo switchInfo;

			memset(&switchInfo, 0, sizeof(switchInfo));
			switchInfo.depth = DRAW_LOAD_KEEP;
			if (vfb->usageFlags & FB_USAGE_INVALIDATE_DEPTH)
			{
				switchInfo.depth = DRAW_LOAD_CLEAR;
				vfb->usageFlags &= ~FB_USAGE_INVALIDATE_DEPTH;
			}
			draw_bind_target_info(m->draw, vfb->fbo, &switchInfo, "FBSwitch");
		}
		else
		{
			/* This should only happen very briefly when toggling m->useBufferedRendering. */
			resize_fbo(m, vfb, vfb->width, vfb->height, true, false);
		}
	}
	else
	{
		if (vfb->fbo)
		{
			/* This should only happen very briefly when toggling m->useBufferedRendering. */
			texture_cache_framebuffer(m->textureCache, vfb, NOTIFY_FB_DESTROYED);
			draw_release(vfb->fbo);
			vfb->fbo = NULL;
		}

		/* Let's ignore rendering to targets that have not (yet) been displayed. */
		if (vfb->usageFlags & FB_USAGE_DISPLAYED_FRAMEBUFFER)
			gstate_c.skipDrawReason &= ~SKIPDRAW_NON_DISPLAYED_FB;
		else
			gstate_c.skipDrawReason |= SKIPDRAW_NON_DISPLAYED_FB;
	}
	texture_cache_framebuffer(m->textureCache, vfb, NOTIFY_FB_UPDATED);

	render_target_updated(vfb);
}

void fbm_wrote_pixels(framebuffer_manager_t *m, u32 addr, int size, int stride, GEBufferFormat fmt)
{
	/* Note: fbm_update_from_memory(m) is still called later.
	 * This is a special case where we have extra information prior to the invalidation,
	 * because it's called from sceJpeg, sceMpeg, scePsmf etc. */

	VirtualFramebuffer *vfb = resolve_vfb(m, addr, stride, fmt);

	if (vfb)
	{
		/* Let's count this as a "render".  This will also force us to use the correct format. */
		vfb->last_frame_render = gpuStats.totals.numFlips;
		vfb->colorBindSeq = m->bindSeq++;

		if (vfb->fb_stride < stride)
		{
			int bpp;

			INFO_LOG(LOG_FrameBuf, "Changing stride for %08x from %d to %d", addr, vfb->fb_stride, stride);
			bpp = BufferFormatBytesPerPixel(fmt);
			resize_fbo(m, vfb, stride, size / (bpp * stride), false, false);
			/* Resizing may change the viewport/etc. */
			gstate_c_dirty(DIRTY_VIEWPORTSCISSOR_STATE);
			vfb->fb_stride = stride;
			/* This might be a bit wider than necessary, but we'll redetect on next render. */
			vfb->width = stride;
		}
	}
}

static bool materialize_video(void *owner)
{
	VirtualFramebuffer *vfb = (VirtualFramebuffer *)owner;
	framebuffer_manager_t *manager = vfb->videoOwner;
	bool temporaryFrame;
	bool copied;

	if (!manager || !vfb->fbo || vfb->renderScaleFactor != 1)
		return false;
	temporaryFrame = draw_video_begin_access(manager->draw);
	flush_before_copy(manager);
	copied = draw_read_framebuffer(manager->draw, vfb->fbo, DRAW_ASPECT_COLOR, 0, 0, vfb->width, vfb->height, DATA_FORMAT_R8G8B8A8_UNORM, GetPointerWriteUnchecked(vfb->fb_address), vfb->fb_stride, DRAW_READBACK_BLOCK, "Video CPU access");
	if (!copied)
	{
		draw_video_end_access(manager->draw, temporaryFrame);
		return false;
	}
	++gpuStats.perFrame.numVideoReadbacks;
	vfb->videoCpuDirty = true;
	draw_invalidate(manager->draw);
	texture_cache_forget_last(manager->textureCache);
	fbm_rebind(manager, "Video CPU access");
	draw_video_end_access(manager->draw, temporaryFrame);
	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
	return true;
}

void fbm_update_video(framebuffer_manager_t *m, VirtualFramebuffer *vfb)
{
	if (!vfb || !vfb->videoCpuDirty)
		return;
	vfb->videoCpuDirty = false;
	++gpuStats.perFrame.numVideoCpuUpdates;
	draw_pixels(m, vfb, 0, 0, GetPointerUnchecked(vfb->fb_address), vfb->fb_format,
		vfb->fb_stride, vfb->width, vfb->height, RASTER_COLOR, "Video CPU update");
}

bool fbm_write_video(framebuffer_manager_t *m, u32 address, int stride, int width, int height, DrawTexture *texture)
{
	const bool linearVram = IsVRAMAddress(address) && !(address & 0x00200000);
	u32 size;
	VirtualFramebuffer *vfb;

	if (!texture || !m->useBufferedRendering || !CanDeferVideoMemory() || (!IsRAMAddress(address) && !linearVram) || width <= 0 || height <= 0 || stride < width || stride > 2048 || height > 2048)
		return false;
	size = (u32)stride * height * 4;
	if (!IsValidRange(address, size) || (linearVram && (uint64_t)video_memory_canonical(address) + size > 0x04200000))
		return false;
	vfb = resolve_vfb(m, address, stride, GE_FORMAT_8888);
	if (vfb && (vfb->renderScaleFactor != 1 || vfb->fb_stride != stride || vfb->height != height || vfb->width < width || vfb->width > stride))
		return false;
	if (vfb && vfb->videoOwner == m)
	{
		if (!PrepareVideoMemoryOverwrite(address, size))
			return false;
	}
	else if (!ResolveVideoMemory(address, size))
	{
		return false;
	}
	flush_before_copy(m);
	if (!vfb)
	{
		const int oldScale = m->renderScaleFactor;

		m->renderScaleFactor = 1;
		vfb = create_ram_vfb(m, address, width, height, stride, GE_FORMAT_8888, true);
		m->renderScaleFactor = oldScale;
		if (!vfb || !vfb->fbo)
			return false;
		/* Row padding remains in RAM; every pixel of this new framebuffer is overwritten. */
	}
	fbm_update_video(m, vfb);
	draw_bind_target(m->draw, vfb->fbo, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, "Video surface");
	set_viewport(m, 0, 0, vfb->renderWidth, vfb->renderHeight);
	draw_set_scissor(m->draw, 0, 0, vfb->renderWidth, vfb->renderHeight);
	draw_bind_texture_array(m->draw, 0, texture);
	draw_active_texture(m, 0, 0, width, height, vfb->width, height, 0, 0, 1, 1,
		false, false);
	vfb->videoOwner = m;
	vfb->last_frame_render = gpuStats.totals.numFlips;
	vfb->colorBindSeq = m->bindSeq++;
	vfb_color_updated(vfb, 0);
	texture_cache_framebuffer(m->textureCache, vfb, NOTIFY_FB_UPDATED);
	texture_cache_forget_last(m->textureCache);
	draw_invalidate(m->draw);
	fbm_rebind(m, "Video surface");
	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
	++gpuStats.perFrame.numVideoSurfaceWrites;
	if (!TrackVideoMemory(address, size, vfb, materialize_video))
		return materialize_video(vfb);
	return true;
}

void fbm_update_from_memory(framebuffer_manager_t *m, u32 addr)
{
	bool isDisplayBuf;
	size_t i;
	/* Take off the uncached flag from the address. Not to be confused with the start of VRAM. */
	addr &= 0x3FFFFFFF;
	if (IsVRAMAddress(addr))
		addr &= 0x041FFFFF;
	isDisplayBuf = addr == display_address(m->displayFramebuf) || addr == display_address(m->prevDisplayFramebuf);
	if (!IsValidAddress(m->displayFramebufPtr))
		return;

	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *vfb = m->vfbs[i];

		if (vfb->fb_address == addr)
		{
			flush_before_copy(m);

			if (m->useBufferedRendering && vfb->fbo)
			{
				GEBufferFormat fmt = vfb->fb_format;

				if (vfb->last_frame_render + 1 < gpuStats.totals.numFlips && isDisplayBuf)
				{
					/* If we're not rendering to it, format may be wrong.  Use m->displayFormat instead. */
					fmt = m->displayFormat;
				}
				draw_pixels(m, vfb, 0, 0, GetPointerUnchecked(addr), fmt, vfb->fb_stride, vfb->width, vfb->height, RASTER_COLOR, "UpdateFromMemory_DrawPixels");
				vfb_color_updated(vfb, gstate_c.skipDrawReason);
			}
			else
			{
				INFO_LOG(LOG_FrameBuf, "Invalidating FBO for %08x (%dx%d %s)", vfb->fb_address, vfb->width, vfb->height, GeBufferFormatToString(vfb->fb_format));
				destroy_vfb(m, vfb);
				RBUF_REMOVE(m->vfbs, i);
				i--;
			}
		}
	}

	fbm_rebind(m, "RebindFramebuffer - UpdateFromMemory");

	gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
}

/* Before the target is bound, and the texture made */
static void prepare_pixels(const u8 *pixels, GEBufferFormat format, int stride, int width, int height)
{
	if (height > 0)
		PrepareVideoMemoryPointer(pixels, ((height - 1) * stride + width) * BufferFormatBytesPerPixel(format));
}

static void draw_pixels(framebuffer_manager_t *m, VirtualFramebuffer *vfb, int dstX, int dstY, const u8 *srcPixels, GEBufferFormat srcPixelFormat, int srcStride, int width, int height, RasterChannel channel, const char *tag)
{
	float v0;
	float v1;
	bool linear;
	DrawTexture *pixelsTex;

	prepare_pixels(srcPixels, srcPixelFormat, srcStride, width, height);
	texture_cache_forget_last(m->textureCache);
	v0 = 0.0f;
	v1 = 1.0f;

	linear = false;
	if (m->useBufferedRendering && vfb)
	{
		if (vfb->fbo)
		{
			linear = channel != RASTER_DEPTH && !psp_compat_flags()->NearestFilteringOnFramebufferCreate;
			draw_bind_target(m->draw, vfb->fbo, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, tag);
			set_viewport(m, 0, 0, vfb->renderWidth, vfb->renderHeight);
			draw_set_scissor(m->draw, 0, 0, vfb->renderWidth, vfb->renderHeight);
		}
	}
	else
	{
		FRect rc;
		/* We are drawing directly to the back buffer so need to flip. */
		if (m->gl)
		{
			v0 = 1.0f;
			v1 = 0.0f;
		}
		linear = true;
		CalculateDisplayOutputRect(&rc, m->pixelWidth, m->pixelHeight);
		set_viewport(m, rc.x, rc.y, rc.w, rc.h);
		draw_set_scissor(m->draw, 0, 0, m->pixelWidth, m->pixelHeight);
	}

	if (channel == RASTER_DEPTH && vfb)
		vfb->usageFlags |= FB_USAGE_COLOR_MIXED_DEPTH;

	pixelsTex = fbm_pixel_texture(m, srcPixels, srcPixelFormat, srcStride, width, height);
	if (pixelsTex)
	{
		draw_bind_texture_array(m->draw, 0, pixelsTex);

		draw_active_texture(m, dstX, dstY, width, height,
			vfb ? vfb->bufferWidth : 480,
			vfb ? vfb->bufferHeight : 272,
			0.0f, v0, 1.0f, v1, linear, channel == RASTER_DEPTH);

		draw_invalidate(m->draw);
	}
	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
}

bool fbm_bind_as_texture(framebuffer_manager_t *m, int stage, VirtualFramebuffer *framebuffer, int flags, int layer)
{
	bool skipCopy;

	fbm_update_video(m, framebuffer);
	if (!framebuffer->fbo || !m->useBufferedRendering)
	{
		draw_bind_texture(m->draw, stage, NULL);
		gstate_c.skipDrawReason |= SKIPDRAW_BAD_FB_TEXTURE;
		return false;
	}

	/* m->currentRenderVfb will always be set when this is called, except from the GE debugger.
	 * Let's just not bother with the copy in that case. */
	skipCopy = !(flags & BINDFBCOLOR_MAY_COPY);

	/* Currently rendering to this framebuffer. Need to make a copy. */
	if (!skipCopy && framebuffer == m->currentRenderVfb)
	{
		DrawFramebuffer *renderCopy;
		/* Self-texturing, need a copy currently (some backends can potentially support it though). */
		WARN_LOG_ONCE(selfTextureCopy, LOG_G3D, "Attempting to texture from current render target (src=%08x / target=%08x / flags=%d), making a copy", framebuffer->fb_address, m->currentRenderVfb->fb_address, flags);
		if (m->currentFramebufferCopy && (flags & BINDFBCOLOR_UNCACHED) == 0)
		{
			/* We have a copy already that hasn't been invalidated, let's keep using it. */
			draw_bind_framebuffer_texture(m->draw, m->currentFramebufferCopy, stage, DRAW_ASPECT_COLOR, layer);
			return true;
		}

		/* There's a special case we can handle here, where the game is texturing from the same pixels being read, in order to
		 * implement a DST*DST blending function, which the PSP can't do. However on the PC we can absolutely do this! */
		if (psp_compat_flags()->DetectDestBlendSquared &&
			gstate_is_alpha_blend_enabled() && gstate_blend_eq() == GE_BLENDMODE_MUL_AND_ADD && gstate_blend_func_a() == GE_SRCBLEND_DSTCOLOR && gstate_blend_func_b() == GE_DSTBLEND_FIXB && gstate_fix_b() == 0x0 &&
			gstate_material_ambient_rgba() == 0xFFFFFFFF)
		{
			/* This is the pure DST*DST case, the SRC color is ignored.
			 * Used by Brave Story - New Traveller. This assumes that texture coordinates are set to match the framebuffer pixels - and to
			 * be able to make that assumption reasonably safely we use a compat flag to restrict it to that game.
			 * We can just override the blend mode. Let's set a state variable.
			 * We also just leave the last texture bound, ideally we should bind a placeholder here. */
			gstate_c.dstSquared = true;
			return true;
		}

		renderCopy = fbm_temp_fbo(m, TEMP_FBO_COPY, framebuffer->renderWidth, framebuffer->renderHeight);
		if (renderCopy)
		{
			VirtualFramebuffer copyInfo = *framebuffer;
			bool partial;

			copyInfo.fbo = renderCopy;

			partial = false;
			copy_for_texture(m, &copyInfo, framebuffer, flags, layer, &partial);
			fbm_rebind(m, "After BindFramebufferAsColorTexture");
			draw_bind_framebuffer_texture(m->draw, renderCopy, stage, DRAW_ASPECT_COLOR, layer);

			/* Only cache the copy if it wasn't a partial copy. */
			if (!partial && (flags & BINDFBCOLOR_UNCACHED) == 0)
				m->currentFramebufferCopy = renderCopy;
			gpuStats.perFrame.numCopiesForSelfTex++;
		}
		else
		{
			/* Failed to get temp FBO? Weird. */
			draw_bind_framebuffer_texture(m->draw, framebuffer->fbo, stage, DRAW_ASPECT_COLOR, layer);
		}
		return true;
	}
	else if (framebuffer != m->currentRenderVfb)
	{
		draw_bind_framebuffer_texture(m->draw, framebuffer->fbo, stage, DRAW_ASPECT_COLOR, layer);
		return true;
	}
	else
	{
		/* Here it's an error because for some reason skipCopy is true. That shouldn't really happen. */
		ERROR_LOG_ONCE(selfTextureFail, LOG_G3D, "Attempting to texture from target (src=%08x / target=%08x / flags=%d)", framebuffer->fb_address, m->currentRenderVfb->fb_address, flags);
		/* To do this safely in Vulkan, we need to use input attachments.
		 * Actually if the texture region and render regions don't overlap, this is safe, but we need
		 * to transition to GENERAL image layout which will take some trickery.
		 * Badness on D3D11 to bind the currently rendered-to framebuffer as a texture. */
		draw_bind_texture(m->draw, stage, NULL);
		gstate_c.skipDrawReason |= SKIPDRAW_BAD_FB_TEXTURE;
		return false;
	}
}

static void copy_for_texture(framebuffer_manager_t *m, VirtualFramebuffer *dst, VirtualFramebuffer *src, int flags, int layer, bool *partial)
{
	int x = 0;
	int y = 0;
	int w = src->drawnWidth;
	int h = src->drawnHeight;

	*partial = false;

	/* If max is not > min, we probably could not detect it.  Skip.
	 * See the vertex decoder, where this is updated. */
	if ((flags & BINDFBCOLOR_MAY_COPY_WITH_UV) == BINDFBCOLOR_MAY_COPY_WITH_UV && gstate_c.vertBounds.maxU > gstate_c.vertBounds.minU)
	{
		x = MAX(gstate_c.vertBounds.minU, (u16)0);
		y = MAX(gstate_c.vertBounds.minV, (u16)0);
		w = MIN(gstate_c.vertBounds.maxU, src->drawnWidth) - x;
		h = MIN(gstate_c.vertBounds.maxV, src->drawnHeight) - y;

		/* If we bound a framebuffer, apply the byte offset as pixels to the copy too. */
		if (flags & BINDFBCOLOR_APPLY_TEX_OFFSET)
		{
			x += gstate_c.curTextureXOffset;
			y += gstate_c.curTextureYOffset;
		}

		/* We'll have to reapply these next time since we cropped to UV. */
		gstate_c_dirty(DIRTY_TEXTURE_PARAMS);
	}

	if (x < src->drawnWidth && y < src->drawnHeight && w > 0 && h > 0)
	{
		if (x != 0 || y != 0 || w < src->drawnWidth || h < src->drawnHeight)
			*partial = true;
		blit(m, dst, x, y, src, x, y, w, h, 0, RASTER_COLOR, "CopyFBForColorTexture");
	}
}

/* Converts right into where the texture goes. False: it is to be copied as it is. */
static bool GenerateTexture(void *user, u8 *data, const u8 *initData, u32 w, u32 h, u32 d, u32 byteStride, u32 sliceByteStride)
{
	const PixelSource *src = (const PixelSource *)user;
	const u8 *srcPixels = src->pixels;
	const int srcStride = src->stride;
	const DataFormat texFormat = src->texFormat;
	const int width = (int)w, height = (int)h;
	int y;

	for (y = 0; y < height; y++)
	{
		const u16 *src16 = (const u16 *)srcPixels + srcStride * y;
		const u32 *src32 = (const u32 *)srcPixels + srcStride * y;
		u32 *dst = (u32 *)(data + byteStride * y);
		u16 *dst16 = (u16 *)(data + byteStride * y);
		u8 *dst8 = (u8 *)(data + byteStride * y);

		switch (src->format)
		{
		case GE_FORMAT_565:
			if (texFormat == DATA_FORMAT_B5G6R5_UNORM_PACK16)
				memcpy(dst16, src16, w * sizeof(uint16_t));
			else if (texFormat == DATA_FORMAT_R5G6B5_UNORM_PACK16)
				ConvertRGB565ToBGR565(dst16, src16, width); /* Fast! */
			else if (texFormat == DATA_FORMAT_B8G8R8A8_UNORM)
				ConvertRGB565ToBGRA8888(dst, src16, width);
			else
				ConvertRGB565ToRGBA8888(dst, src16, width);
			break;

		case GE_FORMAT_5551:
			if (texFormat == DATA_FORMAT_B8G8R8A8_UNORM)
				ConvertRGBA5551ToBGRA8888(dst, src16, width);
			else
				ConvertRGBA5551ToRGBA8888(dst, src16, width);
			break;

		case GE_FORMAT_4444:
			if (texFormat == DATA_FORMAT_B8G8R8A8_UNORM)
				ConvertRGBA4444ToBGRA8888(dst, src16, width);
			else
				ConvertRGBA4444ToRGBA8888(dst, src16, width);
			break;

		case GE_FORMAT_8888:
			if (texFormat == DATA_FORMAT_B8G8R8A8_UNORM)
				ConvertRGBA8888ToBGRA8888(dst, src32, width);
			/* This means use original pointer as-is.  May avoid or optimize a copy. */
			else if (srcStride == width)
				return false;
			else
				memcpy(dst, src32, width * 4);
			break;

		case GE_FORMAT_DEPTH16:
			/* One use of depth needs a swizzle that depends on the color format, but the only one there is so far
			 * (Burnout's lens flares, #11100) has the same pattern with either. */
			if (texFormat == DATA_FORMAT_R16_UNORM)
			{
				/* We just use this format straight. */
				memcpy(dst16, src16, w * 2);
			}
			else if (texFormat == DATA_FORMAT_R8_UNORM)
			{
				int x;
				/* We fall back to R8_UNORM. Precision is enough for most cases of depth clearing and initialization we've seen,
				 * but hardly ideal. */
				for (x = 0; x < width; x++)
					dst8[x] = src16[x] >> 8;
			}
			break;

		case GE_FORMAT_INVALID:
		case GE_FORMAT_CLUT8:
			/* Bad */
			break;
		}
	}
	return true;
}

DrawTexture *fbm_pixel_texture(framebuffer_manager_t *m, const u8 *srcPixels, GEBufferFormat srcPixelFormat, int srcStride, int width, int height)
{
	int bpp = BufferFormatBytesPerPixel(srcPixelFormat);
	int srcStrideInBytes = srcStride * bpp;
	int widthInBytes = width * bpp;

	/* Compute hash of contents. */
	uint64_t imageHash;
	DataFormat texFormat;
	PixelSource generateTexture;
	int frameNumber;
	size_t i;
	TextureDesc desc;
	DrawPixelsEntry entry;
	DrawTexture *tex;

	if (widthInBytes == srcStrideInBytes)
	{
		imageHash = xxh3_64(srcPixels, widthInBytes * height, 0);
	}
	else
	{
		xxh3_state_t hashState;
		int y;

		xxh3_reset(&hashState, 0);
		for (y = 0; y < height; y++)
			xxh3_update(&hashState, srcPixels + srcStrideInBytes * y, widthInBytes);
		imageHash = xxh3_digest(&hashState);
	}

	texFormat = DATA_FORMAT_R8G8B8A8_UNORM;

	if (srcPixelFormat == GE_FORMAT_DEPTH16)
	{
		if ((draw_format_support(m->draw, DATA_FORMAT_R16_UNORM) & FMT_TEXTURE) != 0)
		{
			texFormat = DATA_FORMAT_R16_UNORM;
		}
		else if ((draw_format_support(m->draw, DATA_FORMAT_R8_UNORM) & FMT_TEXTURE) != 0)
		{
			/* This could be improved by using specific draw shaders to pack full precision in two channels.
			 * However, not really worth the trouble until we find a game that requires it. */
			texFormat = DATA_FORMAT_R8_UNORM;
		}
		else
		{
			/* No usable single channel format. Can't be bothered. */
			return NULL;
		}
	}
	else if (srcPixelFormat == GE_FORMAT_565)
	{
		/* Check for supported matching formats.
		 * This mainly benefits the redundant copies in God of War on low-end platforms. */
		if ((draw_format_support(m->draw, DATA_FORMAT_B5G6R5_UNORM_PACK16) & FMT_TEXTURE) != 0)
			texFormat = DATA_FORMAT_B5G6R5_UNORM_PACK16;
		else if ((draw_format_support(m->draw, DATA_FORMAT_R5G6B5_UNORM_PACK16) & FMT_TEXTURE) != 0)
			texFormat = DATA_FORMAT_R5G6B5_UNORM_PACK16;
	}

	generateTexture.pixels = srcPixels;
	generateTexture.stride = srcStride;
	generateTexture.format = srcPixelFormat;
	generateTexture.texFormat = texFormat;

	frameNumber = m->draw->frameCount;

	/* First look for an exact match (including contents hash) that we can re-use. */
	for (i = 0; i < RBUF_LEN(m->drawPixels); i++)
	{
		DrawPixelsEntry *iter = &m->drawPixels[i];

		if (iter->contentsHash == imageHash && iter->tex->width == width && iter->tex->height == height && iter->tex->format == texFormat)
		{
			iter->frameNumber = frameNumber;
			gpuStats.perFrame.numCachedUploads++;
			return iter->tex;
		}
	}

	/* Then, look for an alternative one that's not been used recently that we can overwrite. */
	for (i = 0; i < RBUF_LEN(m->drawPixels); i++)
	{
		DrawPixelsEntry *iter = &m->drawPixels[i];

		if (iter->frameNumber >= frameNumber - 3 || iter->tex->width != width || iter->tex->height != height || iter->tex->format != texFormat)
			continue;

		/* OK, current one seems good, let's use it (and mark it used). */
		gpuStats.perFrame.numUploads++;
		draw_update_texture(m->draw, iter->tex, &srcPixels, 1, GenerateTexture, (void *)&generateTexture);
		/* NOTE: numFlips is no good - this is called every frame when paused sometimes! */
		iter->frameNumber = frameNumber;
		/* We need to update the hash for future matching. */
		iter->contentsHash = imageHash;
		return iter->tex;
	}

	/* Note: For depth, we create an R16_UNORM texture, that'll be just fine for uploading depth through a shader,
	 * and likely more efficient. */
	memset(&desc, 0, sizeof(desc));
	desc.type = DRAW_TEX_LINEAR2D;
	desc.format = texFormat;
	desc.width = width;
	desc.height = height;
	desc.depth = 1;
	desc.mipLevels = 1;
	desc.tag = "DrawPixels";
	desc.initData = &srcPixels;
	desc.numInitData = 1;
	desc.initDataCallback = GenerateTexture;
	desc.initDataUser = (void *)&generateTexture;

	/* Hot Shots Golf (#12355) does tons of these in a frame in some situations! So creating textures
	 * better be fast. So does God of War, a lot of the time, a bit unclear what it's doing. */
	tex = draw_create_texture(m->draw, &desc);
	if (!tex)
	{
		ERROR_LOG(LOG_G3D, "Failed to create DrawPixels texture");
		return NULL;
	}
	/* We don't need to count here, already counted by numUploads by the caller. */

	entry.tex = tex;
	entry.contentsHash = imageHash;
	entry.frameNumber = frameNumber;
	RBUF_PUSH(m->drawPixels, entry);
	gpuStats.perFrame.numUploads++;
	return tex;
}

/* This is internal, called from CopyDisplayToOutput. */
static bool draw_memory_to_output(framebuffer_manager_t *m, const u8 *srcPixels, int srcStride, GEBufferFormat srcPixelFormat)
{
	DrawTexture *pixelsTex;
	int flags;

	prepare_pixels(srcPixels, srcPixelFormat, srcStride, 480, 272);
	texture_cache_forget_last(m->textureCache);

	/* Upload exactly the displayed 480x272, so that filtering clamp at the edge of the
	 * image instead of pulling in what's past it in memory - often garbage, like when this is video. */
	pixelsTex = fbm_pixel_texture(m, srcPixels, srcPixelFormat, srcStride, 480, 272);
	if (!pixelsTex)
		return false;

	flags = 0;
	if (m->gl)
		flags |= PRESENT_FLIPPED;

	presentation_source_texture(&m->presentation, pixelsTex);
	presentation_prepare(&m->presentation, flags, 0.0f, 0.0f, 1.0f, 1.0f);
	if (!m->useBufferedRendering)
		presentation_copy_to_output(&m->presentation);

	/* The presentation sets all kinds of state, we can't rely on anything. */
	gstate_c_dirty(DIRTY_ALL);

	m->currentFramebufferCopy = NULL;
	m->currentRenderVfb = NULL;
	return true;
}

static void set_viewport(framebuffer_manager_t *m, int x, int y, int w, int h)
{
	DrawViewport viewport;

	viewport.TopLeftX = (float)x;
	viewport.TopLeftY = (float)y;
	viewport.Width = (float)w;
	viewport.Height = (float)h;
	viewport.MinDepth = 0.0f;
	viewport.MaxDepth = 1.0f;
	draw_set_viewport(m->draw, &viewport);
}

void fbm_show_display(framebuffer_manager_t *m)
{
	/* The presentation sets all kinds of state, we can't rely on anything. */
	gstate_c_dirty(DIRTY_ALL);
	m->currentFramebufferCopy = NULL;
	m->currentRenderVfb = NULL;
	if (m->useBufferedRendering)
		presentation_copy_to_output(&m->presentation);
	else
		m->presentation.presented = true;
}

/* A game that has drawn nothing for this many pictures has something else in that memory. */
#define LOST_FRAMEBUFFER_PICTURES 8

/* The game shows a framebuffer whose picture a load lost: memory only has what was there before
 * it was drawn. Better is one of the buffers it shows that it has drawn since, which is the next
 * picture, and else the last one shown (then this returns null, with true.) */
static bool replace_lost(framebuffer_manager_t *m, u32 addr, VirtualFramebuffer **vfb)
{
	bool lost = false;
	size_t j;
	size_t i;

	for (j = 0; j < RBUF_LEN(m->lost); j++)
	{
		const LostFramebuffer *fb = &m->lost[j];

		lost = lost || (fb->addr == addr && fb->stride == m->displayStride && fb->format == m->displayFormat);
	}
	if (!lost)
		return false;
	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *v = m->vfbs[i];
		bool shown = false;

		if (v->fb_stride != m->displayStride || v->fb_format != m->displayFormat || v->height < 272 || !v->fbo)
			continue;
		for (j = 0; j < RBUF_LEN(m->lost); j++)
			shown = shown || (m->lost[j].addr == v->fb_address && m->lost[j].displayed);
		if (shown && (!*vfb || v->colorBindSeq > (*vfb)->colorBindSeq))
			*vfb = v;
	}
	return *vfb || m->presentation.texture || m->presentation.framebuffer;
}

void fbm_set_lost(framebuffer_manager_t *m, const LostFramebuffer *lost, size_t count)
{
	size_t i;

	RBUF_CLEAR(m->lost);
	for (i = 0; i < count; i++)
		RBUF_PUSH(m->lost, lost[i]);
}

void fbm_prepare_display(framebuffer_manager_t *m, bool reallyDirty)
{
	size_t i;
	u32 offsetX;
	u32 offsetY;
	u32 fbaddr;
	VirtualFramebuffer *vfb;
	bool dirtyAfterDisplay;
	bool reallyDirtyAfterDisplay;

	download_on_switch(m, m->currentRenderVfb);

	for (i = 0; i < RBUF_LEN(m->lost); i++)
	{
		if (++m->lost[i].age > LOST_FRAMEBUFFER_PICTURES)
		{
			RBUF_REMOVE(m->lost, i);
			i--;
		}
	}

	if (m->displayFramebufPtr == 0)
	{
		DEBUG_LOG(LOG_FrameBuf, "Display disabled, displaying only black");
		/* No framebuffer to display! Clear to black. */
		presentation_source_blank(&m->presentation);
		return;
	}

	offsetX = 0;
	offsetY = 0;

	/* If it's not really dirty, we're probably frameskipping.  Use the last working one. */
	fbaddr = reallyDirty ? m->displayFramebufPtr : m->prevDisplayFramebufPtr;
	m->prevDisplayFramebufPtr = fbaddr;

	vfb = resolve_vfb(m, fbaddr, m->displayStride, m->displayFormat);
	if (!vfb)
	{
		/* Let's search for a framebuf within this range. Note that we also look for
		 * "framebuffers" sitting in RAM (created from block transfer or similar) so we only take off the kernel
		 * and uncached bits of the address when comparing. */
		const u32 addr = fbaddr;

		for (i = 0; i < RBUF_LEN(m->vfbs); i++)
		{
			VirtualFramebuffer *v = m->vfbs[i];
			const u32 v_addr = v->fb_address;
			const u32 v_size = vfb_byte_size(v, RASTER_COLOR);

			if (v->fb_format != m->displayFormat || v->fb_stride != m->displayStride)
			{
				/* Displaying a buffer of the wrong format or stride is nonsense, ignore it. */
				continue;
			}

			if (addr >= v_addr && addr < v_addr + v_size)
			{
				const u32 dstBpp = BufferFormatBytesPerPixel(v->fb_format);
				const u32 v_offsetX = ((addr - v_addr) / dstBpp) % v->fb_stride;
				const u32 v_offsetY = ((addr - v_addr) / dstBpp) / v->fb_stride;
				/* We have enough space there for the display, right? */
				if (v_offsetX + 480 > (u32)v->fb_stride || (u32)v->bufferHeight < v_offsetY + 272)
					continue;
				/* Check for the closest one. */
				if (offsetY == 0 || offsetY > v_offsetY)
				{
					offsetX = v_offsetX;
					offsetY = v_offsetY;
					vfb = v;
				}
			}
		}

		if (vfb)
		{
			/* Okay, we found one above.
			 * Log should be "Displaying from framebuf" but not worth changing the report. */
			DEBUG_LOG(LOG_FrameBuf, "Rendering from framebuf with offset %08x -> %08x+%dx%d", addr, vfb->fb_address, offsetX, offsetY);
		}
	}

	/* Reject too-tiny framebuffers to display (Godfather, see issue #16915). */
	if (vfb && vfb->height < 64)
		vfb = NULL;

	dirtyAfterDisplay = false;
	reallyDirtyAfterDisplay = false;
	if (!vfb && replace_lost(m, fbaddr, &vfb))
	{
		if (!vfb)
			return;
		/* It is still to be shown in its turn. */
		offsetX = offsetY = 0;
		dirtyAfterDisplay = vfb->dirtyAfterDisplay;
		reallyDirtyAfterDisplay = vfb->reallyDirtyAfterDisplay;
	}

	if (!vfb)
	{
		if (IsValidAddress(fbaddr))
		{
			/* The game is displaying something directly from RAM. In GTA, it's decoded video.
			 * If successful, the picture is there. */
			if (!draw_memory_to_output(m, GetPointerUnchecked(fbaddr), m->displayStride, m->displayFormat))
			{
				/* No framebuffer to display! Clear to black. */
				presentation_source_blank(&m->presentation);
			}
		}
		else
		{
			DEBUG_LOG(LOG_FrameBuf, "Found no FBO to display! displayFBPtr = %08x", fbaddr);
			/* No framebuffer to display! Clear to black. */
			gstate_c_dirty(DIRTY_VIEWPORTSCISSOR_STATE);
			/* No framebuffer to display! Clear to black. */
			presentation_source_blank(&m->presentation);
		}
		return;
	}

	fbm_update_video(m, vfb);
	vfb->usageFlags |= FB_USAGE_DISPLAYED_FRAMEBUFFER;
	vfb->last_frame_displayed = gpuStats.totals.numFlips;
	vfb->dirtyAfterDisplay = dirtyAfterDisplay;
	vfb->reallyDirtyAfterDisplay = reallyDirtyAfterDisplay;

	if (m->prevDisplayFramebuf != m->displayFramebuf)
		m->prevPrevDisplayFramebuf = m->prevDisplayFramebuf;
	if (m->displayFramebuf != vfb)
		m->prevDisplayFramebuf = m->displayFramebuf;
	m->displayFramebuf = vfb;

	if (vfb->fbo)
	{
		float u0;
		float v0;
		float u1;
		float v1;
		int flags;

		DEBUG_LOG(LOG_FrameBuf, "Displaying FBO %08x", vfb->fb_address);

		u0 = offsetX / (float)vfb->bufferWidth;
		v0 = offsetY / (float)vfb->bufferHeight;
		u1 = (480.0f + offsetX) / (float)vfb->bufferWidth;
		v1 = (272.0f + offsetY) / (float)vfb->bufferHeight;

		texture_cache_forget_last(m->textureCache);

		flags = 0;
		if (m->gl)
			flags |= PRESENT_FLIPPED;

		presentation_source_framebuffer(&m->presentation, vfb->fbo);
		presentation_prepare(&m->presentation, flags, u0, v0, u1, v1);

		if (tu_active() && m->drawEngine)
		{
			/* The picture goes out pixel for pixel: the vectors and the depth are of the same pixels. */
			const int scale = vfb->renderScaleFactor;
			tu_frame_t motion;

			if (m->pixelWidth == 480 * scale && m->pixelHeight == 272 * scale &&
				tu_resolve(vfb->fb_address, scale, offsetX * scale, offsetY * scale, 480 * scale, 272 * scale, &motion))
				draw_engine_motion_vectors(m->drawEngine, vfb->fbo, &motion);
		}
	}
}

static void release_replaced(framebuffer_manager_t *m)
{
	size_t i;

	for (i = 0; i < RBUF_LEN(m->fbosToDelete); i++)
		draw_release(m->fbosToDelete[i]);
	RBUF_CLEAR(m->fbosToDelete);
}

static void decimate(framebuffer_manager_t *m)
{
	bool persistentFramebuffers;
	size_t i;

	m->currentFramebufferCopy = NULL;
	m->currentRenderVfb = NULL;

	release_replaced(m);

	persistentFramebuffers = psp_compat_flags()->PersistentFramebuffers;

	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *vfb = m->vfbs[i];
		int age = m->frameLastFramebufUsed - MAX(vfb->last_frame_render, vfb->last_frame_used);

		if (vfb->usageFlags & FB_USAGE_FIRST_FRAME_WAITS)
			download_on_switch(m, vfb);

		if (should_download_color(vfb) && age == 0 && !vfb->memoryUpdated)
		{
			read_to_memory(m, vfb, 0, 0, vfb->width, vfb->height, RASTER_COLOR, DRAW_READBACK_BLOCK, "FramebufferDownload");
			vfb->usageFlags = (vfb->usageFlags | FB_USAGE_DOWNLOAD | FB_USAGE_FIRST_FRAME_SAVED) & ~FB_USAGE_DOWNLOAD_CLEAR;
		}

		/* Let's also "decimate" the usageFlags. */
		update_usage(m, vfb);

		if (vfb != m->displayFramebuf && vfb != m->prevDisplayFramebuf && vfb != m->prevPrevDisplayFramebuf)
		{
			if (age > FBO_OLD_AGE && !persistentFramebuffers)
			{
				INFO_LOG(LOG_FrameBuf, "Decimating FBO for %08x (%ix%i %s), age %i", vfb->fb_address, vfb->width, vfb->height, GeBufferFormatToString(vfb->fb_format), age);
				destroy_vfb(m, vfb);
				RBUF_REMOVE(m->vfbs, i);
				i--;
			}
		}
	}

	for (i = 0; i < RBUF_LEN(m->tempFBOs); i++)
	{
		if (m->frameLastFramebufUsed - m->tempFBOs[i].last_frame_used > FBO_OLD_AGE && !persistentFramebuffers)
		{
			draw_release(m->tempFBOs[i].fbo);
			RBUF_REMOVE(m->tempFBOs, i);
			i--;
		}
	}

	/* Do the same for ReadFramebuffersToMemory's VFBs */
	for (i = 0; i < RBUF_LEN(m->bvfbs); i++)
	{
		VirtualFramebuffer *vfb = m->bvfbs[i];
		int age = m->frameLastFramebufUsed - vfb->last_frame_render;

		if (age > FBO_OLD_AGE && !persistentFramebuffers)
		{
			INFO_LOG(LOG_FrameBuf, "Decimating FBO for %08x (%dx%d %s), age %i", vfb->fb_address, vfb->width, vfb->height, GeBufferFormatToString(vfb->fb_format), age);
			destroy_vfb(m, vfb);
			RBUF_REMOVE(m->bvfbs, i);
			i--;
		}
	}

	for (i = 0; i < RBUF_LEN(m->drawPixels); i++)
	{
		/* A few are kept for a picture that only changes now and then. */
		if (m->draw->frameCount - m->drawPixels[i].frameNumber > (RBUF_LEN(m->drawPixels) > 4 ? 10 : 600))
		{
			draw_release(m->drawPixels[i].tex);
			RBUF_REMOVE(m->drawPixels, i);
			i--;
		}
	}
}

/* A framebuffer that the device has no textures large enough for at the scale of the others gets less. */
static int render_scale_for(framebuffer_manager_t *m, int width, int height)
{
	const int largest = (int)m->draw->caps.maxTextureSize;
	int scale = m->renderScaleFactor;

	while (largest > 0 && scale > 1 && MAX(width, height) * scale > largest)
		scale--;
	return scale;
}

/* Requires width/height to be set already. */
static void resize_fbo(framebuffer_manager_t *m, VirtualFramebuffer *vfb, int w, int h, bool force, bool skipCopy)
{
	VirtualFramebuffer old;
	int oldWidth;
	int oldHeight;
	bool force1x;
	bool creating;
	char tag[128];

	ResolveVideoMemoryOwner(vfb);
	fbm_update_video(m, vfb);
	old = *vfb;

	oldWidth = vfb->bufferWidth;
	oldHeight = vfb->bufferHeight;

	if (force)
	{
		vfb->bufferWidth = w;
		vfb->bufferHeight = h;
	}
	else
	{
		if (vfb->bufferWidth >= w && vfb->bufferHeight >= h)
			return;

		/* In case it gets thin and wide, don't resize down either side. */
		vfb->bufferWidth = MAX((int)vfb->bufferWidth, w);
		vfb->bufferHeight = MAX((int)vfb->bufferHeight, h);
	}

	force1x = false;
	switch (m->bloomHack)
	{
	case 1:
		force1x = vfb->bufferWidth <= 128 || vfb->bufferHeight <= 64;
		break;
	case 2:
		force1x = vfb->bufferWidth <= 256 || vfb->bufferHeight <= 128;
		break;
	case 3:
		force1x = vfb->bufferWidth < 480 || vfb->bufferWidth > 800 || vfb->bufferHeight < 272; /* GOW uses 864x272 */
		break;
	}

	if ((vfb->usageFlags & FB_USAGE_COLOR_MIXED_DEPTH) && !psp_compat_flags()->ForceLowerResolutionForEffectsOn)
		force1x = false;
	if (psp_compat_flags()->Force04154000Download && vfb->fb_address == 0x04154000)
		force1x = true;

	if (force1x && g_Config.iInternalResolution != 1)
	{
		vfb->renderScaleFactor = 1;
		vfb->renderWidth = vfb->bufferWidth;
		vfb->renderHeight = vfb->bufferHeight;
	}
	else
	{
		vfb->renderScaleFactor = render_scale_for(m, vfb->bufferWidth, vfb->bufferHeight);
		vfb->renderWidth = (u16)(vfb->bufferWidth * vfb->renderScaleFactor);
		vfb->renderHeight = (u16)(vfb->bufferHeight * vfb->renderScaleFactor);
	}

	creating = old.bufferWidth == 0;
	if (creating)
		INFO_LOG(LOG_FrameBuf, "Creating %s FBO at %08x/%08x stride=%d %dx%d (force=%d)", GeBufferFormatToString(vfb->fb_format), vfb->fb_address, vfb->z_address, vfb->fb_stride, vfb->bufferWidth, vfb->bufferHeight, (int)force);
	else
		INFO_LOG(LOG_FrameBuf, "Resizing %s FBO at %08x/%08x stride=%d from %dx%d to %dx%d (force=%d, skipCopy=%d)", GeBufferFormatToString(vfb->fb_format), vfb->fb_address, vfb->z_address, vfb->fb_stride, old.bufferWidth, old.bufferHeight, vfb->bufferWidth, vfb->bufferHeight, (int)force, (int)skipCopy);

	/* During hardware rendering, we always render at full color depth even if the game wouldn't on real hardware.
	 * It's not worth the trouble trying to support lower bit-depth rendering, just
	 * more cases to test that nobody will ever use. */

	texture_cache_forget_last(m->textureCache);

	if (!m->useBufferedRendering)
	{
		if (vfb->fbo)
		{
			draw_release(vfb->fbo);
			vfb->fbo = NULL;
		}
		return;
	}
	if (!old.fbo && vfb->last_frame_failed != 0 && gpuStats.totals.numFlips - vfb->last_frame_failed < 63)
	{
		/* Don't constantly retry FBOs which failed to create. */
		return;
	}

	/* Probably redundant */
	gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);

	FormatFramebufferName(vfb, tag, sizeof(tag));

	gpuStats.perFrame.numFBOsCreated++;

	vfb->fbo = draw_new_framebuffer(m->draw, vfb->renderWidth, vfb->renderHeight, layers(), m->msaaLevel, true, tag);
	if (old.fbo)
	{
		INFO_LOG(LOG_FrameBuf, "Resizing FBO for %08x : %dx%dx%s", vfb->fb_address, w, h, GeBufferFormatToString(vfb->fb_format));
		if (vfb->fbo)
		{
			draw_bind_target(m->draw, vfb->fbo, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, "ResizeFramebufFBO");
			if (!skipCopy)
				blit(m, vfb, 0, 0, &old, 0, 0, MIN((u16)oldWidth, MIN(vfb->bufferWidth, vfb->width)), MIN((u16)oldHeight, MIN(vfb->height, vfb->bufferHeight)), 0, RASTER_COLOR, "BlitColor_ResizeFramebufFBO");
			if (vfb->usageFlags & FB_USAGE_RENDER_DEPTH)
				blit(m, vfb, 0, 0, &old, 0, 0, MIN((u16)oldWidth, MIN(vfb->bufferWidth, vfb->width)), MIN((u16)oldHeight, MIN(vfb->height, vfb->bufferHeight)), 0, RASTER_DEPTH, "BlitDepth_ResizeFramebufFBO");
		}
		RBUF_PUSH(m->fbosToDelete, old.fbo);
		draw_bind_target(m->draw, vfb->fbo, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, "ResizeFramebufFBO");
	}
	else
	{
		draw_bind_target(m->draw, vfb->fbo, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, "ResizeFramebufFBO");
	}
	m->currentFramebufferCopy = NULL;
	m->currentRenderVfb = vfb;

	if (!vfb->fbo)
	{
		ERROR_LOG(LOG_FrameBuf, "Error creating FBO during resize! %dx%d", vfb->renderWidth, vfb->renderHeight);
		vfb->last_frame_failed = gpuStats.totals.numFlips;
	}
}

typedef struct CopyCandidate
{
	VirtualFramebuffer *vfb;
	int y;
	int h;
} CopyCandidate;

/* Lower offsets come first, then what was bound last. */
static void consider(CopyCandidate *best, int *count, VirtualFramebuffer *vfb, int y, int h, RasterChannel channel)
{
	(*count)++;
	if (best->vfb && y >= best->y && vfb_bind_seq(vfb, channel) <= vfb_bind_seq(best->vfb, channel))
		return;
	best->vfb = vfb;
	best->y = y;
	best->h = h;
}

/* This is called from detected memcopies and framebuffer initialization from VRAM. Not block transfers.
 * Also with specialized flags from some replacement functions. Only those will currently request depth copies!
 * NOTE: This is very tricky because there's no information about color depth here, so we'll have to make guesses
 * about what underlying framebuffer is the most likely to be the relevant ones. For src, we can probably prioritize recent
 * ones. For dst, less clear.
 * Source address, stride and height reach us as independent GE registers, so the span a copy is
 * about to read has to be checked against what's actually mapped. The upload paths below took
 * an unchecked pointer and trusted the height. Returns how many rows are safe to read. */
static int ClampCopyRows(u32 srcAddr, int strideInBytes, int height, const char *tag)
{
	u32 needed;
	int rows;

	if (height <= 0 || strideInBytes <= 0)
		return 0;
	needed = (u32)height * (u32)strideInBytes;
	if (IsValidRange(srcAddr, needed))
		return height;
	rows = (int)(MaxSizeAtAddress(srcAddr) / (u32)strideInBytes);
	WARN_LOG_N_TIMES(fbcopyrange, 5, LOG_FrameBuf, "%s: source %08x only has %d of %d rows mapped", tag, srcAddr, rows, height);
	return MIN(rows, height);
}

bool fbm_memory_copy(framebuffer_manager_t *m, u32 src, u32 dst, int size, int flags, u32 skipDrawReason)
{
	VirtualFramebuffer *dstBuffer;
	VirtualFramebuffer *srcBuffer;
	int srcY;
	int srcH;
	int dstY;
	int dstH;
	bool ignoreDstBuffer;
	bool ignoreSrcBuffer;
	RasterChannel channel;
	CopyCandidate bestSrc;
	CopyCandidate bestDst;
	int srcCandidates;
	int dstCandidates;
	size_t i;

	if (size == 0)
		return false;

	dst &= 0x3FFFFFFF;
	src &= 0x3FFFFFFF;

	if (IsVRAMAddress(dst))
		dst &= 0x041FFFFF;
	if (IsVRAMAddress(src))
		src &= 0x041FFFFF;

	ignoreDstBuffer = (flags & GPU_COPY_FORCE_DST_MATCH_MEM) != 0;
	ignoreSrcBuffer = (flags & (GPU_COPY_FORCE_SRC_MATCH_MEM | GPU_COPY_MEMSET)) != 0;

	channel = (flags & GPU_COPY_DEPTH_REQUESTED) ? RASTER_DEPTH : RASTER_COLOR;

	srcCandidates = 0;
	dstCandidates = 0;

	memset(&bestSrc, 0, sizeof(bestSrc));
	memset(&bestDst, 0, sizeof(bestDst));

	/* First find candidates for the source.
	 * We only look at the color channel for now. */
	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *vfb = m->vfbs[i];
		u32 start;
		u32 size_in_bytes;
		u32 byte_stride;
		int byte_width;
		int h;

		if (vfb->fb_stride == 0 || ignoreSrcBuffer)
			continue;

		/* We only remove the kernel and uncached bits when comparing. */
		start = vfb_address(vfb, channel);
		size_in_bytes = vfb_byte_size(vfb, channel);
		byte_stride = vfb_byte_stride(vfb, channel);
		byte_width = vfb_byte_width(vfb, channel);

		/* Special path for depth for now. */
		if (channel == RASTER_DEPTH)
		{
			if (src == vfb->z_address && size == vfb->z_stride * 2 * vfb->height)
				consider(&bestSrc, &srcCandidates, vfb, 0, vfb->height, channel);
			continue;
		}

		if (src >= start && (src + size <= start + size_in_bytes || src == start))
		{
			u32 offset;
			u32 yOffset;
			/* Heuristic originally from dest below, but just as valid looking for the source.
			 * Fixes a misdetection in Brothers in Arms: D-Day, issue #18512. */
			if (start == dst && ((size == 0x44000 && size_in_bytes == 0x88000) || (size == 0x88000 && size_in_bytes == 0x44000)))
			{
				/* Not likely to be a correct color format copy for this buffer. Ignore it, there will either be RAM
				 * that can be displayed from, or another matching buffer with the right format if rendering is going on.
				 * If we had scoring here, we should strongly penalize this target instead of ignoring it. */
				WARN_LOG_N_TIMES(notify_copy_2x, 5, LOG_FrameBuf, "Framebuffer size %08x conspicuously not matching copy size %08x for source in memory copy, ignoring.", size, size_in_bytes);
				continue;
			}

			if ((u32)size > size_in_bytes + 0x1000 && vfb->fb_format != GE_FORMAT_8888 && vfb->last_frame_render < gpuStats.totals.numFlips)
			{
				/* Seems likely we are looking at a potential copy of 32-bit pixels (like video) to an old 16-bit buffer,
				 * which is very likely simply the wrong target, so skip it. See issue #17740 where this happens in Naruto Ultimate Ninja Heroes 2.
				 * Probably no point to give it a bad score and let it pass to sorting, as we're pretty sure here. */
				WARN_LOG_N_TIMES(notify_copy_2x, 5, LOG_FrameBuf, "Framebuffer size %08x too small for %08x bytes of data and also 16-bit (%s), and not rendered to this frame. Ignoring.", size_in_bytes, size, GeBufferFormatToString(vfb->fb_format));
				continue;
			}

			offset = src - start;
			yOffset = offset / byte_stride;
			if ((offset % byte_stride) == 0 && (size == byte_width || (size % byte_stride) == 0))
			{
				h = size == byte_width ? 1 : MIN((u32)size / byte_stride, (u32)vfb->height);
			}
			else if ((offset % byte_stride) == 0 && size == vfb->fb_stride)
			{
				/* Valkyrie Profile reads 512 bytes at a time, rather than 2048.  So, let's whitelist fb_stride also. */
				h = 1;
			}
			else if (yOffset == 0 && (vfb->usageFlags & FB_USAGE_CLUT))
			{
				/* Okay, last try - it might be a clut. */
				h = 1;
			}
			else
			{
				continue;
			}
			consider(&bestSrc, &srcCandidates, vfb, yOffset, h, channel);
		}
	}

	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *vfb = m->vfbs[i];
		u32 start;
		u32 size_in_bytes;
		u32 byte_stride;
		int byte_width;

		if (vfb->fb_stride == 0 || ignoreDstBuffer)
			continue;

		/* We only remove the kernel and uncached bits when comparing. */
		start = vfb_address(vfb, channel);
		size_in_bytes = vfb_byte_size(vfb, channel);
		byte_stride = vfb_byte_stride(vfb, channel);
		byte_width = vfb_byte_width(vfb, channel);

		/* Heuristic to try to prevent potential glitches with video playback. */
		if (start == dst && ((size == 0x44000 && size_in_bytes == 0x88000) || (size == 0x88000 && size_in_bytes == 0x44000)))
		{
			/* Not likely to be a correct color format copy for this buffer. Ignore it, there will either be RAM
			 * that can be displayed from, or another matching buffer with the right format if rendering is going on.
			 * If we had scoring here, we should strongly penalize this target instead of ignoring it. */
			WARN_LOG_N_TIMES(notify_copy_2x, 5, LOG_FrameBuf, "Framebuffer size %08x conspicuously not matching copy size %08x for dest in memory copy, ignoring.", size, size_in_bytes);
			continue;
		}

		/* Special path for depth for now. */
		if (channel == RASTER_DEPTH)
		{
			/* Let's assume exact matches only for simplicity. */
			if (dst == vfb->z_address && size == vfb->z_stride * 2 * vfb->height)
				consider(&bestDst, &dstCandidates, vfb, 0, vfb->height, channel);
			continue;
		}

		if (!ignoreDstBuffer && dst >= start && (dst + size <= start + size_in_bytes || dst == start))
		{
			const u32 offset = dst - start;
			const u32 yOffset = offset / byte_stride;

			if ((offset % byte_stride) == 0 && (size <= byte_width || (size % byte_stride) == 0))
				consider(&bestDst, &dstCandidates, vfb, yOffset, size <= byte_width ? 1 : MIN((u32)size / byte_stride, (u32)vfb->height), channel);
		}
	}

	dstBuffer = bestDst.vfb;
	srcBuffer = bestSrc.vfb;
	srcY = bestSrc.y;
	srcH = bestSrc.h;
	dstY = bestDst.y;
	dstH = bestDst.h;

	if (srcCandidates > 1)
		WARN_LOG_N_TIMES(mulblock, 5, LOG_FrameBuf, "Copy: %d source framebuffers for (src: %08x, size: %d, %s), took %08x y=%d h=%d", srcCandidates, src, size, RasterChannelToString(channel), vfb_address(srcBuffer, channel), srcY, srcH);
	if (dstCandidates > 1)
		WARN_LOG_N_TIMES(mulblock, 5, LOG_FrameBuf, "Copy: %d destination framebuffers for (dst: %08x, size: %d, %s), took %08x y=%d h=%d", dstCandidates, dst, size, RasterChannelToString(channel), vfb_address(dstBuffer, channel), dstY, dstH);

	if (!m->useBufferedRendering)
	{
		/* If we're copying into a recently used display buf, it's probably destined for the screen. */
		if (channel == RASTER_DEPTH || srcBuffer || (dstBuffer != m->displayFramebuf && dstBuffer != m->prevDisplayFramebuf))
			return false;
	}

	if (!dstBuffer && srcBuffer && channel != RASTER_DEPTH)
	{
		/* Note - if we're here, we're in a memcpy, not a block transfer. Not allowing IntraVRAMBlockTransferAllowCreateFB.
		 * Technically, that makes BlockTransferAllowCreateFB a bit of a misnomer. */
		bool allowCreateFB = (psp_compat_flags()->BlockTransferAllowCreateFB || readback_mode() == READBACK_TO_TEXTURE);

		if (allowCreateFB && !(flags & GPU_COPY_DISALLOW_CREATE_VFB))
		{
			dstBuffer = create_ram_vfb(m, dst, srcBuffer->width, srcBuffer->height, srcBuffer->fb_stride, srcBuffer->fb_format, false);
			dstY = 0;
		}
	}
	if (dstBuffer)
	{
		dstBuffer->last_frame_used = gpuStats.totals.numFlips;
		if (channel == RASTER_DEPTH && !srcBuffer)
			dstBuffer->usageFlags |= FB_USAGE_COLOR_MIXED_DEPTH;
	}
	if (srcBuffer && channel == RASTER_DEPTH && !dstBuffer)
		srcBuffer->usageFlags |= FB_USAGE_COLOR_MIXED_DEPTH;

	if (dstBuffer && srcBuffer)
	{
		if (srcBuffer == dstBuffer)
		{
			WARN_LOG_ONCE(dstsrccpy, LOG_FrameBuf, "Intra-buffer memcpy (not supported) %08x -> %08x (size: %x)", src, dst, size);
		}
		else
		{
			WARN_LOG_ONCE(dstnotsrccpy, LOG_FrameBuf, "Inter-buffer memcpy %08x -> %08x (size: %x)", src, dst, size);
			/* Just do the blit! */
			blit(m, dstBuffer, 0, dstY, srcBuffer, 0, srcY, srcBuffer->width, srcH, 0, channel, "Blit_InterBufferMemcpy");
			vfb_color_updated(dstBuffer, skipDrawReason);
			fbm_rebind(m, "RebindFramebuffer - Inter-buffer memcpy");
		}
		return false;
	}
	else if (dstBuffer)
	{
		const u8 *srcBase;
		GEBufferFormat srcFormat;
		int srcStride;

		if (flags & GPU_COPY_MEMSET)
		{
			gpuStats.perFrame.numClears++;
			WARN_LOG_N_TIMES(btucpy, 5, LOG_FrameBuf, "Memcpy fbo memset-clear %08x (size: %x)", dst, size);
		}
		else
		{
			WARN_LOG_N_TIMES(btucpy, 5, LOG_FrameBuf, "Memcpy fbo upload %08x -> %08x (size: %x)", src, dst, size);
		}
		flush_before_copy(m);

		/* Hot Shots Golf copies the image back to the screen line by line during the "meter". */
		srcBase = GetPointerUnchecked(src);
		srcFormat = channel == RASTER_DEPTH ? GE_FORMAT_DEPTH16 : dstBuffer->fb_format;
		srcStride = channel == RASTER_DEPTH ? dstBuffer->z_stride : dstBuffer->fb_stride;
		dstH = ClampCopyRows(src, srcStride * BufferFormatBytesPerPixel(srcFormat), dstH, "MemcpyFboUpload");
		if (dstH > 0)
			draw_pixels(m, dstBuffer, 0, dstY, srcBase, srcFormat, srcStride, dstBuffer->width, dstH, channel, "MemcpyFboUpload_DrawPixels");
		vfb_color_updated(dstBuffer, skipDrawReason);
		fbm_rebind(m, "RebindFramebuffer - Memcpy fbo upload");
		/* This is a memcpy, let's still copy just in case. */
		return false;
	}
	else if (srcBuffer)
	{
		WARN_LOG_N_TIMES(btdcpy, 5, LOG_FrameBuf, "Memcpy fbo download %08x -> %08x", src, dst);
		flush_before_copy(m);
		if (srcH == 0 || srcY + srcH > srcBuffer->bufferHeight)
		{
			WARN_LOG_ONCE(btdcpyheight, LOG_FrameBuf, "Memcpy fbo download %08x -> %08x skipped, %d+%d is taller than %d", src, dst, srcY, srcH, srcBuffer->bufferHeight);
		}
		else if (readback_mode() == READBACK_ALL && (!srcBuffer->memoryUpdated || channel == RASTER_DEPTH))
		{
			fbm_copy_t copy;
			bool copied;

			copy.from        = src;
			copy.to          = dst;
			copy.from_stride = size;
			copy.to_stride   = size;
			copy.row_bytes   = size;
			copy.rows        = 1;
			copied = read_and_copy(m, &copy, srcBuffer, 0, srcY, srcBuffer->width, srcH, channel, "BlockTransfer");
			gstate_c.textureSyncTimeDomain++;
			srcBuffer->usageFlags = (srcBuffer->usageFlags | FB_USAGE_DOWNLOAD) & ~FB_USAGE_DOWNLOAD_CLEAR;
			return copied;
		}
		return false;
	}
	else
	{
		return false;
	}
}

/* Whether it is taken no matter what else there is */
static bool consider_rect(BlockTransferRect *best, const BlockTransferRect *candidate, u32 basePtr, bool destination)
{
	if ((candidate->vfb->usageFlags & FB_USAGE_CLUT) && candidate->x_bytes == 0 && candidate->y == 0 && destination)
	{
		*best = *candidate;
		return true;
	}
	/* The newest, but depth over color, if the address matches perfectly */
	if (best->vfb && candidate->channel == best->channel && vfb_bind_seq(candidate->vfb, candidate->channel) <= vfb_bind_seq(best->vfb, best->channel))
		return false;
	if (best->vfb && candidate->channel != best->channel && (candidate->channel != RASTER_DEPTH || candidate->vfb->z_address != basePtr))
		return false;
	*best = *candidate;
	return false;
}

/* This is used when looking for framebuffers for a block transfer.
 * The only known game to block transfer depth buffers is Iron Man, see #16530, so
 * we have a compat flag and pretty limited functionality for that. */
static bool find_transfer_vfb(framebuffer_manager_t *m, u32 basePtr, int stride_pixels, int x_pixels, int y, int w_pixels, int h, int bpp, bool destination, BlockTransferRect *rect)
{
	u32 byteStride;
	int x_bytes;
	int w_bytes;
	BlockTransferRect best;
	int candidates;
	bool found;
	size_t i;

	basePtr &= 0x3FFFFFFF;
	if (IsVRAMAddress(basePtr))
		basePtr &= 0x041FFFFF;
	rect->vfb = NULL;

	if (!stride_pixels)
	{
		WARN_LOG(LOG_FrameBuf, "Zero stride in FindTransferFrameBuffer, ignoring");
		return false;
	}

	byteStride = stride_pixels * bpp;
	x_bytes = x_pixels * bpp;
	w_bytes = w_pixels * bpp;

	candidates = 0;
	found = false;

	memset(&best, 0, sizeof(best));

	/* We work entirely in bytes when we do the matching, because games don't consistently use bpps that match
	 * that of their buffers. Then after matching we try to map the copy to the simplest operation that does
	 * what we need. */

	/* We are only looking at color for now, have not found any block transfers of depth data (although it's plausible). */

	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *vfb = m->vfbs[i];
		BlockTransferRect candidate;
		u32 start;
		u32 size_in_bytes;
		u32 byte_stride;
		u32 byte_width;
		u32 byteOffset;
		int memXOffset;
		int memYOffset;

		candidate.vfb = vfb;
		candidate.channel = RASTER_COLOR;

		/* Two cases so far of games depending on depth copies: Iron Man in issue #16530 (buffer->buffer)
		 * and also #17878 where a game does ram->buffer to an auto-swizzling (|0x600000) address,
		 * to initialize Z with a pre-rendered depth buffer. */
		if (vfb->z_address == basePtr && (u32)vfb_byte_stride(vfb, RASTER_DEPTH) == byteStride && psp_compat_flags()->BlockTransferDepth)
		{
			WARN_LOG_N_TIMES(z_xfer, 5, LOG_FrameBuf, "FindTransferFramebuffer: found matching depth buffer, %08x (dest=%d, bpp=%d)", basePtr, (int)destination, bpp);
			candidate.channel = RASTER_DEPTH;
			candidate.x_bytes = x_pixels * bpp;
			candidate.w_bytes = w_pixels * bpp;
			candidate.y = y;
			candidate.h = h;
			candidates++;
			if (!found)
				found = consider_rect(&best, &candidate, basePtr, destination);
			continue;
		}

		start = vfb->fb_address;
		size_in_bytes = vfb_byte_size(vfb, RASTER_COLOR);

		if (basePtr < start || basePtr >= start + size_in_bytes)
			continue;

		byte_stride = vfb_stride_in_bytes(vfb);
		byte_width = vfb_width_in_bytes(vfb);

		candidate.w_bytes = w_pixels * bpp;
		candidate.h = h;

		byteOffset = basePtr - start;
		memXOffset = byteOffset % byteStride;
		memYOffset = byteOffset / byteStride;

		/* Some games use mismatching bitdepths. But make sure the stride matches.
		 * If it doesn't, generally this means we detected the framebuffer with too large a height.
		 * Use bufferHeight in case of buffers that resize up and down often per frame (Valkyrie Profile.) */

		/* If it's outside the vfb by a single pixel, we currently disregard it. */
		if (memYOffset + y + h > vfb->bufferHeight)
			continue;

		if (byteOffset == (u32)vfb_width_in_bytes(vfb) && w_bytes < vfb_stride_in_bytes(vfb))
		{
			/* Looks like we're in a margin texture of the vfb, which is not the vfb itself.
			 * Ignore the match. */
			continue;
		}

		if (byte_stride != byteStride)
		{
			/* Grand Knights History occasionally copies with a mismatching stride but a full line at a time.
			 * That's why we multiply by height, not width - this copy is a rectangle with the wrong stride but a line with the correct one.
			 * Makes it hard to detect the wrong transfers in e.g. God of War. */
			if (w_pixels != stride_pixels || (byteStride * h != byte_stride && byteStride * h != byte_width))
			{
				if (destination)
				{
					/* However, some other games write cluts to framebuffers.
					 * Let's catch this and upload.  Otherwise reject the match. */
					bool match = (vfb->usageFlags & FB_USAGE_CLUT) != 0;

					if (match)
					{
						candidate.w_bytes = byteStride * h;
						h = 1;
					}
					else
					{
						continue;
					}
				}
				else
				{
					continue;
				}
			}
			else
			{
				/* This is the Grand Knights History case. */
				candidate.w_bytes = byteStride * h;
				candidate.h = 1;
			}
		}
		else
		{
			candidate.w_bytes = w_bytes;
			candidate.h = h;
		}

		candidate.x_bytes = x_bytes + memXOffset;
		candidate.y = y + memYOffset;
		candidates++;
		if (!found)
			found = consider_rect(&best, &candidate, basePtr, destination);
	}

	if (candidates > 1)
		WARN_LOG_N_TIMES(mulblock, 5, LOG_FrameBuf, "%d framebuffer candidates for %08x/%d/%d %d,%d %dx%d (dest = %d), took %08x %s", candidates, basePtr, stride_pixels, bpp, x_pixels, y, w_pixels, h, (int)destination, best.vfb->fb_address, RasterChannelToString(best.channel));

	if (best.vfb)
	{
		*rect = best;
		return true;
	}
	else
	{
		if (IsVRAMAddress(basePtr) && destination && h >= 128)
			WARN_LOG_N_TIMES(nocands, 5, LOG_FrameBuf, "Didn't find a destination candidate for %08x/%d/%d %d,%d %dx%d", basePtr, stride_pixels, bpp, x_pixels, y, w_pixels, h);
		return false;
	}
}

static VirtualFramebuffer *create_ram_vfb(framebuffer_manager_t *m, uint32_t fbAddress, int width, int height, int stride, GEBufferFormat format, bool visibleWidthOnly)
{
	RasterChannel channel;
	VirtualFramebuffer *vfb;
	uint32_t mask;
	char name[64];
	bool createDepthBuffer;
	u32 byteSize;

	INFO_LOG(LOG_FrameBuf, "Creating RAM framebuffer at %08x (%dx%d, stride %d, fb_format %d)", fbAddress, width, height, stride, format);

	channel = format == GE_FORMAT_DEPTH16 ? RASTER_DEPTH : RASTER_COLOR;

	/* A target for the destination is missing - so just create one!
	 * Make sure this one would be found by the algorithm above so we wouldn't
	 * create a new one each frame. */
	vfb = new_vfb();
	mask = IsVRAMAddress(fbAddress) ? 0x041FFFFF : 0x3FFFFFFF;
	if (format == GE_FORMAT_DEPTH16)
	{
		vfb->fb_address = 0xFFFFFFFF; /* Invalid address */
		vfb->fb_stride = 0;
		vfb->z_address = fbAddress; /* marks that if anyone tries to render with depth to this framebuffer, it should be dropped and recreated. */
		vfb->z_stride = stride;
		vfb->width = width;
	}
	else
	{
		vfb->fb_address = fbAddress & mask; /* NOTE - not necessarily in VRAM! */
		vfb->fb_stride = stride;
		vfb->z_address = 0;
		vfb->z_stride = 0;
		vfb->width = visibleWidthOnly ? width : MAX(width, stride);
	}
	vfb->height = height;
	vfb->newWidth = vfb->width;
	vfb->newHeight = vfb->height;
	vfb->lastFrameNewSize = gpuStats.totals.numFlips;
	vfb->renderScaleFactor = render_scale_for(m, vfb->width, vfb->height);
	vfb->renderWidth = (u16)(vfb->width * vfb->renderScaleFactor);
	vfb->renderHeight = (u16)(vfb->height * vfb->renderScaleFactor);
	vfb->bufferWidth = vfb->width;
	vfb->bufferHeight = vfb->height;
	vfb->fb_format = format == GE_FORMAT_DEPTH16 ? GE_FORMAT_8888 : format;
	vfb->usageFlags = format == GE_FORMAT_DEPTH16 ? FB_USAGE_RENDER_DEPTH : FB_USAGE_RENDER_COLOR;
	if (format != GE_FORMAT_DEPTH16)
		vfb_color_updated(vfb, 0);
	snprintf(name, sizeof(name), "%08x_%s_RAM", vfb_address(vfb, channel), RasterChannelToString(channel));
	texture_cache_framebuffer(m->textureCache, vfb, NOTIFY_FB_CREATED);
	createDepthBuffer = format == GE_FORMAT_DEPTH16;
	vfb->fbo = draw_new_framebuffer(m->draw, vfb->renderWidth, vfb->renderHeight, layers(), 0, createDepthBuffer, name);
	RBUF_PUSH(m->vfbs, vfb);

	byteSize = vfb_byte_size(vfb, channel);
	if (fbAddress + byteSize > m->framebufColorRangeEnd)
		m->framebufColorRangeEnd = fbAddress + byteSize;

	return vfb;
}

/* 1:1 pixel size buffers, we resize buffers to these before we read them back. */
static VirtualFramebuffer *download_temp_vfb(framebuffer_manager_t *m, VirtualFramebuffer *vfb, RasterChannel channel)
{
	/* For now we'll keep these on the same struct as the ones that can get displayed
	 * (and blatantly copy work already done above while at it). */
	VirtualFramebuffer *nvfb = NULL;
	size_t i;

	/* We maintain a separate vector of framebuffer objects for blitting. */
	for (i = 0; i < RBUF_LEN(m->bvfbs); i++)
	{
		VirtualFramebuffer *v = m->bvfbs[i];

		if (vfb_address(v, channel) == vfb_address(vfb, channel) && vfb_format(v, channel) == vfb_format(vfb, channel))
		{
			if (v->bufferWidth == vfb->bufferWidth && v->bufferHeight == vfb->bufferHeight)
			{
				nvfb = v;
				if (channel == RASTER_COLOR)
					v->fb_stride = vfb->fb_stride;
				else
					v->z_stride = vfb->z_stride;
				v->width = vfb->width;
				v->height = vfb->height;
				break;
			}
		}
	}

	/* Create a new fbo if none was found for the size */
	if (!nvfb)
	{
		char name[64];

		nvfb = new_vfb();
		nvfb->fb_address = channel == RASTER_COLOR ? vfb->fb_address : 0;
		nvfb->fb_stride = channel == RASTER_COLOR ? vfb->fb_stride : 0;
		nvfb->z_address = channel == RASTER_DEPTH ? vfb->z_address : 0;
		nvfb->z_stride = channel == RASTER_DEPTH ? vfb->z_stride : 0;
		nvfb->width = vfb->width;
		nvfb->height = vfb->height;
		nvfb->renderWidth = vfb->bufferWidth;
		nvfb->renderHeight = vfb->bufferHeight;
		nvfb->renderScaleFactor = 1; /* For readbacks we resize to the original size, of course. */
		nvfb->bufferWidth = vfb->bufferWidth;
		nvfb->bufferHeight = vfb->bufferHeight;
		nvfb->fb_format = vfb->fb_format;
		nvfb->drawnWidth = vfb->drawnWidth;
		nvfb->drawnHeight = vfb->drawnHeight;

		snprintf(name, sizeof(name), "download_temp_%08x_%s", vfb_address(vfb, channel), RasterChannelToString(channel));

		/* We always create a color-only framebuffer here - readbacks of depth convert to color while translating the values. */
		nvfb->fbo = draw_new_framebuffer(m->draw, nvfb->bufferWidth, nvfb->bufferHeight, 1, 0, false, name);
		if (!nvfb->fbo)
		{
			ERROR_LOG(LOG_FrameBuf, "Error creating FBO! %d x %d", nvfb->renderWidth, nvfb->renderHeight);
			free(nvfb);
			return NULL;
		}
		RBUF_PUSH(m->bvfbs, nvfb);
	}
	else
	{
		discard_temp_vfb(m, nvfb);
	}

	nvfb->usageFlags |= FB_USAGE_RENDER_COLOR;
	nvfb->last_frame_render = gpuStats.totals.numFlips;
	nvfb->dirtyAfterDisplay = true;

	return nvfb;
}

void fbm_clear_memory(framebuffer_manager_t *m, int x1, int y1, int x2, int y2, u32 clearColor)
{
	u8 *addr;
	int bpp;
	u32 clearBits;
	bool singleByteClear;
	int stride;
	int width;
	int byteStride;
	int byteWidth;

	if (m->currentRenderVfb)
	{
		if ((m->currentRenderVfb->usageFlags & FB_USAGE_DOWNLOAD_CLEAR) != 0)
		{
			/* Already zeroed in memory. */
			return;
		}
	}

	if (!IsValidAddress(gstate_frame_buf_address()))
		return;

	addr = GetPointerWriteUnchecked(gstate_frame_buf_address());
	bpp = BufferFormatBytesPerPixel(gstate_c.framebufFormat);

	clearBits = clearColor;
	if (bpp == 2)
	{
		u16 clear16 = 0;

		switch (gstate_c.framebufFormat)
		{
		case GE_FORMAT_565:
			clear16 = RGBA8888toRGB565(clearColor);
			break;
		case GE_FORMAT_5551:
			clear16 = RGBA8888toRGBA5551(clearColor);
			break;
		case GE_FORMAT_4444:
			clear16 = RGBA8888toRGBA4444(clearColor);
			break;
		default:
			break;
		}
		clearBits = clear16 | (clear16 << 16);
	}

	singleByteClear = (clearBits >> 16) == (clearBits & 0xFFFF) && (clearBits >> 24) == (clearBits & 0xFF);
	stride = gstate_frame_buf_stride();
	width = x2 - x1;

	byteStride = stride * bpp;
	byteWidth = width * bpp;

	/* Can use memset for simple cases. Often alpha is different and gums up the works. */
	if (singleByteClear)
	{
		int y;

		addr += x1 * bpp;
		for (y = y1; y < y2; ++y)
			memset(addr + y * byteStride, clearBits, byteWidth);
	}
	else
	{
		/* This will most often be true - rarely is the width not aligned. */
		if ((width & 3) == 0 && (x1 & 3) == 0)
		{
			u64 val64 = clearBits | ((u64)clearBits << 32);
			int xstride = 8 / bpp;

			u64 *addr64 = (u64 *)addr;
			const int stride64 = stride / xstride;
			const int x1_64 = x1 / xstride;
			const int x2_64 = x2 / xstride;
			int y;
			int x;

			for (y = y1; y < y2; ++y)
				for (x = x1_64; x < x2_64; ++x)
					addr64[y * stride64 + x] = val64;
		}
		else if (bpp == 4)
		{
			u32 *addr32 = (u32 *)addr;
			int y;
			int x;

			for (y = y1; y < y2; ++y)
				for (x = x1; x < x2; ++x)
					addr32[y * stride + x] = clearBits;
		}
		else if (bpp == 2)
		{
			u16 *addr16 = (u16 *)addr;
			int y;
			int x;

			for (y = y1; y < y2; ++y)
				for (x = x1; x < x2; ++x)
					addr16[y * stride + x] = (u16)clearBits;
		}
	}

	if (m->currentRenderVfb)
	{
		/* The current content is in memory now, so update the flag. */
		if (x1 == 0 && y1 == 0 && x2 >= m->currentRenderVfb->width && y2 >= m->currentRenderVfb->height)
		{
			m->currentRenderVfb->usageFlags |= FB_USAGE_DOWNLOAD_CLEAR;
			m->currentRenderVfb->memoryUpdated = true;
		}
	}
}

bool fbm_block_transfer_before(framebuffer_manager_t *m, u32 dstBasePtr, int dstStride, int dstX, int dstY, u32 srcBasePtr, int srcStride, int srcX, int srcY, int width, int height, int bpp, u32 skipDrawReason)
{
	bool dstDepthSwizzle;
	BlockTransferRect dstRect;
	BlockTransferRect srcRect;
	bool srcBuffer;
	bool dstBuffer;

	if (fbm_has_video(srcBasePtr, (srcY + height) * srcStride * bpp) || fbm_has_video(dstBasePtr, (dstY + height) * dstStride * bpp))
	{
		ResolveAllVideoMemory();
		return false;
	}
	if (!m->useBufferedRendering)
		return false;

	/* Skip checking if there's no framebuffers in that area. Make a special exception for obvious transfers to depth buffer, see issue #17878 */
	dstDepthSwizzle = IsVRAMAddress(dstBasePtr) && ((dstBasePtr & 0x600000) == 0x600000);

	if (!dstDepthSwizzle && !fbm_may_intersect(m, srcBasePtr) && !fbm_may_intersect(m, dstBasePtr))
		return false;

	memset(&dstRect, 0, sizeof(dstRect));
	memset(&srcRect, 0, sizeof(srcRect));

	/* These modify the X/Y/W/H parameters depending on the memory offset of the base pointers from the actual buffers. */
	srcBuffer = find_transfer_vfb(m, srcBasePtr, srcStride, srcX, srcY, width, height, bpp, false, &srcRect);
	dstBuffer = find_transfer_vfb(m, dstBasePtr, dstStride, dstX, dstY, width, height, bpp, true, &dstRect);

	if (srcRect.channel == RASTER_DEPTH)
	{
		/* Ignore the found buffer if it's not 16-bit - we create a new more suitable one instead. */
		if (dstBuffer && dstRect.channel == RASTER_COLOR && dstRect.vfb->fb_format == GE_FORMAT_8888)
			dstBuffer = false;
	}

	if (!srcBuffer && dstBuffer && dstRect.channel == RASTER_DEPTH)
		dstBuffer = true;

	if (srcBuffer && !dstBuffer)
	{
		/* In here, we can't read from dstRect. */
		if (psp_compat_flags()->BlockTransferAllowCreateFB ||
			readback_mode() == READBACK_TO_TEXTURE ||
			(psp_compat_flags()->IntraVRAMBlockTransferAllowCreateFB &&
				(srcRect.vfb && IsVRAMAddress(srcRect.vfb->fb_address)) && IsVRAMAddress(dstBasePtr)))
		{
			GEBufferFormat ramFormat;
			/* Try to guess the appropriate format. We only know the bpp from the block transfer command (16 or 32 bit). */
			if (srcRect.channel == RASTER_COLOR)
			{
				if (bpp == 4)
				{
					/* Only one possibility unless it's doing split pixel tricks (which we could detect through stride maybe). */
					ramFormat = GE_FORMAT_8888;
				}
				else if (srcRect.vfb && srcRect.vfb->fb_format != GE_FORMAT_8888)
				{
					/* We guess that the game will interpret the data the same as it was in the source of the copy.
					 * Seems like a likely good guess, and works in Test Drive Unlimited. */
					ramFormat = srcRect.vfb->fb_format;
				}
				else
				{
					/* No info left - just fall back to something. But this is definitely split pixel tricks. */
					ramFormat = GE_FORMAT_5551;
				}
				dstRect.vfb = create_ram_vfb(m, dstBasePtr, dstX + width, dstY + height, dstStride, ramFormat, false);
				dstRect.x_bytes = bpp * dstX;
				dstRect.y = dstY;
				dstRect.w_bytes = bpp * width;
				dstRect.h = height;
				dstRect.channel = RASTER_COLOR;
			}
			else
			{
				dstRect.vfb = create_ram_vfb(m, dstBasePtr, dstX + width, dstY + height, dstStride, GE_FORMAT_DEPTH16, false);
				dstRect.x_bytes = 0;
				dstRect.w_bytes = 2 * width; /* 2 = depth bpp */
				dstRect.y = 0;
				dstRect.h = height;
				dstRect.channel = RASTER_DEPTH;
			}
			dstBuffer = true;
		}
	}

	if (dstBuffer)
	{
		dstRect.vfb->last_frame_used = gpuStats.totals.numFlips;
		/* Mark the destination as fresh. */
		if (dstRect.channel == RASTER_COLOR)
			dstRect.vfb->colorBindSeq = m->bindSeq++;
		else
			dstRect.vfb->depthBindSeq = m->bindSeq++;
	}

	if (dstBuffer && srcBuffer)
	{
		if (srcRect.vfb && srcRect.vfb == dstRect.vfb && srcRect.channel == dstRect.channel)
		{
			int buffer_bpp;
			/* Transfer within the same buffer.
			 * This is a simple case because there will be no format conversion or similar shenanigans needed.
			 * However, the BPP might still mismatch, but in such a case we can convert the coordinates. */
			if (srcX == dstX && srcY == dstY)
			{
				/* Ignore, nothing to do.  Tales of Phantasia X does this by accident.
				 * Returning true to also skip the memory copy. */
				return true;
			}

			buffer_bpp = BufferFormatBytesPerPixel(vfb_format(srcRect.vfb, srcRect.channel));

			if (bpp != buffer_bpp)
			{
				WARN_LOG_ONCE(intrabpp, LOG_G3D, "Mismatched transfer bpp in intra-buffer block transfer. Was %d, expected %d.", bpp, buffer_bpp);
				/* We just switch to using the buffer's bpp, since we've already converted the rectangle to byte offsets. */
				bpp = buffer_bpp;
			}

			WARN_LOG_N_TIMES(dstsrc, 5, LOG_G3D, "Intra-buffer block transfer %dx%d %dbpp from %08x (x:%d y:%d stride:%d) -> %08x (x:%d y:%d stride:%d)",
				width, height, bpp,
				srcBasePtr, srcRect.x_bytes / bpp, srcRect.y, srcStride,
				dstBasePtr, dstRect.x_bytes / bpp, dstRect.y, dstStride);
			flush_before_copy(m);
			/* Some backends can handle blitting within a framebuffer. Others will just have to deal with it or ignore it, apparently. */
			blit(m, dstRect.vfb, dstX, dstY, srcRect.vfb, srcX, srcY, dstRect.w_bytes / bpp, dstRect.h, bpp, dstRect.channel, "Blit_IntraBufferBlockTransfer");
			fbm_rebind(m, "rebind after intra block transfer");
			vfb_color_updated(dstRect.vfb, skipDrawReason);
			return true; /* Skip the memory copy. */
		}

		/* If the formats mismatch badly, we need a resolve. */
		if (srcRect.vfb && dstRect.vfb && srcRect.channel == RASTER_COLOR && dstRect.channel == RASTER_COLOR && srcRect.vfb->fb_format != dstRect.vfb->fb_format)
		{
			WARN_LOG_N_TIMES(dstnotsrc, 5, LOG_G3D, "Mismatched color format requiring reinterpret during block transfer %dx%d %dbpp from %08x (x:%d y:%d stride:%d %s) -> %08x (x:%d y:%d stride:%d %s)",
				width, height, bpp,
				srcBasePtr, srcRect.x_bytes / bpp, srcRect.y, srcStride, GeBufferFormatToString(srcRect.vfb->fb_format),
				dstBasePtr, dstRect.x_bytes / bpp, dstRect.y, dstStride, GeBufferFormatToString(dstRect.vfb->fb_format));
			/* Seen in Silent Hill: Shattered Memories. */
			srcRect.vfb = fbm_resolve_to_format(m, srcRect.vfb, dstRect.vfb->fb_format);
		}

		/* Straightforward blit between two same-format framebuffers. */
		if (srcRect.vfb && srcRect.channel == dstRect.channel && vfb_format(srcRect.vfb, srcRect.channel) == vfb_format(dstRect.vfb, dstRect.channel))
		{
			int buffer_bpp;

			WARN_LOG_N_TIMES(dstnotsrc, 5, LOG_G3D, "Inter-buffer %s block transfer %dx%d %dbpp from %08x (x:%d y:%d stride:%d %s) -> %08x (x:%d y:%d stride:%d %s)",
				RasterChannelToString(srcRect.channel),
				width, height, bpp,
				srcBasePtr, srcRect.x_bytes / bpp, srcRect.y, srcStride, GeBufferFormatToString(srcRect.vfb->fb_format),
				dstBasePtr, dstRect.x_bytes / bpp, dstRect.y, dstStride, GeBufferFormatToString(dstRect.vfb->fb_format));

			/* Straight blit will do, but check the bpp, we might need to convert coordinates differently. */
			buffer_bpp = BufferFormatBytesPerPixel(vfb_format(srcRect.vfb, srcRect.channel));
			if (bpp != buffer_bpp)
			{
				WARN_LOG_ONCE(intrabpp, LOG_G3D, "Mismatched transfer bpp in inter-buffer block transfer. Was %d, expected %d.", bpp, buffer_bpp);
				/* We just switch to using the buffer's bpp, since we've already converted the rectangle to byte offsets. */
				bpp = buffer_bpp;
			}
			flush_before_copy(m);
			blit(m, dstRect.vfb, dstRect.x_bytes / bpp, dstRect.y, srcRect.vfb, srcRect.x_bytes / bpp, srcRect.y, srcRect.w_bytes / bpp, height, bpp, srcRect.channel, "Blit_InterBufferBlockTransfer");
			fbm_rebind(m, "RebindFramebuffer - Inter-buffer block transfer");
			vfb_color_updated(dstRect.vfb, skipDrawReason);
			return true;
		}

		/* Getting to the more complex cases. Have not actually seen much of these yet. */
		if (srcRect.vfb && dstRect.vfb)
		{
			VirtualFramebuffer *src;
			VirtualFramebuffer *dst;
			float scaleFactorX;
			const Draw2DPipeline *pipeline;

			WARN_LOG_N_TIMES(blockformat, 5, LOG_G3D, "Mismatched buffer formats in block transfer: %s->%s (%dx%d)",
				GeBufferFormatToString(vfb_format(srcRect.vfb, srcRect.channel)), GeBufferFormatToString(vfb_format(dstRect.vfb, dstRect.channel)),
				width, height);

			src = srcRect.vfb;
			dst = dstRect.vfb;
			scaleFactorX = 1.0f;
			pipeline = draw2d_reinterpret_pipeline(&m->draw2D, src->fb_format, dst->fb_format, &scaleFactorX);

			if (pipeline)
			{
				const char *pass_name = reinterpretStrings[(int)src->fb_format][(int)dst->fb_format];

				int srcWidth = width * src->renderScaleFactor;
				int srcHeight = height * src->renderScaleFactor;
				int dstWidth = width * dst->renderScaleFactor;
				int dstHeight = height * dst->renderScaleFactor;

				int srcX1 = srcX * src->renderScaleFactor;
				int srcY1 = srcY * src->renderScaleFactor;
				int srcX2 = srcX1 + srcWidth;
				int srcY2 = srcY1 + srcHeight;

				int dstX1 = dstX * dst->renderScaleFactor;
				int dstY1 = dstY * dst->renderScaleFactor;
				int dstX2 = dstX1 + dstWidth;
				int dstY2 = dstY1 + dstHeight;

				srcX1 /= scaleFactorX;
				srcX2 /= scaleFactorX;

				gpuStats.perFrame.numReinterpretCopies++;
				flush_before_copy(m);
				fbm_blit_raster(m, src->fbo, srcX1, srcY1, srcX2, srcY2,
					dst->fbo, dstX1, dstY1, dstX2, dstY2, false, dst->renderScaleFactor, pipeline, pass_name);
				fbm_rebind(m, "RebindFramebuffer - Inter-buffer block transfer with mismatched formats");
				vfb_color_updated(dst, skipDrawReason);
				return true;
			}
		}

		/* No need to actually do the memory copy behind, probably. */
		return true;
	}
	else if (dstBuffer)
	{
		/* Handle depth uploads directly here, and let's not bother copying the data. This is compat-flag-gated for now,
		 * may generalize it when I remove the compat flag. */
		if (dstRect.channel == RASTER_DEPTH)
		{
			u32 srcStart;
			const u8 *srcBase;
			int safeH;

			WARN_LOG_ONCE(btud, LOG_G3D, "Block transfer upload %08x -> %08x (%dx%d %d,%d bpp=%d %s)", srcBasePtr, dstBasePtr, width, height, dstX, dstY, bpp, RasterChannelToString(dstRect.channel));
			flush_before_copy(m);
			srcStart = srcBasePtr + (srcX + srcY * srcStride) * bpp;
			srcBase = GetPointerUnchecked(srcStart);
			safeH = ClampCopyRows(srcStart, srcStride * bpp, dstRect.h, "BlockTransferUploadDepth");
			if (safeH > 0)
				draw_pixels(m, dstRect.vfb, dstX, dstY, srcBase, vfb_format(dstRect.vfb, dstRect.channel), srcStride * bpp / 2, (int)(dstRect.w_bytes / 2), safeH, dstRect.channel, "BlockTransferCopy_DrawPixelsDepth");
			fbm_rebind(m, "RebindFramebuffer - UploadDepth");
			return true;
		}

		/* Here we should just draw the pixels into the buffer. Return false to copy the memory first.
		 * fbm_block_transfer_after() will take care of the rest. */
		return false;
	}
	else if (srcBuffer)
	{
		if (width == 48 && height == 48 && srcY == 224 && srcX == 432 && psp_compat_flags()->TacticsOgreEliminateDebugReadback)
			return false;

		WARN_LOG_N_TIMES(btd, 10, LOG_G3D, "Block transfer readback %dx%d %dbpp from %08x (x:%d y:%d stride:%d) -> %08x (x:%d y:%d stride:%d)",
			width, height, bpp,
			srcBasePtr, srcRect.x_bytes / bpp, srcRect.y, srcStride,
			dstBasePtr, dstRect.x_bytes / bpp, dstRect.y, dstStride);
		flush_before_copy(m);
		if (readback_mode() == READBACK_ALL && srcRect.vfb && !srcRect.vfb->memoryUpdated)
		{
			const int srcBpp = BufferFormatBytesPerPixel(srcRect.vfb->fb_format);
			const float srcXFactor = (float)bpp / srcBpp;
			const bool tooTall = srcY + srcRect.h > srcRect.vfb->bufferHeight;
			fbm_copy_t copy;
			bool copied;

			if (srcRect.h <= 0 || (tooTall && srcY != 0))
			{
				WARN_LOG_ONCE(btdheight, LOG_G3D, "Block transfer download %08x -> %08x skipped, %d+%d is taller than %d", srcBasePtr, dstBasePtr, srcRect.y, srcRect.h, srcRect.vfb->bufferHeight);
			}
			else
			{
				if (tooTall)
					WARN_LOG_ONCE(btdheight, LOG_G3D, "Block transfer download %08x -> %08x dangerous, %d+%d is taller than %d", srcBasePtr, dstBasePtr, srcRect.y, srcRect.h, srcRect.vfb->bufferHeight);
				copy.from        = srcBasePtr + (srcY * srcStride + srcX) * bpp;
				copy.to          = dstBasePtr + (dstY * dstStride + dstX) * bpp;
				copy.from_stride = srcStride * bpp;
				copy.to_stride   = dstStride * bpp;
				copy.row_bytes   = width * bpp;
				copy.rows        = height;
				copied = read_and_copy(m, &copy, srcRect.vfb, (int)(srcX * srcXFactor), srcY, (int)(srcRect.w_bytes * srcXFactor), srcRect.h, RASTER_COLOR, "BlockTransferRect");
				gstate_c.textureSyncTimeDomain++;
				srcRect.vfb->usageFlags = (srcRect.vfb->usageFlags | FB_USAGE_DOWNLOAD) & ~FB_USAGE_DOWNLOAD_CLEAR;
				if (copied)
				{
					texture_cache_invalidate(m->textureCache, copy.to, height * dstStride * bpp, GPU_INVALIDATE_HINT);
					return true;
				}
			}
		}
		return false; /* Let the bit copy happen */
	}
	else
	{
		return false;
	}
}

static int readback_mode(void)
{
	if (psp_compat_flags()->ForceEnableGPUReadback)
		return READBACK_ALL;
	else
		return g_Config.iSkipGPUReadbackMode;
}

void fbm_block_transfer_after(framebuffer_manager_t *m, u32 dstBasePtr, int dstStride, int dstX, int dstY, u32 srcBasePtr, int srcStride, int srcX, int srcY, int width, int height, int bpp, u32 skipDrawReason)
{
	/* If it's a block transfer direct to the screen, and we're not using buffers, draw immediately.
	 * We may still do a partial block draw below if this doesn't pass. */
	if (!m->useBufferedRendering && dstStride >= 480 && width >= 480 && height == 272)
	{
		bool isPrevDisplayBuffer = display_address(m->prevDisplayFramebuf) == dstBasePtr;
		bool isDisplayBuffer = display_address(m->displayFramebuf) == dstBasePtr;

		if (isPrevDisplayBuffer || isDisplayBuffer)
		{
			flush_before_copy(m);
			/* HACK */
			draw_memory_to_output(m, GetPointerUnchecked(dstBasePtr), dstStride, m->displayFormat);
			return;
		}
	}

	if (fbm_may_intersect(m, srcBasePtr) || fbm_may_intersect(m, dstBasePtr))
	{

		BlockTransferRect dstRect;
		BlockTransferRect srcRect;
		bool srcBuffer;
		bool dstBuffer;

		memset(&dstRect, 0, sizeof(dstRect));
		memset(&srcRect, 0, sizeof(srcRect));

		/* These modify the X/Y/W/H parameters depending on the memory offset of the base pointers from the actual buffers. */
		srcBuffer = find_transfer_vfb(m, srcBasePtr, srcStride, srcX, srcY, width, height, bpp, false, &srcRect);
		dstBuffer = find_transfer_vfb(m, dstBasePtr, dstStride, dstX, dstY, width, height, bpp, true, &dstRect);

		/* A few games use this INSTEAD of actually drawing the video image to the screen, they just blast it to
		 * the backbuffer. Detect this and have the framebuffermanager draw the pixels. */
		if ((!m->useBufferedRendering && m->currentRenderVfb != dstRect.vfb) || dstRect.vfb == NULL)
			return;

		if (dstBuffer && !srcBuffer)
		{
			u32 srcStart;
			const u8 *srcBase;
			int dstBpp;
			float dstXFactor;
			int safeH;

			WARN_LOG_ONCE(btu, LOG_G3D, "Block transfer upload %08x -> %08x (%dx%d %d,%d bpp=%d)", srcBasePtr, dstBasePtr, width, height, dstX, dstY, bpp);
			flush_before_copy(m);
			srcStart = srcBasePtr + (srcX + srcY * srcStride) * bpp;
			srcBase = GetPointerUnchecked(srcStart);

			dstBpp = BufferFormatBytesPerPixel(dstRect.vfb->fb_format);
			dstXFactor = (float)bpp / dstBpp;
			if (dstRect.w_bytes / bpp > dstRect.vfb->width || dstRect.h > dstRect.vfb->height)
			{
				/* The buffer isn't big enough, and we have a clear hint of size. Resize.
				 * This happens in Valkyrie Profile when uploading video at the ending.
				 * Also happens to the CLUT framebuffer in the Burnout Dominator lens flare effect. See #16075 */
				resize_fbo(m, dstRect.vfb, dstRect.w_bytes / bpp, dstRect.h, false, true);
				/* Make sure we don't flop back and forth. */
				dstRect.vfb->newWidth = MAX(dstRect.w_bytes / bpp, (int)dstRect.vfb->width);
				dstRect.vfb->newHeight = MAX(dstRect.h, (int)dstRect.vfb->height);
				dstRect.vfb->lastFrameNewSize = gpuStats.totals.numFlips;
				/* Resizing may change the viewport/etc. */
				gstate_c_dirty(DIRTY_VIEWPORTSCISSOR_STATE);
			}
			safeH = ClampCopyRows(srcStart, srcStride * bpp, dstRect.h, "BlockTransferUpload");
			if (safeH > 0)
				draw_pixels(m, dstRect.vfb, (int)(dstX * dstXFactor), dstY, srcBase, dstRect.vfb->fb_format, (int)(srcStride * dstXFactor), (int)(dstRect.w_bytes / bpp * dstXFactor), safeH, RASTER_COLOR, "BlockTransferCopy_DrawPixels");
			vfb_color_updated(dstRect.vfb, skipDrawReason);
			fbm_rebind(m, "RebindFramebuffer - NotifyBlockTransferAfter");
		}
	}
}

void fbm_set_safe_size(framebuffer_manager_t *m, int w, int h)
{
	VirtualFramebuffer *vfb = m->currentRenderVfb;

	if (vfb)
	{
		vfb->safeWidth = MIN(vfb->bufferWidth, MAX(vfb->safeWidth, (u16)w));
		vfb->safeHeight = MIN(vfb->bufferHeight, MAX(vfb->safeHeight, (u16)h));
	}
}

void fbm_display_resized(framebuffer_manager_t *m)
{
	m->pixelWidth = g_CoreParameter.pixelWidth;
	m->pixelHeight = g_CoreParameter.pixelHeight;
	m->presentation.width = m->pixelWidth;
	m->presentation.height = m->pixelHeight;

	INFO_LOG(LOG_G3D, "Output: %dx%d", m->pixelWidth, m->pixelHeight);
	if (m->gl)
		draw_handle_event(m->draw, DRAW_EVENT_RESIZED, m->pixelWidth, m->pixelHeight, NULL, NULL);
}

void fbm_render_resized(framebuffer_manager_t *m, int msaaLevel)
{
	int w;
	int h;
	int scaleFactor;

	gstate_c.skipDrawReason &= ~SKIPDRAW_NON_DISPLAYED_FB;

	presentation_render_size(&w, &h, &scaleFactor);
	g_CoreParameter.renderWidth = w;
	g_CoreParameter.renderHeight = h;
	g_CoreParameter.renderScaleFactor = scaleFactor;

	if (m->draw && update_render_size(m, msaaLevel))
	{
		finish_reads(m, true);
		draw_stop_threads(m->draw);
		fbm_destroy_all(m);
		draw_start_threads(m->draw);
	}
}

void fbm_destroy_all(framebuffer_manager_t *m)
{
	size_t i;

	finish_reads(m, true);
	m->currentFramebufferCopy = NULL;
	m->currentRenderVfb = NULL;
	m->displayFramebuf = NULL;
	m->prevDisplayFramebuf = NULL;
	m->prevPrevDisplayFramebuf = NULL;

	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *vfb = m->vfbs[i];

		INFO_LOG(LOG_FrameBuf, "Destroying FBO for %08x : %i x %i x %i", vfb->fb_address, vfb->width, vfb->height, vfb->fb_format);
		destroy_vfb(m, vfb);
	}
	RBUF_CLEAR(m->vfbs);
	for (i = 0; i < RBUF_LEN(m->bvfbs); i++)
		destroy_vfb(m, m->bvfbs[i]);
	RBUF_CLEAR(m->bvfbs);
	for (i = 0; i < RBUF_LEN(m->tempFBOs); i++)
		draw_release(m->tempFBOs[i].fbo);
	RBUF_CLEAR(m->tempFBOs);
	release_replaced(m);
	for (i = 0; i < RBUF_LEN(m->drawPixels); i++)
		draw_release(m->drawPixels[i].tex);
	RBUF_CLEAR(m->drawPixels);
}

DrawFramebuffer *fbm_temp_fbo(framebuffer_manager_t *m, TempFBO reason, u16 w, u16 h)
{
	u64 key;
	TempFBOEntry entry;
	char name[128];
	size_t i;
	static const char *const reasons[] = { "depal", "blit", "copy", "z_copy", "stencil" };
	key = ((u64)reason << 48) | ((u32)w << 16) | h;
	for (i = 0; i < RBUF_LEN(m->tempFBOs); i++)
	{
		if (m->tempFBOs[i].key == key)
		{
			m->tempFBOs[i].last_frame_used = gpuStats.totals.numFlips;
			return m->tempFBOs[i].fbo;
		}
	}

	snprintf(name, sizeof(name), "tempfbo_%s_%dx%d", reasons[reason], w / m->renderScaleFactor, h / m->renderScaleFactor);
	entry.key = key;
	entry.fbo = draw_new_framebuffer(m->draw, w, h, layers(), 0, reason == TEMP_FBO_STENCIL, name);
	entry.last_frame_used = gpuStats.totals.numFlips;
	if (entry.fbo)
		RBUF_PUSH(m->tempFBOs, entry);
	return entry.fbo;
}

static void check_usage(const framebuffer_manager_t *m, VirtualFramebuffer *vfb, u16 flag, int last_frame)
{
	if ((vfb->usageFlags & flag) && m->frameLastFramebufUsed - last_frame > FBO_OLD_USAGE_FLAG)
		vfb->usageFlags &= ~flag;
}

static void update_usage(framebuffer_manager_t *m, VirtualFramebuffer *vfb)
{
	check_usage(m, vfb, FB_USAGE_DISPLAYED_FRAMEBUFFER, vfb->last_frame_displayed);
	check_usage(m, vfb, FB_USAGE_TEXTURE, vfb->last_frame_used);
	check_usage(m, vfb, FB_USAGE_RENDER_COLOR, vfb->last_frame_render);
	check_usage(m, vfb, FB_USAGE_CLUT, vfb->last_frame_clut);
}

void fbm_clear_all_depth(framebuffer_manager_t *m)
{
	size_t i;

	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *vfb = m->vfbs[i];

		vfb->usageFlags |= FB_USAGE_INVALIDATE_DEPTH;
	}
}

static DataFormat memory_format(GEBufferFormat format)
{
	switch (format)
	{
	case GE_FORMAT_4444:
		return DATA_FORMAT_A4R4G4B4_UNORM_PACK16;
	case GE_FORMAT_5551:
		return DATA_FORMAT_A1R5G5B5_UNORM_PACK16;
	case GE_FORMAT_565:
		return DATA_FORMAT_R5G6B5_UNORM_PACK16;
	case GE_FORMAT_8888:
		return DATA_FORMAT_R8G8B8A8_UNORM;
	default:
		return DATA_FORMAT_UNDEFINED;
	}
}

/* Of one frame, and then it is tried again after so many that were read with a wait */
#define EAGER_MIN 4
#define EAGER_MAX 64

static u8 *eager(framebuffer_manager_t *m, u32 address)
{
	return &m->eager[(address >> 14) % ARRAY_SIZE(m->eager)];
}

static bool fill_read(void *owner)
{
	fbm_read_t *r = (fbm_read_t *)owner;
	framebuffer_manager_t *m = r->m;
	bool interrupted;
	u8 *times;
	u32 i;

	if (!r->read)
		return true;
	if (!draw_read_done(m->draw, r->read))
		gpuStats.perFrame.numBlockingReadbacks++;
	if (!draw_finish_read(m->draw, r->read, r->format, GetPointerWriteUnchecked(r->address), r->stride, &interrupted))
		ERROR_LOG(LOG_FrameBuf, "Reading back %08x failed", r->address);
	times  = eager(m, r->address);
	*times = interrupted ? *times + 1 : 0;
	r->read = 0;
	for (i = 0; i < r->copy.rows; i++)
		memcpy(GetPointerWriteUnchecked(r->copy.to + i * r->copy.to_stride), GetPointerUnchecked(r->copy.from + i * r->copy.from_stride), r->copy.row_bytes);
	if (interrupted)
	{
		draw_invalidate(m->draw);
		texture_cache_forget_last(m->textureCache);
		fbm_rebind(m, "Framebuffer CPU access");
		gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
	}
	return true;
}

static void finish_read(fbm_read_t *r)
{
	bool interrupted;

	ResolveVideoMemoryOwner(r);
	if (!r->read)
		return;
	/* It was forgotten, with the memory. */
	draw_finish_read(r->m->draw, r->read, r->format, NULL, 0, &interrupted);
	r->read = 0;
}

static void finish_reads(framebuffer_manager_t *m, bool wait)
{
	int i;

	for (i = 0; i < FBM_READS; i++)
		if (m->reads[i].read && (wait || draw_read_done(m->draw, m->reads[i].read)))
			finish_read(&m->reads[i]);
}

bool fbm_has_video(u32 address, u32 size)
{
	return HasVideoMemoryBut(address, size, fill_read);
}

/* In one piece where the pages can be protected, which the mirrors of video memory aren't */
static bool can_wait_for(u32 address, u32 size)
{
	return (IsRAMAddress(address) && IsValidRange(address, size))
		|| (IsVRAMAddress(address) && (uint64_t)video_memory_canonical(address) + size <= 0x04200000);
}

static u32 rows_bytes(u32 rows, u32 stride, u32 row_bytes)
{
	return (rows - 1) * stride + row_bytes;
}

/* read_to_memory(), and a copy of that once the pixels are there. False if the copy is still to be made. */
static bool read_and_copy(framebuffer_manager_t *m, const fbm_copy_t *copy, VirtualFramebuffer *vfb, int x, int y, int w, int h, RasterChannel channel, const char *tag)
{
	const u32 from       = video_memory_canonical(copy->from);
	const u32 to         = video_memory_canonical(copy->to);
	const u32 from_bytes = rows_bytes(copy->rows, copy->from_stride, copy->row_bytes);
	const u32 to_bytes   = rows_bytes(copy->rows, copy->to_stride, copy->row_bytes);
	bool taken;

	/* With OpenGL the frontend looks at main memory from a thread that can't fetch it. */
	if (copy->rows && !m->gl && can_wait_for(copy->from, from_bytes) && can_wait_for(copy->to, to_bytes)
			&& (from >= to + to_bytes || to >= from + from_bytes))
		m->copy = *copy;
	taken = m->copy.rows != 0;
	read_to_memory(m, vfb, x, y, w, h, channel, DRAW_READBACK_BLOCK, tag);
	/* It is gone if something took it. */
	taken = taken && !m->copy.rows;
	memset(&m->copy, 0, sizeof(m->copy));
	return taken;
}

static bool start_read(framebuffer_manager_t *m, DrawFramebuffer *fbo, int x, int y, int w, int h, u32 address, int stride, DataFormat format, const char *tag)
{
	const u32 bytes = ((h - 1) * stride + w) * (u32)DataFormatSizeInBytes(format);
	fbm_read_t *r = NULL;
	u32 from, from_bytes;
	u8 *times;
	int i;

	if (!can_wait_for(address, bytes) || (m->gl && !IsVRAMAddress(address)) || !CanDeferVideoMemory())
		return false;
	times = eager(m, address);
	if (*times >= EAGER_MIN)
	{
		*times = *times < EAGER_MAX ? *times + 1 : EAGER_MIN - 1;
		return false;
	}
	for (i = 0; i < FBM_READS; i++)
	{
		fbm_read_t *old = &m->reads[i];

		/* Nothing has looked at the last one of the same pixels. */
		if (old->read && !memcmp(&old->copy, &m->copy, sizeof(old->copy)) && old->address == address && old->width == w && old->height == h && old->stride == stride && old->format == format)
		{
			DiscardVideoMemoryOwner(old);
			finish_read(old);
		}
		if (!old->read && !r)
			r = old;
	}
	if (!r)
	{
		r           = &m->reads[m->nextRead];
		m->nextRead = (m->nextRead + 1) % FBM_READS;
	}
	finish_read(r);
	r->read = draw_start_read(m->draw, fbo, x, y, w, h, tag);
	if (!r->read)
		return false;
	r->m       = m;
	r->address = address;
	r->width   = w;
	r->height  = h;
	r->stride  = stride;
	r->format  = format;
	r->copy    = m->copy;
	memset(&m->copy, 0, sizeof(m->copy));
	from       = video_memory_canonical(r->copy.from) - video_memory_canonical(address);
	from_bytes = r->copy.rows ? rows_bytes(r->copy.rows, r->copy.from_stride, r->copy.row_bytes) : 0;
	if (!TrackVideoMemory(address, bytes, r, fill_read)
			|| (from_bytes && ((uint64_t)from + from_bytes > bytes && !TrackVideoMemory(r->copy.from, from_bytes, r, fill_read)))
			|| (from_bytes && !TrackVideoMemory(r->copy.to, rows_bytes(r->copy.rows, r->copy.to_stride, r->copy.row_bytes), r, fill_read)))
	{
		/* Not all of it could be protected. */
		ResolveVideoMemoryOwner(r);
		fill_read(r);
	}
	return true;
}

/* This reads a channel of a framebuffer into emulated PSP VRAM, taking care of scaling down as needed.
 *
 * Color conversion is currently done on CPU but should theoretically be done on GPU.
 * (Except using the GPU might cause problems because of various implementations'
 * dithering behavior and games that expect exact colors like Danganronpa, so we
 * can't entirely be rid of the CPU path.) -- unknown */
static void read_back(framebuffer_manager_t *m, VirtualFramebuffer *vfb, int x, int y, int w, int h, RasterChannel channel, DrawReadback mode, const char *tag)
{
	u32 fb_address;
	DataFormat destFormat;
	int dstBpp;
	int stride;
	int dstByteOffset;
	int dstSize;
	u8 *destPtr;

	if (w <= 0 || h <= 0)
	{
		ERROR_LOG(LOG_FrameBuf, "Bad inputs to ReadbackFramebufferSync: %d %d %d %d", x, y, w, h);
		return;
	}

	/* Note that fbm_read_depth() can stretch on its own while converting data format, so we don't need to downscale in that case. */
	if (vfb->renderScaleFactor == 1 || channel == RASTER_DEPTH)
	{
		/* No need to stretch-blit */
	}
	else
	{
		VirtualFramebuffer *nvfb = download_temp_vfb(m, vfb, channel);

		if (nvfb)
		{
			blit(m, nvfb, x, y, vfb, x, y, w, h, 0, channel, "Blit_ReadFramebufferToMemory");
			vfb = nvfb;
		}
	}

	fb_address = channel == RASTER_COLOR ? vfb->fb_address : vfb->z_address;

	destFormat = channel == RASTER_COLOR ? memory_format(vfb->fb_format) : DATA_FORMAT_D16;
	dstBpp = (int)DataFormatSizeInBytes(destFormat);

	stride = channel == RASTER_COLOR ? vfb->fb_stride : vfb->z_stride;

	dstByteOffset = (y * stride + x) * dstBpp;
	/* Leave the gap between the end of the last line and the full stride. */
	dstSize = ((h - 1) * stride + w) * dstBpp;

	if (!IsValidRange(fb_address + dstByteOffset, dstSize))
	{
		ERROR_LOG(LOG_G3D, "ReadbackFramebufferSync would write outside of memory, ignoring");
		return;
	}

	if (mode == DRAW_READBACK_BLOCK && channel == RASTER_COLOR
			&& start_read(m, vfb->fbo, x, y, w, h, fb_address + dstByteOffset, stride, destFormat, tag))
	{
		gpuStats.perFrame.numReadbacks++;
		return;
	}
	PrepareVideoMemoryAccess(fb_address + dstByteOffset, dstSize);
	destPtr = GetPointerWriteUnchecked(fb_address + dstByteOffset);

	/* We always need to convert from the framebuffer native format.
	 * Right now that's always 8888. */
	DEBUG_LOG(LOG_FrameBuf, "Reading framebuffer to mem, fb_address = %08x, ptr=%p", fb_address, destPtr);

	if (channel == RASTER_DEPTH)
		fbm_read_depth(m, vfb->fbo,
			x * vfb->renderScaleFactor, y * vfb->renderScaleFactor,
			w * vfb->renderScaleFactor, h * vfb->renderScaleFactor, (uint16_t *)destPtr, stride, w, h, mode);
	else
		draw_read_framebuffer(m->draw, vfb->fbo, channel == RASTER_COLOR ? DRAW_ASPECT_COLOR : DRAW_ASPECT_DEPTH, x, y, w, h, destFormat, destPtr, stride, mode, tag);

	if (mode == DRAW_READBACK_BLOCK)
		gpuStats.perFrame.numBlockingReadbacks++;
	else
		gpuStats.perFrame.numReadbacks++;
}

static void read_to_memory(framebuffer_manager_t *m, VirtualFramebuffer *vfb, int x, int y, int w, int h, RasterChannel channel, DrawReadback mode, const char *tag)
{
	fbm_update_video(m, vfb);
	if (!vfb || !vfb->fbo)
		return;

	/* Clamp to bufferWidth. Sometimes block transfers can cause this to hit. */
	if (x + w >= vfb->bufferWidth)
		w = vfb->bufferWidth - x;
	if (m->gameUsesSequentialCopies)
	{
		/* Ignore the x/y/etc., read the entire thing.  See below. */
		x = 0;
		y = 0;
		w = vfb->width;
		h = vfb->height;
		vfb->memoryUpdated = true;
		vfb->usageFlags |= FB_USAGE_DOWNLOAD;
	}
	else if (x == 0 && y == 0 && w == vfb->width && h == vfb->height)
	{
		/* Mark it as fully downloaded until next render to it. */
		if (channel == RASTER_COLOR)
			vfb->memoryUpdated = true;
		vfb->usageFlags |= FB_USAGE_DOWNLOAD;
	}
	else
	{
		/* Some games (like Grand Knights History) copy subranges very frequently: then all of it is read at once. */
		if (m->copyFrame != gpuStats.totals.numFlips || m->copyAddress != vfb->fb_address)
		{
			m->copyFrame = gpuStats.totals.numFlips;
			m->copyAddress = vfb->fb_address;
			m->copyCount = 0;
		}
		if (++m->copyCount > FREQUENT_SEQUENTIAL_COPIES)
			m->gameUsesSequentialCopies = true;
	}

	/* This handles any required stretching internally. */
	read_back(m, vfb, x, y, w, h, channel, mode, tag);

	draw_invalidate(m->draw);
	texture_cache_forget_last(m->textureCache);
	fbm_rebind(m, "RebindFramebuffer - ReadFramebufferToMemory");
}

static void flush_before_copy(framebuffer_manager_t *m)
{
	draw_engine_flush_depth(m->drawEngine);
	/* Flush anything not yet drawn before blitting, downloading, or uploading.
	 * This might be a stalled list, or unflushed before a block transfer, etc.
	 * Only bother if any draws are pending. */
	if (draw_engine_pending(m->drawEngine))
	{
		/* This looks at a lot of state that does not matter here. */
		bool changed;

		fbm_set_render_target(m, gstate_c_is_dirty(DIRTY_FRAMEBUF), gstate_c.skipDrawReason, &changed);
		draw_engine_flush(m->drawEngine);
	}
}

void fbm_download_for_clut(framebuffer_manager_t *m, u32 fb_address, u32 loadBytes)
{
	VirtualFramebuffer *vfb = vfb_at(m, fb_address);
	/* Without an fbo there's nothing to read back (ReadbackFramebuffer would read the backbuffer instead). */
	if (vfb && vfb->fb_stride != 0 && vfb->fbo)
	{
		const u32 bpp = BufferFormatBytesPerPixel(vfb->fb_format);
		int x = 0;
		int y = 0;
		int pixels = loadBytes / bpp;
		/* The height will be 1 for each stride or part thereof. */
		int w = MIN(pixels % vfb->fb_stride, (int)vfb->width);
		int h = MIN((pixels + vfb->fb_stride - 1) / vfb->fb_stride, (int)vfb->height);

		if (w == 0 || h > 1)
		{
			/* Exactly aligned, or more than one row. */
			w = MIN(vfb->fb_stride, vfb->width);
		}

		/* We might still have a pending draw to the fb in question, flush if so. */
		flush_before_copy(m);

		/* No need to download if we already have it. */
		if (w > 0 && h > 0 && !vfb->memoryUpdated && vfb->clutUpdatedBytes < loadBytes)
		{
			/* We intentionally don't try to optimize into a full download here - we don't want to over download. */

			/* CLUT framebuffers are often incorrectly estimated in size. */
			if (x == 0 && y == 0 && w == vfb->width && h == vfb->height)
				vfb->memoryUpdated = true;
			vfb->clutUpdatedBytes = loadBytes;

			/* This function now handles scaling down internally. */
			read_back(m, vfb, x, y, w, h, RASTER_COLOR, DRAW_READBACK_BLOCK, "FramebufferMemoryRead");

			texture_cache_forget_last(m->textureCache);
			fbm_rebind(m, "RebindFramebuffer - DownloadFramebufferForClut");
		}
	}
}

void fbm_rebind(framebuffer_manager_t *m, const char *tag)
{
	draw_invalidate(m->draw);
	/* Needed for D3D11 to run validation clean. I don't think it's actually an issue.
	 * texture_cache_forget_last(m->textureCache); */
	if (m->currentRenderVfb && m->currentRenderVfb->fbo)
	{
		draw_bind_target(m->draw, m->currentRenderVfb->fbo, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, tag);
	}
	else if (m->currentRenderVfb && !m->useBufferedRendering)
		draw_bind_target(m->draw, NULL, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, tag);
	else
	{
		/* This can happen (like it does in Parappa) when a frame starts with copies instead of rendering.
		 * Let's do nothing and assume it'll take care of itself. */
	}
	gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

void fbm_release_pipelines(framebuffer_manager_t *m)
{
	draw_drop(m->stencilWriteSampler);
	draw_drop(m->stencilWritePipeline);
	draw_drop(m->depthReadbackSampler);
	draw_drop(m->depthReadbackPipeline);
}

void fbm_device_lost(framebuffer_manager_t *m)
{
	fbm_destroy_all(m);

	presentation_set_device(&m->presentation, NULL);
	draw2d_set_device(&m->draw2D, NULL);

	fbm_release_pipelines(m);

	m->draw = NULL;
}

void fbm_device_restore(framebuffer_manager_t *m, DrawContext *draw)
{
	m->draw = draw;
	draw2d_set_device(&m->draw2D, m->draw);
	presentation_set_device(&m->presentation, m->draw);
	fbm_make_pipelines(m);
}

static void set_vertex(Draw2DVertex *vertex, float x, float y, float u, float v)
{
	vertex->x = x;
	vertex->y = y;
	vertex->u = u;
	vertex->v = v;
}

static void draw_active_texture(framebuffer_manager_t *m, float x, float y, float w, float h, float destW, float destH, float u0, float v0, float u1, float v1, bool linear, bool depth)
{
	const float invDestW = 2.0f / destW;
	const float invDestH = 2.0f / destH;
	const float x0 = x * invDestW - 1.0f;
	const float y0 = y * invDestH - 1.0f;
	const float x1 = (x + w) * invDestW - 1.0f;
	const float y1 = (y + h) * invDestH - 1.0f;
	Draw2DVertex strip[4];

	set_vertex(&strip[0], x0, y0, u0, v0);
	set_vertex(&strip[1], x1, y0, u1, v0);
	set_vertex(&strip[2], x0, y1, u0, v1);
	set_vertex(&strip[3], x1, y1, u1, v1);
	draw2d_strip(&m->draw2D, NULL, strip, 4, linear, draw2d_pipeline(&m->draw2D, depth ? DRAW2D_ENCODE_R16_TO_DEPTH : DRAW2D_COPY_COLOR), 0.0f, 0.0f, 0);

	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
}

static void blit(framebuffer_manager_t *m, VirtualFramebuffer *dst, int dstX, int dstY, VirtualFramebuffer *src, int srcX, int srcY, int w, int h, int bpp, RasterChannel channel, const char *tag)
{
	bool useBlit;
	bool useCopy;
	float srcXFactor;
	float srcYFactor;
	int srcBpp;
	int srcX1;
	int srcX2;
	int srcY1;
	int srcY2;
	float dstXFactor;
	float dstYFactor;
	int dstBpp;
	int dstX1;
	int dstX2;
	int dstY1;
	int dstY2;

	fbm_update_video(m, src);
	fbm_update_video(m, dst);
	if (!dst->fbo || !src->fbo || !m->useBufferedRendering)
	{
		/* This can happen if they recently switched from non-buffered. */
		return;
	}

	if (channel == RASTER_DEPTH && !m->draw->caps.fragmentShaderDepthWriteSupported)
	{
		/* Can't do anything :( */
		return;
	}

	/* Perform a little bit of clipping first.
	 * Block transfer coords are unsigned so I don't think we need to clip on the left side.. Although there are
	 * other uses for BlitFramebuffer. */
	if (dstX + w > dst->bufferWidth)
		w -= dstX + w - dst->bufferWidth;
	if (dstY + h > dst->bufferHeight)
		h -= dstY + h - dst->bufferHeight;
	if (srcX + w > src->bufferWidth)
		w -= srcX + w - src->bufferWidth;
	if (srcY + h > src->bufferHeight)
		h -= srcY + h - src->bufferHeight;

	if (w <= 0 || h <= 0)
	{
		/* The whole rectangle got clipped. */
		return;
	}

	useBlit = channel == RASTER_COLOR ? m->draw->caps.framebufferBlitSupported : false;
	useCopy = channel == RASTER_COLOR ? m->draw->caps.framebufferCopySupported : false;
	if (src != dst && (dst == m->currentRenderVfb || dst->fbo->multiSampleLevel != 0 || src->fbo->multiSampleLevel != 0))
	{
		/* If already bound, using either a blit or a copy is unlikely to be an optimization.
		 * So we're gonna use a raster draw instead. Also multisampling has problems with copies currently. */
		useBlit = false;
		useCopy = false;
	}

	srcXFactor = src->renderScaleFactor;
	srcYFactor = src->renderScaleFactor;
	srcBpp = BufferFormatBytesPerPixel(vfb_format(src, channel));
	if (srcBpp != bpp && bpp != 0)
	{
		/* If we do this, we're kinda in nonsense territory since the actual formats won't match (unless intentionally blitting black or white). */
		srcXFactor = (srcXFactor * bpp) / srcBpp;
	}
	srcX1 = srcX * srcXFactor;
	srcX2 = (srcX + w) * srcXFactor;
	srcY1 = srcY * srcYFactor;
	srcY2 = (srcY + h) * srcYFactor;

	dstXFactor = dst->renderScaleFactor;
	dstYFactor = dst->renderScaleFactor;
	dstBpp = BufferFormatBytesPerPixel(vfb_format(dst, channel));
	if (dstBpp != bpp && bpp != 0)
	{
		/* If we do this, we're kinda in nonsense territory since the actual formats won't match (unless intentionally blitting black or white). */
		dstXFactor = (dstXFactor * bpp) / dstBpp;
	}
	dstX1 = dstX * dstXFactor;
	dstX2 = (dstX + w) * dstXFactor;
	dstY1 = dstY * dstYFactor;
	dstY2 = (dstY + h) * dstYFactor;

	if (src == dst && srcX == dstX && srcY == dstY)
	{
		/* Let's just skip a copy where the destination is equal to the source. */
		WARN_LOG_ONCE(blitSame, LOG_G3D, "Skipped blit with equal dst and src");
		return;
	}

	if (useCopy)
	{
		/* glBlitFramebuffer can clip, but glCopyImageSubData is more restricted.
		 * In case the src goes outside, we just skip the optimization in that case. */
		const bool sameSize = dstX2 - dstX1 == srcX2 - srcX1 && dstY2 - dstY1 == srcY2 - srcY1;
		const bool srcInsideBounds = srcX2 <= src->renderWidth && srcY2 <= src->renderHeight;
		const bool dstInsideBounds = dstX2 <= dst->renderWidth && dstY2 <= dst->renderHeight;
		const bool xOverlap = src == dst && srcX2 > dstX1 && srcX1 < dstX2;
		const bool yOverlap = src == dst && srcY2 > dstY1 && srcY1 < dstY2;

		if (sameSize && srcInsideBounds && dstInsideBounds && !(xOverlap && yOverlap))
		{
			draw_copy_framebuffer(m->draw, src->fbo, srcX1, srcY1, dst->fbo, dstX1, dstY1, dstX2 - dstX1, dstY2 - dstY1, channel == RASTER_COLOR ? DRAW_ASPECT_COLOR : DRAW_ASPECT_DEPTH, tag);
			return;
		}
	}

	if (useBlit)
	{
		draw_blit_framebuffer(m->draw, src->fbo, srcX1, srcY1, srcX2, srcY2, dst->fbo, dstX1, dstY1, dstX2, dstY2, channel == RASTER_COLOR ? DRAW_ASPECT_COLOR : DRAW_ASPECT_DEPTH, FB_BLIT_NEAREST, tag);
	}
	else
	{
		const Draw2DPipeline *pipeline = draw2d_pipeline(&m->draw2D, channel == RASTER_COLOR ? DRAW2D_COPY_COLOR : DRAW2D_COPY_DEPTH);
		DrawFramebuffer *srcFBO = src->fbo;

		if (src == dst)
		{
			DrawFramebuffer *tempFBO = fbm_temp_fbo(m, TEMP_FBO_BLIT, src->renderWidth, src->renderHeight);
			/* We need to copy to the temp using only the source coordinates, since those are the ones we read in the next blit. */
			fbm_blit_raster(m, src->fbo, srcX1, srcY1, srcX2, srcY2, tempFBO, srcX1, srcY1, srcX2, srcY2, false, dst->renderScaleFactor, pipeline, tag);
			srcFBO = tempFBO;
		}
		fbm_blit_raster(m, srcFBO, srcX1, srcY1, srcX2, srcY2, dst->fbo, dstX1, dstY1, dstX2, dstY2, false, dst->renderScaleFactor, pipeline, tag);
	}

	draw_invalidate(m->draw);

	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
}

/* The input is raw pixel coordinates, scale not taken into account. */
void fbm_blit_raster(framebuffer_manager_t *m, DrawFramebuffer *src, float srcX1, float srcY1, float srcX2, float srcY2, DrawFramebuffer *dest, float destX1, float destY1, float destX2, float destY2, bool linearFilter, int scaleFactor, const Draw2DPipeline *pipeline, const char *tag)
{
	int destW;
	int destH;
	int srcW;
	int srcH;

	if (!src || !dest || !pipeline)
	{
		/* Nothing we can do, other than trying to catch it in debug with the asserts above. */
		return;
	}

	if (pipeline->info.writeChannel == RASTER_DEPTH)
	{
	}

	draw_framebuffer_size(m->draw, src, &srcW, &srcH);
	draw_framebuffer_size(m->draw, dest, &destW, &destH);

	/* Unbind the texture first to avoid the D3D11 hazard check (can't set render target to things bound as textures and vice versa, not even temporarily). */
	draw_bind_texture(m->draw, 0, NULL);
	/* This will get optimized away in case it's already bound (in VK and GL at least..) */
	draw_bind_target(m->draw, dest, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, tag ? tag : "BlitUsingRaster");
	draw_bind_framebuffer_texture(m->draw, src, 0, pipeline->info.readChannel == RASTER_COLOR ? DRAW_ASPECT_COLOR : DRAW_ASPECT_DEPTH, DRAW_ALL_LAYERS);

	if (destX1 == 0.0f && destY1 == 0.0f && destX2 >= destW && destY2 >= destH)
	{
		/* We overwrite the whole channel of the framebuffer, so we can invalidate the current contents. */
		draw_invalidate_framebuffer(m->draw, FB_INVALIDATION_LOAD, pipeline->info.writeChannel == RASTER_COLOR ? DRAW_ASPECT_COLOR : DRAW_ASPECT_DEPTH);
	}

	set_viewport(m, 0, 0, dest->width, dest->height);
	draw_set_scissor(m->draw, 0, 0, (int)dest->width, (int)dest->height);

	draw2d_blit(&m->draw2D, pipeline, srcX1, srcY1, srcX2, srcY2, destX1, destY1, destX2, destY2, (float)srcW, (float)srcH, (float)destW, (float)destH, linearFilter, scaleFactor);

	gstate_c_dirty(DIRTY_ALL_RENDER_STATE);
}

static int layers(void)
{
	return gstate_c_use(GPU_USE_SINGLE_PASS_STEREO) ? 2 : 1;
}

VirtualFramebuffer *fbm_resolve_to_format(framebuffer_manager_t *m, VirtualFramebuffer *src, GEBufferFormat newFormat)
{
	/* Look for an identical framebuffer with the new format */

	VirtualFramebuffer *vfb = NULL;
	size_t i;

	for (i = 0; i < RBUF_LEN(m->vfbs); i++)
	{
		VirtualFramebuffer *dest = m->vfbs[i];

		if (dest == src)
			continue;

		if (dest->fb_address == src->fb_address && vfb_stride_in_bytes(dest) == vfb_stride_in_bytes(src) && dest->fb_format == newFormat)
		{
			vfb = dest;
			break;
		}
	}

	if (!vfb)
	{
		float widthFactor;
		char tag[128];
		/* Create a clone! */
		vfb = new_vfb();
		*vfb = *src;

		/* Adjust width by bpp. */
		widthFactor = (float)BufferFormatBytesPerPixel(vfb->fb_format) / (float)BufferFormatBytesPerPixel(newFormat);

		vfb->width *= widthFactor;
		vfb->bufferWidth *= widthFactor;
		vfb->renderWidth *= widthFactor;
		vfb->drawnWidth *= widthFactor;
		vfb->newWidth *= widthFactor;
		vfb->safeWidth *= widthFactor;

		vfb->fb_format = newFormat;
		/* stride stays the same since it's in pixels. */

		WARN_LOG(LOG_FrameBuf, "Creating %s clone of %08x/%08x/%s (%dx%d -> %dx%d)", GeBufferFormatToString(newFormat), src->fb_address, src->z_address, GeBufferFormatToString(src->fb_format), src->width, src->height, vfb->width, vfb->height);

		FormatFramebufferName(vfb, tag, sizeof(tag));
		vfb->fbo = draw_new_framebuffer(m->draw, vfb->renderWidth, vfb->renderHeight, layers(), 0, true, tag);
		RBUF_PUSH(m->vfbs, vfb);
	}

	/* OK, now resolve it so we can texture from it.
	 * This will do any necessary reinterprets. */
	copy_to_color(m, vfb);
	/* Now we consider the resolved one the latest at the address (though really, we could make them equivalent?). */
	vfb->colorBindSeq = m->bindSeq++;
	return vfb;
}
