/* Copyright (c) 2015- PPSSPP Project.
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

/* Vulkan from two threads: one records what is to be drawn, frame by frame, and another one makes command buffers of it.
 *
 * This takes the role that a GL driver has, of putting render passes in order and making fewer of them. Only draws, binds
 * and copies go through here. Resources are made as usual, which is the nice thing with Vulkan.
 *
 * What is recorded goes over in tasks, which come back to be used again with all their memory, so a frame allocates
 * nothing once the first ones have shown what it needs. */

#pragma once

#include <stddef.h>

#include <boolean.h>
#include <formats/video_hw_frame.h>
#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "Common/CommonTypes.h"
#include "Common/GPU/DataFormat.h"
#include "Common/GPU/MiscTypes.h"
#include "Common/GPU/Vulkan/VulkanContext.h"
#include "Common/GPU/Vulkan/VulkanObjects.h"
#include "Common/GPU/thin3d.h"

typedef struct vk_render_manager vk_render_manager_t;
typedef struct vkr_frame vkr_frame_t;
typedef struct vkr_pipeline vkr_pipeline_t;

/* ---- Render passes ---- */

/* What a pipeline has to fit, as far as it matters here: flags, but for the last one */
enum
{
	VKR_PASS_DEFAULT = 0,
	VKR_PASS_DEPTH = 1,
	VKR_PASS_MULTIVIEW = 2,
	VKR_PASS_MULTISAMPLE = 4,
	/* None of the others with this. It can always clear or drop what was there, so the bandwidth for depth doesn't
	 * matter and there is no version without. */
	VKR_PASS_BACKBUFFER = 8,
	VKR_PASS_TYPES
};

/* The next one of a step */
#define VKR_NEXT(c) ((vkr_command_t *)((u8 *)(c) + (c)->size))

#define VKR_PASS_HAS_DEPTH(type) (((type) & VKR_PASS_DEPTH) || (type) == VKR_PASS_BACKBUFFER)

/* What is done to an attachment's contents. DrawLoad, and whether they are needed after the pass */
typedef struct vkr_load_store
{
	u8 color;
	u8 depth;
	u8 stencil;
	bool drop_color;
	bool drop_depth;
	bool drop_stencil;
} vkr_load_store_t;

enum { VKR_LOAD_STORES = 3 * 3 * 3 * 2 * 2 * 2 };

/* level is that of thin3d's multisampling. */
VkSampleCountFlagBits vkr_samples(int level);
/* Any thread, as both make them when they are needed. Samples isn't in the key but for 1 or more, so they can't be mixed. */
VkRenderPass vkr_render_pass(vk_render_manager_t *m, const vkr_load_store_t *ops, int type, VkSampleCountFlagBits samples);

/* ---- Framebuffers ---- */

typedef struct vkr_image
{
	VkImage image;
	vk_heap_alloc_t alloc;
	VkImageView target;                 /* of all layers, and depth as well as stencil */
	VkImageView array;                  /* of all layers, for textures. No stencil */
	VkImageView of_layer[2];
	VkFormat format;
	int layers;
	/* Where the steps that were run so far have left it. It is the render thread's. */
	VkImageLayout layout;
} vkr_image_t;

typedef struct vkr_framebuffer
{
	vk_render_manager_t *manager;
	int width;
	int height;
	int layers;
	VkSampleCountFlagBits samples;
	vkr_image_t color;
	vkr_image_t depth;                  /* image is VK_NULL_HANDLE without. */
	/* Only with more than one sample. What is drawn goes here, and is resolved to the other two. */
	vkr_image_t color_samples;
	vkr_image_t depth_samples;
	/* By type of render pass. Any such pass fits them. The render thread's */
	VkFramebuffer handles[VKR_PASS_TYPES];
	char tag[64];
} vkr_framebuffer_t;

/* NULL without memory. Once nothing more is recorded with it, it can be deleted. */
vkr_framebuffer_t *vkr_create_framebuffer(vk_render_manager_t *m, int width, int height, int layers, int samples_level, bool depth, const char *tag);
void vkr_delete_framebuffer(vkr_framebuffer_t *fb);
VkImageView vkr_framebuffer_target_view(const vkr_framebuffer_t *fb);

/* ---- Shaders and pipelines ---- */

/* From the bank of those that were compiled ahead. The first pipeline that needs its module makes it. */
typedef struct vkr_shader
{
	VulkanContext *vulkan;
	VkShaderStageFlagBits stage;
	char *source;                       /* until then */
	VkShaderModule module;
	retro_atomic_int_t claimed;
	retro_atomic_int_t pending;         /* until it is there, or failed */
} vkr_shader_t;

vkr_shader_t *vkr_create_shader(VulkanContext *vulkan, VkShaderStageFlagBits stage, const char *source);
/* NULL is fine. */
void vkr_delete_shader(vkr_shader_t *s);
/* Any thread. VK_NULL_HANDLE if it failed */
VkShaderModule vkr_shader_module(vkr_shader_t *s);

/* Only a single descriptor set, due to compatibility with some ancient devices. */
typedef union vkr_descriptor
{
	struct
	{
		VkImageView view;               /* or buffer: VK_NULL_HANDLE for none */
		VkSampler sampler;
	} image;
	struct
	{
		VkBuffer buffer;
		u32 range;
		u32 offset;
	} buffer;
} vkr_descriptor_t;

typedef struct vkr_layout
{
	vk_render_manager_t *manager;
	retro_atomic_ptr_t next;            /* of all there are. The render thread reads it. */
	VkPipelineLayout layout;
	VkDescriptorSetLayout set_layout;
	vk_binding_t bindings[VK_MAX_BINDINGS];
	int count;
	/* The sets that are recorded, and how many of them the render thread has written */
	struct
	{
		vk_desc_pool_t pool;
		vkr_descriptor_t *descriptors;  /* count for each. These are of array/rbuf.h. */
		VkDescriptorSet *sets;
		u32 written;
	} frames[VULKAN_FRAMES];
} vkr_layout_t;

vkr_layout_t *vkr_create_layout(vk_render_manager_t *m, const vk_binding_t *bindings, int count, const char *tag);
void vkr_delete_layout(vkr_layout_t *l);

/* What a pipeline uses */
enum
{
	VKR_USES_BLEND_COLOR = 1,
	VKR_USES_DEPTH_STENCIL = 2,         /* reads or writes either */
	VKR_USES_DISCARD = 4
};

/* Viewport and scissor, stencil masks and reference, and the blend color are always set apart. */
typedef struct vkr_pipeline_desc
{
	VkPipelineCache cache;
	vkr_layout_t *layout;
	vkr_shader_t *vs;                   /* These have to stay. */
	vkr_shader_t *fs;
	u32 uses;
	VkPrimitiveTopology topology;
	VkCullModeFlags cull;
	bool depth_clamp;
	bool depth_test;
	bool depth_write;
	bool stencil_test;
	bool logic_op;
	VkCompareOp depth_op;
	VkLogicOp logic;
	VkStencilOpState stencil;           /* of both sides */
	VkPipelineColorBlendAttachmentState blend;
	u32 stride;
	int attribute_count;
	VkVertexInputAttributeDescription attributes[8];
} vkr_pipeline_desc_t;

/* One for a type of render pass */
typedef struct vkr_variant
{
	struct vkr_variant *next;           /* that the same thread is to make */
	vkr_pipeline_t *pipeline;
	VkRenderPass pass;
	int type;
	VkSampleCountFlagBits samples;
	VkPipeline handle;                  /* VK_NULL_HANDLE if it failed */
	retro_atomic_int_t pending;
} vkr_variant_t;

struct vkr_pipeline
{
	vk_render_manager_t *manager;
	vkr_pipeline_desc_t desc;
	/* Claimed with CAS. One that is taken out is freed when no frame can use it any more. */
	retro_atomic_ptr_t variants[VKR_PASS_TYPES];
	char tag[64];
};

/* types is a mask of 1 << type: those that are made right away, by other threads. All others are when the step that first
 * binds it ends, and if several use the same shaders, one thread makes them. With more of them to come, later leaves them
 * queued until vkr_compile_queued(). NULL without memory */
vkr_pipeline_t *vkr_create_pipeline(vk_render_manager_t *m, const vkr_pipeline_desc_t *desc, u32 types, VkSampleCountFlagBits samples,
	bool later, const char *tag);
void vkr_compile_queued(vk_render_manager_t *m);
/* NULL is fine. */
void vkr_delete_pipeline(vkr_pipeline_t *p);
/* Those with more than one sample */
void vkr_drop_multisampled(vkr_pipeline_t *p);
u32 vkr_pipeline_types(const vkr_pipeline_t *p);
/* Whether some are being made. Running the steps now could wait for one. */
bool vkr_compiling(vk_render_manager_t *m);
void vkr_wait_for_pipelines(vk_render_manager_t *m);

/* ---- What is recorded ---- */

typedef enum vkr_command_type
{
	VKR_CMD_REMOVED,
	VKR_CMD_BIND_PIPELINE,
	VKR_CMD_STENCIL,
	VKR_CMD_BLEND_COLOR,
	VKR_CMD_VIEWPORT,
	VKR_CMD_SCISSOR,
	VKR_CMD_CLEAR,
	VKR_CMD_DRAW,
	VKR_CMD_DRAW_INDEXED,
	VKR_COMMANDS
} vkr_command_type_t;

/* Only as much of one is stored as it has: see size. */
typedef struct vkr_command
{
	u16 type;
	u16 size;                           /* to the next one */
	union
	{
		struct
		{
			vkr_pipeline_t *pipeline;
			vkr_layout_t *layout;
		} bind;
		struct
		{
			u8 write_mask;
			u8 compare_mask;
			u8 reference;
		} stencil;
		u32 blend_color;
		VkViewport viewport;
		VkRect2D scissor;
		struct
		{
			u32 color;
			float depth;
			int stencil;
			VkImageAspectFlags aspects;
		} clear;
		struct
		{
			u32 set;
			u32 uniform_count;
			u32 uniforms[2];            /* offsets */
			VkBuffer vertices;
			u32 vertex_offset;
			u32 count;
			VkBuffer indices;           /* u16. Only indexed draws have this and the next one. */
			u32 index_offset;
		} draw;
	} u;
} vkr_command_t;

typedef enum vkr_step_type
{
	VKR_STEP_RENDER,
	VKR_STEP_SKIP,                      /* merged with another */
	VKR_STEP_COPY,
	VKR_STEP_BLIT,
	VKR_STEP_READBACK,
	VKR_STEP_READBACK_IMAGE,
	VKR_STEP_CALLBACK
} vkr_step_type_t;

typedef struct vkr_transition
{
	vkr_framebuffer_t *fb;
	VkImageAspectFlags aspect;          /* color or depth, to be read by shaders */
} vkr_transition_t;

/* A buffer that the GPU writes to, and this reads */
typedef struct vkr_readback
{
	struct vkr_readback *next;
	/* What it is of */
	const vkr_framebuffer_t *fb;
	VkRect2D rect;
	VkImageAspectFlags aspect;
	VkBuffer buffer;
	vk_heap_alloc_t alloc;
	VkDeviceSize size;
	/* The frame that asked for it first. It has nothing until that comes round again. */
	u64 created;
} vkr_readback_t;

/* One that nothing has waited for yet */
typedef struct vkr_read
{
	vkr_readback_t to;
	u64 id;                             /* of the frame it was asked for in */
	int frame;
	u32 syncs;
	bool used;
	bool given_up;
} vkr_read_t;

typedef struct vkr_callback
{
	/* On the render thread, both */
	void (*record)(void *context, VkCommandBuffer cmd, vkr_frame_t *frame);
	void (*dispose)(void *context);     /* may be NULL */
	void *context;
} vkr_callback_t;

typedef struct vkr_step
{
	vkr_step_type_t type;
	const char *tag;
	/* Of vkr_command_t, for VKR_STEP_RENDER */
	u8 *commands;
	size_t used;
	size_t capacity;
	size_t last;                        /* where the last one starts */
	u32 count;
	/* These are of array/rbuf.h. */
	vkr_transition_t *transitions;      /* that come first */
	vkr_framebuffer_t **reads;          /* what it needs of earlier steps */
	union
	{
		struct
		{
			vkr_framebuffer_t *fb;      /* NULL for the backbuffer */
			vkr_load_store_t ops;
			u32 clear_color;
			float clear_depth;
			u8 clear_stencil;
			u32 draws;
			u32 reads;                  /* downloads and textures from it, later */
			VkImageLayout color_layout; /* to leave them in */
			VkImageLayout depth_layout;
			/* Known when it ends */
			VkRect2D area;
			int pass_type;
		} render;
		struct
		{
			vkr_framebuffer_t *src;
			vkr_framebuffer_t *dst;
			VkRect2D from;
			VkRect2D to;                /* A copy only has the offset. */
			VkImageAspectFlags aspects;
			VkFilter filter;
		} copy;
		struct
		{
			vkr_framebuffer_t *src;
			VkImage image;              /* in place of src, for VKR_STEP_READBACK_IMAGE */
			VkRect2D rect;
			VkImageAspectFlags aspects;
			vkr_readback_t *to;
		} readback;
		vkr_callback_t callback;
	} u;
} vkr_step_t;

typedef enum vkr_task_type
{
	VKR_TASK_SUBMIT,
	VKR_TASK_PRESENT,
	VKR_TASK_SYNC,
	VKR_TASK_EXIT
} vkr_task_type_t;

typedef struct vkr_task
{
	mpsc_stack_node_t node;             /* first */
	vkr_task_type_t type;
	int frame;
	vkr_step_t **steps;                 /* of array/rbuf.h */
} vkr_task_t;

/* ---- The manager ---- */

struct vkr_frame
{
	retro_atomic_int_t busy;            /* until the render thread has submitted it. Its fence is then in flight. */
	VkFence fence;
	VkSemaphore acquired;
	/* The recording thread writes the first, and the render thread, which submits them all, the others. */
	VkCommandPool init_pool;
	VkCommandPool main_pool;
	VkCommandBuffer init_cmd;
	VkCommandBuffer main_cmd;
	VkCommandBuffer present_cmd;
	bool has_init;
	bool has_main;
	bool has_present;
	bool has_image;                     /* to present */
	bool skip_present;
	u32 image;
	u64 id;
	vkr_readback_t *readbacks;
	/* What the next submission waits for and signals. All of array/rbuf.h */
	VkSemaphore *waits;
	VkPipelineStageFlags *wait_stages;
	uint64_t *wait_values;
	VkSemaphore *signals;
	uint64_t *signal_values;
	bool timeline;                      /* Some have values. */
};

/* The next submission waits for a decoded picture, and signals when it is done with it. */
void vkr_frame_add_video(vkr_frame_t *frame, const video_hw_frame_t *video);

enum
{
	VKR_HACK_MGS2_ACID = 1,
	VKR_HACK_SONIC = 2,
	VKR_HACK_MERGE = 4
};

/* What the thread that runs the steps needs. Zeros to begin with */
typedef struct vkr_runner
{
	u32 hacks;
	vk_barriers_t barriers;
	VkFramebuffer backbuffer;
	vkr_step_t **sorted;                /* These are of array/rbuf.h, and only kept for the memory. */
	vkr_framebuffer_t **touched;
	u8 *again;
	/* What binding pipelines costs it */
	u32 waits;
	u32 made_at_bind;                   /* for a type of pass that merging steps led to */
} vkr_runner_t;

struct vk_render_manager
{
	VulkanContext *vulkan;
	bool threaded;
	sthread_t *thread;

	/* The recording thread's. Arrays are of array/rbuf.h. */
	vkr_step_t **steps;
	vkr_step_t *current;                /* The last one if it renders, and drawing may go on */
	vkr_step_t **free_steps;
	vkr_task_t *free_tasks;
	u32 uses;                           /* of the pipelines so far */
	vkr_layout_t *layout;
	int width;
	int height;
	int left, top, right, bottom;       /* what is drawn to */
	vkr_pipeline_t **bound;             /* in this step */
	vkr_variant_t **queued;
	vk_barriers_t barriers;             /* for the end of the init commands */
	vkr_readback_t sync_readback;
	vkr_read_t reads[DRAW_READS_MAX];
	u32 syncs;                          /* how often it waited for all there was */
	bool recording;                     /* of a frame that isn't submitted */
	InvalidationCallback invalidated;
	void *invalidated_user;
	vkr_command_t lost;                 /* where a command goes without memory for it, or a step */
	vkr_descriptor_t lost_descriptors[VK_MAX_BINDINGS];
	bool inside_frame;
	int new_frames;                     /* in flight, from the next start on. 0: as it is */
	int frame_count;                    /* of frames[], that are made */
	u64 ids;

	retro_atomic_int_t syncing;
	retro_atomic_int_t compiling;       /* pipelines */
	mpsc_stack_t tasks;
	mpsc_stack_t spent;                 /* back from the render thread */
	mpsc_stack_node_t *waiting;         /* tasks, the oldest first. The render thread's */
	retro_atomic_ptr_t layouts;
	retro_atomic_int_t layouts_read;
	retro_atomic_ptr_t passes[VKR_LOAD_STORES * VKR_PASS_TYPES];

	vkr_runner_t runner;
	vkr_frame_t frames[VULKAN_FRAMES];
	VkFence sync_fence;
	/* The backbuffers */
	struct
	{
		VkImageView view;
		VkSemaphore rendered;
		VkFramebuffer handle;
	} images[VULKAN_IMAGES];
	u32 image_count;
	VkImage depth;
	vk_heap_alloc_t depth_alloc;
	VkImageView depth_view;
};

/* All of it is for the thread that records, but for what says otherwise. */

/* From zeros */
bool vkr_init(vk_render_manager_t *m, VulkanContext *vulkan, bool threaded);
void vkr_free(vk_render_manager_t *m);

/* From the presentation of the context, which has to be there */
bool vkr_create_backbuffers(vk_render_manager_t *m);
void vkr_destroy_backbuffers(vk_render_manager_t *m);
/* How many frames are in flight from the next time the above is called on */
void vkr_set_frames(vk_render_manager_t *m, int frames);
/* Waits for all that is going on, so that what it uses can go at once. */
void vkr_stop_thread(vk_render_manager_t *m);
void vkr_start_thread(vk_render_manager_t *m);

/* Makes sure that the GPU has caught up enough that this frame's memory can be written again. */
void vkr_begin_frame(vk_render_manager_t *m);
void vkr_finish(vk_render_manager_t *m);
void vkr_present(vk_render_manager_t *m);

/* For uploads, before anything of the frame is drawn. VK_NULL_HANDLE if it fails */
VkCommandBuffer vkr_init_cmd(vk_render_manager_t *m);
/* Ends the current step, so that its pipelines are asked for. Then this is vkr_compiling(). */
bool vkr_pipelines_pending(vk_render_manager_t *m);

/* This starts a new step with a render pass, unless it can be part of the one before, which is pretty common.
 *
 * After a copy or the other functions that start steps, you need to call this before making any new render state changes
 * or draw calls. Viewport and scissor, stencil parameters and blend color need to be reset after it, and will thus not
 * safely carry over from the previous one. */
void vkr_bind_target(vk_render_manager_t *m, vkr_framebuffer_t *fb, const RenderPassInfo *pass, const char *tag);
/* For a descriptor. aspect is color or depth. layer is -1 for all of them, as an array. */
VkImageView vkr_framebuffer_texture(vk_render_manager_t *m, vkr_framebuffer_t *fb, VkImageAspectFlags aspect, int layer);
void vkr_copy_framebuffer(vk_render_manager_t *m, vkr_framebuffer_t *src, const VkRect2D *from, vkr_framebuffer_t *dst, int x, int y,
	VkImageAspectFlags aspects, const char *tag);
void vkr_blit_framebuffer(vk_render_manager_t *m, vkr_framebuffer_t *src, const VkRect2D *from, vkr_framebuffer_t *dst, const VkRect2D *to,
	VkImageAspectFlags aspects, VkFilter filter, const char *tag);
/* False if there are no pixels yet, or it failed */
bool vkr_read_framebuffer(vk_render_manager_t *m, vkr_framebuffer_t *src, VkImageAspectFlags aspects, const VkRect2D *rect, DataFormat format,
	u8 *pixels, int stride, DrawReadback mode, const char *tag);
/* Color, without a wait. 0 if it can't */
int vkr_start_read(vk_render_manager_t *m, vkr_framebuffer_t *src, const VkRect2D *rect, const char *tag);
bool vkr_read_done(vk_render_manager_t *m, int read);
/* pixels may be NULL. interrupted is set if that ended the step. */
bool vkr_finish_read(vk_render_manager_t *m, int read, DataFormat format, u8 *pixels, int stride, bool *interrupted);
/* All of a texture that shaders can read, with a wait */
void vkr_read_texture(vk_render_manager_t *m, const VulkanTexture *t, DataFormat format, u8 *pixels, int stride, const char *tag);
void vkr_add_callback(vk_render_manager_t *m, const vkr_callback_t *callback, const char *tag);

/* The rest is for a step that renders. */

/* False if it isn't one. Then the draw can only be left out. */
bool vkr_bind_pipeline(vk_render_manager_t *m, vkr_pipeline_t *p);
void vkr_set_viewport(vk_render_manager_t *m, const VkViewport *viewport);
/* It is clipped. */
void vkr_set_scissor(vk_render_manager_t *m, int x, int y, int width, int height);
void vkr_set_stencil(vk_render_manager_t *m, u8 write_mask, u8 compare_mask, u8 reference);
void vkr_set_blend_color(vk_render_manager_t *m, u32 color);
/* All layers, and the whole of it */
void vkr_clear(vk_render_manager_t *m, u32 color, float depth, int stencil, VkImageAspectFlags aspects);
/* Contents that don't matter at the start or the end of the pass */
void vkr_drop_loads(vk_render_manager_t *m, VkImageAspectFlags aspects);
void vkr_drop_stores(vk_render_manager_t *m, VkImageAspectFlags aspects);
/* As many as the layout of the pipeline that is bound has, to be filled in. *set is what the draws need. */
vkr_descriptor_t *vkr_push_descriptors(vk_render_manager_t *m, u32 *set);
/* uniforms: an offset for each dynamic one, at most 2. indices may be VK_NULL_HANDLE. */
void vkr_draw(vk_render_manager_t *m, u32 set, int uniform_count, const u32 *uniforms, VkBuffer vertices, u32 vertex_offset,
	VkBuffer indices, u32 index_offset, u32 count);

/* ---- Between its files ---- */

/* VulkanQueueRunner.c, all on the render thread: each step of a task, and submitting what came of it */
typedef enum vkr_submit
{
	VKR_SUBMIT_PENDING,
	VKR_SUBMIT_SYNC,                    /* and waits for it */
	VKR_SUBMIT_FRAME
} vkr_submit_t;

void vkr_run_steps(vk_render_manager_t *m, vkr_step_t **steps, vkr_frame_t *frame, int index);
void vkr_submit(vk_render_manager_t *m, vkr_frame_t *frame, vkr_submit_t how);
/* Room for a command of that type with that much in u. Any thread that has the step. NULL without memory */
vkr_command_t *vkr_step_command(vkr_step_t *step, vkr_command_type_t type, size_t size);

/* VulkanPipeline.c: asks for one that fits that pass, and, on the render thread, gets it */
void vkr_want_pipeline(vkr_pipeline_t *p, const vkr_load_store_t *ops, int type, VkSampleCountFlagBits samples);
VkPipeline vkr_pipeline_handle(vkr_pipeline_t *p, VkRenderPass pass, int type, VkSampleCountFlagBits samples);
/* The render thread, and, before the frame is recorded again, the other one */
void vkr_write_descriptors(vk_render_manager_t *m, int frame);
void vkr_reset_descriptors(vk_render_manager_t *m, int frame);
