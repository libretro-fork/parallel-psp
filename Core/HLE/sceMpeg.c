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

/* This code is part shamelessly "inspired" from JPSCP. */

#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Common/LogOnce.h"
#include "Core/CompatFlags.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelThread.h"
#include "Core/HLE/sceMpeg.h"
#include "Core/HW/MediaEngine.h"
#include "Core/HW/MpegDemux.h"
#include "GPU/GPUC.h"

#define PACKET_BYTES             2048

/* Elementary streams: what a unit takes, and what it is decoded to */
#define AVC_ES_SIZE              2048
#define ATRAC_ES_SIZE            2112
#define ATRAC_ES_OUTPUT_SIZE     8192
#define PCM_ES_SIZE              320
#define PCM_ES_OUTPUT_SIZE       320
#define DATA_ES_SIZE             0xA0000
#define DATA_ES_OUTPUT_SIZE      0xA0000
#define ES_BUFFERS               2

#define AVC_RESOURCE_FLAG        0x4

/* The versions of a PSMF: "0012" and on */
#define PSMF_VERSION_0012        0x32313030
#define PSMF_VERSION_0013        0x33313030
#define PSMF_VERSION_0014        0x34313030
#define PSMF_VERSION_0015        0x35313030

enum
{
	AVC_STREAM   = 0,
	ATRAC_STREAM = 1,
	PCM_STREAM   = 2,
	DATA_STREAM  = 3,        /* Arbitrary user defined type. Can represent audio or video. */
	AUDIO_STREAM = 15
};

enum
{
	AU_MODE_DECODE = 0,
	AU_MODE_SKIP   = 1
};

#define MEMSIZE_0104             0x0b3DB
#define MEMSIZE_0105             0x10000

#define ATRAC_DECODE_US          3000
#define AVC_FIRST_US             3600
#define AVC_CSC_US               4000
#define AVC_DECODE_US            5400        /* Varies between 4700 and 6000. */
#define AVC_EMPTY_US             320
#define DECODE_ERROR_US          100
#define VIDEO_TIME_STAMP_STEP    3003        /* 90000 a second / 29.970 (fps) */
#define FIRST_TIME_STAMP         90000

/* As native in PSP ram */
typedef struct
{
	s32 packets;
	/* Misused: this is used as total read, but should be read offset (within ring.) */
	s32 packets_read;
	s32 packets_write_pos;
	s32 packets_avail;   /* pspsdk: unk2, noxa: iUnk0 */
	s32 packet_size;     /* 2048 */
	u32 data;            /* address, ring buffer */
	u32 callback;        /* see sceMpegRingbufferPut */
	s32 callback_arg;
	s32 data_upper_bound;
	s32 sema;            /* unused? No, probably not, see #20084. Though when should we signal it? create it? */
	u32 mpeg;            /* pointer to mpeg struct, fixed up in sceMpegCreate */
	u32 gp;              /* Note: not available in all versions. */
} ring_t;

typedef struct
{
	int type;
	int num;
	int sid;
	bool needs_reset;
	u8 padding[3];       /* in savestates */
} stream_info_t;

typedef struct
{
	u32 id;
	stream_info_t info;
	bool ignored;
} stream_t;

/* What the header of a movie says. */
typedef struct
{
	u32 magic;
	int version;
	u32 raw_version;
	u32 offset;
	u32 stream_size;
	s64 first_time;
	s64 last_time;
	u32 first_date;
	u32 last_date;
} mpeg_info_t;

typedef struct
{
	int width;
	int height;
	int decode_result;
	int frame_status;
} avc_context_t;

/* Everything starts zeroed: a context is saved whole before the stream analysis fills it in,
 * and what's saved has to be the same every time. */
typedef struct
{
	u32 handle;
	u8 header[2048];
	u32 default_frame_width;
	int video_frames;
	int audio_frames;
	bool audio_ended;
	bool video_ended;
	int pixel_mode;
	mpeg_info_t info;
	u32 ring;
	int warm_up;
	bool es_buffers[ES_BUFFERS];
	avc_context_t avc;
	bool avc_registered;
	bool atrac_registered;
	bool pcm_registered;
	bool data_registered;
	bool ignore_atrac;
	bool ignore_pcm;
	bool ignore_avc;
	bool analyzed;
	bool ring_needs_reverse;
	bool is_pmp;
	/* By id */
	stream_t *streams;
	int stream_count;
	int stream_capacity;
	media_engine_t *engine;
} mpeg_t;

static const u8 default_header[] =
{
	0x50,0x53,0x4d,0x46,0x30,0x30,0x31,0x35,0x00,0x00,0x08,0x00,0x00,
	0x10,0xc8,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x4e,0x00,
	0x00,0x00,0x01,0x5f,0x90,0x00,0x00,0x00,0x0d,0xbe,0xca,0x00,0x00,0x61,0xa8,0x00,0x01,0x5f,
	0x90,0x02,0x01,0x00,0x00,0x00,0x34,0x00,0x00,0x00,0x01,0x5f,0x90,0x00,0x00,0x00,0x0d,0xbe,
	0xca,0x00,0x01,0x00,0x00,0x00,0x22,0x00,0x02,0xe0,0x00,0x20,0xfb,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x1e,0x11,0x00,0x00,0xbd,0x00,0x20,0x04,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x02,0x02
};

static bool is_init;
static int lib_version;
static u32 lib_crc;
static u32 next_stream_id;
static int action_post_put;
/* By handle, which is the order states have them in. */
static mpeg_t **mpegs;
static int mpeg_count;
static int mpeg_capacity;

/* How many packets the game has put in the ring in one sceMpegRingbufferPut(). */
static int put_packets_added;
static bool put_callback_multi = true;

/* The memory that isn't there: sceMpegAvcResourceInit */
#define AVC_RESOURCE_ADDRESS 0x10000000u
static int avc_resource_flags;

/* PMP media: the list of the last sceMpegBasePESpacketCopy call, and how many blocks it has */
static u32 pmp_source;
static int pmp_blocks;
/* The blocks of one frame, joined. */
static u8 *pmp_frame;
static size_t pmp_frame_size;

void MpegSetPmpVideoSource(u32 addr, int blocks)
{
	pmp_source = addr;
	pmp_blocks = blocks;
}

u32 psmf_u32(const u8 *p)
{
	return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

s64 psmf_time_stamp(const u8 *p)
{
	return (s64)p[5] | (s64)p[4] << 8 | (s64)p[3] << 16 | (s64)p[2] << 24 | (s64)p[1] << 32 | (s64)p[0] << 36;
}

static s64 swap_halves(s64 t)
{
	return (s64)((u64)t << 32 | (u64)t >> 32);
}

static void au_read(mpeg_au_t *au, u32 address)
{
	memset(au, 0, sizeof(*au));
	MemcpyFromGuest(au, address, sizeof(*au));
	au->pts = swap_halves(au->pts);
	au->dts = swap_halves(au->dts);
}

static void au_write(const mpeg_au_t *au, u32 address)
{
	mpeg_au_t out = *au;

	out.pts = swap_halves(out.pts);
	out.dts = swap_halves(out.dts);
	MemcpyToGuest(address, &out, sizeof(out));
}

/* --- streams and contexts --- */

static stream_t *find_stream(mpeg_t *ctx, u32 id)
{
	int i;

	for (i = 0; i < ctx->stream_count; i++)
		if (ctx->streams[i].id == id)
			return &ctx->streams[i];
	return NULL;
}

/* Makes it if there is none. NULL without memory. */
static stream_t *get_stream(mpeg_t *ctx, u32 id)
{
	stream_t *s = find_stream(ctx, id);
	int at      = ctx->stream_count;

	if (s)
		return s;
	if (ctx->stream_count == ctx->stream_capacity)
	{
		const int capacity = ctx->stream_capacity ? ctx->stream_capacity * 2 : 4;
		stream_t *grown    = (stream_t *)pool_resize(ctx->streams, capacity * sizeof(*grown));

		if (!grown)
			return NULL;
		ctx->streams         = grown;
		ctx->stream_capacity = capacity;
	}
	while (at > 0 && ctx->streams[at - 1].id > id)
		at--;
	s = &ctx->streams[at];
	memmove(s + 1, s, (ctx->stream_count - at) * sizeof(*s));
	memset(s, 0, sizeof(*s));
	s->id = id;
	ctx->stream_count++;
	return s;
}

static mpeg_t *mpeg_new(void)
{
	mpeg_t *ctx = (mpeg_t *)pool_alloc(sizeof(*ctx));

	if (!ctx)
		return NULL;
	memcpy(ctx->header, default_header, sizeof(default_header));
	ctx->engine = media_engine_new();
	if (!ctx->engine)
	{
		pool_free(ctx);
		return NULL;
	}
	return ctx;
}

static void mpeg_free(mpeg_t *ctx)
{
	media_engine_free(ctx->engine);
	pool_free(ctx->streams);
	pool_free(ctx);
}

static int mpeg_index(u32 handle)
{
	int i;

	for (i = 0; i < mpeg_count; i++)
		if (mpegs[i]->handle == handle)
			return i;
	return -1;
}

/* Instead of one there was. False without memory. */
static bool mpeg_add(u32 handle, mpeg_t *ctx)
{
	const int index = mpeg_index(handle);
	int at          = mpeg_count;

	ctx->handle = handle;
	if (index >= 0)
	{
		mpeg_free(mpegs[index]);
		mpegs[index] = ctx;
		return true;
	}
	if (mpeg_count == mpeg_capacity)
	{
		const int capacity = mpeg_capacity ? mpeg_capacity * 2 : 4;
		mpeg_t **grown     = (mpeg_t **)pool_resize(mpegs, capacity * sizeof(*grown));

		if (!grown)
			return false;
		mpegs         = grown;
		mpeg_capacity = capacity;
	}
	for (; at > 0 && mpegs[at - 1]->handle > handle; at--)
		mpegs[at] = mpegs[at - 1];
	mpegs[at] = ctx;
	mpeg_count++;
	return true;
}

static void mpeg_clear(void)
{
	while (mpeg_count > 0)
		mpeg_free(mpegs[--mpeg_count]);
	pool_free(mpegs);
	mpegs         = NULL;
	mpeg_capacity = 0;
}

static ring_t *get_ring(u32 address)
{
	return GUEST_PTR(ring_t, address);
}

static mpeg_t *get_mpeg(u32 address)
{
	mpeg_t *ctx;
	int index;

	if (!IsValidAddress(address))
		return NULL;
	index = mpeg_index(ReadUnchecked_U32(address));
	if (index < 0)
		return NULL;
	ctx = mpegs[index];
	/* Take this opportunity to upgrade savestates if necessary. */
	if (ctx->ring_needs_reverse)
	{
		ring_t *ring = get_ring(ctx->ring);

		if (ring)
			ring->packets_avail = ring->packets - ring->packets_avail;
		ctx->ring_needs_reverse = false;
	}
	return ctx;
}

/* The packets of the ring that are in use, as the media engine has them. */
static s32 packets_used(const mpeg_t *ctx, const ring_t *ring)
{
	return ring->packets - media_engine_space(ctx->engine) / PACKET_BYTES;
}

/* --- save states --- */

static void streams_state(PointerWrap *p, mpeg_t *ctx, int version)
{
	int count = state_count(p, ctx->stream_count, 4 + sizeof(stream_info_t));
	int i;

	if (state_loading(p))
		ctx->stream_count = 0;
	for (i = 0; i < count && !state_failed(p); i++)
	{
		u32 id      = state_loading(p) ? 0 : ctx->streams[i].id;
		stream_t *s = state_loading(p) ? NULL : &ctx->streams[i];

		STATE_DO(p, id);
		if (!s)
			s = get_stream(ctx, id);
		if (!s)
		{
			state_fail(p);
			return;
		}
		STATE_DO(p, s->info);
	}
	if (version < 4)
	{
		for (i = 0; i < ctx->stream_count; i++)
		{
			stream_t *s = &ctx->streams[i];

			s->ignored = s->info.type == AVC_STREAM ? ctx->ignore_avc
				: s->info.type == ATRAC_STREAM || s->info.type == AUDIO_STREAM ? ctx->ignore_atrac
				: s->info.type == PCM_STREAM ? ctx->ignore_pcm : false;
		}
		return;
	}
	count = state_count(p, ctx->stream_count, 5);
	for (i = 0; i < count && !state_failed(p); i++)
	{
		u32 id       = state_loading(p) ? 0 : ctx->streams[i].id;
		bool ignored = state_loading(p) ? false : ctx->streams[i].ignored;

		STATE_DO(p, id);
		STATE_DO(p, ignored);
		if (state_loading(p))
		{
			stream_t *s = find_stream(ctx, id);

			if (s)
				s->ignored = ignored;
		}
	}
}

static void mpeg_state(PointerWrap *p, mpeg_t *ctx)
{
	const int version = state_section(p, "MpegContext", 1, 4);

	if (!version)
		return;
	if (version >= 3)
		STATE_DO(p, ctx->warm_up);
	else
		ctx->warm_up = 1000;
	state_do(p, ctx->header, sizeof(ctx->header));
	STATE_DO(p, ctx->default_frame_width);
	STATE_DO(p, ctx->video_frames);
	STATE_DO(p, ctx->audio_frames);
	STATE_DO(p, ctx->audio_ended);
	STATE_DO(p, ctx->video_ended);
	STATE_DO(p, ctx->pixel_mode);
	STATE_DO(p, ctx->info.magic);
	STATE_DO(p, ctx->info.version);
	STATE_DO(p, ctx->info.raw_version);
	STATE_DO(p, ctx->info.offset);
	STATE_DO(p, ctx->info.stream_size);
	STATE_DO(p, ctx->info.first_time);
	STATE_DO(p, ctx->info.last_time);
	STATE_DO(p, ctx->info.first_date);
	STATE_DO(p, ctx->info.last_date);
	STATE_DO(p, ctx->ring);
	state_do(p, ctx->es_buffers, sizeof(ctx->es_buffers));
	STATE_DO(p, ctx->avc);
	STATE_DO(p, ctx->avc_registered);
	STATE_DO(p, ctx->atrac_registered);
	STATE_DO(p, ctx->pcm_registered);
	STATE_DO(p, ctx->data_registered);
	STATE_DO(p, ctx->ignore_atrac);
	STATE_DO(p, ctx->ignore_pcm);
	STATE_DO(p, ctx->ignore_avc);
	STATE_DO(p, ctx->analyzed);
	streams_state(p, ctx, version);
	media_engine_state(p, ctx->engine);
	if (state_loading(p))
		ctx->ring_needs_reverse = version < 2;
	state_section_end(p, "MpegContext");
}

static void mpegs_state(PointerWrap *p)
{
	const int count = state_count(p, mpeg_count, 5);
	int i;

	if (!state_loading(p))
	{
		for (i = 0; i < count; i++)
		{
			STATE_DO(p, mpegs[i]->handle);
			mpeg_state(p, mpegs[i]);
		}
		return;
	}
	mpeg_clear();
	for (i = 0; i < count && !state_failed(p); i++)
	{
		u32 handle  = 0;
		mpeg_t *ctx = mpeg_new();

		if (!ctx)
		{
			state_fail(p);
			return;
		}
		STATE_DO(p, handle);
		mpeg_state(p, ctx);
		if (!mpeg_add(handle, ctx))
		{
			mpeg_free(ctx);
			state_fail(p);
		}
	}
}

/* After the game has filled the ring buffer: its address, and how many packets are still to come. */
static void post_put_state(PointerWrap *p, u32 *data)
{
	const int version = state_section(p, "PostPutAction", 1, 2);

	if (!version)
		return;
	STATE_DO(p, data[0]);
	if (version >= 2)
		STATE_DO(p, data[1]);
	state_section_end(p, "PostPutAction");
}

static void post_put(const u32 *data, mips_result_t *result);
static const mips_action_type_t post_put_type = { post_put, post_put_state };

static void pmp_shutdown(void)
{
	int i;

	for (i = 0; i < mpeg_count; i++)
		mpegs[i]->is_pmp = false;
	pool_free(pmp_frame);
	pmp_frame      = NULL;
	pmp_frame_size = 0;
}

void __MpegInit(void)
{
	/* get_mpeg keys on a handle read out of game memory, so don't leave contexts from a previous
	 * game around for the next one to find. */
	mpeg_clear();
	is_init            = false;
	lib_version        = 0x010A;
	next_stream_id     = 1;
	put_callback_multi = true;
	avc_resource_flags = 0;
	pmp_source         = 0;
	action_post_put    = mips_action_register(&post_put_type);
}

void __MpegShutdown(void)
{
	mpeg_clear();
	pmp_shutdown();
}

void __MpegLoadModule(int version, u32 crc)
{
	lib_version = version;
	lib_crc     = crc;
}

void __MpegDoState(PointerWrap *p)
{
	const int version = state_section(p, "sceMpeg", 1, 5);

	if (!version)
		return;
	if (version < 2)
	{
		int last_mpeg      = -1;
		bool last_analyzed = false;

		STATE_DO(p, last_mpeg);
		STATE_DO(p, next_stream_id);
		STATE_DO(p, last_analyzed);
		/* Let's assume the oldest version. */
		lib_version = 0x0101;
	}
	else
	{
		put_callback_multi = version >= 3;
		if (version >= 3)
			STATE_DO(p, put_packets_added);
		else
			put_packets_added = 0;
		if (version >= 4)
			STATE_DO(p, lib_crc);
		else
			lib_crc = 0;
		STATE_DO(p, next_stream_id);
		STATE_DO(p, lib_version);
	}
	STATE_DO(p, is_init);
	STATE_DO(p, action_post_put);
	mips_action_restore(action_post_put, &post_put_type);

	mpegs_state(p);

	if (version >= 5)
		STATE_DO(p, avc_resource_flags);
	else
		avc_resource_flags = 0;
	state_section_end(p, "sceMpeg");
}

void __VideoPmpDoState(PointerWrap *p)
{
	if (!state_section(p, "PMPVideo", 0, 1))
		return;
	STATE_DO(p, pmp_source);
	STATE_DO(p, pmp_blocks);
	state_section_end(p, "PMPVideo");
}

/* --- the header of a movie --- */

static int version_of(u32 raw_version)
{
	switch (raw_version)
	{
	case PSMF_VERSION_0012: return 0;
	case PSMF_VERSION_0013: return 1;
	case PSMF_VERSION_0014: return 2;
	case PSMF_VERSION_0015: return 3;
	default:                return -1;
	}
}

/* False if it is no header of a movie. */
static bool read_info(const u8 *data, u32 size, mpeg_info_t *info)
{
	memset(info, 0, sizeof(*info));
	if (size < 144)
		return false;
	memcpy(&info->magic, data, 4);
	memcpy(&info->raw_version, data + PSMF_STREAM_VERSION_OFFSET, 4);
	info->version     = version_of(info->raw_version);
	info->offset      = psmf_u32(data + PSMF_STREAM_OFFSET_OFFSET);
	info->stream_size = psmf_u32(data + PSMF_STREAM_SIZE_OFFSET);
	info->first_time  = psmf_time_stamp(data + PSMF_FIRST_TIMESTAMP_OFFSET);
	info->last_time   = psmf_time_stamp(data + PSMF_LAST_TIMESTAMP_OFFSET);
	/* TODO */
	info->first_date  = (u32)info->first_time;
	info->last_date   = (u32)info->last_time;

	if (info->first_time != FIRST_TIME_STAMP)
		WARN_LOG(LOG_Mpeg, "Unexpected mpeg first timestamp: %llx / %lld",
			(unsigned long long)info->first_time, (long long)info->first_time);
	return info->magic == PSMF_MAGIC && info->version >= 0 && (info->offset & 2047) == 0 && info->offset != 0;
}

static void log_info(const mpeg_info_t *info)
{
	INFO_LOG(LOG_Mpeg, "Stream offset: %d, Stream size: 0x%X", (int)info->offset, info->stream_size);
	INFO_LOG(LOG_Mpeg, "First timestamp: %lld, Last timestamp: %lld",
		(long long)info->first_time, (long long)info->last_time);
}

/* data can be the context's own header. */
static void analyze(mpeg_t *ctx, const u8 *data, u32 size)
{
	static const u8 offset[4] = { 0, 0, 0x08, 0 };
	const bool valid = read_info(data, size, &ctx->info);

	ctx->warm_up           = 0;
	ctx->avc.width         = size >= 144 ? data[142] * 16 : 0;
	ctx->avc.height        = size >= 144 ? data[143] * 16 : 0;
	ctx->avc.decode_result = 1;
	ctx->avc.frame_status  = 0;
	ctx->video_frames      = 0;
	ctx->audio_frames      = 0;
	ctx->audio_ended       = false;
	ctx->video_ended       = false;
	if (!valid)
		return;

	if (!ctx->analyzed && ctx->info.stream_size > 0 && size >= ctx->info.offset)
	{
		const ring_t *ring = get_ring(ctx->ring);

		/* TODO: Does it make any sense without a ring? */
		media_engine_load(ctx->engine, data, ctx->info.offset, ring ? ring->packets * ring->packet_size : 0);
		/* When used with scePsmf, some applications attempt to use sceMpegQueryStreamOffset
		 * and sceMpegQueryStreamSize, which forces a packet overwrite in the Media Engine and in
		 * the MPEG ringbuffer.
		 * Mark the current MPEG as analyzed to filter this, and restore it at sceMpegFinish. */
		ctx->analyzed = true;
	}

	if (data != ctx->header)
		memcpy(ctx->header, data, size < sizeof(ctx->header) ? size : sizeof(ctx->header));
	memcpy(ctx->header + PSMF_STREAM_OFFSET_OFFSET, offset, sizeof(offset));
	log_info(&ctx->info);
}

/* The header at an address, and how much there can be of it. */
static const u8 *guest_header(u32 address, u32 *size)
{
	*size = ClampValidSizeAt(address, 32768);
	PrepareVideoMemoryAccess(address, *size);
	return GetPointerUnchecked(address);
}

/* --- system calls --- */

static u32 sceMpegInit(void)
{
	/* TODO: Need to properly hook module load/unload for this to return an error. */
	if (is_init)
		WARN_LOG(LOG_Mpeg, "sceMpegInit(): already initialized");
	else
		INFO_LOG(LOG_Mpeg, "sceMpegInit(), mpegLibVersion 0x%0x, mpegLibcrc %x", lib_version, lib_crc);
	is_init = true;
	return hleDelayResult(hleNoLog(0), "mpeg init", 750);
}

static u32 ring_mem_size(int packets)
{
	return (u32)packets * (104 + PACKET_BYTES);
}

static u32 sceMpegRingbufferQueryMemSize(int packets)
{
	return hleLogDebug(LOG_Mpeg, ring_mem_size(packets));
}

static u32 sceMpegRingbufferConstruct(u32 address, u32 packets, u32 data, u32 size, u32 callback, u32 callback_arg)
{
	ring_t *ring = get_ring(address);

	if (!ring)
	{
		ERROR_LOG(LOG_Mpeg, "sceMpegRingbufferConstruct(%08x, %i, %08x, %08x, %08x, %08x): bad ringbuffer, should crash",
			address, packets, data, size, callback, callback_arg);
		return hleNoLog(SCE_KERNEL_ERROR_ILLEGAL_ADDRESS);
	}
	if ((int)size < 0)
	{
		ERROR_LOG(LOG_Mpeg, "sceMpegRingbufferConstruct(%08x, %i, %08x, %08x, %08x, %08x): invalid size",
			address, packets, data, size, callback, callback_arg);
		return hleNoLog(SCE_MPEG_ERROR_NO_MEMORY);
	}
	if (ring_mem_size(packets) > size)
	{
		if (packets < 0x00100000)
		{
			ERROR_LOG(LOG_Mpeg, "sceMpegRingbufferConstruct(%08x, %i, %08x, %08x, %08x, %08x): too many packets for buffer",
				address, packets, data, size, callback, callback_arg);
			return hleNoLog(SCE_MPEG_ERROR_NO_MEMORY);
		}
		/* The PSP's firmware allows some cases here, due to a bug in its validation. */
		ERROR_LOG(LOG_Mpeg, "sceMpegRingbufferConstruct(%08x, %i, %08x, %08x, %08x, %08x): too many packets for buffer, bogus size",
			address, packets, data, size, callback, callback_arg);
	}

	ring->packets           = packets;
	ring->packets_read      = 0;
	ring->packets_write_pos = 0;
	ring->packets_avail     = 0;
	ring->packet_size       = PACKET_BYTES;
	ring->data              = data;
	ring->callback          = callback;
	ring->callback_arg      = callback_arg;
	ring->data_upper_bound  = data + packets * PACKET_BYTES;
	/* I'm starting to think this is just padding or something.
	 * It's not written by this function. */
	if (ring->sema != 0)
		WARN_LOG(LOG_Mpeg, "Detected 'semaID' (might not be) %d (%08x)", ring->sema, ring->sema);
	ring->mpeg = 0;
	/* This isn't in ver 0104, but it is in 0105. */
	if (lib_version >= 0x0105)
		ring->gp = __KernelGetModuleGP(__KernelGetCurThreadModuleId());
	return hleLogDebug(LOG_Mpeg, 0);
}

static u32 required_mem(void)
{
	return lib_version < 0x0105 ? MEMSIZE_0104 : MEMSIZE_0105;
}

/* ddr_top is currently ignored. */
static u32 sceMpegCreate(u32 address, u32 data, u32 size, u32 ring_address, u32 frame_width, u32 mode, u32 ddr_top)
{
	const u32 handle = data + 0x30;
	ring_t *ring;
	mpeg_t *ctx;

	(void)mode;
	(void)ddr_top;
	/* pspautotests intr/delays. */
	if (__IsInInterrupt())
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_IN_INTERRUPT, "in interrupt");
	if (!IsValidAddress(address))
		return hleLogWarning(LOG_Mpeg, -1, "invalid addresses");
	if (size < required_mem())
		return hleLogWarning(LOG_Mpeg, SCE_MPEG_ERROR_NO_MEMORY);
	if (!IsValidRange(handle, 24))
		return hleLogWarning(LOG_Mpeg, -1, "invalid addresses");

	ring = get_ring(ring_address);
	if (ring)
	{
		ring->packets_avail = ring->packet_size == 0 ? 0
			: ring->packets - (s32)((ring->data_upper_bound - ring->data) / ring->packet_size);
		ring->mpeg          = address;
	}

	/* Generate, and write mpeg handle into mpeg data, for some reason */
	WriteUnchecked_U32(handle, address);
	/* Initialize fake mpeg struct. */
	MemcpyToGuestUnchecked(handle, "LIBMPEG\0" "001", 12);
	WriteUnchecked_U32((u32)-1, handle + 12);
	if (ring)
	{
		WriteUnchecked_U32(ring_address, handle + 16);
		WriteUnchecked_U32(ring->data_upper_bound, handle + 20);
	}

	if (mpeg_index(handle) >= 0)
		WARN_LOG(LOG_HLE, "Replacing existing mpeg context at %08x", address);
	ctx = mpeg_new();
	if (!ctx || !mpeg_add(handle, ctx))
	{
		if (ctx)
			mpeg_free(ctx);
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_NO_MEMORY);
	}
	ctx->ring                = ring_address;
	ctx->pixel_mode          = GE_CMODE_32BIT_ABGR8888; /* TODO: What's the actual default? */
	ctx->default_frame_width = frame_width;
	/* Detailed "analysis" is done later in Query* for some reason. */
	return hleDelayResult(hleLogInfo(LOG_Mpeg, 0), "mpeg create", 29000);
}

static int sceMpegDelete(u32 mpeg)
{
	mpeg_t *ctx = get_mpeg(mpeg);
	int i;

	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	for (i = mpeg_index(ctx->handle) + 1; i < mpeg_count; i++)
		mpegs[i - 1] = mpegs[i];
	mpeg_count--;
	mpeg_free(ctx);
	return hleDelayResult(hleLogDebug(LOG_Mpeg, 0), "mpeg delete", 40000);
}

static int sceMpegAvcDecodeMode(u32 mpeg, u32 mode_address)
{
	mpeg_t *ctx;
	int mode, pixel_mode;

	if (!IsValidRange(mode_address, 8))
		return hleLogWarning(LOG_Mpeg, -1, "invalid addresses");
	ctx = get_mpeg(mpeg);
	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");

	DEBUG_LOG(LOG_Mpeg, "sceMpegAvcDecodeMode(%08x, %08x)", mpeg, mode_address);
	mode       = ReadUnchecked_U32(mode_address);
	pixel_mode = ReadUnchecked_U32(mode_address + 4);
	if (pixel_mode >= GE_CMODE_16BIT_BGR5650 && pixel_mode <= GE_CMODE_32BIT_ABGR8888)
		ctx->pixel_mode = pixel_mode;
	else
		ERROR_LOG(LOG_Mpeg, "sceMpegAvcDecodeMode(%i, %i): unknown pixelMode ", mode, pixel_mode);
	return hleNoLog(0);
}

static int sceMpegQueryStreamOffset(u32 mpeg, u32 buffer, u32 offset_address)
{
	const u8 *header;
	mpeg_t *ctx;
	u32 size;

	if (!IsValidAddress(buffer) || !IsValidAddress(offset_address))
		return hleLogWarning(LOG_Mpeg, -1, "invalid addresses");
	ctx = get_mpeg(mpeg);
	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");

	/* Kinda destructive, no? Shouldn't this just do what sceMpegQueryStreamSize does? */
	header = guest_header(buffer, &size);
	analyze(ctx, header, size);
	WriteUnchecked_U32(0, offset_address);
	if (ctx->info.magic != PSMF_MAGIC)
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_INVALID_VALUE, "Bad PSMF magic");
	if (ctx->info.version < 0)
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_BAD_VERSION, "Bad version");
	if ((ctx->info.offset & 2047) != 0 || ctx->info.offset == 0)
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_INVALID_VALUE, "Bad offset");
	WriteUnchecked_U32(ctx->info.offset, offset_address);
	return hleLogDebug(LOG_Mpeg, 0);
}

static u32 sceMpegQueryStreamSize(u32 buffer, u32 size_address)
{
	const u8 *header;
	mpeg_info_t info;
	u32 size;

	if (!IsValidAddress(buffer) || !IsValidAddress(size_address))
		return hleLogWarning(LOG_Mpeg, -1, "invalid addresses");
	header = guest_header(buffer, &size);
	if (read_info(header, size, &info))
		log_info(&info);
	WriteUnchecked_U32(0, size_address);
	if (info.magic != PSMF_MAGIC)
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_INVALID_VALUE, "Bad PSMF magic");
	if ((info.offset & 2047) != 0)
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_INVALID_VALUE, "Bad offset %08x", info.offset);
	WriteUnchecked_U32(info.stream_size, size_address);
	return hleLogDebug(LOG_Mpeg, 0);
}

static int sceMpegRegistStream(u32 mpeg, u32 type, u32 num)
{
	mpeg_t *ctx = get_mpeg(mpeg);
	stream_t *s;

	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	switch (type)
	{
	case AVC_STREAM:
		ctx->avc_registered = true;
		media_engine_add_video_stream(ctx->engine, num);
		/* TODO: Probably incorrect? */
		media_engine_set_video_stream(ctx->engine, num);
		break;
	case AUDIO_STREAM:
	case ATRAC_STREAM:
		ctx->atrac_registered = true;
		/* TODO: Probably incorrect? */
		media_engine_set_audio_stream(ctx->engine, num);
		break;
	case PCM_STREAM:
		ctx->pcm_registered = true;
		break;
	case DATA_STREAM:
		ctx->data_registered = true;
		break;
	default:
		DEBUG_LOG(LOG_Mpeg, "sceMpegRegistStream(%i) : unknown stream type", type);
		break;
	}
	s = get_stream(ctx, next_stream_id);
	if (!s)
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_NO_MEMORY);
	s->info.type        = type;
	s->info.num         = num;
	s->info.sid         = next_stream_id;
	s->info.needs_reset = true;
	s->ignored          = false;
	return hleLogInfo(LOG_Mpeg, next_stream_id++);
}

static int sceMpegMallocAvcEsBuf(u32 mpeg)
{
	mpeg_t *ctx = get_mpeg(mpeg);
	int i;

	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	/* Doesn't actually malloc, just keeps track of a couple of flags */
	for (i = 0; i < ES_BUFFERS; i++)
	{
		if (!ctx->es_buffers[i])
		{
			ctx->es_buffers[i] = true;
			return hleLogDebug(LOG_Mpeg, i + 1);
		}
	}
	/* No es buffer */
	return hleLogDebug(LOG_Mpeg, 0);
}

static int sceMpegFreeAvcEsBuf(u32 mpeg, int buffer)
{
	mpeg_t *ctx = get_mpeg(mpeg);

	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	if (buffer == 0)
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_INVALID_VALUE);
	/* TODO: Check if it's already been free'd? */
	if (buffer >= 1 && buffer <= ES_BUFFERS)
		ctx->es_buffers[buffer - 1] = false;
	return hleLogDebug(LOG_Mpeg, 0);
}

/* All blocks as one access unit. A single one stays where it is. */
static const u8 *pmp_access_unit(size_t *size)
{
	u32 at       = pmp_source;
	size_t total = 0;
	int i;

	for (i = 0; i < pmp_blocks; i++, at += sizeof(SceMpegLLI))
	{
		const SceMpegLLI *lli = GUEST_PTR(const SceMpegLLI, at);
		const u8 *block;

		if (!lli)
			break;
		block = GetPointerRangeOrException(lli->pSrc, lli->iSize);
		if (!block)
			continue;
		if (pmp_blocks == 1)
		{
			*size = lli->iSize;
			return block;
		}
		if (total + lli->iSize > pmp_frame_size)
		{
			const size_t wanted = (total + lli->iSize) * 2;
			u8 *grown           = (u8 *)pool_resize(pmp_frame, wanted);

			if (!grown)
				break;
			pmp_frame      = grown;
			pmp_frame_size = wanted;
		}
		memcpy(pmp_frame + total, block, lli->iSize);
		total += lli->iSize;
	}
	*size = total;
	return pmp_frame;
}

/* Decodes pmp video into the media engine's frame. Returns whether the video is pmp;
 * got_frame is whether a frame came out. */
static bool decode_pmp(mpeg_t *ctx, ring_t *ring, bool *got_frame)
{
	const u8 *unit;
	size_t size;

	*got_frame = false;
	/* the current video is pmp iff this is a valid address */
	if (!IsValidAddress(pmp_source))
		return false;
	if (!ctx->is_pmp)
	{
		media_engine_start_pmp(ctx->engine);
		ctx->info.first_time = 0;
		ctx->info.last_time  = 0;
		ctx->is_pmp          = true;
	}
	ring->packets_read = pmp_blocks;
	unit       = pmp_access_unit(&size);
	*got_frame = media_engine_decode_unit(ctx->engine, unit, (int)size, ctx->pixel_mode);
	DEBUG_LOG(LOG_Mpeg, "got_picture %d", (int)*got_frame);
	/* must be zero after decoding. */
	pmp_source = 0;
	return true;
}

static u32 frame_width_of(const mpeg_t *ctx, u32 frame_width)
{
	if (frame_width)
		return frame_width;
	return ctx->default_frame_width ? ctx->default_frame_width : (u32)ctx->avc.width;
}

/* What is left in the ring after a decode. */
static void update_avail(const mpeg_t *ctx, ring_t *ring, s32 before)
{
	const s32 after = packets_used(ctx, ring);

	/* Don't actually reset avail, we only change it by what was decoded.
	 * Garbage frames can cause this to be incorrect, but some games expect that. */
	if (lib_version <= 0x0103)
		ring->packets_avail += after - before;
	else
		ring->packets_avail = after;
}

static u32 sceMpegAvcDecode(u32 mpeg, u32 au_address, u32 frame_width, u32 buffer_address, u32 init_address)
{
	mpeg_t *ctx = get_mpeg(mpeg);
	mpeg_au_t au;
	ring_t *ring;
	u32 buffer, init;
	s32 before;
	int delay = 0;
	bool is_pmp, got_frame;

	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	/* wtf, go sudoku passes in 0xcccccccc */
	frame_width = frame_width_of(ctx, frame_width);
	au_read(&au, au_address);
	ring = get_ring(ctx->ring);
	if (!ring)
		return hleLogError(LOG_Mpeg, -1, "Bogus mpegringbufferaddr");
	if (!IsValidRange(buffer_address, 4) || !IsValidRange(init_address, 4))
		return hleLogError(LOG_Mpeg, -1, "invalid addresses");

	buffer = ReadUnchecked_U32(buffer_address);
	init   = ReadUnchecked_U32(init_address);
	DEBUG_LOG(LOG_Mpeg, "video: bufferAddr = %08x, *buffer = %08x, *init = %08x", buffer_address, buffer, init);

	is_pmp = decode_pmp(ctx, ring, &got_frame);
	if (ring->packets_read == 0 || media_engine_video_ended(ctx->engine))
		return hleDelayResult(hleLogWarning(LOG_Mpeg, SCE_MPEG_ERROR_AVC_DECODE_FATAL, "mpeg buffer empty"),
			"mpeg buffer empty", AVC_EMPTY_US);

	before = packets_used(ctx, ring);
	/* We stored the video stream id here in sceMpegGetAvcAu(). */
	media_engine_set_video_stream(ctx->engine, au.es_buffer);

	if (is_pmp)
		delay = got_frame ? 30 : 0;
	else
	{
		got_frame = media_engine_step(ctx->engine, ctx->pixel_mode, false);
		if (!got_frame)
			ctx->avc.frame_status = 0;
	}
	if (got_frame)
	{
		media_engine_write(ctx->engine, buffer, frame_width, ctx->pixel_mode);
		ctx->avc.frame_status = 1;
		ctx->video_frames++;
	}
	update_avail(ctx, ring, before);
	au.pts = media_engine_video_time(ctx->engine) + ctx->info.first_time;
	au_write(&au, au_address);

	/* The current frame's status, or what Killzone - Liberation expects, issue #16727 */
	WriteOrException_U32(lib_version >= 0x0105 && lib_version < 0x010a ? 1 : ctx->avc.frame_status, init_address);
	ctx->avc.decode_result = 1;

	return hleDelayResult(hleLogDebug(LOG_Mpeg, 0), "mpeg decode",
		delay + (ctx->video_frames <= 1 ? AVC_FIRST_US : AVC_DECODE_US));
}

static u32 sceMpegAvcDecodeStop(u32 mpeg, u32 frame_width, u32 buffer_address, u32 status_address)
{
	(void)frame_width;
	if (!IsValidAddress(buffer_address) || !IsValidAddress(status_address))
		return hleLogError(LOG_Mpeg, -1, "invalid addresses");
	if (!get_mpeg(mpeg))
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	/* No last frame generated */
	WriteOrException_U32(0, status_address);
	return hleLogDebug(LOG_Mpeg, 0);
}

static u32 sceMpegUnRegistStream(u32 mpeg, int id)
{
	mpeg_t *ctx = get_mpeg(mpeg);
	stream_t *s;

	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	ctx->avc_registered = false;
	s = get_stream(ctx, id);
	if (s)
		memset(&s->info, 0, sizeof(s->info));
	ctx->analyzed = false;
	return hleNoLog(0);
}

static int sceMpegAvcDecodeDetail(u32 mpeg, u32 detail_address)
{
	mpeg_t *ctx;
	int i;

	if (!IsValidRange(detail_address, 36))
		return hleLogError(LOG_Mpeg, -1, "invalid addresses");
	ctx = get_mpeg(mpeg);
	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	WriteUnchecked_U32(ctx->avc.decode_result, detail_address);
	WriteUnchecked_U32(ctx->video_frames, detail_address + 4);
	WriteUnchecked_U32(ctx->avc.width, detail_address + 8);
	WriteUnchecked_U32(ctx->avc.height, detail_address + 12);
	for (i = 16; i < 32; i += 4)
		WriteUnchecked_U32(0, detail_address + i);
	WriteUnchecked_U32(ctx->avc.frame_status, detail_address + 32);
	return hleLogDebug(LOG_Mpeg, 0);
}

static u32 sceMpegAvcDecodeStopYCbCr(u32 mpeg, u32 buffer_address, u32 status_address)
{
	if (!IsValidAddress(buffer_address) || !IsValid4AlignedAddress(status_address))
		return hleLogError(LOG_Mpeg, -1, "UNIMPL + invalid addresses");
	if (!get_mpeg(mpeg))
		return hleLogWarning(LOG_Mpeg, -1, "UNIMPL + bad mpeg handle");
	ERROR_LOG(LOG_Mpeg, "UNIMPL sceMpegAvcDecodeStopYCbCr(%08x, %08x, %08x)", mpeg, buffer_address, status_address);
	WriteUnchecked_U32(0, status_address);
	return hleNoLog(0);
}

static int sceMpegAvcDecodeYCbCr(u32 mpeg, u32 au_address, u32 buffer_address, u32 init_address)
{
	mpeg_t *ctx = get_mpeg(mpeg);
	mpeg_au_t au;
	ring_t *ring;
	s32 before;

	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	au_read(&au, au_address);
	ring = get_ring(ctx->ring);
	if (!ring)
		return hleLogError(LOG_Mpeg, -1, "Bogus mpegringbufferaddr");
	if (ring->packets_read == 0 || media_engine_video_ended(ctx->engine))
		return hleDelayResult(hleLogWarning(LOG_Mpeg, SCE_MPEG_ERROR_AVC_DECODE_FATAL, "mpeg buffer empty"),
			"mpeg buffer empty", AVC_EMPTY_US);

	before = packets_used(ctx, ring);
	/* We stored the video stream id here in sceMpegGetAvcAu(). */
	media_engine_set_video_stream(ctx->engine, au.es_buffer);
	if (!IsValidRange(buffer_address, 4) || !IsValidRange(init_address, 4))
		return hleLogError(LOG_Mpeg, -1, "invalid addresses");
	DEBUG_LOG(LOG_Mpeg, "*buffer = %08x, *init = %08x", ReadUnchecked_U32(buffer_address), ReadUnchecked_U32(init_address));

	/* Don't draw here, we'll draw in the Csc func. */
	ctx->avc.frame_status = media_engine_step(ctx->engine, ctx->pixel_mode, false) ? 1 : 0;
	ctx->video_frames    += ctx->avc.frame_status;
	update_avail(ctx, ring, before);
	au.pts = media_engine_video_time(ctx->engine) + ctx->info.first_time;
	au_write(&au, au_address);

	/* The current frame's status, or what Sunday Vs Magazine Shuuketsu! Choujou Daikessen expects, issue #11060 */
	WriteUnchecked_U32(lib_version >= 0x010A ? 1 : ctx->avc.frame_status, init_address);
	ctx->avc.decode_result = 1;
	return hleDelayResult(hleLogDebug(LOG_Mpeg, 0), "mpeg decode", ctx->video_frames <= 1 ? AVC_FIRST_US : AVC_DECODE_US);
}

static u32 sceMpegAvcDecodeFlush(u32 mpeg)
{
	if (!get_mpeg(mpeg))
		return hleLogWarning(LOG_Mpeg, -1, "UNIMPL + bad mpeg handle");
	return hleLogWarning(LOG_Mpeg, 0, "UNIMPL");
}

static int sceMpegInitAu(u32 mpeg, u32 buffer, u32 au_address)
{
	mpeg_t *ctx = get_mpeg(mpeg);
	mpeg_au_t au;

	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	/* This esbuffer has been allocated for Avc, or left as Atrac.
	 * Default to 0, since we stuff the stream id in here.  Technically, we shouldn't.
	 * TODO: Do something better to track the AU data.  This used to be the buffer. */
	memset(&au, 0, sizeof(au));
	if (buffer >= 1 && buffer <= ES_BUFFERS && ctx->es_buffers[buffer - 1])
		au.es_size = AVC_ES_SIZE;
	else
	{
		au.es_size = ATRAC_ES_SIZE;
		au.dts     = -1;
	}
	au_write(&au, au_address);
	return hleLogDebug(LOG_Mpeg, 0);
}

static int sceMpegQueryAtracEsSize(u32 mpeg, u32 es_size_address, u32 out_size_address)
{
	if (!IsValid4AlignedAddress(es_size_address) || !IsValid4AlignedAddress(out_size_address))
		return hleLogError(LOG_Mpeg, -1, "invalid addresses");
	if (!get_mpeg(mpeg))
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	WriteUnchecked_U32(ATRAC_ES_SIZE, es_size_address);
	WriteUnchecked_U32(ATRAC_ES_OUTPUT_SIZE, out_size_address);
	return hleLogDebug(LOG_Mpeg, 0);
}

static int sceMpegRingbufferAvailableSize(u32 address)
{
	ring_t *ring = get_ring(address);
	mpeg_t *ctx;

	if (!ring)
		return hleLogError(LOG_Mpeg, SCE_KERNEL_ERROR_ILLEGAL_ADDRESS, "invalid ringbuffer, should crash");
	ctx = get_mpeg(ring->mpeg);
	if (!ctx)
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_NOT_YET_INIT, "bad mpeg handle");
	ctx->ring = address;

	/* PPSSPP doesn't have a fully asynchronous Media Engine thread to constantly drain the buffer.
	 * Games like Ridge Racer 2 rely on this function to implicitly update the available size.
	 * However, we must NOT overwrite packetsAvail if the stream hasn't been initialized/analyzed yet.
	 * This protects manual struct modifications (like in the 'avail' test) prior to stream playback. */
	if (ctx->analyzed)
		ring->packets_avail = packets_used(ctx, ring);

	hleEatCycles(2020);
	hleReSchedule("mpeg ringbuffer avail");
	VERBOSE_LOG(LOG_Mpeg, "%i=sceMpegRingbufferAvailableSize(%08x)", ring->packets - ring->packets_avail, address);
	return hleNoLog(ring->packets - ring->packets_avail);
}

/* It seems validation is done only by older mpeg libs. */
static bool packets_are_valid(const ring_t *ring, int added)
{
	const u32 at = ring->data + (u32)(ring->packets_read % ring->packets) * PACKET_BYTES;
	const u32 size = ClampValidSizeAt(at, added * PACKET_BYTES);
	/* TODO: Faster / less wasteful validation. */
	mpeg_demux_t *demuxer = mpeg_demux_new(added * PACKET_BYTES, 0);
	const u8 *data        = GetPointerOrException(at);
	bool valid            = true;
	u32 i;

	for (i = 0; demuxer && data && i < size / PACKET_BYTES; i++)
	{
		mpeg_demux_add(demuxer, data + i * PACKET_BYTES, PACKET_BYTES);
		if (!mpeg_demux_run(demuxer, 0xFFFF))
			valid = false;
	}
	mpeg_demux_free(demuxer);
	return valid;
}

/* Has the game write packets into the ring: as many as fit before its end. */
static void call_put(ring_t *ring, u32 address, s32 packets, bool multi)
{
	const s32 offset   = ring->packets_write_pos % ring->packets;
	const s32 room     = ring->packets - offset;
	const s32 count    = packets < room ? packets : room;
	u32 data[MIPS_ACTION_DATA];
	u32 args[3];

	memset(data, 0, sizeof(data));
	data[0] = address;
	data[1] = multi ? packets - count : 0;
	args[0] = ring->data + (u32)offset * PACKET_BYTES;
	args[1] = count;
	args[2] = ring->callback_arg;
	hleEnqueueCall(ring->callback, 3, args, action_post_put, data);
}

static void post_put(const u32 *data, mips_result_t *result)
{
	const u32 address   = data[0];
	const s32 remaining = (s32)data[1];
	ring_t *ring        = get_ring(address);
	mpeg_t *ctx         = ring ? get_mpeg(ring->mpeg) : NULL;
	int added           = (int)currentMIPS->r[MIPS_REG_V0];

	if (added > 0)
		put_packets_added += added;
	if (!ctx || ring->packets <= 0)
	{
		ERROR_LOG(LOG_Mpeg, "sceMpegRingbufferPut: bad mpeg handle %08x", ring ? ring->mpeg : 0);
		return;
	}
	if (added > 0)
	{
		const int room = ring->packets - ring->packets_avail;
		u32 at, size;
		const u8 *packets;
		int taken;

		if (lib_version < 0x0105 && !packets_are_valid(ring, added))
		{
			/* Bail out early - don't accept any of the packets, even the good ones.
			 * This happens during legit playback at the Burnout Legends menu! */
			ERROR_LOG(LOG_Mpeg, "sceMpegRingbufferPut(): invalid mpeg data");
			result->v0 = SCE_MPEG_ERROR_INVALID_VALUE;
			if (lib_version <= 0x0103)
			{
				/* Act like they were actually added, but don't increment read pos. */
				ring->packets_write_pos += added;
				ring->packets_avail     += added;
			}
			return;
		}

		if (ring->packets_read == 0)
		{
			analyze(ctx, ctx->header, sizeof(ctx->header));
			media_engine_load(ctx->engine, ctx->header, sizeof(ctx->header), ring->packets * ring->packet_size);
		}
		if (added > room)
		{
			WARN_LOG(LOG_Mpeg, "sceMpegRingbufferPut clamping packetsAdded old=%i new=%i", added, room);
			added = room;
		}
		at      = ring->data + (u32)(ring->packets_write_pos % ring->packets) * PACKET_BYTES;
		packets = GetPointerOrException(at);
		size    = added > 0 && packets ? ClampValidSizeAt(at, added * PACKET_BYTES) : 0;
		PrepareVideoMemoryAccess(at, size);
		taken   = media_engine_add(ctx->engine, packets, size) / PACKET_BYTES;
		if (taken != added)
			WARN_LOG(LOG_Mpeg, "sceMpegRingbufferPut(): unable to enqueue all added packets, going to overwrite some frames (%d != %d)", taken, added);
		ring->packets_read      += added;
		ring->packets_write_pos += added;
		ring->packets_avail     += added;

		if (remaining > 0)
		{
			if (added > remaining)
				WARN_LOG(LOG_Mpeg, "Wrote more packets than expected (added %d, remaining %d).", added, remaining);
			else if (added < remaining)
				/* Call the callback again to get more packets. */
				call_put(ring, address, remaining, true);
		}
	}
	DEBUG_LOG(LOG_Mpeg, "packetAdded: %i packetsRead: %i packetsTotal: %i", added, ring->packets_read, ring->packets);

	/* The total, or the error of the first. */
	result->v0 = added < 0 && put_packets_added == 0 ? added : put_packets_added;
}

/* Program signals that it has written data to the ringbuffer and gets a callback ? */
static u32 sceMpegRingbufferPut(u32 address, int packets, int available)
{
	ring_t *ring = get_ring(address);

	/* Would have crashed before, TODO test behavior. */
	if (!ring)
		return hleLogError(LOG_Mpeg, -1, "invalid ringbuffer address");
	if (packets > available)
		packets = available;
	/* Generally, program will call sceMpegRingbufferAvailableSize() before this func.
	 * Seems still need to check actual available, Patapon 3 for example. */
	if (packets > ring->packets - ring->packets_avail)
		packets = ring->packets - ring->packets_avail;
	if (packets <= 0 || ring->packets <= 0)
		return hleLogDebug(LOG_Mpeg, 0, "no packets to enqueue");
	if (!get_mpeg(ring->mpeg))
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle %08x", ring->mpeg);

	put_packets_added = 0;
	/* Execute callback function as a direct MipsCall, no blocking here so no messing around with wait states etc */
	if (ring->callback != 0)
	{
		DEBUG_LOG(LOG_Mpeg, "sceMpegRingbufferPut(%08x, %i, %i)", address, packets, available);
		/* Call this multiple times until we get all of them.
		 * Normally this would be if it did not read enough, but also if available > packets.
		 * Should ultimately return the TOTAL number of returned packets.
		 * Old savestates don't use this feature, just for compatibility. */
		call_put(ring, address, packets, put_callback_multi);
	}
	else
		ERROR_LOG(LOG_Mpeg, "sceMpegRingbufferPut: callback_addr zero");
	return hleNoLog(0);
}

static int sceMpegGetAvcAu(u32 mpeg, u32 stream_id, u32 au_address, u32 attr_address)
{
	mpeg_t *ctx = get_mpeg(mpeg);
	const ring_t *ring;
	mpeg_au_t au;
	stream_t *s;
	u32 result = 0;

	if (!ctx)
		return hleLogError(LOG_Mpeg, -1, "bad mpeg handle");
	ring = get_ring(ctx->ring);
	/* Would have crashed before, TODO test behavior. */
	if (!ring)
		return hleLogError(LOG_Mpeg, -1, "invalid ringbuffer address");
	if (psp_compat_flags()->MpegAvcWarmUp && ctx->warm_up == 0)
	{
		ctx->warm_up++;
		return hleLogDebug(LOG_Mpeg, SCE_MPEG_ERROR_NO_DATA, "warming up (%d)", ctx->warm_up);
	}

	au_read(&au, au_address);
	if (ring->packets_read == 0 || ring->packets_avail == 0)
	{
		au.pts = 0;
		au.dts = 0;
		au_write(&au, au_address);
		/* TODO: Does this really reschedule? */
		return hleDelayResult(hleLogDebug(LOG_Mpeg, SCE_MPEG_ERROR_NO_DATA), "mpeg get avc", 2000);
	}
	s = find_stream(ctx, stream_id);
	if (!s)
		return hleLogWarning(LOG_Mpeg, -1, "invalid video stream %08x", stream_id);

	/* It is the memory where this au data goes.  We don't write the data to memory.
	 * Instead, let's abuse it to keep track of the stream number. */
	au.es_buffer = s->info.num;
	au.pts       = media_engine_video_time(ctx->engine) + ctx->info.first_time;
	au.dts       = au.pts - VIDEO_TIME_STAMP_STEP;
	if (s->ignored)
	{
		au_write(&au, au_address);
		if (IsValid4AlignedAddress(attr_address))
			WriteUnchecked_U32(1, attr_address);
		return hleDelayResult(hleLogDebug(LOG_Mpeg, 0), "mpeg get avc ignore", 100);
	}
	s->info.needs_reset = false;

	if (media_engine_video_ended(ctx->engine))
	{
		INFO_LOG(LOG_Mpeg, "video end reach. pts: %i dts: %i", (int)au.pts, (int)media_engine_duration(ctx->engine));
		au.dts = -1;
		result = SCE_MPEG_ERROR_NO_DATA;
	}
	au_write(&au, au_address);
	/* Jeanne d'Arc return 00000000 as attrAddr here and cause WriteMemoryOrRaiseException error */
	if (result == 0 && IsValidAddress(attr_address))
		WriteOrException_U32(1, attr_address);

	/* TODO: sceMpegGetAvcAu seems to modify esSize, and delay when it's > 1000 or something.
	 * There's definitely more to it, but ultimately it seems games should expect it to delay randomly. */
	return hleDelayResult(hleLogDebug(LOG_Mpeg, result), "mpeg get avc", 100);
}

static u32 sceMpegFinish(void)
{
	/* TODO: Need to properly hook module load/unload for this to return an error. */
	if (!is_init)
		WARN_LOG(LOG_Mpeg, "sceMpegFinish(...): not initialized");
	else
	{
		INFO_LOG(LOG_Mpeg, "sceMpegFinish()");
		pmp_shutdown();
	}
	is_init = false;
	return hleDelayResult(hleLogDebug(LOG_Mpeg, 0), "mpeg finish", 250);
}

static u32 sceMpegQueryMemSize(void)
{
	return hleLogDebug(LOG_Mpeg, required_mem());
}

static int sceMpegGetAtracAu(u32 mpeg, u32 stream_id, u32 au_address, u32 attr_address)
{
	mpeg_t *ctx = get_mpeg(mpeg);
	const ring_t *ring;
	mpeg_au_t au;
	stream_t *s;
	u32 result = 0;

	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	ring = get_ring(ctx->ring);
	/* Would have crashed before, TODO test behavior. */
	if (!ring)
		return hleLogWarning(LOG_Mpeg, -1, "invalid ringbuffer address");

	au_read(&au, au_address);
	s = find_stream(ctx, stream_id);
	if (s)
		s->info.needs_reset = false;
	else
		/* TODO: Why was this changed to not return an error? */
		WARN_LOG(LOG_Mpeg, "sceMpegGetAtracAu: invalid audio stream %08x", stream_id);

	if (s && s->ignored)
	{
		au.pts       = media_engine_audio_time(ctx->engine) + ctx->info.first_time;
		au.dts       = au.pts;
		au.es_buffer = s->info.num;
		au_write(&au, au_address);
		if (IsValid4AlignedAddress(attr_address))
			WriteUnchecked_U32(0, attr_address);
		return hleDelayResult(hleLogDebug(LOG_Mpeg, 0), "mpeg get atrac ignore", 100);
	}

	/* The audio can end earlier than the video does. */
	if (ring->packets_avail == 0)
	{
		au.pts = 0;
		au.dts = 0;
		au_write(&au, au_address);
		/* TODO: Does this really delay? */
		return hleDelayResult(hleLogDebug(LOG_Mpeg, SCE_MPEG_ERROR_NO_DATA), "mpeg get atrac", DECODE_ERROR_US);
	}

	/* As in sceMpegGetAvcAu. */
	if (s)
	{
		au.es_buffer = s->info.num;
		media_engine_set_audio_stream(ctx->engine, s->info.num);
	}
	au.pts = media_engine_audio_time(ctx->engine) + ctx->info.first_time;
	au.dts = au.pts;
	if (media_engine_audio_ended(ctx->engine))
	{
		au.dts = -1;
		result = SCE_MPEG_ERROR_NO_DATA;
		if (ctx->atrac_registered && !ctx->audio_ended)
		{
			WARN_LOG(LOG_Mpeg, "Audio end reach. pts: %i dts: %i", (int)au.pts, (int)media_engine_duration(ctx->engine));
			ctx->audio_ended = true;
		}
	}
	au_write(&au, au_address);
	/* 3rd birthday return 00000000 as attrAddr here and cause WriteMemoryOrRaiseException error */
	if (result == 0 && IsValid4AlignedAddress(attr_address))
		WriteUnchecked_U32(0, attr_address);
	/* TODO: Not clear on exactly when this delays. */
	return hleDelayResult(hleLogDebug(LOG_Mpeg, result), "mpeg get atrac", 100);
}

static int sceMpegQueryPcmEsSize(u32 mpeg, u32 es_size_address, u32 out_size_address)
{
	if (!IsValid4AlignedAddress(es_size_address) || !IsValid4AlignedAddress(out_size_address))
		return hleLogError(LOG_Mpeg, -1, "invalid addresses");
	if (!get_mpeg(mpeg))
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	WriteUnchecked_U32(PCM_ES_SIZE, es_size_address);
	WriteUnchecked_U32(PCM_ES_OUTPUT_SIZE, out_size_address);
	return hleLogError(LOG_Mpeg, 0, "UNIMPL");
}

static u32 sceMpegChangeGetAuMode(u32 mpeg, int stream_id, int mode)
{
	mpeg_t *ctx = get_mpeg(mpeg);
	stream_t *s;

	if (!ctx)
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_INVALID_VALUE, "bad mpeg handle");
	if (mode != AU_MODE_DECODE && mode != AU_MODE_SKIP)
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_INVALID_VALUE, "UNIMPL / bad mode");
	s = find_stream(ctx, stream_id);
	if (!s)
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_INVALID_VALUE, "UNIMPL / unknown streamID");
	DEBUG_LOG(LOG_Mpeg, "sceMpegChangeGetAuMode(%08x, %i, %i): changing type=%d", mpeg, stream_id, mode, s->info.type);
	s->ignored = mode == AU_MODE_SKIP;
	return hleNoLog(0);
}

static u32 sceMpegChangeGetAvcAuMode(u32 mpeg, u32 stream_address, int mode)
{
	if (!IsValidAddress(stream_address))
		return hleLogError(LOG_Mpeg, -1, "invalid addresses");
	if (!get_mpeg(mpeg))
		return hleLogWarning(LOG_Mpeg, -1, "UNIMPL + bad mpeg handle");
	ERROR_LOG_ONCE(mpegChangeAvcAu, LOG_Mpeg, "UNIMPL sceMpegChangeGetAvcAuMode(%08x, %08x, %i)", mpeg, stream_address, mode);
	return hleNoLog(0);
}

static u32 sceMpegGetPcmAu(u32 mpeg, int stream_id, u32 au_address, u32 attr_address)
{
	mpeg_t *ctx = get_mpeg(mpeg);

	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "UNIMPL / bad mpeg handle");
	/* Would have crashed before, TODO test behavior */
	if (!get_ring(ctx->ring))
		return hleLogWarning(LOG_Mpeg, -1, "invalid ringbuffer address");
	if (!IsValidAddress(stream_id))
		return hleLogWarning(LOG_Mpeg, SCE_MPEG_ERROR_INVALID_ADDR, "didn't get a fake stream, bad streamUid address");
	if (!find_stream(ctx, stream_id))
		return hleLogWarning(LOG_Mpeg, -1, "bad streamUid ");
	/* 1 << 7: the sampling rate (1 = 44.1kHz). 2: the number of channels (1 - MONO / 2 - STEREO). */
	if (IsValidAddress(attr_address))
		WriteUnchecked_U32(1 << 7 | 2, attr_address);
	ERROR_LOG_ONCE(mpegPcmAu, LOG_Mpeg, "UNIMPL sceMpegGetPcmAu(%08x, %i, %08x, %08x)", mpeg, stream_id, au_address, attr_address);
	return hleNoLog(0);
}

static int sceMpegRingbufferQueryPackNum(u32 size)
{
	DEBUG_LOG(LOG_Mpeg, "sceMpegRingbufferQueryPackNum(%i)", size);
	return hleNoLog(size / (PACKET_BYTES + 104));
}

static u32 sceMpegFlushAllStream(u32 mpeg)
{
	mpeg_t *ctx = get_mpeg(mpeg);
	ring_t *ring;

	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "UNIMPL + bad mpeg handle");
	ctx->analyzed = false;
	ring          = get_ring(ctx->ring);
	if (ring)
	{
		ring->packets_avail     = 0;
		ring->packets_read      = 0;
		ring->packets_write_pos = 0;
	}
	return hleLogInfo(LOG_Mpeg, 0, "UNIMPL");
}

static u32 sceMpegFlushStream(u32 mpeg, int stream_address)
{
	if (!IsValidAddress(stream_address))
		return hleLogError(LOG_Mpeg, -1, "UNIMPL / invalid addresses");
	if (!get_mpeg(mpeg))
		return hleLogWarning(LOG_Mpeg, -1, "UNIMPL / bad mpeg handle");
	return hleLogError(LOG_Mpeg, 0, "UNIMPL");
}

static u32 sceMpegAvcCopyYCbCr(u32 mpeg, u32 source, u32 dest)
{
	if (!IsValidAddress(source) || !IsValidAddress(dest))
		return hleLogError(LOG_Mpeg, -1, "UNIMPL / invalid address(es)");
	if (!get_mpeg(mpeg))
		return hleLogError(LOG_Mpeg, -1, "UNIMPL / bad mpeg handle");
	/* This is very common. */
	return hleLogDebug(LOG_Mpeg, 0, "UNIMPL");
}

static u32 sceMpegAtracDecode(u32 mpeg, u32 au_address, u32 buffer, int init)
{
	mpeg_t *ctx = get_mpeg(mpeg);
	mpeg_au_t au;
	ring_t *ring;

	(void)init;
	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	if (!IsValidAddress(buffer))
		return hleLogWarning(LOG_Mpeg, -1, "invalid addresses");

	au_read(&au, au_address);
	/* We kept track of the stream number here in sceMpegGetAtracAu(). */
	media_engine_set_audio_stream(ctx->engine, au.es_buffer);
	MemsetGuest(buffer, 0, ATRAC_ES_OUTPUT_SIZE);
	media_engine_audio(ctx->engine, buffer);
	au.pts = media_engine_audio_time(ctx->engine) + ctx->info.first_time;
	au_write(&au, au_address);

	ring = get_ring(ctx->ring);
	if (ring)
		ring->packets_avail = packets_used(ctx, ring);
	return hleDelayResult(hleLogDebug(LOG_Mpeg, 0), "mpeg atrac decode", ATRAC_DECODE_US);
}

/* YCbCr -> RGB color space conversion */
static u32 sceMpegAvcCsc(u32 mpeg, u32 source, u32 range, int frame_width, u32 dest)
{
	mpeg_t *ctx;
	int x, y, width, height;

	if (!IsValidAddress(source) || !IsValidRange(range, 16) || !IsValidAddress(dest))
		return hleLogError(LOG_Mpeg, -1, "invalid addresses");
	ctx = get_mpeg(mpeg);
	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	frame_width = frame_width_of(ctx, frame_width);

	x      = ReadUnchecked_U32(range);
	y      = ReadUnchecked_U32(range + 4);
	width  = ReadUnchecked_U32(range + 8);
	height = ReadUnchecked_U32(range + 12);
	if (x < 0 || y < 0 || width < 0 || height < 0)
	{
		WARN_LOG(LOG_Mpeg, "sceMpegAvcCsc(%08x, %08x, %08x, %i, %08x) returning ERROR_INVALID_VALUE",
			mpeg, source, range, frame_width, dest);
		return hleNoLog(SCE_KERNEL_ERROR_INVALID_VALUE);
	}
	media_engine_write_range(ctx->engine, dest, frame_width, ctx->pixel_mode, x, y, width, height);

	/* Do not use AVC_DECODE_US
	 * Will cause video 's screen dislocation in Bleach heat of soul 6
	 * https://github.com/hrydgard/ppsspp/issues/5535
	 * If do not use DelayResult,Wil cause flickering in Dengeki no Pilot: Tenkuu no Kizuna
	 * https://github.com/hrydgard/ppsspp/issues/7549 */
	return hleDelayResult(hleLogDebug(LOG_Mpeg, 0), "mpeg avc csc", AVC_CSC_US);
}

static u32 sceMpegRingbufferDestruct(u32 address)
{
	(void)address;
	/* Apparently, does nothing. */
	return hleLogDebug(LOG_Mpeg, 0);
}

static u32 sceMpegAvcInitYCbCr(u32 mpeg, int mode, int width, int height, u32 address)
{
	if (!IsValidAddress(address))
		return hleLogError(LOG_Mpeg, -1, "invalid addresses");
	if (!get_mpeg(mpeg))
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	WARN_LOG_ONCE(sceMpegAvcInitYCbCr, LOG_Mpeg, "UNIMPL sceMpegAvcInitYCbCr(%08x, %i, %i, %i, %08x)",
		mpeg, mode, width, height, address);
	return hleNoLog(0);
}

static int sceMpegAvcQueryYCbCrSize(u32 mpeg, u32 mode, u32 width, u32 height, u32 result)
{
	(void)mpeg;
	(void)mode;
	if ((width & 15) != 0 || (height & 15) != 0 || height > 272 || width > 480)
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_INVALID_VALUE, "sceMpegAvcQueryYCbCrSize: bad w/h %i x %i", width, height);
	if (IsValidAddress(result))
		WriteUnchecked_U32((width / 2) * (height / 2) * 6 + 128, result);
	return hleLogDebug(LOG_Mpeg, 0);
}

static u32 sceMpegQueryUserdataEsSize(u32 mpeg, u32 es_size_address, u32 out_size_address)
{
	if (!IsValidAddress(es_size_address) || !IsValidAddress(out_size_address))
		return hleLogError(LOG_Mpeg, -1, "invalid addresses");
	if (!get_mpeg(mpeg))
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	WriteUnchecked_U32(DATA_ES_SIZE, es_size_address);
	WriteUnchecked_U32(DATA_ES_OUTPUT_SIZE, out_size_address);
	return hleLogDebug(LOG_Mpeg, 0);
}

static u32 sceMpegAvcResourceGetAvcDecTopAddr(u32 mpeg)
{
	(void)mpeg;
	return hleLogDebug(LOG_Mpeg, avc_resource_flags & AVC_RESOURCE_FLAG ? AVC_RESOURCE_ADDRESS & 0xFFC00000 : 0);
}

static u32 sceMpegAvcResourceFinish(u32 mpeg)
{
	(void)mpeg;
	return hleLogInfo(LOG_Mpeg, 0, "UNIMPL");
}

static u32 sceMpegAvcResourceGetAvcEsBuf(u32 mpeg)
{
	(void)mpeg;
	return hleLogDebug(LOG_Mpeg, avc_resource_flags & AVC_RESOURCE_FLAG ? AVC_RESOURCE_ADDRESS + 8 : 0);
}

/* In a real implementation, this would use sceKernelCreateFpl and sceKernelAllocateFpl. */
static u32 sceMpegAvcResourceInit(u32 mpeg)
{
	if (mpeg != 1)
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_INVALID_VALUE);
	if ((avc_resource_flags & AVC_RESOURCE_FLAG) != 0)
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_ALREADY_INIT);
	avc_resource_flags |= AVC_RESOURCE_FLAG;
	return hleLogDebug(LOG_Mpeg, 0);
}

static u8 clamp_u8(int v)
{
	return (u8)(v > 0xFF ? 0xFF : v < 0 ? 0 : v);
}

/* see http://en.wikipedia.org/wiki/Yuv#Y.27UV444_to_RGB888_conversion for more information. */
static u8 luma_of(const u8 *rgb)
{
	return clamp_u8((int)(0.299f * rgb[0] + 0.587f * rgb[1] + 0.114f * rgb[2] + 0));
}

/* A square of four pixels has the chroma of its first. */
static void convert_to_yuv420(const u8 *pixels, u8 *luma, int width, int height)
{
	u8 *cb = luma + width * height;
	u8 *cr = cb + ((width * height) >> 2);
	int x, y;

	for (y = 0; y < height; y++)
		for (x = 0; x < width; x++)
			*luma++ = luma_of(pixels + ((size_t)y * width + x) * 4);
	for (y = 0; y < height >> 1; y++)
	{
		for (x = 0; x < width >> 1; x++)
		{
			const u8 *rgb = pixels + ((size_t)y * 2 * width + x * 2) * 4;

			*cb++ = clamp_u8((int)(-0.169f * rgb[0] - 0.331f * rgb[1] + 0.499f * rgb[2] + 128.0f));
			*cr++ = clamp_u8((int)(0.499f * rgb[0] - 0.418f * rgb[1] - 0.0813f * rgb[2] + 128.0f));
		}
	}
}

static int sceMpegAvcConvertToYuv420(u32 mpeg, u32 dest, u32 source, int unknown)
{
	mpeg_t *ctx;
	const u8 *pixels;
	int width, height;

	(void)source;
	(void)unknown;
	if (!IsValidAddress(dest))
		return hleLogError(LOG_Mpeg, SCE_MPEG_ERROR_INVALID_VALUE, "invalid addresses");
	ctx = get_mpeg(mpeg);
	if (!ctx)
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	pixels = media_engine_frame(ctx->engine, &width, &height);
	if (!pixels)
		return hleLogWarning(LOG_Mpeg, SCE_MPEG_ERROR_AVC_INVALID_VALUE, "m_buffer is zero");
	else
	{
		const int luma = width * height;
		u8 *planes     = GetPointerWriteRangeOrException(dest, luma + (luma >> 2) * 2);

		if (planes)
			convert_to_yuv420(pixels, planes, width, height);
	}
	return hleLogDebug(LOG_Mpeg, (width << 16) | height);
}

static int sceMpegGetUserdataAu(u32 mpeg, u32 stream_id, u32 au_address, u32 result)
{
	(void)stream_id;
	(void)au_address;
	if (!get_mpeg(mpeg))
		return hleLogWarning(LOG_Mpeg, -1, "bad mpeg handle");
	if (IsValidRange(result, 8))
	{
		/* TODO: Are these at all right?  Seen in Phantasy Star Portable 2. */
		WriteUnchecked_U32(0, result);
		WriteUnchecked_U32(0, result + 4);
	}
	/* We currently can't demux userdata so this seems like the best thing to return in the meantime..
	 * Then we probably shouldn't do the above writes? but it works... */
	return hleLogDebug(LOG_Mpeg, SCE_MPEG_ERROR_NO_DATA);
}

static u32 unimplemented(u32 mpeg)
{
	if (!get_mpeg(mpeg))
		return hleLogWarning(LOG_Mpeg, -1, "UNIMPL / bad mpeg handle");
	return hleLogError(LOG_Mpeg, 0, "UNIMPL");
}

static u32 sceMpegNextAvcRpAu(u32 mpeg, u32 stream_id)
{
	(void)stream_id;
	return unimplemented(mpeg);
}

static u32 sceMpegGetAvcNalAu(u32 mpeg)          { return unimplemented(mpeg); }
static u32 sceMpegAvcDecodeDetailIndex(u32 mpeg) { return unimplemented(mpeg); }
static u32 sceMpegAvcDecodeDetail2(u32 mpeg)     { return unimplemented(mpeg); }
static u32 sceMpegGetAvcEsAu(u32 mpeg)           { return unimplemented(mpeg); }
static u32 sceMpegAvcCscInfo(u32 mpeg)           { return unimplemented(mpeg); }
static u32 sceMpegAvcCscMode(u32 mpeg)           { return unimplemented(mpeg); }
static u32 sceMpegFlushAu(u32 mpeg)              { return unimplemented(mpeg); }

HLE_WRAP4(HLE_RET, sceMpegGetAtracAu, N, N, N, N)
HLE_WRAP4(HLE_RET, sceMpegGetAvcAu, N, N, N, N)
HLE_WRAP7(HLE_RET, sceMpegCreate, N, N, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceMpegQueryAtracEsSize, N, N, N)
HLE_WRAP0(HLE_RET, sceMpegQueryMemSize)
HLE_WRAP3(HLE_RET, sceMpegQueryStreamOffset, N, N, N)
HLE_WRAP2(HLE_RET, sceMpegQueryStreamSize, N, N)
HLE_WRAP3(HLE_RET, sceMpegRegistStream, N, N, N)
HLE_WRAP2(HLE_RET, sceMpegUnRegistStream, N, N)
HLE_WRAP1(HLE_RET, sceMpegFlushAllStream, N)
HLE_WRAP2(HLE_RET, sceMpegFlushStream, N, N)
HLE_WRAP1(HLE_RET, sceMpegMallocAvcEsBuf, N)
HLE_WRAP2(HLE_RET, sceMpegFreeAvcEsBuf, N, N)
HLE_WRAP3(HLE_RET, sceMpegInitAu, N, N, N)
HLE_WRAP0(HLE_RET, sceMpegInit)
HLE_WRAP1(HLE_RET, sceMpegDelete, N)
HLE_WRAP0(HLE_RET, sceMpegFinish)
HLE_WRAP4(HLE_RET, sceMpegAtracDecode, N, N, N, N)
HLE_WRAP5(HLE_RET, sceMpegAvcDecode, N, N, N, N, N)
HLE_WRAP4(HLE_RET, sceMpegAvcDecodeStop, N, N, N, N)
HLE_WRAP1(HLE_RET, sceMpegAvcDecodeFlush, N)
HLE_WRAP2(HLE_RET, sceMpegAvcDecodeDetail, N, N)
HLE_WRAP2(HLE_RET, sceMpegAvcDecodeMode, N, N)
HLE_WRAP6(HLE_RET, sceMpegRingbufferConstruct, N, N, N, N, N, N)
HLE_WRAP1(HLE_RET, sceMpegRingbufferDestruct, N)
HLE_WRAP3(HLE_RET, sceMpegRingbufferPut, N, N, N)
HLE_WRAP1(HLE_RET, sceMpegRingbufferAvailableSize, N)
HLE_WRAP1(HLE_RET, sceMpegRingbufferQueryMemSize, N)
HLE_WRAP1(HLE_RET, sceMpegRingbufferQueryPackNum, N)
HLE_WRAP5(HLE_RET, sceMpegAvcQueryYCbCrSize, N, N, N, N, N)
HLE_WRAP4(HLE_RET, sceMpegAvcDecodeYCbCr, N, N, N, N)
HLE_WRAP3(HLE_RET, sceMpegAvcDecodeStopYCbCr, N, N, N)
HLE_WRAP5(HLE_RET, sceMpegAvcInitYCbCr, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceMpegAvcCopyYCbCr, N, N, N)
HLE_WRAP5(HLE_RET, sceMpegAvcCsc, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceMpegChangeGetAuMode, N, N, N)
HLE_WRAP4(HLE_RET, sceMpegGetPcmAu, N, N, N, N)
HLE_WRAP3(HLE_RET, sceMpegQueryPcmEsSize, N, N, N)
HLE_WRAP3(HLE_RET, sceMpegQueryUserdataEsSize, N, N, N)
HLE_WRAP3(HLE_RET, sceMpegChangeGetAvcAuMode, N, N, N)
HLE_WRAP1(HLE_RET, sceMpegAvcResourceGetAvcDecTopAddr, N)
HLE_WRAP1(HLE_RET, sceMpegAvcResourceFinish, N)
HLE_WRAP1(HLE_RET, sceMpegAvcResourceGetAvcEsBuf, N)
HLE_WRAP1(HLE_RET, sceMpegAvcResourceInit, N)
HLE_WRAP4(HLE_RET, sceMpegAvcConvertToYuv420, N, N, N, N)
HLE_WRAP4(HLE_RET, sceMpegGetUserdataAu, N, N, N, N)
HLE_WRAP2(HLE_RET, sceMpegNextAvcRpAu, N, N)
HLE_WRAP1(HLE_RET, sceMpegGetAvcNalAu, N)
HLE_WRAP1(HLE_RET, sceMpegAvcDecodeDetailIndex, N)
HLE_WRAP1(HLE_RET, sceMpegAvcDecodeDetail2, N)
HLE_WRAP1(HLE_RET, sceMpegGetAvcEsAu, N)
HLE_WRAP1(HLE_RET, sceMpegAvcCscInfo, N)
HLE_WRAP1(HLE_RET, sceMpegAvcCscMode, N)
HLE_WRAP1(HLE_RET, sceMpegFlushAu, N)

static const HLEFunction sceMpeg[] =
{
	{ 0xE1CE83A7, Wrap_sceMpegGetAtracAu, "sceMpegGetAtracAu", 'i', "xxxx", 0, 0 },
	{ 0xFE246728, Wrap_sceMpegGetAvcAu, "sceMpegGetAvcAu", 'i', "xxxx", 0, 0 },
	{ 0xD8C5F121, Wrap_sceMpegCreate, "sceMpegCreate", 'x', "xxxxxxx", HLE_CLEAR_STACK_BYTES, 0xA8 },
	{ 0xF8DCB679, Wrap_sceMpegQueryAtracEsSize, "sceMpegQueryAtracEsSize", 'i', "xxx", 0, 0 },
	{ 0xC132E22F, Wrap_sceMpegQueryMemSize, "sceMpegQueryMemSize", 'x', "", HLE_CLEAR_STACK_BYTES, 0x18 },
	{ 0x21FF80E4, Wrap_sceMpegQueryStreamOffset, "sceMpegQueryStreamOffset", 'i', "xxx", HLE_CLEAR_STACK_BYTES, 0x18 },
	{ 0x611E9E11, Wrap_sceMpegQueryStreamSize, "sceMpegQueryStreamSize", 'x', "xx", HLE_CLEAR_STACK_BYTES, 0x8 },
	{ 0x42560F23, Wrap_sceMpegRegistStream, "sceMpegRegistStream", 'i', "xxx", HLE_CLEAR_STACK_BYTES, 0x48 },
	{ 0x591A4AA2, Wrap_sceMpegUnRegistStream, "sceMpegUnRegistStream", 'x', "xi", HLE_CLEAR_STACK_BYTES, 0x18 },
	{ 0x707B7629, Wrap_sceMpegFlushAllStream, "sceMpegFlushAllStream", 'x', "x", 0, 0 },
	{ 0x500F0429, Wrap_sceMpegFlushStream, "sceMpegFlushStream", 'x', "xi", 0, 0 },
	{ 0xA780CF7E, Wrap_sceMpegMallocAvcEsBuf, "sceMpegMallocAvcEsBuf", 'i', "x", 0, 0 },
	{ 0xCEB870B1, Wrap_sceMpegFreeAvcEsBuf, "sceMpegFreeAvcEsBuf", 'i', "xi", 0, 0 },
	{ 0x167AFD9E, Wrap_sceMpegInitAu, "sceMpegInitAu", 'i', "xxx", 0, 0 },
	{ 0x682A619B, Wrap_sceMpegInit, "sceMpegInit", 'x', "", HLE_CLEAR_STACK_BYTES, 0x48 },
	{ 0x606A4649, Wrap_sceMpegDelete, "sceMpegDelete", 'i', "x", HLE_CLEAR_STACK_BYTES, 0x18 },
	{ 0x874624D6, Wrap_sceMpegFinish, "sceMpegFinish", 'x', "", HLE_CLEAR_STACK_BYTES, 0x18 },
	{ 0x800C44DF, Wrap_sceMpegAtracDecode, "sceMpegAtracDecode", 'x', "xxxi", 0, 0 },
	{ 0x0E3C2E9D, Wrap_sceMpegAvcDecode, "sceMpegAvcDecode", 'x', "xxxxx", 0, 0 },
	{ 0x740FCCD1, Wrap_sceMpegAvcDecodeStop, "sceMpegAvcDecodeStop", 'x', "xxxx", 0, 0 },
	{ 0x4571CC64, Wrap_sceMpegAvcDecodeFlush, "sceMpegAvcDecodeFlush", 'x', "x", 0, 0 },
	{ 0x0F6C18D7, Wrap_sceMpegAvcDecodeDetail, "sceMpegAvcDecodeDetail", 'i', "xx", 0, 0 },
	{ 0xA11C7026, Wrap_sceMpegAvcDecodeMode, "sceMpegAvcDecodeMode", 'i', "xx", 0, 0 },
	{ 0x37295ED8, Wrap_sceMpegRingbufferConstruct, "sceMpegRingbufferConstruct", 'x', "xxxxxx", 0, 0 },
	{ 0x13407F13, Wrap_sceMpegRingbufferDestruct, "sceMpegRingbufferDestruct", 'x', "x", 0, 0 },
	{ 0xB240A59E, Wrap_sceMpegRingbufferPut, "sceMpegRingbufferPut", 'x', "xxx", 0, 0 },
	{ 0xB5F6DC87, Wrap_sceMpegRingbufferAvailableSize, "sceMpegRingbufferAvailableSize", 'i', "x", 0, 0 },
	{ 0xD7A29F46, Wrap_sceMpegRingbufferQueryMemSize, "sceMpegRingbufferQueryMemSize", 'x', "i", 0, 0 },
	{ 0x769BEBB6, Wrap_sceMpegRingbufferQueryPackNum, "sceMpegRingbufferQueryPackNum", 'i', "x", 0, 0 },
	{ 0x211A057C, Wrap_sceMpegAvcQueryYCbCrSize, "sceMpegAvcQueryYCbCrSize", 'i', "xxxxx", 0, 0 },
	{ 0xF0EB1125, Wrap_sceMpegAvcDecodeYCbCr, "sceMpegAvcDecodeYCbCr", 'i', "xxxx", 0, 0 },
	{ 0xF2930C9C, Wrap_sceMpegAvcDecodeStopYCbCr, "sceMpegAvcDecodeStopYCbCr", 'x', "xxx", 0, 0 },
	{ 0x67179B1B, Wrap_sceMpegAvcInitYCbCr, "sceMpegAvcInitYCbCr", 'x', "xiiix", 0, 0 },
	{ 0x0558B075, Wrap_sceMpegAvcCopyYCbCr, "sceMpegAvcCopyYCbCr", 'x', "xxx", 0, 0 },
	{ 0x31BD0272, Wrap_sceMpegAvcCsc, "sceMpegAvcCsc", 'x', "xxxix", 0, 0 },
	{ 0x9DCFB7EA, Wrap_sceMpegChangeGetAuMode, "sceMpegChangeGetAuMode", 'x', "xii", 0, 0 },
	{ 0x8C1E027D, Wrap_sceMpegGetPcmAu, "sceMpegGetPcmAu", 'x', "xixx", 0, 0 },
	{ 0xC02CF6B5, Wrap_sceMpegQueryPcmEsSize, "sceMpegQueryPcmEsSize", 'i', "xxx", 0, 0 },
	{ 0xC45C99CC, Wrap_sceMpegQueryUserdataEsSize, "sceMpegQueryUserdataEsSize", 'x', "xxx", 0, 0 },
	{ 0x234586AE, Wrap_sceMpegChangeGetAvcAuMode, "sceMpegChangeGetAvcAuMode", 'x', "xxi", 0, 0 },
	{ 0x63B9536A, Wrap_sceMpegAvcResourceGetAvcDecTopAddr, "sceMpegAvcResourceGetAvcDecTopAddr", 'x', "x", 0, 0 },
	{ 0x8160A2FE, Wrap_sceMpegAvcResourceFinish, "sceMpegAvcResourceFinish", 'x', "x", 0, 0 },
	{ 0xAF26BB01, Wrap_sceMpegAvcResourceGetAvcEsBuf, "sceMpegAvcResourceGetAvcEsBuf", 'x', "x", 0, 0 },
	{ 0xFCBDB5AD, Wrap_sceMpegAvcResourceInit, "sceMpegAvcResourceInit", 'x', "x", 0, 0 },
	{ 0xF5E7EA31, Wrap_sceMpegAvcConvertToYuv420, "sceMpegAvcConvertToYuv420", 'x', "xxxi", 0, 0 },
	{ 0x01977054, Wrap_sceMpegGetUserdataAu, "sceMpegGetUserdataAu", 'i', "xxxx", 0, 0 },
	{ 0x3C37A7A6, Wrap_sceMpegNextAvcRpAu, "sceMpegNextAvcRpAu", 'x', "xx", 0, 0 },
	{ 0x11F95CF1, Wrap_sceMpegGetAvcNalAu, "sceMpegGetAvcNalAu", 'x', "x", 0, 0 },
	{ 0xAB0E9556, Wrap_sceMpegAvcDecodeDetailIndex, "sceMpegAvcDecodeDetailIndex", 'x', "x", 0, 0 },
	{ 0xCF3547A2, Wrap_sceMpegAvcDecodeDetail2, "sceMpegAvcDecodeDetail2", 'x', "x", 0, 0 },
	{ 0x921FCCCF, Wrap_sceMpegGetAvcEsAu, "sceMpegGetAvcEsAu", 'x', "x", 0, 0 },
	{ 0xE95838F6, Wrap_sceMpegAvcCscInfo, "sceMpegAvcCscInfo", 'x', "x", 0, 0 },
	{ 0xD1CE4950, Wrap_sceMpegAvcCscMode, "sceMpegAvcCscMode", 'x', "x", 0, 0 },
	{ 0xDBB60658, Wrap_sceMpegFlushAu, "sceMpegFlushAu", 'x', "x", 0, 0 },
	{ 0xD4DD6E75, NULL, "sceMpeg_D4DD6E75", '?', "", 0, 0 },
	{ 0x11CAB459, NULL, "sceMpeg_11CAB459", '?', "", 0, 0 },
	{ 0xC345DED2, NULL, "sceMpeg_C345DED2", '?', "", 0, 0 },
	{ 0xB27711A8, NULL, "sceMpeg_B27711A8", '?', "", 0, 0 },
	{ 0x988E9E12, NULL, "sceMpeg_988E9E12", '?', "", 0, 0 }
};

void Register_sceMpeg(void)
{
	RegisterHLEModule("sceMpeg", ARRAY_SIZE(sceMpeg), sceMpeg);
}
