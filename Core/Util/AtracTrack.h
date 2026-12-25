/* What the headers of Atrac3 and Atrac3+ files say: RIFF, or OMA (also called AA3). */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ATRAC3_MAX_SAMPLES     0x400
#define ATRAC3PLUS_MAX_SAMPLES 0x800

/* By PSP_CODEC_*: the samples of a frame, the ones that are skipped at the start of a track, after first
 * possibly skipping 0-2 full frames, and the bits a second of the frames in kbps. */
int atrac_frame_samples(int codec);
int atrac_skip_samples(int codec);
int atrac_bitrate(int codec, int frame_bytes);

/* A track as AtracCtx.c, the older of the two, wants it. */
typedef struct
{
	u32 codec;            /* PSP_CODEC_AT3 or PSP_CODEC_AT3PLUS */
	/* Size of the full track being streamed or played. Can be a lot larger than the in-memory buffer in the streaming modes. */
	u32 file_size;
	/* As the file says it, just metadata. */
	u32 bitrate;
	/* A more efficient coding mode with less stereo separation. */
	int joint_stereo;
	u16 channels;
	/* The size of an encoded frame in bytes. */
	u16 frame_bytes;
	/* Byte offset of the first encoded frame in the input buffer. Note: Some samples may be skipped according to first_sample. */
	int data_offset;
	/* How many samples to skip from the beginning of a track when decoding.
	 * Actually, the real number is this added to atrac_skip_samples(codec).
	 * Some use of these offsets around the code seem to be inconsistent, sometimes the extra is included,
	 * sometimes not. */
	int first_sample;
	/* Last sample number. Inclusive. Though, we made it so that in analyze, it's exclusive in the file.
	 * Does not take first_sample into account. */
	int end_sample;

	/* A loop as the file has it: cue point, type, start, end, fraction, play count. The PSP only
	 * supports the first. */
	bool has_loop;
	int loop[6];
	/* The actual used loop offsets, or -1. These appear to be raw offsets, not taking the first
	 * samples into account. */
	int loop_start;
	int loop_end;
} atrac_track_t;

/* Both return 0 or an error, for which error says more. data is NULL if it is at no good address, and
 * size is how much of the file is there. After that there can be more that may be looked at, up to
 * mapped. */
int atrac_analyze_riff(const u8 *data, u32 size, u32 mapped, atrac_track_t *track, const char **error);
int atrac_analyze_aa3(const u8 *data, u32 size, u32 file_size, atrac_track_t *track, const char **error);

/* The same as the PSP's library has it, for AtracCtx2.c. */
typedef struct
{
	u16 channels;
	u16 frame_bytes;
	/* The two bytes that Atrac3+ frames are described with, or for Atrac3 the first is the joint
	 * stereo flag. */
	u8 format1;
	u8 format2;
	u32 data_offset;
	u32 end_sample;
	u32 data_size;
	u32 first_sample;
	u32 loop_start;
	u32 loop_end;
} atrac_info_t;

/* These return the codec, or an error. */
int atrac_parse_riff(const u8 *data, u32 size, atrac_info_t *info);
int atrac_parse_aa3(const u8 *data, u32 size, u32 file_size, atrac_info_t *info);

#ifdef __cplusplus
}
#endif
