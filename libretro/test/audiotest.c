/* The audio decoders, the queue and the demuxer in front of them, the streams of sceMp3 and sceAac, and
 * the files and contexts of sceAtrac, on the files of pspautotests: audiotest <pspautotests/tests/audio> */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rthreads/rthreads.h>

#include "Common/Data/Collections/Pool.h"
#include "Common/LogC.h"
#include "Core/CompatFlags.h"
#include "Core/HLE/AtracBase.h"
#include "Core/HLE/KernelC.h"
#include "Core/HW/AudioStream.h"
#include "Core/HW/MpegDemux.h"
#include "Core/MemMapC.h"

#define STATE_BYTES (1 << 20)
#include "statestub.h"

#define RAM    0x08000000u
#define BUF    0x08900000u
#define PCM    0x08910000u
#define OUT    0x08920000u
#define FRAMES 120
#define SAMPLES 2048
#define CONTEXT 0x08980000u
#define STREAM  0x08c00000u

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL: audiotest: line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }
bool should_log_n_times(const char *identifier, int n) { (void)identifier; (void)n; return false; }

u8 *g_memBase;
u32 g_MemorySize = 0x02000000;
u32 g_UserPartitionSize;
u32 g_ppgeAtlasFakeSize;
retro_atomic_int_t g_videoMemoryPending;
bool ResolveVideoMemory(u32 address, u32 size) { (void)address; (void)size; return true; }
u8 *GetPointerWriteRangeOrException(u32 address, u32 size) { return IsValidRange(address, size) ? GetPointerWriteUnchecked(address) : NULL; }
void WriteOrException_U32(u32 data, u32 address) { WriteUnchecked_U32(data, address); }

static u32 seed = 1;
static u32 next_random(void)
{
	seed ^= seed << 13;
	seed ^= seed >> 17;
	return seed ^= seed << 5;
}

static u8 *read_file(const char *dir, const char *name, int *size)
{
	char path[1024];
	u8 *data = NULL;
	FILE *f;

	sprintf(path, "%.900s/%s", dir, name);
	f = fopen(path, "rb");
	if (f)
	{
		fseek(f, 0, SEEK_END);
		*size = (int)ftell(f);
		rewind(f);
		data = (u8 *)malloc(*size);
		if (fread(data, 1, *size, f) != (size_t)*size)
			*size = 0;
		fclose(f);
	}
	CHECK(data != NULL);
	return data;
}

/* Decoders */

typedef struct
{
	int codec, rate, channels, block;
	bool joint;
	const u8 *data;
	int size;
} source_t;

static void open_source(audio_decoder_t *d, const source_t *s)
{
	memset(d, 0, sizeof(*d));
	audio_decoder_open(d, s->codec, s->rate, s->channels, s->block, s->joint);
}

/* The frame at *at, which goes on to the next one. The number of samples, 0 at the end. out is right in
 * front of memory that is not to be written. */
static int next_frame(audio_decoder_t *d, const source_t *s, int *at, int out_channels, s16 *out, int wanted)
{
	const int left = s->size - *at;
	const int size = s->block ? s->block : left;
	int samples    = wanted;
	int used       = 0;

	if (left <= 0 || size > left)
		return 0;
	if (!audio_decoder_decode(d, s->data + *at, size, &used, out_channels, out, &samples) && !used)
		return 0;
	*at += used;
	return samples;
}

/* What a RIFF of Atrac3 or Atrac3+ says. */
static bool parse_riff(source_t *s)
{
	int at = 12;

	while (at + 8 <= s->size)
	{
		const u8 *chunk = s->data + at;
		const int size  = chunk[4] | chunk[5] << 8 | chunk[6] << 16;

		if (!memcmp(chunk, "fmt ", 4))
		{
			s->codec    = (chunk[8] | chunk[9] << 8) == 0x270 ? PSP_CODEC_AT3 : PSP_CODEC_AT3PLUS;
			s->channels = chunk[10];
			s->rate     = chunk[12] | chunk[13] << 8;
			s->block    = chunk[20] | chunk[21] << 8;
			s->joint    = s->codec == PSP_CODEC_AT3 && chunk[8 + 18 + 6] == 1;
			/* As sceAtrac has it: one channel, whatever it says */
			if (s->codec == PSP_CODEC_AT3 && s->block == 0xC0 && !s->joint)
				s->channels = 1;
		}
		else if (!memcmp(chunk, "data", 4))
		{
			s->data += at + 8;
			s->size  = size < s->size - at - 8 ? size : s->size - at - 8;
			return s->block > 0;
		}
		at += 8 + size;
	}
	return false;
}

static void test_decoder(const char *dir, const char *name, int codec)
{
	static s16 ref[FRAMES][SAMPLES * 2];
	static int count[FRAMES], where[FRAMES + 1];
	static s16 mono[SAMPLES];
	audio_decoder_t d, loaded, fresh;
	source_t s;
	int frames, i, k, at;
	int fresh_same = 0;
	const int before = failures;
	u8 *file;
	s16 *out;

	memset(&s, 0, sizeof(s));
	s.codec    = codec;
	s.rate     = 44100;
	s.channels = 2;
	file = read_file(dir, name, &s.size);
	if (!file)
		return;
	s.data = file;
	if (!codec)
		CHECK(parse_riff(&s));

	open_source(&d, &s);
	for (frames = 0, at = 0; frames < FRAMES; frames++)
	{
		where[frames] = at;
		count[frames] = next_frame(&d, &s, &at, 2, ref[frames], 0);
		if (!count[frames])
			break;
	}
	where[frames] = at;
	audio_decoder_close(&d);
	CHECK(frames > 10);
	if (!frames)
	{
		free(file);
		return;
	}

	/* On from a state at any frame, as if nothing had happened. */
	open_source(&d, &s);
	for (k = 0, at = 0; k < frames; k++)
	{
		int from = at;

		loading   = false;
		state_bad = false;
		state_at  = 0;
		audio_decoder_state(NULL, &d);
		state_size = state_at;
		open_source(&loaded, &s);
		loading  = true;
		state_at = 0;
		audio_decoder_state(NULL, &loaded);
		CHECK(!state_bad && state_at == state_size);
		for (i = k; i < frames && i < k + 3; i++)
		{
			out = (s16 *)malloc(count[i] * 4);
			CHECK(next_frame(&loaded, &s, &from, 2, out, 0) == count[i] && !memcmp(out, ref[i], count[i] * 4));
			free(out);
		}
		audio_decoder_close(&loaded);

		/* One that is cut off, or of another decoder, leaves one that starts over. */
		open_source(&loaded, &s);
		state_size -= 1 + next_random() % 40;
		state_at    = 0;
		audio_decoder_state(NULL, &loaded);
		CHECK(state_bad);
		state_bad = false;
		audio_decoder_close(&loaded);
		open_source(&fresh, &s);
		out  = (s16 *)malloc(SAMPLES * 4);
		from = at;
		if (k && next_frame(&fresh, &s, &from, 2, out, 0) == count[k] && !memcmp(out, ref[k], count[k] * 4))
			fresh_same++;
		free(out);
		audio_decoder_close(&fresh);

		out = (s16 *)malloc(count[k] * 4);
		CHECK(next_frame(&d, &s, &at, 2, out, 0) == count[k] && at == where[k + 1]);
		free(out);
	}
	/* The state is what makes the difference. */
	CHECK(fresh_same < frames / 3);

	/* The left channel, frames that nobody hears, and the start of one. */
	audio_decoder_reset(&d);
	for (k = 0, at = 0; k < frames; k++)
	{
		if (k % 3 == 2 || (k % 3 == 1 && !s.block))
			CHECK(next_frame(&d, &s, &at, 2, NULL, 0) == count[k]);
		else if (k % 3 == 1)
		{
			out = (s16 *)malloc(100 * 4);
			CHECK(next_frame(&d, &s, &at, 2, out, 100) == 100 && !memcmp(out, ref[k], 100 * 4));
			free(out);
		}
		else
		{
			out = (s16 *)malloc(count[k] * 2);
			CHECK(next_frame(&d, &s, &at, 1, out, 0) == count[k]);
			for (i = 0; i < count[k]; i++)
				mono[i] = ref[k][i * 2];
			CHECK(!memcmp(out, mono, count[k] * 2));
			free(out);
		}
	}
	/* Garbage */
	for (k = 0; k < 200; k++)
	{
		static u8 junk[4096];
		static s16 pcm[SAMPLES * 2];
		const int size = s.block ? s.block : 1 + (int)(next_random() % sizeof(junk));
		int used, samples = 0;

		at = where[next_random() % frames];
		memcpy(junk, s.data + at, size < s.size - at ? size : s.size - at);
		for (i = next_random() % 20; i >= 0; i--)
			junk[next_random() % size] = (u8)next_random();
		audio_decoder_decode(&d, junk, size, &used, 2, pcm, &samples);
		CHECK(used >= 0 && used <= size && samples <= SAMPLES);
	}
	audio_decoder_close(&d);

	/* A decoder that was closed is taken again, and is as good as new. */
	{
		const void *lib;

		open_source(&d, &s);
		at = 0;
		next_frame(&d, &s, &at, 2, ref[FRAMES - 1], 0);
		lib = d.lib;
		audio_decoder_close(&d);
		open_source(&d, &s);
		for (k = 0, at = 0; k < frames && k < FRAMES - 1; k++)
		{
			out = (s16 *)malloc(count[k] * 4);
			CHECK(next_frame(&d, &s, &at, 2, out, 0) == count[k] && !memcmp(out, ref[k], count[k] * 4));
			free(out);
		}
		CHECK(lib && d.lib == lib);
		audio_decoder_close(&d);
	}
	free(file);
	printf("%s: %d frames%s\n", name, frames, failures == before ? "" : ", FAIL");
}

/* The queue, against one that is simple. */
static void test_queue(void)
{
	static u8 bytes[1 << 20];
	static s64 stamps[1 << 20];
	buffer_queue_t q, loaded;
	int head = 0, tail = 0;
	int i, k;

	CHECK(buffer_queue_init(&q, 1000));
	for (i = 0; i < 6000 && tail < (1 << 20) - 2000; i++)
	{
		const int size = next_random() % 400;
		u8 *data       = (u8 *)malloc(size + 1);

		if (next_random() % 2)
		{
			const s64 pts = next_random() % 3 && size ? (s64)i + 1 : 0;
			const bool fits = tail - head + size <= 1000;

			for (k = 0; k < size; k++)
				data[k] = (u8)next_random();
			CHECK(buffer_queue_push(&q, data, size, pts) == fits);
			if (fits)
			{
				memcpy(bytes + tail, data, size);
				stamps[tail] = pts;
				memset(stamps + tail + 1, 0, size * sizeof(*stamps));
				tail += size;
			}
		}
		else
		{
			u8 *spare      = (u8 *)malloc(size + 1);
			const int want = size < tail - head ? size : tail - head;
			s64 pts        = 0, expected = 0;
			const u8 *front;
			int got;

			front = buffer_queue_front(&q, spare, size, &got);
			CHECK(got == want && !memcmp(front, bytes + head, want));
			CHECK(buffer_queue_peek(&q, data, size) == want && !memcmp(data, bytes + head, want));
			for (k = 0; k < want && !expected; k++)
				expected = stamps[head + k];
			memset(data, 0, size);
			CHECK(buffer_queue_pop(&q, next_random() % 2 ? data : NULL, size, &pts) == want && pts == expected);
			head += want;
			free(spare);
		}
		CHECK(q.filled == tail - head);
		free(data);
	}

	/* A state goes into one of another size, and none of its parts into any. */
	loading   = false;
	state_bad = false;
	state_at  = 0;
	buffer_queue_state(NULL, &q);
	state_size = state_at;
	loading    = true;
	for (k = (int)state_size; k >= 0; k -= k > 200 ? 37 : 1)
	{
		u8 a[1000], b[1000];

		CHECK(buffer_queue_init(&loaded, 10));
		state_size = k;
		state_at   = 0;
		state_bad  = false;
		buffer_queue_state(NULL, &loaded);
		if ((size_t)k == state_at && !state_bad)
		{
			CHECK(buffer_queue_peek(&loaded, a, 1000) == buffer_queue_peek(&q, b, 1000) && !memcmp(a, b, q.filled));
			CHECK(loaded.mark_count == q.mark_count);
		}
		else
			CHECK(state_bad && loaded.filled == 0);
		buffer_queue_free(&loaded);
	}
	state_bad = false;
	buffer_queue_free(&q);
}

/* Audio packets of a program stream, some of them not quite. */
static void test_demux(void)
{
	int round;

	for (round = 0; round < 300; round++)
	{
		mpeg_demux_t *d = mpeg_demux_new(8192, round ? -(int)(next_random() % 5000) : 0);
		int wrong       = 0;
		int frames      = 0;
		int i, k;

		for (i = 0; i < 40; i++)
		{
			u8 packet[1000];
			const u8 *frame;
			int code1, code2, size, at;
			s64 pts = 0;

			memset(packet, i, sizeof(packet));
			at = 0;
			packet[at++] = 0; packet[at++] = 0; packet[at++] = 1; packet[at++] = 0xBD;
			at += 2;
			packet[at++] = 0x81; packet[at++] = 0x80; packet[at++] = 5;
			packet[at++] = 0x21; packet[at++] = 0; packet[at++] = 1;
			packet[at++] = 0; packet[at++] = (u8)(2 * i + 3);
			packet[at++] = 0; packet[at++] = 0; packet[at++] = 0; packet[at++] = 0;
			packet[at++] = 0x0F; packet[at++] = 0xD0; packet[at++] = 0x28; packet[at++] = 0x2E;
			at += 0x178 + 8 - 4;
			packet[4] = (u8)((at - 6) >> 8);
			packet[5] = (u8)(at - 6);
			if (round && next_random() % 3 == 0)
			{
				packet[next_random() % (next_random() % 2 ? 30 : at)] = (u8)next_random();
				wrong++;
			}
			mpeg_demux_add(d, packet, at);
			/* So that what comes last is looked at */
			memset(packet, 0, 16);
			if (i == 39)
				mpeg_demux_add(d, packet, 16);
			mpeg_demux_run(d, 0);
			while ((size = mpeg_demux_next_frame(d, &frame, &code1, &code2, &pts)) != 0)
			{
				int sum = 0;

				/* All of it has to be there. */
				for (k = 0; k < size; k++)
					sum += frame[k] ^ frame[0];
				if (!wrong)
					CHECK(size == 0x178 && code1 == 0x28 && code2 == 0x2E && sum == 0 && frame[0] == frames - (frames > i) && pts == frame[0] + 1);
				frames++;
			}
			CHECK(!mpeg_demux_has_frame(d));
		}
		CHECK(wrong || frames == 40);
		mpeg_demux_free(d);
	}
}

/* A game that plays a file, and gets what is in it. */
static void test_stream(const char *dir, const char *name, int codec)
{
	static s16 ref[SAMPLES * 2];
	audio_stream_t *list = NULL;
	audio_stream_t *s;
	audio_decoder_t d;
	source_t source;
	u8 *file;
	int frames = 0, at = 0, ended = 0;

	memset(&source, 0, sizeof(source));
	source.codec    = codec;
	source.rate     = 44100;
	source.channels = 2;
	file = read_file(dir, name, &source.size);
	if (!file)
		return;
	source.data = file;
	if (source.size > 40000)
		source.size = 40000;
	open_source(&d, &source);

	audio_stream_add(&list, 7, codec);
	audio_stream_add(&list, 3, PSP_CODEC_MP3);
	audio_stream_add(&list, 9, PSP_CODEC_AAC);
	s = audio_stream_add(&list, 7, codec);
	CHECK(list->id == 3 && list->next == s && s->next->id == 9 && !s->next->next);
	s->end      = source.size;
	s->buf      = BUF;
	s->buf_size = 8192;
	s->pcm      = PCM;
	s->pcm_size = 9216;
	s->loops    = 0;
	while (ended < 2)
	{
		const u32 address = PCM + (frames & 1) * 4608;
		u32 bytes;
		int count;

		while (audio_stream_needed(s) > 0)
		{
			int size, pos;

			audio_stream_get_info(s, OUT, OUT + 4, OUT + 8);
			size = ReadUnchecked_U32(OUT + 4);
			pos  = ReadUnchecked_U32(OUT + 8);
			CHECK(size > 0 && ReadUnchecked_U32(OUT) >= BUF && ReadUnchecked_U32(OUT) + size <= BUF + 8192);
			if (size > source.size - pos)
				size = source.size - pos;
			MemcpyToGuestUnchecked(ReadUnchecked_U32(OUT), file + pos, size);
			audio_stream_added(s, size);
		}
		/* All of them through a state now and then */
		if (frames % 10 == 5)
		{
			state_bad = false;
			state_at  = 0;
			loading   = false;
			audio_stream_list_state(NULL, &list);
			state_size = state_at;
			state_at   = 0;
			loading    = true;
			audio_stream_list_state(NULL, &list);
			CHECK(!state_bad && state_at == state_size);
			s = audio_stream_find(list, 7);
			if (!s)
				break;
		}
		bytes = audio_stream_decode(s, OUT);
		CHECK(ReadUnchecked_U32(OUT) == address);
		count = next_frame(&d, &source, &at, 2, ref, 0);
		if (count)
			CHECK(bytes == (u32)count * 4 && !memcmp(GetPointerUnchecked(address), ref, bytes));
		else
			ended++;
		frames++;
	}
	CHECK(frames > 20);
	CHECK(audio_stream_remove(&list, 7) && !audio_stream_remove(&list, 7) && !audio_stream_find(list, 7));
	audio_stream_clear(&list);
	CHECK(!list);
	audio_decoder_close(&d);
	free(file);
}

/* sceAtrac */

BlockAllocator kernelMemory;
const CompatFlags *psp_compat_flags(void) { static CompatFlags flags; return &flags; }
const u8 *GetPointerRangeOrException(u32 address, u32 size) { return IsValidRange(address, size) ? GetPointerUnchecked(address) : NULL; }
bool IsAtrac3StreamJointStereo(int codec, int bytes, int channels) { (void)codec; (void)bytes; (void)channels; return false; }
u32 block_alloc(BlockAllocator *b, u32 *size, bool from_top, const char *tag) { (void)b; (void)size; (void)from_top; (void)tag; return CONTEXT; }
bool block_free(BlockAllocator *b, u32 position) { (void)b; (void)position; return true; }
void atrac_open_decoder(atrac_t *a, int codec, int frame_bytes, int channels, bool joint_stereo)
{
	audio_decoder_open(&a->decoder, codec, 44100, channels, frame_bytes, joint_stereo);
}

/* All of the readers of a header, with nothing to read behind it */
static int parse_all(const u8 *data, u32 size, u32 file_size, bool aa3)
{
	u8 *copy = (u8 *)malloc(size ? size : 1);
	const char *error;
	atrac_track_t track;
	atrac_info_t info;
	int result;

	memcpy(copy, data, size);
	if (aa3)
	{
		result = atrac_analyze_aa3(copy, size, file_size, &track, &error);
		atrac_parse_aa3(copy, size, file_size, &info);
	}
	else
	{
		result = atrac_analyze_riff(copy, size, size, &track, &error);
		atrac_parse_riff(copy, size, &info);
	}
	free(copy);
	return result;
}

static void test_headers(const char *dir)
{
	u8 aa3[256];
	u8 riff[256];
	int size = 0;
	u8 *file = read_file(dir, "atrac/sample.at3", &size);
	u32 at;
	int i;

	if (!file)
		return;
	CHECK(parse_all(file, size, 0, false) == 0);
	for (at = 0; at < 256; at++)
		parse_all(file, at, 0, false);
	/* A chunk whose size wraps around to the chunk itself: this never ended. */
	for (at = 12; at + 8 < 96; at += 4)
	{
		memcpy(riff, file, sizeof(riff));
		memset(riff + at, 0xFF, 8);
		riff[at + 4] = 0xF8;
		parse_all(riff, sizeof(riff), 0, false);
	}
	for (i = 0; i < 100000; i++)
	{
		memcpy(riff, file, sizeof(riff));
		for (at = next_random() % 4 + 1; at > 0; at--)
			riff[12 + next_random() % 100] = next_random() % 3 ? (u8)next_random() : 0xFF;
		parse_all(riff, next_random() % sizeof(riff), 0, false);
	}
	free(file);

	memset(aa3, 0, sizeof(aa3));
	memcpy(aa3, "ea3\3", 4);
	memcpy(aa3 + 10, "EA3\2\0\x60\xFF\xFF", 8);
	aa3[10 + 32] = 1;
	aa3[10 + 34] = 0x28;
	aa3[10 + 35] = 0x5C;
	CHECK(parse_all(aa3, sizeof(aa3), 40000, true) == 0);
	for (at = 0; at < sizeof(aa3); at++)
		parse_all(aa3, at, 40000, true);
	/* Atrac3 with no bytes in a frame: this divided by them. */
	aa3[10 + 32] = 0;
	aa3[10 + 34] = 0x20;
	aa3[10 + 35] = 0;
	CHECK(parse_all(aa3, sizeof(aa3), 40000, true) != 0);
}

static void atrac_through_state(atrac_t *a)
{
	PointerWrap *p = NULL;

	state_bad = false;
	state_at  = 0;
	loading   = false;
	a->ops->state(p, a);
	state_size = state_at;
	state_at   = 0;
	loading    = true;
	a->ops->state(p, a);
	CHECK(!state_bad && state_at == state_size);
}

static atrac_t *open_atrac(int version, const atrac_track_t *track)
{
	MemsetGuest(CONTEXT, 0, sizeof(SceAtracContext));
	return version == 1 ? atrac1_new(0, track->codec) : atrac2_new(CONTEXT, track->codec);
}

/* Decodes a file with a buffer of the size. The samples of all of it, and how many there are. */
static int play_atrac(int version, const u8 *file, u32 size, u32 buffer_size, s16 *pcm, int max)
{
	atrac_track_t track;
	atrac_source_t source;
	const char *error;
	atrac_t *a;
	int total  = 0;
	int finish = 0;
	int frames = 0;

	memset(&source, 0, sizeof(source));
	source.buffer       = STREAM;
	source.read_size    = buffer_size;
	source.buffer_size  = buffer_size;
	source.out_channels = 2;
	MemcpyToGuestUnchecked(STREAM, file, buffer_size);
	CHECK(atrac_analyze_riff(GetPointerUnchecked(STREAM), buffer_size, buffer_size, &track, &error) == 0);
	a = open_atrac(version, &track);
	CHECK(a->ops->set_data(a, &track, &source) == 0);
	while (!finish && total + SAMPLES <= max)
	{
		/* At the end of the memory that it may write to */
		s16 *out    = (s16 *)malloc(SAMPLES * 2 * sizeof(s16));
		int samples = 0;
		int remains = 0;
		u32 address, writable, offset;

		a->ops->refresh(a);
		if (buffer_size < size)
		{
			a->ops->stream_info(a, &address, &writable, &offset);
			if (writable > size - offset)
				writable = size - offset;
			if (writable)
			{
				MemcpyToGuestUnchecked(address, file + offset, writable);
				CHECK(a->ops->add_data(a, writable) == 0);
			}
		}
		if (a->ops->decode(a, out, OUT, &samples, &finish, &remains) != 0)
		{
			free(out);
			break;
		}
		memcpy(pcm + total * 2, out, samples * 2 * sizeof(s16));
		total += samples;
		free(out);
		if (++frames % 16 == 5)
			atrac_through_state(a);
	}
	CHECK(finish);
	CHECK(total == track.end_sample + 1);
	a->ops->free(a);
	return total;
}

static void test_atrac(const char *dir, const char *name)
{
	int size = 0;
	u8 *file = read_file(dir, name, &size);
	s16 *all, *some;
	int version;

	if (!file)
		return;
	all  = (s16 *)malloc(400000 * sizeof(s16) * 2);
	some = (s16 *)malloc(400000 * sizeof(s16) * 2);
	for (version = 1; version <= 2; version++)
	{
		const int total = play_atrac(version, file, size, size, all, 400000);

		/* The same in pieces */
		CHECK(play_atrac(version, file, size, size / 3, some, 400000) == total);
		CHECK(!memcmp(all, some, total * 2 * sizeof(s16)));
	}
	free(all);
	free(some);
	free(file);
}

/* As a voice of sceSas. The older one never said how much it had decoded, which ended the voice. */
static void test_atrac_voice(const char *dir)
{
	int size = 0;
	u8 *file = read_file(dir, "atrac/test_mono.at3", &size);
	int version;

	if (!file)
		return;
	for (version = 1; version <= 2; version++)
	{
		atrac_track_t track;
		atrac_source_t source;
		const char *error;
		atrac_t *a;
		int total  = 0;
		int finish = 0;
		int i;

		memset(&source, 0, sizeof(source));
		source.buffer       = STREAM;
		source.read_size    = size;
		source.buffer_size  = size;
		source.out_channels = 2;
		MemcpyToGuestUnchecked(STREAM, file, size);
		CHECK(atrac_analyze_riff(GetPointerUnchecked(STREAM), size, size, &track, &error) == 0);
		a = open_atrac(version, &track);
		CHECK(a->ops->set_data(a, &track, &source) == 0);
		if (version == 2)
		{
			/* What a game has to do to the context */
			SceAtracIdInfo *info = &GUEST_PTR(SceAtracContext, CONTEXT)->info;

			info->state        = ATRAC_STATUS_FOR_SCESAS;
			info->buffer      += info->streamOff;
			info->secondBuffer = 0xFFFFFFFF;
		}
		a->ops->sas_start(a);
		for (i = 0; i < 1000 && !finish; i++)
		{
			s16 out[SAMPLES];
			int samples = 0;

			a->ops->sas_decode(a, out, &samples, &finish);
			total += samples;
			if (samples == 0)
				break;
		}
		CHECK(total > track.end_sample - 2048);
		a->ops->free(a);
	}
	free(file);
}

/* A voice that is decoded on the SAS thread, while the emulation thread decodes as well: neither is to
 * hear the other. */

typedef struct
{
	const source_t *s;
	audio_decoder_t d;
	bool sas;
	u64 hash;
} playing_t;

static void play(void *arg)
{
	playing_t *play = (playing_t *)arg;
	s16 out[SAMPLES];
	int round, at, i;

	play->hash = 0;
	for (round = 0; round < 8; round++)
	{
		audio_decoder_reset(&play->d);
		for (at = 0; at + play->s->block <= play->s->size; at += play->s->block)
		{
			int samples = 0;

			(play->sas ? audio_decoder_decode_sas : audio_decoder_decode)(&play->d, play->s->data + at, play->s->block, NULL, 1, out, &samples);
			for (i = 0; i < samples; i++)
				play->hash = play->hash * 31 + (u16)out[i];
		}
	}
}

static void test_sas_thread(const char *dir)
{
	source_t s;
	playing_t here, there;
	sthread_t *thread;
	u64 right;
	u8 *file;

	memset(&s, 0, sizeof(s));
	file = read_file(dir, "atrac/sample.at3", &s.size);
	if (!file)
		return;
	s.data = file;
	CHECK(parse_riff(&s) && s.channels == 2);
	here.s    = there.s = &s;
	here.sas  = false;
	there.sas = true;
	/* Opened and closed here: what is kept of them is not for the other thread. */
	open_source(&here.d, &s);
	open_source(&there.d, &s);
	play(&here);
	right = here.hash;
	thread = sthread_create(play, &there);
	play(&here);
	sthread_join(thread);
	CHECK(right && here.hash == right && there.hash == right);
	audio_decoder_close(&here.d);
	audio_decoder_close(&there.d);
	free(file);
}

int main(int argc, char **argv)
{
	const char *dir = argc > 1 ? argv[1] : "pspautotests/tests/audio";
	u8 *ram         = (u8 *)calloc(1, g_MemorySize);

	setvbuf(stdout, NULL, _IONBF, 0);
	g_memBase = ram - RAM;
	test_decoder(dir, "audiocodec/aac_64k.aac", PSP_CODEC_AAC);
	test_decoder(dir, "audiocodec/aac_128k.aac", PSP_CODEC_AAC);
	test_decoder(dir, "audiocodec/aac_192k.aac", PSP_CODEC_AAC);
	test_decoder(dir, "audiocodec/mp3_128k.mp3", PSP_CODEC_MP3);
	test_decoder(dir, "audiocodec/mp3_mono_64k.mp3", PSP_CODEC_MP3);
	test_decoder(dir, "audiocodec/mp3_22khz_32k.mp3", PSP_CODEC_MP3);
	test_decoder(dir, "atrac/sample.at3", 0);
	test_decoder(dir, "atrac/test_mono.at3", 0);
	test_decoder(dir, "atrac/atrac3_c0_mono.at3", 0);
	test_queue();
	test_demux();
	test_stream(dir, "audiocodec/mp3_128k.mp3", PSP_CODEC_MP3);
	test_stream(dir, "audiocodec/aac_64k.aac", PSP_CODEC_AAC);
	test_headers(dir);
	test_atrac(dir, "atrac/sample.at3");
	test_atrac(dir, "atrac/test_mono.at3");
	test_atrac_voice(dir);
	test_sas_thread(dir);
	audio_decoder_free_spares();
	pool_release();
	free(ram);
	printf("audiotest: %d failures\n", failures);
	return failures ? 1 : 0;
}
