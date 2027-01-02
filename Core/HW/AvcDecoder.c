/* Copyright (c) 2026- PPSSPP Project.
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

#include <limits.h>
#include <string.h>

#include <formats/rh264.h>
#include <formats/video_hw_frame.h>
#include <libretro.h>

#include "Common/Data/Collections/Pool.h"
#include "Common/LogOnce.h"
#include "Core/HW/AvcDecoder.h"
#include "GPU/GPUC.h"

struct avc_decoder
{
	rh264_video *lib;               /* NULL while the frontend's is used */
	const struct retro_video_decode_interface *frontend;
	void *frontend_decoder;
	const u8 *planes[3];
	int strides[3];
	int width;
	int height;
	int result;                     /* AVC_* */
	bool has_frame;
	bool deferred;                  /* its planes are still the frontend's */
	bool exported;
	bool reported;
	bool held;                      /* lib still has what it had before the state */
	/* For reporting runs of refused access units rather than one line each */
	bool failing;
	int failed_units;
	int frame_count;
};

static const struct retro_video_decode_interface *frontend_interface;

#define HELD_MOST 2
static rh264_video *held[HELD_MOST];
static int held_count;
static bool holding;

void avc_hold_decoders(bool hold)
{
	holding = hold;
	while (held_count > 0)
		rh264_video_close(held[--held_count]);
}

void avc_set_frontend_decoder(const struct retro_video_decode_interface *iface)
{
	frontend_interface = iface;
}

static void open_decoder(avc_decoder_t *d, bool may_be_held)
{
	d->frontend = frontend_interface;
	if (d->frontend)
		d->frontend_decoder = d->frontend->open();
	if (d->frontend_decoder)
		return;
	d->frontend = NULL;
	d->held     = may_be_held && held_count > 0;
	d->lib      = d->held ? held[--held_count] : rh264_video_open();
	if (!d->lib)
		ERROR_LOG(LOG_ME, "AvcDecoder: couldn't allocate the H.264 decoder");
}

static void close_decoder(avc_decoder_t *d)
{
	d->deferred = false;
	if (d->frontend_decoder)
	{
		if (!d->exported || !gpu_video_close_decoder(d->frontend->close, d->frontend_decoder))
			d->frontend->close(d->frontend_decoder);
	}
	d->exported         = false;
	d->frontend_decoder = NULL;
	if (d->lib && holding && !d->held && held_count < HELD_MOST)
		held[held_count++] = d->lib;
	else if (d->lib)
		rh264_video_close(d->lib);
	d->lib  = NULL;
	d->held = false;
}

avc_decoder_t *avc_decoder_new(void)
{
	avc_decoder_t *d = (avc_decoder_t *)pool_alloc(sizeof(*d));

	if (d)
		open_decoder(d, true);
	return d;
}

void avc_decoder_free(avc_decoder_t *d)
{
	if (!d)
		return;
	close_decoder(d);
	pool_free(d);
}

void avc_decoder_flush(avc_decoder_t *d)
{
	d->has_frame = false;
	d->result    = AVC_NOTHING;
	close_decoder(d);
	d->reported = false;
	open_decoder(d, false);
}

static bool load_state(avc_decoder_t *d, const u8 *data, size_t size)
{
	/* The frame last handed out is the decoder's no more. */
	d->has_frame = false;
	d->deferred  = false;
	d->result    = AVC_NOTHING;
	if (!d->lib || rh264_video_load_state(d->lib, data, size) != 0)
		return false;
	d->held = false;
	return true;
}

void avc_decoder_state(PointerWrap *p, avc_decoder_t *d)
{
	const bool loading = state_loading(p);
	u32 size           = 0;
	u8 *data;

	if (!loading && d && d->lib)
		size = (u32)rh264_video_state_size(d->lib);
	STATE_DO(p, size);
	data = state_lend(p, size);
	if (!data || state_failed(p))
	{
		if (d && d->held)
			avc_decoder_flush(d);
		return;
	}
	if (!loading)
	{
		if (size && rh264_video_save_state(d->lib, data, size) != size)
			state_fail(p);
	}
	else if (d && (!size || !load_state(d, data, size)))
		avc_decoder_flush(d);
}

static bool take_frontend_frame(avc_decoder_t *d, const struct retro_video_decode_frame *frame, bool deferred)
{
	const unsigned chroma_width = (frame->width + 1) / 2;
	int i;

	d->has_frame = false;
	d->deferred  = false;
	if (!frame->width || !frame->height || frame->width > INT_MAX || frame->height > INT_MAX)
		return false;
	for (i = 0; i < 3; i++)
	{
		d->planes[i]  = frame->planes[i];
		d->strides[i] = (int)frame->strides[i];
	}
	d->width  = (int)frame->width;
	d->height = (int)frame->height;
	if (!d->reported)
	{
		INFO_LOG(LOG_ME, "AvcDecoder: frontend %s H.264 decoding active (%dx%d)",
			frame->hardware ? "hardware" : "software", d->width, d->height);
		d->reported = true;
	}
	d->has_frame = deferred || (d->planes[0] && d->planes[1] && d->planes[2]
		&& frame->strides[0] >= frame->width && frame->strides[0] <= INT_MAX
		&& frame->strides[1] >= chroma_width && frame->strides[1] <= INT_MAX
		&& frame->strides[2] >= chroma_width && frame->strides[2] <= INT_MAX);
	d->deferred  = d->has_frame && deferred;
	return d->has_frame;
}

static bool take_frame(avc_decoder_t *d)
{
	int w = 0, h = 0, cw = 0, ch = 0;

	/* Everything downstream indexes the three planes as 8-bit 4:2:0, which is all the PSP's
	 * encoder produced. Anything else would be read as if it were, so say so and drop the frame
	 * rather than converting garbage. */
	if (rh264_video_bit_depth(d->lib) != 8)
	{
		WARN_LOG(LOG_ME, "AvcDecoder: %d-bit frame, ignoring it", rh264_video_bit_depth(d->lib));
		return false;
	}
	d->planes[0] = rh264_video_plane(d->lib, 0, &d->strides[0], &w, &h);
	d->planes[1] = rh264_video_plane(d->lib, 1, &d->strides[1], &cw, &ch);
	d->planes[2] = rh264_video_plane(d->lib, 2, &d->strides[2], &cw, &ch);
	if (!d->planes[0] || !d->planes[1] || !d->planes[2] || cw != (w + 1) / 2 || ch != (h + 1) / 2)
	{
		WARN_LOG(LOG_ME, "AvcDecoder: frame not 4:2:0, ignoring it");
		return false;
	}
	d->width     = w;
	d->height    = h;
	d->has_frame = w > 0 && h > 0;
	return d->has_frame;
}

static bool can_defer(const avc_decoder_t *d, bool wanted)
{
	return wanted && d->frontend_decoder && d->frontend->interface_version >= 2
		&& d->frontend->decode_ex && d->frontend->drain_ex && d->frontend->get_frame;
}

static bool take_result(avc_decoder_t *d, const struct retro_video_decode_frame *frame, bool deferred)
{
	const bool taken = d->frontend_decoder ? take_frontend_frame(d, frame, deferred) : take_frame(d);

	d->result = taken ? AVC_FRAME : AVC_UNUSABLE;
	d->frame_count++;
	return taken;
}

bool avc_decoder_decode(avc_decoder_t *d, const u8 *data, int size, bool defer)
{
	const bool deferred = can_defer(d, defer);
	struct retro_video_decode_frame frame;
	int r;

	d->deferred  = false;
	d->has_frame = false;
	d->result    = AVC_REFUSED;
	if ((!d->lib && !d->frontend_decoder) || !data || size <= 0)
		return false;

	memset(&frame, 0, sizeof(frame));
	if (deferred)
		r = d->frontend->decode_ex(d->frontend_decoder, data, (size_t)size, &frame, RETRO_VIDEO_DECODE_DEFER_PLANES);
	else if (d->frontend_decoder)
		r = d->frontend->decode(d->frontend_decoder, data, (size_t)size, &frame);
	else
		r = rh264_video_decode(d->lib, data, (size_t)size);
	if (r < 0)
	{
		/* A unit the decoder refuses leaves the pictures predicted from it wrong until the next
		 * key frame. That is a damaged or unsupported stream, not a decoder fault. */
		d->failed_units++;
		if (!d->failing)
		{
			WARN_LOG(LOG_ME, "AvcDecoder: access unit %d (%d bytes) refused", d->frame_count + d->failed_units, size);
			d->failing = true;
		}
		return false;
	}
	if (r == AVC_BUSY)
	{
		d->result = AVC_BUSY;
		return false;
	}
	if (d->failing)
	{
		WARN_LOG(LOG_ME, "AvcDecoder: decoding again, %d access units were refused", d->failed_units);
		d->failing      = false;
		d->failed_units = 0;
	}
	if (r != AVC_FRAME)
	{
		d->result = AVC_NOTHING;
		return false;
	}
	return take_result(d, &frame, deferred);
}

bool avc_decoder_drain(avc_decoder_t *d, bool defer)
{
	const bool deferred = can_defer(d, defer);
	struct retro_video_decode_frame frame;

	d->deferred  = false;
	d->has_frame = false;
	d->result    = AVC_NOTHING;
	memset(&frame, 0, sizeof(frame));
	if (d->frontend_decoder)
	{
		d->result = deferred
			? d->frontend->drain_ex(d->frontend_decoder, &frame, RETRO_VIDEO_DECODE_DEFER_PLANES)
			: d->frontend->drain(d->frontend_decoder, &frame);
		if (d->result != AVC_FRAME)
			return false;
	}
	else if (!d->lib || rh264_video_drain(d->lib) != 0)
		return false;
	return take_result(d, &frame, deferred);
}

int avc_decoder_result(const avc_decoder_t *d)
{
	return d->result;
}

bool avc_decoder_export(avc_decoder_t *d, video_hw_frame_t *frame)
{
	struct retro_video_decode_gpu_frame exported;
	int result;

	if (!d->has_frame || !d->deferred || !d->frontend_decoder
			|| d->frontend->interface_version < 3 || !d->frontend->get_gpu_frame)
	{
		INFO_LOG_ONCE(avcnoexport, LOG_ME, "GPU frame export unavailable (v%u, current=%d, pending=%d)",
			d->frontend ? d->frontend->interface_version : 0, d->has_frame, d->deferred);
		return false;
	}
	memset(&exported, 0, sizeof(exported));
	result = d->frontend->get_gpu_frame(d->frontend_decoder, &exported);
	if (result != 1)
	{
		INFO_LOG_ONCE(avcexportnotready, LOG_ME, "GPU frame export not ready (%d)", result);
		return false;
	}
	if (exported.width != (unsigned)d->width || exported.height != (unsigned)d->height
			|| !exported.image || !exported.wait || !exported.done || !exported.abandon)
	{
		if (exported.abandon)
			exported.abandon(exported.owner, exported.done, exported.done_value);
		return false;
	}
	/* The frontend's lease field by field: the frame carries more (its
	 * colour metadata, absent here) than the interface hands over. */
	memset(frame, 0, sizeof(*frame));
	frame->image          = exported.image;
	frame->plane_views[0] = exported.plane_views[0];
	frame->plane_views[1] = exported.plane_views[1];
	frame->wait           = exported.wait;
	frame->wait_value     = exported.wait_value;
	frame->done           = exported.done;
	frame->done_value     = exported.done_value;
	frame->abandon        = exported.abandon;
	frame->owner          = exported.owner;
	frame->width          = exported.width;
	frame->height         = exported.height;
	frame->layout         = exported.layout;
	frame->yuv            = exported.yuv;
	frame->pixfmt         = exported.pixfmt;
	frame->array_slice    = exported.array_slice;
	frame->crop_x         = exported.crop_x;
	frame->crop_y         = exported.crop_y;
	frame->api            = exported.api;
	d->exported           = true;
	return true;
}

bool avc_decoder_materialize(avc_decoder_t *d)
{
	struct retro_video_decode_frame frame;

	if (!d->has_frame)
		return false;
	if (!d->deferred)
		return true;
	memset(&frame, 0, sizeof(frame));
	if (d->frontend->get_frame(d->frontend_decoder, &frame) == 1
			&& frame.width == (unsigned)d->width && frame.height == (unsigned)d->height
			&& take_frontend_frame(d, &frame, false))
		return true;
	d->has_frame = false;
	d->deferred  = false;
	d->result    = AVC_UNUSABLE;
	return false;
}

bool avc_decoder_has_frame(const avc_decoder_t *d)
{
	return d->has_frame;
}

int avc_decoder_width(const avc_decoder_t *d)
{
	return d->width;
}

int avc_decoder_height(const avc_decoder_t *d)
{
	return d->height;
}

const u8 *avc_decoder_plane(const avc_decoder_t *d, int index)
{
	return d->has_frame && !d->deferred && index >= 0 && index < 3 ? d->planes[index] : NULL;
}

int avc_decoder_stride(const avc_decoder_t *d, int index)
{
	return d->has_frame && !d->deferred && index >= 0 && index < 3 ? d->strides[index] : 0;
}
