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

/* NOTE: See note in header file. scePsmf/scePsmf are now unmaintained legacy. */

#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Core/CoreTimingC.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLEHelperThread.h"
#include "Core/HLE/sceMpeg.h"
#include "Core/HLE/scePsmf.h"
#include "Core/HW/MediaEngine.h"
#include "GPU/GPUC.h"

/* "Go Sudoku" is a good way to test this code... */
enum
{
	AVC_STREAM   = 0,
	ATRAC_STREAM = 1,
	PCM_STREAM   = 2,
	DATA_STREAM  = 3,
	AUDIO_STREAM = 15
};

enum
{
	PLAYER_VERSION_FULL  = 0,
	PLAYER_VERSION_BASIC = 1,
	PLAYER_VERSION_NET   = 2
};

enum
{
	CONFIG_MODE_LOOP       = 0,
	CONFIG_MODE_PIXEL_TYPE = 1
};

enum
{
	CONFIG_LOOP    = 0,
	CONFIG_NO_LOOP = 1
};

enum
{
	STATUS_NONE             = 0x0,
	STATUS_INIT             = 0x1,
	STATUS_STANDBY          = 0x2,
	STATUS_PLAYING          = 0x4,
	STATUS_ERROR            = 0x100,
	STATUS_PLAYING_FINISHED = 0x200
};

enum
{
	MODE_PLAY       = 0,
	MODE_SLOWMOTION = 1,
	MODE_STEPFRAME  = 2,
	MODE_PAUSE      = 3,
	MODE_FORWARD    = 4,
	MODE_REWIND     = 5
};

#define WARMUP_FRAMES       3
#define VIDEO_FRAME_TIME    3003
#define AUDIO_SAMPLES_BYTES (2048 * 4)
#define PACKET_BYTES        2048
#define TEMP_BYTES          0x10000
#define RING_BYTES          (PACKET_BYTES * 500)
#define EP_ENTRY_BYTES      (1 + 1 + 4 + 4)

/* The game's structures */
typedef struct
{
	u32 version;
	u32 header_size;
	u32 header_offset;
	u32 stream_size;
	u32 stream_offset;
	u32 stream_num;
	u32 unk1;
	u32 unk2;
} psmf_struct_t;

typedef struct
{
	u32 buffer;
	u32 buffer_size;
	s32 thread_priority;
} player_create_t;

typedef struct
{
	s32 video_codec;
	s32 video_stream;
	s32 audio_codec;
	s32 audio_stream;
	s32 play_mode;
	s32 play_speed;
} player_data_t;

typedef struct
{
	u32 last_frame_time;
	s32 video_streams;
	s32 audio_streams;
	s32 pcm_streams;
	s32 player_version;
} player_info_t;

typedef struct
{
	s32 frame_width;
	u32 buffer;
	u32 pts;
} video_data_t;

typedef struct
{
	s32 pts;
	s32 offset;
	s32 index;
	s32 pic_offset;
} ep_entry_t;

/* What a stream's fields are if it doesn't have them, or in old states. */
#define STREAM_INVALID  -1
#define STREAM_USE_PSMF -2

typedef struct
{
	int number;
	int type;
	int channel;
	int width;
	int height;
	int channels;
	int frequency;
} psmf_stream_t;

/* This does NOT match the raw structure. Due to endianness etc,
 * we read it manually.
 * TODO: Change to work directly with the data in RAM instead of this
 * JPSCP-esque class. */
typedef struct
{
	u32 magic;
	u32 version;
	u32 stream_offset;
	u32 stream_size;
	u32 header_offset;         /* the address of the header: what it is known by */
	u32 data_total_size;       /* 0x50 */
	u32 start_time;
	u32 end_time;
	u32 next_block_size;
	u32 next_inner_block_size;
	int num_streams;
	int current;
	int current_type;
	int current_channel;
	/* parameters gotten from streams
	 * I guess this is the seek information? */
	u32 ep_offset;
	u32 ep_count;
	/* These shouldn't be here, just here for convenience with old states. */
	int width;
	int height;
	int channels;
	int frequency;
	ep_entry_t *ep;
	int ep_size;               /* how many are there */
	psmf_stream_t *streams;    /* by number */
	int stream_count;
} psmf_t;

typedef struct
{
	u32 address;               /* what it is known by */
	int file;
	u32 file_offset;
	int read_size;
	int stream_size;
	u8 temp[TEMP_BYTES];

	int video_codec;
	int video_stream;
	int audio_codec;
	int audio_stream;
	int play_mode;
	int play_speed;
	u64 duration;

	int buffer;
	int buffer_size;
	int thread_priority;
	int video_streams;
	int audio_streams;
	int version;
	int video_step;
	int warm_up;
	s64 seek_to;
	int width;
	int height;

	mpeg_au_t atrac_au;
	mpeg_au_t avc_au;
	int status;

	media_engine_t *engine;
	helper_thread_t finish_thread;
} player_t;

static int pixel_mode  = GE_CMODE_32BIT_ABGR8888;
static int loop_status = CONFIG_NO_LOOP;
static int lib_version;
static u32 lib_crc;
static int event_status_change = -1;

/* By header_offset, which is the order states have them in. */
static psmf_t **psmfs;
static int psmf_count;
static int psmf_capacity;
/* A game can have but one. */
static player_t *the_player;

/* --- movies --- */

static void psmf_free(psmf_t *psmf)
{
	if (!psmf)
		return;
	pool_free(psmf->ep);
	pool_free(psmf->streams);
	pool_free(psmf);
}

/* data is the whole header, of which size bytes can be read. */
static bool read_video_stream(psmf_t *psmf, psmf_stream_t *stream, const u8 *entry, const u8 *data, u32 size)
{
	u32 fits, i;

	/* two unknowns here */
	psmf->ep_offset = psmf_u32(entry + 4);
	psmf->ep_count  = psmf_u32(entry + 8);
	stream->width   = entry[12] * 16;
	stream->height  = entry[13] * 16;

	fits = psmf->ep_offset < size ? (size - psmf->ep_offset) / EP_ENTRY_BYTES : 0;
	if (psmf->ep_count > fits)
	{
		if (psmf->header_offset != 0)
			ERROR_LOG(LOG_ME, "Invalid PSMF EP map entry count: %d", (int)psmf->ep_count);
		psmf->ep_count = fits;
	}
	pool_free(psmf->ep);
	psmf->ep      = (ep_entry_t *)pool_alloc((psmf->ep_count ? psmf->ep_count : 1) * sizeof(ep_entry_t));
	psmf->ep_size = 0;
	if (!psmf->ep)
		return false;
	data += psmf->ep_offset;
	for (i = 0; i < psmf->ep_count; i++, data += EP_ENTRY_BYTES)
	{
		psmf->ep[i].index      = data[0];
		psmf->ep[i].pic_offset = data[1];
		psmf->ep[i].pts        = (s32)psmf_u32(data + 2);
		psmf->ep[i].offset     = (s32)psmf_u32(data + 6);
	}
	psmf->ep_size = (int)psmf->ep_count;
	INFO_LOG(LOG_ME, "PSMF MPEG data found: id=%02x, privid=%02x, epmoff=%08x, epmnum=%08x, width=%i, height=%i",
		entry[0], entry[1], psmf->ep_offset, psmf->ep_count, psmf->width, psmf->height);
	return true;
}

/* The movie whose header is at data, or NULL. address is where the game has it, or 0. */
static psmf_t *psmf_new(const u8 *data, u32 size, u32 address)
{
	psmf_t *psmf;
	int fits, i;

	if (size < PSMF_STREAMS_OFFSET)
		return NULL;
	psmf = (psmf_t *)pool_alloc(sizeof(*psmf));
	if (!psmf)
		return NULL;
	psmf->header_offset = address;
	memcpy(&psmf->magic, data, 4);
	memcpy(&psmf->version, data + PSMF_STREAM_VERSION_OFFSET, 4);
	psmf->stream_offset         = psmf_u32(data + PSMF_STREAM_OFFSET_OFFSET);
	psmf->stream_size           = psmf_u32(data + PSMF_STREAM_SIZE_OFFSET);
	psmf->data_total_size       = psmf_u32(data + 0x50);
	psmf->start_time            = (u32)psmf_time_stamp(data + PSMF_FIRST_TIMESTAMP_OFFSET);
	psmf->end_time              = (u32)psmf_time_stamp(data + PSMF_LAST_TIMESTAMP_OFFSET);
	psmf->next_block_size       = psmf_u32(data + 0x6A);
	psmf->next_inner_block_size = psmf_u32(data + 0x7C);
	psmf->num_streams           = data[PSMF_STREAM_COUNT_OFFSET] << 8 | data[PSMF_STREAM_COUNT_OFFSET + 1];
	/* Default to the first stream. */
	psmf->current               = 0;
	psmf->current_type          = -1;
	psmf->current_channel       = -1;

	fits = (int)((size - PSMF_STREAMS_OFFSET) / 16);
	if (psmf->num_streams > fits)
	{
		ERROR_LOG(LOG_ME, "Invalid PSMF stream count: %d", psmf->num_streams);
		psmf->num_streams = fits;
	}
	psmf->streams = (psmf_stream_t *)pool_alloc((size_t)(psmf->num_streams + 1) * sizeof(psmf_stream_t));
	if (!psmf->streams)
	{
		psmf_free(psmf);
		return NULL;
	}
	for (i = 0; i < psmf->num_streams; i++)
	{
		const u8 *entry       = data + PSMF_STREAMS_OFFSET + i * 16;
		psmf_stream_t *stream = &psmf->streams[psmf->stream_count];

		stream->number    = psmf->stream_count;
		stream->width     = STREAM_INVALID;
		stream->height    = STREAM_INVALID;
		stream->channels  = STREAM_INVALID;
		stream->frequency = STREAM_INVALID;
		if ((entry[0] & PSMF_VIDEO_STREAM_ID) == PSMF_VIDEO_STREAM_ID)
		{
			stream->type    = AVC_STREAM;
			stream->channel = entry[0] & 0x0F;
			if (!read_video_stream(psmf, stream, entry, data, size))
			{
				psmf_free(psmf);
				return NULL;
			}
		}
		else if ((entry[0] & PSMF_AUDIO_STREAM_ID) == PSMF_AUDIO_STREAM_ID)
		{
			stream->type    = ATRAC_STREAM;
			stream->channel = entry[1] & 0x0F;
			if ((entry[1] & 0xF0) != 0)
			{
				WARN_LOG(LOG_ME, "Unknown private stream type, assuming PCM: %02x", entry[1]);
				stream->type = PCM_STREAM;
			}
			/* two unknowns here
			 * Note: "frequency" is usually 2.  But that's what scePsmfGetAudioInfo() writes too. */
			stream->channels  = entry[14];
			stream->frequency = entry[15];
			INFO_LOG(LOG_ME, "PSMF private audio found: id=%02x, privid=%02x, channels=%i, freq=%i",
				entry[0], entry[1], psmf->channels, psmf->frequency);
		}
		else
			continue;
		psmf->stream_count++;
	}
	return psmf;
}

static psmf_stream_t *current_stream(psmf_t *psmf)
{
	int i;

	for (i = 0; psmf->current >= 0 && i < psmf->stream_count; i++)
		if (psmf->streams[i].number == psmf->current)
			return &psmf->streams[i];
	return NULL;
}

static bool stream_is(const psmf_stream_t *stream, int type)
{
	return stream->type == type || (type == AUDIO_STREAM && (stream->type == ATRAC_STREAM || stream->type == PCM_STREAM));
}

/* One of the functions can set this to invalid without invalidating the cached values: keep_type. */
static bool select_stream(psmf_t *psmf, u32 address, int number, bool keep_type)
{
	psmf_struct_t *data = GUEST_PTR(psmf_struct_t, address);
	const psmf_stream_t *stream;

	psmf->current = number;
	if (data)
		data->stream_num = number;
	stream = current_stream(psmf);
	if (!stream)
	{
		if (!keep_type)
			psmf->current_type = psmf->current_channel = -1;
		return false;
	}
	/* This information seems to only be for the scePsmf lookups. */
	psmf->current_type    = stream->type;
	psmf->current_channel = stream->channel;
	return true;
}

static int find_ep(const psmf_t *psmf, int pts)
{
	int best     = -1;
	int best_pts = 0;
	int i;

	for (i = 0; i < psmf->ep_size; i++)
	{
		const int match = psmf->ep[i].pts;

		/* Exact match, take it. */
		if (match == pts)
			return i;
		/* TODO: Does it actually do fuzzy matching? */
		if (match < pts && match >= best_pts)
		{
			best     = i;
			best_pts = match;
		}
	}
	return best;
}

static int psmf_index(u32 header_offset)
{
	int i;

	for (i = 0; i < psmf_count; i++)
		if (psmfs[i]->header_offset == header_offset)
			return i;
	return -1;
}

/* Under a number that is its header_offset but in broken states. Instead of one there was. */
static bool psmf_add(psmf_t *psmf)
{
	const int index = psmf_index(psmf->header_offset);
	int at          = psmf_count;

	if (index >= 0)
	{
		psmf_free(psmfs[index]);
		psmfs[index] = psmf;
		return true;
	}
	if (psmf_count == psmf_capacity)
	{
		const int capacity = psmf_capacity ? psmf_capacity * 2 : 4;
		psmf_t **grown     = (psmf_t **)pool_resize(psmfs, capacity * sizeof(*grown));

		if (!grown)
			return false;
		psmfs         = grown;
		psmf_capacity = capacity;
	}
	for (; at > 0 && psmfs[at - 1]->header_offset > psmf->header_offset; at--)
		psmfs[at] = psmfs[at - 1];
	psmfs[at] = psmf;
	psmf_count++;
	return true;
}

static void clear_psmfs(void)
{
	while (psmf_count > 0)
		psmf_free(psmfs[--psmf_count]);
	pool_free(psmfs);
	psmfs         = NULL;
	psmf_capacity = 0;
}

static psmf_t *get_psmf(u32 address)
{
	const psmf_struct_t *data = GUEST_PTR(const psmf_struct_t, address);
	const int index           = data ? psmf_index(data->header_offset) : -1;

	if (index < 0)
		return NULL;
	/* TODO: Migrate to only using PSP RAM.
	 * Each instance can have its own selected stream.  This is important. */
	psmfs[index]->current = (int)data->stream_num;
	return psmfs[index];
}

/* --- the player --- */

static void player_free(player_t *player)
{
	if (!player)
		return;
	helper_thread_destroy(&player->finish_thread);
	media_engine_free(player->engine);
	if (player->file > 0)
		pspfs_close(player->file);
	pool_free(player);
}

static player_t *player_new(u32 address)
{
	player_t *player = (player_t *)pool_alloc(sizeof(*player));

	if (!player)
		return NULL;
	player->engine = media_engine_new();
	if (!player->engine)
	{
		pool_free(player);
		return NULL;
	}
	player->address      = address;
	player->video_codec  = -1;
	player->video_stream = -1;
	player->audio_codec  = -1;
	player->audio_stream = -1;
	player->play_speed   = 1;
	player->status       = STATUS_INIT;
	player->width        = 480;
	player->height       = 272;
	player->atrac_au.pts = player->atrac_au.dts = -1;
	player->avc_au.pts   = player->avc_au.dts = -1;
	return player;
}

static player_t *get_player(u32 address)
{
	return the_player && IsValidAddress(address) && ReadUnchecked_U32(address) == the_player->address ? the_player : NULL;
}

/* The pts are ignored - the end is when we're out of data. */
static bool player_ended(const player_t *player)
{
	return media_engine_video_ended(player->engine)
		&& (media_engine_audio_ended(player->engine) || media_engine_audio_time(player->engine) < 0);
}

static void change_status(u64 userdata, int cycles_late)
{
	player_t *player = get_player((u32)(userdata >> 32));

	(void)cycles_late;
	if (player)
		player->status = (int)(userdata & 0xFFFFFFFF);
}

static void delay_status(u32 address, u32 status, int us)
{
	coretiming_schedule(US_TO_CYCLES(us), event_status_change, (u64)address << 32 | status);
}

/* --- save states --- */

static void stream_state(PointerWrap *p, psmf_stream_t *stream)
{
	const int version = state_section(p, "PsmfStream", 1, 2);

	if (!version)
		return;
	STATE_DO(p, stream->type);
	STATE_DO(p, stream->channel);
	if (version >= 2)
	{
		STATE_DO(p, stream->width);
		STATE_DO(p, stream->height);
		STATE_DO(p, stream->channels);
		STATE_DO(p, stream->frequency);
	}
	state_section_end(p, "PsmfStream");
}

static void psmf_state(PointerWrap *p, psmf_t *psmf)
{
	const int version = state_section(p, "Psmf", 1, 3);
	int legacy        = 0;
	int count, i;

	if (!version)
		return;
	STATE_DO(p, psmf->magic);
	STATE_DO(p, psmf->version);
	STATE_DO(p, psmf->stream_offset);
	STATE_DO(p, psmf->stream_size);
	STATE_DO(p, psmf->header_offset);
	STATE_DO(p, psmf->data_total_size);
	STATE_DO(p, psmf->start_time);
	STATE_DO(p, psmf->end_time);
	STATE_DO(p, psmf->next_block_size);
	STATE_DO(p, psmf->next_inner_block_size);
	STATE_DO(p, psmf->num_streams);
	STATE_DO(p, psmf->current);
	STATE_DO(p, legacy);
	STATE_DO(p, legacy);
	STATE_DO(p, psmf->ep_offset);
	STATE_DO(p, psmf->ep_count);
	STATE_DO(p, psmf->width);
	STATE_DO(p, psmf->height);
	STATE_DO(p, psmf->channels);
	STATE_DO(p, psmf->frequency);

	if (version >= 2)
	{
		count = state_count(p, psmf->ep_size, sizeof(ep_entry_t));
		if (state_loading(p))
		{
			psmf->ep      = (ep_entry_t *)pool_alloc((count + 1) * sizeof(ep_entry_t));
			psmf->ep_size = psmf->ep ? count : 0;
			if (!psmf->ep)
				state_fail(p);
		}
		if (psmf->ep_size)
			state_do(p, psmf->ep, count * sizeof(ep_entry_t));
	}

	count = state_count(p, psmf->stream_count, 5);
	if (state_loading(p))
	{
		psmf->streams      = (psmf_stream_t *)pool_alloc((size_t)(count + 1) * sizeof(psmf_stream_t));
		psmf->stream_count = psmf->streams ? count : 0;
		if (!psmf->streams)
			state_fail(p);
		for (i = 0; i < psmf->stream_count; i++)
			psmf->streams[i].width = psmf->streams[i].height = psmf->streams[i].channels
				= psmf->streams[i].frequency = STREAM_USE_PSMF;
	}
	for (i = 0; i < psmf->stream_count; i++)
	{
		STATE_DO(p, psmf->streams[i].number);
		stream_state(p, &psmf->streams[i]);
	}
	if (version >= 3)
	{
		STATE_DO(p, psmf->current_type);
		STATE_DO(p, psmf->current_channel);
	}
	else
	{
		const psmf_stream_t *stream = current_stream(psmf);

		psmf->current_type    = stream ? stream->type : -1;
		psmf->current_channel = stream ? stream->channel : -1;
	}
	state_section_end(p, "Psmf");
}

void __PsmfDoState(PointerWrap *p)
{
	int count, i;

	if (!state_section(p, "scePsmf", 1, 1))
		return;
	count = state_count(p, psmf_count, 5);
	if (state_loading(p))
		clear_psmfs();
	for (i = 0; i < count && !state_failed(p); i++)
	{
		u32 key = 0;
		psmf_t *psmf;

		if (!state_loading(p))
		{
			STATE_DO(p, psmfs[i]->header_offset);
			psmf_state(p, psmfs[i]);
			continue;
		}
		STATE_DO(p, key);
		psmf = (psmf_t *)pool_alloc(sizeof(*psmf));
		if (!psmf)
		{
			state_fail(p);
			break;
		}
		psmf_state(p, psmf);
		if (!psmf_add(psmf))
		{
			psmf_free(psmf);
			state_fail(p);
		}
	}
	state_section_end(p, "scePsmf");
}

static void player_state(PointerWrap *p, player_t *player)
{
	const int version = state_section(p, "PsmfPlayer", 1, 8);
	int max_ahead     = 0;

	if (!version)
		return;
	STATE_DO(p, player->video_codec);
	STATE_DO(p, player->video_stream);
	STATE_DO(p, player->audio_codec);
	STATE_DO(p, player->audio_stream);
	STATE_DO(p, player->play_mode);
	STATE_DO(p, player->play_speed);
	STATE_DO(p, player->buffer);
	STATE_DO(p, player->buffer_size);
	STATE_DO(p, player->thread_priority);
	STATE_DO(p, max_ahead);
	if (version >= 4)
		STATE_DO(p, player->duration);
	else
	{
		long duration = 0;

		STATE_DO(p, duration);
		player->duration = duration;
	}
	if (version >= 2)
	{
		STATE_DO(p, player->video_streams);
		STATE_DO(p, player->audio_streams);
		STATE_DO(p, player->version);
	}
	else
	{
		player->video_streams = 1;
		player->audio_streams = 1;
		player->version       = PLAYER_VERSION_FULL;
	}
	if (version >= 3)
		STATE_DO(p, player->video_step);
	if (version >= 4)
		STATE_DO(p, player->warm_up);
	else
		player->warm_up = 10000;
	if (version >= 5)
		STATE_DO(p, player->seek_to);
	media_engine_state(p, player->engine);
	STATE_DO(p, player->file);
	STATE_DO(p, player->file_offset);
	STATE_DO(p, player->read_size);
	STATE_DO(p, player->stream_size);
	STATE_DO(p, player->status);
	if (version >= 4)
		STATE_DO(p, player->atrac_au);
	STATE_DO(p, player->avc_au);
	if (version >= 7)
	{
		bool has_thread = player->finish_thread.entry != 0;

		STATE_DO(p, has_thread);
		if (has_thread)
			helper_thread_do_state(p, &player->finish_thread);
	}
	else if (version == 6)
		helper_thread_do_state(p, &player->finish_thread);
	if (version >= 8)
	{
		STATE_DO(p, player->width);
		STATE_DO(p, player->height);
	}
	state_section_end(p, "PsmfPlayer");
}

/* The kernel's side of its thread, and its file, belong to the state that was loaded, not to it. */
static void forget_player(void)
{
	if (!the_player)
		return;
	helper_thread_forget(&the_player->finish_thread);
	the_player->file = 0;
	player_free(the_player);
	the_player = NULL;
}

void __PsmfPlayerDoState(PointerWrap *p)
{
	const int version = state_section(p, "scePsmfPlayer", 1, 4);
	int count, i;

	if (!version)
		return;
	count = state_count(p, the_player != NULL, 5);
	if (state_loading(p))
		forget_player();
	for (i = 0; i < count && !state_failed(p); i++)
	{
		if (state_loading(p))
		{
			u32 address = 0;

			STATE_DO(p, address);
			forget_player();
			the_player = player_new(address);
			if (!the_player)
			{
				state_fail(p);
				break;
			}
		}
		else
			STATE_DO(p, the_player->address);
		player_state(p, the_player);
	}
	STATE_DO(p, pixel_mode);
	STATE_DO(p, loop_status);
	if (version >= 3)
		STATE_DO(p, event_status_change);
	else
		event_status_change = -1;
	event_status_change = coretiming_restore(event_status_change, "PsmfPlayerStatusChangeEvent", change_status);
	if (version >= 4)
		STATE_DO(p, lib_crc);
	else
		lib_crc = 0;
	/* Assume the latest, which is what we were emulating before. */
	if (version >= 2)
		STATE_DO(p, lib_version);
	else
		lib_version = 0x06060010;
	state_section_end(p, "scePsmfPlayer");
}

void __PsmfInit(void)
{
	pixel_mode          = GE_CMODE_32BIT_ABGR8888;
	loop_status         = CONFIG_NO_LOOP;
	lib_version         = 0;
	event_status_change = coretiming_register("PsmfPlayerStatusChange", change_status);
}

void __PsmfPlayerLoadModule(int version, u32 crc)
{
	lib_version = version;
	lib_crc     = crc;
}

void __PsmfShutdown(void)
{
	clear_psmfs();
	if (the_player)
	{
		/* Don't bother freeing, may already be freed. */
		helper_thread_forget(&the_player->finish_thread);
		player_free(the_player);
	}
	the_player = NULL;
}

/* --- scePsmf --- */

static u32 scePsmfSetPsmf(u32 address, u32 data_address)
{
	psmf_struct_t *data;
	psmf_t *psmf;
	u32 size;

	data = GUEST_PTR(psmf_struct_t, address);
	size = IsValidAddress(data_address) ? ClampValidSizeAt(data_address, 0x7FFFFFFF) : 0;
	/* Crashes on a PSP. */
	if (!data || size < PSMF_STREAMS_OFFSET)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ADDRESS, "bad address");

	psmf = psmf_new(GetPointerUnchecked(data_address), size, data_address);
	if (!psmf)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ADDRESS, "no memory");
	if (psmf->magic != PSMF_MAGIC)
	{
		psmf_free(psmf);
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_INVALID_PSMF, "invalid psmf data");
	}
	/* Note: devkit 00000000 supports only '0012'(0F), '0013'(1F), and '0014'(2F).  03000310+ supports '0015'(3F.) */
	if (psmf->version == 0)
	{
		psmf_free(psmf);
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_BAD_VERSION, "invalid psmf version");
	}
	if (psmf->stream_offset == 0)
	{
		psmf_free(psmf);
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_INVALID_VALUE, "invalid psmf version");
	}

	/* Note: this structure changes between versions.
	 * TODO: These values are not right, but games probably don't read them. */
	memset(data, 0, sizeof(*data));
	data->version       = psmf->version;
	data->header_size   = 0x800;
	data->stream_size   = psmf->stream_size;
	/* This should be and needs to be the current stream. */
	data->stream_num    = psmf->current;
	/* Because the Psmf struct is sometimes copied, we use a value inside as an id. */
	data->header_offset = psmf->header_offset;
	if (!psmf_add(psmf))
	{
		psmf_free(psmf);
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ADDRESS, "no memory");
	}
	return hleLogDebug(LOG_ME, 0);
}

static u32 scePsmfGetNumberOfStreams(u32 address)
{
	const psmf_t *psmf = get_psmf(address);

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_INITIALIZED, "invalid psmf");
	return hleLogDebug(LOG_ME, psmf->num_streams);
}

static u32 scePsmfGetNumberOfSpecificStreams(u32 address, int type)
{
	const psmf_t *psmf = get_psmf(address);
	int count          = 0;
	int i;

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_INITIALIZED, "invalid psmf");
	for (i = 0; i < psmf->stream_count; i++)
		if (stream_is(&psmf->streams[i], type))
			count++;
	return hleLogDebug(LOG_ME, count);
}

static u32 scePsmfSpecifyStreamWithStreamType(u32 address, u32 type, u32 channel)
{
	psmf_t *psmf = get_psmf(address);
	int i;

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_INITIALIZED, "invalid psmf");
	/* Note: this does NOT support AUDIO_STREAM. */
	for (i = 0; i < psmf->stream_count; i++)
	{
		if (psmf->streams[i].type != (int)type || psmf->streams[i].channel != (int)channel)
			continue;
		select_stream(psmf, address, psmf->streams[i].number, false);
		return hleLogDebug(LOG_ME, 0);
	}
	/* An invalid type seems to make the stream number invalid, but retain the old type/channel. */
	select_stream(psmf, address, (int)SCE_PSMF_ERROR_INVALID_ID, true);
	/* Also, returns 0 even when no stream found. */
	return hleLogWarning(LOG_ME, 0, "no stream found");
}

static u32 scePsmfSpecifyStreamWithStreamTypeNumber(u32 address, u32 type, u32 number)
{
	psmf_t *psmf = get_psmf(address);
	int i;

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_INITIALIZED, "invalid psmf");
	for (i = 0; i < psmf->stream_count; i++)
	{
		if (!stream_is(&psmf->streams[i], type) || number-- != 0)
			continue;
		select_stream(psmf, address, psmf->streams[i].number, false);
		return hleLogDebug(LOG_ME, 0);
	}
	/* Don't update stream, just bail out. */
	return hleLogWarning(LOG_ME, SCE_PSMF_ERROR_INVALID_ID, "no stream found");
}

static u32 scePsmfSpecifyStream(u32 address, int number)
{
	psmf_t *psmf = get_psmf(address);

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_INITIALIZED, "invalid psmf");
	if (!select_stream(psmf, address, number, false))
	{
		select_stream(psmf, address, (int)SCE_PSMF_ERROR_NOT_INITIALIZED, false);
		return hleLogWarning(LOG_ME, SCE_PSMF_ERROR_INVALID_ID, "bad stream id");
	}
	return hleLogDebug(LOG_ME, 0);
}

static u32 scePsmfGetVideoInfo(u32 address, u32 info)
{
	psmf_t *psmf = get_psmf(address);
	const psmf_stream_t *stream;

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_INITIALIZED, "invalid psmf");
	stream = current_stream(psmf);
	if (!stream)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_INITIALIZED, "invalid stream selected");
	/* Would crash. */
	if (!IsValidRange(info, 8))
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ADDRESS, "bad address");
	if (stream->width == STREAM_INVALID)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_INVALID_ID, "not a video stream");
	WriteUnchecked_U32(stream->width == STREAM_USE_PSMF ? psmf->width : stream->width, info);
	WriteUnchecked_U32(stream->height == STREAM_USE_PSMF ? psmf->height : stream->height, info + 4);
	return hleLogDebug(LOG_ME, 0);
}

static u32 scePsmfGetAudioInfo(u32 address, u32 info)
{
	psmf_t *psmf = get_psmf(address);
	const psmf_stream_t *stream;

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_INITIALIZED, "invalid psmf");
	stream = current_stream(psmf);
	if (!stream)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_INITIALIZED, "invalid stream selected");
	/* Would crash. */
	if (!IsValidRange(info, 8))
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ADDRESS, "bad address");
	if (stream->channels == STREAM_INVALID)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_INVALID_ID, "not an audio stream");
	WriteUnchecked_U32(stream->channels == STREAM_USE_PSMF ? psmf->channels : stream->channels, info);
	WriteUnchecked_U32(stream->frequency == STREAM_USE_PSMF ? psmf->frequency : stream->frequency, info + 4);
	return hleLogDebug(LOG_ME, 0);
}

static u32 scePsmfGetCurrentStreamType(u32 address, u32 type_address, u32 channel_address)
{
	const psmf_t *psmf = get_psmf(address);

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_INITIALIZED, "invalid psmf");
	if (psmf->current == (int)SCE_PSMF_ERROR_NOT_INITIALIZED)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_INITIALIZED, "no stream set");
	if (!IsValidAddress(type_address) || !IsValidAddress(channel_address))
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ADDRESS, "bad pointers");
	if (psmf->current_type != -1)
	{
		WriteUnchecked_U32(psmf->current_type, type_address);
		WriteUnchecked_U32(psmf->current_channel, channel_address);
	}
	return hleLogDebug(LOG_ME, 0);
}

static u32 scePsmfGetStreamSize(u32 address, u32 size_address)
{
	const psmf_t *psmf = get_psmf(address);

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_FOUND, "invalid psmf");
	if (IsValidAddress(size_address))
		WriteUnchecked_U32(psmf->stream_size, size_address);
	return hleLogDebug(LOG_ME, 0);
}

static u32 query_header(u32 header, u32 offset, u32 result)
{
	if (IsValidAddress(result) && IsValidRange(header, 16))
	{
		PrepareVideoMemoryAccess(header, 16);
		WriteUnchecked_U32(psmf_u32(GetPointerUnchecked(header + offset)), result);
	}
	return hleLogWarning(LOG_ME, 0);
}

static u32 scePsmfQueryStreamOffset(u32 header, u32 offset_address)
{
	return query_header(header, PSMF_STREAM_OFFSET_OFFSET, offset_address);
}

static u32 scePsmfQueryStreamSize(u32 header, u32 size_address)
{
	return query_header(header, PSMF_STREAM_SIZE_OFFSET, size_address);
}

static u32 scePsmfGetHeaderSize(u32 address, u32 size_address)
{
	if (!get_psmf(address))
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_FOUND, "invalid psmf");
	/* TODO: Always? */
	if (IsValidAddress(size_address))
		WriteUnchecked_U32(0x800, size_address);
	return hleLogDebug(LOG_ME, 0);
}

static u32 scePsmfGetPsmfVersion(u32 address)
{
	const psmf_t *psmf = get_psmf(address);

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_FOUND, "invalid psmf");
	return hleLogDebug(LOG_ME, psmf->version);
}

static u32 scePsmfVerifyPsmf(u32 header)
{
	u32 magic;
	int version;

	if (!IsValid4AlignedRange(header, 12))
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_FOUND, "bad address");
	magic = ReadUnchecked_U32(header);
	if (magic != PSMF_MAGIC)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_FOUND, "bad magic %08x", magic);
	version = ReadUnchecked_U32(header + PSMF_STREAM_VERSION_OFFSET);
	if (version < 0)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_FOUND, "bad version at %08x: %d",
			header + PSMF_STREAM_VERSION_OFFSET, version);
	/* Kurohyou 2 (at least the demo) uses an uninitialized value that happens to be zero on the PSP.
	 * It appears to be written by scePsmfVerifyPsmf(), so we write some bytes into the stack here. */
	MemsetGuest(currentMIPS->r[MIPS_REG_SP] - 0x20, 0, 0x20);
	return hleLogDebug(LOG_ME, 0);
}

static u32 scePsmfGetNumberOfEPentries(u32 address)
{
	const psmf_t *psmf = get_psmf(address);

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_FOUND, "invalid psmf");
	return hleLogDebug(LOG_ME, psmf->ep_count);
}

static u32 scePsmfGetPresentationStartTime(u32 address, u32 time_address)
{
	const psmf_t *psmf = get_psmf(address);

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_FOUND, "invalid psmf");
	if (IsValid4AlignedAddress(time_address))
		WriteUnchecked_U32(psmf->start_time, time_address);
	return hleLogDebug(LOG_ME, 0);
}

static u32 scePsmfGetPresentationEndTime(u32 address, u32 time_address)
{
	const psmf_t *psmf = get_psmf(address);

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_FOUND, "invalid psmf");
	if (IsValid4AlignedAddress(time_address))
		WriteUnchecked_U32(psmf->end_time, time_address);
	return hleLogDebug(LOG_ME, 0);
}

static u32 scePsmfGetCurrentStreamNumber(u32 address)
{
	const psmf_t *psmf = get_psmf(address);

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_INITIALIZED, "invalid psmf");
	if (psmf->current < 0)
		return hleLogError(LOG_ME, psmf->current, "invalid stream");
	return hleLogDebug(LOG_ME, psmf->current);
}

static u32 scePsmfCheckEPMap(u32 address)
{
	const psmf_t *psmf = get_psmf(address);

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_FOUND, "invalid psmf");
	return hleLogDebug(LOG_ME, psmf->ep_size ? 0 : SCE_PSMF_ERROR_NOT_FOUND);
}

static u32 write_entry(const psmf_t *psmf, int id, u32 entry_address)
{
	ep_entry_t *entry = GUEST_PTR(ep_entry_t, entry_address);

	if (id < 0 || id >= psmf->ep_size)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_FOUND, "invalid id");
	if (entry)
		*entry = psmf->ep[id];
	return hleLogDebug(LOG_ME, 0);
}

static u32 scePsmfGetEPWithId(u32 address, int id, u32 entry_address)
{
	const psmf_t *psmf = get_psmf(address);

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_INITIALIZED, "invalid psmf");
	return write_entry(psmf, id, entry_address);
}

static u32 scePsmfGetEPWithTimestamp(u32 address, u32 time, u32 entry_address)
{
	const psmf_t *psmf = get_psmf(address);

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_INITIALIZED, "invalid psmf");
	if (time < psmf->start_time)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_FOUND, "invalid timestamp");
	return write_entry(psmf, find_ep(psmf, time), entry_address);
}

static u32 scePsmfGetEPidWithTimestamp(u32 address, u32 time)
{
	const psmf_t *psmf = get_psmf(address);
	int id;

	if (!psmf)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_FOUND, "invalid psmf");
	if (!psmf->ep_size)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_NOT_FOUND, "EPMap is empty");
	if (time < psmf->start_time)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_INVALID_TIMESTAMP, "invalid timestamp");
	id = find_ep(psmf, time);
	if (id < 0)
		return hleLogError(LOG_ME, SCE_PSMF_ERROR_INVALID_ID, "invalid id");
	return hleLogDebug(LOG_ME, id);
}

/* --- scePsmfPlayer --- */

static int scePsmfPlayerCreate(u32 address, u32 data_address)
{
	const player_create_t *data = GUEST_PTR(const player_create_t, data_address);

	/* Crashes on a PSP. */
	if (!IsValidRange(address, 4) || !data)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ADDRESS, "bad pointers");
	WriteUnchecked_U32(0, address);
	/* Also crashes on a PSP. */
	if (!IsValidAddress(data->buffer))
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ADDRESS, "invalid buffer address %08x", data->buffer);
	if (data->buffer_size < 0x00285800)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_BUFFER_SIZE, "buffer too small %08x", data->buffer_size);
	if (data->thread_priority < 0x10 || data->thread_priority >= 0x6E)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_PARAM, "bad thread priority %02x", data->thread_priority);
	if (the_player)
		return hleLogError(LOG_ME, SCE_MPEG_ERROR_ALREADY_INIT, "already have an active player");

	the_player = player_new(address);
	if (!the_player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_BUFFER_SIZE, "no memory");
	the_player->buffer          = data->buffer;
	the_player->buffer_size     = data->buffer_size;
	the_player->thread_priority = data->thread_priority;
	/* Write something there to identify it with. */
	WriteUnchecked_U32(address, address);

	/* These really shouldn't be globals.  But, you can only have one psmfplayer anyway. */
	pixel_mode  = GE_CMODE_32BIT_ABGR8888;
	loop_status = CONFIG_NO_LOOP;

	delay_status(address, STATUS_INIT, 20000);
	return hleDelayResult(hleLogInfo(LOG_ME, 0, "psmfplayer create, psmfPlayerLibVersion 0x%0x, psmfPlayerLibcrc %x",
		lib_version, lib_crc), "player create", 20000);
}

static int scePsmfPlayerStop(u32 address)
{
	player_t *player = get_player(address);

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "invalid psmf player");
	if (player->status < STATUS_PLAYING)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "not yet playing");
	helper_thread_destroy(&player->finish_thread);
	delay_status(address, STATUS_STANDBY, 3000);
	return hleDelayResult(hleLogInfo(LOG_ME, 0), "psmfplayer stop", 3000);
}

static int scePsmfPlayerBreak(u32 address)
{
	player_t *player = get_player(address);

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "invalid psmf player");
	helper_thread_destroy(&player->finish_thread);
	return hleLogWarning(LOG_ME, 0);
}

static void fill_ring(player_t *player)
{
	/* Let's not burn a bunch of time adding data all at once. */
	int most = PACKET_BYTES * 100;

	if (player->file <= 0)
		return;
	while (most > 0)
	{
		const int space       = media_engine_space(player->engine);
		const int audio_space = media_engine_audio_space(player->engine);
		const int left        = player->stream_size - player->read_size;
		int size              = TEMP_BYTES;

		if (size > space)
			size = space;
		if (size > audio_space)
			size = audio_space;
		if (size > left)
			size = left;
		if (size <= 0)
			break;
		size = (int)pspfs_read(player->file, player->temp, size, NULL);
		if (size <= 0)
			break;
		player->read_size += size;
		media_engine_add(player->engine, player->temp, size);
		most -= size;
	}

	/* Start looping, but only if we've finished. */
	if (player->read_size >= player->stream_size && loop_status == CONFIG_LOOP && player_ended(player))
	{
		player->read_size = 0;
		pspfs_seek(player->file, player->file_offset, FILEMOVE_BEGIN);
		media_engine_reload(player->engine);
	}
}

/* What the header in the player's memory says of its streams. */
static void count_streams(player_t *player, int count)
{
	const u8 *entry = player->temp + PSMF_STREAMS_OFFSET;
	int i;

	player->video_streams = 0;
	player->audio_streams = 0;
	player->version       = PLAYER_VERSION_FULL;
	for (i = 0; i < count; i++, entry += 16)
	{
		if ((entry[0] & PSMF_VIDEO_STREAM_ID) == PSMF_VIDEO_STREAM_ID)
		{
			player->video_streams++;
			/* If we don't have EP info for /any/ video stream, revert to BASIC.
			 * TODO: Actually, if these don't match, it seems to be an invalid PSMF. */
			if (psmf_u32(entry + 4) == 0 || psmf_u32(entry + 8) == 0)
				player->version = PLAYER_VERSION_BASIC;
		}
		else if ((entry[0] & PSMF_AUDIO_STREAM_ID) == PSMF_AUDIO_STREAM_ID)
			player->audio_streams++;
		else
			WARN_LOG(LOG_ME, "scePsmfPlayerSetPsmf*: unexpected streamID %x", entry[0]);
	}
	/* TODO: It seems like it's invalid if there's not at least 1 video stream. */
}

static int set_psmf(u32 address, const char *name, int offset)
{
	player_t *player = get_player(address);
	int delay        = 1100;
	int size, data_offset, streams;
	u32 magic;
	u8 *data;

	if (!player || player->status != STATUS_INIT)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "invalid psmf player or status");
	if (!name)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_PARAM, "invalid filename");

	if (player->file > 0)
		pspfs_close(player->file);
	player->file = pspfs_open(name, FILEACCESS_READ);
	if (player->file < 0 || offset < 0)
		return hleDelayResult(hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT,
			"invalid file data or does not exist"), "psmfplayer set", delay);

	pspfs_seek(player->file, offset, FILEMOVE_BEGIN);
	data   = player->temp;
	size   = (int)pspfs_read(player->file, data, PACKET_BYTES, NULL);
	delay += 2000;

	/* TODO: Let's keep trying as we were before. */
	memcpy(&magic, data, 4);
	if (magic != PSMF_MAGIC)
		ERROR_LOG(LOG_ME, "scePsmfPlayerSetPsmf*: incorrect PSMF magic (%08x), bad data", magic);

	/* TODO: Merge better with Psmf. */
	streams = data[PSMF_STREAM_COUNT_OFFSET] << 8 | data[PSMF_STREAM_COUNT_OFFSET + 1];
	if (streams > 128)
		return hleDelayResult(hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT,
			"too many streams in PSMF video, bogus data"), "psmfplayer set", delay);
	player->width  = data[142] * 16;
	player->height = data[143] * 16;
	count_streams(player, streams);

	data_offset       = (int)psmf_u32(data + PSMF_STREAM_OFFSET_OFFSET);
	player->read_size = size - data_offset;
	if (lib_version >= 0x05050010)
		player->stream_size = (int)psmf_u32(data + PSMF_STREAM_SIZE_OFFSET);
	else
	{
		/* Older versions just read until the end of the file. */
		PSPFileInfo info;

		pspfs_info(name, &info);
		player->stream_size = (int)(info.size - offset - data_offset);
	}
	player->file_offset = offset + data_offset;
	media_engine_load(player->engine, data, PACKET_BYTES, RING_BYTES);
	fill_ring(player);
	player->duration = media_engine_duration(player->engine);

	delay_status(address, STATUS_STANDBY, delay);
	return hleDelayResult(hleLogInfo(LOG_ME, 0), "psmfplayer set", delay);
}

static int scePsmfPlayerSetPsmf(u32 address, const char *name)
{
	return set_psmf(address, name, 0);
}

static int scePsmfPlayerSetPsmfCB(u32 address, const char *name)
{
	/* TODO: hleCheckCurrentCallbacks? */
	return set_psmf(address, name, 0);
}

static int scePsmfPlayerSetPsmfOffset(u32 address, const char *name, int offset)
{
	return set_psmf(address, name, offset);
}

static int scePsmfPlayerSetPsmfOffsetCB(u32 address, const char *name, int offset)
{
	/* TODO: hleCheckCurrentCallbacks? */
	return set_psmf(address, name, offset);
}

static int scePsmfPlayerGetAudioOutSize(u32 address)
{
	if (!get_player(address))
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "invalid psmf player");
	return hleLogWarning(LOG_ME, AUDIO_SAMPLES_BYTES);
}

static bool continue_seek(player_t *player)
{
	int tries = 50;

	if (player->seek_to <= 0)
		return true;
	while (!media_engine_seek(player->engine, player->seek_to, pixel_mode))
	{
		if (media_engine_is_busy(player->engine) || --tries <= 0)
			return false;
		fill_ring(player);
		if (media_engine_video_ended(player->engine))
			break;
	}
	/* Seek is done, so forget about it. */
	player->seek_to = 0;
	return true;
}

/* When seeking backwards, we just start populating the stream from the start. */
static void start_from(player_t *player, int pts)
{
	u8 *data        = player->temp;
	int last_offset = 0;
	int size, i;
	psmf_t *psmf;

	pspfs_seek(player->file, 0, FILEMOVE_BEGIN);
	size = (int)pspfs_read(player->file, data, TEMP_BYTES, NULL);
	media_engine_load(player->engine, data, size, RING_BYTES);

	psmf = psmf_new(data, TEMP_BYTES, 0);
	for (i = 0; psmf && i < psmf->ep_size; i++)
	{
		if (pts <= psmf->ep[i].pts - (int)psmf->start_time)
			break;
		last_offset = psmf->ep[i].offset;
	}
	psmf_free(psmf);

	player->read_size = last_offset * PACKET_BYTES;
	pspfs_seek(player->file, player->file_offset + player->read_size, FILEMOVE_BEGIN);
	fill_ring(player);
}

static int scePsmfPlayerStart(u32 address, u32 data_address, int pts)
{
	player_t *player = get_player(address);
	const player_data_t *data;
	s64 distance;
	int delay;

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status == STATUS_INIT)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "psmf not yet set");
	data = GUEST_PTR(const player_data_t, data_address);
	/* Crashes on a PSP. */
	if (!data)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ADDRESS, "bad data address");
	if (data->play_mode < 0 || data->play_mode > MODE_REWIND)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_PARAM, "invalid mode");
	if (pts >= media_engine_duration(player->engine))
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_PARAM, "pts is outside video");

	if (player->audio_streams > 0)
	{
		if (data->audio_codec != 0x0F && data->audio_codec != 0x01)
		{
			ERROR_LOG(LOG_ME, "scePsmfPlayerStart(%08x, %08x, %d): invalid audio codec %02x",
				address, data_address, pts, data->audio_codec);
			return hleNoLog(SCE_PSMFPLAYER_ERROR_INVALID_STREAM);
		}
		if (data->audio_stream >= player->audio_streams)
		{
			ERROR_LOG(LOG_ME, "scePsmfPlayerStart(%08x, %08x, %d): unable to change audio stream to %d",
				address, data_address, pts, data->audio_stream);
			return hleNoLog(SCE_PSMFPLAYER_ERROR_INVALID_CONFIG);
		}
	}
	if (data->video_codec != 0x0E && data->video_codec != 0x00)
	{
		ERROR_LOG(LOG_ME, "scePsmfPlayerStart(%08x, %08x, %d): invalid video codec %02x",
			address, data_address, pts, data->video_codec);
		return hleNoLog(SCE_PSMFPLAYER_ERROR_INVALID_STREAM);
	}
	if (data->video_stream < 0 || data->video_stream >= player->video_streams)
	{
		ERROR_LOG(LOG_ME, "scePsmfPlayerStart(%08x, %08x, %d): unable to change video stream to %d",
			address, data_address, pts, data->video_stream);
		return hleNoLog(SCE_PSMFPLAYER_ERROR_INVALID_CONFIG);
	}

	if ((data->play_mode == MODE_FORWARD || data->play_mode == MODE_REWIND) && player->version == PLAYER_VERSION_BASIC)
	{
		WARN_LOG(LOG_ME, "scePsmfPlayerStart(%08x, %08x, %d): no EP data for FORWARD/REWIND", address, data_address, pts);
		return hleNoLog(SCE_PSMFPLAYER_ERROR_INVALID_PARAM);
	}
	if (data->play_mode != MODE_PLAY && data->play_mode != MODE_PAUSE)
		WARN_LOG(LOG_ME, "scePsmfPlayerStart(%08x, %08x, %d): unsupported playMode", address, data_address, pts);
	if (player->version == PLAYER_VERSION_BASIC && pts != 0)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_PARAM, "unable to seek without EPmap");

	helper_thread_destroy(&player->finish_thread);
	media_engine_set_video_stream(player->engine, data->video_stream);
	player->video_codec  = data->video_codec;
	player->video_stream = data->video_stream;
	if (player->audio_streams > 0)
	{
		media_engine_set_audio_stream(player->engine, data->audio_stream);
		player->audio_codec  = data->audio_codec;
		player->audio_stream = data->audio_stream;
	}
	player->play_mode  = data->play_mode;
	player->play_speed = data->play_speed;
	WARN_LOG(LOG_ME, "scePsmfPlayerStart(%08x, %08x, %d (mode %d, speed %d)",
		address, data_address, pts, data->play_mode, data->play_speed);

	/* Does not alter current pts, it just catches up when Update()/etc. get there. */
	delay = player->status == STATUS_PLAYING ? 3000 : 0;
	if (delay == 0)
		player->status = STATUS_PLAYING;
	else
		delay_status(address, STATUS_PLAYING, delay);
	player->warm_up = 0;

	media_engine_open(player->engine);
	distance = pts - media_engine_video_time(player->engine);
	if (distance < 0 || distance > (s64)VIDEO_FRAME_TIME * 60)
		start_from(player, pts);
	player->seek_to = pts;
	continue_seek(player);
	return delay == 0 ? hleNoLog(0) : hleDelayResult(hleNoLog(0), "psmfplayer start", delay);
}

static int scePsmfPlayerDelete(u32 address)
{
	player_t *player = get_player(address);

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	the_player = NULL;
	player_free(player);
	WriteUnchecked_U32(0, address);
	return hleDelayResult(hleLogDebug(LOG_ME, 0), "psmfplayer deleted", 20000);
}

static int scePsmfPlayerUpdate(u32 address)
{
	player_t *player = get_player(address);

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status < STATUS_PLAYING)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "not playing yet");

	if (player_ended(player) && loop_status == CONFIG_NO_LOOP && player->video_step >= 1
			&& player->status != STATUS_PLAYING_FINISHED)
	{
		if (!player->finish_thread.entry)
		{
			helper_thread_create_call(&player->finish_thread, "scePsmfPlayer", "scePsmfPlayer", "__PsmfPlayerFinish",
				player->thread_priority, 0x200);
			helper_thread_start(&player->finish_thread, address, 0);
		}
		INFO_LOG(LOG_ME, "scePsmfPlayerUpdate(%08x): video end scheduled", address);
	}
	player->video_step++;
	return hleLogDebug(LOG_ME, 0);
}

static int scePsmfPlayerReleasePsmf(u32 address)
{
	player_t *player = get_player(address);

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status < STATUS_STANDBY)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "not set yet");
	player->status = STATUS_INIT;
	return hleLogWarning(LOG_ME, 0);
}

/* Whether it is time for the next frame. */
static bool wants_step(player_t *player)
{
	media_engine_t *e = player->engine;
	const s64 now     = media_engine_video_time(e);
	s64 ahead;

	if (player->play_mode == MODE_PAUSE)
		return false;
	if (media_engine_audio_ended(e) || media_engine_audio_time(e) < 0)
	{
		/* No audio, based on Update() calls.  playSpeed doesn't seem to matter? */
		if (player->video_step <= 1 && now > 0)
			return false;
		player->video_step = 0;
		return true;
	}
	ahead = now - media_engine_audio_time(e);
	/* Don't skip the very first frame, sometimes audio starts with an early timestamp.
	 * Else don't advance, just return the same frame again.
	 * TODO: This also seems somewhat based on Update() calls, but audio is involved too... */
	if (ahead > 0 && now > 0)
		return false;
	/* This is an approximation, it should allow a certain amount ahead before skipping frames. */
	while (!media_engine_video_ended(e) && ahead <= -(VIDEO_FRAME_TIME * 5))
	{
		if (!media_engine_step(e, pixel_mode, true))
			return false;
		ahead = media_engine_video_time(e) - media_engine_audio_time(e);
	}
	return true;
}

static int scePsmfPlayerGetVideoData(u32 address, u32 data_address)
{
	player_t *player = get_player(address);
	video_data_t *data;

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status < STATUS_PLAYING)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "psmf not playing");
	data = GUEST_PTR(video_data_t, data_address);
	/* Technically just crashes. */
	if (!data)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_INVALID_POINTER, "invalid data pointer");
	if (data->frame_width < 0)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_PRIV_REQUIRED, "illegal bufw %d", data->frame_width);
	if (data->frame_width != 0 && data->frame_width < media_engine_width(player->engine))
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_INVALID_VALUE, "bufw %d smaller than width %d",
			data->frame_width, media_engine_width(player->engine));

	hleEatCycles(20000);
	if (!continue_seek(player))
		return hleLogDebug(LOG_HLE, SCE_PSMFPLAYER_ERROR_NO_MORE_DATA, "still seeking");

	/* On a real PSP, this takes a potentially variable amount of time.
	 * Normally a minimum of 3 without audio, 5 with.  But if you don't delay sufficiently between, hundreds.
	 * It should be okay if we start videos quicker, but some games expect the first couple to fail. */
	if (player->warm_up < WARMUP_FRAMES)
	{
		player->warm_up++;
		return hleLogDebug(LOG_ME, SCE_PSMFPLAYER_ERROR_NO_MORE_DATA, "warming up");
	}
	/* In case we change warm up later, save a high value in savestates - video started. */
	player->warm_up = 10000;

	/* It's fine to pass an invalid value here if it's still warming up, but after that it's not okay. */
	if (!IsValidAddress(data->buffer))
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_INVALID_POINTER, "invalid buffer pointer %08x", data->buffer);

	if (wants_step(player))
		media_engine_step(player->engine, pixel_mode, false);
	/* It seems the frameWidth is rounded down to even values, and defaults to 512.
	 * Always write the video frame, even after the video has ended. */
	media_engine_write(player->engine, data->buffer, data->frame_width == 0 ? 512 : data->frame_width & ~1, pixel_mode);
	/* The time includes the frame duration, remove it for this frame's pts. */
	player->avc_au.pts = media_engine_video_time(player->engine) - VIDEO_FRAME_TIME;
	data->pts          = (u32)player->avc_au.pts;

	fill_ring(player);
	return hleDelayResult(hleLogDebug(LOG_ME, 0), "psmfPlayer video decode", 3000);
}

static int scePsmfPlayerGetAudioData(u32 address, u32 data_address)
{
	player_t *player = get_player(address);
	u32 result       = 0;

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status < STATUS_PLAYING)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "not yet playing");
	if (!IsValidAddress(data_address))
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_INVALID_POINTER, "invalid audio pointer");
	/* Don't return audio frames before we would return video frames. */
	if (player->warm_up < WARMUP_FRAMES)
		return hleLogDebug(LOG_ME, SCE_PSMFPLAYER_ERROR_NO_MORE_DATA, "warming up");
	if (player->play_mode == MODE_PAUSE)
		return hleLogInfo(LOG_HLE, SCE_PSMFPLAYER_ERROR_NO_MORE_DATA, "paused mode");

	if (media_engine_audio(player->engine, data_address) == 0)
	{
		/* Write zeros for any missing trailing frames so it syncs with the video. */
		if (player->audio_streams > 0 && player->avc_au.pts < (s64)player->duration - VIDEO_FRAME_TIME)
			MemsetGuest(data_address, 0, AUDIO_SAMPLES_BYTES);
		else
			result = SCE_PSMFPLAYER_ERROR_NO_MORE_DATA;
	}
	hleEatCycles(result ? 10000 : 30000);
	hleReSchedule("psmfplayer audio decode");
	return hleLogDebug(LOG_ME, result);
}

static int scePsmfPlayerGetCurrentStatus(u32 address)
{
	const player_t *player = get_player(address);

	/* Mana Khemia and other games call this even when not necessary.
	 * It's annoying so the logging is verbose'd out. */
	if (!player)
		return hleLogVerbose(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "invalid psmf player");
	if (player->status == STATUS_NONE)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "not initialized");
	return hleLogDebug(LOG_ME, player->status);
}

static u32 scePsmfPlayerGetCurrentPts(u32 address, u32 pts_address)
{
	const player_t *player = get_player(address);

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status < STATUS_STANDBY)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "not initialized");
	if (player->avc_au.pts < 0)
		return hleLogVerbose(LOG_ME, SCE_PSMFPLAYER_ERROR_NO_MORE_DATA, "no frame yet");
	/* TODO: Should this be a 64-bit write? */
	if (IsValidAddress(pts_address))
		WriteUnchecked_U32((u32)player->avc_au.pts, pts_address);
	return hleLogDebug(LOG_ME, 0, "pts: %d", (int)player->avc_au.pts);
}

static u32 scePsmfPlayerGetPsmfInfo(u32 address, u32 info_address, u32 width_address, u32 height_address)
{
	player_info_t *info = GUEST_PTR(player_info_t, info_address);
	const player_t *player;

	/* PSP would crash. */
	if (!IsValidAddress(address) || !info)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ADDRESS, "invalid addresses");
	player = get_player(address);
	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status < STATUS_STANDBY)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "psmf not set yet");

	/* The first frame is at 0, so subtract one frame's duration to get the last frame's timestamp. */
	info->last_frame_time = (u32)(player->duration - VIDEO_FRAME_TIME);
	info->video_streams   = player->video_streams;
	info->audio_streams   = player->audio_streams;
	/* pcm stream num? */
	info->pcm_streams     = 0;
	info->player_version  = player->version;

	/* LocoRoco 2 depends on these for sizing its video output. Without this, its height is zero
	 * and nothing is drawn.
	 * Can't ask the media engine for width/height here, it's too early, so we grabbed it from the
	 * header in scePsmfPlayerSetPsmf. */
	if (lib_version == 0x03090510)
	{
		if (IsValidAddress(width_address) && player->width)
			WriteUnchecked_U32(player->width, width_address);
		if (IsValidAddress(height_address) && player->height)
			WriteUnchecked_U32(player->height, height_address);
	}
	return hleLogDebug(LOG_ME, 0);
}

static u32 scePsmfPlayerGetCurrentPlayMode(u32 address, u32 mode_address, u32 speed_address)
{
	const player_t *player = get_player(address);

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (IsValidAddress(mode_address))
		WriteUnchecked_U32(player->play_mode, mode_address);
	if (IsValidAddress(speed_address))
		WriteUnchecked_U32(player->play_speed, speed_address);
	return hleLogDebug(LOG_ME, 0);
}

static u32 scePsmfPlayerGetCurrentVideoStream(u32 address, u32 codec_address, u32 stream_address)
{
	const player_t *player = get_player(address);

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status == STATUS_INIT)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "psmf not yet set");
	if (IsValidAddress(codec_address))
		WriteUnchecked_U32(player->video_codec == 0x0E ? 0 : player->video_codec, codec_address);
	if (IsValidAddress(stream_address))
		WriteUnchecked_U32(player->video_stream, stream_address);
	return hleLogDebug(LOG_ME, 0);
}

static u32 scePsmfPlayerGetCurrentAudioStream(u32 address, u32 codec_address, u32 stream_address)
{
	const player_t *player = get_player(address);

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status == STATUS_INIT)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "psmf not yet set");
	if (IsValidAddress(codec_address))
		WriteUnchecked_U32(player->audio_codec == 0x0F ? 1 : player->audio_codec, codec_address);
	if (IsValidAddress(stream_address))
		WriteUnchecked_U32(player->audio_stream, stream_address);
	return hleLogInfo(LOG_ME, 0);
}

static int scePsmfPlayerSetTempBuf(u32 address, u32 buffer, u32 size)
{
	const player_t *player = get_player(address);

	(void)buffer;
	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status != STATUS_INIT)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "invalid status %x", player->status);
	if (size < 0x00010000)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_PARAM, "buffer too small");
	/* fake it right now: the player has its own */
	return hleLogInfo(LOG_ME, 0);
}

static u32 scePsmfPlayerChangePlayMode(u32 address, int mode, int speed)
{
	player_t *player = get_player(address);

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status < STATUS_PLAYING)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "not playing yet");
	if (mode < 0 || mode > MODE_REWIND)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_CONFIG, "invalid mode");

	if (mode == MODE_FORWARD || mode == MODE_REWIND)
	{
		if (player->version == PLAYER_VERSION_BASIC)
		{
			ERROR_LOG(LOG_ME, "scePsmfPlayerChangePlayMode(%08x, %i, %i): no EP data for FORWARD/REWIND", address, mode, speed);
			return hleNoLog(SCE_PSMFPLAYER_ERROR_INVALID_STREAM);
		}
		player->play_speed = speed;
	}
	else if (player->play_speed != speed)
		WARN_LOG(LOG_ME, "scePsmfPlayerChangePlayMode(%08x, %i, %i): play speed not changed", address, mode, speed);
	if (mode != MODE_PLAY && mode != MODE_PAUSE)
		WARN_LOG(LOG_ME, "scePsmfPlayerChangePlayMode(%08x, %i, %i): unsupported playMode", address, mode, speed);
	player->play_mode = mode;
	return hleLogDebug(LOG_ME, 0);
}

static u32 scePsmfPlayerSelectAudio(u32 address)
{
	player_t *player = get_player(address);
	int next;

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status != STATUS_PLAYING)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "not playing");
	next = player->audio_stream + 1 >= player->audio_streams ? 0 : player->audio_stream + 1;
	if (next == player->audio_stream)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STREAM, "no stream to switch to");
	media_engine_set_audio_stream(player->engine, next);
	player->audio_stream = next;
	return hleLogWarning(LOG_ME, 0);
}

static u32 scePsmfPlayerSelectVideo(u32 address)
{
	player_t *player = get_player(address);
	int next;

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status != STATUS_PLAYING)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "not playing");
	next = player->video_stream + 1 >= player->video_streams ? 0 : player->video_stream + 1;
	if (next == player->video_stream || !media_engine_set_video_stream(player->engine, next))
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STREAM, "no stream to switch to");
	player->video_stream = next;
	return hleLogWarning(LOG_ME, 0);
}

static u32 scePsmfPlayerSelectSpecificVideo(u32 address, int codec, int number)
{
	player_t *player = get_player(address);
	bool changed;

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status != STATUS_PLAYING)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "not playing");
	if (player->video_streams < 2)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STREAM, "unable to change stream");
	if (number < 0 || number >= player->video_streams)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_CONFIG, "bad stream num param");
	if (codec != 0x0E && codec != 0x00)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STREAM, "invalid codec");
	if (!media_engine_set_video_stream(player->engine, number))
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STREAM, "unable to change stream");
	changed              = player->video_stream != number;
	player->video_codec  = codec;
	player->video_stream = number;
	return changed ? hleDelayResult(hleLogWarning(LOG_ME, 0), "psmf select video", 100) : hleLogWarning(LOG_ME, 0);
}

/* WARNING: This function appears to be buggy in most libraries. */
static u32 scePsmfPlayerSelectSpecificAudio(u32 address, int codec, int number)
{
	player_t *player = get_player(address);
	bool changed;

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status != STATUS_PLAYING)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "not playing");
	if (player->audio_streams < 2)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STREAM, "unable to change stream");
	if (number < 0 || number >= player->audio_streams)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_CONFIG, "bad stream num param");
	if (codec != 0x0F && codec != 0x01)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STREAM, "invalid codec");
	media_engine_set_audio_stream(player->engine, number);
	changed              = player->audio_stream != number;
	player->audio_codec  = codec;
	player->audio_stream = number;
	return changed ? hleDelayResult(hleLogWarning(LOG_ME, 0), "psmf select audio", 100) : hleLogWarning(LOG_ME, 0);
}

static u32 scePsmfPlayerConfigPlayer(u32 address, int config_mode, int value)
{
	/* This one works in any status as long as it's created. */
	if (!get_player(address))
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	switch (config_mode)
	{
	case CONFIG_MODE_LOOP:
		if (value != CONFIG_LOOP && value != CONFIG_NO_LOOP)
			return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_PARAM, "invalid value");
		loop_status = value;
		break;
	case CONFIG_MODE_PIXEL_TYPE:
		if (value < -1 || value > 3)
			return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_PARAM, "invalid configAttr value");
		/* Does -1 mean default or something?
		 * TODO: At least for one video, this was the same as 8888. */
		pixel_mode = value == -1 ? GE_CMODE_32BIT_ABGR8888 : value;
		break;
	default:
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_CONFIG, "unknown parameter");
	}
	return hleLogDebug(LOG_ME, 0);
}

/* What the finish thread calls. */
static int __PsmfPlayerFinish(u32 address)
{
	player_t *player = get_player(address);

	if (!player)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS);
	if (player->status != STATUS_PLAYING)
		return hleLogError(LOG_ME, SCE_PSMFPLAYER_ERROR_INVALID_STATUS, "unexpected status %d", player->status);
	player->status = STATUS_PLAYING_FINISHED;
	return hleLogDebug(LOG_ME, 0, "video end reached");
}

HLE_WRAP2(HLE_RET, scePsmfSetPsmf, N, N)
HLE_WRAP3(HLE_RET, scePsmfGetCurrentStreamType, N, N, N)
HLE_WRAP1(HLE_RET, scePsmfGetCurrentStreamNumber, N)
HLE_WRAP3(HLE_RET, scePsmfSpecifyStreamWithStreamType, N, N, N)
HLE_WRAP3(HLE_RET, scePsmfSpecifyStreamWithStreamTypeNumber, N, N, N)
HLE_WRAP2(HLE_RET, scePsmfSpecifyStream, N, N)
HLE_WRAP2(HLE_RET, scePsmfGetPresentationStartTime, N, N)
HLE_WRAP2(HLE_RET, scePsmfGetPresentationEndTime, N, N)
HLE_WRAP1(HLE_RET, scePsmfGetNumberOfStreams, N)
HLE_WRAP1(HLE_RET, scePsmfGetNumberOfEPentries, N)
HLE_WRAP2(HLE_RET, scePsmfGetVideoInfo, N, N)
HLE_WRAP2(HLE_RET, scePsmfGetAudioInfo, N, N)
HLE_WRAP1(HLE_RET, scePsmfCheckEPMap, N)
HLE_WRAP2(HLE_RET, scePsmfGetNumberOfSpecificStreams, N, N)
HLE_WRAP2(HLE_RET, scePsmfQueryStreamOffset, N, N)
HLE_WRAP2(HLE_RET, scePsmfQueryStreamSize, N, N)
HLE_WRAP2(HLE_RET, scePsmfGetHeaderSize, N, N)
HLE_WRAP2(HLE_RET, scePsmfGetStreamSize, N, N)
HLE_WRAP1(HLE_RET, scePsmfGetPsmfVersion, N)
HLE_WRAP1(HLE_RET, scePsmfVerifyPsmf, N)
HLE_WRAP3(HLE_RET, scePsmfGetEPWithId, N, N, N)
HLE_WRAP3(HLE_RET, scePsmfGetEPWithTimestamp, N, N, N)
HLE_WRAP2(HLE_RET, scePsmfGetEPidWithTimestamp, N, N)
HLE_WRAP2(HLE_RET, scePsmfPlayerCreate, N, N)
HLE_WRAP1(HLE_RET, scePsmfPlayerStop, N)
HLE_WRAP3(HLE_RET, scePsmfPlayerConfigPlayer, N, N, N)
HLE_WRAP1(HLE_RET, scePsmfPlayerBreak, N)
HLE_WRAP2(HLE_RET, scePsmfPlayerSetPsmf, N, S)
HLE_WRAP2(HLE_RET, scePsmfPlayerSetPsmfCB, N, S)
HLE_WRAP1(HLE_RET, scePsmfPlayerGetAudioOutSize, N)
HLE_WRAP2(HLE_RET, scePsmfPlayerGetCurrentPts, N, N)
HLE_WRAP2(HLE_RET, scePsmfPlayerGetVideoData, N, N)
HLE_WRAP3(HLE_RET, scePsmfPlayerGetCurrentAudioStream, N, N, N)
HLE_WRAP3(HLE_RET, scePsmfPlayerSelectSpecificVideo, N, N, N)
HLE_WRAP3(HLE_RET, scePsmfPlayerSelectSpecificAudio, N, N, N)
HLE_WRAP1(HLE_RET, scePsmfPlayerSelectVideo, N)
HLE_WRAP3(HLE_RET, scePsmfPlayerStart, N, N, N)
HLE_WRAP1(HLE_RET, scePsmfPlayerDelete, N)
HLE_WRAP3(HLE_RET, scePsmfPlayerGetCurrentVideoStream, N, N, N)
HLE_WRAP1(HLE_RET, scePsmfPlayerUpdate, N)
HLE_WRAP3(HLE_RET, scePsmfPlayerChangePlayMode, N, N, N)
HLE_WRAP1(HLE_RET, scePsmfPlayerSelectAudio, N)
HLE_WRAP2(HLE_RET, scePsmfPlayerGetAudioData, N, N)
HLE_WRAP4(HLE_RET, scePsmfPlayerGetPsmfInfo, N, N, N, N)
HLE_WRAP1(HLE_RET, scePsmfPlayerReleasePsmf, N)
HLE_WRAP3(HLE_RET, scePsmfPlayerGetCurrentPlayMode, N, N, N)
HLE_WRAP1(HLE_RET, scePsmfPlayerGetCurrentStatus, N)
HLE_WRAP3(HLE_RET, scePsmfPlayerSetTempBuf, N, N, N)
HLE_WRAP3(HLE_RET, scePsmfPlayerSetPsmfOffset, N, S, N)
HLE_WRAP3(HLE_RET, scePsmfPlayerSetPsmfOffsetCB, N, S, N)
HLE_WRAP1(HLE_RET, __PsmfPlayerFinish, N)

static const HLEFunction scePsmf[] =
{
	{ 0xC22C8327, Wrap_scePsmfSetPsmf, "scePsmfSetPsmf", 'x', "xx", HLE_CLEAR_STACK_BYTES, 0x50 },
	{ 0xC7DB3A5B, Wrap_scePsmfGetCurrentStreamType, "scePsmfGetCurrentStreamType", 'i', "xpp", HLE_CLEAR_STACK_BYTES, 0x50 },
	{ 0x28240568, Wrap_scePsmfGetCurrentStreamNumber, "scePsmfGetCurrentStreamNumber", 'i', "x", 0, 0 },
	{ 0x1E6D9013, Wrap_scePsmfSpecifyStreamWithStreamType, "scePsmfSpecifyStreamWithStreamType", 'i', "xii", HLE_CLEAR_STACK_BYTES, 0x20 },
	{ 0x0C120E1D, Wrap_scePsmfSpecifyStreamWithStreamTypeNumber, "scePsmfSpecifyStreamWithStreamTypeNumber", 'i', "xii", 0, 0 },
	{ 0x4BC9BDE0, Wrap_scePsmfSpecifyStream, "scePsmfSpecifyStream", 'i', "xi", HLE_CLEAR_STACK_BYTES, 0x40 },
	{ 0x76D3AEBA, Wrap_scePsmfGetPresentationStartTime, "scePsmfGetPresentationStartTime", 'x', "xx", HLE_CLEAR_STACK_BYTES, 0x10 },
	{ 0xBD8AE0D8, Wrap_scePsmfGetPresentationEndTime, "scePsmfGetPresentationEndTime", 'x', "xx", HLE_CLEAR_STACK_BYTES, 0x10 },
	{ 0xEAED89CD, Wrap_scePsmfGetNumberOfStreams, "scePsmfGetNumberOfStreams", 'i', "x", HLE_CLEAR_STACK_BYTES, 0x10 },
	{ 0x7491C438, Wrap_scePsmfGetNumberOfEPentries, "scePsmfGetNumberOfEPentries", 'x', "x", HLE_CLEAR_STACK_BYTES, 0x10 },
	{ 0x0BA514E5, Wrap_scePsmfGetVideoInfo, "scePsmfGetVideoInfo", 'i', "xp", HLE_CLEAR_STACK_BYTES, 0x20 },
	{ 0xA83F7113, Wrap_scePsmfGetAudioInfo, "scePsmfGetAudioInfo", 'i', "xp", HLE_CLEAR_STACK_BYTES, 0x20 },
	{ 0x971A3A90, Wrap_scePsmfCheckEPMap, "scePsmfCheckEPmap", 'x', "x", HLE_CLEAR_STACK_BYTES, 0x10 },
	{ 0x68D42328, Wrap_scePsmfGetNumberOfSpecificStreams, "scePsmfGetNumberOfSpecificStreams", 'i', "xi", HLE_CLEAR_STACK_BYTES, 0x20 },
	{ 0x5B70FCC1, Wrap_scePsmfQueryStreamOffset, "scePsmfQueryStreamOffset", 'x', "xx", 0, 0 },
	{ 0x9553CC91, Wrap_scePsmfQueryStreamSize, "scePsmfQueryStreamSize", 'x', "xx", 0, 0 },
	{ 0xB78EB9E9, Wrap_scePsmfGetHeaderSize, "scePsmfGetHeaderSize", 'x', "xx", 0, 0 },
	{ 0xA5EBFE81, Wrap_scePsmfGetStreamSize, "scePsmfGetStreamSize", 'x', "xx", 0, 0 },
	{ 0xE1283895, Wrap_scePsmfGetPsmfVersion, "scePsmfGetPsmfVersion", 'x', "x", 0, 0 },
	{ 0x2673646B, Wrap_scePsmfVerifyPsmf, "scePsmfVerifyPsmf", 'x', "x", HLE_CLEAR_STACK_BYTES, 0x100 },
	{ 0x4E624A34, Wrap_scePsmfGetEPWithId, "scePsmfGetEPWithId", 'x', "xix", HLE_CLEAR_STACK_BYTES, 0x10 },
	{ 0x7C0E7AC3, Wrap_scePsmfGetEPWithTimestamp, "scePsmfGetEPWithTimestamp", 'x', "xxx", HLE_CLEAR_STACK_BYTES, 0x10 },
	{ 0x5F457515, Wrap_scePsmfGetEPidWithTimestamp, "scePsmfGetEPidWithTimestamp", 'x', "xx", HLE_CLEAR_STACK_BYTES, 0x20 },
	{ 0x43AC7DBB, NULL, "scePsmfGetPsmfMark", '?', "", 0, 0 },
	{ 0xDE78E9FC, NULL, "scePsmfGetNumberOfPsmfMarks", '?', "", 0, 0 }
};

static const HLEFunction scePsmfPlayer[] =
{
	{ 0x235D8787, Wrap_scePsmfPlayerCreate, "scePsmfPlayerCreate", 'i', "xx", 0, 0 },
	{ 0x1078C008, Wrap_scePsmfPlayerStop, "scePsmfPlayerStop", 'i', "x", 0, 0 },
	{ 0x1E57A8E7, Wrap_scePsmfPlayerConfigPlayer, "scePsmfPlayerConfigPlayer", 'x', "xii", 0, 0 },
	{ 0x2BEB1569, Wrap_scePsmfPlayerBreak, "scePsmfPlayerBreak", 'i', "x", 0, 0 },
	{ 0x3D6D25A9, Wrap_scePsmfPlayerSetPsmf, "scePsmfPlayerSetPsmf", 'i', "xs", 0, 0 },
	{ 0x58B83577, Wrap_scePsmfPlayerSetPsmfCB, "scePsmfPlayerSetPsmfCB", 'i', "xs", 0, 0 },
	{ 0x3EA82A4B, Wrap_scePsmfPlayerGetAudioOutSize, "scePsmfPlayerGetAudioOutSize", 'i', "x", 0, 0 },
	{ 0x3ED62233, Wrap_scePsmfPlayerGetCurrentPts, "scePsmfPlayerGetCurrentPts", 'x', "xx", 0, 0 },
	{ 0x46F61F8B, Wrap_scePsmfPlayerGetVideoData, "scePsmfPlayerGetVideoData", 'i', "xx", 0, 0 },
	{ 0x68F07175, Wrap_scePsmfPlayerGetCurrentAudioStream, "scePsmfPlayerGetCurrentAudioStream", 'x', "xxx", 0, 0 },
	{ 0x75F03FA2, Wrap_scePsmfPlayerSelectSpecificVideo, "scePsmfPlayerSelectSpecificVideo", 'x', "xii", 0, 0 },
	{ 0x85461EFF, Wrap_scePsmfPlayerSelectSpecificAudio, "scePsmfPlayerSelectSpecificAudio", 'x', "xii", 0, 0 },
	{ 0x8A9EBDCD, Wrap_scePsmfPlayerSelectVideo, "scePsmfPlayerSelectVideo", 'x', "x", 0, 0 },
	{ 0x95A84EE5, Wrap_scePsmfPlayerStart, "scePsmfPlayerStart", 'i', "xxi", 0, 0 },
	{ 0x9B71A274, Wrap_scePsmfPlayerDelete, "scePsmfPlayerDelete", 'i', "x", 0, 0 },
	{ 0x9FF2B2E7, Wrap_scePsmfPlayerGetCurrentVideoStream, "scePsmfPlayerGetCurrentVideoStream", 'x', "xxx", 0, 0 },
	{ 0xA0B8CA55, Wrap_scePsmfPlayerUpdate, "scePsmfPlayerUpdate", 'i', "x", 0, 0 },
	{ 0xA3D81169, Wrap_scePsmfPlayerChangePlayMode, "scePsmfPlayerChangePlayMode", 'x', "xii", 0, 0 },
	{ 0xB8D10C56, Wrap_scePsmfPlayerSelectAudio, "scePsmfPlayerSelectAudio", 'x', "x", 0, 0 },
	{ 0xB9848A74, Wrap_scePsmfPlayerGetAudioData, "scePsmfPlayerGetAudioData", 'i', "xx", 0, 0 },
	{ 0xDF089680, Wrap_scePsmfPlayerGetPsmfInfo, "scePsmfPlayerGetPsmfInfo", 'x', "xxxx", 0, 0 },
	{ 0xE792CD94, Wrap_scePsmfPlayerReleasePsmf, "scePsmfPlayerReleasePsmf", 'i', "x", 0, 0 },
	{ 0xF3EFAA91, Wrap_scePsmfPlayerGetCurrentPlayMode, "scePsmfPlayerGetCurrentPlayMode", 'x', "xxx", 0, 0 },
	{ 0xF8EF08A6, Wrap_scePsmfPlayerGetCurrentStatus, "scePsmfPlayerGetCurrentStatus", 'i', "x", 0, 0 },
	{ 0x2D0E4E0A, Wrap_scePsmfPlayerSetTempBuf, "scePsmfPlayerSetTempBuf", 'i', "xxx", 0, 0 },
	{ 0x76C0F4AE, Wrap_scePsmfPlayerSetPsmfOffset, "scePsmfPlayerSetPsmfOffset", 'i', "xsi", 0, 0 },
	{ 0xA72DB4F9, Wrap_scePsmfPlayerSetPsmfOffsetCB, "scePsmfPlayerSetPsmfOffsetCB", 'i', "xsi", 0, 0 },
	{ 0x340C12CB, NULL, "scePsmfPlayer_340C12CB", '?', "", 0, 0 },
	/* Fake function for PPSSPP's use. */
	{ 0x05B193B7, Wrap___PsmfPlayerFinish, "__PsmfPlayerFinish", 'i', "x", 0, 0 }
};

void Register_scePsmf(void)
{
	RegisterHLEModule("scePsmf", ARRAY_SIZE(scePsmf), scePsmf);
}

void Register_scePsmfPlayer(void)
{
	RegisterHLEModule("scePsmfPlayer", ARRAY_SIZE(scePsmfPlayer), scePsmfPlayer);
}
