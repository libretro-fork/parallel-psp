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

/* Simulation of the hardware video/audio decoders.
 * High level emulation: the PSMF demuxed with libretro-common's rpsmf, the video decoded by
 * AvcDecoder (rh264), the audio by MpegDemux and the audio decoders. */

#pragma once

#include "Common/Serialize/Serializer.h"

typedef struct media_engine media_engine_t;

media_engine_t *media_engine_new(void);
void media_engine_free(media_engine_t *e);
/* Resolves device-owned frames before a graphics context is destroyed. */
void media_engines_release_gpu(void);
/* Around the loading of a state, which makes them again: their parts are kept for it. */
void media_engines_hold(bool hold);
void media_engine_state(PointerWrap *p, media_engine_t *e);

/* A movie whose first size bytes, with its header, are at data. ring_size is how much of it is held. */
bool media_engine_load(media_engine_t *e, const u8 *data, int size, int ring_size);
/* From the start again. */
void media_engine_reload(media_engine_t *e);
/* What there is of the video stream is decoded from now on. */
bool media_engine_open(media_engine_t *e);
/* Returns how much was added: all, or nothing if the ring is too full. */
int media_engine_add(media_engine_t *e, const u8 *data, int size);
/* How much can be. */
int media_engine_space(const media_engine_t *e);
int media_engine_audio_space(const media_engine_t *e);

/* A video stream the game says there is. */
void media_engine_add_video_stream(media_engine_t *e, int number);
bool media_engine_set_video_stream(media_engine_t *e, int number);
void media_engine_set_audio_stream(media_engine_t *e, int number);

/* The next frame, in one of GE_CMODE_*. With skip its pixels aren't wanted. False if there is none. */
bool media_engine_step(media_engine_t *e, int pixel_mode, bool skip);
/* The last step ended because the decoder wants more time. */
bool media_engine_is_busy(const media_engine_t *e);
/* False if it isn't there yet. */
bool media_engine_seek(media_engine_t *e, s64 time_stamp, int pixel_mode);
/* PMP (homebrew) video: one access unit decoded. True when there is a new frame. */
bool media_engine_decode_unit(media_engine_t *e, const u8 *data, int size, int pixel_mode);
/* Sets the time stamps to 0, for such a video. */
void media_engine_start_pmp(media_engine_t *e);

/* The current frame, in the pixel mode it was last converted to, and its size. NULL without one. */
const u8 *media_engine_frame(media_engine_t *e, int *width, int *height);
int media_engine_width(const media_engine_t *e);
/* Writes it to the game's memory, and tells the GPU. stride is in pixels. */
void media_engine_write(media_engine_t *e, u32 address, int stride, int pixel_mode);
void media_engine_write_range(media_engine_t *e, u32 address, int stride, int pixel_mode,
	int x, int y, int width, int height);
/* The clipped rectangle of a frame as rows of a PSP's picture, swizzled if asked. Returns the bytes at
 * dest the caller must own: a line's times height, and if it's swizzled of whole blocks of 8 lines. */
int media_engine_write_rows(u8 *dest, bool swizzle, int stride, int pixel_mode, const u8 *src,
	int src_width, int src_height, int x, int y, int width, int height);

/* A frame of audio, 2048 samples in stereo. Returns the bytes, 0 if there is none. */
int media_engine_audio(media_engine_t *e, u32 address);

/* From the start of the movie. The video's is after the current frame. */
s64 media_engine_video_time(const media_engine_t *e);
s64 media_engine_audio_time(const media_engine_t *e);
s64 media_engine_duration(const media_engine_t *e);
bool media_engine_video_ended(const media_engine_t *e);
bool media_engine_audio_ended(media_engine_t *e);
