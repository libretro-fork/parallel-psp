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

#include <stdlib.h>
#include <string.h>

#include "Common/LogOnce.h"
#include "Core/HW/AudioDecoder.h"

#include <formats/raac.h>
#include <formats/ratrac3.h>
#include <formats/ratrac3p.h>
#include <formats/rmp3.h>

/* The Media Engine decodes AAC-LC, 1024 samples a frame. */
#define AAC_SAMPLES 1024

/* For the frames that can't go straight to where they should: ones with other channels, or not all
 * of them. Nothing in here is kept. One is for the emulation thread, and one for the SAS thread. */
#define SCRATCH_SAMPLES (RATRAC3P_SAMPLES * RATRAC3P_MAX_CHANNELS)
static s16 scratches[2][SCRATCH_SAMPLES];

/* Decoders that were closed, for the next of their kind: games open one for every sound, and making
 * one computes its tables. For the emulation thread. */
#define SPARES 8

typedef struct
{
	void *lib;             /* NULL if there is none */
	int codec;
	int channels;
	int block_align;
	u16 aac_config;
	bool joint_stereo;
} spare_t;

static spare_t spares[SPARES];
static int oldest_spare;

static int min_int(int a, int b)
{
	return a < b ? a : b;
}

static void free_lib(int codec, void *lib)
{
	switch (lib ? codec : 0)
	{
	case PSP_CODEC_AT3:
		ratrac3_free((ratrac3_t *)lib);
		break;
	case PSP_CODEC_AT3PLUS:
		ratrac3p_free((ratrac3p_t *)lib);
		break;
	case PSP_CODEC_MP3:
		free(lib);
		break;
	case PSP_CODEC_AAC:
		raac_close((raac_t *)lib);
		break;
	default:
		break;
	}
}

static bool same_kind(const spare_t *s, const audio_decoder_t *d)
{
	if (!s->lib || s->codec != d->codec)
		return false;
	switch (d->codec)
	{
	case PSP_CODEC_AT3:
		return s->channels == d->channels && s->block_align == d->block_align && s->joint_stereo == d->joint_stereo;
	case PSP_CODEC_AT3PLUS:
		return s->channels == d->channels && s->block_align == d->block_align;
	case PSP_CODEC_AAC:
		return s->aac_config == d->aac_config;
	default:
		return true;
	}
}

/* As good as new, or NULL. */
static void *take_spare(audio_decoder_t *d)
{
	int i;

	for (i = 0; i < SPARES && !same_kind(&spares[i], d); i++)
		;
	if (i == SPARES)
		return NULL;
	d->lib        = spares[i].lib;
	spares[i].lib = NULL;
	audio_decoder_reset(d);
	return d->lib;
}

static void drop_lib(audio_decoder_t *d)
{
	spare_t *s = spares;
	int i;

	if (!d->lib)
		return;
	for (i = 0; i < SPARES && spares[i].lib; i++)
		;
	if (i == SPARES)
	{
		i            = oldest_spare;
		oldest_spare = (oldest_spare + 1) % SPARES;
		free_lib(spares[i].codec, spares[i].lib);
	}
	s              += i;
	s->lib          = d->lib;
	s->codec        = d->codec;
	s->channels     = d->channels;
	s->block_align  = d->block_align;
	s->aac_config   = d->aac_config;
	s->joint_stereo = d->joint_stereo;
	d->lib          = NULL;
}

void audio_decoder_free_spares(void)
{
	int i;

	for (i = 0; i < SPARES; i++)
		free_lib(spares[i].codec, spares[i].lib);
	memset(spares, 0, sizeof(spares));
	oldest_spare = 0;
}

/* Two of the channels, or with one to come out the first of them. */
static void put_samples(s16 *out, int out_channels, const s16 *in, int channels, int left, int right, int count)
{
	int i;

	if (out_channels == 1)
	{
		for (i = 0; i < count; i++)
			out[i] = in[i * channels + left];
		return;
	}
	for (i = 0; i < count; i++)
	{
		out[i * 2]     = in[i * channels + left];
		out[i * 2 + 1] = in[i * channels + right];
	}
}

/* One channel to two, where it is. */
static void double_samples(s16 *out, int count)
{
	while (count--)
	{
		out[count * 2 + 1] = out[count];
		out[count * 2]     = out[count];
	}
}

/* AAC (sceAac, sceAudiocodec). The PSP's is AAC-LC, carried in ADTS frames; a buffer without ADTS
 * framing starts with a raw access unit of the rate and channels the decoder was made for. */

typedef struct
{
	s32 channels;
	u16 config;
	u8 open;
	u8 pad;
} aac_state_t;

static int aac_rate_index(int hz)
{
	static const int rates[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };
	int i;

	for (i = 0; i < 13; i++)
		if (rates[i] == hz)
			return i;
	return 4; /* 44100 */
}

/* config is the AudioSpecificConfig. */
static bool aac_open(audio_decoder_t *d, u16 config)
{
	u64 bits;
	u8 bytes[5];
	raac_t *lib;

	if (d->lib && config == d->aac_config)
		return true;
	drop_lib(d);
	d->aac_config = config;
	if (take_spare(d))
		return true;

	/* With a sync extension saying SBR runs at the core rate, so the decoder stays at the core
	 * rate: the buffers are of the size of an AAC-LC frame. Left unsaid, a 16 to 24 kHz stream would
	 * come out upsampled, twice the samples. */
	bits     = (((u64)config << 21) | (0x2B7u << 10) | (5u << 5) | (1u << 4) | ((config >> 7) & 15u)) << 3;
	bytes[0] = (u8)(bits >> 32);
	bytes[1] = (u8)(bits >> 24);
	bytes[2] = (u8)(bits >> 16);
	bytes[3] = (u8)(bits >> 8);
	bytes[4] = (u8)bits;
	lib      = raac_open(bytes, sizeof(bytes));
	if (lib && raac_frame_len(lib) != AAC_SAMPLES)
	{
		ERROR_LOG(LOG_ME, "AAC: configuration %04x gives %u samples a frame", config, raac_frame_len(lib));
		raac_close(lib);
		lib = NULL;
	}
	if (!lib)
		ERROR_LOG(LOG_ME, "AAC: configuration %04x not decodable", config);
	d->lib = lib;
	return lib != NULL;
}

static bool aac_decode(audio_decoder_t *d, const u8 *in, int size, int *consumed, int out_channels, s16 *out, int *samples, s16 *scratch)
{
	const u8 *payload = in;
	int payload_size  = size;
	int frame_size    = size;
	raac_t *lib;
	int channels;
	int count;
	u16 config;

	if (size >= 7 && in[0] == 0xFF && (in[1] & 0xF6) == 0xF0)
	{
		/* ADTS: the frame says its own configuration and length. */
		const int object_type    = ((in[2] >> 6) & 3) + 1;
		const int rate_index     = (in[2] >> 2) & 15;
		const int channel_config = ((in[2] & 1) << 2) | (in[3] >> 6);
		const int header_size    = (in[1] & 1) ? 7 : 9;

		frame_size = ((in[3] & 3) << 11) | (in[4] << 3) | (in[5] >> 5);
		/* Not all here yet, or not a frame. */
		if (frame_size < header_size || frame_size > size)
			return false;
		config       = (u16)((object_type << 11) | (rate_index << 7) | (channel_config << 3));
		payload      = in + header_size;
		payload_size = frame_size - header_size;
	}
	else
		config = (u16)((2 << 11) | (aac_rate_index(d->sample_rate) << 7) | ((d->channels == 1 ? 1 : 2) << 3));
	if (!aac_open(d, config))
	{
		*consumed = frame_size;
		return false;
	}

	lib   = (raac_t *)d->lib;
	count = raac_decode(lib, payload, (size_t)payload_size);
	/* A raw unit takes what it parses to; one that does not decode is passed over
	 * rather than offered again. */
	if (payload == in && count > 0)
		frame_size = (int)raac_last_size(lib);
	*consumed = frame_size;
	if (count <= 0)
		return false;

	channels = (int)raac_channels(lib);
	if (out && channels <= out_channels)
	{
		raac_copy_s16(lib, 0, count, out);
		if (channels < out_channels)
			double_samples(out, count);
	}
	else if (out)
	{
		/* Past stereo the channels come in ISO order, the centre first: take the front pair. */
		const int left = channels > 2 ? 1 : 0;

		raac_copy_s16(lib, 0, count, scratch);
		put_samples(out, out_channels, scratch, channels, left, left + 1, count);
	}
	*samples = count;
	return true;
}

static size_t aac_state_size(const audio_decoder_t *d)
{
	return sizeof(aac_state_t) + (d->lib ? raac_state_size((const raac_t *)d->lib) : 0);
}

static void aac_save(const audio_decoder_t *d, u8 *data)
{
	aac_state_t header;

	header.channels = d->channels;
	header.config   = d->aac_config;
	header.open     = d->lib != NULL;
	header.pad      = 0;
	memcpy(data, &header, sizeof(header));
	if (d->lib)
		raac_save_state((const raac_t *)d->lib, data + sizeof(header));
}

static bool aac_load(audio_decoder_t *d, const u8 *data, size_t size)
{
	aac_state_t header;

	if (size < sizeof(header))
		return false;
	memcpy(&header, data, sizeof(header));
	d->channels = header.channels;
	if (!header.open)
	{
		drop_lib(d);
		d->aac_config = header.config;
		return size == sizeof(header);
	}
	return aac_open(d, header.config) &&
		raac_load_state((raac_t *)d->lib, data + sizeof(header), size - sizeof(header)) == 0;
}

/* MP3 (sceMp3, sceAudiocodec), a frame at a time: the first frame in the buffer, whatever is ahead of
 * its sync skipped. */

/* Everything but the scratch, which is dead between frames. */
#define MP3_STATE_SIZE offsetof(rmp3dec, scratch)

static bool mp3_decode(audio_decoder_t *d, const u8 *in, int size, int *consumed, int out_channels, s16 *out, int *samples, s16 *scratch)
{
	s16 *pcm = out && out_channels == 2 ? out : scratch;
	rmp3dec_frame_info info;
	int channels;
	int count;

	if (!d->lib)
		return false;
	memset(&info, 0, sizeof(info));
	count = rmp3dec_decode_s16((rmp3dec *)d->lib, in, size, pcm, &info);
	if (info.frame_bytes <= 0)
		return false;
	*consumed = info.frame_bytes;
	channels  = info.channels > 1 ? 2 : 1;
	if (count <= 0)
	{
		/* Junk skipped: taken, nothing out. */
		if (info.hz <= 0)
			return true;
		/* A frame whose bit reservoir starts before the decoder joined the stream: a frame of
		 * silence, so the samples counted and the time played stay what the stream says. */
		count = info.layer == 1 ? 384 : (info.layer == 3 && info.hz < 32000 ? 576 : 1152);
		memset(pcm, 0, (size_t)count * channels * sizeof(s16));
	}

	if (pcm == out)
	{
		if (channels == 1)
			double_samples(out, count);
	}
	else if (out)
		put_samples(out, 1, pcm, channels, 0, 0, count);
	*samples = count;
	return true;
}

/* Atrac3 and Atrac3+.
 * Test case for Atrac3: Mega Man Maverick Hunter X, PSP menu sound */

typedef struct
{
	s32 channels;
	s32 block_align;
	u8 open;
	u8 failed;
	u8 pad[2];
} at3plus_state_t;

/* Where the decoder should put a frame of count samples: out, or scratch if not all of it goes there. */
static s16 *atrac_target(const audio_decoder_t *d, int out_channels, s16 *out, int wanted, int count, s16 *scratch)
{
	return out && d->channels <= out_channels && (wanted == 0 || wanted >= count) ? out : scratch;
}

static bool atrac_put(const audio_decoder_t *d, const s16 *pcm, int out_channels, s16 *out, int wanted, int count, int *samples)
{
	if (wanted != 0)
		count = min_int(wanted, count);
	*samples = count;
	if (pcm == out)
	{
		if (d->channels < out_channels)
			double_samples(out, count);
	}
	/* Mono doubled; more than two channels, the first two. */
	else if (out)
		put_samples(out, out_channels, pcm, d->channels, 0, d->channels > 1 ? 1 : 0, count);
	return true;
}

static bool at3_decode(audio_decoder_t *d, const u8 *in, int size, int *consumed, int out_channels, s16 *out, int wanted, int *samples, s16 *scratch)
{
	const float *planes[2];
	s16 *pcm = atrac_target(d, out_channels, out, wanted, RATRAC3_SAMPLES, scratch);
	int count;

	if (!d->lib)
	{
		WARN_LOG_N_TIMES(codecNotOpen, 5, LOG_ME, "Atrac3: Codec not open, not decoding");
		return false;
	}
	if (size < d->block_align)
	{
		WARN_LOG(LOG_ME, "Atrac3 frame of %d bytes, expected %d", size, d->block_align);
		return false;
	}
	if (out)
		count = ratrac3_decode_s16((ratrac3_t *)d->lib, in, d->block_align, pcm);
	else
		count = ratrac3_decode_planes((ratrac3_t *)d->lib, in, d->block_align, planes);
	/* A bad frame (seen in some unofficial game mods) is passed over rather than offered again: it
	 * would otherwise be decoded over and over. */
	*consumed = count < 0 ? size : d->block_align;
	return count >= 0 && atrac_put(d, pcm, out_channels, out, wanted, count, samples);
}

static bool at3plus_decode(audio_decoder_t *d, const u8 *in, int size, int *consumed, int out_channels, s16 *out, int wanted, int *samples, s16 *scratch)
{
	const float *planes[RATRAC3P_MAX_CHANNELS];
	s16 *pcm;
	int count;

	/* Opened at the first frame, so that audio_decoder_set_channels can take effect; again if the
	 * frames change size, which the decoder is made for. */
	if (!d->lib || size != d->block_align)
	{
		if (d->failed && size == d->block_align)
			return false;
		if (d->lib)
		{
			WARN_LOG(LOG_ME, "Atrac3+ frame of %d bytes, expected %d", size, d->block_align);
			ratrac3p_free((ratrac3p_t *)d->lib);
			d->lib = NULL;
		}
		d->block_align = size;
		/* The spare ones are not for the SAS thread. */
		if (scratch == scratches[0])
			take_spare(d);
		if (!d->lib)
			d->lib = ratrac3p_new(d->channels, size);
		d->failed = !d->lib;
		if (!d->lib)
		{
			ERROR_LOG(LOG_ME, "Failed to open atrac3+ context! (channels=%d blockAlign=%d)", d->channels, size);
			return false;
		}
	}

	pcm = atrac_target(d, out_channels, out, wanted, RATRAC3P_SAMPLES, scratch);
	if (out)
		count = ratrac3p_decode_s16((ratrac3p_t *)d->lib, in, size, pcm);
	else
		count = ratrac3p_decode_planes((ratrac3p_t *)d->lib, in, size, planes);
	*consumed = size;
	return count >= 0 && atrac_put(d, pcm, out_channels, out, wanted, count, samples);
}

/* It opens at its first frame, sized by it, so the state says how it was opened. */
static void at3plus_save(const audio_decoder_t *d, u8 *data)
{
	at3plus_state_t header;

	memset(&header, 0, sizeof(header));
	header.channels    = d->channels;
	header.block_align = d->block_align;
	header.open        = d->lib != NULL;
	header.failed      = d->failed;
	memcpy(data, &header, sizeof(header));
	if (d->lib)
		ratrac3p_save_state((const ratrac3p_t *)d->lib, data + sizeof(header));
}

static bool at3plus_load(audio_decoder_t *d, const u8 *data, size_t size)
{
	at3plus_state_t header;

	if (size < sizeof(header))
		return false;
	memcpy(&header, data, sizeof(header));
	if (header.channels < 1 || header.channels > RATRAC3P_MAX_CHANNELS)
		return false;
	if (d->lib && (!header.open || header.channels != d->channels || header.block_align != d->block_align))
		drop_lib(d);
	d->channels    = header.channels;
	d->block_align = header.block_align;
	d->failed      = header.failed != 0;
	if (!header.open)
		return size == sizeof(header);
	if (!d->lib && !take_spare(d))
		d->lib = ratrac3p_new(d->channels, d->block_align);
	return d->lib && ratrac3p_load_state((ratrac3p_t *)d->lib, data + sizeof(header), size - sizeof(header));
}

/* All of them */

void audio_decoder_open(audio_decoder_t *d, int codec, int sample_rate, int channels, int block_align, bool joint_stereo)
{
	audio_decoder_close(d);
	d->codec        = codec;
	d->sample_rate  = sample_rate;
	d->channels     = channels;
	d->block_align  = block_align;
	d->joint_stereo = joint_stereo;
	switch (codec)
	{
	case PSP_CODEC_AT3:
		if (!take_spare(d))
			d->lib = ratrac3_new(channels, block_align, joint_stereo);
		if (!d->lib)
			ERROR_LOG(LOG_ME, "Failed to open atrac3 context! channels=%d blockAlign=%d joint=%d", channels, block_align, (int)joint_stereo);
		break;
	case PSP_CODEC_AT3PLUS:
		break;
	case PSP_CODEC_MP3:
		if (!take_spare(d))
			d->lib = calloc(1, sizeof(rmp3dec));
		if (d->lib)
		{
			/* Starting over only forgets the header, and all of it is in states. */
			memset(d->lib, 0, MP3_STATE_SIZE);
			rmp3dec_init((rmp3dec *)d->lib);
		}
		break;
	default:
		d->codec = PSP_CODEC_AAC;
		break;
	}
}

void audio_decoder_close(audio_decoder_t *d)
{
	drop_lib(d);
	memset(d, 0, sizeof(*d));
}

void audio_decoder_prepare(audio_decoder_t *d)
{
	if (d->codec == PSP_CODEC_AT3PLUS && !d->lib && !take_spare(d))
		d->lib = ratrac3p_new(d->channels, d->block_align);
}

void audio_decoder_reset(audio_decoder_t *d)
{
	switch (d->lib ? d->codec : 0)
	{
	case PSP_CODEC_AT3:
		ratrac3_reset((ratrac3_t *)d->lib);
		break;
	case PSP_CODEC_AT3PLUS:
		ratrac3p_reset((ratrac3p_t *)d->lib);
		break;
	case PSP_CODEC_MP3:
		rmp3dec_init((rmp3dec *)d->lib);
		break;
	case PSP_CODEC_AAC:
		raac_reset((raac_t *)d->lib);
		break;
	default:
		break;
	}
}

void audio_decoder_set_channels(audio_decoder_t *d, int channels)
{
	/* This can come with every packet: once there is a decoder, it is too late. */
	if (!d->lib && (d->codec == PSP_CODEC_AAC || d->codec == PSP_CODEC_AT3PLUS))
		d->channels = channels;
}

static bool decode(audio_decoder_t *d, const u8 *in, int size, int *consumed, int out_channels, s16 *out, int *samples, s16 *scratch)
{
	const int wanted = samples ? *samples : 0;
	int used         = 0;
	int count        = 0;
	bool result      = false;

	if (in && size > 0)
	{
		switch (d->codec)
		{
		case PSP_CODEC_AT3:
			result = at3_decode(d, in, size, &used, out_channels, out, wanted, &count, scratch);
			break;
		case PSP_CODEC_AT3PLUS:
			result = at3plus_decode(d, in, size, &used, out_channels, out, wanted, &count, scratch);
			break;
		case PSP_CODEC_MP3:
			result = mp3_decode(d, in, size, &used, out_channels, out, &count, scratch);
			break;
		case PSP_CODEC_AAC:
			result = aac_decode(d, in, size, &used, out_channels, out, &count, scratch);
			break;
		default:
			break;
		}
	}
	if (consumed)
		*consumed = used;
	if (samples)
		*samples = count;
	return result;
}

bool audio_decoder_decode(audio_decoder_t *d, const u8 *in, int size, int *consumed, int out_channels, s16 *out, int *samples)
{
	return decode(d, in, size, consumed, out_channels, out, samples, scratches[0]);
}

bool audio_decoder_decode_sas(audio_decoder_t *d, const u8 *in, int size, int *consumed, int out_channels, s16 *out, int *samples)
{
	return decode(d, in, size, consumed, out_channels, out, samples, scratches[1]);
}

static size_t decoder_state_size(const audio_decoder_t *d)
{
	switch (d->codec)
	{
	case PSP_CODEC_AT3:
		return d->lib ? ratrac3_state_size((const ratrac3_t *)d->lib) : 0;
	case PSP_CODEC_AT3PLUS:
		return sizeof(at3plus_state_t) + (d->lib ? ratrac3p_state_size((const ratrac3p_t *)d->lib) : 0);
	case PSP_CODEC_MP3:
		return d->lib ? MP3_STATE_SIZE : 0;
	case PSP_CODEC_AAC:
		return aac_state_size(d);
	default:
		return 0;
	}
}

static void decoder_save(const audio_decoder_t *d, u8 *data)
{
	switch (d->codec)
	{
	case PSP_CODEC_AT3:
		ratrac3_save_state((const ratrac3_t *)d->lib, data);
		break;
	case PSP_CODEC_AT3PLUS:
		at3plus_save(d, data);
		break;
	case PSP_CODEC_MP3:
		memcpy(data, d->lib, MP3_STATE_SIZE);
		break;
	default:
		aac_save(d, data);
		break;
	}
}

static bool decoder_load(audio_decoder_t *d, const u8 *data, size_t size)
{
	switch (d->codec)
	{
	case PSP_CODEC_AT3:
		return d->lib && ratrac3_load_state((ratrac3_t *)d->lib, data, size);
	case PSP_CODEC_AT3PLUS:
		return at3plus_load(d, data, size);
	case PSP_CODEC_MP3:
		if (!d->lib || size != MP3_STATE_SIZE)
			return false;
		memcpy(d->lib, data, size);
		return true;
	case PSP_CODEC_AAC:
		return aac_load(d, data, size);
	default:
		return false;
	}
}

void audio_decoder_state(PointerWrap *p, audio_decoder_t *d)
{
	u32 size = 0;
	u8 *data;

	if (!state_section(p, "AudioDecoderState", 1, 1))
		return;
	if (d && !state_loading(p))
		size = (u32)decoder_state_size(d);
	STATE_DO(p, size);
	data = state_lend(p, size);
	if (data && d && state_loading(p))
	{
		if (!decoder_load(d, data, size))
			audio_decoder_reset(d);
	}
	else if (data && size)
		decoder_save(d, data);
	state_section_end(p, "AudioDecoderState");
}

const char *audio_codec_name(int codec)
{
	static const char *const names[4] = { "AT3+", "AT3", "MP3", "AAC" };

	return audio_codec_is_valid(codec) ? names[codec - PSP_CODEC_AT3PLUS] : "(unk)";
}

bool audio_codec_is_valid(int codec)
{
	return codec >= PSP_CODEC_AT3PLUS && codec <= PSP_CODEC_AAC;
}
