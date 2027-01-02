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

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include <array/rbuf.h>
#include <retro_math.h>

#include "Common/GPU/OpenGL/GLRenderManager.h"

#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/Thread/Parking.h"

/* How much of a command there is with that one of its kinds */
#define COMMAND_SIZE(member) (offsetof(glr_command_t, u) + sizeof(((glr_command_t *)0)->u.member))

enum
{
	COMMANDS_FIRST = 16 * 1024,
	/* Runs of the frontend that a frame waits for programs over, before it waits in one */
	HOLDS_MAX = 16
};

/* ---- Tasks and steps, which go round ---- */

/* The tasks the render thread is done with, and their steps */
static void reclaim(gl_render_manager_t *m)
{
	mpsc_stack_node_t *node = mpsc_stack_drain(&m->spent);

	while (node)
	{
		glr_task_t *task = (glr_task_t *)node;

		node = node->next;
		if (task->steps)
		{
			task->lastStep->next = m->freeSteps;
			m->freeSteps = task->steps;
		}
		task->steps = NULL;
		task->lastStep = NULL;
		task->garbage = NULL;
		RBUF_CLEAR(task->inits);
		task->node.next = (mpsc_stack_node_t *)m->freeTasks;
		m->freeTasks = task;
	}
}

static glr_task_t *new_task(gl_render_manager_t *m, glr_task_type_t type)
{
	glr_task_t *task;

	if (!m->freeTasks)
		reclaim(m);
	task = m->freeTasks;
	if (task)
		m->freeTasks = (glr_task_t *)task->node.next;
	else
		task = (glr_task_t *)calloc(1, sizeof(*task));
	if (task)
	{
		task->type = type;
		task->begun = false;
		task->frame = m->frame;
	}
	return task;
}

static void push_task(gl_render_manager_t *m, glr_task_t *task)
{
	mpsc_stack_push(&m->tasks, &task->node);
	parking_notify(&m->tasks);
}

/* What was recorded goes with it, and the memory for inits is exchanged. */
static void take_recorded(gl_render_manager_t *m, glr_task_t *task)
{
	glr_init_t *inits = task->inits;

	task->inits = m->inits;
	m->inits = inits;
	task->steps = m->steps;
	task->lastStep = m->lastStep;
	m->steps = NULL;
	m->lastStep = NULL;
	m->current = NULL;
}

static glr_step_t *new_step(gl_render_manager_t *m, glr_step_type_t type, const char *tag)
{
	glr_step_t *step;

	if (!m->freeSteps)
		reclaim(m);
	step = m->freeSteps;
	if (step)
		m->freeSteps = step->next;
	else
		step = (glr_step_t *)calloc(1, sizeof(*step));
	m->current = NULL;
	if (!step)
		return NULL;
	step->next = NULL;
	step->type = type;
	step->tag = tag;
	step->used = 0;
	if (m->lastStep)
		m->lastStep->next = step;
	else
		m->steps = step;
	m->lastStep = step;
	return step;
}

/* An object that couldn't be recorded is never made, so nothing is drawn with it. */
static bool new_init(gl_render_manager_t *m, const glr_init_t *init)
{
	const size_t count = RBUF_LEN(m->inits);

	RBUF_PUSH(m->inits, *init);
	return RBUF_LEN(m->inits) > count;
}

static glr_command_t *record(gl_render_manager_t *m, glr_command_type_t type, size_t size)
{
	glr_step_t *step = m->current;
	glr_command_t *command;

	size = (size + 7) & ~(size_t)7;
	if (!step)
		return &m->lost;
	if (step->used + size > step->capacity)
	{
		const size_t capacity = step->capacity ? step->capacity * 2 : COMMANDS_FIRST;
		u8 *commands = (u8 *)realloc(step->commands, capacity);

		if (!commands)
			return &m->lost;
		step->commands = commands;
		step->capacity = capacity;
	}
	command = (glr_command_t *)(step->commands + step->used);
	command->type = (u16)type;
	command->size = (u16)size;
	step->used += size;
	return command;
}

/* ---- The render thread ---- */

static bool has_tasks(void *arg)
{
	return !mpsc_stack_empty(&((gl_render_manager_t *)arg)->tasks);
}

static glr_task_t *next_task(gl_render_manager_t *m)
{
	glr_task_t *task;

	while (!m->waiting)
	{
		m->waiting = mpsc_stack_reverse(mpsc_stack_drain(&m->tasks));
		if (!m->waiting)
			parking_wait(&m->tasks, has_tasks, m);
	}
	task = (glr_task_t *)m->waiting;
	m->waiting = task->node.next;
	return task;
}

static void destroy_all(glr_object_t **list)
{
	glr_object_t *object = *list;

	*list = NULL;
	while (object)
	{
		glr_object_t *next = object->next;

		glr_object_destroy(object);
		object = next;
	}
}

static void destroy_push(gl_render_manager_t *m, glr_push_buffer_t *p)
{
	glr_push_buffer_t **at = &m->frames[p->frame].pushes;

	while (*at && *at != p)
		at = &(*at)->nextOfFrame;
	if (*at)
		*at = p->nextOfFrame;
}

/* The render thread flushes those of a frame that it knows. */
static void forget_pushes(gl_render_manager_t *m, glr_object_t *object)
{
	for (; object; object = object->next)
		if (object->type == GLR_PUSH_BUFFER)
			destroy_push(m, (glr_push_buffer_t *)object);
}

static void add_pushes(gl_render_manager_t *m, const glr_init_t *inits, size_t count)
{
	size_t i;

	for (i = 0; i < count; i++)
	{
		if (inits[i].type == GLR_INIT_PUSH_BUFFER)
		{
			glr_push_buffer_t *p = inits[i].u.push;

			p->nextOfFrame = m->frames[p->frame].pushes;
			m->frames[p->frame].pushes = p;
		}
	}
}

/* Those that aren't run leave their data. */
static void drop_inits(gl_render_manager_t *m, glr_init_t *inits)
{
	size_t i;

	add_pushes(m, inits, RBUF_LEN(inits));
	for (i = 0; i < RBUF_LEN(inits); i++)
		if (inits[i].type == GLR_INIT_TEXTURE_IMAGE && inits[i].u.image.owned)
			FreeAlignedMemory(inits[i].u.image.data);
	RBUF_CLEAR(inits);
}

/* Once for each task */
static void begin_programs(glr_task_t *task)
{
	if (!task->begun)
		glr_runner_begin_programs(task->inits, RBUF_LEN(task->inits));
	task->begun = true;
}

static void run_task(gl_render_manager_t *m, glr_task_t *task)
{
	glr_frame_t *frame = &m->frames[task->frame];
	glr_push_buffer_t *p;

	glr_runner_reads(m->reads, ARRAY_SIZE(m->reads));
	if (task->type == GLR_TASK_SUBMIT)
	{
		forget_pushes(m, frame->garbage);
		destroy_all(&frame->garbage);
		frame->garbage = task->garbage;
		task->garbage = NULL;
	}
	add_pushes(m, task->inits, RBUF_LEN(task->inits));
	begin_programs(task);
	glr_runner_inits(&m->runner, task->inits, RBUF_LEN(task->inits));
	for (p = frame->pushes; p; p = p->nextOfFrame)
		glr_push_flush(p);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
	glr_runner_steps(&m->runner, task->steps);
}

/* Whatever lets the recording thread go on is the last thing that is done with the task. */
static void task_done(gl_render_manager_t *m, glr_task_t *task)
{
	const glr_task_type_t type = task->type;
	retro_atomic_int_t *busy = &m->frames[task->frame].busy;

	mpsc_stack_push(&m->spent, &task->node);
	if (type == GLR_TASK_SYNC)
		busy = &m->syncing;
	else if (type != GLR_TASK_PRESENT)
		return;
	retro_atomic_store_release_int(busy, 0);
	parking_notify(busy);
}

static bool must_hold(gl_render_manager_t *m, glr_task_t *task)
{
	begin_programs(task);
	if (m->holds >= HOLDS_MAX || glr_runner_programs_done(task->inits, RBUF_LEN(task->inits)))
		return false;
	m->holds++;
	return true;
}

static bool run_until(gl_render_manager_t *m, glr_task_type_t until, bool may_hold)
{
	while (!m->exited)
	{
		glr_task_t *task = next_task(m);
		const glr_task_type_t type = task->type;

		if (type == GLR_TASK_SUBMIT && may_hold && must_hold(m, task))
		{
			task->node.next = m->waiting;
			m->waiting      = &task->node;
			m->framesHeld  += !m->held;
			m->held         = true;
			return true;
		}
		if (type == GLR_TASK_PRESENT)
		{
			m->held  = false;
			m->holds = 0;
		}
		if (type == GLR_TASK_SUBMIT || type == GLR_TASK_SYNC)
			run_task(m, task);
		else if (type == GLR_TASK_EXIT)
			m->exited = true;
		task_done(m, task);
		if (type == until)
			return true;
	}
	return false;
}

bool glr_thread_frame(gl_render_manager_t *m, bool may_hold)
{
	return run_until(m, GLR_TASK_PRESENT, may_hold);
}

bool glr_thread_held(const gl_render_manager_t *m)
{
	return m->held;
}

bool glr_thread_run_until_paused(gl_render_manager_t *m)
{
	return run_until(m, GLR_TASK_PAUSE, false);
}

void glr_thread_start(gl_render_manager_t *m)
{
	glr_runner_start(&m->runner);
	m->exited = false;
}

/* All that is recorded or on its way and won't be run, and everything that is to be deleted */
static void drop_all(gl_render_manager_t *m)
{
	int i;

	for (;;)
	{
		glr_task_t *task;

		if (!m->waiting)
			m->waiting = mpsc_stack_reverse(mpsc_stack_drain(&m->tasks));
		if (!m->waiting)
			break;
		task = next_task(m);
		drop_inits(m, task->inits);
		forget_pushes(m, task->garbage);
		destroy_all(&task->garbage);
		task_done(m, task);
	}
	drop_inits(m, m->inits);
	if (m->steps)
	{
		m->lastStep->next = m->freeSteps;
		m->freeSteps = m->steps;
	}
	m->steps = NULL;
	m->lastStep = NULL;
	m->current = NULL;
	for (i = 0; i < GLR_FRAMES; i++)
	{
		forget_pushes(m, m->frames[i].garbage);
		destroy_all(&m->frames[i].garbage);
	}
	forget_pushes(m, m->garbage);
	destroy_all(&m->garbage);
}

void glr_thread_end(gl_render_manager_t *m)
{
	int i;

	INFO_LOG(LOG_G3D, "OpenGL: %d programs linked, %d of them for a draw inside a frame; %d frames waited for one", m->runner.linked, m->runner.linkedInFrame, m->framesHeld);
	glr_runner_stop(&m->runner);
	drop_all(m);
	m->held = false;
	for (i = 0; i < (int)ARRAY_SIZE(m->reads); i++)
		glr_runner_drop_read(&m->reads[i]);
}

void glr_init(gl_render_manager_t *m, const DeviceCaps *caps)
{
	int i;

	m->runner.caps = *caps;
	m->inflightFrames = GLR_FRAMES;
	mpsc_stack_init(&m->tasks);
	mpsc_stack_init(&m->spent);
	retro_atomic_int_init(&m->syncing, 0);
	for (i = 0; i < GLR_FRAMES; i++)
		retro_atomic_int_init(&m->frames[i].busy, 0);
	for (i = 0; i < (int)ARRAY_SIZE(m->reads); i++)
		retro_atomic_int_init(&m->reads[i].state, GLR_READ_FREE);
}

void glr_free(gl_render_manager_t *m)
{
	int i;

	drop_all(m);
	reclaim(m);
	while (m->freeSteps)
	{
		glr_step_t *step = m->freeSteps;

		m->freeSteps = step->next;
		free(step->commands);
		free(step);
	}
	while (m->freeTasks)
	{
		glr_task_t *task = m->freeTasks;

		m->freeTasks = (glr_task_t *)task->node.next;
		RBUF_FREE(task->inits);
		free(task);
	}
	RBUF_FREE(m->inits);
	for (i = 0; i < GLR_FRAMES; i++)
		glr_arena_free(&m->frames[i].upload);
}

/* ---- Frames ---- */

void glr_set_inflight_frames(gl_render_manager_t *m, int frames)
{
	m->inflightFrames = frames < 1 || frames > GLR_FRAMES ? GLR_FRAMES : frames;
}

void glr_notify_exit(gl_render_manager_t *m)
{
	glr_task_t *task = new_task(m, GLR_TASK_EXIT);

	if (task)
		push_task(m, task);
}

void glr_notify_paused(gl_render_manager_t *m)
{
	glr_task_t *task = new_task(m, GLR_TASK_PAUSE);

	if (task)
		push_task(m, task);
}

void glr_begin_frame(gl_render_manager_t *m)
{
	glr_frame_t *frame = &m->frames[m->frame];

	/* The render thread may still be presenting this frame slot's last use, and has run every upload of it once that is
	 * done. */
	parking_wait_for_zero(&frame->busy);
	retro_atomic_store_relaxed_int(&frame->busy, 1);
	glr_arena_reset(&frame->upload);
	m->insideFrame = true;
}

void glr_finish(gl_render_manager_t *m)
{
	glr_task_t *task = new_task(m, GLR_TASK_SUBMIT);

	m->current = NULL;
	if (!task)
		return;
	task->garbage = m->garbage;
	m->garbage = NULL;
	take_recorded(m, task);
	push_task(m, task);
}

void glr_present(gl_render_manager_t *m)
{
	glr_task_t *task = new_task(m, GLR_TASK_PRESENT);

	if (task)
		push_task(m, task);
	m->frame = m->frame + 1 < m->inflightFrames ? m->frame + 1 : 0;
	m->insideFrame = false;
}

/* Bad for performance but sometimes necessary for synchronous CPU readbacks. False if there is no memory */
static bool wait_for_all(gl_render_manager_t *m)
{
	glr_task_t *task = new_task(m, GLR_TASK_SYNC);

	if (!task)
		return false;
	take_recorded(m, task);
	retro_atomic_store_relaxed_int(&m->syncing, 1);
	push_task(m, task);
	parking_wait_for_zero(&m->syncing);
	return true;
}

/* ---- Objects ---- */

static void init_texture(glr_texture_t *texture, GLenum target, int width, int height, int depth, int numMips)
{
	texture->object.type = GLR_TEXTURE;
	texture->target = target;
	texture->w = (u16)width;
	texture->h = (u16)height;
	texture->d = (u16)depth;
	texture->numMips = (u8)numMips;
	/* We don't trust OpenGL defaults - setting wildly off values ensures that we'll end up overwriting these parameters. */
	texture->wrapS = 0xFFFF;
	texture->wrapT = 0xFFFF;
	texture->magFilter = 0xFFFF;
	texture->minFilter = 0xFFFF;
	texture->anisotropy = -100000.0f;
	texture->minLod = -1000.0f;
	texture->maxLod = 1000.0f;
}

glr_texture_t *glr_create_texture(gl_render_manager_t *m, GLenum target, int width, int height, int depth, int numMips)
{
	glr_init_t init;

	init.type = GLR_INIT_TEXTURE;
	init.u.texture = (glr_texture_t *)calloc(1, sizeof(glr_texture_t));
	if (!init.u.texture)
		return NULL;
	init_texture(init.u.texture, target, width, height, depth, numMips);
	if (!new_init(m, &init))
	{
		free(init.u.texture);
		return NULL;
	}
	return init.u.texture;
}

glr_framebuffer_t *glr_create_framebuffer(gl_render_manager_t *m, int width, int height, bool z_stencil)
{
	glr_framebuffer_t *fb = (glr_framebuffer_t *)calloc(1, sizeof(*fb));
	glr_init_t init;

	if (!fb)
		return NULL;
	fb->object.type = GLR_FRAMEBUFFER;
	fb->width = width;
	fb->height = height;
	fb->z_stencil = z_stencil;
	init_texture(&fb->color_texture, GL_TEXTURE_2D, width, height, 1, 1);
	init_texture(&fb->z_stencil_texture, GL_TEXTURE_2D, width, height, 1, 1);
	init.type = GLR_INIT_FRAMEBUFFER;
	init.u.framebuffer = fb;
	if (!new_init(m, &init))
	{
		free(fb);
		return NULL;
	}
	return fb;
}

glr_shader_t *glr_create_shader(gl_render_manager_t *m, GLuint stage, const char *prelude, const char *code, const char *desc)
{
	const size_t preludeSize = strlen(prelude), codeSize = strlen(code) + 1, descSize = strlen(desc) + 1;
	glr_shader_t *shader = (glr_shader_t *)malloc(sizeof(*shader) + preludeSize + codeSize + descSize);
	glr_init_t init;
	char *text;

	if (!shader)
		return NULL;
	memset(shader, 0, sizeof(*shader));
	text = (char *)(shader + 1);
	memcpy(text, prelude, preludeSize);
	memcpy(text + preludeSize, code, codeSize);
	memcpy(text + preludeSize + codeSize, desc, descSize);
	shader->object.type = GLR_SHADER;
	shader->stage = stage;
	shader->code = text;
	shader->desc = text + preludeSize + codeSize;
	init.type = GLR_INIT_SHADER;
	init.u.shader = shader;
	if (!new_init(m, &init))
	{
		free(shader);
		return NULL;
	}
	return shader;
}

glr_program_t *glr_create_program(gl_render_manager_t *m, const glr_program_desc_t *desc)
{
	glr_program_t *program = (glr_program_t *)calloc(1, sizeof(*program));
	glr_init_t init;

	if (program)
	{
		program->object.type = GLR_PROGRAM;
		program->firstSight = m->insideFrame;
		program->desc = *desc;
		init.type = GLR_INIT_PROGRAM;
		init.u.program = program;
		if (new_init(m, &init))
			return program;
	}
	free(program);
	free(desc->owned);
	return NULL;
}

glr_input_layout_t *glr_create_input_layout(const glr_attribute_t *attributes, int count, int stride)
{
	glr_input_layout_t *layout = (glr_input_layout_t *)calloc(1, sizeof(*layout));
	int i;

	if (!layout)
		return NULL;
	layout->object.type = GLR_INPUT_LAYOUT;
	layout->count = MIN(count, GLR_ATTRIBUTES);
	layout->stride = stride;
	for (i = 0; i < layout->count; i++)
	{
		layout->attributes[i] = attributes[i];
		layout->mask |= 1 << attributes[i].location;
	}
	return layout;
}

glr_push_buffer_t *glr_create_push_buffer(gl_render_manager_t *m, int frame, GLenum target, size_t size, u32 slack)
{
	glr_push_buffer_t *p = (glr_push_buffer_t *)calloc(1, sizeof(*p));
	glr_init_t init;

	if (!p)
		return NULL;
	p->object.type = GLR_PUSH_BUFFER;
	p->frame = frame;
	p->target = target;
	p->size = size;
	p->slack = slack;
	init.type = GLR_INIT_PUSH_BUFFER;
	init.u.push = p;
	if (!new_init(m, &init))
	{
		free(p);
		return NULL;
	}
	return p;
}

void glr_delete(gl_render_manager_t *m, void *object)
{
	glr_object_t *gone = (glr_object_t *)object;

	if (!gone)
		return;
	gone->next = m->garbage;
	m->garbage = gone;
}

u8 *glr_upload_memory(gl_render_manager_t *m, size_t size, bool *owned)
{
	u8 *data = m->insideFrame ? glr_arena_alloc(&m->frames[m->frame].upload, size) : NULL;

	*owned = !data;
	return data ? data : (u8 *)AllocateAlignedMemory(size, 16);
}

void glr_texture_image(gl_render_manager_t *m, glr_texture_t *texture, int level, int width, int height, int depth, DataFormat format, u8 *data, bool owned)
{
	glr_init_t init;

	init.type = GLR_INIT_TEXTURE_IMAGE;
	init.u.image.texture = texture;
	init.u.image.data = data;
	init.u.image.format = format;
	init.u.image.width = (u16)width;
	init.u.image.height = (u16)height;
	init.u.image.depth = (u16)depth;
	init.u.image.level = (u8)level;
	init.u.image.owned = owned;
	if (!new_init(m, &init) && owned)
		FreeAlignedMemory(data);
}

void glr_finish_texture(gl_render_manager_t *m, glr_texture_t *texture, int levels, bool generateMips)
{
	glr_init_t init;

	init.type = GLR_INIT_TEXTURE_FINISH;
	init.u.finish.texture = texture;
	init.u.finish.levels = levels;
	init.u.finish.generateMips = generateMips;
	new_init(m, &init);
}

/* ---- Steps ---- */

void glr_bind_target(gl_render_manager_t *m, glr_framebuffer_t *fb, const RenderPassInfo *pass, const char *tag)
{
	const glr_step_t *last = m->lastStep;
	glr_step_t *step;
	int mask = 0;

	if (pass->color == DRAW_LOAD_CLEAR)
		mask |= GL_COLOR_BUFFER_BIT;
	if (pass->depth == DRAW_LOAD_CLEAR)
		mask |= GL_DEPTH_BUFFER_BIT;
	if (pass->stencil == DRAW_LOAD_CLEAR)
		mask |= GL_STENCIL_BUFFER_BIT;

	if (last && last->type == GLR_STEP_RENDER && last->u.render.framebuffer == fb && !mask)
	{
		/* We don't move to a new step, this bind was unnecessary and we can safely skip it. */
		m->current = m->lastStep;
		return;
	}
	step = new_step(m, GLR_STEP_RENDER, tag);
	if (step)
		step->u.render.framebuffer = fb;
	m->current = step;
	glr_clear(m, pass->clearColor, pass->clearDepth, pass->clearStencil, mask, 0xF, NULL);
	if (m->invalidated)
		m->invalidated(m->invalidatedUser, INVALIDATE_RENDER_PASS_STATE);
}

bool glr_in_render_pass(const gl_render_manager_t *m)
{
	return m->current != NULL;
}

/* What was being drawn to goes on after these two. */
static void copy(gl_render_manager_t *m, glr_step_type_t type, glr_framebuffer_t *src, const glr_rect_t *srcRect, glr_framebuffer_t *dst, const glr_rect_t *dstRect, int aspect, bool filter, const char *tag)
{
	glr_step_t *current = m->current;
	glr_step_t *step = new_step(m, type, tag);

	m->current = current;
	if (!step)
		return;
	step->u.copy.src = src;
	step->u.copy.dst = dst;
	step->u.copy.srcRect = *srcRect;
	step->u.copy.dstRect = *dstRect;
	step->u.copy.aspect = aspect;
	step->u.copy.filter = filter;
}

void glr_copy_framebuffer(gl_render_manager_t *m, glr_framebuffer_t *src, const glr_rect_t *srcRect, glr_framebuffer_t *dst, int x, int y, int aspect, const char *tag)
{
	glr_rect_t dstRect;

	dstRect.x = x;
	dstRect.y = y;
	dstRect.w = srcRect->w;
	dstRect.h = srcRect->h;
	copy(m, GLR_STEP_COPY, src, srcRect, dst, &dstRect, aspect, false, tag);
}

void glr_blit_framebuffer(gl_render_manager_t *m, glr_framebuffer_t *src, const glr_rect_t *srcRect, glr_framebuffer_t *dst, const glr_rect_t *dstRect, int aspect, bool filter, const char *tag)
{
	copy(m, GLR_STEP_BLIT, src, srcRect, dst, dstRect, aspect, filter, tag);
}

static bool holds(const glr_readback_result_t *result, const glr_rect_t *rect)
{
	return result && result->size && result->rect.x == rect->x && result->rect.y == rect->y && result->rect.w == rect->w && result->rect.h == rect->h;
}

/* Takes what the render thread has finished. Whether the pixels of the rectangle are there, if older ones */
static bool update_cached(glr_readback_t *d, const glr_rect_t *rect)
{
	const bool cached = holds(d->cached, rect);
	glr_readback_result_t *result = glr_readback_take(d);

	if (!result)
		return cached;
	if (!result->size)
		d->disabled = true;
	else if (cached && holds(result, rect))
	{
		glr_readback_result_t *old = d->cached;

		d->cached = result;
		result = old;
	}
	glr_readback_return(d, result);
	return cached && !d->disabled;
}

/* Buffers that are read into, and mapped, and fences */
static bool can_read_later(void)
{
	return gl_extensions.GLES3 || (!gl_extensions.IsGLES && gl_version_at_least(3, 2));
}

static glr_step_t *read_step(gl_render_manager_t *m, glr_step_type_t type, glr_read_t *read, glr_framebuffer_t *src, const char *tag)
{
	glr_step_t *step = new_step(m, type, tag);

	if (!step)
		return NULL;
	step->u.read.read = read;
	step->u.read.src  = src;
	return step;
}

int glr_start_read(gl_render_manager_t *m, glr_framebuffer_t *src, const glr_rect_t *rect, const char *tag)
{
	glr_read_t *read = NULL;
	size_t i;

	if (!m->insideFrame || !can_read_later())
		return 0;
	for (i = 0; i < ARRAY_SIZE(m->reads); i++)
	{
		glr_read_t *r   = &m->reads[i];
		const int state = retro_atomic_load_acquire_int(&r->state);

		if (r->given_up && (state == GLR_READ_THERE || state == GLR_READ_FAILED))
		{
			r->given_up = false;
			retro_atomic_store_release_int(&r->state, GLR_READ_RETURNED);
		}
		else if (state == GLR_READ_FREE && !read)
			read = r;
	}
	if (!read)
		return 0;
	read->rect     = *rect;
	read->given_up = false;
	if (!read_step(m, GLR_STEP_START_READ, read, src, tag))
		return 0;
	retro_atomic_store_release_int(&read->state, GLR_READ_ASKED);
	return (int)(read - m->reads) + 1;
}

bool glr_read_done(gl_render_manager_t *m, int read)
{
	return retro_atomic_load_acquire_int(&m->reads[read - 1].state) != GLR_READ_ASKED;
}

bool glr_finish_read(gl_render_manager_t *m, int read, DataFormat format, u8 *pixels, int stride, bool *interrupted)
{
	glr_read_t *r = &m->reads[read - 1];
	bool there;

	if (!pixels)
	{
		r->given_up = true;
		return true;
	}
	if (!glr_read_done(m, read))
	{
		*interrupted = true;
		if (!read_step(m, GLR_STEP_FINISH_READ, r, NULL, "FinishRead") || !wait_for_all(m))
		{
			r->given_up = true;
			return false;
		}
	}
	there = retro_atomic_load_acquire_int(&r->state) == GLR_READ_THERE;
	if (there)
		ConvertFromRGBA8888(pixels, r->mapped, stride, r->rect.w, r->rect.w, r->rect.h, format);
	retro_atomic_store_release_int(&r->state, GLR_READ_RETURNED);
	return there;
}

bool glr_read_framebuffer(gl_render_manager_t *m, glr_framebuffer_t *src, int aspect, const glr_rect_t *rect, DataFormat format, u8 *pixels, int stride, DrawReadback mode, const char *tag)
{
	glr_readback_t *delayed = NULL;
	glr_step_t *step;
	bool cached = false;
	bool direct;

	if (mode == DRAW_READBACK_OLD_DATA_OK && src && aspect == GL_COLOR_BUFFER_BIT && can_read_later())
	{
		if (!src->readback)
			src->readback = glr_readback_create();
		if (src->readback && !src->readback->disabled)
			delayed = src->readback;
	}
	if (delayed)
		cached = update_cached(delayed, rect);
	/* A plain colour readback in the destination's own format goes straight there. */
	direct = !delayed && aspect == GL_COLOR_BUFFER_BIT && format == DATA_FORMAT_R8G8B8A8_UNORM && (stride == rect->w || !gl_extensions.IsGLES || gl_extensions.GLES3);

	step = new_step(m, GLR_STEP_READBACK, tag);
	if (!step)
		return false;
	step->u.readback.src = src;
	step->u.readback.rect = *rect;
	step->u.readback.aspect = aspect;
	step->u.readback.delayed = cached;
	step->u.readback.dest = direct ? pixels : NULL;
	step->u.readback.stride = stride;
	if (cached)
	{
		ConvertFromRGBA8888(pixels, delayed->cached->pixels, stride, rect->w, rect->w, rect->h, format);
		return true;
	}

	if (!wait_for_all(m))
		return false;
	if (direct)
		return true;
	if (delayed)
	{
		const size_t size = (size_t)rect->w * rect->h * 4;

		if (!delayed->cached)
			delayed->cached = (glr_readback_result_t *)calloc(1, sizeof(*delayed->cached));
		if (glr_readback_reserve(delayed->cached, size))
		{
			delayed->cached->rect = *rect;
			glr_runner_copy_readback(&m->runner, rect->w, rect->h, DATA_FORMAT_R8G8B8A8_UNORM, rect->w, delayed->cached->pixels);
		}
	}
	if (!(aspect & (GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)))
		return false;
	glr_runner_copy_readback(&m->runner, rect->w, rect->h, format, stride, pixels);
	return true;
}

/* ---- Commands ---- */

void glr_bind_framebuffer(gl_render_manager_t *m, glr_framebuffer_t *fb, int slot, int aspect)
{
	glr_command_t *c = record(m, GLR_CMD_BIND_FRAMEBUFFER, COMMAND_SIZE(framebuffer));

	c->u.framebuffer.framebuffer = fb;
	c->u.framebuffer.slot = slot;
	c->u.framebuffer.aspect = aspect;
}

void glr_bind_texture(gl_render_manager_t *m, int slot, glr_texture_t *texture)
{
	glr_command_t *c = record(m, GLR_CMD_BIND_TEXTURE, COMMAND_SIZE(texture));

	c->u.texture.texture = texture;
	c->u.texture.slot = slot;
}

void glr_set_sampler(gl_render_manager_t *m, int slot, GLenum wrapS, GLenum wrapT, GLenum magFilter, GLenum minFilter, float anisotropy)
{
	glr_command_t *c = record(m, GLR_CMD_SAMPLER, COMMAND_SIZE(sampler));

	c->u.sampler.slot = (u8)slot;
	c->u.sampler.wrapS = (u16)wrapS;
	c->u.sampler.wrapT = (u16)wrapT;
	c->u.sampler.magFilter = (u16)magFilter;
	c->u.sampler.minFilter = (u16)minFilter;
	c->u.sampler.anisotropy = anisotropy;
}

void glr_set_lod(gl_render_manager_t *m, int slot, float minLod, float maxLod, float lodBias)
{
	glr_command_t *c = record(m, GLR_CMD_LOD, COMMAND_SIZE(lod));

	c->u.lod.slot = slot;
	c->u.lod.minLod = minLod;
	c->u.lod.maxLod = maxLod;
	c->u.lod.lodBias = lodBias;
}

void glr_bind_program(gl_render_manager_t *m, glr_program_t *program)
{
	glr_command_t *c = record(m, GLR_CMD_BIND_PROGRAM, COMMAND_SIZE(program));

	c->u.program.program = program;
}

void glr_uniform_f(gl_render_manager_t *m, const GLint *location, int count, const float *values)
{
	glr_command_t *c = record(m, GLR_CMD_UNIFORM_F, offsetof(glr_command_t, u.uniform.v) + sizeof(float) * count);

	c->u.uniform.location = location;
	c->u.uniform.count = count;
	memcpy(c->u.uniform.v.f, values, sizeof(float) * count);
}

void glr_uniform_ui(gl_render_manager_t *m, const GLint *location, u32 value)
{
	glr_command_t *c = record(m, GLR_CMD_UNIFORM_UI, offsetof(glr_command_t, u.uniform.v) + sizeof(GLuint));

	c->u.uniform.location = location;
	c->u.uniform.v.u = value;
}

void glr_uniform_matrix(gl_render_manager_t *m, const GLint *location, const float *matrix)
{
	glr_command_t *c = record(m, GLR_CMD_UNIFORM_MATRIX, COMMAND_SIZE(matrix));

	c->u.matrix.location = location;
	memcpy(c->u.matrix.m, matrix, sizeof(c->u.matrix.m));
}

void glr_set_depth(gl_render_manager_t *m, bool enabled, bool write, GLenum func)
{
	glr_command_t *c = record(m, GLR_CMD_DEPTH, COMMAND_SIZE(depth));

	c->u.depth.enabled = enabled;
	c->u.depth.write = write;
	c->u.depth.func = (u16)func;
}

void glr_set_stencil(gl_render_manager_t *m, bool enabled, GLenum func, u8 ref, u8 compareMask, u8 writeMask, GLenum sFail, GLenum zFail, GLenum pass)
{
	glr_command_t *c = record(m, GLR_CMD_STENCIL, COMMAND_SIZE(stencil));

	c->u.stencil.enabled = enabled;
	c->u.stencil.ref = ref;
	c->u.stencil.compareMask = compareMask;
	c->u.stencil.writeMask = writeMask;
	c->u.stencil.func = (u16)func;
	c->u.stencil.sFail = (u16)sFail;
	c->u.stencil.zFail = (u16)zFail;
	c->u.stencil.pass = (u16)pass;
}

void glr_set_stencil_disabled(gl_render_manager_t *m)
{
	glr_command_t *c = record(m, GLR_CMD_STENCIL, COMMAND_SIZE(stencil));

	c->u.stencil.enabled = GL_FALSE;
}

void glr_set_blend(gl_render_manager_t *m, int colorMask, GLenum srcColor, GLenum dstColor, GLenum srcAlpha, GLenum dstAlpha, GLenum funcColor, GLenum funcAlpha)
{
	glr_command_t *c = record(m, GLR_CMD_BLEND, COMMAND_SIZE(blend));

	c->u.blend.enabled = GL_TRUE;
	c->u.blend.mask = (u8)colorMask;
	c->u.blend.srcColor = (u16)srcColor;
	c->u.blend.dstColor = (u16)dstColor;
	c->u.blend.srcAlpha = (u16)srcAlpha;
	c->u.blend.dstAlpha = (u16)dstAlpha;
	c->u.blend.funcColor = (u16)funcColor;
	c->u.blend.funcAlpha = (u16)funcAlpha;
}

void glr_set_no_blend(gl_render_manager_t *m, int colorMask)
{
	glr_command_t *c = record(m, GLR_CMD_BLEND, COMMAND_SIZE(blend));

	c->u.blend.enabled = GL_FALSE;
	c->u.blend.mask = (u8)colorMask;
}

void glr_set_blend_color(gl_render_manager_t *m, const float *color)
{
	glr_command_t *c = record(m, GLR_CMD_BLEND_COLOR, COMMAND_SIZE(blendColor));

	memcpy(c->u.blendColor.color, color, sizeof(c->u.blendColor.color));
}

void glr_set_logic_op(gl_render_manager_t *m, bool enabled, GLenum op)
{
	glr_command_t *c = record(m, GLR_CMD_LOGIC_OP, COMMAND_SIZE(logic));

	c->u.logic.enabled = enabled;
	c->u.logic.op = (u16)op;
}

void glr_set_raster(gl_render_manager_t *m, bool cull, GLenum frontFace, GLenum cullFace, bool dither, bool depthClamp)
{
	glr_command_t *c = record(m, GLR_CMD_RASTER, COMMAND_SIZE(raster));

	c->u.raster.frontFace = (u16)frontFace;
	c->u.raster.cullFace = (u16)cullFace;
	c->u.raster.cull = cull;
	c->u.raster.dither = dither;
	c->u.raster.depthClamp = depthClamp;
}

void glr_set_viewport(gl_render_manager_t *m, float x, float y, float w, float h, float minZ, float maxZ)
{
	glr_command_t *c = record(m, GLR_CMD_VIEWPORT, COMMAND_SIZE(viewport));

	c->u.viewport.x = x;
	c->u.viewport.y = y;
	c->u.viewport.w = w;
	c->u.viewport.h = h;
	c->u.viewport.minZ = minZ;
	c->u.viewport.maxZ = maxZ;
}

void glr_set_scissor(gl_render_manager_t *m, int x, int y, int w, int h)
{
	glr_command_t *c = record(m, GLR_CMD_SCISSOR, COMMAND_SIZE(scissor));

	c->u.scissor.x = x;
	c->u.scissor.y = y;
	c->u.scissor.w = w;
	c->u.scissor.h = h;
}

void glr_clear(gl_render_manager_t *m, u32 color, float z, u8 stencil, int mask, int colorMask, const glr_rect_t *scissor)
{
	glr_command_t *c;

	if (!mask)
		return;
	c = record(m, GLR_CMD_CLEAR, COMMAND_SIZE(clear));
	c->u.clear.color = color;
	c->u.clear.z = z;
	c->u.clear.stencil = stencil;
	c->u.clear.colorMask = (u8)colorMask;
	c->u.clear.mask = (u16)mask;
	if (scissor)
		c->u.clear.scissor = *scissor;
	else
		memset(&c->u.clear.scissor, 0, sizeof(c->u.clear.scissor));
}

void glr_draw_indexed(gl_render_manager_t *m, const glr_input_layout_t *layout, const glr_buffer_t *vertices, u32 vertexOffset, const glr_buffer_t *indices, u32 indexOffset, GLenum mode, int count, int maxIndex)
{
	glr_command_t *c = record(m, GLR_CMD_DRAW, COMMAND_SIZE(draw));

	c->u.draw.layout = layout;
	c->u.draw.vertices = vertices;
	c->u.draw.indices = indices;
	c->u.draw.vertexOffset = vertexOffset;
	c->u.draw.indexOffset = indexOffset;
	c->u.draw.count = count;
	c->u.draw.maxIndex = maxIndex;
	c->u.draw.mode = (u16)mode;
}

void glr_draw(gl_render_manager_t *m, const glr_input_layout_t *layout, const glr_buffer_t *vertices, u32 vertexOffset, GLenum mode, int count)
{
	glr_draw_indexed(m, layout, vertices, vertexOffset, NULL, 0, mode, count, 0);
}
