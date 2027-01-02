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

#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Core/HW/AudioStream.h"
#include "Core/MemMapC.h"

/* Lists */

audio_stream_t *audio_stream_find(audio_stream_t *list, u32 id)
{
	while (list && list->id != id)
		list = list->next;
	return list;
}

audio_stream_t *audio_stream_add(audio_stream_t **list, u32 id, int codec)
{
	audio_stream_t *s = (audio_stream_t *)pool_alloc(sizeof(*s));

	if (!s)
		return NULL;
	s->id          = id;
	s->freq        = -1;
	s->sample_rate = -1;
	s->version     = -1;
	s->loops       = -1;
	audio_decoder_open(&s->decoder, codec, 44100, 2, 0, false);

	audio_stream_remove(list, id);
	while (*list && (*list)->id < id)
		list = &(*list)->next;
	s->next = *list;
	*list   = s;
	return s;
}

bool audio_stream_remove(audio_stream_t **list, u32 id)
{
	audio_stream_t *s;

	while (*list && (*list)->id != id)
		list = &(*list)->next;
	s = *list;
	if (!s)
		return false;
	*list = s->next;
	audio_decoder_close(&s->decoder);
	pool_free(s->source);
	pool_free(s);
	return true;
}

void audio_stream_clear(audio_stream_t **list)
{
	while (*list)
		audio_stream_remove(list, (*list)->id);
}

/* What was added */

static void drop_source(audio_stream_t *s)
{
	s->available    = 0;
	s->source_start = 0;
	s->source_size  = 0;
}

/* Room for size more bytes. NULL without memory. */
static u8 *grow_source(audio_stream_t *s, int size)
{
	const int wanted = s->source_size + size;

	if (s->source_start + wanted > s->source_capacity)
	{
		/* Half of it at least is free then, or it is made so. */
		if (wanted > s->source_capacity / 2)
		{
			const int capacity = wanted < 0x2000 ? 0x4000 : wanted * 2;
			u8 *grown          = (u8 *)pool_resize(s->source, capacity);

			if (!grown)
				return NULL;
			s->source          = grown;
			s->source_capacity = capacity;
		}
		memmove(s->source, s->source + s->source_start, s->source_size);
		s->source_start = 0;
	}
	s->source_size = wanted;
	return s->source + s->source_start + wanted - size;
}

/* The decoder takes whole frames, so find the sync here. */
static int find_mp3_sync(const u8 *data, int size)
{
	int i;

	for (i = 0; i < size - 2; i++)
		if (data[i] == 0xFF && (data[i + 1] & 0xC0) == 0xC0)
			return i;
	return 0;
}

/* The stream is over once the decoder has consumed up to its end, whatever is still sitting in
 * the buffer. A game can hand us more than the file actually had - audio/mp3/stream notifies
 * the full size it asked for even when the read came up short - and the hardware won't decode
 * that tail, it just reports the end. A stream that still has loops left was already rewound,
 * so this only stops us for good. */
static bool at_end(const audio_stream_t *s)
{
	return (s64)s->read_pos - s->available >= (s64)s->end;
}

u32 audio_stream_decode(audio_stream_t *s, u32 pcm_addr)
{
	const u32 half    = s->pcm_size / 2;
	const u32 address = s->pcm + s->next_half * s->pcm_size / 2;
	u8 *out           = GetPointerWriteRangeOrException(address, half);
	u32 bytes         = 0;
	bool end          = at_end(s);

	if (pcm_addr)
		WriteOrException_U32(address, pcm_addr);

	if (!end && s->source_size)
	{
		const u8 *data = s->source + s->source_start;
		int used       = 0;
		int samples    = 0;
		int sync       = 0;

		if (s->decoder.codec == PSP_CODEC_MP3)
			sync = find_mp3_sync(data, s->source_size);
		audio_decoder_decode(&s->decoder, data + sync, s->source_size - sync, &used, 2, (s16 *)out, &samples);
		bytes = samples * 2 * sizeof(s16);

		/* Nothing was output, hopefully we're at the end of the stream. */
		if (bytes == 0 && used == 0)
			drop_source(s);
		else
		{
			/* Don't count stereo. */
			s->decoded_samples += samples;
			used               += sync;
			s->source_start    += used;
			s->source_size     -= used;
			/* (the available size is now used to know if we can read again from file and how many to read) */
			s->available       -= used;
		}
	}

	/* Check again now that the decode has consumed more. The hardware rewinds in the same call that
	 * decodes the last frame, so the sum reads back as zero right after it (audio/mp3/getsumdecoded). */
	end = at_end(s);
	if (end && s->loops != 0)
	{
		s->decoded_samples = 0;
		s->read_pos        = (int)s->start;
		if (s->loops > 0)
			s->loops--;
	}

	/* If we didn't decode anything, we fill this half of the buffer with zeros. */
	if (bytes == 0 && !end)
	{
		bytes = half;
		if (out)
			memset(out, 0, half);
	}
	/* TODO: Not sure it actually zeros this out. */
	else if (bytes < half && out)
		memset(out + bytes, 0, half - bytes);

	s->next_half ^= 1;
	return bytes;
}

int audio_stream_workarea(const audio_stream_t *s)
{
	/* Note that this is 31 bytes more than the max layer 3 frame size. */
	return s->decoder.codec == PSP_CODEC_MP3 ? 0x05c0 : 0;
}

/* Size of each of the two halves the buffer is split into, after the workarea. */
static int half_size(const audio_stream_t *s)
{
	return ((int)s->buf_size - audio_stream_workarea(s)) / 2;
}

/* Where in the buffer (past the workarea) the next added bytes go. The write position simply walks the
 * two halves in turn and wraps around, it doesn't follow the decoder. */
static int write_offset(const audio_stream_t *s)
{
	const int size = half_size(s) * 2;
	s64 pos;

	if (size <= 0)
		return 0;
	pos = ((s64)s->read_pos - (s64)s->start) % size;
	return (int)(pos < 0 ? pos + size : pos);
}

int audio_stream_needed(const audio_stream_t *s)
{
	int available, left, contiguous;

	if (s->decoder.codec == PSP_CODEC_MP3)
	{
		/* The area after the workarea is double buffered: the game may write ahead up to the end
		 * of the half that follows the one the decoder is currently reading from, so a half only
		 * opens up once the decoder has consumed past its end. Decoding a single frame therefore
		 * usually frees nothing at all, which is what the hardware reports (audio/mp3/checkneeded).
		 * Games depend on it: Beats sleeps 50ms every time sceMp3CheckStreamDataNeeded() says it's
		 * behind, so handing back the bytes each decode consumed made it sleep once per frame and
		 * fall to less than half of realtime - badly stuttering custom soundtracks.
		 *
		 * Every case seen so far - the two hardware tests, Beats and Wipeout Pulse - passes the
		 * minimum 8192 byte buffer, so the split being exactly half is unverified for anything
		 * larger. If a game with a bigger buffer ever streams badly, suspect this first: the real
		 * granularity could be a fixed chunk size rather than half of whatever it was given. */
		const int half = half_size(s);
		s64 written, consumed, done, needed;

		/* The end is not considered, except when you've read to it. Compare signed: read_pos can
		 * legitimately go negative (a game can notify a negative size), and unsigned that would look
		 * like the end of the stream instead of what the hardware reports. */
		if ((s64)s->read_pos >= (s64)s->end || half <= 0)
			return 0;
		written  = (s64)s->read_pos - (s64)s->start;
		consumed = written - s->available;
		/* Rounded down - consumed can go negative if a game notifies a negative size. */
		done     = consumed / half - (consumed % half < 0 ? 1 : 0);
		/* Note that this is deliberately not clamped to the buffer size. The hardware reports
		 * 6721 bytes to write for an 8192 byte buffer after notifying a size of -1. */
		needed   = (done + 2) * half - written;
		return needed > 0 ? (int)needed : 0;
	}

	/* TODO: Untested.  Maybe similar to MP3. Never more than there is up to the end of the buffer: the
	 * rest goes to its start, the next time. */
	available  = (int)s->buf_size - s->available;
	left       = (int)s->end - s->read_pos;
	contiguous = half_size(s) * 2 - write_offset(s);
	if (available > contiguous)
		available = contiguous;
	return available < left ? available : left;
}

void audio_stream_added(audio_stream_t *s, int size)
{
	/* Where audio_stream_get_info pointed the game: has to be known before read_pos moves on. */
	const int offset = audio_stream_workarea(s) + write_offset(s);
	/* An old save state has numbers that are already adjusted for what was asked. */
	const int moved  = size - s->asked_size;

	s->asked_size = 0;
	s->read_pos  += moved;
	s->available += moved;

	/* The size is the game's, and can be negative or too much. */
	if (size > 0 && (s64)offset + size <= (s64)s->buf_size && IsValidRange(s->buf + offset, size))
	{
		u8 *to = grow_source(s, size);

		if (to)
			MemcpyFromGuestUnchecked(to, s->buf + offset, size);
	}
}

static void write_info(u32 address, u32 value)
{
	if (IsValidAddress(address))
		WriteUnchecked_U32(value, address);
}

void audio_stream_get_info(audio_stream_t *s, u32 buf_addr, u32 size_addr, u32 pos_addr)
{
	const int size = audio_stream_needed(s);

	write_info(buf_addr, size ? s->buf + audio_stream_workarea(s) + write_offset(s) : 0);
	write_info(size_addr, size);
	write_info(pos_addr, size ? s->read_pos : 0);

	/* Just for old save states. */
	s->asked_size = 0;
}

void audio_stream_seek(audio_stream_t *s, int frame)
{
	/* Note: this doesn't correctly handle padding or slot size, but the PSP doesn't either. */
	const u32 bytes_per_second = (s->max_samples / 8) * s->bit_rate * 1000;

	s->read_pos = (int)(s->start + (frame * bytes_per_second) / s->sample_rate);
	/* Not sure why, but it seems to consistently seek 1 before, maybe in case it's off slightly. */
	if (frame != 0)
		s->read_pos--;
	s->decoded_samples = frame * s->max_samples;
	drop_source(s);
}

void audio_stream_rewind(audio_stream_t *s)
{
	s->read_pos        = (int)s->start;
	s->decoded_samples = 0;
	drop_source(s);
}

/* Save states */

static void source_state(PointerWrap *p, audio_stream_t *s)
{
	const int size = state_count(p, s->source_size, 1);

	if (state_loading(p))
	{
		u8 *to;

		s->source_start = 0;
		s->source_size  = 0;
		if (!size)
			return;
		to = grow_source(s, size);
		if (to)
			state_do(p, to, size);
		else
			state_fail(p);
	}
	else if (size)
		state_do(p, s->source + s->source_start, size);
}

static void stream_state(PointerWrap *p, audio_stream_t *s)
{
	const int ver = state_section(p, "AuContext", 0, 3);
	int codec     = s->decoder.codec;
	int unused    = 0;

	if (!ver)
		return;
	STATE_DO(p, s->start);
	STATE_DO(p, s->end);
	STATE_DO(p, s->buf);
	STATE_DO(p, s->buf_size);
	STATE_DO(p, s->pcm);
	STATE_DO(p, s->pcm_size);
	STATE_DO(p, s->freq);
	STATE_DO(p, s->decoded_samples);
	STATE_DO(p, s->loops);
	STATE_DO(p, s->channels);
	STATE_DO(p, s->max_samples);
	STATE_DO(p, s->read_pos);
	STATE_DO(p, codec);
	STATE_DO(p, s->bit_rate);
	STATE_DO(p, s->sample_rate);
	STATE_DO(p, s->asked_size);
	STATE_DO(p, unused);
	STATE_DO(p, s->frames);
	if (ver < 2)
	{
		s->available = 0;
		s->version   = 3;
	}
	else
	{
		STATE_DO(p, s->version);
		STATE_DO(p, s->available);
		source_state(p, s);
		STATE_DO(p, s->next_half);
	}
	if (state_loading(p) && codec != s->decoder.codec)
		audio_decoder_open(&s->decoder, codec, 44100, 2, 0, false);
	if (ver >= 3)
		audio_decoder_state(p, &s->decoder);
	state_section_end(p, "AuContext");
}

void audio_stream_list_state(PointerWrap *p, audio_stream_t **list)
{
	audio_stream_t *s;
	int count = 0;

	for (s = *list; s; s = s->next)
		count++;
	count = state_count(p, count, sizeof(u32));
	if (state_loading(p))
		audio_stream_clear(list);
	for (s = *list; count > 0; count--)
	{
		u32 id = s ? s->id : 0;

		STATE_DO(p, id);
		if (state_loading(p))
			s = audio_stream_add(list, id, PSP_CODEC_AAC);
		/* It is too short, or there is no memory. */
		if (!s)
		{
			state_fail(p);
			return;
		}
		stream_state(p, s);
		s = s->next;
	}
}
