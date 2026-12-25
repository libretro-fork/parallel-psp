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

/* This is a very rough implementation of the mixer that runs on the Media Engine, see sceSas. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"
#include "Core/HW/SasReverb.h"

enum {
	PSP_SAS_VOICES_MAX          = 32,
	PSP_SAS_VOL_MAX             = 0x1000,
	PSP_SAS_MAX_GRAIN           = 2048,   /* Matches the max value of the parameter to sceSasInit */
	PSP_SAS_PITCH_MIN           = 0x0000,
	PSP_SAS_PITCH_BASE          = 0x1000,
	PSP_SAS_PITCH_MASK          = 0xFFF,
	PSP_SAS_PITCH_BASE_SHIFT    = 12,
	PSP_SAS_PITCH_MAX           = 0x4000,
	PSP_SAS_ENVELOPE_HEIGHT_MAX = 0x40000000
};

enum {
	PSP_SAS_ADSR_CURVE_MODE_LINEAR_INCREASE   = 0,
	PSP_SAS_ADSR_CURVE_MODE_LINEAR_DECREASE   = 1,
	PSP_SAS_ADSR_CURVE_MODE_LINEAR_BENT       = 2,
	PSP_SAS_ADSR_CURVE_MODE_EXPONENT_DECREASE = 3,
	PSP_SAS_ADSR_CURVE_MODE_EXPONENT_INCREASE = 4,
	PSP_SAS_ADSR_CURVE_MODE_DIRECT            = 5
};

enum {
	PSP_SAS_EFFECT_TYPE_OFF           = -1,
	PSP_SAS_EFFECT_TYPE_ROOM          = 0,
	PSP_SAS_EFFECT_TYPE_STUDIO_SMALL  = 1,
	PSP_SAS_EFFECT_TYPE_STUDIO_MEDIUM = 2,
	PSP_SAS_EFFECT_TYPE_STUDIO_LARGE  = 3,
	PSP_SAS_EFFECT_TYPE_HALL          = 4,
	PSP_SAS_EFFECT_TYPE_SPACE         = 5,
	PSP_SAS_EFFECT_TYPE_ECHO          = 6,
	PSP_SAS_EFFECT_TYPE_DELAY         = 7,
	PSP_SAS_EFFECT_TYPE_PIPE          = 8,
	PSP_SAS_EFFECT_TYPE_MAX           = 8
};

enum {
	PSP_SAS_OUTPUTMODE_MIXED = 0,
	PSP_SAS_OUTPUTMODE_RAW   = 1
};

enum {
	VOICETYPE_OFF,
	VOICETYPE_VAG,
	VOICETYPE_NOISE,
	VOICETYPE_TRIWAVE,    /* are these used? there are functions for them (sceSetTriangularWave) */
	VOICETYPE_PULSEWAVE,
	VOICETYPE_PCM,
	VOICETYPE_ATRAC3
};

/* The PS1's ADPCM with a tweak: predictors are 4 bits, and blocks have flags for loops. */
typedef struct
{
	s16 samples[28];
	int cur_sample;
	u32 data;
	u32 read;
	int cur_block;
	int loop_start_block;
	int num_blocks;
	/* rolling state. start at 0, should probably reset to 0 on loops? */
	int s1;
	int s2;
	bool loop_enabled;
	bool loop_at_next_block;
	bool end;
} vag_decoder_t;

typedef struct
{
	u32 context_addr;
	int atrac_id;
	bool end;
	/* What the last frame had that isn't mixed yet. */
	int pos;
	int count;
	s16 samples[0x1000];
} sas_atrac3_t;

typedef struct
{
	int attack_rate;
	int decay_rate;
	int sustain_rate;
	int sustain_level;
	int release_rate;
	int attack_type;
	int decay_type;
	int sustain_type;
	int release_type;
	int state;
	s64 height;   /* s64 to avoid having to care about overflow when calculating. */
} sas_envelope_t;

typedef struct
{
	bool playing;
	bool paused;  /* a voice can be playing AND paused. In that case, it won't play. */
	bool on;      /* key-on, key-off. */
	bool loop;
	int type;

	u32 vag_addr;
	u32 vag_size;
	u32 pcm_addr;
	int pcm_size;
	int pcm_index;
	int pcm_loop_pos;
	int sample_rate;
	u32 sample_frac;
	int pitch;
	int noise_freq;

	int volume_left;
	int volume_right;
	/* volume to "Send" (audio-lingo) to the effects processing engine, like reverb */
	int effect_left;
	int effect_right;
	s16 resample_hist[2];

	sas_envelope_t envelope;
	vag_decoder_t vag;
	sas_atrac3_t atrac3;
} sas_voice_t;

typedef struct
{
	int type;
	int delay;
	int feedback;
	int left_vol;
	int right_vol;
	int dry_on;
	int wet_on;
} sas_effect_t;

typedef struct
{
	int max_voices;
	int sample_rate;
	int output_mode;
	int grain_size;
	sas_effect_t effect;
	sas_voice_t voices[PSP_SAS_VOICES_MAX];
	sas_reverb_t reverb;

	s32 mix[PSP_SAS_MAX_GRAIN * 2];
	s32 send[PSP_SAS_MAX_GRAIN * 2];
	s16 send_downsampled[PSP_SAS_MAX_GRAIN];
	s16 send_processed[PSP_SAS_MAX_GRAIN * 2];
	s16 temp[PSP_SAS_MAX_GRAIN * 4 + 2 + 16];  /* some extra margin for very high pitches. */
} sas_t;

#ifdef __cplusplus
extern "C" {
#endif

void vag_decoder_start(vag_decoder_t *vag, u32 data, u32 size, bool loop);

void sas_atrac3_set_context(sas_atrac3_t *atrac3, u32 context_addr);

void sas_envelope_set_simple(sas_envelope_t *env, u32 env1, u32 env2);
/* flag has a bit for each of the four that is to be set. */
void sas_envelope_set_types(sas_envelope_t *env, int flag, int a, int d, int s, int r);
void sas_envelope_set_rates(sas_envelope_t *env, int flag, int a, int d, int s, int r);
int sas_envelope_height(const sas_envelope_t *env);

void sas_voice_key_on(sas_voice_t *voice);
void sas_voice_key_off(sas_voice_t *voice);

void sas_init(sas_t *sas);
void sas_set_grain_size(sas_t *sas, int grain_size);
void sas_set_effect_type(sas_t *sas, int type);
void sas_set_effect_params(sas_t *sas, int delay, int feedback);
/* What the next sas_mix() costs on the Media Engine, in microseconds. */
int sas_estimate_mix_us(const sas_t *sas);
/* in is mixed in, too, unless its address is 0. */
void sas_mix(sas_t *sas, u32 out_addr, u32 in_addr, int left_vol, int right_vol);
void sas_do_state(PointerWrap *p, sas_t *sas);

/* The delay lines of the current preset. The preset and its parameters have to be set first. */
void sas_reverb_do_state(PointerWrap *p, sas_reverb_t *reverb);

#ifdef __cplusplus
}
#endif
