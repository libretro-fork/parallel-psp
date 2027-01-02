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

/* A plain "hand it one access unit, get a frame back" H.264 decoder: the frontend's, or libretro-common's
 * rh264.
 *
 * sceVideocodec uses it as it is, sceMpeg through MediaEngine, which has the demuxer and the ring buffer
 * of the older interface around it.
 *
 * Output is 8-bit YUV 4:2:0 planes, cropped to the picture shown; the caller converts. */

#pragma once

#include <stddef.h>

#include "Common/Serialize/Serializer.h"

typedef struct avc_decoder avc_decoder_t;
struct video_hw_frame;
struct retro_video_decode_interface;

/* What the last decode or drain did. */
enum
{
	AVC_UNUSABLE = -2,   /* a frame out that could not be used */
	AVC_REFUSED  = -1,   /* the unit was no good */
	AVC_NOTHING  = 0,    /* H.264 reorders, so a frame is not produced for every unit: that is no error */
	AVC_FRAME    = 1,
	AVC_BUSY     = 2     /* the same unit has to be offered again */
};

/* For decoders made from then on. NULL for none. */
void avc_set_frontend_decoder(const struct retro_video_decode_interface *iface);

/* While a state is loaded, those that are freed are kept for the new ones, which take their state from it. */
void avc_hold_decoders(bool hold);

avc_decoder_t *avc_decoder_new(void);
void avc_decoder_free(avc_decoder_t *d);

/* One access unit. True when a frame came out. With defer its planes may be left with a decoder that has
 * them on the GPU, until avc_decoder_materialize(). */
bool avc_decoder_decode(avc_decoder_t *d, const u8 *data, int size, bool defer);
/* At the end of a stream: the next of the frames held back for reordering, if any. */
bool avc_decoder_drain(avc_decoder_t *d, bool defer);
int avc_decoder_result(const avc_decoder_t *d);
/* Throws away any decoder state, for a seek or a new stream. */
void avc_decoder_flush(avc_decoder_t *d);

/* The frame, until the next one is decoded. */
bool avc_decoder_has_frame(const avc_decoder_t *d);
bool avc_decoder_materialize(avc_decoder_t *d);
/* A lease of it on the GPU. False if the decoder doesn't give any. */
bool avc_decoder_export(avc_decoder_t *d, struct video_hw_frame *frame);
/* Of the last frame there was. */
int avc_decoder_width(const avc_decoder_t *d);
int avc_decoder_height(const avc_decoder_t *d);
/* Y, Cb, Cr. NULL and 0 without a frame, or while it's deferred. Strides are in bytes. */
const u8 *avc_decoder_plane(const avc_decoder_t *d, int index);
int avc_decoder_stride(const avc_decoder_t *d, int index);

/* What it has between access units, as a u32 size and that many bytes. A decoder without a state to give
 * saves 0; one that can't take what was saved (or was given none) starts over, as after a seek.
 * d is NULL to save 0 and to skip what a load has. */
void avc_decoder_state(PointerWrap *p, avc_decoder_t *d);
