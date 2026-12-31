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

/* What the two threads of GLRenderManager.h have in common: objects, the memory they are filled from, and the mailboxes
 * of delayed readbacks */

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include <retro_math.h>

#include "Common/GPU/OpenGL/GLRenderManager.h"

#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/MemoryUtil.h"

enum
{
	/* A frame's uploads usually fit one chunk of this; more are kept only up to the cap. */
	UPLOAD_CHUNK = 4 * 1024 * 1024,
	UPLOAD_RETAIN = 16 * 1024 * 1024,

	/* To the memory behind a structure, so that it is aligned */
	CHUNK_HEADER = 64,
	BUFFER_HEADER = 64,

	PUSH_MIN = 64 * 1024,
	PUSH_MAX = 512 * 1024 * 1024
};

typedef char chunk_header_fits[sizeof(glr_chunk_t) <= CHUNK_HEADER ? 1 : -1];
typedef char buffer_header_fits[sizeof(glr_buffer_t) <= BUFFER_HEADER ? 1 : -1];

/* ---- Memory for uploads ---- */

static glr_chunk_t *new_chunk(size_t size)
{
	glr_chunk_t *chunk = (glr_chunk_t *)AllocateAlignedMemory(CHUNK_HEADER + size, 16);

	if (chunk)
	{
		chunk->next = NULL;
		chunk->size = size;
	}
	return chunk;
}

u8 *glr_arena_alloc(glr_arena_t *a, size_t size)
{
	u8 *memory;

	size = (size + 15) & ~(size_t)15;
	while (a->chunk && a->offset + size > a->chunk->size)
	{
		if (!a->chunk->next)
		{
			glr_chunk_t *chunk = new_chunk(MAX(size, (size_t)UPLOAD_CHUNK));

			if (!chunk)
				return NULL;
			a->chunk->next = chunk;
		}
		a->chunk = a->chunk->next;
		a->offset = 0;
	}
	if (!a->chunk)
	{
		a->first = new_chunk(MAX(size, (size_t)UPLOAD_CHUNK));
		if (!a->first)
			return NULL;
		a->chunk = a->first;
		a->offset = 0;
	}
	memory = (u8 *)a->chunk + CHUNK_HEADER + a->offset;
	a->offset += size;
	a->used += size;
	return memory;
}

void glr_arena_free(glr_arena_t *a)
{
	glr_chunk_t *chunk = a->first;

	while (chunk)
	{
		glr_chunk_t *next = chunk->next;

		FreeAlignedMemory(chunk);
		chunk = next;
	}
	memset(a, 0, sizeof(*a));
}

void glr_arena_reset(glr_arena_t *a)
{
	/* A frame that spilled into several chunks gets one that fits it next time, up to the cap; past the cap, the extra
	 * goes back. */
	if (a->first && (a->first->next || a->first->size > UPLOAD_RETAIN))
	{
		const size_t want = MAX(MIN(a->used, (size_t)UPLOAD_RETAIN), (size_t)UPLOAD_CHUNK);

		glr_arena_free(a);
		a->first = new_chunk(want);
	}
	a->chunk = a->first;
	a->offset = 0;
	a->used = 0;
}

size_t glr_arena_retained(const glr_arena_t *a)
{
	const glr_chunk_t *chunk;
	size_t total = 0;

	for (chunk = a->first; chunk; chunk = chunk->next)
		total += chunk->size;
	return total;
}

/* ---- Vertices and indices ---- */

static bool add_buffer(glr_push_buffer_t *p)
{
	glr_buffer_t *b = (glr_buffer_t *)AllocateAlignedMemory(BUFFER_HEADER + p->size, 16);

	if (!b)
		return false;
	memset(b, 0, sizeof(*b));
	b->object.type = GLR_BUFFER;
	b->memory = (u8 *)b + BUFFER_HEADER;
	b->size = p->size;
	b->full = p->buffer;
	p->buffer = b;
	return true;
}

void glr_push_begin(gl_render_manager_t *m, glr_push_buffer_t *p)
{
	/* If there was more than one, start over with one that is as large as them all. */
	if (p->buffer && p->buffer->full)
	{
		size_t size = 0;

		while (p->buffer)
		{
			glr_buffer_t *b = p->buffer;

			p->buffer = b->full;
			size += b->size;
			glr_delete(m, b);
		}
		/* If there's another spike, we'll just allocate more anyway. */
		p->size = MIN(MAX(size, (size_t)PUSH_MIN), (size_t)PUSH_MAX);
	}
	if (p->buffer)
	{
		p->buffer->used = 0;
		p->buffer->uploaded = 0;
	}
}

u8 *glr_push(glr_push_buffer_t *p, u32 size, u32 alignment, const glr_buffer_t **buffer, u32 *offset)
{
	glr_buffer_t *b = p->buffer;
	size_t start = b ? (b->used + alignment - 1) & ~(size_t)(alignment - 1) : 0;

	if (!b || start + size + p->slack > b->size)
	{
		while (p->size < (size_t)size + p->slack)
			p->size *= 2;
		if (!add_buffer(p))
			return NULL;
		b = p->buffer;
		start = 0;
	}
	b->used = start + size;
	*buffer = b;
	*offset = (u32)start;
	return b->memory + start;
}

void glr_push_rewind(glr_push_buffer_t *p, u32 end)
{
	p->buffer->used = end;
}

/* From the newest on. What was uploaded before stays as it is: draws may still be reading that. */
void glr_push_flush(glr_push_buffer_t *p)
{
	glr_buffer_t *b;

	for (b = p->buffer; b; b = b->full)
	{
		if (b->used <= b->uploaded)
			continue;
		if (!b->buffer)
		{
			glGenBuffers(1, &b->buffer);
			glBindBuffer(p->target, b->buffer);
			glBufferData(p->target, b->size, NULL, GL_DYNAMIC_DRAW);
		}
		else
			glBindBuffer(p->target, b->buffer);
		glBufferSubData(p->target, b->uploaded, b->used - b->uploaded, b->memory + b->uploaded);
		b->uploaded = b->used;
	}
}

/* ---- Delayed readbacks ---- */

glr_readback_t *glr_readback_create(void)
{
	glr_readback_t *d = (glr_readback_t *)calloc(1, sizeof(*d));

	if (!d)
		return NULL;
	retro_atomic_ptr_init(&d->completed, NULL);
	mpsc_stack_init(&d->returned);
	return d;
}

static void free_result(glr_readback_result_t *result)
{
	if (result)
		free(result->pixels);
	free(result);
}

static void free_results(mpsc_stack_node_t *node)
{
	while (node)
	{
		mpsc_stack_node_t *next = node->next;

		free_result((glr_readback_result_t *)node);
		node = next;
	}
}

void glr_readback_free(glr_readback_t *d)
{
	free_result(d->cached);
	free_result(glr_readback_take(d));
	free_results(mpsc_stack_drain(&d->returned));
	free_results(d->spares);
	free(d);
}

void glr_readback_delete_objects(glr_readback_t *d)
{
	int i;

	for (i = 0; i < 2; i++)
	{
		if (d->fences[i])
			glDeleteSync(d->fences[i]);
		if (d->buffers[i])
			glDeleteBuffers(1, &d->buffers[i]);
		d->fences[i] = NULL;
		d->buffers[i] = 0;
		d->sequence[i] = 0;
	}
}

glr_readback_result_t *glr_readback_take(glr_readback_t *d)
{
	return (glr_readback_result_t *)retro_atomic_exchange_ptr(&d->completed, NULL);
}

void glr_readback_return(glr_readback_t *d, glr_readback_result_t *result)
{
	mpsc_stack_push(&d->returned, &result->node);
}

bool glr_readback_reserve(glr_readback_result_t *result, size_t size)
{
	if (!result)
		return false;
	if (size > result->capacity)
	{
		free(result->pixels);
		result->pixels = (u8 *)malloc(size);
		result->capacity = result->pixels ? size : 0;
	}
	result->size = result->pixels ? size : 0;
	return result->size != 0;
}

void glr_readback_unused(glr_readback_t *d, glr_readback_result_t *result)
{
	result->node.next = d->spares;
	d->spares = &result->node;
}

glr_readback_result_t *glr_readback_acquire(glr_readback_t *d, size_t size)
{
	glr_readback_result_t *result;

	if (!d->spares)
		d->spares = mpsc_stack_drain(&d->returned);
	result = (glr_readback_result_t *)d->spares;
	if (result)
		d->spares = result->node.next;
	else
		result = (glr_readback_result_t *)calloc(1, sizeof(*result));
	if (result && size && !glr_readback_reserve(result, size))
	{
		glr_readback_unused(d, result);
		return NULL;
	}
	return result;
}

/* Only the latest result is useful. This bounds the memory even while the recording thread is waiting for a synchronous
 * task containing many readback steps: a result it never took is filled again. */
void glr_readback_publish(glr_readback_t *d, glr_readback_result_t *result)
{
	glr_readback_result_t *old = (glr_readback_result_t *)retro_atomic_exchange_ptr(&d->completed, result);

	if (old)
		glr_readback_unused(d, old);
}

void glr_readback_fail(glr_readback_t *d)
{
	glr_readback_result_t *result = glr_readback_acquire(d, 0);

	d->failed = true;
	if (!result)
		return;
	result->rect = d->gpuRect;
	result->size = 0;
	glr_readback_publish(d, result);
}

/* ---- The end of objects ---- */

static void delete_framebuffer(glr_framebuffer_t *fb)
{
	if (fb->readback)
	{
		glr_readback_delete_objects(fb->readback);
		glr_readback_free(fb->readback);
	}
	if (fb->handle)
	{
		if (gl_extensions.ARB_framebuffer_object || gl_extensions.IsGLES)
		{
			glBindFramebuffer(GL_FRAMEBUFFER, fb->handle);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
			glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
			glBindFramebuffer(GL_FRAMEBUFFER, g_defaultFBO);
			glDeleteFramebuffers(1, &fb->handle);
		}
#ifndef USING_GLES2
		else if (gl_extensions.EXT_framebuffer_object)
		{
			glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb->handle);
			glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
			glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER_EXT, 0);
			glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, g_defaultFBO);
			glDeleteFramebuffersEXT(1, &fb->handle);
		}
#endif
	}
	/* These can only be set when supported. */
	if (fb->z_stencil_buffer)
		glDeleteRenderbuffers(1, &fb->z_stencil_buffer);
	if (fb->z_buffer)
		glDeleteRenderbuffers(1, &fb->z_buffer);
	if (fb->stencil_buffer)
		glDeleteRenderbuffers(1, &fb->stencil_buffer);
	if (fb->color_texture.texture)
		glDeleteTextures(1, &fb->color_texture.texture);
	if (fb->z_stencil_texture.texture)
		glDeleteTextures(1, &fb->z_stencil_texture.texture);
}

static void delete_buffer(glr_buffer_t *b)
{
	if (b->buffer)
		glDeleteBuffers(1, &b->buffer);
	FreeAlignedMemory(b);
}

/* What was never made has no name, and needs no context. */
void glr_object_destroy(glr_object_t *object)
{
	switch (object->type)
	{
	case GLR_TEXTURE:
		if (((glr_texture_t *)object)->texture)
			glDeleteTextures(1, &((glr_texture_t *)object)->texture);
		break;
	case GLR_FRAMEBUFFER:
		delete_framebuffer((glr_framebuffer_t *)object);
		break;
	case GLR_SHADER:
		if (((glr_shader_t *)object)->shader)
			glDeleteShader(((glr_shader_t *)object)->shader);
		break;
	case GLR_PROGRAM:
		if (((glr_program_t *)object)->program)
			glDeleteProgram(((glr_program_t *)object)->program);
		free(((glr_program_t *)object)->desc.owned);
		break;
	case GLR_BUFFER:
		delete_buffer((glr_buffer_t *)object);
		return;
	case GLR_PUSH_BUFFER:
	{
		glr_push_buffer_t *p = (glr_push_buffer_t *)object;

		while (p->buffer)
		{
			glr_buffer_t *b = p->buffer;

			p->buffer = b->full;
			delete_buffer(b);
		}
	}
	break;
	default:
		break;
	}
	free(object);
}
