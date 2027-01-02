/* Copyright (c) 2013- PPSSPP Project.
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

/* Decodes the PSP's audio formats frame by frame, on libretro-common. Does not demux. */

#pragma once

#include "Common/Serialize/Serializer.h"
#include "Core/HLE/sceAudiocodec.h"

/* All zeroes is one that isn't open. */
typedef struct
{
	int codec;       /* PSP_CODEC_*, 0 if it isn't open */
	int channels;
	int sample_rate;
	int block_align;
	void *lib;       /* the format's decoder. AAC and Atrac3+ make it of their first frame */
	u16 aac_config;
	bool joint_stereo;
	bool failed;
} audio_decoder_t;

/* Closes what was open. AAC goes by the sample rate and channels where its stream doesn't say, Atrac3
 * and Atrac3+ by the channels and the bytes of a frame. */
void audio_decoder_open(audio_decoder_t *d, int codec, int sample_rate, int channels, int block_align, bool joint_stereo);
void audio_decoder_close(audio_decoder_t *d);
/* Makes an Atrac3+ decoder now rather than at its first frame. */
void audio_decoder_prepare(audio_decoder_t *d);
/* What closing keeps for the next one. */
void audio_decoder_free_spares(void);
/* Forgets what is left of the frames before, as at a seek. */
void audio_decoder_reset(audio_decoder_t *d);
/* Can come late, but before the first frame. */
void audio_decoder_set_channels(audio_decoder_t *d, int channels);

/* Decodes the frame at in to 16 bits with out_channels (1 or 2) interleaved, straight to out where the
 * format allows. out can be NULL: then it only goes on.
 * consumed can include skipped metadata. samples is for each channel, and if it isn't 0 at first,
 * there are at most that many for Atrac3 and Atrac3+. Both can be NULL.
 * After a frame that fails, out can hold silence. */
bool audio_decoder_decode(audio_decoder_t *d, const u8 *in, int size, int *consumed, int out_channels, s16 *out, int *samples);
/* The same, for the SAS thread. */
bool audio_decoder_decode_sas(audio_decoder_t *d, const u8 *in, int size, int *consumed, int out_channels, s16 *out, int *samples);

/* What it carries from frame to frame, so that it goes on after a load exactly as it would have. If
 * the state is none it can take (of an older or another decoder), it starts over as at a seek.
 * d is NULL to leave out what is there. */
void audio_decoder_state(PointerWrap *p, audio_decoder_t *d);

const char *audio_codec_name(int codec);
bool audio_codec_is_valid(int codec);
