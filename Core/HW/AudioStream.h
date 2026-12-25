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

/* The streams that sceAac and sceMp3 play: the game adds data to a buffer, and gets it back decoded. */

#pragma once

#include "Core/HW/AudioDecoder.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct audio_stream audio_stream_t;

struct audio_stream
{
	audio_stream_t *next;    /* by id */
	u32 id;
	audio_decoder_t decoder;

	/* What the game gave: where the audio is in its file, and its buffers. */
	u64 start;
	u64 end;
	u32 buf;
	u32 buf_size;
	u32 pcm;
	u32 pcm_size;

	int freq;                /* used by AAC only? */
	int bit_rate;
	int sample_rate;
	int channels;
	int version;             /* negative until it is known */

	u32 decoded_samples;
	int loops;               /* negative is forever */
	u32 max_samples;         /* of a frame */
	int frames;

	int available;           /* of buf, to be able to recharge data */
	int read_pos;            /* in the file */
	int asked_size;          /* the size of data required to be read from file by the game: only old states have it */
	int next_half;           /* of pcm */

	/* What was added and is not decoded yet. */
	u8 *source;
	int source_start;
	int source_size;
	int source_capacity;
};

/* They are kept in lists. */
audio_stream_t *audio_stream_find(audio_stream_t *list, u32 id);
/* A new one, for a codec, in place of any with that id. NULL without memory. */
audio_stream_t *audio_stream_add(audio_stream_t **list, u32 id, int codec);
bool audio_stream_remove(audio_stream_t **list, u32 id);
void audio_stream_clear(audio_stream_t **list);
void audio_stream_list_state(PointerWrap *p, audio_stream_t **list);

/* Decodes a frame into the next half of the PCM buffer, whose address goes to pcm_addr if that isn't 0.
 * Returns its size. */
u32 audio_stream_decode(audio_stream_t *s, u32 pcm_addr);
/* How much the game can add. */
int audio_stream_needed(const audio_stream_t *s);
/* What is in front of the added data in the buffer. */
int audio_stream_workarea(const audio_stream_t *s);
/* Where the game should add how much from which place in the file. The addresses can be bad. */
void audio_stream_get_info(audio_stream_t *s, u32 buf_addr, u32 size_addr, u32 pos_addr);
/* The game added that much there. */
void audio_stream_added(audio_stream_t *s, int size);
void audio_stream_rewind(audio_stream_t *s);
void audio_stream_seek(audio_stream_t *s, int frame);

#ifdef __cplusplus
}
#endif
