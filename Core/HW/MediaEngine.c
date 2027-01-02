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

#include <stdlib.h>
#include <string.h>

#include <formats/rpsmf.h>
#include <formats/video_hw_frame.h>

#include "ppsspp_config.h"

#if PPSSPP_ARCH(SSE2)
#include <emmintrin.h>
#elif PPSSPP_ARCH(ARM_NEON)
#include <arm_neon.h>
#endif

#include "Common/Data/Collections/Pool.h"
#include "Common/LogC.h"
#include "Core/HLE/sceMpeg.h"
#include "Core/HLE/sceSas.h"
#include "Core/HLE/sceMpegbase.h"
#include "Core/HW/AudioDecoder.h"
#include "Core/HW/AvcDecoder.h"
#include "Core/HW/MediaEngine.h"
#include "Core/HW/MpegDemux.h"
#include "Core/HW/VideoMemory.h"
#include "Core/MemMapC.h"
#include "GPU/GPUC.h"

/* A frame of a PSP movie, when its time stamp says nothing better. */
#define FRAME_PTS     3003
/* An audio frame of 2048 samples. */
#define AUDIO_PTS     4180
/* A whole pack of the program stream, which is what the ring holds. */
#define PACK_BYTES    2048
#define VIDEO_STREAMS 16
#define HEADER_BYTES  0x10000

/* Memory that is kept for the next use: count of the elements are in use. */
typedef struct
{
	void *data;
	size_t count;
	size_t capacity;
} array_t;

typedef struct
{
	u64 at;
	s64 pts;
} unit_time_t;

struct media_engine
{
	struct media_engine *next;

	/* The current frame, in the pixel mode it was last converted to. */
	u8 *frame;
	int width;
	int height;
	gpu_video_t *gpu_frame;
	bool cpu_frame_ready;

	s64 video_pts;
	s64 last_pts;
	s64 audio_pts;
	s64 first_time;
	s64 last_time;
	bool video_ended;

	/* The video side: the demuxer over the program stream, the decoder of the selected stream,
	 * and that stream's bytes as they come, until they make an access unit. Where in them each
	 * packet with a time stamp began, and the stamps of units decoded but not yet shown. */
	bool open;
	rpsmf_t *psmf;
	avc_decoder_t *avc;
	/* The stream's bytes from au_head on; what is before it was taken, and goes when demux_more
	 * next appends, so a unit is decoded where it lies and the rest moved once, not per unit. */
	array_t au;              /* u8 */
	size_t au_head;
	/* The unit a busy decoder is offered again: it wants the same bytes at the same address
	 * (retro_video_decode_interface). They stay in au, which only demux_more() moves, and that
	 * waits until the unit is taken. After a load they are in decode_unit. */
	const u8 *retry_unit;
	size_t retry_size;
	array_t decode_unit;     /* u8 */
	bool retry_decode;
	bool busy;
	s64 retry_pts;
	u64 au_base;             /* video bytes taken before the first in au */
	u64 au_scan;
	bool au_has_slice;
	array_t au_times;        /* unit_time_t */
	array_t pending_pts;     /* s64 */
	array_t pack_ends;       /* u64. Packs read but not used up: where their video ends */
	bool pack_pending;
	s64 ps_fed;              /* program stream bytes given to the demuxer */
	s64 ps_size;             /* and how many the header says there are; 0 unknown */
	u8 video_ids[VIDEO_STREAMS];

	int video_stream;
	int expected_video_streams;
	int audio_stream;

	int decoding_size;
	int ring_size;
	buffer_queue_t ring;
	mpeg_demux_t *demux;
	audio_decoder_t audio;
	int audio_type;

	/* Saved whole, so zeroed past what a header fills in rather than holding whatever the heap had. */
	u8 header[HEADER_BYTES];
	int header_read_pos;
	int header_size;
};

/* Media engines and graphics context transitions share the emulation thread. */
static media_engine_t *engines;

static rpsmf_t *held_psmf;
static bool holding;

void media_engines_hold(bool hold)
{
	holding = hold;
	avc_hold_decoders(hold);
	if (held_psmf)
		rpsmf_free(held_psmf);
	held_psmf = NULL;
}

/* Room for that many more elements. False without memory, and then nothing changed. */
static bool array_reserve(array_t *a, size_t more, size_t size)
{
	const size_t wanted = a->count + more;
	size_t capacity     = a->capacity ? a->capacity : 16;
	void *grown;

	if (wanted <= a->capacity)
		return true;
	while (capacity < wanted)
		capacity *= 2;
	grown = pool_resize(a->data, capacity * size);
	if (!grown)
		return false;
	a->data     = grown;
	a->capacity = capacity;
	return true;
}

static bool array_add(array_t *a, const void *elements, size_t count, size_t size)
{
	if (!count)
		return true;
	if (!array_reserve(a, count, size))
		return false;
	memcpy((u8 *)a->data + a->count * size, elements, count * size);
	a->count += count;
	return true;
}

static void array_remove(array_t *a, size_t at, size_t count, size_t size)
{
	u8 *from = (u8 *)a->data + at * size;

	if (!count)
		return;
	a->count -= count;
	memmove(from, from + count * size, (a->count - at) * size);
}

static void array_free(array_t *a)
{
	pool_free(a->data);
	memset(a, 0, sizeof(*a));
}

static void array_state(PointerWrap *p, array_t *a, size_t size)
{
	const size_t count = state_count(p, (int)a->count, size);

	if (state_loading(p))
	{
		a->count = 0;
		if (!array_reserve(a, count, size))
		{
			state_fail(p);
			return;
		}
		a->count = count;
	}
	if (count)
		state_do(p, a->data, count * size);
}

static void release_gpu_frame(media_engine_t *e)
{
	if (e->gpu_frame)
		gpu_video_release(e->gpu_frame);
	e->gpu_frame       = NULL;
	e->cpu_frame_ready = true;
}

/* The frame in memory. */
static bool ensure_frame_pixels(media_engine_t *e)
{
	if (e->cpu_frame_ready)
		return e->frame != NULL;
	if (!gpu_video_read(e->gpu_frame, e->frame, e->width))
		return false;
	e->cpu_frame_ready = true;
	return true;
}

void media_engines_release_gpu(void)
{
	media_engine_t *e;

	for (e = engines; e; e = e->next)
	{
		if (!e->gpu_frame)
			continue;
		if (!ensure_frame_pixels(e))
		{
			ERROR_LOG(LOG_ME, "Could not preserve the video frame during device loss");
			memset(e->frame, 0, (size_t)e->width * e->height * 4);
		}
		release_gpu_frame(e);
	}
}

static void clear_units(media_engine_t *e)
{
	e->au.count          = 0;
	e->au_head           = 0;
	e->decode_unit.count = 0;
	e->retry_unit        = NULL;
	e->retry_size        = 0;
	e->retry_decode      = false;
	e->busy              = false;
	e->retry_pts         = -1;
	e->au_base           = 0;
	e->au_scan           = 0;
	e->au_has_slice      = false;
	e->au_times.count    = 0;
	e->pending_pts.count = 0;
	e->pack_ends.count   = 0;
	e->pack_pending      = false;
}

static void close_context(media_engine_t *e)
{
	release_gpu_frame(e);
	pool_free(e->frame);
	e->frame = NULL;
	if (e->psmf && holding && !held_psmf)
		held_psmf = e->psmf;
	else if (e->psmf)
		rpsmf_free(e->psmf);
	e->psmf = NULL;
	avc_decoder_free(e->avc);
	e->avc = NULL;
	clear_units(e);
	e->open = false;
}

static void close_media(media_engine_t *e)
{
	close_context(e);
	buffer_queue_free(&e->ring);
	mpeg_demux_free(e->demux);
	e->demux = NULL;
	audio_decoder_close(&e->audio);
	e->video_ended = false;
}

media_engine_t *media_engine_new(void)
{
	media_engine_t *e = (media_engine_t *)pool_alloc(sizeof(*e));

	if (!e)
		return NULL;
	e->cpu_frame_ready = true;
	e->video_stream    = -1;
	e->audio_stream    = -1;
	e->last_pts        = -1;
	e->retry_pts       = -1;
	e->header_size     = HEADER_BYTES;
	e->audio_type      = PSP_CODEC_AT3PLUS; /* in movie, we use only AT3+ audio */
	e->next            = engines;
	engines            = e;
	return e;
}

void media_engine_free(media_engine_t *e)
{
	media_engine_t **link = &engines;

	if (!e)
		return;
	while (*link && *link != e)
		link = &(*link)->next;
	if (*link)
		*link = e->next;
	close_media(e);
	array_free(&e->au);
	array_free(&e->decode_unit);
	array_free(&e->au_times);
	array_free(&e->pending_pts);
	array_free(&e->pack_ends);
	pool_free(e);
}

/* The current frame's memory. False without. */
static bool size_frame(media_engine_t *e, int width, int height)
{
	if (e->frame && width == e->width && height == e->height)
		return true;
	release_gpu_frame(e);
	pool_free(e->frame);
	e->width  = width;
	e->height = height;
	e->frame  = (u8 *)pool_alloc((size_t)width * height * 4);
	return e->frame != NULL;
}

static void setup_streams(media_engine_t *e)
{
	const u8 *stream = e->header + PSMF_STREAMS_OFFSET;
	int count        = e->header[PSMF_STREAM_COUNT_OFFSET] << 8 | e->header[PSMF_STREAM_COUNT_OFFSET + 1];
	int found        = 0;
	u32 magic;
	int i;

	for (i = 0; i < VIDEO_STREAMS; i++)
		e->video_ids[i] = (u8)(PSMF_VIDEO_STREAM_ID | i);

	memcpy(&magic, e->header, 4);
	if (magic != PSMF_MAGIC)
	{
		WARN_LOG(LOG_ME, "Could not setup streams, bad magic: %08x", magic);
		return;
	}
	if (count <= 0 || count > 8)
	{
		WARN_LOG(LOG_ME, "Could not setup streams, unexpected stream count: %d", count);
		return;
	}
	/* The video streams, in the order the header lists them. We demux the audio separately. */
	for (i = 0; i < count; i++, stream += 16)
		if ((stream[0] & PSMF_VIDEO_STREAM_ID) == PSMF_VIDEO_STREAM_ID)
			e->video_ids[found++] = stream[0];
	if (found > e->expected_video_streams)
		e->expected_video_streams = found;
}

static bool open_context(media_engine_t *e, bool keep_read_pos)
{
	rpsmf_info_t info;

	if (e->open || !e->ring.data)
		return false;
	if (!keep_read_pos)
		e->header_read_pos = 0;
	e->decoding_size = 0;

	e->psmf   = held_psmf ? held_psmf : rpsmf_init();
	held_psmf = NULL;
	if (e->psmf)
		rpsmf_reset(e->psmf);
	if (e->avc)
		avc_decoder_flush(e->avc);
	else
		e->avc = avc_decoder_new();
	if (!e->psmf || !e->avc)
	{
		close_context(e);
		return false;
	}
	clear_units(e);
	e->ps_fed  = 0;
	e->ps_size = 0;
	if (e->header_size >= RPSMF_HEADER_SIZE && rpsmf_parse_header(e->header, e->header_size, &info))
		e->ps_size = info.data_size;
	e->open = true;

	setup_streams(e);
	if (e->video_stream < 0 || e->video_stream >= VIDEO_STREAMS)
		e->video_stream = 0;

	audio_decoder_open(&e->audio, e->audio_type, 44100, 2, 0, false);
	e->video_ended = false;
	return true;
}

bool media_engine_open(media_engine_t *e)
{
	return open_context(e, false);
}

bool media_engine_load(media_engine_t *e, const u8 *data, int size, int ring_size)
{
	close_media(e);

	e->video_pts = 0;
	e->last_pts  = -1;
	e->audio_pts = 0;
	e->ring_size = ring_size;
	if (!buffer_queue_init(&e->ring, ring_size + PACK_BYTES))
		return false;
	buffer_queue_push(&e->ring, data, size, 0);
	e->first_time = psmf_time_stamp(data + PSMF_FIRST_TIMESTAMP_OFFSET);
	e->last_time  = psmf_time_stamp(data + PSMF_LAST_TIMESTAMP_OFFSET);
	e->demux      = mpeg_demux_new(ring_size + PACK_BYTES, (int)psmf_u32(data + PSMF_STREAM_OFFSET_OFFSET));
	if (e->demux)
		mpeg_demux_add(e->demux, data, size);
	return true;
}

void media_engine_reload(media_engine_t *e)
{
	media_engine_load(e, e->header, PACK_BYTES, e->ring_size);
}

/* The bytes not yet taken, as they are in a vector. */
static void units_state(PointerWrap *p, media_engine_t *e)
{
	const int count = state_count(p, (int)(e->au.count - e->au_head), 1);

	if (state_loading(p))
	{
		e->au.count = 0;
		e->au_head  = 0;
		if (!array_reserve(&e->au, count, 1))
		{
			state_fail(p);
			return;
		}
		e->au.count = count;
	}
	if (count)
		state_do(p, (u8 *)e->au.data + e->au_head, count);
}

static void retry_state(PointerWrap *p, media_engine_t *e)
{
	if (!state_loading(p) && e->retry_decode && e->retry_unit != (const u8 *)e->decode_unit.data)
	{
		const int count = state_count(p, (int)e->retry_size, 1);

		state_do(p, (void *)e->retry_unit, count);
		return;
	}
	array_state(p, &e->decode_unit, 1);
	if (state_loading(p))
	{
		e->retry_unit = (const u8 *)e->decode_unit.data;
		e->retry_size = e->decode_unit.count;
	}
}

/* Where the packets with a time stamp are, and then the stamps. */
static void times_state(PointerWrap *p, media_engine_t *e)
{
	unit_time_t *times;
	int count, i;

	count = state_count(p, (int)e->au_times.count, 8);
	if (state_loading(p))
	{
		e->au_times.count = 0;
		if (!array_reserve(&e->au_times, count, sizeof(unit_time_t)))
		{
			state_fail(p);
			return;
		}
		e->au_times.count = count;
	}
	times = (unit_time_t *)e->au_times.data;
	for (i = 0; i < count; i++)
		STATE_DO(p, times[i].at);
	if (state_count(p, count, 8) != count)
	{
		state_fail(p);
		e->au_times.count = 0;
		return;
	}
	for (i = 0; i < count; i++)
		STATE_DO(p, times[i].pts);
}

/* The frame on show, which a game may ask for again before the next one. Not one still on the
 * GPU (a frontend decoder's): reading it back would stall every save, run-ahead's every frame,
 * and that decoder starts over after a load anyway. */
static void frame_state(PointerWrap *p, media_engine_t *e)
{
	u32 size = 0;

	if (!state_loading(p) && e->frame && e->cpu_frame_ready)
		size = (u32)((size_t)e->width * e->height * 4);
	STATE_DO(p, e->width);
	STATE_DO(p, e->height);
	STATE_DO(p, size);
	if (state_loading(p))
	{
		const u8 *data = state_lend(p, size);

		if (state_failed(p))
			return;
		/* It is always the size the dimensions say, or none. */
		release_gpu_frame(e);
		pool_free(e->frame);
		e->frame = NULL;
		if (e->width > 0 && e->height > 0 && e->width <= 4096 && e->height <= 4096
				&& size == (u32)((size_t)e->width * e->height * 4))
		{
			e->frame = (u8 *)pool_get(size);
			if (e->frame)
				memcpy(e->frame, data, size);
		}
	}
	else if (size)
		state_do(p, e->frame, size);
}

static void video_state(PointerWrap *p, media_engine_t *e, bool open)
{
	if (!state_section(p, "MediaEngineVideo", 1, 1))
		return;
	units_state(p, e);
	retry_state(p, e);
	STATE_DO(p, e->retry_decode);
	STATE_DO(p, e->retry_pts);
	STATE_DO(p, e->au_base);
	STATE_DO(p, e->au_scan);
	STATE_DO(p, e->au_has_slice);
	times_state(p, e);
	array_state(p, &e->pending_pts, sizeof(s64));
	array_state(p, &e->pack_ends, sizeof(u64));
	STATE_DO(p, e->pack_pending);
	STATE_DO(p, e->decoding_size);
	/* The decoder: without a state to give (or take) it starts over, as after a seek. */
	avc_decoder_state(p, open ? e->avc : NULL);
	frame_state(p, e);
	if (state_loading(p))
	{
		e->busy = false;
		if (!open)
			clear_units(e);
	}
	state_section_end(p, "MediaEngineVideo");
}

void media_engine_state(PointerWrap *p, media_engine_t *e)
{
	const int version = state_section(p, "MediaEngine", 1, 9);
	u32 has_stream, has_context;
	bool unused = false;

	if (!version)
		return;
	STATE_DO(p, e->video_stream);
	STATE_DO(p, e->audio_stream);
	state_do(p, e->header, HEADER_BYTES);
	if (version >= 4)
		STATE_DO(p, e->header_size);
	else
		e->header_size = HEADER_BYTES;
	if (version >= 5)
		STATE_DO(p, e->header_read_pos);
	else
		e->header_read_pos = e->header_size;
	if (version >= 6)
		STATE_DO(p, e->expected_video_streams);
	else
		e->expected_video_streams = 0;
	STATE_DO(p, e->ring_size);

	has_stream = e->ring.data != NULL;
	STATE_DO(p, has_stream);
	if (state_loading(p) && has_stream)
		media_engine_reload(e);
	has_context = e->open;
	STATE_DO(p, has_context);
	if (e->ring.data)
		buffer_queue_state(p, &e->ring);
	if (e->demux)
		mpeg_demux_state(p, e->demux);

	STATE_DO(p, e->video_pts);
	if (version >= 7)
		STATE_DO(p, e->last_pts);
	else
		e->last_pts = e->video_pts;
	STATE_DO(p, e->audio_pts);
	if (version >= 2)
	{
		STATE_DO(p, e->first_time);
		STATE_DO(p, e->last_time);
	}

	/* The decoder starts again from what the ring holds: the pictures up to the next key
	 * frame have nothing to be predicted from, as after any seek. */
	if (state_loading(p) && has_context)
		open_context(e, true);

	STATE_DO(p, e->video_ended);
	STATE_DO(p, unused);
	if (version >= 3)
		STATE_DO(p, e->audio_type);
	else
		e->audio_type = PSP_CODEC_AT3PLUS;
	/* How much of the stream went to the demuxer, so it still knows where the end is. States
	 * from before lose the drain of the last pictures. */
	if (version >= 8)
		STATE_DO(p, e->ps_fed);
	/* The video side as it stands: the stream bytes not yet decoded, the decoder's pictures,
	 * and the frame on show. States from before restart the decoder at the next key frame. */
	if (version >= 9)
		video_state(p, e, has_context != 0);
	else if (state_loading(p) && e->avc)
		avc_decoder_flush(e->avc);
	state_section_end(p, "MediaEngine");
}

void media_engine_add_video_stream(media_engine_t *e, int number)
{
	if (number >= e->expected_video_streams)
		e->expected_video_streams++;
}

int media_engine_add(media_engine_t *e, const u8 *data, int size)
{
	bool added;

	if (size <= 0 || !e->ring.data)
		return size;
	added = buffer_queue_push(&e->ring, data, size, 0);
	if (e->demux)
		mpeg_demux_add(e->demux, data, size);
	if (!e->open && e->ring.filled >= PACK_BYTES)
	{
		int offset;

		e->header_size = buffer_queue_peek(&e->ring, e->header, HEADER_BYTES);
		offset         = (int)psmf_u32(e->header + PSMF_STREAM_OFFSET_OFFSET);
		if (offset >= 0 && offset <= e->header_size)
		{
			e->header_size = offset;
			buffer_queue_pop(&e->ring, NULL, offset, NULL);
			media_engine_open(e);
		}
	}
	/* We added data, so... not the end anymore? */
	e->video_ended = false;
	return added ? size : 0;
}

bool media_engine_set_video_stream(media_engine_t *e, int number)
{
	if (e->video_stream == number)
		return true;
	if (number < 0 || number >= VIDEO_STREAMS)
		return false;
	if (e->open)
	{
		/* Another stream's pictures predict from nothing this one decoded: start it afresh. */
		avc_decoder_flush(e->avc);
		clear_units(e);
	}
	e->video_stream = number;
	return true;
}

void media_engine_set_audio_stream(media_engine_t *e, int number)
{
	if (e->audio_stream == number)
		return;
	e->audio_stream = number;
	if (e->demux)
		mpeg_demux_set_channel(e->demux, number);
}

/* The program stream, fed from the ring a pack at a time; false when the ring has nothing. */
static bool demux_more(media_engine_t *e)
{
	const int stream = e->video_ids[e->video_stream] & 0x0F;
	u8 spare[PACK_BYTES];
	rpsmf_packet_t packet;
	bool any = false;

	/* The units taken go now, before anything is appended behind them. */
	array_remove(&e->au, 0, e->au_head, 1);
	e->au_head = 0;
	for (;;)
	{
		const u8 *pack;
		int got = 0;

		while (rpsmf_next(e->psmf, &packet))
		{
			if (packet.kind != RPSMF_VIDEO || packet.stream != stream)
				continue;
			if (packet.pts != RPSMF_NO_PTS)
			{
				unit_time_t time;

				time.at  = e->au.count;
				time.pts = packet.pts;
				array_add(&e->au_times, &time, 1, sizeof(time));
			}
			array_add(&e->au, packet.data, packet.size, 1);
			any = true;
		}
		if (e->pack_pending)
		{
			/* Where the last pack's video ends: it is used up once units are taken past that. */
			const u64 end = e->au_base + e->au.count;

			array_add(&e->pack_ends, &end, 1, sizeof(end));
			e->pack_pending = false;
		}
		if (any)
			return true;
		/* The ring a pack at a time, as the hardware reads it. Parsed where it lies: the packets the
		 * loop above takes point into it, and nothing is pushed until they're all taken. */
		pack = buffer_queue_front(&e->ring, spare, PACK_BYTES, &got);
		if (got <= 0)
			return false;
		buffer_queue_pop(&e->ring, NULL, got, NULL);
		e->decoding_size = got;
		e->ps_fed       += got;
		e->pack_pending  = true;
		if (rpsmf_borrow(e->psmf, pack, got) != (size_t)got)
			WARN_LOG(LOG_ME, "MediaEngine: demuxer refused program stream bytes");
	}
}

/* The next whole access unit of the selected video stream, where it lies in au: valid until the next
 * demux_more().
 *
 * H.264 network units, gathered into access units by where one must begin (7.4.1.2.3): an
 * access unit delimiter, parameter set or SEI after a slice, or a slice starting at the first
 * macroblock after another slice. */
static bool take_access_unit(media_engine_t *e, bool stream_ended, const u8 **unit, size_t *unit_size, s64 *pts)
{
	const u8 *au       = (const u8 *)e->au.data + e->au_head;
	const size_t n     = e->au.count - e->au_head;
	unit_time_t *times = (unit_time_t *)e->au_times.data;
	const u64 *ends    = (const u64 *)e->pack_ends.data;
	size_t i           = (size_t)e->au_scan;
	size_t end         = 0;
	size_t keep        = 0;
	size_t used        = 0;
	size_t k;
	bool found         = false;

	while (i + 4 < n)
	{
		int type;
		bool slice;

		if (au[i] != 0 || au[i + 1] != 0 || au[i + 2] != 1)
		{
			i++;
			continue;
		}
		type  = au[i + 3] & 0x1F;
		slice = type == 1 || type == 5;
		/* first_mb_in_slice is ue(v): zero is a single 1 bit. */
		if (e->au_has_slice && ((type >= 6 && type <= 9) || (type >= 14 && type <= 18) || (slice && (au[i + 4] & 0x80))))
		{
			/* A four byte start code's leading zero belongs to the next unit. */
			end   = i > 0 && au[i - 1] == 0 ? i - 1 : i;
			found = true;
			break;
		}
		if (slice)
			e->au_has_slice = true;
		i += 3;
	}
	if (!found)
	{
		e->au_scan = i;
		if (!stream_ended || !e->au_has_slice)
			return false;
		/* The last unit runs to the end of the stream. */
		end = n;
	}

	*pts = -1;
	for (k = 0; k < e->au_times.count; k++)
	{
		if (times[k].at < end)
		{
			if (*pts < 0)
				*pts = times[k].pts;
			continue;
		}
		times[keep].at    = times[k].at - end;
		times[keep++].pts = times[k].pts;
	}
	e->au_times.count = keep;
	*unit             = au;
	*unit_size        = end;
	e->au_head       += end;
	e->au_base       += end;
	while (used < e->pack_ends.count && ends[used] <= e->au_base)
		used++;
	array_remove(&e->pack_ends, 0, used, sizeof(u64));
	e->au_scan      = 0;
	e->au_has_slice = false;
	return true;
}

/* The earliest of the units not yet shown, or -1. */
static s64 take_oldest_pts(media_engine_t *e)
{
	const s64 *pending = (const s64 *)e->pending_pts.data;
	size_t oldest      = 0;
	size_t i;
	s64 pts;

	if (!e->pending_pts.count)
		return -1;
	for (i = 1; i < e->pending_pts.count; i++)
		if (pending[i] < pending[oldest])
			oldest = i;
	pts = pending[oldest];
	array_remove(&e->pending_pts, oldest, 1, sizeof(s64));
	return pts;
}

static gpu_video_t *import_frame(media_engine_t *e)
{
	video_hw_frame_t exported;
	gpu_video_t *video;

	if (!gpu_video_supported() || !CanDeferVideoMemory() || !avc_decoder_export(e->avc, &exported))
		return NULL;
	video = gpu_video_import(&exported);
	if (!video)
		video_hw_frame_abandon(&exported);
	return video;
}

static void convert_frame(media_engine_t *e, int pixel_mode)
{
	MpegCscPlanes(e->frame, e->width, pixel_mode, avc_decoder_plane(e->avc, 0), avc_decoder_stride(e->avc, 0),
		avc_decoder_plane(e->avc, 1), avc_decoder_plane(e->avc, 2), avc_decoder_stride(e->avc, 1),
		0, 0, e->width, e->height);
}

/* A decoded frame: the time it stands for, and its pixels unless skipped. */
static bool frame_decoded(media_engine_t *e, int pixel_mode, bool skip)
{
	gpu_video_t *video = !skip && pixel_mode == GE_CMODE_32BIT_ABGR8888 ? import_frame(e) : NULL;
	s64 pts;

	if (!skip && !video && !avc_decoder_materialize(e->avc))
		return false;
	/* Shown in time stamp order: the frame out is the earliest unit not yet shown. */
	pts = take_oldest_pts(e);
	if (pts < 0 || e->last_pts == pts - e->first_time)
		e->video_pts += FRAME_PTS;
	else
	{
		e->video_pts = pts - e->first_time;
		e->last_pts  = e->video_pts;
	}

	if (!size_frame(e, avc_decoder_width(e->avc), avc_decoder_height(e->avc)))
	{
		if (video)
			gpu_video_release(video);
		return true;
	}
	if (skip)
		return true;
	release_gpu_frame(e);
	if (video)
	{
		e->gpu_frame       = video;
		e->cpu_frame_ready = false;
	}
	else
		convert_frame(e, pixel_mode);
	return true;
}

bool media_engine_step(media_engine_t *e, int pixel_mode, bool skip)
{
	if (!e->open)
		return false;

	e->busy = false;
	for (;;)
	{
		const bool retry = e->retry_decode;
		/* Whether the whole program stream the header promised has gone to the demuxer. */
		const bool ended = e->ps_size > 0 && e->ps_fed >= e->ps_size;
		const u8 *unit   = e->retry_unit;
		size_t unit_size = e->retry_size;
		s64 pts          = e->retry_pts;

		if (retry || take_access_unit(e, ended, &unit, &unit_size, &pts))
		{
			bool got_frame;

			if (!retry && pts >= 0)
				array_add(&e->pending_pts, &pts, 1, sizeof(pts));
			got_frame       = avc_decoder_decode(e->avc, unit, (int)unit_size, true);
			e->retry_decode = avc_decoder_result(e->avc) == AVC_BUSY;
			if (e->retry_decode)
			{
				e->retry_unit = unit;
				e->retry_size = unit_size;
				e->retry_pts  = pts;
				e->busy       = true;
				return false;
			}
			if (retry)
				e->decode_unit.count = 0;
			if (got_frame)
			{
				if (frame_decoded(e, pixel_mode, skip))
					return true;
				take_oldest_pts(e);
				continue;
			}
			/* A unit refused never shows, and a frame that could not be used went: their time
			 * stamps would otherwise stand in for every frame after them. */
			if (avc_decoder_result(e->avc) == AVC_REFUSED && pts >= 0 && e->pending_pts.count)
				e->pending_pts.count--;
			else if (avc_decoder_result(e->avc) == AVC_UNUSABLE)
				take_oldest_pts(e);
			continue;
		}
		if (demux_more(e))
			continue;
		/* Nothing more to read. At the end of the stream the frames held for reordering come out. */
		while (ended)
		{
			if (avc_decoder_drain(e->avc, true))
			{
				if (frame_decoded(e, pixel_mode, skip))
					return true;
				take_oldest_pts(e);
				continue;
			}
			if (avc_decoder_result(e->avc) == AVC_BUSY)
			{
				e->busy = true;
				return false;
			}
			if (avc_decoder_result(e->avc) != AVC_UNUSABLE)
				break;
			take_oldest_pts(e);
		}
		e->video_ended = e->ring.filled == 0;
		if (e->video_ended)
			e->decoding_size = 0;
		return false;
	}
}

bool media_engine_is_busy(const media_engine_t *e)
{
	return e->busy;
}

bool media_engine_decode_unit(media_engine_t *e, const u8 *data, int size, int pixel_mode)
{
	if (!e->avc)
		e->avc = avc_decoder_new();
	if (!e->avc || !avc_decoder_decode(e->avc, data, size, false))
		return false;
	release_gpu_frame(e);
	if (!size_frame(e, avc_decoder_width(e->avc), avc_decoder_height(e->avc)))
		return false;
	convert_frame(e, pixel_mode);
	return true;
}

void media_engine_start_pmp(media_engine_t *e)
{
	e->video_ended = false;
	e->first_time  = 0;
	e->last_time   = 0;
}

/* A line of pixels, alpha left out (which seems to be the case on the PSP.) Some games depend on this, for
 * example Sword Art Online (doesn't clear A's from buffer.) */
static void copy_masked(u8 *dest, const u8 *src, int bytes, u32 mask)
{
#if PPSSPP_ARCH(SSE2)
	const __m128i wide = _mm_set1_epi32((int)mask);

	for (; bytes >= 16; bytes -= 16, src += 16, dest += 16)
		_mm_storeu_si128((__m128i *)dest, _mm_and_si128(_mm_loadu_si128((const __m128i *)src), wide));
#elif PPSSPP_ARCH(ARM_NEON)
	const uint8x16_t wide = vreinterpretq_u8_u32(vdupq_n_u32(mask));

	for (; bytes >= 16; bytes -= 16, src += 16, dest += 16)
		vst1q_u8(dest, vandq_u8(vld1q_u8(src), wide));
#endif
	for (; bytes >= 4; bytes -= 4, src += 4, dest += 4)
	{
		u32 pixels;

		memcpy(&pixels, src, 4);
		pixels &= mask;
		memcpy(dest, &pixels, 4);
	}
	if (bytes >= 2)
	{
		u16 pixel;

		memcpy(&pixel, src, 2);
		pixel &= (u16)mask;
		memcpy(dest, &pixel, 2);
	}
}

static int pixel_bytes(int pixel_mode)
{
	switch (pixel_mode)
	{
	case GE_CMODE_32BIT_ABGR8888:
		return 4;
	case GE_CMODE_16BIT_BGR5650:
	case GE_CMODE_16BIT_ABGR5551:
	case GE_CMODE_16BIT_ABGR4444:
		return 2;
	default:
		return 0;
	}
}

int media_engine_write_rows(u8 *dest, bool swizzle, int stride, int pixel_mode, const u8 *src,
	int src_width, int src_height, int x, int y, int width, int height)
{
	const int bpp      = pixel_bytes(pixel_mode);
	const int line     = stride * bpp;
	const int size     = line * height;
	const int blocks   = line / 16;
	const u32 mask     = pixel_mode == GE_CMODE_32BIT_ABGR8888 ? 0x00FFFFFF : pixel_mode == GE_CMODE_16BIT_ABGR5551
		? 0x7FFF7FFF : pixel_mode == GE_CMODE_16BIT_ABGR4444 ? 0x0FFF0FFF : 0xFFFFFFFF;
	int row, block;

	if (width > src_width - x)
		width = src_width - x;
	if (height > src_height - y)
		height = src_height - y;
	/* A row never runs past its destination line. */
	if (width > stride)
		width = stride;
	if (x < 0 || y < 0 || width <= 0 || height <= 0)
		return size;

	src += ((size_t)y * src_width + x) * bpp;
	if (!swizzle)
	{
		for (row = 0; row < height; row++)
			copy_masked(dest + (size_t)line * row, src + (size_t)row * src_width * bpp, width * bpp, mask);
		return size;
	}
	/* Blocks of 16 bytes by 8 lines, whole ones: what the picture doesn't have of them is 0. */
	for (row = 0; row < ((height + 7) & ~7); row++)
	{
		const u8 *from = src + (size_t)row * src_width * bpp;
		u8 *to         = dest + (size_t)(row >> 3) * blocks * 128 + (row & 7) * 16;
		int left       = row < height ? width * bpp : 0;

		for (block = 0; block < blocks; block++, to += 128, from += 16, left -= 16)
		{
			const int bytes = left <= 0 ? 0 : left < 16 ? left : 16;

			if (bytes)
				copy_masked(to, from, bytes, mask);
			if (bytes < 16)
				memset(to + bytes, 0, 16 - bytes);
		}
	}
	return size;
}

static void write_rect(media_engine_t *e, u32 address, int stride, int pixel_mode, int x, int y, int width, int height)
{
	const int bpp      = pixel_bytes(pixel_mode);
	const bool swizzle = IsVRAMAddress(address) && (address & 0x00200000) == 0x00200000;
	/* A swizzled write covers whole 8-row blocks. */
	const s64 touched  = (s64)stride * bpp * (swizzle ? ((s64)height + 7) & ~7 : height);
	int size           = 0;

	if (!bpp)
		ERROR_LOG(LOG_ME, "Unsupported video pixel format %d", pixel_mode);
	else if (stride < 0 || stride > 2048 || height < 0 || touched > 0x7FFFFFFF || !IsValidRange(address, (u32)touched))
		/* Clearly invalid values.  Let's just not. */
		ERROR_LOG(LOG_ME, "Ignoring invalid video decode address %08x/%x", address, stride);
	else if (e->frame)
	{
		PrepareVideoMemoryAccess(address, (u32)touched);
		size = media_engine_write_rows(GetPointerWriteUnchecked(address), swizzle, stride, pixel_mode,
			e->frame, e->width, e->height, x, y, width, height);
	}
	gpu_wrote_pixels(address, size, stride, pixel_mode);
}

void media_engine_write(media_engine_t *e, u32 address, int stride, int pixel_mode)
{
	/* A mix may be using what is on the same pages, which are about to be protected. */
	if (e->gpu_frame)
		__SasWaitForMix();
	if (e->gpu_frame && pixel_mode == GE_CMODE_32BIT_ABGR8888
			&& gpu_video_write(e->gpu_frame, address, stride, e->width, e->height))
		return;
	if (ensure_frame_pixels(e))
		write_rect(e, address, stride, pixel_mode, 0, 0, e->width, e->height);
	else
		gpu_wrote_pixels(address, 0, stride, pixel_mode);
}

void media_engine_write_range(media_engine_t *e, u32 address, int stride, int pixel_mode,
	int x, int y, int width, int height)
{
	if (ensure_frame_pixels(e))
		write_rect(e, address, stride, pixel_mode, x, y, width, height);
	else
		gpu_wrote_pixels(address, 0, stride, pixel_mode);
}

const u8 *media_engine_frame(media_engine_t *e, int *width, int *height)
{
	*width  = e->width;
	*height = e->height;
	return ensure_frame_pixels(e) ? e->frame : NULL;
}

int media_engine_width(const media_engine_t *e)
{
	return e->width;
}

int media_engine_space(const media_engine_t *e)
{
	const s64 packs = e->ps_fed / PACK_BYTES;
	int held;
	int space;

	if (!e->ring.data)
		return 0;
	/* Free space as the game sees it: the packs read whose video is not all taken yet are
	 * still held, as are two more the decoder reads ahead once it has started (pspautotests
	 * video/mpeg/basic). */
	held  = (int)e->pack_ends.count + (packs < 2 ? (int)packs : 2);
	space = e->ring.size - e->ring.filled - held * PACK_BYTES;
	return space > 0 ? space : 0;
}

int media_engine_audio_space(const media_engine_t *e)
{
	/* No audio, so it can't be full, return video instead. */
	return e->demux ? mpeg_demux_space(e->demux) : media_engine_space(e);
}

/* The size of the next frame of audio, 0 if there is none. */
static int next_audio_frame(media_engine_t *e, const u8 **frame, int *code1, int *code2)
{
	s64 pts = 0;
	int size;

	/* When getting a frame, increment pts */
	e->audio_pts += AUDIO_PTS;
	if (!e->demux)
		return 0;
	/* Demux now (rather than on add data) so that we select the right stream. */
	mpeg_demux_run(e->demux, e->audio_stream);
	size = mpeg_demux_next_frame(e->demux, frame, code1, code2, &pts);
	/* It is supposed to be after the returned frame. */
	if (pts != 0)
		e->audio_pts = pts - e->first_time + AUDIO_PTS;
	return size;
}

int media_engine_audio(media_engine_t *e, u32 address)
{
	s16 *samples    = (s16 *)GetPointerWriteRangeOrException(address, 8192);
	const u8 *frame = NULL;
	int code1, code2, size;
	int consumed    = 0;
	int count       = 0;

	if (!samples)
		ERROR_LOG(LOG_ME, "Ignoring bad audio decode address %08x during video playback", address);
	if (!e->demux)
		return 0;
	size = next_audio_frame(e, &frame, &code1, &code2);
	if (size == 0)
		return 0;
	if (e->audio.codec != 0)
	{
		/* This means mono audio - tell the decoder to expect it before the first frame.
		 * Note that it will always send us back stereo audio. */
		if (code1 == 0x24)
			audio_decoder_set_channels(&e->audio, 1);
		if (!audio_decoder_decode(&e->audio, frame, size, &consumed, 2, samples, &count))
			ERROR_LOG(LOG_ME, "Audio (%s) decode failed during video playback", audio_codec_name(e->audio_type));
	}
	return 0x2000;
}

bool media_engine_seek(media_engine_t *e, s64 time_stamp, int pixel_mode)
{
	const u8 *frame;
	int code1, code2;
	int timeout = 1000;

	if (time_stamp <= 0)
		return true;
	/* Just doing it the not so great way to be sure audio is in sync. */
	while (e->video_pts < time_stamp - FRAME_PTS)
	{
		if (media_engine_audio_time(e) < e->video_pts - AUDIO_PTS * 2)
			next_audio_frame(e, &frame, &code1, &code2);
		if (!media_engine_step(e, pixel_mode, true))
			return false;
		if (--timeout <= 0)
			return true;
	}
	while (media_engine_audio_time(e) < e->video_pts - AUDIO_PTS * 2)
	{
		if (next_audio_frame(e, &frame, &code1, &code2) == 0)
			return false;
		if (--timeout <= 0)
			return true;
	}
	return true;
}

s64 media_engine_video_time(const media_engine_t *e)
{
	return e->video_pts;
}

s64 media_engine_audio_time(const media_engine_t *e)
{
	return e->demux ? e->audio_pts - AUDIO_PTS : -1;
}

s64 media_engine_duration(const media_engine_t *e)
{
	return e->ring.data ? e->last_time - e->first_time : 0;
}

bool media_engine_video_ended(const media_engine_t *e)
{
	return e->video_ended;
}

bool media_engine_audio_ended(media_engine_t *e)
{
	if (!e->demux)
		return true;
	/* Let's double check.  Here should be a safe enough place to demux. */
	mpeg_demux_run(e->demux, e->audio_stream);
	return !mpeg_demux_has_frame(e->demux);
}
