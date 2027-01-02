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

#include <string.h>

#include "Common/LogOnce.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/HLE/MediaEngineC.h"
#include "Core/HLE/scePower.h"
#include "Core/HW/SasAudio.h"
#include "Core/MemMapC.h"
#include "Core/Util/AudioFormat.h"

static const u8 vag_filters[16][2] = {
	{   0,   0 },
	{  60,   0 },
	{ 115,  52 },
	{  98,  55 },
	{ 122,  60 },
	/* Everything past index 4 is the hardware reading off the end of its own table, so this is
	 * garbage extra values. */
	{   0,   0 },
	{   0,   0 },
	{  52,   0 },
	{  55,   2 },
	{  60, 125 },
	{   0,   0 },
	{   0,  91 },
	{   0,   0 },
	{   2, 216 },
	{ 125,   6 },
	{   0, 151 }
};

void vag_decoder_start(vag_decoder_t *vag, u32 data, u32 size, bool loop)
{
	vag->loop_enabled       = loop;
	vag->loop_at_next_block = false;
	vag->loop_start_block   = -1;
	vag->num_blocks         = size / 16;
	vag->end                = false;
	vag->data               = data;
	vag->read               = data;
	vag->cur_sample         = 28;
	vag->cur_block          = -1;
	vag->s1                 = 0;   /* per block? */
	vag->s2                 = 0;
}

/* False at the end. */
static bool vag_decode_block(vag_decoder_t *vag, const u8 *readp)
{
	const int predict_nr   = readp[0] >> 4;
	const int shift_factor = readp[0] & 0xF;
	const int coef1        = vag_filters[predict_nr][0];
	const int coef2        = -vag_filters[predict_nr][1];
	int s1                 = vag->s1;
	int s2                 = vag->s2;
	int i;

	switch (readp[1])
	{
	case 7:
		VERBOSE_LOG(LOG_SasMix, "VAG ending block at %d", vag->cur_block);
		vag->end = true;
		return false;
	case 6:
		vag->loop_start_block = vag->cur_block;
		break;
	case 3:
		if (vag->loop_enabled)
			vag->loop_at_next_block = true;
		break;
	}

	for (i = 0; i < 28; i += 2)
	{
		const u8 d        = readp[2 + i / 2];
		const int sample1 = (s16)((d & 0xF) << 12) >> shift_factor;
		const int sample2 = (s16)((d & 0xF0) << 8) >> shift_factor;

		s2                  = clamp_s16(sample1 + ((s1 * coef1 + s2 * coef2) >> 6));
		s1                  = clamp_s16(sample2 + ((s2 * coef1 + s1 * coef2) >> 6));
		vag->samples[i]     = s2;
		vag->samples[i + 1] = s1;
	}

	vag->s1         = s1;
	vag->s2         = s2;
	vag->cur_sample = 0;
	vag->cur_block++;
	return true;
}

static void vag_decoder_get(vag_decoder_t *vag, s16 *out, int count)
{
	u32 read = vag->read;
	int i    = 0;

	if (!vag->end && !IsValidRange(vag->read, vag->num_blocks * 16))
	{
		WARN_LOG_ONCE(badvagaddr, LOG_SasMix, "Bad VAG samples address? %08x / %d", vag->read, vag->num_blocks);
	}
	else
	{
		while (i < count && !vag->end)
		{
			int part;

			if (vag->cur_sample == 28)
			{
				if (vag->loop_at_next_block)
				{
					VERBOSE_LOG(LOG_SasMix, "Looping VAG from block %d/%d to %d", vag->cur_block, vag->num_blocks, vag->loop_start_block);
					/* data starts at cur_block = -1. */
					read                    = vag->data + 16 * vag->loop_start_block + 16;
					vag->read               = read;
					vag->cur_block          = vag->loop_start_block;
					vag->loop_at_next_block = false;
				}
				if (vag->cur_block == vag->num_blocks - 1)
				{
					vag->end = true;
					break;
				}
				if (!vag_decode_block(vag, GetPointerUnchecked(read)))
					break;
				read += 16;
			}
			part = 28 - vag->cur_sample;
			if (part > count - i)
				part = count - i;
			memcpy(&out[i], &vag->samples[vag->cur_sample], part * sizeof(s16));
			vag->cur_sample += part;
			i               += part;
		}
		if (!vag->end)
			vag->read = read;
	}
	memset(&out[i], 0, (count - i) * sizeof(s16));
}

static void vag_decoder_do_state(PointerWrap *p, vag_decoder_t *vag)
{
	const int ver = state_section(p, "VagDecoder", 1, 2);

	if (!ver)
		return;

	if (ver >= 2)
	{
		STATE_DO(p, vag->samples);
	}
	else
	{
		int old[28];
		int i;

		memset(old, 0, sizeof(old));
		STATE_DO(p, old);
		for (i = 0; i < 28; i++)
			vag->samples[i] = old[i];
	}
	STATE_DO(p, vag->cur_sample);
	STATE_DO(p, vag->data);
	STATE_DO(p, vag->read);
	STATE_DO(p, vag->cur_block);
	STATE_DO(p, vag->loop_start_block);
	STATE_DO(p, vag->num_blocks);
	STATE_DO(p, vag->s1);
	STATE_DO(p, vag->s2);
	STATE_DO(p, vag->loop_enabled);
	STATE_DO(p, vag->loop_at_next_block);
	STATE_DO(p, vag->end);
	if (state_loading(p) && (vag->cur_sample < 0 || vag->cur_sample > 28))
	{
		vag->cur_sample = 28;
		state_fail(p);
	}
	state_section_end(p, "VagDecoder");
}

void sas_atrac3_set_context(sas_atrac3_t *atrac3, u32 context_addr)
{
	atrac3->context_addr = context_addr;
	/* Note: On hardware, atrac_id is also stored in the loopNum member of the context.
	 * But we don't actually mirror our struct to memory, so it doesn't really matter. */
	atrac3->atrac_id     = AtracSasBindContextAndGetID(context_addr);
	atrac3->pos          = 0;
	atrac3->count        = 0;
	atrac3->end          = false;
}

static void sas_atrac3_get(sas_atrac3_t *atrac3, s16 *out, int count)
{
	int finish = 0;

	if (atrac3->atrac_id < 0)
	{
		memset(out, 0, count * sizeof(s16));
		atrac3->end = true;
		return;
	}

	for (;;)
	{
		const int take = atrac3->count > count ? count : atrac3->count;

		if (take > 0)
		{
			memcpy(out, &atrac3->samples[atrac3->pos], take * sizeof(s16));
			atrac3->pos   += take;
			atrac3->count -= take;
			out           += take;
			count         -= take;
		}
		if (finish || count == 0)
			break;
		atrac3->pos   = 0;
		atrac3->count = 0;
		AtracSasDecodeData(atrac3->atrac_id, (u8 *)atrac3->samples, &atrac3->count, &finish);
		if (atrac3->count <= 0)
		{
			atrac3->count = 0;
			finish        = 1;
		}
	}
	/* Past the end of the data is silence, as for PCM and VAG voices. */
	memset(out, 0, count * sizeof(s16));
	atrac3->end = finish != 0;
}

static void sas_atrac3_do_state(PointerWrap *p, sas_atrac3_t *atrac3)
{
	const int ver = state_section(p, "SasAtrac3", 1, 3);

	if (!ver)
		return;

	STATE_DO(p, atrac3->context_addr);
	STATE_DO(p, atrac3->atrac_id);
	if (state_loading(p))
		AtracSasResume(atrac3->atrac_id);
	if (ver >= 2)
		STATE_DO(p, atrac3->end);
	/* Samples decoded and not yet mixed, or a load would play them twice or skip them. */
	if (ver >= 3)
	{
		int queued = atrac3->count * (int)sizeof(s16);

		STATE_DO(p, queued);
		if (state_loading(p))
		{
			atrac3->pos   = 0;
			atrac3->count = 0;
			if (queued < 0 || queued > (int)sizeof(atrac3->samples) || (size_t)queued > state_remaining(p))
			{
				state_fail(p);
				return;
			}
			atrac3->count = queued / (int)sizeof(s16);
		}
		state_do(p, &atrac3->samples[atrac3->pos], queued);
	}
	state_section_end(p, "SasAtrac3");
}

enum {
	/* Okay, this one isn't a real value but it might be. */
	STATE_KEYON_STEP = -42,

	/* Actual PSP values. */
	STATE_KEYON      = -2,
	STATE_OFF        = -1,
	STATE_ATTACK     = 0,
	STATE_DECAY      = 1,
	STATE_SUSTAIN    = 2,
	STATE_RELEASE    = 3
};

static int simple_rate(int n)
{
	int rate;

	n &= 0x7F;
	if (n == 0x7F)
		return 0;
	rate = ((7 - (n & 0x3)) << 26) >> (n >> 2);
	return rate == 0 ? 1 : rate;
}

static int exponent_rate(int n)
{
	int rate;

	n &= 0x7F;
	if (n == 0x7F)
		return 0;
	rate = ((7 - (n & 0x3)) << 24) >> (n >> 2);
	return rate == 0 ? 1 : rate;
}

static int halving_rate(int n)
{
	return n == 0 ? 0x7FFFFFFF : (int)(0x80000000u >> n);
}

static int release_rate(int type, int n)
{
	if (n == 31)
		return 0;
	if (type != PSP_SAS_ADSR_CURVE_MODE_LINEAR_DECREASE)
		return halving_rate(n);
	if (n == 30)
		return 0x40000000;
	if (n == 29)
		return 1;
	return 0x10000000 >> n;
}

static void fix_sustain_type(sas_envelope_t *env)
{
	/* The sustain goes up forever in Rockman Dash 2 otherwise. */
	if (psp_compat_flags()->RockmanDash2SoundFix && env->sustain_type == PSP_SAS_ADSR_CURVE_MODE_LINEAR_INCREASE)
		env->sustain_type = PSP_SAS_ADSR_CURVE_MODE_LINEAR_DECREASE;
}

void sas_envelope_set_types(sas_envelope_t *env, int flag, int a, int d, int s, int r)
{
	if (flag & 0x1)
		env->attack_type = a;
	if (flag & 0x2)
		env->decay_type = d;
	if (flag & 0x4)
		env->sustain_type = s;
	if (flag & 0x8)
		env->release_type = r;
	fix_sustain_type(env);
}

void sas_envelope_set_rates(sas_envelope_t *env, int flag, int a, int d, int s, int r)
{
	if (flag & 0x1)
		env->attack_rate = a;
	if (flag & 0x2)
		env->decay_rate = d;
	if (flag & 0x4)
		env->sustain_rate = s;
	if (flag & 0x8)
		env->release_rate = r;
}

void sas_envelope_set_simple(sas_envelope_t *env, u32 env1, u32 env2)
{
	env->attack_rate   = simple_rate(env1 >> 8);
	env->attack_type   = (env1 & 0x8000) == 0 ? PSP_SAS_ADSR_CURVE_MODE_LINEAR_INCREASE : PSP_SAS_ADSR_CURVE_MODE_LINEAR_BENT;
	env->decay_rate    = halving_rate((env1 >> 4) & 0xF);
	env->decay_type    = PSP_SAS_ADSR_CURVE_MODE_EXPONENT_DECREASE;
	env->sustain_type  = (env2 >> 14) & 3;
	env->sustain_rate  = env->sustain_type == PSP_SAS_ADSR_CURVE_MODE_EXPONENT_DECREASE ? exponent_rate(env2 >> 6) : simple_rate(env2 >> 6);
	env->release_type  = (env2 & 0x0020) == 0 ? PSP_SAS_ADSR_CURVE_MODE_LINEAR_DECREASE : PSP_SAS_ADSR_CURVE_MODE_EXPONENT_DECREASE;
	env->release_rate  = release_rate(env->release_type, env2 & 0x1F);
	env->sustain_level = ((env1 & 0xF) + 1) << 26;
	fix_sustain_type(env);
}

int sas_envelope_height(const sas_envelope_t *env)
{
	return (int)(env->height > PSP_SAS_ENVELOPE_HEIGHT_MAX ? PSP_SAS_ENVELOPE_HEIGHT_MAX : env->height);
}

static INLINE void envelope_set_state(sas_envelope_t *env, int state)
{
	if (env->height > PSP_SAS_ENVELOPE_HEIGHT_MAX)
		env->height = PSP_SAS_ENVELOPE_HEIGHT_MAX;
	/* TODO: Also check for height < 0 and set to 0? */
	env->state = state;
}

static INLINE s64 envelope_walk(s64 height, int type, int rate)
{
	const s64 max = PSP_SAS_ENVELOPE_HEIGHT_MAX;
	s64 delta     = height - max;

	switch (type)
	{
	case PSP_SAS_ADSR_CURVE_MODE_LINEAR_INCREASE:
		return height + rate;
	case PSP_SAS_ADSR_CURVE_MODE_LINEAR_DECREASE:
		return height - rate;
	case PSP_SAS_ADSR_CURVE_MODE_LINEAR_BENT:
		return height + (height <= max * 3 / 4 ? rate : rate / 4);
	case PSP_SAS_ADSR_CURVE_MODE_EXPONENT_DECREASE:
		/* Flipping the sign so that we can shift in the top bits. */
		delta += (-delta * rate) >> 32;
		return delta + max - (s64)(((u64)(s64)rate + 3) / 4);
	case PSP_SAS_ADSR_CURVE_MODE_EXPONENT_INCREASE:
		delta += (-delta * rate) >> 32;
		return delta + 0x4000 + max;
	case PSP_SAS_ADSR_CURVE_MODE_DIRECT:
		return rate;
	}
	return height;
}

static INLINE void envelope_step(sas_envelope_t *env)
{
	switch (env->state)
	{
	case STATE_ATTACK:
		env->height = envelope_walk(env->height, env->attack_type, env->attack_rate);
		if (env->height >= PSP_SAS_ENVELOPE_HEIGHT_MAX || env->height < 0)
			envelope_set_state(env, STATE_DECAY);
		break;
	case STATE_DECAY:
		env->height = envelope_walk(env->height, env->decay_type, env->decay_rate);
		if (env->height < env->sustain_level)
			envelope_set_state(env, STATE_SUSTAIN);
		break;
	case STATE_SUSTAIN:
		env->height = envelope_walk(env->height, env->sustain_type, env->sustain_rate);
		if (env->height <= 0)
		{
			env->height = 0;
			env->state  = STATE_RELEASE;
		}
		break;
	case STATE_RELEASE:
		env->height = envelope_walk(env->height, env->release_type, env->release_rate);
		if (env->height <= 0)
		{
			env->height = 0;
			env->state  = STATE_OFF;
		}
		break;
	case STATE_KEYON:
		env->height = 0;
		env->state  = STATE_KEYON_STEP;
		break;
	case STATE_KEYON_STEP:
		/* This entire state is pretty much a hack to reproduce PSP behavior.
		 * The STATE_KEYON state is a real state, but not sure how it switches.
		 * It takes 32 steps at 0 for keyon to "kick in", 31 should shift to 0 anyway. */
		env->height++;
		if (env->height >= 31)
		{
			env->height = 0;
			env->state  = STATE_ATTACK;
		}
		break;
	}
}

static void envelope_do_state(PointerWrap *p, sas_envelope_t *env)
{
	const int ver = state_section(p, "ADSREnvelope", 1, 2);

	if (!ver)
		return;

	STATE_DO(p, env->attack_rate);
	STATE_DO(p, env->decay_rate);
	STATE_DO(p, env->sustain_rate);
	STATE_DO(p, env->release_rate);
	STATE_DO(p, env->attack_type);
	STATE_DO(p, env->decay_type);
	STATE_DO(p, env->sustain_type);
	STATE_DO(p, env->sustain_level);
	STATE_DO(p, env->release_type);
	STATE_DO(p, env->state);
	if (ver < 2)
	{
		if (env->state == 4)
			env->state = STATE_OFF;
		state_skip(p, sizeof(int));
	}
	STATE_DO(p, env->height);
	state_section_end(p, "ADSREnvelope");
}

void sas_voice_key_on(sas_voice_t *voice)
{
	envelope_set_state(&voice->envelope, STATE_KEYON);
	if (voice->type == VOICETYPE_VAG)
	{
		if (!IsValidAddress(voice->vag_addr))
		{
			ERROR_LOG(LOG_SasMix, "Invalid VAG address %08x", voice->vag_addr);
			return;
		}
		vag_decoder_start(&voice->vag, voice->vag_addr, voice->vag_size, voice->loop);
	}
	voice->playing     = true;
	voice->on          = true;
	voice->paused      = false;
	voice->sample_frac = 0;
}

void sas_voice_key_off(sas_voice_t *voice)
{
	voice->on = false;
	envelope_set_state(&voice->envelope, STATE_RELEASE);
}

static void pcm_get(sas_voice_t *voice, s16 *out, int count)
{
	if (count > 0 && !voice->on)
		voice->pcm_index = 0;
	while (count > 0 && voice->on)
	{
		int size = voice->pcm_size - voice->pcm_index;

		if (size > count)
			size = count;
		if (size > 0)
		{
			const u8 *src = GetPointerRangeOrException(voice->pcm_addr + voice->pcm_index * sizeof(s16), size * sizeof(s16));

			if (src)
				memcpy(out, src, size * sizeof(s16));
			else
				memset(out, 0, size * sizeof(s16));
			voice->pcm_index += size;
			out              += size;
			count            -= size;
		}
		if (voice->pcm_index >= voice->pcm_size)
		{
			/* All out, quit.  We'll end in voice_ended(). */
			if (!voice->loop || voice->pcm_loop_pos >= voice->pcm_size)
				break;
			voice->pcm_index = voice->pcm_loop_pos;
		}
	}
	memset(out, 0, count * sizeof(s16));
}

static void voice_read(sas_voice_t *voice, s16 *out, int count)
{
	switch (voice->type)
	{
	case VOICETYPE_VAG:
		vag_decoder_get(&voice->vag, out, count);
		break;
	case VOICETYPE_PCM:
		pcm_get(voice, out, count);
		break;
	case VOICETYPE_ATRAC3:
		sas_atrac3_get(&voice->atrac3, out, count);
		break;
	default:
		memset(out, 0, count * sizeof(s16));
		break;
	}
}

static bool voice_ended(const sas_voice_t *voice)
{
	switch (voice->type)
	{
	case VOICETYPE_VAG:
		return voice->vag.end;
	case VOICETYPE_PCM:
		return voice->pcm_index >= voice->pcm_size;
	case VOICETYPE_ATRAC3:
		return voice->atrac3.end;
	default:
		return false;
	}
}

static void voice_do_state(PointerWrap *p, sas_voice_t *voice)
{
	const int ver = state_section(p, "SasVoice", 1, 3);

	if (!ver)
		return;

	STATE_DO(p, voice->playing);
	STATE_DO(p, voice->paused);
	STATE_DO(p, voice->on);
	STATE_DO(p, voice->type);
	STATE_DO(p, voice->vag_addr);
	STATE_DO(p, voice->vag_size);
	STATE_DO(p, voice->pcm_addr);
	STATE_DO(p, voice->pcm_size);
	STATE_DO(p, voice->pcm_index);
	if (ver >= 2)
		STATE_DO(p, voice->pcm_loop_pos);
	STATE_DO(p, voice->sample_rate);
	STATE_DO(p, voice->sample_frac);
	STATE_DO(p, voice->pitch);
	STATE_DO(p, voice->loop);
	/* We set loop incorrectly before, and always looped.
	 * Let's keep always looping, since it's usually right. */
	if (ver < 2 && voice->type == VOICETYPE_PCM)
		voice->loop = true;
	STATE_DO(p, voice->noise_freq);
	STATE_DO(p, voice->volume_left);
	STATE_DO(p, voice->volume_right);
	/* There were extra variables here that were for the same purpose. */
	if (ver < 3)
		state_skip(p, 2 * sizeof(int));
	STATE_DO(p, voice->effect_left);
	STATE_DO(p, voice->effect_right);
	STATE_DO(p, voice->resample_hist);
	envelope_do_state(p, &voice->envelope);
	vag_decoder_do_state(p, &voice->vag);
	sas_atrac3_do_state(p, &voice->atrac3);
	state_section_end(p, "SasVoice");
}

void sas_reverb_do_state(PointerWrap *p, sas_reverb_t *reverb)
{
	int size;
	int16_t *history = sas_reverb_history(reverb, &size);
	int saved        = size;

	STATE_DO(p, saved);
	STATE_DO(p, reverb->pos);
	if (state_loading(p) && (saved != size || !sas_reverb_pos_valid(reverb, reverb->pos)))
	{
		state_fail(p);
		sas_reverb_set_preset(reverb, reverb->preset);
		return;
	}
	state_do(p, history, size * sizeof(*history));
}

void sas_init(sas_t *sas)
{
	int i;

	memset(sas, 0, sizeof(*sas));
	sas->max_voices    = PSP_SAS_VOICES_MAX;
	sas->sample_rate   = 44100;
	sas->output_mode   = PSP_SAS_OUTPUTMODE_MIXED;
	sas->effect.type   = PSP_SAS_EFFECT_TYPE_OFF;
	sas->effect.dry_on = 1;
	sas_reverb_init(&sas->reverb);
	for (i = 0; i < PSP_SAS_VOICES_MAX; i++)
	{
		sas_voice_t *voice = &sas->voices[i];

		voice->sample_rate           = 44100;
		voice->pitch                 = PSP_SAS_PITCH_BASE;
		voice->volume_left           = PSP_SAS_VOL_MAX;
		voice->volume_right          = PSP_SAS_VOL_MAX;
		voice->effect_left           = PSP_SAS_VOL_MAX;
		voice->effect_right          = PSP_SAS_VOL_MAX;
		voice->envelope.decay_type   = PSP_SAS_ADSR_CURVE_MODE_LINEAR_DECREASE;
		voice->envelope.sustain_type = PSP_SAS_ADSR_CURVE_MODE_LINEAR_DECREASE;
		voice->envelope.release_type = PSP_SAS_ADSR_CURVE_MODE_LINEAR_DECREASE;
		voice->envelope.state        = STATE_OFF;
		voice->vag.cur_block         = -1;
		voice->vag.loop_start_block  = -1;
		voice->vag.end               = true;
		voice->atrac3.atrac_id       = -1;
	}
}

void sas_set_grain_size(sas_t *sas, int grain_size)
{
	sas->grain_size = grain_size;
	memset(sas->mix, 0, sizeof(sas->mix));
	memset(sas->send, 0, sizeof(sas->send));
}

/* Hardware takes this long to mix a grain on the Media Engine (measured with
 * audio/timing/sastiming) at 222MHz: a fixed 110us plus 0.49us per sample of grain, plus per
 * playing voice and sample 0.445us + 0.0675us per unit of pitch ratio for VAG (a faster voice
 * decodes more ADPCM), 0.405us + 0.0675us for PCM and 0.41us for noise, plus 0.64us per sample
 * when a reverb type is set (the type doesn't matter; wet with no reverb type is free). Linear to
 * within 1% from 64 to 2048 samples and 0 to 32 voices - 32 VAG voices at 512 samples take 8.7ms. */
int sas_estimate_mix_us(const sas_t *sas)
{
	float us = 110.0f + 0.49f * sas->grain_size;
	int v;

	for (v = 0; v < PSP_SAS_VOICES_MAX; v++)
	{
		const sas_voice_t *voice = &sas->voices[v];
		const float pitch_ratio  = voice->pitch / (float)PSP_SAS_PITCH_BASE;
		float per_sample;

		if (!voice->playing || voice->paused)
			continue;
		switch (voice->type)
		{
		case VOICETYPE_PCM:
			per_sample = 0.405f + 0.0675f * pitch_ratio;
			break;
		case VOICETYPE_NOISE:
		case VOICETYPE_TRIWAVE:
		case VOICETYPE_PULSEWAVE:
			per_sample = 0.41f;
			break;
		default:
			per_sample = 0.445f + 0.0675f * pitch_ratio;
			break;
		}
		us += per_sample * sas->grain_size;
	}
	if (sas->effect.type >= 0 && sas->effect.wet_on)
		us += 0.64f * sas->grain_size;
	return PowerScaleFromDefaultClock((int)us);
}

static void mix_voice(sas_t *sas, sas_voice_t *voice)
{
	const int grain = sas->grain_size;
	const int pitch = voice->pitch;
	const bool key  = voice->envelope.state == STATE_KEYON;
	u32 frac        = voice->sample_frac;
	int delay       = 0;
	int read_pos    = 2;
	bool interp;
	int to_read, end, i;

	if ((voice->type == VOICETYPE_VAG && !voice->vag_addr) || (voice->type == VOICETYPE_PCM && !voice->pcm_addr))
		return;

	/* This feels a bit hacky.  The first 32 samples after a keyon are 0s. */
	if (key)
	{
		const bool ignore_pitch = voice->type == VOICETYPE_PCM && pitch > PSP_SAS_PITCH_BASE;

		delay = ignore_pitch ? 32 : (32 * (u32)pitch) >> PSP_SAS_PITCH_BASE_SHIFT;
		/* VAG seems to have an extra sample delay (not shared by PCM.) */
		if (voice->type == VOICETYPE_VAG)
			delay++;
	}

	/* Resample to the correct pitch, writing exactly grain samples. The buffer fits 4x that, as
	 * the max pitch is 0x4000. Two passes: First read, then resample. */
	sas->temp[0] = voice->resample_hist[0];
	sas->temp[1] = voice->resample_hist[1];
	to_read      = (frac + pitch * (grain > delay ? grain - delay : 0)) >> PSP_SAS_PITCH_BASE_SHIFT;
	if ((u32)to_read > PSP_SAS_MAX_GRAIN * 4 + 16)
	{
		ERROR_LOG(LOG_sceSas, "Too many samples to read (%d)! This shouldn't happen.", to_read);
		to_read = PSP_SAS_MAX_GRAIN * 4 + 16;
	}
	if (key)
	{
		read_pos = 0;
		to_read += 2;
	}
	voice_read(voice, &sas->temp[read_pos], to_read);
	end = read_pos + to_read;

	/* Walk the curve.  This means we'll reach ATTACK already, likely.
	 * This matches the results of tests (but maybe we can just remove the STATE_KEYON_STEP hack.) */
	for (i = 0; i < delay; i++)
		envelope_step(&voice->envelope);

	interp = pitch != PSP_SAS_PITCH_BASE || (frac & PSP_SAS_PITCH_MASK) != 0;
	for (i = delay; i < grain; i++)
	{
		const s16 *s = &sas->temp[frac >> PSP_SAS_PITCH_BASE_SHIFT];
		int sample   = s[0];
		int height;

		/* Two-tap linear interpolation. The hardware does the same, unlike the PSX there's no
		 * bicubic lookup table etc. */
		if (interp)
			sample -= ((s[0] - s[1]) * (int)(frac & PSP_SAS_PITCH_MASK)) >> PSP_SAS_PITCH_BASE_SHIFT;
		frac += pitch;

		/* The maximum envelope height is 1 << 30. Reduce it to 15 bits.
		 * Round up by adding (1 << 14) first, then scale by it before we scale by volumes. */
		height = (sas_envelope_height(&voice->envelope) + (1 << 14)) >> 15;
		envelope_step(&voice->envelope);
		sample = ((sample * height) + (1 << 14)) >> 15;

		/* We mix into this 32-bit temp buffer and clip in a second loop. */
		sas->mix[i * 2]      += (sample * voice->volume_left) >> 12;
		sas->mix[i * 2 + 1]  += (sample * voice->volume_right) >> 12;
		sas->send[i * 2]     += (sample * voice->effect_left) >> 12;
		sas->send[i * 2 + 1] += (sample * voice->effect_right) >> 12;
	}

	voice->resample_hist[0] = sas->temp[end - 2];
	voice->resample_hist[1] = sas->temp[end - 1];
	voice->sample_frac      = frac - (end - 2) * PSP_SAS_PITCH_BASE;

	if (voice_ended(voice))
	{
		voice->envelope.state  = STATE_OFF;
		voice->envelope.height = 0;
	}
	if (voice->envelope.state == STATE_OFF)
	{
		voice->playing = false;
		voice->on      = false;
	}
}

static void apply_effect(sas_t *sas)
{
	const int frames = sas->grain_size / 2;
	int i;

	/* First, downsample the send buffer to 22khz. We do this naively for now. */
	for (i = 0; i < frames; i++)
	{
		sas->send_downsampled[i * 2]     = clamp_s16(sas->send[i * 4]);
		sas->send_downsampled[i * 2 + 1] = clamp_s16(sas->send[i * 4 + 1]);
	}

	/* Volume max is 0x1000, while our factor is up to 0x8000. Shifting left by 3 fixes that. */
	sas_reverb_process(&sas->reverb, sas->send_processed, sas->send_downsampled, frames,
		(uint16_t)(sas->effect.left_vol << 3), (uint16_t)(sas->effect.right_vol << 3));
}

static void write_mixed(sas_t *sas, s16 *out, const s16 *in, int left_vol, int right_vol)
{
	const bool dry = sas->effect.dry_on != 0;
	const bool wet = sas->effect.wet_on != 0;
	const int n    = sas->grain_size * 2;
	const s32 *mix = sas->mix;
	const s16 *fx  = sas->send_processed;
	int i;

	if (wet)
		apply_effect(sas);

	if (!in && dry && wet)
	{
		for (i = 0; i < n; i++)
			out[i] = clamp_s16(mix[i] + fx[i]);
	}
	else if (!in && dry)
	{
		for (i = 0; i < n; i++)
			out[i] = clamp_s16(mix[i]);
	}
	else
	{
		for (i = 0; i < n; i++)
		{
			int sample = in ? (in[i] * ((i & 1) ? right_vol : left_vol)) >> 12 : 0;

			if (dry)
				sample += mix[i];
			if (wet)
				sample += fx[i];
			out[i] = clamp_s16(sample);
		}
	}
}

void sas_mix(sas_t *sas, u32 out_addr, u32 in_addr, int left_vol, int right_vol)
{
	const int grain    = sas->grain_size;
	const size_t bytes = grain * 2 * sizeof(s32);
	/* The raw mode has the four channels one after the other. */
	const bool raw     = sas->output_mode != PSP_SAS_OUTPUTMODE_MIXED;
	const s16 *in      = NULL;
	s16 *out;
	int i;

	for (i = 0; i < PSP_SAS_VOICES_MAX; i++)
	{
		if (sas->voices[i].playing && !sas->voices[i].paused)
			mix_voice(sas, &sas->voices[i]);
	}

	out = (s16 *)GetPointerWriteRangeOrException(out_addr, (raw ? 8 : 4) * grain);
	if (in_addr)
		in = (const s16 *)GetPointerRangeOrException(in_addr, 4 * grain);
	if (!out)
	{
		WARN_LOG(LOG_sceSas, "Bad SAS Mix output address: %08x, grain=%d", out_addr, grain);
	}
	else if (!raw)
	{
		write_mixed(sas, out, in, left_vol, right_vol);
	}
	else
	{
		WARN_LOG_ONCE(sasraw, LOG_SasMix, "sceSasCore: raw outputMode");
		for (i = 0; i < grain; i++)
		{
			out[i]             = clamp_s16(sas->mix[i * 2]);
			out[i + grain]     = clamp_s16(sas->mix[i * 2 + 1]);
			out[i + grain * 2] = clamp_s16(sas->send[i * 2]);
			out[i + grain * 3] = clamp_s16(sas->send[i * 2 + 1]);
		}
	}
	memset(sas->mix, 0, bytes);
	memset(sas->send, 0, bytes);
}

/* http://psx.rules.org/spu.txt has some information about setting up the delay time by modifying the delay preset.
 * See http://report.ppsspp.org/logs/kind/772 for a list of games that use different types. Maybe can help us figure out
 * which is which. */
void sas_set_effect_type(sas_t *sas, int type)
{
	if (type == sas->effect.type)
		return;
	sas->effect.type = type;
	sas_reverb_set_preset(&sas->reverb, type);
}

void sas_set_effect_params(sas_t *sas, int delay, int feedback)
{
	sas->effect.delay    = delay;
	sas->effect.feedback = feedback;
	/* Echo and Delay compute most of their parameters from these; the rest ignore them. */
	sas_reverb_set_params(&sas->reverb, delay, feedback);
}

void sas_do_state(PointerWrap *p, sas_t *sas)
{
	const int ver = state_section(p, "SasInstance", 1, 2);
	int n         = PSP_SAS_VOICES_MAX;
	int grain, i;

	if (!ver)
		return;

	if (state_loading(p))
		sas_init(sas);
	STATE_DO(p, sas->grain_size);
	if (sas->grain_size > PSP_SAS_MAX_GRAIN)
	{
		ERROR_LOG(LOG_SaveState, "Bad SAS grain size %d", sas->grain_size);
		sas->grain_size = 0;
		state_fail(p);
		return;
	}
	if (sas->grain_size < 0)
		sas->grain_size = 0;
	grain = sas->grain_size;

	STATE_DO(p, sas->max_voices);
	STATE_DO(p, sas->sample_rate);
	STATE_DO(p, sas->output_mode);
	if (state_loading(p) && (sas->max_voices < 0 || sas->max_voices > PSP_SAS_VOICES_MAX))
		sas->max_voices = PSP_SAS_VOICES_MAX;

	if (grain > 0)
	{
		state_do(p, sas->mix, grain * 2 * sizeof(s32));
		state_do(p, sas->send, grain * 2 * sizeof(s32));
		/* There was a buffer here that kept nothing from one mix to the next. */
		if (!state_loading(p))
			memset(sas->temp, 0, sizeof(sas->temp));
		state_do(p, sas->temp, (grain * 4 + 3) * sizeof(s16));
	}

	STATE_DO(p, n);
	if (n != PSP_SAS_VOICES_MAX)
	{
		ERROR_LOG(LOG_SaveState, "Wrong number of SAS voices");
		state_fail(p);
		return;
	}
	for (i = 0; i < PSP_SAS_VOICES_MAX; i++)
		voice_do_state(p, &sas->voices[i]);
	STATE_DO(p, sas->effect);
	if (state_loading(p))
	{
		sas_reverb_set_preset(&sas->reverb, sas->effect.type);
		/* The preset alone would leave Echo/Delay at their defaults, since those two compute
		 * their parameters from the delay/feedback we just restored. */
		sas_reverb_set_params(&sas->reverb, sas->effect.delay, sas->effect.feedback);
	}
	if (ver >= 2)
		sas_reverb_do_state(p, &sas->reverb);
	state_section_end(p, "SasInstance");
}
