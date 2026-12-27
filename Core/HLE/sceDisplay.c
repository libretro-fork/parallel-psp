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

#include <retro_miscellaneous.h>

#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/CoreC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/UidList.h"
#include "Core/HLE/sceDisplay.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HW/Display.h"
#include "Core/Util/PPGeDraw.h"
#include "GPU/GPUC.h"

#define PSP_DISPLAY_MODE_LCD 0

/* tests/display/vblanklen measures 730-770us from sceDisplayWaitVblankStart returning until
 * vblank ends, and an hcount of up to 14 inside it. The wait's own latency is in that, so this is
 * the upper end. */
#define VBLANK_MS 0.770
/* These are guesses based on tests. */
#define VSYNC_START_MS 0.5925
#define VSYNC_END_MS   0.7265

typedef struct
{
	u32 topaddr;
	GEBufferFormat fmt;
	int stride;
} framebuf_t;

/* STATE BEGIN */
static framebuf_t framebuf;
static framebuf_t latched;
static bool is_latched;

static int enterVblankEvent = -1;
static int leaveVblankEvent = -1;
/* Threads whose vblank wait is over, released a little after the vblank (see enter_vblank). */
static int vblankWakeEvent = -1;
static uid_list_t waking;
static int afterFlipEvent = -1;
/* The real clock sync event is gone; these stay for save states that hold one. */
static int lagSyncEvent = -1;
static bool lagSyncScheduled;

static bool has_set_mode;
static int resumeMode;
static int holdMode;
static int brightnessLevel;
static int mode;
static int width;
static int height;

/* Two entries for each: the thread, and how many vblanks it waits for. In the order they came. */
static uid_list_t waiting;
/* Pairs. Key is the callback id it was for, or if no callback, the thread id.
 * Value is the goal vcount number (in case the callback takes >= 1 vcount to return.) */
static uid_list_t paused;

/* For the "max 60 fps" setting. */
static u64 lastFlipCycles;
static u64 nextFlipCycles;
/* STATE END */

static int lastFlipsTooFrequent;
static bool flipped_this_frame;
static int skipped_frames;
static int vblanks_since_flip;
static int framerate;
static double frame_ms;

static s64 ms_to_cycles(double ms)
{
	return (s64)(CPU_HZ * ms * 0.001);
}

static void set_framerate(void)
{
	framerate = config_refresh_rate();
	frame_ms  = 1001.0 / (double)framerate;
}

static void wait_for(SceUID thread, int vblanks)
{
	uid_list_add(&waiting, thread);
	uid_list_add(&waiting, vblanks);
}

static void stop_waiting(int i)
{
	uid_list_remove_at(&waiting, i + 1);
	uid_list_remove_at(&waiting, i);
}

static void begin_callback(SceUID thread, SceUID prev_callback)
{
	const SceUID key = prev_callback ? prev_callback : thread;
	int i;

	/* Shouldn't happen: each nesting level pauses under its own key, and on hardware a callback can
	 * nest only one level (a CB wait that would go deeper never returns.) */
	if (uid_pairs_is(&paused, uid_pairs_find(&paused, key), key))
		return;

	for (i = 0; i < waiting.count && waiting.ids[i] != thread; i += 2) {}
	if (i >= waiting.count)
	{
		WARN_LOG(LOG_sceDisplay, "sceDisplayWaitVblankCB: could not find waiting thread info.");
		return;
	}

	uid_pairs_add(&paused, key, __DisplayGetVCount() + waiting.ids[i + 1]);
	stop_waiting(i);
	DEBUG_LOG(LOG_sceDisplay, "sceDisplayWaitVblankCB: Suspending vblank wait for callback");
}

static void end_callback(SceUID thread, SceUID prev_callback)
{
	const SceUID key = prev_callback ? prev_callback : thread;
	const int i      = uid_pairs_find(&paused, key);
	int left         = 0;

	/* Probably should always be there. */
	if (uid_pairs_is(&paused, i, key))
	{
		left = paused.ids[i + 1] - __DisplayGetVCount();
		uid_pairs_remove_at(&paused, i);
	}
	if (left <= 0)
	{
		__KernelResumeThreadFromWait(thread, 0);
		return;
	}

	/* Still have to wait a bit longer. */
	wait_for(__KernelGetCurThread(), left);
	DEBUG_LOG(LOG_sceDisplay, "sceDisplayWaitVblankCB: Resuming vblank wait from callback");
}

static void flip(int cycles_late)
{
	const bool every_frame = config_every_frame();
	bool dirty, really_dirty, no_recent_flip, skip;

	set_framerate();
	flipped_this_frame = true;

	/* We flip only if the framebuffer was dirty. This eliminates flicker when using
	 * non-buffered rendering. The interaction with frame skipping seems to need
	 * some work.
	 * But, let's flip at least once every 10 vblanks, to update fps, etc.
	 * If not, there's no new frame to draw, game might be sitting in a static loading screen
	 * or similar, and not long enough for that. */
	no_recent_flip = !config_skip_buffer_effects() && vblanks_since_flip >= 10;
	dirty          = gpu_framebuffer_dirty();
	if (!dirty && !no_recent_flip && !every_frame)
		return;

	really_dirty = gpu_framebuffer_really_dirty();
	if (really_dirty || no_recent_flip || every_frame)
	{
		/* Check first though, might've just quit / been paused.
		 * IMMEDIATE framebuffer changes do not authorize another frontend
		 * frame. Host execution yields at vblank instead. */
		if (CORE_STATE() == CORE_RUNNING_CPU || CORE_STATE() == CORE_REENTER_DISPATCH)
			gpu_set_framebuffer_dirty(really_dirty);
		else
			WARN_LOG(LOG_sceDisplay, "Flip while the CPU isn't running");
	}
	if (dirty)
		gpu_count_flip();

	/* Fixed frameskip is a rendering choice, independent of host time and speed. */
	skip           = skipped_frames < config_frame_skip();
	skipped_frames = skip ? skipped_frames + 1 : 0;
	gpu_skip_frame(skip);

	/* Right after the flip, we regain control for a little bit in after_flip. I think that's a great
	 * place to do housekeeping. */
	coretiming_schedule(0 - cycles_late, afterFlipEvent, 0);
	vblanks_since_flip = 0;
}

static void after_flip(u64 userdata, int cycles_late)
{
	(void)userdata;
	(void)cycles_late;
	gpu_psp_frame();
	PPGeNotifyFrame();
}

static void enter_vblank(u64 userdata, int cycles_late)
{
	int i;

	DisplayFireVblankStart();

	coretiming_schedule(ms_to_cycles(VBLANK_MS) - cycles_late, leaveVblankEvent, (int)userdata + 1);

	/* Threads waiting for this vblank are released about 48us after it, plus ~9us for each one
	 * beyond the first: on hardware a lone waiter returns ~53us after a vblank handler would run,
	 * and with four the first to run does so ~85us after the handler (pspautotests
	 * threads/scheduling/vblankwake). Which vblank a wait is for is still decided here, so a
	 * thread that starts waiting in between waits for the next one.
	 * TODO: The vblank itself takes ~62us of CPU on hardware (~70us with a handler, which runs
	 * ~28us in), and a waiter back ~90us after it still reads hcount 1. Both fit only if the
	 * interrupt comes ~40us before the line count wraps, which we don't model yet, so that cost
	 * isn't charged either. */
	for (i = 0; i < waiting.count; )
	{
		if (--waiting.ids[i + 1])
		{
			i += 2;
			continue;
		}
		uid_list_add(&waking, waiting.ids[i]);
		stop_waiting(i);
	}
	if (waking.count)
		coretiming_schedule(US_TO_CYCLES(48 + 9 * (waking.count - 1)) - cycles_late, vblankWakeEvent, 0);

	/* Trigger VBlank interrupt handlers. */
	__TriggerInterrupt(PSP_INTR_IMMEDIATE | PSP_INTR_ONLY_IF_ENABLED | PSP_INTR_ALWAYS_RESCHED, PSP_VBLANK_INTR, PSP_INTR_SUB_ALL);

	vblanks_since_flip++;

	/* TODO: Should this be done here or in leave_vblank? */
	if (is_latched)
	{
		DEBUG_LOG(LOG_sceDisplay, "Setting latched framebuffer %08x (prev: %08x)", latched.topaddr, framebuf.topaddr);
		framebuf   = latched;
		is_latched = false;
		gpu_show_framebuffer(framebuf.topaddr, framebuf.stride, framebuf.fmt);
		flip(cycles_late);
	}
	/* Gotta flip even if sceDisplaySetFramebuf was not called. */
	else if (!flipped_this_frame)
		flip(cycles_late);

	/* The frontend clocks runs at the PSP display rate. Return once per
	 * vblank even when the game has not changed its framebuffer. */
	if (CORE_STATE() == CORE_RUNNING_CPU || CORE_STATE() == CORE_REENTER_DISPATCH)
		Core_NextFrame();
}

static void leave_vblank(u64 userdata, int cycles_late)
{
	flipped_this_frame = false;
	coretiming_schedule(ms_to_cycles(frame_ms - VBLANK_MS) - cycles_late, enterVblankEvent, userdata);
	DisplayFireVblankEnd();
}

static void vblank_wake(u64 userdata, int cycles_late)
{
	bool woke = false;
	u32 error;
	int i;

	(void)userdata;
	(void)cycles_late;
	/* Only those that weren't already released by someone else. */
	for (i = 0; i < waking.count; i++)
		if (__KernelGetWaitID(waking.ids[i], WAITTYPE_VBLANK, &error) == 1)
		{
			__KernelResumeThreadFromWait(waking.ids[i], 0);
			woke = true;
		}
	waking.count = 0;
	if (woke)
		__KernelReSchedule("vblank waiters released");
}

static void lag_sync(u64 userdata, int cycles_late)
{
	(void)userdata;
	(void)cycles_late;
	lagSyncScheduled = false;
}

void __DisplayInit(void)
{
	set_framerate();
	has_set_mode         = false;
	mode                 = 0;
	resumeMode           = 0;
	holdMode             = 0;
	brightnessLevel      = 84;
	width                = 480;
	height               = 272;
	skipped_frames       = 0;
	vblanks_since_flip   = 0;
	flipped_this_frame   = false;
	is_latched           = false;
	memset(&framebuf, 0, sizeof(framebuf));
	framebuf.topaddr     = 0x04000000;
	framebuf.fmt         = GE_FORMAT_8888;
	framebuf.stride      = 512;
	latched              = framebuf;
	lastFlipsTooFrequent = 0;
	lastFlipCycles       = 0;
	nextFlipCycles       = 0;
	waking.count         = 0;
	lagSyncScheduled     = false;

	enterVblankEvent = coretiming_register("EnterVBlank", enter_vblank);
	leaveVblankEvent = coretiming_register("LeaveVBlank", leave_vblank);
	vblankWakeEvent  = coretiming_register("VBlankWake", vblank_wake);
	afterFlipEvent   = coretiming_register("AfterFlip", after_flip);
	lagSyncEvent     = coretiming_register("LagSync", lag_sync);

	coretiming_schedule(ms_to_cycles(frame_ms - VBLANK_MS), enterVblankEvent, 0);

	__KernelRegisterWaitTypeFuncs(WAITTYPE_VBLANK, begin_callback, end_callback, NULL);
}

static void do_waiting(PointerWrap *p)
{
	const int count = state_count(p, waiting.count / 2, 1);
	int i;

	if (state_loading(p) && !uid_list_resize(&waiting, count * 2))
	{
		state_fail(p);
		return;
	}
	for (i = 0; i < count * 2; i += 2)
	{
		if (!state_section(p, "WaitVBlankInfo", 1, 1))
			continue;
		STATE_DO(p, waiting.ids[i]);
		STATE_DO(p, waiting.ids[i + 1]);
		state_section_end(p, "WaitVBlankInfo");
	}
}

static void do_paused(PointerWrap *p)
{
	const int count = state_count(p, paused.count / 2, 2 * sizeof(SceUID));

	if (state_loading(p) && !uid_list_resize(&paused, count * 2))
	{
		state_fail(p);
		return;
	}
	state_do(p, paused.ids, count * 2 * sizeof(SceUID));
}

/* Statistics, which old states have. */
typedef struct
{
	int ints[11];
	double ms;
	int more[15];
} old_statistics_t;

void __DisplayDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceDisplay", 1, 8);

	if (!ver)
		return;

	STATE_DO(p, framebuf);
	STATE_DO(p, latched);
	STATE_DO(p, is_latched);
	DisplayHWDoState(p, ver <= 2);
	STATE_DO(p, has_set_mode);
	STATE_DO(p, mode);
	STATE_DO(p, resumeMode);
	STATE_DO(p, holdMode);
	if (ver >= 4)
		STATE_DO(p, brightnessLevel);
	STATE_DO(p, width);
	STATE_DO(p, height);
	do_waiting(p);
	do_paused(p);

	STATE_DO(p, enterVblankEvent);
	enterVblankEvent = coretiming_restore(enterVblankEvent, "EnterVBlank", enter_vblank);
	STATE_DO(p, leaveVblankEvent);
	leaveVblankEvent = coretiming_restore(leaveVblankEvent, "LeaveVBlank", leave_vblank);
	STATE_DO(p, afterFlipEvent);
	afterFlipEvent = coretiming_restore(afterFlipEvent, "AfterFlip", after_flip);
	if (ver >= 8)
	{
		STATE_DO(p, vblankWakeEvent);
		uid_list_do_state(p, &waking);
	}
	else
	{
		vblankWakeEvent = -1;
		waking.count    = 0;
	}
	vblankWakeEvent = coretiming_restore(vblankWakeEvent, "VBlankWake", vblank_wake);

	if (ver >= 5)
	{
		STATE_DO(p, lagSyncEvent);
		STATE_DO(p, lagSyncScheduled);
	}
	else
		lagSyncEvent = -1;
	lagSyncEvent = coretiming_restore(lagSyncEvent, "LagSync", lag_sync);
	/* A pending event from an old state runs once and does not come back. */
	if (state_loading(p))
		lagSyncScheduled = false;

	/* TODO: GPU stuff is really not the responsibility of sceDisplay.
	 * Display just displays the buffers the GPU has drawn, they are really completely distinct.
	 * Maybe a bit tricky to move at this point, though... */
	gpu_state_do_state(p);
	if (ver < 2)
		state_skip(p, sizeof(int));
	if (ver < 6)
		state_skip(p, sizeof(old_statistics_t));

	if (ver >= 7)
	{
		STATE_DO(p, lastFlipCycles);
		STATE_DO(p, nextFlipCycles);
	}
	else
		lastFlipCycles = nextFlipCycles = coretiming_ticks();
	/* Not saved. Start counting again rather than carry over the session before the load. */
	if (state_loading(p))
		lastFlipsTooFrequent = 0;

	gpu_do_state(p);

	if (state_loading(p))
	{
		gpu_restore_context(NULL);
		gpu_show_framebuffer(framebuf.topaddr, framebuf.stride, framebuf.fmt);
	}

	state_section_end(p, "sceDisplay");
}

void __DisplayShutdown(void)
{
	uid_list_free(&waiting);
	uid_list_free(&waking);
	uid_list_free(&paused);
}

void __DisplayWaitForVblanks(const char *reason, int vblanks, bool callbacks)
{
	s64 left;

	/* Nothing can wait in an interrupt handler or with dispatch disabled, and sceDisplaySetMode
	 * then returns 0 without waiting (pspautotests intr/waits). Gods Eater Burst calls it from its
	 * vblank handler, and the wait went to the idle thread the handler runs on. Once both idle
	 * threads were waiting there was nothing left to schedule. */
	if (__IsInInterrupt() || !__KernelIsDispatchEnabled())
		return;

	/* These syscalls take about 115 us, so if the next vblank is before then, we're waiting extra.
	 * At least, on real firmware a wait >= 16500 into the frame will wait two. */
	left = ms_to_cycles(frame_ms) - (s64)(coretiming_ticks() - DisplayFrameStartTicks());
	if (left <= US_TO_CYCLES(115))
		vblanks++;

	wait_for(__KernelGetCurThread(), vblanks);
	__KernelWaitCurThread(WAITTYPE_VBLANK, 1, 0, 0, callbacks, reason);
}

void __DisplayGetFramebuf(u32 *topaddr, int *linesize, int *format)
{
	*topaddr  = framebuf.topaddr;
	*linesize = framebuf.stride;
	*format   = framebuf.fmt;
}

void __DisplaySetFramebuf(u32 topaddr, int linesize, int pixelformat, int sync)
{
	latched.topaddr = topaddr;
	latched.fmt     = (GEBufferFormat)pixelformat;
	latched.stride  = linesize;

	if (sync != PSP_DISPLAY_SETBUF_IMMEDIATE)
	{
		/* Delay the write until vblank. If we update the format or stride, this affects the current
		 * framebuf immediately. */
		is_latched      = true;
		framebuf.fmt    = latched.fmt;
		framebuf.stride = latched.stride;
		return;
	}

	framebuf = latched;
	gpu_show_framebuffer(framebuf.topaddr, framebuf.stride, framebuf.fmt);
	/* IMMEDIATE means that the buffer is fine. We can just flip immediately.
	 * Doing it in non-buffered though creates problems (black screen) on occasion though
	 * so let's not. */
	if (!flipped_this_frame && !config_skip_buffer_effects())
		flip(0);
}

static u32 sceDisplayIsVblank(void)
{
	return hleLogDebug(LOG_sceDisplay, DisplayIsVblank());
}

static u32 sceDisplaySetMode(int displayMode, int displayWidth, int displayHeight)
{
	if (displayMode != PSP_DISPLAY_MODE_LCD)
		return hleLogWarning(LOG_sceDisplay, SCE_KERNEL_ERROR_INVALID_MODE, "invalid mode: video out isn't supported");
	if (displayWidth != 480 || displayHeight != 272)
		return hleLogWarning(LOG_sceDisplay, SCE_KERNEL_ERROR_INVALID_SIZE, "invalid size: video out isn't supported");

	has_set_mode = true;
	mode         = displayMode;
	width        = displayWidth;
	height       = displayHeight;

	/* On success, this implicitly waits for a vblank start. */
	__DisplayWaitForVblanks("display mode", 1, false);
	return hleLogDebug(LOG_sceDisplay, 0);
}

/* How long a game that shows more than 60 frames a second is to wait, in cycles. sceDisplaySetFramebuf()
 * isn't supposed to delay threads at all.  This is a hack. */
static s64 limit_flips(void)
{
	/* Let's only delay when it's more than 1ms. */
	const s64 min_delay = US_TO_CYCLES(1000);
	/* Some games (like Final Fantasy 4) only call this too much in spurts.
	 * The goal is to fix games where this would result in a consistent overhead. */
	const int min_flips = 30;
	/* Since we move nextFlipCycles forward a whole frame each time, we allow it to be a little ahead.
	 * Otherwise it'll always be ahead if the game messes up even once.
	 * 1001 to account for NTSC timing (59.94 fps.) */
	const u64 expected  = (s64)(CPU_HZ / 1000 * 1001) / framerate - US_TO_CYCLES(10);
	const u64 now       = coretiming_ticks();
	const s64 ahead     = nextFlipCycles - now;
	s64 delay           = 0;

	if (ahead > min_delay)
	{
		if (lastFlipsTooFrequent >= min_flips)
			delay = ahead;
		else
			lastFlipsTooFrequent++;
	}
	else if (-lastFlipsTooFrequent < min_flips)
		lastFlipsTooFrequent--;

	lastFlipCycles = now;
	nextFlipCycles = MAX(now, nextFlipCycles) + expected;
	return delay;
}

/* Some games (GTA) never call this during gameplay, so bad place to put a framerate counter. */
static int sceDisplaySetFramebuf(u32 topaddr, int linesize, int pixelformat, int sync)
{
	const CompatFlags *compat = psp_compat_flags();
	s64 delay                 = 0;

	if (sync != PSP_DISPLAY_SETBUF_IMMEDIATE && sync != PSP_DISPLAY_SETBUF_NEXTFRAME)
		return hleLogError(LOG_sceDisplay, SCE_KERNEL_ERROR_INVALID_MODE, "invalid sync mode");
	if (topaddr && !IsRAMAddress(topaddr) && !IsVRAMAddress(topaddr))
		return hleLogError(LOG_sceDisplay, SCE_KERNEL_ERROR_INVALID_POINTER, "invalid address");
	if (topaddr & 0xF)
		return hleLogError(LOG_sceDisplay, SCE_KERNEL_ERROR_INVALID_POINTER, "misaligned address");
	if ((linesize & 0x3F) || (!linesize && topaddr))
		return hleLogWarning(LOG_sceDisplay, SCE_KERNEL_ERROR_INVALID_SIZE, "invalid stride");
	if (pixelformat < 0 || pixelformat > GE_FORMAT_8888)
		return hleLogError(LOG_sceDisplay, SCE_KERNEL_ERROR_INVALID_FORMAT, "invalid format");
	if (sync == PSP_DISPLAY_SETBUF_IMMEDIATE && (pixelformat != latched.fmt || linesize != latched.stride))
		return hleLogWarning(LOG_sceDisplay, SCE_KERNEL_ERROR_INVALID_MODE, "must change latched framebuf first");

	hleEatCycles(290);

	/* Don't count transitions between display off and display on. */
	if (compat->ForceMax60FPS && topaddr && framebuf.topaddr && (topaddr != framebuf.topaddr || compat->SplitFramebufferMargin))
		delay = limit_flips();

	__DisplaySetFramebuf(topaddr, linesize, pixelformat, sync);

	/* Okay, the game is going at too high a frame rate.  God of War and Fat Princess both do this.
	 * Simply eating the cycles works and is fast, but breaks other games (like Jeanne d'Arc.)
	 * So, instead, we delay this HLE thread only (a small deviation from correct behavior.)
	 * No delaying while inside an interrupt.  It'll cause idle threads to starve. */
	if (delay > 0 && !__IsInInterrupt())
		return hleDelayResult(hleLogDebug(LOG_sceDisplay, 0, "delaying frame thread"), "set framebuf", (int)CYCLES_TO_US(delay));
	return hleLogDebug(LOG_sceDisplay, 0);
}

static void write_if_valid(u32 value, u32 address)
{
	if (IsValid4AlignedAddress(address))
		WriteUnchecked_U32(value, address);
}

static u32 sceDisplayGetFramebuf(u32 topaddrPtr, u32 linesizePtr, u32 pixelFormatPtr, int latchedMode)
{
	const framebuf_t *from = latchedMode == PSP_DISPLAY_SETBUF_NEXTFRAME ? &latched : &framebuf;

	write_if_valid(from->topaddr, topaddrPtr);
	write_if_valid(from->stride, linesizePtr);
	write_if_valid(from->fmt, pixelFormatPtr);
	return hleLogDebug(LOG_sceDisplay, 0);
}

static int wait_vblank(bool callbacks)
{
	if (DisplayIsVblank())
	{
		hleEatCycles(1110);
		hleReSchedule("vblank wait skipped");
		return hleLogDebug(LOG_sceDisplay, 1, "not waiting since in vblank");
	}
	__DisplayWaitForVblanks("vblank waited", 1, callbacks);
	return hleLogDebug(LOG_sceDisplay, 0);
}

static int wait_vblank_start(bool callbacks)
{
	__DisplayWaitForVblanks("vblank start waited", 1, callbacks);
	return hleLogDebug(LOG_sceDisplay, 0);
}

static int wait_vblank_start_multi(int vblanks, bool callbacks)
{
	if (vblanks <= 0)
		return hleLogWarning(LOG_sceDisplay, SCE_KERNEL_ERROR_INVALID_VALUE, "invalid number of vblanks");
	if (!__KernelIsDispatchEnabled())
		return hleLogWarning(LOG_sceDisplay, SCE_KERNEL_ERROR_CAN_NOT_WAIT, "dispatch disabled");
	if (__IsInInterrupt())
		return hleLogWarning(LOG_sceDisplay, SCE_KERNEL_ERROR_ILLEGAL_CONTEXT, "in interrupt");

	__DisplayWaitForVblanks("vblank start multi waited", vblanks, callbacks);
	return hleLogDebug(LOG_sceDisplay, 0);
}

static int sceDisplayWaitVblank(void)                      { return wait_vblank(false); }
static int sceDisplayWaitVblankCB(void)                    { return wait_vblank(true); }
static int sceDisplayWaitVblankStart(void)                 { return wait_vblank_start(false); }
static int sceDisplayWaitVblankStartCB(void)               { return wait_vblank_start(true); }
static int sceDisplayWaitVblankStartMulti(int vblanks)     { return wait_vblank_start_multi(vblanks, false); }
static int sceDisplayWaitVblankStartMultiCB(int vblanks)   { return wait_vblank_start_multi(vblanks, true); }

static int sceDisplayGetVcount(void)
{
	hleEatCycles(150);
	hleReSchedule("get vcount");
	return hleLogVerbose(LOG_sceDisplay, __DisplayGetVCount());
}

static int sceDisplayGetCurrentHcount(void)
{
	hleEatCycles(275);
	return hleLogDebug(LOG_sceDisplay, __DisplayGetCurrentHcount());
}

static int sceDisplayAdjustAccumulatedHcount(int value)
{
	if (value < 0)
		return hleLogError(LOG_sceDisplay, SCE_KERNEL_ERROR_INVALID_VALUE, "invalid value");

	/* Since it includes the current hCount, find the difference to apply to the base. */
	DisplayAdjustAccumulatedHcount(value - __DisplayGetAccumulatedHcount());
	return hleLogDebug(LOG_sceDisplay, 0);
}

static int sceDisplayGetAccumulatedHcount(void)
{
	const u32 hcount = __DisplayGetAccumulatedHcount();

	hleEatCycles(235);
	return hleLogDebug(LOG_sceDisplay, hcount);
}

static float sceDisplayGetFramePerSec(void)
{
	hleLeave();
	return 59.9400599f;  /* (9MHz * 1)/(525 * 286) */
}

static u32 sceDisplayIsForeground(void)
{
	return hleLogDebug(LOG_sceDisplay, has_set_mode && framebuf.topaddr);
}

static u32 sceDisplayGetMode(u32 modeAddr, u32 widthAddr, u32 heightAddr)
{
	write_if_valid(mode, modeAddr);
	write_if_valid(width, widthAddr);
	write_if_valid(height, heightAddr);
	return hleLogDebug(LOG_sceDisplay, 0);
}

static u32 sceDisplayIsVsync(void)
{
	const u64 now   = coretiming_ticks();
	const u64 start = DisplayFrameStartTicks() + ms_to_cycles(VSYNC_START_MS);
	const u64 end   = DisplayFrameStartTicks() + ms_to_cycles(VSYNC_END_MS);

	return hleLogDebug(LOG_sceDisplay, now >= start && now <= end);
}

static u32 sceDisplayGetResumeMode(u32 resumeModeAddr)
{
	write_if_valid(resumeMode, resumeModeAddr);
	return hleLogDebug(LOG_sceDisplay, 0);
}

static u32 sceDisplaySetResumeMode(u32 rMode)
{
	/* Not sure what this does, seems to do nothing in tests and accept all values. */
	resumeMode = rMode;
	return hleLogError(LOG_sceDisplay, 0, "unsupported");
}

static u32 sceDisplayGetBrightness(u32 levelAddr, u32 otherAddr)
{
	/* Standard levels on a PSP: 44, 60, 72, 84 (AC only) */
	write_if_valid(brightnessLevel, levelAddr);
	/* Always seems to write zero? */
	write_if_valid(0, otherAddr);
	return hleLogWarning(LOG_sceDisplay, 0);
}

static u32 sceDisplaySetBrightness(int level, int other)
{
	(void)other;
	/* Note: Only usable in kernel mode. */
	brightnessLevel = level;
	return hleLogWarning(LOG_sceDisplay, 0);
}

static u32 sceDisplaySetHoldMode(u32 hMode)
{
	/* Not sure what this does, seems to do nothing in tests and accept all values. */
	holdMode = hMode;
	return hleLogWarning(LOG_sceDisplay, 0, "UNIMPL");
}

HLE_WRAP3(HLE_RET, sceDisplaySetMode, N, N, N)
HLE_WRAP4(HLE_RET, sceDisplaySetFramebuf, N, N, N, N)
HLE_WRAP4(HLE_RET, sceDisplayGetFramebuf, N, N, N, N)
HLE_WRAP0(HLE_RET, sceDisplayWaitVblank)
HLE_WRAP0(HLE_RET, sceDisplayWaitVblankStart)
HLE_WRAP1(HLE_RET, sceDisplayWaitVblankStartMulti, N)
HLE_WRAP0(HLE_RET, sceDisplayWaitVblankCB)
HLE_WRAP0(HLE_RET, sceDisplayWaitVblankStartCB)
HLE_WRAP1(HLE_RET, sceDisplayWaitVblankStartMultiCB, N)
HLE_WRAP0(HLE_RETF, sceDisplayGetFramePerSec)
HLE_WRAP0(HLE_RET, sceDisplayGetCurrentHcount)
HLE_WRAP0(HLE_RET, sceDisplayGetAccumulatedHcount)
HLE_WRAP1(HLE_RET, sceDisplayAdjustAccumulatedHcount, N)
HLE_WRAP0(HLE_RET, sceDisplayGetVcount)
HLE_WRAP3(HLE_RET, sceDisplayGetMode, N, N, N)
HLE_WRAP1(HLE_RET, sceDisplaySetHoldMode, N)
HLE_WRAP1(HLE_RET, sceDisplaySetResumeMode, N)
HLE_WRAP1(HLE_RET, sceDisplayGetResumeMode, N)
HLE_WRAP0(HLE_RET, sceDisplayIsForeground)
HLE_WRAP2(HLE_RET, sceDisplayGetBrightness, N, N)
HLE_WRAP2(HLE_RET, sceDisplaySetBrightness, N, N)
HLE_WRAP0(HLE_RET, sceDisplayIsVblank)
HLE_WRAP0(HLE_RET, sceDisplayIsVsync)

static const HLEFunction sceDisplay[] =
{
	{ 0x0E20F177, &Wrap_sceDisplaySetMode, "sceDisplaySetMode", 'x', "iii" },
	{ 0x289D82FE, &Wrap_sceDisplaySetFramebuf, "sceDisplaySetFrameBuf", 'i', "xiii" },
	{ 0xEEDA2E54, &Wrap_sceDisplayGetFramebuf, "sceDisplayGetFrameBuf", 'x', "pppi" },
	{ 0x36CDFADE, &Wrap_sceDisplayWaitVblank, "sceDisplayWaitVblank", 'i', "", HLE_NOT_DISPATCH_SUSPENDED },
	{ 0x984C27E7, &Wrap_sceDisplayWaitVblankStart, "sceDisplayWaitVblankStart", 'i', "", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0x40F1469C, &Wrap_sceDisplayWaitVblankStartMulti, "sceDisplayWaitVblankStartMulti", 'i', "i" },
	{ 0x8EB9EC49, &Wrap_sceDisplayWaitVblankCB, "sceDisplayWaitVblankCB", 'i', "", HLE_NOT_DISPATCH_SUSPENDED },
	{ 0x46F186C3, &Wrap_sceDisplayWaitVblankStartCB, "sceDisplayWaitVblankStartCB", 'i', "", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0x77ED8B3A, &Wrap_sceDisplayWaitVblankStartMultiCB, "sceDisplayWaitVblankStartMultiCB", 'i', "i" },
	{ 0xDBA6C4C4, &Wrap_sceDisplayGetFramePerSec, "sceDisplayGetFramePerSec", 'f', "" },
	{ 0x773DD3A3, &Wrap_sceDisplayGetCurrentHcount, "sceDisplayGetCurrentHcount", 'i', "" },
	{ 0x210EAB3A, &Wrap_sceDisplayGetAccumulatedHcount, "sceDisplayGetAccumulatedHcount", 'i', "" },
	{ 0xA83EF139, &Wrap_sceDisplayAdjustAccumulatedHcount, "sceDisplayAdjustAccumulatedHcount", 'i', "i" },
	{ 0x9C6EAAD7, &Wrap_sceDisplayGetVcount, "sceDisplayGetVcount", 'i', "" },
	{ 0xDEA197D4, &Wrap_sceDisplayGetMode, "sceDisplayGetMode", 'x', "ppp" },
	{ 0x7ED59BC4, &Wrap_sceDisplaySetHoldMode, "sceDisplaySetHoldMode", 'x', "x" },
	{ 0xA544C486, &Wrap_sceDisplaySetResumeMode, "sceDisplaySetResumeMode", 'x', "x" },
	{ 0xBF79F646, &Wrap_sceDisplayGetResumeMode, "sceDisplayGetResumeMode", 'x', "p" },
	{ 0xB4F378FA, &Wrap_sceDisplayIsForeground, "sceDisplayIsForeground", 'x', "" },
	{ 0x31C4BAA8, &Wrap_sceDisplayGetBrightness, "sceDisplayGetBrightness", 'x', "pp" },
	{ 0x9E3C6DC6, &Wrap_sceDisplaySetBrightness, "sceDisplaySetBrightness", 'x', "ii" },
	{ 0x4D4E10EC, &Wrap_sceDisplayIsVblank, "sceDisplayIsVblank", 'x', "" },
	{ 0x21038913, &Wrap_sceDisplayIsVsync, "sceDisplayIsVsync", 'x', "" }
};

void Register_sceDisplay(void)
{
	RegisterHLEModule("sceDisplay", ARRAY_SIZE(sceDisplay), sceDisplay);
}

void Register_sceDisplay_driver(void)
{
	RegisterHLEModule("sceDisplay_driver", ARRAY_SIZE(sceDisplay), sceDisplay);
}
