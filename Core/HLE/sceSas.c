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
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.
 *
 * SAS is a software mixing engine that runs on the Media Engine CPU. We just HLE it.
 * This is a very rough implementation that needs lots of work.
 *
 * This file just contains the API, the real stuff is in HW/SasAudio.c.
 *
 * JPCSP is, as it often is, a pretty good reference although I didn't actually use it much yet:
 * http://code.google.com/p/jpcsp/source/browse/trunk/src/jpcsp/HLE/modules150/sceSasCore.java
 *
 * This should be multithreaded and improved at some point. Some discussion here:
 * https://github.com/hrydgard/ppsspp/issues/1078 */

/* SAS is a software mixing engine that runs on the Media Engine CPU. We just HLE it.
 * This file just contains the API, the real stuff is in HW/SasAudio.c.
 *
 * JPCSP is, as it often is, a pretty good reference although I didn't actually use it much yet:
 * http://code.google.com/p/jpcsp/source/browse/trunk/src/jpcsp/HLE/modules150/sceSasCore.java */

#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>

#include "Common/LogOnce.h"
#include "Common/Thread/ThreadUtil.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/MediaEngineC.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceSas.h"
#include "Core/HW/SasAudio.h"
#include "Core/MemMapC.h"

/* TODO - allow more than one, associating each with one Core pointer (passed in to all the functions)
 * No known games use more than one instance of Sas though. */
static sas_t sas;

enum {
	THREAD_DISABLED,
	THREAD_READY,
	THREAD_QUEUED
};

typedef struct
{
	u32 out_addr;
	u32 in_addr;
	int left_vol;
	int right_vol;
} mix_params_t;

static sthread_t *sas_thread;
/* The emulation thread queues a mix and the SAS thread moves it back to READY. */
static retro_atomic_int_t thread_state;
static retro_eventcount_t work_event;
static retro_eventcount_t done_event;
static mix_params_t mix_params;
static int mix_event = -1;

static void mix(const mix_params_t *m)
{
	sas_mix(&sas, m->out_addr, m->in_addr, m->left_vol, m->right_vol);
}

/* Until the state isn't the given one. */
static int wait_while(retro_eventcount_t *event, int state)
{
	int now;

	while ((now = retro_atomic_load_acquire_int(&thread_state)) == state)
	{
		const int key = retro_eventcount_prepare_wait(event);

		if (retro_atomic_load_acquire_int(&thread_state) == state)
			retro_eventcount_commit_wait(event, key);
		else
			retro_eventcount_cancel_wait(event);
	}
	return now;
}

static void thread_main(void *arg)
{
	(void)arg;
	SetCurrentThreadName("SAS");
	while (wait_while(&work_event, THREAD_READY) == THREAD_QUEUED)
	{
		mix(&mix_params);
		/* Fails only if the thread was disabled meanwhile. */
		retro_atomic_cas_int(&thread_state, THREAD_QUEUED, THREAD_READY);
		retro_eventcount_notify(&done_event);
	}
}

void __SasWaitForMix(void)
{
	if (sas_thread)
		wait_while(&done_event, THREAD_QUEUED);
}

/* For what changes a voice, or looks at one: NULL if there is no such voice. */
static sas_voice_t *get_voice(int voiceNum)
{
	if (voiceNum >= PSP_SAS_VOICES_MAX || voiceNum < 0)
		return NULL;
	__SasWaitForMix();
	return &sas.voices[voiceNum];
}

static void start_thread(void)
{
	if (!retro_eventcount_init(&work_event))
		return;
	if (retro_eventcount_init(&done_event))
	{
		retro_atomic_store_release_int(&thread_state, THREAD_READY);
		sas_thread = sthread_create(thread_main, NULL);
		if (sas_thread)
			return;
		retro_eventcount_free(&done_event);
	}
	retro_eventcount_free(&work_event);
}

static void stop_thread(void)
{
	if (!sas_thread)
		return;
	__SasWaitForMix();
	retro_atomic_store_release_int(&thread_state, THREAD_DISABLED);
	retro_eventcount_notify(&work_event);
	sthread_join(sas_thread);
	sas_thread = NULL;
	retro_eventcount_free(&work_event);
	retro_eventcount_free(&done_event);
}

static void mix_finish(u64 userdata, int cyclesLate)
{
	const SceUID threadID = (SceUID)userdata;
	u32 error;
	const SceUID verify = __KernelGetWaitID(threadID, WAITTYPE_HLEDELAY, &error);
	const u32 result    = __KernelGetWaitValue(threadID, &error);

	(void)cyclesLate;
	if (error == 0 && verify == 1)
	{
		/* Wait until it's actually complete before waking the thread. */
		__SasWaitForMix();
		__KernelResumeThreadFromWait64(threadID, result);
		__KernelReSchedule("woke from sas mix");
	}
	else
	{
		WARN_LOG(LOG_HLE, "Someone else woke up SAS-blocked thread?");
	}
}

void __SasInit(void)
{
	sas_init(&sas);
	mix_event = coretiming_register("SasMix", mix_finish);
	if (config_separate_sas_thread())
		start_thread();
}

void __SasDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceSas", 1, 2);

	if (!ver)
		return;

	/* Don't want to save the wrong stuff. */
	__SasWaitForMix();
	sas_do_state(p, &sas);
	if (ver >= 2)
	{
		STATE_DO(p, mix_event);
	}
	else
	{
		mix_event = -1;
		stop_thread();
	}
	mix_event = coretiming_restore(mix_event, "SasMix", mix_finish);
	state_section_end(p, "sceSas");
}

void __SasShutdown(void)
{
	stop_thread();
}

static u32 sceSasInit(u32 core, u32 grainSize, u32 maxVoices, u32 outputMode, u32 sampleRate)
{
	int i;

	if (!IsValidAddress(core) || (core & 0x3F) != 0)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_BAD_ADDRESS, "bad core address");
	if (maxVoices == 0 || maxVoices > PSP_SAS_VOICES_MAX)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_INVALID_MAX_VOICES, "bad max voices");
	if (grainSize < 0x40 || grainSize > 0x800 || (grainSize & 0x1F) != 0)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_INVALID_GRAIN, "bad grain size");
	if (outputMode != 0 && outputMode != 1)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_INVALID_OUTPUT_MODE, "bad output mode");
	if (sampleRate != 44100)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_INVALID_SAMPLE_RATE, "bad sample rate");

	__SasWaitForMix();
	sas_set_grain_size(&sas, grainSize);
	/* Seems like the maxVoices param is actually ignored for all intents and purposes. */
	sas.max_voices  = PSP_SAS_VOICES_MAX;
	sas.output_mode = outputMode;
	for (i = 0; i < sas.max_voices; i++)
	{
		sas.voices[i].sample_rate = sampleRate;
		sas.voices[i].playing     = false;
		sas.voices[i].loop        = false;
	}
	return hleLogInfo(LOG_sceSas, 0);
}

static u32 sceSasGetEndFlag(u32 core)
{
	u32 endFlag = 0;
	int i;

	(void)core;
	__SasWaitForMix();
	for (i = 0; i < sas.max_voices; i++)
	{
		if (!sas.voices[i].playing)
			endFlag |= 1u << i;
	}
	return hleLogVerbose(LOG_sceSas, endFlag);
}

static u32 run_mixer(u32 outAddr, u32 inAddr, int leftVol, int rightVol)
{
	mix_params_t m;
	int usec;

	m.out_addr  = outAddr;
	m.in_addr   = inAddr;
	m.left_vol  = leftVol;
	m.right_vol = rightVol;

	/* The cost is from the voices as they are before it: a mix running on the SAS thread ends
	 * voices, and an estimate taken alongside would depend on how far it had got. */
	__SasWaitForMix();
	usec = sas_estimate_mix_us(&sas);
	if (sas_thread && !IsVideoMemoryPending())
	{
		/* No other thread queues, and the last mix is done: the params are free to write. */
		mix_params = m;
		retro_atomic_store_release_int(&thread_state, THREAD_QUEUED);
		retro_eventcount_notify(&work_event);
	}
	else
	{
		mix(&m);
	}
	/* The mix runs on the Media Engine, after anything else it's busy with. */
	usec = MEScheduleJob(usec);

	/* Nothing can wait in an interrupt handler (the wait would go to the idle thread it runs on.) */
	if (__IsInInterrupt())
		return 0;
	/* No event, fall back. */
	if (mix_event == -1)
		return hleDelayResult(0, "sas core", usec);

	coretiming_schedule(US_TO_CYCLES(usec), mix_event, __KernelGetCurThread());
	__KernelWaitCurThread(WAITTYPE_HLEDELAY, 1, 0, 0, false, "sas core");
	return 0;
}

/* Runs the mixer */
static u32 _sceSasCore(u32 core, u32 outAddr)
{
	(void)core;
	if (!IsValidAddress(outAddr))
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_INVALID_PARAMETER, "invalid address");
	if (!__KernelIsDispatchEnabled())
		return hleLogError(LOG_sceSas, SCE_KERNEL_ERROR_CAN_NOT_WAIT, "dispatch disabled");

	return hleLogVerbose(LOG_sceSas, run_mixer(outAddr, 0, 0, 0));
}

/* Another way of running the mixer, the inoutAddr should be both input and output */
static u32 _sceSasCoreWithMix(u32 core, u32 inoutAddr, int leftVolume, int rightVolume)
{
	(void)core;
	if (!IsValidAddress(inoutAddr))
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_INVALID_PARAMETER, "invalid address");
	if (sas.output_mode == PSP_SAS_OUTPUTMODE_RAW)
		return hleLogError(LOG_sceSas, SCE_KERNEL_ERROR_BAD_ARGUMENT, "unsupported outputMode");
	if (!__KernelIsDispatchEnabled())
		return hleLogError(LOG_sceSas, SCE_KERNEL_ERROR_CAN_NOT_WAIT, "dispatch disabled");

	return hleLogVerbose(LOG_sceSas, run_mixer(inoutAddr, inoutAddr, leftVolume, rightVolume));
}

static u32 sceSasSetVoice(u32 core, int voiceNum, u32 vagAddr, int size, int loop)
{
	sas_voice_t *v = get_voice(voiceNum);
	bool reset;

	(void)core;
	if (!v)
		return hleLogVerbose(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voicenum");
	if (size == 0)
		return hleLogDebug(LOG_sceSas, SCE_SAS_ERROR_INVALID_PARAMETER, "invalid size %d", size);
	if (((u32)size & 0xF) != 0)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_PARAMETER, "invalid size %d", size);
	if (loop != 0 && loop != 1)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_LOOP_POS, "invalid loop mode %d", loop);
	if (!IsValidAddress(vagAddr))
		return hleLogError(LOG_sceSas, 0, "Ignoring invalid VAG audio address %08x", vagAddr);
	if (v->type == VOICETYPE_ATRAC3)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_ATRAC3_ALREADY_SET, "voice is already ATRAC3");

	/* POSSIBLE HACK
	 * SetVoice with negative sizes returns OK (0) unlike SetVoicePCM, but should not
	 * play any audio, it seems. So let's bail and not do anything.
	 * Needs more rigorous testing perhaps, but this fixes issue https://github.com/hrydgard/ppsspp/issues/5652
	 * while being fairly low risk to other games. */
	if (size < 0)
		size = 0;

	reset       = v->type != VOICETYPE_VAG || v->vag_addr != vagAddr || v->vag_size != (u32)size || v->loop != (loop != 0);
	v->type     = VOICETYPE_VAG;
	v->vag_addr = vagAddr;  /* Real VAG header is 0x30 bytes behind the vagAddr */
	v->vag_size = size;
	v->loop     = loop != 0;
	if (v->on)
		v->playing = true;
	if (reset)
		vag_decoder_start(&v->vag, vagAddr, size, loop != 0);
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasSetVoicePCM(u32 core, int voiceNum, u32 pcmAddr, int size, int loopPos)
{
	sas_voice_t *v = get_voice(voiceNum);

	(void)core;
	if (!v)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voicenum");
	if (size <= 0 || size > 0x10000)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_PCM_SIZE, "invalid size %d", size);
	if (loopPos >= size)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_INVALID_LOOP_POS, "bad loop pos");
	if (!IsValidAddress(pcmAddr))
		return hleLogError(LOG_sceSas, 0, "Ignoring invalid PCM audio address %08x", pcmAddr);
	if (v->type == VOICETYPE_ATRAC3)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_ATRAC3_ALREADY_SET, "voice is already ATRAC3");

	v->type         = VOICETYPE_PCM;
	v->pcm_addr     = pcmAddr;
	v->pcm_size     = size;
	v->pcm_index    = 0;
	v->pcm_loop_pos = loopPos >= 0 ? loopPos : 0;
	v->loop         = loopPos >= 0;
	v->playing      = true;
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasGetPauseFlag(u32 core)
{
	u32 pauseFlag = 0;
	int i;

	(void)core;
	__SasWaitForMix();
	for (i = 0; i < sas.max_voices; i++)
	{
		if (sas.voices[i].paused)
			pauseFlag |= 1u << i;
	}
	return hleLogDebug(LOG_sceSas, pauseFlag);
}

static u32 sceSasSetPause(u32 core, u32 voicebit, int pause)
{
	int i;

	(void)core;
	__SasWaitForMix();
	for (i = 0; i < PSP_SAS_VOICES_MAX; i++)
	{
		if ((voicebit >> i) & 1)
			sas.voices[i].paused = pause != 0;
	}
	return hleLogDebug(LOG_sceSas, 0);
}

static bool valid_volume(int vol)
{
	return vol >= -PSP_SAS_VOL_MAX && vol <= PSP_SAS_VOL_MAX;
}

static u32 sceSasSetVolume(u32 core, int voiceNum, int leftVol, int rightVol, int effectLeftVol, int effectRightVol)
{
	sas_voice_t *v = get_voice(voiceNum);

	(void)core;
	if (!v)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voicenum");
	if (!valid_volume(leftVol) || !valid_volume(rightVol) || !valid_volume(effectLeftVol) || !valid_volume(effectRightVol))
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOLUME, "invalid volume");

	v->volume_left  = leftVol;
	v->volume_right = rightVol;
	v->effect_left  = effectLeftVol;
	v->effect_right = effectRightVol;
	return hleLogVerbose(LOG_sceSas, 0);
}

static u32 sceSasSetPitch(u32 core, int voiceNum, int pitch)
{
	sas_voice_t *v = get_voice(voiceNum);

	(void)core;
	if (!v)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voiceNum");
	if (pitch < PSP_SAS_PITCH_MIN || pitch > PSP_SAS_PITCH_MAX)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_PITCH, "bad pitch");

	v->pitch = pitch;
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasSetKeyOn(u32 core, int voiceNum)
{
	sas_voice_t *v = get_voice(voiceNum);

	(void)core;
	if (!v)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voiceNum");
	if (v->paused || v->on)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_VOICE_PAUSED);

	sas_voice_key_on(v);
	return hleLogDebug(LOG_sceSas, 0);
}

/* sceSasSetKeyOff can be used to start sounds, that just sound during the Release phase! */
static u32 sceSasSetKeyOff(u32 core, int voiceNum)
{
	sas_voice_t *v = get_voice(voiceNum);

	(void)core;
	if (!v)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voiceNum");
	if (v->paused || !v->on)
		return hleLogDebug(LOG_sceSas, SCE_SAS_ERROR_VOICE_PAUSED);  /* this is ok */

	sas_voice_key_off(v);
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasSetNoise(u32 core, int voiceNum, int freq)
{
	sas_voice_t *v = get_voice(voiceNum);

	(void)core;
	if (!v)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voiceNum");
	if (freq < 0 || freq >= 64)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_NOISE_FREQ);

	v->type       = VOICETYPE_NOISE;
	v->noise_freq = freq;
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasSetSL(u32 core, int voiceNum, int level)
{
	sas_voice_t *v = get_voice(voiceNum);

	(void)core;
	if (!v)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voiceNum");

	v->envelope.sustain_level = level;
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasSetADSR(u32 core, int voiceNum, int flag, int a, int d, int s, int r)
{
	sas_voice_t *v = get_voice(voiceNum);
	/* Create a mask like flag for the invalid values. */
	const int invalid = (a < 0 ? 0x1 : 0) | (d < 0 ? 0x2 : 0) | (s < 0 ? 0x4 : 0) | (r < 0 ? 0x8 : 0);

	(void)core;
	if (!v)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voiceNum");
	if (invalid & flag)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_ADSR_RATE, "invalid value");

	sas_envelope_set_rates(&v->envelope, flag, a, d, s, r);
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasSetADSRMode(u32 core, int voiceNum, int flag, int a, int d, int s, int r)
{
	sas_voice_t *v = get_voice(voiceNum);
	/* This will look like the update flag for the invalid modes. */
	int invalid = 0;

	(void)core;
	if (!v)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voiceNum");

	/* Probably by accident (?), the PSP ignores the top bit of these values. */
	a &= 0x7FFFFFFF;
	d &= 0x7FFFFFFF;
	s &= 0x7FFFFFFF;
	r &= 0x7FFFFFFF;

	if (a > 5 || (a & 1) != 0)
		invalid |= 0x1;
	if (d > 5 || (d & 1) != 1)
		invalid |= 0x2;
	if (s > 5)
		invalid |= 0x4;
	if (r > 5 || (r & 1) != 1)
		invalid |= 0x8;
	if (invalid & flag)
	{
		/* Some games do this right at init.  It seems to fail even on a PSP, but let's not report it. */
		if (a == 5 && d == 5 && s == 5 && r == 5)
			return hleLogDebug(LOG_sceSas, SCE_SAS_ERROR_INVALID_ADSR_CURVE_MODE, "invalid modes");
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_ADSR_CURVE_MODE, "invalid modes");
	}

	sas_envelope_set_types(&v->envelope, flag, a, d, s, r);
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasSetSimpleADSR(u32 core, int voiceNum, u32 ADSREnv1, u32 ADSREnv2)
{
	sas_voice_t *v = get_voice(voiceNum);

	(void)core;
	if (!v)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voiceNum");
	/* This bit could be related to decay type or systain type, but gives an error if you try to set it. */
	if ((ADSREnv2 >> 13) & 1)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_ADSR_CURVE_MODE, "Invalid ADSREnv2");

	sas_envelope_set_simple(&v->envelope, ADSREnv1 & 0xFFFF, ADSREnv2 & 0xFFFF);
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasGetEnvelopeHeight(u32 core, int voiceNum)
{
	const sas_voice_t *v = get_voice(voiceNum);

	(void)core;
	if (!v)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voiceNum");
	return hleLogDebug(LOG_sceSas, sas_envelope_height(&v->envelope));
}

static u32 sceSasRevType(u32 core, int type)
{
	(void)core;
	if (type < PSP_SAS_EFFECT_TYPE_OFF || type > PSP_SAS_EFFECT_TYPE_MAX)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_REV_INVALID_TYPE, "invalid type");

	__SasWaitForMix();
	sas_set_effect_type(&sas, type);
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasRevParam(u32 core, int delay, int feedback)
{
	(void)core;
	if (delay < 0 || delay >= 128)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_REV_INVALID_DELAY, "invalid delay value");
	if (feedback < 0 || feedback >= 128)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_REV_INVALID_FEEDBACK, "invalid feedback value");

	__SasWaitForMix();
	sas_set_effect_params(&sas, delay, feedback);
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasRevEVOL(u32 core, u32 lv, u32 rv)
{
	(void)core;
	if (lv > 0x1000 || rv > 0x1000)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_REV_INVALID_VOLUME, "invalid volume");

	__SasWaitForMix();
	sas.effect.left_vol  = lv;
	sas.effect.right_vol = rv;
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasRevVON(u32 core, int dry, int wet)
{
	(void)core;
	__SasWaitForMix();
	sas.effect.dry_on = dry != 0;
	sas.effect.wet_on = wet != 0;
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasGetGrain(u32 core)
{
	(void)core;
	return hleLogDebug(LOG_sceSas, sas.grain_size);
}

static u32 sceSasSetGrain(u32 core, int grain)
{
	(void)core;
	/* The same bounds as in sceSasInit: more doesn't fit the mixer's buffers. */
	if (grain < 0x40 || grain > PSP_SAS_MAX_GRAIN || (grain & 0x1F) != 0)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_INVALID_GRAIN, "bad grain size");
	__SasWaitForMix();
	sas_set_grain_size(&sas, grain);
	return hleLogInfo(LOG_sceSas, 0);
}

static u32 sceSasGetOutputMode(u32 core)
{
	(void)core;
	return hleLogDebug(LOG_sceSas, sas.output_mode);
}

static u32 sceSasSetOutputMode(u32 core, u32 outputMode)
{
	(void)core;
	if (outputMode != 0 && outputMode != 1)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_INVALID_OUTPUT_MODE, "bad output mode");

	__SasWaitForMix();
	sas.output_mode = outputMode;
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasGetAllEnvelopeHeights(u32 core, u32 heightsAddr)
{
	int i;

	(void)core;
	if (!IsValidAddress(heightsAddr))
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_INVALID_PARAMETER);

	__SasWaitForMix();
	for (i = 0; i < PSP_SAS_VOICES_MAX; i++)
		WriteOrException_U32(sas_envelope_height(&sas.voices[i].envelope), heightsAddr + i * 4);
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 sceSasSetTriangularWave(u32 sasCore, int voice, int unknown)
{
	(void)sasCore;
	(void)voice;
	(void)unknown;
	return hleLogError(LOG_sceSas, 0, "UNIMPL");
}

static u32 sceSasSetSteepWave(u32 sasCore, int voice, int unknown)
{
	(void)sasCore;
	(void)voice;
	(void)unknown;
	return hleLogError(LOG_sceSas, 0, "UNIMPL");
}

static u32 __sceSasSetVoiceATRAC3(u32 core, int voiceNum, u32 atrac3Context)
{
	sas_voice_t *v = get_voice(voiceNum);

	if (!v)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voicenum");
	/* Not sure what an appropriate range length check is. It's at least 256 though. */
	if (!IsValid4AlignedRange(atrac3Context, 256))
	{
		/* Untested */
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_INVALID_PARAMETER, "invalid ATRAC3 context address");
	}
	if (v->type == VOICETYPE_ATRAC3)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_ATRAC3_ALREADY_SET, "voice is already ATRAC3");

	v->type    = VOICETYPE_ATRAC3;
	v->loop    = false;
	v->playing = true;
	sas_atrac3_set_context(&v->atrac3, atrac3Context);
	WriteOrException_U32(atrac3Context, core + 56 * voiceNum + 20);
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 __sceSasConcatenateATRAC3(u32 core, int voiceNum, u32 atrac3DataAddr, int atrac3DataLength)
{
	sas_voice_t *v = get_voice(voiceNum);

	(void)core;
	if (!v)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voicenum");

	if (v->atrac3.atrac_id >= 0)
		AtracSasAddStreamData(v->atrac3.atrac_id, atrac3DataAddr, atrac3DataLength);
	return hleLogDebug(LOG_sceSas, 0);
}

static u32 __sceSasUnsetATRAC3(u32 core, int voiceNum)
{
	sas_voice_t *v = get_voice(voiceNum);

	if (!v)
		return hleLogWarning(LOG_sceSas, SCE_SAS_ERROR_INVALID_VOICE, "invalid voicenum");
	if (v->type != VOICETYPE_ATRAC3)
		return hleLogError(LOG_sceSas, SCE_SAS_ERROR_ATRAC3_NOT_SET, "voice is not ATRAC3");

	v->type    = VOICETYPE_OFF;
	v->playing = false;
	v->on      = false;
	/* This unpauses.  Some games, like Sol Trigger, depend on this. */
	v->paused  = false;
	WriteOrException_U32(0, core + 56 * voiceNum + 20);
	return hleLogDebug(LOG_sceSas, 0);
}

HLE_WRAP5(HLE_RET, sceSasInit, N, N, N, N, N)
HLE_WRAP2(HLE_RET, _sceSasCore, N, N)
HLE_WRAP4(HLE_RET, _sceSasCoreWithMix, N, N, N, N)
HLE_WRAP1(HLE_RET, sceSasGetEndFlag, N)
HLE_WRAP6(HLE_RET, sceSasSetVolume, N, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceSasSetPitch, N, N, N)
HLE_WRAP5(HLE_RET, sceSasSetVoice, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceSasSetNoise, N, N, N)
HLE_WRAP7(HLE_RET, sceSasSetADSR, N, N, N, N, N, N, N)
HLE_WRAP7(HLE_RET, sceSasSetADSRMode, N, N, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceSasSetSL, N, N, N)
HLE_WRAP2(HLE_RET, sceSasGetEnvelopeHeight, N, N)
HLE_WRAP4(HLE_RET, sceSasSetSimpleADSR, N, N, N, N)
HLE_WRAP2(HLE_RET, sceSasSetKeyOff, N, N)
HLE_WRAP2(HLE_RET, sceSasSetKeyOn, N, N)
HLE_WRAP3(HLE_RET, sceSasRevVON, N, N, N)
HLE_WRAP3(HLE_RET, sceSasRevEVOL, N, N, N)
HLE_WRAP2(HLE_RET, sceSasRevType, N, N)
HLE_WRAP3(HLE_RET, sceSasRevParam, N, N, N)
HLE_WRAP1(HLE_RET, sceSasGetPauseFlag, N)
HLE_WRAP3(HLE_RET, sceSasSetPause, N, N, N)
HLE_WRAP3(HLE_RET, sceSasSetTriangularWave, N, N, N)
HLE_WRAP3(HLE_RET, sceSasSetSteepWave, N, N, N)
HLE_WRAP1(HLE_RET, sceSasGetGrain, N)
HLE_WRAP2(HLE_RET, sceSasSetGrain, N, N)
HLE_WRAP1(HLE_RET, sceSasGetOutputMode, N)
HLE_WRAP2(HLE_RET, sceSasSetOutputMode, N, N)
HLE_WRAP2(HLE_RET, sceSasGetAllEnvelopeHeights, N, N)
HLE_WRAP5(HLE_RET, sceSasSetVoicePCM, N, N, N, N, N)
HLE_WRAP3(HLE_RET, __sceSasSetVoiceATRAC3, N, N, N)
HLE_WRAP4(HLE_RET, __sceSasConcatenateATRAC3, N, N, N, N)
HLE_WRAP2(HLE_RET, __sceSasUnsetATRAC3, N, N)

static const HLEFunction sceSasCore[] = {
	{0X42778A9F, &Wrap_sceSasInit,                  "__sceSasInit",                  'x', "xxxxx"  },
	{0XA3589D81, &Wrap__sceSasCore,                 "__sceSasCore",                  'x', "xx",    HLE_NOT_IN_INTERRUPT },
	{0X50A14DFC, &Wrap__sceSasCoreWithMix,          "__sceSasCoreWithMix",           'x', "xxii"   },
	{0X68A46B95, &Wrap_sceSasGetEndFlag,            "__sceSasGetEndFlag",            'x', "x"      },
	{0X440CA7D8, &Wrap_sceSasSetVolume,             "__sceSasSetVolume",             'x', "xiiiii" },
	{0XAD84D37F, &Wrap_sceSasSetPitch,              "__sceSasSetPitch",              'x', "xii"    },
	{0X99944089, &Wrap_sceSasSetVoice,              "__sceSasSetVoice",              'x', "xixii"  },
	{0XB7660A23, &Wrap_sceSasSetNoise,              "__sceSasSetNoise",              'x', "xii"    },
	{0X019B25EB, &Wrap_sceSasSetADSR,               "__sceSasSetADSR",               'x', "xiiiiii"},
	{0X9EC3676A, &Wrap_sceSasSetADSRMode,           "__sceSasSetADSRmode",           'x', "xiiiiii"},
	{0X5F9529F6, &Wrap_sceSasSetSL,                 "__sceSasSetSL",                 'x', "xii"    },
	{0X74AE582A, &Wrap_sceSasGetEnvelopeHeight,     "__sceSasGetEnvelopeHeight",     'x', "xi"     },
	{0XCBCD4F79, &Wrap_sceSasSetSimpleADSR,         "__sceSasSetSimpleADSR",         'x', "xixx"   },
	{0XA0CF2FA4, &Wrap_sceSasSetKeyOff,             "__sceSasSetKeyOff",             'x', "xi"     },
	{0X76F01ACA, &Wrap_sceSasSetKeyOn,              "__sceSasSetKeyOn",              'x', "xi"     },
	{0XF983B186, &Wrap_sceSasRevVON,                "__sceSasRevVON",                'x', "xii"    },
	{0XD5A229C9, &Wrap_sceSasRevEVOL,               "__sceSasRevEVOL",               'x', "xxx"    },
	{0X33D4AB37, &Wrap_sceSasRevType,               "__sceSasRevType",               'x', "xi"     },
	{0X267A6DD2, &Wrap_sceSasRevParam,              "__sceSasRevParam",              'x', "xii"    },
	{0X2C8E6AB3, &Wrap_sceSasGetPauseFlag,          "__sceSasGetPauseFlag",          'x', "x"      },
	{0X787D04D5, &Wrap_sceSasSetPause,              "__sceSasSetPause",              'x', "xxi"    },
	{0XA232CBE6, &Wrap_sceSasSetTriangularWave,     "__sceSasSetTrianglarWave",      'x', "xii"    }, /* Typo. */
	{0XD5EBBBCD, &Wrap_sceSasSetSteepWave,          "__sceSasSetSteepWave",          'x', "xii"    },
	{0XBD11B7C2, &Wrap_sceSasGetGrain,              "__sceSasGetGrain",              'x', "x"      },
	{0XD1E0A01E, &Wrap_sceSasSetGrain,              "__sceSasSetGrain",              'x', "xi"     },
	{0XE175EF66, &Wrap_sceSasGetOutputMode,         "__sceSasGetOutputmode",         'x', "x"      },
	{0XE855BF76, &Wrap_sceSasSetOutputMode,         "__sceSasSetOutputmode",         'x', "xx"     },
	{0X07F58C24, &Wrap_sceSasGetAllEnvelopeHeights, "__sceSasGetAllEnvelopeHeights", 'x', "xx"     },
	{0XE1CD9561, &Wrap_sceSasSetVoicePCM,           "__sceSasSetVoicePCM",           'x', "xixii"  },
	{0X4AA9EAD6, &Wrap___sceSasSetVoiceATRAC3,      "__sceSasSetVoiceATRAC3",        'x', "xix"    },
	{0X7497EA85, &Wrap___sceSasConcatenateATRAC3,   "__sceSasConcatenateATRAC3",     'x', "xixi"   },
	{0XF6107F00, &Wrap___sceSasUnsetATRAC3,         "__sceSasUnsetATRAC3",           'x', "xi"     },
};

void Register_sceSasCore(void)
{
	RegisterHLEModule("sceSasCore", ARRAY_SIZE(sceSasCore), sceSasCore);
}
