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

/* OpenGL from two threads: one records what is to be done, frame by frame, and the one that has the context does it.
 *
 * What is recorded goes over in tasks, which come back to be used again with all their memory, so a frame allocates
 * nothing once the first ones have shown what it needs. Objects are made by the recording thread as well, and get their
 * GL names when the task with them is run. Whoever has the context deletes them. */

#pragma once

#include <stddef.h>

#include <boolean.h>
#include <queues/mpsc_stack.h>
#include <retro_atomic.h>

#include "Common/CommonTypes.h"
#include "Common/GPU/DataFormat.h"
#include "Common/GPU/MiscTypes.h"
#include "Common/GPU/OpenGL/GLCommon.h"
#include "Common/GPU/thin3d.h"

enum
{
	GLR_TEXTURE_SLOTS = 8,
	GLR_FRAMES = 3,         /* in flight, at most */
	GLR_ATTRIBUTES = 8
};

/* What the frontend draws to */
extern GLuint g_defaultFBO;

typedef struct glr_viewport
{
	float x, y, w, h, minZ, maxZ;
} glr_viewport_t;

typedef struct glr_rect
{
	int x, y, w, h;
} glr_rect_t;

/* ---- Objects ---- */

typedef enum glr_object_type
{
	GLR_TEXTURE,
	GLR_FRAMEBUFFER,
	GLR_SHADER,
	GLR_PROGRAM,
	GLR_INPUT_LAYOUT,
	GLR_BUFFER,
	GLR_PUSH_BUFFER
} glr_object_type_t;

/* What each begins with */
typedef struct glr_object
{
	struct glr_object *next;        /* of those to delete */
	glr_object_type_t type;
} glr_object_t;

typedef struct glr_texture
{
	glr_object_t object;
	GLuint texture;
	GLenum target;
	u16 w;
	u16 h;
	u16 d;
	u8 numMips;
	/* What it is set to, which the render thread knows */
	GLenum wrapS;
	GLenum wrapT;
	GLenum magFilter;
	GLenum minFilter;
	float anisotropy;
	float minLod;
	float maxLod;
	float lodBias;
} glr_texture_t;

typedef struct glr_readback_result
{
	mpsc_stack_node_t node;
	glr_rect_t rect;
	u8 *pixels;
	size_t size;                    /* 0: it failed */
	size_t capacity;
} glr_readback_result_t;

/* Reading a framebuffer back without a wait. The recording thread has the pixels that it was given last; the render
 * thread has the buffers and fences. The latest completed copy changes hands in a mailbox of one, and those that are
 * done with come back in a stack, so the same few go round. */
typedef struct glr_readback
{
	/* The recording thread's */
	glr_readback_result_t *cached;
	bool disabled;

	retro_atomic_ptr_t completed;
	mpsc_stack_t returned;

	/* The render thread's */
	mpsc_stack_node_t *spares;
	glr_rect_t gpuRect;
	GLuint buffers[2];
	GLsync fences[2];
	u64 sequence[2];
	u64 submitted;
	bool failed;
} glr_readback_t;

typedef enum glr_read_state
{
	GLR_READ_FREE,                  /* From here on it is the recording thread's, */
	GLR_READ_ASKED,                 /* the render thread's, */
	GLR_READ_THERE,                 /* the recording thread's, */
	GLR_READ_FAILED,
	GLR_READ_RETURNED               /* and the render thread's. */
} glr_read_state_t;

/* One that nothing has waited for yet. The pixels are lent as they are mapped. */
typedef struct glr_read
{
	retro_atomic_int_t state;
	glr_rect_t rect;
	const u8 *mapped;
	/* The recording thread's */
	bool given_up;
	/* The render thread's */
	GLuint buffer;
	GLsync fence;
	size_t size;
} glr_read_t;

typedef struct glr_framebuffer
{
	glr_object_t object;
	int width;
	int height;
	bool z_stencil;
	GLuint handle;
	glr_texture_t color_texture;
	/* Either z_stencil_texture, z_stencil_buffer, or (z_buffer and stencil_buffer) are set. */
	glr_texture_t z_stencil_texture;
	GLuint z_stencil_buffer;
	GLuint z_buffer;
	GLuint stencil_buffer;
	glr_readback_t *readback;       /* NULL until there is one */
} glr_framebuffer_t;

typedef struct glr_shader
{
	glr_object_t object;
	GLuint shader;
	GLuint stage;
	bool failed;                    /* Not known until a later frame */
	const char *code;               /* right behind this, as is the other */
	const char *desc;
} glr_shader_t;

typedef struct glr_semantic
{
	int location;
	const char *name;
} glr_semantic_t;

typedef struct glr_uniform
{
	const char *name;
	int slot;                       /* of a sampler, or -1 */
	bool required;                  /* It is logged if it isn't there. */
} glr_uniform_t;

/* The tables are only lent, for as long as there is the program. */
typedef struct glr_program_desc
{
	glr_shader_t *vs;
	glr_shader_t *fs;
	const glr_semantic_t *semantics;
	int numSemantics;
	const glr_uniform_t *uniforms;
	int numUniforms;
	/* One for each uniform, set by the render thread once it is linked: -1 if the shaders don't have it */
	GLint *locations;
	/* What goes with the program when it does, by free(). Those may be in it. */
	void *owned;
	bool dualSource;
	u8 clipDistances;               /* how many are on */
} glr_program_desc_t;

typedef struct glr_program
{
	glr_object_t object;
	GLuint program;
	bool firstSight;                /* Asked for inside a frame: a draw met it for the first time. */
	glr_program_desc_t desc;
} glr_program_t;

typedef struct glr_attribute
{
	u8 location;
	u8 count;
	GLboolean normalized;
	u16 type;
	u32 offset;
} glr_attribute_t;

typedef struct glr_input_layout
{
	glr_object_t object;
	glr_attribute_t attributes[GLR_ATTRIBUTES];
	int count;
	int stride;
	int mask;                       /* 1 << location of each */
} glr_input_layout_t;

/* A GL buffer, which is made when it is first uploaded to */
typedef struct glr_buffer
{
	glr_object_t object;
	struct glr_buffer *full;        /* The one before, of the same frame */
	GLuint buffer;
	u8 *memory;                     /* What it is filled from, right behind this */
	size_t size;
	size_t used;
	size_t uploaded;
} glr_buffer_t;

/* Vertices or indices of a frame, uploaded in one go at its end */
typedef struct glr_push_buffer
{
	glr_object_t object;
	struct glr_push_buffer *nextOfFrame;
	int frame;
	GLenum target;
	u32 slack;
	glr_buffer_t *buffer;           /* the one that is filled */
	size_t size;                    /* of the next one */
} glr_push_buffer_t;

/* ---- What is recorded ---- */

typedef enum glr_command_type
{
	GLR_CMD_DEPTH,
	GLR_CMD_STENCIL,
	GLR_CMD_BLEND,
	GLR_CMD_BLEND_COLOR,
	GLR_CMD_LOGIC_OP,
	GLR_CMD_UNIFORM_F,
	GLR_CMD_UNIFORM_UI,
	GLR_CMD_UNIFORM_MATRIX,
	GLR_CMD_SAMPLER,
	GLR_CMD_LOD,
	GLR_CMD_VIEWPORT,
	GLR_CMD_SCISSOR,
	GLR_CMD_RASTER,
	GLR_CMD_CLEAR,
	GLR_CMD_BIND_PROGRAM,
	GLR_CMD_BIND_TEXTURE,
	GLR_CMD_BIND_FRAMEBUFFER,
	GLR_CMD_DRAW
} glr_command_type_t;

/* Only as much of one is stored as it has: see size. */
typedef struct glr_command
{
	u16 type;
	u16 size;                       /* to the next one */
	union
	{
		struct
		{
			GLboolean enabled;
			u8 mask;
			u16 srcColor;
			u16 dstColor;
			u16 srcAlpha;
			u16 dstAlpha;
			u16 funcColor;
			u16 funcAlpha;
		} blend;
		struct
		{
			float color[4];
		} blendColor;
		struct
		{
			GLboolean enabled;
			u16 op;
		} logic;
		struct
		{
			GLboolean enabled;
			GLboolean write;
			u16 func;
		} depth;
		struct
		{
			GLboolean enabled;
			u8 ref;
			u8 compareMask;
			u8 writeMask;
			u16 func;
			u16 sFail;
			u16 zFail;
			u16 pass;
		} stencil;
		struct
		{
			const glr_input_layout_t *layout;
			const glr_buffer_t *vertices;
			const glr_buffer_t *indices;    /* u16; NULL without */
			u32 vertexOffset;
			u32 indexOffset;
			GLint count;
			GLint maxIndex;
			u16 mode;
		} draw;
		struct
		{
			const GLint *location;          /* A pointer, as the program may not be linked yet. */
			u32 count;
			union
			{
				float f[4];
				GLuint u;
			} v;
		} uniform;
		struct
		{
			const GLint *location;
			float m[16];
		} matrix;
		struct
		{
			u32 color;
			float z;
			u8 stencil;
			u8 colorMask;                   /* Like blend, but for the clear. */
			u16 mask;                       /* GL_COLOR_BUFFER_BIT etc */
			glr_rect_t scissor;             /* w is 0 for none */
		} clear;
		struct
		{
			glr_texture_t *texture;
			int slot;
		} texture;
		struct
		{
			glr_framebuffer_t *framebuffer;
			int slot;
			int aspect;
		} framebuffer;
		struct
		{
			glr_program_t *program;
		} program;
		struct
		{
			u8 slot;
			u16 wrapS;
			u16 wrapT;
			u16 magFilter;
			u16 minFilter;                  /* also includes mip. GL... */
			float anisotropy;
		} sampler;
		struct
		{
			int slot;
			float minLod;
			float maxLod;
			float lodBias;
		} lod;
		glr_viewport_t viewport;
		glr_rect_t scissor;
		struct
		{
			u16 frontFace;
			u16 cullFace;
			GLboolean cull;
			GLboolean dither;
			GLboolean depthClamp;
		} raster;
	} u;
} glr_command_t;

typedef enum glr_step_type
{
	GLR_STEP_RENDER,
	GLR_STEP_COPY,
	GLR_STEP_BLIT,
	GLR_STEP_READBACK,
	GLR_STEP_START_READ,
	GLR_STEP_FINISH_READ
} glr_step_type_t;

typedef struct glr_step
{
	struct glr_step *next;
	glr_step_type_t type;
	const char *tag;
	/* Of glr_command_t, for GLR_STEP_RENDER */
	u8 *commands;
	size_t used;
	size_t capacity;
	union
	{
		struct
		{
			glr_framebuffer_t *framebuffer;
		} render;
		struct
		{
			glr_framebuffer_t *src;
			glr_framebuffer_t *dst;
			glr_rect_t srcRect;
			glr_rect_t dstRect;             /* A copy only has x and y. */
			int aspect;
			bool filter;
		} copy;
		struct
		{
			glr_framebuffer_t *src;
			glr_rect_t rect;
			int aspect;
			bool delayed;
			/* When set, the pixels go straight here (RGBA8888, stride pixels per row). */
			u8 *dest;
			int stride;
		} readback;
		struct
		{
			struct glr_read *read;
			glr_framebuffer_t *src;
		} read;
	} u;
} glr_step_t;

/* Making objects and filling them comes before all steps of a task. */
typedef enum glr_init_type
{
	GLR_INIT_TEXTURE,
	GLR_INIT_FRAMEBUFFER,
	GLR_INIT_SHADER,
	GLR_INIT_PROGRAM,
	GLR_INIT_PUSH_BUFFER,
	GLR_INIT_TEXTURE_IMAGE,
	GLR_INIT_TEXTURE_FINISH
} glr_init_type_t;

typedef struct glr_init
{
	glr_init_type_t type;
	union
	{
		glr_texture_t *texture;
		glr_framebuffer_t *framebuffer;
		glr_shader_t *shader;
		glr_program_t *program;
		glr_push_buffer_t *push;
		struct
		{
			glr_texture_t *texture;
			u8 *data;
			DataFormat format;
			u16 width;
			u16 height;
			u16 depth;
			u8 level;
			bool owned;
		} image;
		struct
		{
			glr_texture_t *texture;
			int levels;
			bool generateMips;
		} finish;
	} u;
} glr_init_t;

typedef enum glr_task_type
{
	GLR_TASK_SUBMIT,
	GLR_TASK_PRESENT,
	GLR_TASK_SYNC,
	GLR_TASK_PAUSE,
	GLR_TASK_EXIT
} glr_task_type_t;

typedef struct glr_task
{
	mpsc_stack_node_t node;
	glr_task_type_t type;
	int frame;
	glr_step_t *steps;
	glr_step_t *lastStep;
	glr_init_t *inits;              /* of array/rbuf.h */
	glr_object_t *garbage;
	bool begun;                     /* Its programs are being made. */
} glr_task_t;

/* ---- Running it ---- */

/* The state of the thread with the context. Zeros to begin with, but for caps */
typedef struct glr_runner
{
	DeviceCaps caps;
	glr_framebuffer_t *framebuffer;
	int framebufferHeight;
	int targetWidth;
	int targetHeight;
	GLuint vao;
	GLuint drawHandle;
	GLuint readHandle;
	float maxAnisotropy;
	bool debugGroups;
	/* For reading back what needs a conversion */
	u8 *readback;
	size_t readbackSize;
	int readbackAspect;
	/* What linking programs costs the thread that draws */
	int linked;
	int linkedInFrame;              /* asked for by a draw */
} glr_runner_t;

void glr_runner_start(glr_runner_t *r);
void glr_runner_stop(glr_runner_t *r);
/* Has the driver begin with the shaders and programs of them, before the rest. */
void glr_runner_begin_programs(const glr_init_t *inits, size_t count);
/* Whether glr_runner_inits() finds them made. True if the driver doesn't tell */
bool glr_runner_programs_done(const glr_init_t *inits, size_t count);
void glr_runner_inits(glr_runner_t *r, const glr_init_t *inits, size_t count);
/* Those that the GPU is done with are mapped, and those that are returned can be used again. */
void glr_runner_reads(glr_read_t *reads, int count);
void glr_runner_drop_read(glr_read_t *read);
void glr_runner_steps(glr_runner_t *r, const glr_step_t *steps);
/* What was read back last. The recording thread does this while the other waits for work. */
void glr_runner_copy_readback(const glr_runner_t *r, int width, int height, DataFormat format, int stride, u8 *pixels);

/* ---- Memory of a frame ---- */

typedef struct glr_chunk
{
	struct glr_chunk *next;
	size_t size;
} glr_chunk_t;

/* Texture data the render thread uploads from, written by the thread that records the frame. Reset once the frame slot
 * comes round again, when the render thread is done with it, so an upload costs no allocation: large ones were a fresh,
 * page-faulting mapping each on Windows. */
typedef struct glr_arena
{
	glr_chunk_t *first;
	glr_chunk_t *chunk;             /* that is filled */
	size_t offset;
	size_t used;                    /* of all of them */
} glr_arena_t;

/* Aligned to 16 bytes, until the reset. NULL if there is no memory */
u8 *glr_arena_alloc(glr_arena_t *a, size_t size);
void glr_arena_reset(glr_arena_t *a);
void glr_arena_free(glr_arena_t *a);
size_t glr_arena_retained(const glr_arena_t *a);

/* ---- Delayed readbacks ---- */

glr_readback_t *glr_readback_create(void);
/* Without the GL objects: those are gone after this. */
void glr_readback_free(glr_readback_t *d);
void glr_readback_delete_objects(glr_readback_t *d);
/* The recording thread: the latest result, or NULL, and one back that it is done with */
glr_readback_result_t *glr_readback_take(glr_readback_t *d);
void glr_readback_return(glr_readback_t *d, glr_readback_result_t *result);
/* Makes room in one, which may be NULL. False if there is no memory */
bool glr_readback_reserve(glr_readback_result_t *result, size_t size);
/* The render thread: one to fill, with room for size (NULL without memory), and out with it */
glr_readback_result_t *glr_readback_acquire(glr_readback_t *d, size_t size);
void glr_readback_publish(glr_readback_t *d, glr_readback_result_t *result);
void glr_readback_unused(glr_readback_t *d, glr_readback_result_t *result);
void glr_readback_fail(glr_readback_t *d);

/* ---- The manager ---- */

typedef struct glr_frame
{
	retro_atomic_int_t busy;        /* until the render thread has presented it */
	/* The recording thread's */
	glr_arena_t upload;
	/* The render thread's */
	glr_object_t *garbage;          /* of the last time */
	glr_push_buffer_t *pushes;
} glr_frame_t;

typedef struct gl_render_manager
{
	/* The recording thread's */
	glr_step_t *steps;
	glr_step_t *lastStep;
	glr_step_t *current;            /* The last one if it renders, and drawing may go on */
	glr_init_t *inits;
	glr_object_t *garbage;
	glr_task_t *freeTasks;
	glr_step_t *freeSteps;
	int frame;
	int inflightFrames;
	bool insideFrame;
	InvalidationCallback invalidated;
	void *invalidatedUser;
	glr_command_t lost;             /* where a command goes without memory for it, or a step */

	retro_atomic_int_t syncing;
	mpsc_stack_t tasks;
	mpsc_stack_t spent;             /* back from the render thread */

	/* The render thread's */
	mpsc_stack_node_t *waiting;     /* tasks, the oldest first */
	bool exited;
	bool held;                      /* The frame that is next waits for programs, */
	int holds;                      /* in so many calls, */
	int framesHeld;                 /* as others did */
	glr_runner_t runner;

	glr_frame_t frames[GLR_FRAMES];
	glr_read_t reads[DRAW_READS_MAX];
} gl_render_manager_t;

/* From zeros. Both on the thread with the context, the second once the other thread is gone */
void glr_init(gl_render_manager_t *m, const DeviceCaps *caps);
void glr_free(gl_render_manager_t *m);

/* The thread with the context. False from the later two means it's time to exit. */
void glr_thread_start(gl_render_manager_t *m);
void glr_thread_end(gl_render_manager_t *m);
/* Until a frame is presented. With may_hold that can be later, when the driver is still making programs for it: then
 * glr_thread_held(), and the next call goes on with it. */
bool glr_thread_frame(gl_render_manager_t *m, bool may_hold);
bool glr_thread_held(const gl_render_manager_t *m);
/* Until what glr_notify_paused() queues */
bool glr_thread_run_until_paused(gl_render_manager_t *m);

/* All else is for the thread that records. */

void glr_notify_exit(gl_render_manager_t *m);
/* Once it has parked, after its last frame's work is queued */
void glr_notify_paused(gl_render_manager_t *m);

/* Before the first frame */
void glr_set_inflight_frames(gl_render_manager_t *m, int frames);
/* Makes sure that the render thread has caught up enough that this frame's memory can be written again. */
void glr_begin_frame(gl_render_manager_t *m);
void glr_finish(gl_render_manager_t *m);
void glr_present(gl_render_manager_t *m);

/* NULL if there is no memory, all of them */
glr_texture_t *glr_create_texture(gl_render_manager_t *m, GLenum target, int width, int height, int depth, int numMips);
glr_framebuffer_t *glr_create_framebuffer(gl_render_manager_t *m, int width, int height, bool z_stencil);
/* prelude goes before the code, and may be empty. */
glr_shader_t *glr_create_shader(gl_render_manager_t *m, GLuint stage, const char *prelude, const char *code, const char *desc);
/* desc->owned is freed if it fails. */
glr_program_t *glr_create_program(gl_render_manager_t *m, const glr_program_desc_t *desc);
glr_input_layout_t *glr_create_input_layout(const glr_attribute_t *attributes, int count, int stride);
/* For that frame's vertices or indices. Slack is reserved space at the end of each buffer, for decoders that write more
 * than they have with their last store. */
glr_push_buffer_t *glr_create_push_buffer(gl_render_manager_t *m, int frame, GLenum target, size_t size, u32 slack);

/* Any of them, once nothing more is recorded with it. NULL is fine. */
void glr_delete(gl_render_manager_t *m, void *object);
/* At once, on the render thread */
void glr_object_destroy(glr_object_t *object);

/* Memory for a texture's data, and whether glr_texture_image() has to free it */
u8 *glr_upload_memory(gl_render_manager_t *m, size_t size, bool *owned);
void glr_texture_image(gl_render_manager_t *m, glr_texture_t *texture, int level, int width, int height, int depth, DataFormat format, u8 *data, bool owned);
void glr_finish_texture(gl_render_manager_t *m, glr_texture_t *texture, int levels, bool generateMips);

/* At the start of its frame */
void glr_push_begin(gl_render_manager_t *m, glr_push_buffer_t *p);
/* Memory that is uploaded before anything of the frame is drawn, to be written right away. NULL if there is none. */
u8 *glr_push(glr_push_buffer_t *p, u32 size, u32 alignment, const glr_buffer_t **buffer, u32 *offset);
/* Gives back what of the last one wasn't used, from that offset on. */
void glr_push_rewind(glr_push_buffer_t *p, u32 end);
/* Uploads what is new. The render thread, while the other waits for it or is done with the frame */
void glr_push_flush(glr_push_buffer_t *p);

/* This starts a new step (like a "render pass" in Vulkan).
 *
 * After a copy or the other functions that start steps, you need to call this before making any new render state changes
 * or draw calls.
 *
 * The following state needs to be reset by the caller after calling this (and will thus not safely carry over from the
 * previous one): viewport and scissor, depth and stencil, blend, raster state like culling. */
void glr_bind_target(gl_render_manager_t *m, glr_framebuffer_t *fb, const RenderPassInfo *pass, const char *tag);
bool glr_in_render_pass(const gl_render_manager_t *m);
/* aspect: GL_COLOR_BUFFER_BIT etc, here and below */
void glr_copy_framebuffer(gl_render_manager_t *m, glr_framebuffer_t *src, const glr_rect_t *srcRect, glr_framebuffer_t *dst, int x, int y, int aspect, const char *tag);
void glr_blit_framebuffer(gl_render_manager_t *m, glr_framebuffer_t *src, const glr_rect_t *srcRect, glr_framebuffer_t *dst, const glr_rect_t *dstRect, int aspect, bool filter, const char *tag);
/* Color, without a wait. 0 if it can't */
int glr_start_read(gl_render_manager_t *m, glr_framebuffer_t *src, const glr_rect_t *rect, const char *tag);
bool glr_read_done(gl_render_manager_t *m, int read);
/* pixels may be NULL. interrupted is set if that ended the step. */
bool glr_finish_read(gl_render_manager_t *m, int read, DataFormat format, u8 *pixels, int stride, bool *interrupted);
bool glr_read_framebuffer(gl_render_manager_t *m, glr_framebuffer_t *src, int aspect, const glr_rect_t *rect, DataFormat format, u8 *pixels, int stride, DrawReadback mode, const char *tag);

/* The rest is for a step that renders. */

void glr_bind_framebuffer(gl_render_manager_t *m, glr_framebuffer_t *fb, int slot, int aspect);
void glr_bind_texture(gl_render_manager_t *m, int slot, glr_texture_t *texture);
/* Of the texture that is bound, as GL has it */
void glr_set_sampler(gl_render_manager_t *m, int slot, GLenum wrapS, GLenum wrapT, GLenum magFilter, GLenum minFilter, float anisotropy);
void glr_set_lod(gl_render_manager_t *m, int slot, float minLod, float maxLod, float lodBias);
void glr_bind_program(gl_render_manager_t *m, glr_program_t *program);
/* The location is read when it is run, and nothing is done if there is none. */
void glr_uniform_f(gl_render_manager_t *m, const GLint *location, int count, const float *values);
void glr_uniform_ui(gl_render_manager_t *m, const GLint *location, u32 value);
void glr_uniform_matrix(gl_render_manager_t *m, const GLint *location, const float *matrix);
void glr_set_depth(gl_render_manager_t *m, bool enabled, bool write, GLenum func);
void glr_set_stencil(gl_render_manager_t *m, bool enabled, GLenum func, u8 ref, u8 compareMask, u8 writeMask, GLenum sFail, GLenum zFail, GLenum pass);
void glr_set_stencil_disabled(gl_render_manager_t *m);
void glr_set_blend(gl_render_manager_t *m, int colorMask, GLenum srcColor, GLenum dstColor, GLenum srcAlpha, GLenum dstAlpha, GLenum funcColor, GLenum funcAlpha);
void glr_set_no_blend(gl_render_manager_t *m, int colorMask);
void glr_set_blend_color(gl_render_manager_t *m, const float *color);
void glr_set_logic_op(gl_render_manager_t *m, bool enabled, GLenum op);
void glr_set_raster(gl_render_manager_t *m, bool cull, GLenum frontFace, GLenum cullFace, bool dither, bool depthClamp);
void glr_set_viewport(gl_render_manager_t *m, float x, float y, float w, float h, float minZ, float maxZ);
void glr_set_scissor(gl_render_manager_t *m, int x, int y, int w, int h);
/* mask: aspects. scissor may be NULL, for all of it. */
void glr_clear(gl_render_manager_t *m, u32 color, float z, u8 stencil, int mask, int colorMask, const glr_rect_t *scissor);
void glr_draw(gl_render_manager_t *m, const glr_input_layout_t *layout, const glr_buffer_t *vertices, u32 vertexOffset, GLenum mode, int count);
/* Would really love to have a basevertex parameter, but impossible in unextended GLES, without glDrawElementsBaseVertex,
 * unfortunately. maxIndex is passed on to the driver through glDrawRangeElements, which saves drivers that need the index
 * range (like Panfrost) from scanning the index data on the CPU for every draw. */
void glr_draw_indexed(gl_render_manager_t *m, const glr_input_layout_t *layout, const glr_buffer_t *vertices, u32 vertexOffset, const glr_buffer_t *indices, u32 indexOffset, GLenum mode, int count, int maxIndex);
