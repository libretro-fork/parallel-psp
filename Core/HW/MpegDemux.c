/* This is a simple version MpegDemux that can get media's audio stream.
 * Thanks to JPCSP project. */

#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Common/LogOnce.h"
#include "Core/HW/MpegDemux.h"

#define PACKET_START_CODE_MASK   0xffffff00
#define PACKET_START_CODE_PREFIX 0x00000100

/* http://dvd.sourceforge.net/dvdinfo/mpeghdrs.html */

#define USER_DATA_START_CODE     0x000001b2
#define PACK_START_CODE          0x000001ba
#define SYSTEM_HEADER_START_CODE 0x000001bb
#define PRIVATE_STREAM_1         0x000001bd
#define PADDING_STREAM           0x000001be
#define PRIVATE_STREAM_2         0x000001bf

/* More than any frame has. */
#define FRAME_BYTES 0x2000

struct mpeg_demux
{
	int index;
	int len;
	int channel;
	int filled;
	u8 *data;               /* right behind this */
	buffer_queue_t audio;
	u8 frame[FRAME_BYTES];  /* for one that wraps around in the queue */
};

mpeg_demux_t *mpeg_demux_new(int size, int offset)
{
	mpeg_demux_t *d = (mpeg_demux_t *)pool_alloc(sizeof(*d) + size);

	if (!d)
		return NULL;
	if (!buffer_queue_init(&d->audio, size))
	{
		pool_free(d);
		return NULL;
	}
	d->data    = (u8 *)(d + 1);
	d->len     = size;
	/* From the stream's own header */
	d->index   = offset > 0 ? (offset < size ? offset : size) : 0;
	d->channel = -1;
	return d;
}

void mpeg_demux_free(mpeg_demux_t *d)
{
	if (!d)
		return;
	buffer_queue_free(&d->audio);
	pool_free(d);
}

void mpeg_demux_state(PointerWrap *p, mpeg_demux_t *d)
{
	const int len = d->len;

	if (!state_section(p, "MpegDemux", 1, 1))
		return;
	STATE_DO(p, d->index);
	STATE_DO(p, d->len);
	STATE_DO(p, d->channel);
	STATE_DO(p, d->filled);
	if (d->len != len || d->index < 0 || d->filled < 0 || d->filled > len)
	{
		d->len    = len;
		d->index  = 0;
		d->filled = 0;
		state_fail(p);
		return;
	}
	state_do(p, d->data, d->len);
	buffer_queue_state(p, &d->audio);
	state_section_end(p, "MpegDemux");
}

bool mpeg_demux_add(mpeg_demux_t *d, const u8 *data, int size)
{
	if (size < 0 || size > d->len - d->filled)
		return false;
	memcpy(d->data + d->filled, data, size);
	d->filled += size;
	return true;
}

int mpeg_demux_space(const mpeg_demux_t *d)
{
	return d->len - d->filled;
}

/* The lengths in a header are only checked against the packet's, not against how much data there is:
 * a crafted stream can claim more than that, so the buffer is guarded here rather than in every
 * caller. */
static int read8(mpeg_demux_t *d)
{
	return d->index < d->len ? d->data[d->index++] : 0;
}

static int read16(mpeg_demux_t *d)
{
	const int high = read8(d);

	return high << 8 | read8(d);
}

/* c is the first byte. */
static s64 read_pts(mpeg_demux_t *d, int c)
{
	const int middle = read16(d) >> 1;
	const int low    = read16(d) >> 1;

	return ((s64)(c & 0x0E) << 29) | (middle << 15) | low;
}

static void skip(mpeg_demux_t *d, int count)
{
	if (count <= 0)
		return;
	d->index = count < d->len - d->index ? d->index + count : d->len;
}

/* Returns what is left of length. */
static int read_pes_header(mpeg_demux_t *d, int length, int start_code, int *channel, s64 *pts)
{
	int c = 0;

	while (length > 0)
	{
		c = read8(d);
		length--;
		if (c != 0xFF)
			break;
	}
	if ((c & 0xC0) == 0x40)
	{
		read8(d);
		c = read8(d);
		length -= 2;
	}
	*pts = 0;
	if ((c & 0xE0) == 0x20)
	{
		*pts = read_pts(d, c);
		length -= 4;
		if ((c & 0x10) != 0)
		{
			skip(d, 5); /* dts */
			length -= 5;
		}
	}
	else if ((c & 0xC0) == 0x80)
	{
		int flags         = read8(d);
		int header_length = read8(d);

		length -= 2;
		length -= header_length;
		if ((flags & 0x80) != 0)
		{
			c    = read8(d);
			*pts = read_pts(d, c);
			header_length -= 5;
			if ((flags & 0x40) != 0)
			{
				skip(d, 5); /* dts */
				header_length -= 5;
			}
		}
		if ((flags & 0x3F) != 0 && header_length == 0)
			flags &= 0xC0;
		if ((flags & 0x01) != 0)
		{
			int ext   = read8(d);
			int count = (ext >> 4) & 0x0B;

			header_length--;
			count += count & 0x09;
			if ((ext & 0x40) != 0 || count > header_length)
				ext = count = 0;
			skip(d, count);
			header_length -= count;
			if ((ext & 0x01) != 0)
			{
				const int ext2_length = read8(d);

				header_length--;
				if ((ext2_length & 0x7F) != 0)
				{
					const int id = read8(d);

					header_length--;
					if ((id & 0x80) == 0)
						start_code = ((start_code & 0xFF) << 8) | id;
				}
			}
		}
		skip(d, header_length);
	}
	if (start_code == PRIVATE_STREAM_1)
	{
		/* PSP audio has additional 3 bytes in header, and some have one more. */
		const int extra = *channel = read8(d);

		length--;
		skip(d, 3);
		length -= 3;
		if (extra >= 0xB0 && extra <= 0xBF)
		{
			skip(d, 1);
			length--;
		}
	}
	return length;
}

static void demux_audio(mpeg_demux_t *d, int start_code, int length)
{
	int channel = d->channel;
	s64 pts;

	length = read_pes_header(d, length, start_code, &channel, &pts);
	if (length > d->len - d->index)
		length = d->len - d->index;
	if (channel == d->channel || d->channel < 0)
	{
		d->channel = channel;
		buffer_queue_push(&d->audio, d->data + d->index, length, pts);
	}
	skip(d, length);
}

static bool skip_pack_header(mpeg_demux_t *d)
{
	int stuffing;

	/* MPEG version / SCR */
	if ((read8(d) & 0xC4) != 0x44)
		return false;
	skip(d, 1);
	if ((read8(d) & 0x04) != 0x04)
		return false;
	skip(d, 1);
	if ((read8(d) & 0x04) != 0x04)
		return false;
	/* SCR_ext */
	if ((read8(d) & 0x01) != 0x01)
		return false;

	/* The mux rate */
	skip(d, 2);
	if ((read8(d) & 3) != 3)
		return false;
	for (stuffing = read8(d) & 7; stuffing > 0; stuffing--)
		if (read8(d) != 0xFF)
			return false;
	return true;
}

void mpeg_demux_set_channel(mpeg_demux_t *d, int channel)
{
	if (d->channel == channel)
		return;
	d->channel = channel;
	buffer_queue_clear(&d->audio);
}

/* Goes back to where a packet that isn't all there starts, or to 0. */
static void step_back(mpeg_demux_t *d, int count)
{
	d->index = d->index > count ? d->index - count : 0;
}

bool mpeg_demux_run(mpeg_demux_t *d, int channel)
{
	bool looks_valid = false;

	mpeg_demux_set_channel(d, channel);
	while (d->index < d->filled)
	{
		u32 start_code = 0xFF;
		int length;

		/* Search for start code */
		while ((start_code & PACKET_START_CODE_MASK) != PACKET_START_CODE_PREFIX && d->index < d->filled)
			start_code = start_code << 8 | read8(d);
		/* Not enough data available yet. */
		if (d->filled - d->index < 16)
		{
			step_back(d, 4);
			break;
		}

		if (start_code == PACK_START_CODE)
		{
			if (skip_pack_header(d))
				looks_valid = true;
			continue;
		}
		if (start_code == USER_DATA_START_CODE)
		{
			/* User data, probably same as queried by sceMpegGetUserdataAu.
			 * Not sure what exactly to do or how much to read.
			 * TODO: implement properly. */
			WARN_LOG_ONCE(mpeguserdata, LOG_ME, "MPEG user data found");
			looks_valid = true;
			continue;
		}
		if (start_code == SYSTEM_HEADER_START_CODE || start_code == PADDING_STREAM || start_code == PRIVATE_STREAM_2)
		{
			length      = read16(d);
			looks_valid = true;
		}
		/* Audio, or video */
		else if (start_code == PRIVATE_STREAM_1 || (start_code >= 0x1E0 && start_code <= 0x1EF))
		{
			length = read16(d);
			/* Check for PES header marker. */
			looks_valid = (d->data[d->index] & 0xC0) == 0x80;
		}
		else
			continue;

		if (d->filled - d->index < length)
		{
			step_back(d, 4 + 2);
			break;
		}
		if (start_code == PRIVATE_STREAM_1)
		{
			demux_audio(d, start_code, length);
			looks_valid = true;
		}
		else
			skip(d, length);
	}

	if (d->index < d->filled)
	{
		d->filled -= d->index;
		memmove(d->data, d->data + d->index, d->filled);
	}
	else
		d->filled = 0;
	d->index = 0;
	return looks_valid;
}

static bool is_header(const u8 *data)
{
	return data[0] == 0x0F && data[1] == 0xD0;
}

/* -1 if there is none. */
static int find_header(const u8 *data, int at, int limit, int frame_size)
{
	/* Most common case: the header can be found at each frame_size */
	const int guess = at + frame_size - 8;

	if (guess >= at && guess < limit - 1 && is_header(data + guess))
		return guess;
	for (; at < limit - 1; at++)
		if (is_header(data + at))
			return at;
	return -1;
}

/* The bytes that start with the next frame, or with garbage in front of it. NULL if it isn't there.
 * size is from its header on. */
static const u8 *front_frame(mpeg_demux_t *d, int *size, int *frame_size, int *code1, int *code2)
{
	const u8 *data = buffer_queue_front(&d->audio, d->frame, FRAME_BYTES, size);
	int offset     = 0;

	if (*size < 4)
		return NULL;
	if (!is_header(data))
	{
		/* If the header is not at the start, try to find it. This can happen during chapter transitions
		 * where garbage data might precede the first valid frame. Scanning prevents a "no data" deadlock
		 * by allowing the demuxer to resync even when the high-level code is just checking for availability. */
		offset = find_header(data, 1, *size, 0);
		if (offset < 0 || *size - offset < 4)
			return NULL;
	}

	*size      -= offset;
	*code1      = data[offset + 2];
	*code2      = data[offset + 3];
	*frame_size = (((*code1 & 0x03) << 8) | (*code2 * 8)) + 0x10;
	return *frame_size > *size ? NULL : data;
}

int mpeg_demux_next_frame(mpeg_demux_t *d, const u8 **frame, int *code1, int *code2, s64 *pts)
{
	int size, frame_size, next;
	const u8 *data = front_frame(d, &size, &frame_size, code1, code2);

	if (!data)
		return 0;
	next = find_header(data, 8, size, frame_size);
	buffer_queue_pop(&d->audio, NULL, next < 0 ? size : next, pts);
	*frame = data + 8;
	return frame_size - 8;
}

bool mpeg_demux_has_frame(mpeg_demux_t *d)
{
	int size, frame_size, code1, code2;

	return front_frame(d, &size, &frame_size, &code1, &code2) != NULL;
}
