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

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/MediaEngineC.h"
#include "Core/HLE/sceAudiocodec.h"
#include "Core/HLE/scePower.h"
#include "Core/HW/AudioDecoder.h"

/* Following kaien_fr's sample code https://github.com/hrydgard/ppsspp/issues/5620#issuecomment-37086024
 * Should probably store the EDRAM get/release status somewhere within here, etc. */

typedef struct
{
	u32 address;       /* of the game's context */
	/* The Atrac3+ frame size the decoder was made for. mpeg.prx doesn't put the frame size in the
	 * context, and at init time the input buffer is still empty, so for that path we only learn it
	 * from the first frame - at which point the decoder has to be rebuilt to match. */
	int at3plus_bytes;
	/* How many more successfully decoded frames will produce no output (see the notes on Atrac3+
	 * below). */
	int priming;
	audio_decoder_t decoder;
} context_t;

/* The current playing audios, by address. */
static context_t *contexts;
static int context_count;
static int context_capacity;

static bool old_state_loaded;

/* Games allocate this structure and the ME writes into it, so every offset is load-bearing. */
#define CHECK_OFFSET(name, field, offset) \
	typedef char check_##name[offsetof(SceAudiocodecCodec, field) == offset ? 1 : -1]
typedef char check_size[sizeof(SceAudiocodecCodec) == 128 ? 1 : -1];
CHECK_OFFSET(in_buf, inBuf, 0x18);
CHECK_OFFSET(out_buf, outBuf, 0x20);
CHECK_OFFSET(fmt, fmt, 0x28);
CHECK_OFFSET(related, fmt.at3.at3Related, 0x30);
CHECK_OFFSET(version, fmt.mp3.version, 0x38);
CHECK_OFFSET(bitrate, fmt.mp3.bitrateIndex, 0x44);
CHECK_OFFSET(rate, fmt.mp3.sampleRateIndex, 0x48);
CHECK_OFFSET(channels, fmt.mp3.channelConfig, 0x54);
CHECK_OFFSET(alloc_mem, allocMem, 0x68);

/* Notes on the codec-specific fields, from watching games and from reading the firmware modules
 * that drive this interface (avcodec.prx, libatrac3plus.prx, libmp3.prx). See the union in
 * sceAudiocodec.h for the layout.
 *
 * A general point worth knowing: the hardware never needs an exact input frame size here. The
 * only thing sceAudiocodecDecode does with the size is a cache writeback over inBuf before
 * handing the frame to the ME, so every "size" the firmware computes or stores is an upper
 * bound. */

/* Atrac3+ (0x1000) frame sizes, and control bytes
 *
 * Bitrate    Frame Size    Byte 1     Byte 2  Channels
 * -----------------------------------------------------
 * 48kbps     0x118           0x24       0x22     1
 * 64kbps     0x178           0x28       0x2e     2
 * 96kbps?    0x230           0x28       0x45     2
 * 128kbps    0x2E8           0x28       0x5c     2
 *
 * The frame size is ((byte 1 & 3) << 8 | byte 2) * 8 + 8, and the channel count is bits 2-4 of
 * byte 1 (AtracTrack checks the same bits). The 0x0FD0-sync header on PSMF frames carries the same
 * two bytes. On hardware (pspautotests audio/audiocodec), a header claiming byte 1 = 0x29 made the
 * decoder read 0x800 bytes more, so the two low bits of byte 1 really are size bits; a context of
 * 28 5c on a 28 2e stream decodes fine and reports 744 bytes read, since the decoder only reads
 * what the frame needs; 28 22 (too small) fails with err 0x214; and byte 1 = 0x20 (no channels)
 * fails Init with err 0x202.
 *
 * at3Related (0x30) says whether frames carry that 8-byte header. mpeg.prx sets it and passes
 * headered frames, libatrac3plus.prx clears it and strips the header. With it set, a frame without
 * the 0F D0 sync fails with err 0x211, and one whose header disagrees with the context's channel
 * count with err 0x213; with it clear, a header is taken for audio data, which fails to decode.
 *
 * Bitstream errors are 0x20a or 0x208 (junk and zeros give 0x20a; a real frame read from 4 bytes
 * in can parse further and give 0x208). Neither is sticky: the next good frame decodes normally.
 * Every failure returns SCE_AVCODEC_ERROR_INVALID_DATA with 0 bytes read and written.
 *
 * The first frame decoded successfully produces no output (dstBytesWritten 0); from then on
 * frame n gives the samples ffmpeg's decoder gives for frame n, so it's dropped, not delayed.
 * AAC drops two frames the same way. Atrac3 and MP3 drop none. */

/* Atrac3 (0x1001)
 *
 * The Media Engine only ever sees the first 0x68 bytes of this structure - me_wrapper.prx does
 * sceKernelDcacheWritebackInvalidateRange(ctx, 0x68) before handing it over, and avcodec.prx
 * validates the same range.
 *
 * The parameter at 0x28 (a word) selects the frame layout. libatrac3plus.prx's SetData (0880645c)
 * looks it up in a table keyed by frame size and the stream's joint-stereo flag, and the ME decodes
 * by it alone. See at3_params below. Anything above 0x0F fails Init with err 0x186; a bad frame fails
 * with err 0x182 and isn't sticky either. */

/* AAC (0x1003)
 * ------------------------------------------------
 * Sample rate is at offset 0x28. The input frame size is 0x609 when the byte at 0x2c is nonzero
 * and 0x600 when it is zero (avcodec.prx decodeUtility, case 0x1003); the output size comes from
 * the byte at 0x2d and is 0x1000 or 0x2000. Setting the byte at 0x2c alone (to 1) fails Init on
 * hardware, so something else has to go with it. */

/* MP3 (0x1002)
 * ------------------------------------------------
 * The parameters live at 0x38 (MPEG version index: 0 = MPEG2, 1 = MPEG1, 2 = MPEG2.5), 0x44
 * (bitrate index) and 0x48 (sample rate index), and index the standard MPEG Layer III tables.
 * sceAudiocodecInit presets 0x38 to 9999 meaning "not known yet", and GetInfo fills these in -
 * which is why our GetInfo writes plausible values for a 128kbps 44.1kHz stereo stream.
 * 0x54 is the channel configuration: libmp3.prx reads it as (value == 3) ? mono : stereo.
 * 0x28 is not this frame's size - libmp3.prx writes 0x5A1 there once, the largest an MP3 frame
 * can ever be. Output is 0x1200 bytes for MPEG1 (1152 samples) and 0x900 otherwise (576). */

/* Atrac3+ frame size and channel count from a pair of format bytes (from the context, or from a
 * PSMF frame header). */
static void at3plus_format(u8 byte1, u8 byte2, int *bytes, int *channels)
{
	*channels = (byte1 >> 2) & 7;
	*bytes    = (((byte1 & 3) << 8) | byte2) * 8 + 8;
}

/* The same for the next frame, whose own header says it if there is one. Returns the ME error code for
 * a frame that doesn't match the context, or 0. */
static int at3plus_frame(const SceAudiocodecCodec *ctx, int *bytes, int *channels, int *header_bytes)
{
	const u8 *frame;
	int frame_channels;

	at3plus_format(ctx->fmt.at3.formatByte1, ctx->fmt.at3.formatByte2, bytes, channels);
	*header_bytes = 0;
	if (ctx->fmt.at3.at3Related == 0)
		return 0;

	frame = IsValidRange(ctx->inBuf, 8) ? GetPointerUnchecked(ctx->inBuf) : NULL;
	if (!frame || frame[0] != 0x0F || frame[1] != 0xD0)
		return 0x211;
	at3plus_format(frame[2], frame[3], bytes, &frame_channels);
	if (frame_channels != *channels)
		return 0x213;
	*header_bytes = 8;
	return 0;
}

/* The Atrac3 parameter at 0x28, as libatrac3plus.prx's table at 08807f08 maps it from frame size
 * and joint stereo. The hardware decoded 0x04, 0x0B and 0x0F streams as listed. */
typedef struct
{
	u8 param;
	u16 bytes;
	u8 channels;
	u8 joint_stereo;
} at3_param_t;

static const at3_param_t at3_params[] = {
	{ 0x04, 0x0180, 2, 0 },
	{ 0x06, 0x0130, 2, 0 },
	{ 0x0B, 0x00C0, 2, 1 },
	{ 0x0E, 0x00C0, 1, 0 },
	{ 0x0F, 0x0098, 1, 0 }
};

/* Returns false for a parameter the hardware rejects. */
static bool at3_layout(const SceAudiocodecCodec *ctx, int *bytes, int *channels, bool *joint_stereo)
{
	u32 param;
	int i;

	memcpy(&param, ctx->fmt.raw, sizeof(param));
	for (i = 0; i < (int)ARRAY_SIZE(at3_params); i++)
	{
		if (at3_params[i].param != param)
			continue;
		*bytes        = at3_params[i].bytes;
		*channels     = at3_params[i].channels;
		*joint_stereo = at3_params[i].joint_stereo != 0;
		return true;
	}
	/* Not in libatrac3plus.prx's table. Fall back to 132kbps stereo, the most common. */
	*bytes        = 0x180;
	*channels     = 2;
	*joint_stereo = false;
	if (param > 0x0F)
		return false;
	WARN_LOG(LOG_ME, "Unknown Atrac3 parameter %02x", param);
	return true;
}

/* libatrac3plus.prx's SetData picks the parameter by frame size and the header's joint
 * stereo flag, scanning from the last entry, and the channel count plays no part. LocoRoco 2 writes
 * 2 channels into every track header it builds, and its 0xC0 MuiMui house track is mono (#8647).
 * No match fails SetData with 0x80630008. */
bool Atrac3DecoderChannels(int bytes, bool joint_stereo, int *channels)
{
	int i;

	for (i = ARRAY_SIZE(at3_params) - 1; i >= 0; i--)
	{
		if (at3_params[i].bytes == bytes && (at3_params[i].joint_stereo != 0) == joint_stereo)
		{
			*channels = at3_params[i].channels;
			return true;
		}
	}
	return false;
}

bool IsAtrac3StreamJointStereo(int codec, int bytes, int channels)
{
	int i;

	/* Any other might actually be, but it's not used in codec setup. */
	for (i = 0; codec == PSP_CODEC_AT3 && i < (int)ARRAY_SIZE(at3_params); i++)
		if (at3_params[i].bytes == bytes && at3_params[i].channels == channels)
			return at3_params[i].joint_stereo != 0;
	return false;
}

/* 0 if the context doesn't describe a rate we recognize - which includes the common case
 * where sceAudiocodecInit has run but GetInfo hasn't filled the fields in yet (version is 9999). */
static int mp3_sample_rate(const SceAudiocodecCodec *ctx)
{
	/* The MPEG sample rates, indexed by [version][sampleRateIndex] exactly as the hardware's own
	 * table in avcodec.prx does. Version is 0 = MPEG2, 1 = MPEG1, 2 = MPEG2.5. */
	static const int rates[3][4] = {
		{ 22050, 24000, 16000, 0 },
		{ 44100, 48000, 32000, 0 },
		{ 11025, 12000,  8000, 0 }
	};
	const u32 version = ctx->fmt.mp3.version;
	const u32 index   = ctx->fmt.mp3.sampleRateIndex;

	return version < 3 && index < 4 ? rates[version][index] : 0;
}

/* libmp4.prx puts the sample rate here. On hardware 22050 and 44100 are accepted, 0 and 12345
 * aren't; that the rest of the standard AAC rates are accepted is an assumption. 0 if not valid. */
static int aac_sample_rate(const SceAudiocodecCodec *ctx)
{
	static const u32 rates[] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };
	int i;

	for (i = 0; i < (int)ARRAY_SIZE(rates); i++)
		if (ctx->fmt.aac.sampleRate == rates[i])
			return rates[i];
	return 0;
}

/* The place of the context at the address, or where it should be. */
static int context_index(u32 address)
{
	int i;

	for (i = 0; i < context_count && contexts[i].address < address; i++)
		;
	return i;
}

static context_t *find_context(u32 address)
{
	const int i = context_index(address);

	return i < context_count && contexts[i].address == address ? &contexts[i] : NULL;
}

/* A new one in place of any that is there. NULL without memory. */
static context_t *add_context(u32 address)
{
	const int i = context_index(address);

	if (i < context_count && contexts[i].address == address)
		audio_decoder_close(&contexts[i].decoder);
	else
	{
		if (context_count == context_capacity)
		{
			const int capacity = context_capacity ? context_capacity * 2 : 8;
			context_t *grown   = (context_t *)realloc(contexts, capacity * sizeof(*grown));

			if (!grown)
				return NULL;
			contexts         = grown;
			context_capacity = capacity;
		}
		memmove(&contexts[i + 1], &contexts[i], (context_count - i) * sizeof(*contexts));
		context_count++;
	}
	memset(&contexts[i], 0, sizeof(*contexts));
	contexts[i].address = address;
	return &contexts[i];
}

static bool remove_context(u32 address)
{
	context_t *context = find_context(address);

	if (!context)
		return false;
	audio_decoder_close(&context->decoder);
	context_count--;
	memmove(context, context + 1, (contexts + context_count - context) * sizeof(*context));
	return true;
}

static void clear_contexts(void)
{
	while (context_count)
		audio_decoder_close(&contexts[--context_count].decoder);
}

void __AudioCodecInit(void)
{
	/* They go by a game-chosen address, so don't leave decoders from a previous
	 * game around for the next one to find. */
	clear_contexts();
	old_state_loaded = false;
}

void __AudioCodecShutdown(void)
{
	clear_contexts();
	free(contexts);
	contexts         = NULL;
	context_capacity = 0;
}

/* Everything below that reaches the ME blocks the caller while it answers. Measured at 222MHz
 * (pspautotests audio/audiocodec/timing):
 *             CheckNeedMem  GetEDRAM  Init  ReleaseEDRAM  GetInfo
 *   Atrac3+        147         56     646        55          82
 *   Atrac3          80         56     210        56           3
 *   MP3             79         57     517        57          82
 *   AAC             57         57     230        55           3
 * A GetInfo of 3us didn't reach the ME. Initializing a mono Atrac3+ decoder (as InitMono does for
 * libatrac3plus.prx's MOut functions) takes 524us. Failed decodes take 214us for an Atrac3+
 * bitstream error, 142us for a bad Atrac3+ frame header, and 169us for an Atrac3 bitstream error. */
static int me_call(int result, int us)
{
	return hleDelayResult(result, "audiocodec", MEScheduleJob(PowerScaleFromDefaultClock(us)));
}

int AudioCodecInitUs(int codec, bool mono_at3plus)
{
	switch (codec)
	{
	case PSP_CODEC_AT3PLUS:
		return mono_at3plus ? 524 : 646;
	case PSP_CODEC_AT3:
		return 210;
	case PSP_CODEC_MP3:
		return 517;
	default:
		return 230;
	}
}

static int init_us(int codec, const SceAudiocodecCodec *ctx)
{
	return AudioCodecInitUs(codec, codec == PSP_CODEC_AT3PLUS && ((ctx->fmt.at3.formatByte1 >> 2) & 7) == 1);
}

/* Creates a context's decoder from what the game's holds. Init does this, and so does a state load,
 * which then restores what the decoder has from frame to frame. */
static context_t *create_context(u32 address, int codec)
{
	const SceAudiocodecCodec *ctx = GUEST_PTR(SceAudiocodecCodec, address);
	context_t *context            = add_context(address);
	int bytes                     = 0;
	int channels                  = 2;
	int sample_rate               = 44100;
	bool joint_stereo             = false;

	if (!context || !ctx)
		return NULL;
	switch (codec)
	{
	case PSP_CODEC_AT3PLUS:
		at3plus_format(ctx->fmt.at3.formatByte1, ctx->fmt.at3.formatByte2, &bytes, &channels);
		break;
	case PSP_CODEC_AT3:
		at3_layout(ctx, &bytes, &channels, &joint_stereo);
		break;
	case PSP_CODEC_AAC:
		if (aac_sample_rate(ctx))
			sample_rate = aac_sample_rate(ctx);
		break;
	default:
		break;
	}

	INFO_LOG(LOG_ME, "sceAudioDecoder: Creating codec with %04x frame size and %d channels, codec %04x", bytes, channels, codec);
	audio_decoder_open(&context->decoder, codec, sample_rate, channels, bytes, joint_stereo);
	context->at3plus_bytes = bytes;
	return context;
}

static int init_codec(u32 address, int codec)
{
	SceAudiocodecCodec *ctx;
	context_t *context;
	int priming = 0;
	int bytes, channels;
	bool joint_stereo;

	if (!audio_codec_is_valid(codec))
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_OUT_OF_RANGE, "Invalid codec");

	/* Re-initialising a context that still has a decoder is normal, not a report-worthy
	 * surprise: mpeg.prx sizes the allocation through a scratch context of its own and only ever
	 * releases that one, so the context it actually decodes through still holds a decoder when the
	 * next movie starts. Once per video, on every game running the real module. */
	if (remove_context(address))
		INFO_LOG(LOG_HLE, "sceAudiocodecInit(%08x, %d): replacing existing context", address, codec);

	ctx = GUEST_PTR(SceAudiocodecCodec, address);
	if (!ctx)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "Bad address");
	ctx->magic = 0x5100601;
	ctx->err   = 0;

	/* Special actions for some codecs, and what the hardware rejects. */
	switch (codec)
	{
	case PSP_CODEC_MP3:
		ctx->fmt.mp3.version = 9999;
		break;
	case PSP_CODEC_AAC:
		if (!aac_sample_rate(ctx))
			return me_call(hleLogError(LOG_ME, SCE_AVCODEC_ERROR_UNSUPPORTED, "bad AAC sample rate %d", ctx->fmt.aac.sampleRate), init_us(codec, ctx));
		priming = 2;
		break;
	case PSP_CODEC_AT3PLUS:
		at3plus_format(ctx->fmt.at3.formatByte1, ctx->fmt.at3.formatByte2, &bytes, &channels);
		if (channels == 0)
		{
			ctx->err = 0x202;
			return me_call(hleLogError(LOG_ME, SCE_AVCODEC_ERROR_INVALID_DATA, "bad Atrac3+ format byte %02x", ctx->fmt.at3.formatByte1), init_us(codec, ctx));
		}
		priming = 1;
		break;
	case PSP_CODEC_AT3:
		if (!at3_layout(ctx, &bytes, &channels, &joint_stereo))
		{
			ctx->err = 0x186;
			return me_call(hleLogError(LOG_ME, SCE_AVCODEC_ERROR_INVALID_DATA, "bad Atrac3 parameter %08x", ctx->fmt.at3.formatByte1 | ctx->fmt.at3.formatByte2 << 8), init_us(codec, ctx));
		}
		break;
	default:
		break;
	}

	context = create_context(address, codec);
	/* A state load restores what's left of it instead. */
	if (context)
		context->priming = priming;
	return me_call(hleLogDebug(LOG_ME, 0), init_us(codec, ctx));
}

/* How long the ME takes over one frame, in microseconds at the default 222MHz clock. Fitted to
 * sceAudiocodecDecode timed on a PSP (pspautotests audio/audiocodec/timing), which at 222MHz gave:
 *   Atrac3+ stereo: 2410us at 376 bytes/frame, 2990 at 744. Mono: 2126 at 744.
 *   Atrac3 stereo: 1138 at 0x180, 1063 at 0xC0 joint stereo. Mono: 685 at 0x98.
 *   MP3 MPEG1 (1152 samples): 2575 at 418 bytes, 2698 at 1045. MPEG2 (576): 1411 at 104, 1464 at 209.
 *   AAC-LC stereo 44.1kHz: 1651 at ~190 bytes, 1990 at ~373, 2042 at ~559.
 * The mono Atrac3+ slope is a guess from its one data point. Content matters as well as size: the
 * synthetic two-tone AAC in video/mp4 decodes about 15% faster than music at the same bitrate. */
static int decode_us(int codec, int channels, int bytes, bool mpeg1)
{
	switch (codec)
	{
	case PSP_CODEC_AT3PLUS:
		return channels == 1 ? 1500 + bytes * 84 / 100 : 1815 + bytes * 158 / 100;
	case PSP_CODEC_AT3:
		return channels == 1 ? 685 : 970 + bytes * 44 / 100;
	case PSP_CODEC_MP3:
		return mpeg1 ? 2492 + bytes / 5 : 1358 + bytes / 2;
	case PSP_CODEC_AAC:
		return 1400 + (bytes < 400 ? bytes : 400) * 16 / 10;
	default:
		return 0;
	}
}

int AudioCodecDecodeUs(int codec, int channels, int frame_bytes)
{
	return decode_us(codec, channels, frame_bytes, false);
}

static int sceAudiocodecInit(u32 ctxPtr, int codec)
{
	return init_codec(ctxPtr, codec);
}

/* TODO: Actually support mono output. */
static int sceAudiocodecInitMono(u32 ctxPtr, int codec)
{
	return init_codec(ctxPtr, codec);
}

/* No frame came out of it. */
static int decode_failed(SceAudiocodecCodec *ctx, int err)
{
	ctx->err             = err;
	ctx->srcBytesRead    = 0;
	ctx->dstBytesWritten = 0;
	return SCE_AVCODEC_ERROR_INVALID_DATA;
}

static int sceAudiocodecDecode(u32 ctxPtr, int codec)
{
	SceAudiocodecCodec *ctx;
	context_t *context;
	int bytes        = 0;
	int channels     = 2;
	int sample_rate  = 0;
	int header_bytes = 0;
	int us           = 0;
	int err;
	bool joint_stereo;

	if (!ctxPtr)
		return hleLogError(LOG_ME, -1, "got NULL pointer");
	if (!audio_codec_is_valid(codec))
		return hleLogError(LOG_ME, 0, "UNIMPL sceAudiocodecDecode(%08x, %i (%s))", ctxPtr, codec, audio_codec_name(codec));

	/* TODO: Should check that codec corresponds to the currently used codec in the context, I guess.. */

	ctx = GUEST_PTR(SceAudiocodecCodec, ctxPtr);
	if (!ctx)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "Bad address");

	switch (codec)
	{
	case PSP_CODEC_AT3PLUS:
		err = at3plus_frame(ctx, &bytes, &channels, &header_bytes);
		if (err)
			return me_call(hleLogWarning(LOG_ME, decode_failed(ctx, err), "Atrac3+ frame doesn't match the context: err %03x", err), 142);
		break;
	case PSP_CODEC_MP3:
		/* Not srcBytesRead - that's an output field holding what the *previous* call consumed.
		 * The hardware uses the bound at 0x28, which the caller also guarantees is readable at
		 * inBuf (it does a cache writeback over exactly that range), so it's the safe length to
		 * hand a decoder that parses the frame header itself. */
		bytes = ctx->fmt.mp3.maxFrameBytes;
		if (bytes <= 0)
			bytes = ctx->srcBytesRead;
		/* libmp3.prx reads the channel configuration this way. */
		channels    = ctx->fmt.mp3.channelConfig == 3 ? 1 : 2;
		sample_rate = mp3_sample_rate(ctx);
		break;
	case PSP_CODEC_AAC:
		/* avcodec.prx sizes the AAC input frame from the byte at 0x2c: 0x609 when it is nonzero,
		 * 0x600 when it is zero (decodeUtility, case 0x1003). srcBytesRead, which this used to read,
		 * is an output field and is 0 on the first call, so the decoder got nothing to read and
		 * audio never started (seen in Meururu no Atelier Plus running the real mpeg.prx). */
		bytes       = ctx->fmt.aac.unk2c ? 0x609 : 0x600;
		sample_rate = ctx->fmt.aac.sampleRate;
		break;
	case PSP_CODEC_AT3:
		at3_layout(ctx, &bytes, &channels, &joint_stereo);
		break;
	}

	context = find_context(ctxPtr);
	/* We must have loaded an old state that did not have sceAudiocodec information.
	 * Fake it by creating the desired context. */
	if (!context && old_state_loaded)
		context = create_context(ctxPtr, codec);

	if (context && codec == PSP_CODEC_AT3PLUS && context->at3plus_bytes != bytes)
	{
		/* Only reachable when the context didn't carry a frame size at init - mpeg.prx.
		 * The hardware has one decoder throughout, so this doesn't restart the priming. */
		INFO_LOG(LOG_ME, "sceAudiocodecDecode: Atrac3+ frame is %04x bytes, rebuilding decoder", bytes);
		audio_decoder_open(&context->decoder, codec, 44100, channels, bytes, false);
		context->at3plus_bytes = bytes;
	}

	if (context)
	{
		s16 *out    = (s16 *)GetPointerWriteOrException(ctx->outBuf);
		int used    = 0;
		int samples = 0;
		/* For Atrac3+ in a PSMF the length came out of the frame's own header, so it's only as
		 * trustworthy as the stream - check the whole span before handing it to the decoder
		 * rather than just the first byte. That must not raise a memory exception: a stream that
		 * lies about its length shouldn't fault the game. */
		const u32 in = ctx->inBuf + header_bytes;

		DEBUG_LOG(LOG_ME, "decoder. in: %08x out: %08x format: %02x %02x", ctx->inBuf, ctx->outBuf, ctx->fmt.at3.formatByte1, ctx->fmt.at3.formatByte2);
		if (bytes <= 0 || !IsValidRange(in, bytes))
		{
			ctx->err = 0x20b;
			return hleLogError(LOG_ME, 0, "%d bytes at %08x isn't readable", bytes, in);
		}

		if (audio_decoder_decode(&context->decoder, GetPointerUnchecked(in), bytes, &used, 2, out, &samples))
		{
			ctx->err = 0;
			if (context->priming > 0)
			{
				context->priming--;
				samples = 0;
			}
		}
		/* What the hardware reports for a frame that doesn't decode (0x208 is also possible for
		 * Atrac3+, depending on how far into the frame the problem is). */
		else if (codec == PSP_CODEC_AT3PLUS)
			return me_call(hleLogWarning(LOG_ME, decode_failed(ctx, 0x20a), "%s frame failed to decode", audio_codec_name(codec)), 214);
		else if (codec == PSP_CODEC_AT3)
			return me_call(hleLogWarning(LOG_ME, decode_failed(ctx, 0x182), "%s frame failed to decode", audio_codec_name(codec)), 169);
		else
		{
			ctx->err = 0x20b;
			ERROR_LOG(LOG_ME, "AudioCodec decode failed. Setting error to %08x", ctx->err);
		}

		ctx->srcBytesRead    = used + header_bytes;
		/* In bytes, not samples. sceAudiocodecGetOutputBytes describes the same quantity in bytes
		 * (0x1200 for MPEG1 MP3), and libmp3.prx takes this as the length of the PCM to hand on -
		 * reporting the sample count instead gave it a quarter of every frame, which played back
		 * fast and metallic. The decoder always writes stereo 16-bit, whatever the source is. */
		ctx->dstBytesWritten = samples * 2 * (int)sizeof(s16);
		us                   = decode_us(codec, channels, used, ctx->fmt.mp3.version == 1);
	}
	if (us > 0)
	{
		us = MEScheduleJob(PowerScaleFromDefaultClock(us));
		return hleDelayResult(hleLogDebug(LOG_ME, 0, "codec %s sampleRate: %d bytesPerFrame: %d channels: %d", audio_codec_name(codec), sample_rate, bytes, channels), "audiocodec decode", us);
	}
	return hleLogDebug(LOG_ME, 0, "codec %s sampleRate: %d bytesPerFrame: %d channels: %d", audio_codec_name(codec), sample_rate, bytes, channels);
}

/* The caller has written inBuf, outBuf and maxFrameBytes, and left version at the 9999
 * sceAudiocodecInit puts there to mean "not known yet". Filling that in is the point of
 * this call - libmp3.prx reads it straight back out, and leaving it at 9999 is what made
 * Meruru no Atelier Plus go silent: it got this far and then stopped without ever asking
 * for a decode.
 *
 * The hardware reads these off the frame, so read them off the frame. Apart from the
 * version index, which has its own numbering, they are the raw MPEG header fields. */
static void get_mp3_info(SceAudiocodecCodec *ctx)
{
	/* Header version bits are 0 = MPEG2.5, 2 = MPEG2, 3 = MPEG1 (1 is reserved); the field
	 * wants 0 = MPEG2, 1 = MPEG1, 2 = MPEG2.5. */
	static const int versions[4] = { 2, -1, 0, 1 };
	const u8 *header             = IsValidRange(ctx->inBuf, 4) ? GetPointerUnchecked(ctx->inBuf) : NULL;

	ctx->fmt.mp3.unk3c = 3;
	ctx->fmt.mp3.unk60 = 1;
	if (header && header[0] == 0xFF && (header[1] & 0xE0) == 0xE0 && versions[(header[1] >> 3) & 3] >= 0)
	{
		ctx->fmt.mp3.version         = versions[(header[1] >> 3) & 3];
		ctx->fmt.mp3.bitrateIndex    = (header[2] >> 4) & 0x0F;
		ctx->fmt.mp3.sampleRateIndex = (header[2] >> 2) & 0x03;
		ctx->fmt.mp3.channelConfig   = (header[3] >> 6) & 0x03;
		INFO_LOG(LOG_ME, "GetInfo MP3: sdk=%08x version=%d bitrateIdx=%d sampleRateIdx=%d channelConfig=%d (hdr %02x %02x %02x %02x)",
			sceKernelGetCompiledSdkVersion(), (int)ctx->fmt.mp3.version, (int)ctx->fmt.mp3.bitrateIndex, (int)ctx->fmt.mp3.sampleRateIndex,
			(int)ctx->fmt.mp3.channelConfig, header[0], header[1], header[2], header[3]);
		return;
	}
	/* Nothing readable to look at. Claim 128kbps 44.1kHz stereo, as this used to
	 * unconditionally - but do set the version, since 9999 stops the caller dead.
	 * Worth hearing about: everything the caller does with the stream follows from these,
	 * so if a game ever lands here its audio will be wrong in a way that starts right here. */
	WARN_LOG(LOG_ME, "sceAudiocodecGetInfo: no MP3 frame at inBuf %08x, guessing 128kbps 44.1kHz stereo", ctx->inBuf);
	ctx->fmt.mp3.version         = 1;
	ctx->fmt.mp3.bitrateIndex    = 9;
	ctx->fmt.mp3.sampleRateIndex = 0;
	ctx->fmt.mp3.channelConfig   = 1;
}

/* This is used by sceMp3, in Beats.
 * Is the return value the only output? */
static int sceAudiocodecGetInfo(u32 ctxPtr, int codec)
{
	SceAudiocodecCodec *ctx = GUEST_PTR(SceAudiocodecCodec, ctxPtr);

	if (codec < 0x1000 || codec >= 0x1006)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_BAD_ARGUMENT, "invalid codec");
	if (codec == PSP_CODEC_MP3 && ctx)
		get_mp3_info(ctx);
	if (codec == PSP_CODEC_MP3 || codec == PSP_CODEC_AT3PLUS)
		return me_call(hleLogInfo(LOG_ME, 0, "codec=%s", audio_codec_name(codec)), 82);
	return hleLogInfo(LOG_ME, 0, "codec=%s", audio_codec_name(codec));
}

static int sceAudiocodecCheckNeedMem(u32 ctxPtr, int codec)
{
	static const int needed[4] = { 0x7bc0, 0x3de0, 0x3b68, 0x658c };
	static const int us[4]     = { 147, 80, 79, 57 };
	SceAudiocodecCodec *ctx    = GUEST_PTR(SceAudiocodecCodec, ctxPtr);

	if (codec < 0x1000 || codec >= 0x1006)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_BAD_ARGUMENT, "invalid codec");
	if (!ctx)
		return hleLogError(LOG_ME, 0, "Bad address");

	if (codec == PSP_CODEC_UNKNOWN_1004)
		return hleLogError(LOG_ME, SCE_AVCODEC_ERROR_UNSUPPORTED, "codec 1004");
	if (codec == PSP_CODEC_WMA)
	{
		/* What the hardware does, without asking the ME. Looks like an error code in the size field. */
		ctx->neededMem = 0x80000003;
		ctx->err       = 0;
		return hleLogWarning(LOG_ME, 0, "codec 1005");
	}
	/* The ME does look at the format bytes, though: both zero fails. */
	if (codec == PSP_CODEC_AT3PLUS && ctx->fmt.at3.formatByte1 == 0 && ctx->fmt.at3.formatByte2 == 0)
	{
		ctx->err = 0x20f;
		return me_call(hleLogError(LOG_ME, SCE_AVCODEC_ERROR_INVALID_DATA, "no Atrac3+ format"), 147);
	}

	/* The sizes are fixed per codec: on hardware they don't depend on the Atrac3+ format bytes,
	 * inited, or the AAC sample rate. Kosmodrones uses sceAudiocodec for AAC directly (no
	 * intermediate library). */
	ctx->neededMem = needed[codec - 0x1000];
	ctx->err       = 0;
	ctx->magic     = 0x5100601;
	return me_call(hleLogInfo(LOG_ME, 0, "%s: %x", audio_codec_name(codec), ctx->neededMem), us[codec - 0x1000]);
}

static int sceAudiocodecGetEDRAM(u32 ctxPtr, int codec)
{
	SceAudiocodecCodec *ctx = GUEST_PTR(SceAudiocodecCodec, ctxPtr);

	if (!ctx)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "Bad address");
	/* TODO: Set this a bit more dynamically. No idea what the allocation algorithm is... */
	ctx->allocMem  = codec == PSP_CODEC_MP3 ? 0x001B3124 : 0x0018ea90;
	ctx->edramAddr = (ctx->allocMem + 0x3f) & ~0x3f;  /* round up to 64 bytes. */
	return me_call(hleLogInfo(LOG_ME, 0, "edram address set to %08x", ctx->edramAddr), 56);
}

/* One parameter, not two: the real module (audiocodec_260.prx, 080007c0) reads only a0 and sets
 * up a1-a3 itself, so a second argument here just logs whatever was left in the register.
 *
 * Releasing the EDRAM without ever having made a decoder is normal - mpeg.prx calls
 * CheckNeedMem/GetEDRAM to size the allocation and only creates a decoder if the stream turns out
 * to need one, so there is often nothing here to drop. */
static int sceAudiocodecReleaseEDRAM(u32 ctxPtr)
{
	SceAudiocodecCodec *ctx = GUEST_PTR(SceAudiocodecCodec, ctxPtr);

	if (ctx)
		ctx->edramAddr = 0;
	if (remove_context(ctxPtr))
		return me_call(hleLogInfo(LOG_ME, 0), 56);
	return me_call(hleLogDebug(LOG_ME, 0, "no decoder for this context"), 56);
}

static int sceAudiocodecGetOutputBytes(u32 ctxPtr, int codec, u32 outBytesAddr)
{
	int bytes;

	(void)ctxPtr;
	/* Not tested */
	if (!IsValid4AlignedAddress(outBytesAddr))
		return hleLogError(LOG_ME, SCE_MP3_ERROR_BAD_ADDR);

	switch (codec)
	{
	case PSP_CODEC_AT3PLUS:
		bytes = 0x2000;
		break;
	case PSP_CODEC_AT3:
		bytes = 0x1000;
		break;
	case PSP_CODEC_MP3:
		bytes = 0x1200;
		break;
	default:
		return hleLogWarning(LOG_ME, 0, "Block size query not implemented for codec %04x", codec);
	}
	WriteUnchecked_U32(bytes, outBytesAddr);
	return hleLogInfo(LOG_ME, 0);
}

HLE_WRAP2(HLE_RET, sceAudiocodecDecode, N, N)
HLE_WRAP2(HLE_RET, sceAudiocodecInit, N, N)
HLE_WRAP2(HLE_RET, sceAudiocodecGetInfo, N, N)
HLE_WRAP2(HLE_RET, sceAudiocodecGetEDRAM, N, N)
HLE_WRAP1(HLE_RET, sceAudiocodecReleaseEDRAM, N)
HLE_WRAP2(HLE_RET, sceAudiocodecCheckNeedMem, N, N)
HLE_WRAP3(HLE_RET, sceAudiocodecGetOutputBytes, N, N, N)
HLE_WRAP2(HLE_RET, sceAudiocodecInitMono, N, N)

static const HLEFunction sceAudiocodec[] = {
	{ 0x70A703F8, Wrap_sceAudiocodecDecode,         "sceAudiocodecDecode",         'i', "xx",  0, 0 },
	{ 0x5B37EB1D, Wrap_sceAudiocodecInit,           "sceAudiocodecInit",           'i', "xx",  0, 0 },
	{ 0x8ACA11D5, Wrap_sceAudiocodecGetInfo,        "sceAudiocodecGetInfo",        'i', "xx",  0, 0 },
	{ 0x3A20A200, Wrap_sceAudiocodecGetEDRAM,       "sceAudiocodecGetEDRAM",       'i', "xx",  0, 0 },
	{ 0x29681260, Wrap_sceAudiocodecReleaseEDRAM,   "sceAudiocodecReleaseEDRAM",   'i', "x",   0, 0 },
	{ 0x9D3F790C, Wrap_sceAudiocodecCheckNeedMem,   "sceAudiocodecCheckNeedMem",   'i', "xx",  0, 0 },
	{ 0x59176A0F, Wrap_sceAudiocodecGetOutputBytes, "sceAudiocodecGetOutputBytes", 'i', "xxp", 0, 0 },
	{ 0x3DD7EE1A, Wrap_sceAudiocodecInitMono,       "sceAudiocodecInitMono",       'i', "xx",  0, 0 }
};

void Register_sceAudiocodec(void)
{
	RegisterHLEModule("sceAudiocodec", ARRAY_SIZE(sceAudiocodec), sceAudiocodec);
}

/* The contexts of a state: the codecs of all of them, then the addresses. */
static void load_contexts(PointerWrap *p, int ver)
{
	int count = state_count(p, 0, sizeof(int) + sizeof(u32));
	const u8 *codecs;
	const u8 *addresses;
	int i;

	clear_contexts();
	if (count <= 0)
		return;
	/* v1 had two, whatever the count. */
	i         = ver < 2 ? 2 : count;
	codecs    = state_lend(p, i * sizeof(int));
	addresses = state_lend(p, i * sizeof(u32));
	if (!codecs || !addresses)
		return;
	if (count > i)
		count = i;
	for (i = 0; i < count; i++)
	{
		int codec;
		u32 address;

		memcpy(&codec, codecs + i * sizeof(codec), sizeof(codec));
		memcpy(&address, addresses + i * sizeof(address), sizeof(address));
		if (IsValidRange(address, sizeof(SceAudiocodecCodec)))
			create_context(address, codec);
		else
			ERROR_LOG(LOG_ME, "Savestate has an audiocodec context at an invalid address %08x", address);
	}
}

static void save_contexts(PointerWrap *p)
{
	int i;

	state_count(p, context_count, 1);
	for (i = 0; i < context_count; i++)
		STATE_DO(p, contexts[i].decoder.codec);
	for (i = 0; i < context_count; i++)
		STATE_DO(p, contexts[i].address);
}

void __sceAudiocodecDoState(PointerWrap *p)
{
	const int ver      = state_section(p, "AudioList", 0, 4);
	const bool loading = state_loading(p);
	context_t *context;
	int count;
	int i;

	if (!ver)
	{
		if (loading)
		{
			clear_contexts();
			old_state_loaded = true;
		}
		return;
	}
	if (loading)
	{
		old_state_loaded = false;
		load_contexts(p, ver);
	}
	else
		save_contexts(p);

	/* By address, as contexts the load refused are not there. */
	if (ver >= 3)
	{
		count = state_count(p, context_count, sizeof(u32) + sizeof(int));
		for (i = 0; i < count; i++)
		{
			u32 address = loading ? 0 : contexts[i].address;
			int priming = loading ? 0 : contexts[i].priming;

			STATE_DO(p, address);
			STATE_DO(p, priming);
			context = loading ? find_context(address) : NULL;
			if (context)
				context->priming = priming;
		}
	}
	/* Each decoder's own state */
	if (ver >= 4)
	{
		count = state_count(p, context_count, sizeof(u32));
		for (i = 0; i < count && !state_failed(p); i++)
		{
			u32 address = loading ? 0 : contexts[i].address;

			STATE_DO(p, address);
			context = find_context(address);
			audio_decoder_state(p, context ? &context->decoder : NULL);
		}
	}
	state_section_end(p, "AudioList");
}
