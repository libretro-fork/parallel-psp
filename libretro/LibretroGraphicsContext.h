/* Copyright (c) 2016- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* The frontend's video: what each renderer makes of its context */

#pragma once

#include <boolean.h>
#include <retro_atomic.h>

#include <libretro.h>

#include "Common/GPU/thin3d.h"

#define NATIVEWIDTH  480
#define NATIVEHEIGHT 272

struct lr_video;

/* What a renderer does. Those that may be NULL say so. */
typedef struct lr_video_ops
{
	void (*destroy)(struct lr_video *v);
	/* A run's picture goes to the frontend. */
	void (*swap)(struct lr_video *v);

	/* The rest may be NULL. */
	void (*context_reset)(struct lr_video *v);
	void (*context_destroy)(struct lr_video *v);
	/* The pictures from now on are this size. */
	void (*output_size)(struct lr_video *v, int width, int height);
	/* Before a run without the emu thread */
	void (*frame_begin)(struct lr_video *v);
	/* For a context that is shared with the frontend by taking turns (Direct3D 9, and 11 from interface version 2).
	 * frame_begin() takes it, and swap() or hold() gives it back; these are around GPU work outside of a frame. */
	void (*lock)(struct lr_video *v);
	void (*unlock)(struct lr_video *v);
	/* In place of swap(), after a frame whose picture isn't done: the next one goes on with it. */
	void (*hold)(struct lr_video *v);

	/* With the emu thread: all or none. The first two are the emu thread's. */
	void (*notify_paused)(struct lr_video *v);
	void (*notify_exit)(struct lr_video *v);
	void (*thread_start)(struct lr_video *v);
	void (*thread_end)(struct lr_video *v);
	/* False when there is no more to come. With may_hold it can leave the frame for the next call: then thread_held(). */
	bool (*thread_frame)(struct lr_video *v, bool may_hold);
	bool (*thread_held)(struct lr_video *v);
	/* Runs what is queued up to where the emu thread has parked. */
	bool (*thread_run_until_paused)(struct lr_video *v);
} lr_video_ops_t;

typedef struct lr_video
{
	const lr_video_ops_t *ops;
	const char *name;
	int gpuCore;                        /* GPUCORE_x */
	DrawContext *draw;
	struct retro_hw_render_callback hw;
} lr_video_t;

/* What the frontend gives, or the software renderer if that's nothing */
lr_video_t *lr_video_create(void);
#define lr_video_destroy(v) ((v)->ops->destroy(v))
#define lr_video_swap(v)    ((v)->ops->swap(v))
#define lr_video_lock(v)           \
	do                              \
	{                               \
		if ((v)->ops->lock)          \
			(v)->ops->lock(v);        \
	} while (0)
#define lr_video_unlock(v)         \
	do                              \
	{                               \
		if ((v)->ops->unlock)        \
			(v)->ops->unlock(v);      \
	} while (0)
/* The last picture again */
void lr_video_repeat(void);

/* For the renderers. NULL if the frontend has no such context */
lr_video_t *lr_gl_create(bool core);
lr_video_t *lr_vulkan_create(void);
lr_video_t *lr_d3d9_create(void);
lr_video_t *lr_d3d11_create(void);
lr_video_t *lr_d3d12_create(void);  /* deko3d too */
/* Zeros of this size, which begin with an lr_video_t. NULL if the frontend doesn't take it */
void *lr_video_alloc(size_t size, const lr_video_ops_t *ops, enum retro_hw_context_type type, unsigned major, unsigned minor, bool cache);
void lr_video_show(lr_video_t *v);
void lr_video_drop_draw(lr_video_t *v);

/* ---- Of libretro.c ---- */

extern lr_video_t *lr_video;
extern retro_environment_t lr_environ;
extern enum retro_hw_context_type lr_backend;
extern retro_video_refresh_t lr_video_refresh;
/* The frontend's GL loader, from SET_HW_RENDER */
extern retro_hw_get_proc_address_t libretro_get_proc_address;
/* Runs that left their frame open, and runs that began none as the queue was behind */
extern unsigned long lr_frames_held;
extern unsigned long lr_runs_behind;

/* A host frame left open over a run (its end would have waited for a pipeline) is ended now: before anything
 * that takes the GPU or its context away */
void lr_finish_held_frame(void);
/* The end of a boot, before the first run where there is a link bus */
bool lr_finish_boot_for_link(void);

typedef enum lr_emu_state
{
	LR_EMU_DISABLED,
	LR_EMU_RUNNING,
	LR_EMU_PAUSE_REQUESTED,
	LR_EMU_PAUSED,
	LR_EMU_QUIT_REQUESTED,
	LR_EMU_STOPPED
} lr_emu_state_t;

extern bool lr_emu_thread;
lr_emu_state_t lr_emu_state(void);
void lr_emu_start(void);
void lr_emu_stop(void);
void lr_emu_pause(void);
