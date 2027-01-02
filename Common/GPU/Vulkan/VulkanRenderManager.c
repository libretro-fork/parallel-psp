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

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include <array/rbuf.h>
#include <retro_miscellaneous.h>

#include "Common/GPU/Vulkan/VulkanRenderManager.h"

#include "Common/LogC.h"
#include "Common/LogOnce.h"
#include "Common/Thread/Parking.h"
#include "Common/Thread/ThreadUtil.h"

#define DEPTH_STENCIL (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)

/* ---- Steps and tasks, which are used again ---- */

static void free_step(vkr_step_t *step)
{
	free(step->commands);
	RBUF_FREE(step->transitions);
	RBUF_FREE(step->reads);
	free(step);
}

static void spare_step(vk_render_manager_t *m, vkr_step_t *step)
{
	if (RBUF_TRYFIT(m->free_steps, RBUF_LEN(m->free_steps) + 1))
		RBUF_PUSH(m->free_steps, step);
	else
		free_step(step);
}

/* One whose run has finished */
static void spare_task(vk_render_manager_t *m, vkr_task_t *task)
{
	size_t i;

	for (i = 0; i < RBUF_LEN(task->steps); i++)
		spare_step(m, task->steps[i]);
	RBUF_CLEAR(task->steps);
	task->node.next = (mpsc_stack_node_t *)m->free_tasks;
	m->free_tasks = task;
}

static void reclaim(vk_render_manager_t *m)
{
	mpsc_stack_node_t *node = mpsc_stack_drain(&m->spent);

	while (node)
	{
		mpsc_stack_node_t *next = node->next;

		spare_task(m, (vkr_task_t *)node);
		node = next;
	}
}

/* At the end of those that are recorded. NULL without memory */
static vkr_step_t *new_step(vk_render_manager_t *m, vkr_step_type_t type, const char *tag)
{
	vkr_step_t *step;

	if (!RBUF_TRYFIT(m->steps, RBUF_LEN(m->steps) + 1))
		return NULL;
	if (!RBUF_LEN(m->free_steps))
		reclaim(m);
	if (RBUF_LEN(m->free_steps))
		step = RBUF_POP(m->free_steps);
	else
		step = (vkr_step_t *)calloc(1, sizeof(*step));
	if (!step)
		return NULL;
	step->type = type;
	step->tag = tag;
	step->used = 0;
	step->last = 0;
	step->count = 0;
	RBUF_CLEAR(step->transitions);
	RBUF_CLEAR(step->reads);
	memset(&step->u, 0, sizeof(step->u));
	RBUF_PUSH(m->steps, step);
	return step;
}

static vkr_step_t *last_step(const vk_render_manager_t *m)
{
	const size_t count = RBUF_LEN(m->steps);

	return count ? m->steps[count - 1] : NULL;
}

/* To draw, it takes all steps that were recorded. */
static vkr_task_t *new_task(vk_render_manager_t *m, vkr_task_type_t type)
{
	vkr_task_t *task;

	if (!m->free_tasks)
		reclaim(m);
	task = m->free_tasks;
	if (task)
		m->free_tasks = (vkr_task_t *)task->node.next;
	else
		task = (vkr_task_t *)calloc(1, sizeof(*task));
	if (!task)
		return NULL;
	task->type = type;
	task->frame = m->vulkan->frame;
	if (type == VKR_TASK_SUBMIT || type == VKR_TASK_SYNC)
	{
		vkr_step_t **empty = task->steps;

		task->steps = m->steps;
		m->steps = empty;
	}
	return task;
}

static void drop_steps(vk_render_manager_t *m)
{
	size_t i;

	for (i = 0; i < RBUF_LEN(m->steps); i++)
	{
		if (m->steps[i]->type == VKR_STEP_CALLBACK && m->steps[i]->u.callback.dispose)
			m->steps[i]->u.callback.dispose(m->steps[i]->u.callback.context);
		spare_step(m, m->steps[i]);
	}
	RBUF_CLEAR(m->steps);
}

/* ---- The render thread ---- */

static void run_task(vk_render_manager_t *m, vkr_task_t *task)
{
	vkr_frame_t *f = &m->frames[task->frame];
	vulkan_presentation_t *p = m->vulkan->presentation;

	if (task->type == VKR_TASK_PRESENT)
	{
		if (f->has_image && !f->skip_present)
		{
			const VkResult result = p->ops->present(p, m->vulkan, f->image, m->images[f->image].rendered);

			/* A few of the former are normal. The images are made anew when the presentation asks for that. */
			if (result != VK_SUCCESS && result != VK_ERROR_OUT_OF_DATE_KHR && result != VK_SUBOPTIMAL_KHR)
				WARN_LOG_ONCE(vkrpresent, LOG_G3D, "Presenting failed: %s", VulkanResultToString(result));
			f->has_image = false;
		}
		f->skip_present = false;
		if (p && p->ops->end)
			p->ops->end(p);
		return;
	}

	vkr_submit(m, f, VKR_SUBMIT_PENDING);
	if (!f->has_main)
	{
		VkCommandBufferBeginInfo info;

		/* Resets the one for presenting too, as it is in the same pool, and always comes later. */
		vkResetCommandPool(m->vulkan->device, f->main_pool, 0);
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		vkBeginCommandBuffer(f->main_cmd, &info);
		f->has_main = true;
	}
	vkr_write_descriptors(m, task->frame);
	vkr_run_steps(m, task->steps, f, task->frame);
	if (task->type == VKR_TASK_SYNC)
	{
		/* The GPU is idle after this, and the frame goes on with its command buffers empty. */
		vkr_submit(m, f, VKR_SUBMIT_SYNC);
		retro_atomic_store_release_int(&m->syncing, 0);
		parking_notify(&m->syncing);
		return;
	}
	/* A frame that never drew to the backbuffer never acquired an image, so there's nothing to wait for or present. Headless
	 * has such frames, and so does shutdown. */
	if (!f->has_image)
		f->skip_present = true;
	vkr_submit(m, f, VKR_SUBMIT_FRAME);
}

static bool has_tasks(void *arg)
{
	return !mpsc_stack_empty(&((vk_render_manager_t *)arg)->tasks);
}

static vkr_task_t *next_task(vk_render_manager_t *m)
{
	vkr_task_t *task;

	while (!m->waiting)
	{
		m->waiting = mpsc_stack_reverse(mpsc_stack_drain(&m->tasks));
		if (!m->waiting)
			parking_wait(&m->tasks, has_tasks, m);
	}
	task = (vkr_task_t *)m->waiting;
	m->waiting = m->waiting->next;
	return task;
}

static void render_thread(void *arg)
{
	vk_render_manager_t *m = (vk_render_manager_t *)arg;
	bool running = true;

	SetCurrentThreadName("VulkanRenderMan");
	while (running)
	{
		vkr_task_t *task = next_task(m);

		if (task->type == VKR_TASK_EXIT)
			running = false;
		else
			run_task(m, task);
		/* The last access: the other thread uses it again from here on. */
		mpsc_stack_push(&m->spent, &task->node);
	}
	/* Before anything is torn down */
	vkDeviceWaitIdle(m->vulkan->device);
}

/* NULL is fine. */
static void do_task(vk_render_manager_t *m, vkr_task_t *task)
{
	if (!task)
		return;
	if (m->thread)
	{
		mpsc_stack_push(&m->tasks, &task->node);
		parking_notify(&m->tasks);
	}
	else
	{
		run_task(m, task);
		spare_task(m, task);
	}
}

/* ---- Starting and stopping ---- */

static VkCommandBuffer alloc_cmd(VkDevice device, VkCommandPool pool)
{
	VkCommandBufferAllocateInfo info;
	VkCommandBuffer cmd;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	info.commandPool = pool;
	info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	info.commandBufferCount = 1;
	if (!pool || vkAllocateCommandBuffers(device, &info, &cmd) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return cmd;
}

static VkCommandPool create_pool(VulkanContext *vulkan)
{
	VkCommandPoolCreateInfo info;
	VkCommandPool pool;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
	info.queueFamilyIndex = vulkan->queue_family;
	if (vkCreateCommandPool(vulkan->device, &info, NULL, &pool) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return pool;
}

static VkFence create_fence(VkDevice device, bool signalled)
{
	VkFenceCreateInfo info;
	VkFence fence;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	info.flags = signalled ? VK_FENCE_CREATE_SIGNALED_BIT : 0;
	if (vkCreateFence(device, &info, NULL, &fence) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return fence;
}

static VkSemaphore create_semaphore(VkDevice device)
{
	VkSemaphoreCreateInfo info;
	VkSemaphore semaphore;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	if (vkCreateSemaphore(device, &info, NULL, &semaphore) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return semaphore;
}

bool vkr_init(vk_render_manager_t *m, VulkanContext *vulkan, bool threaded)
{
	VkDevice device = vulkan->device;
	int i;

	m->vulkan = vulkan;
	m->threaded = threaded;
	retro_atomic_int_init(&m->syncing, 0);
	retro_atomic_int_init(&m->compiling, 0);
	retro_atomic_int_init(&m->layouts_read, 0);
	retro_atomic_ptr_init(&m->layouts, NULL);
	mpsc_stack_init(&m->tasks);
	mpsc_stack_init(&m->spent);
	for (i = 0; i < (int)ARRAY_SIZE(m->passes); i++)
		retro_atomic_ptr_init(&m->passes[i], NULL);
	m->sync_fence = create_fence(device, false);
	m->frame_count = vulkan->frames;
	for (i = 0; i < m->frame_count; i++)
	{
		vkr_frame_t *f = &m->frames[i];

		retro_atomic_int_init(&f->busy, 0);
		/* So that the first wait for it is over at once */
		f->fence = create_fence(device, true);
		f->acquired = create_semaphore(device);
		f->init_pool = create_pool(vulkan);
		f->main_pool = create_pool(vulkan);
		f->init_cmd = alloc_cmd(device, f->init_pool);
		f->main_cmd = alloc_cmd(device, f->main_pool);
		f->present_cmd = alloc_cmd(device, f->main_pool);
		if (!f->fence || !f->acquired || !f->init_cmd || !f->main_cmd || !f->present_cmd)
			return false;
	}
	return m->sync_fence != VK_NULL_HANDLE;
}

static void free_readback(VulkanContext *vulkan, vkr_readback_t *r)
{
	if (r->buffer)
		vk_heap_destroy_buffer(&vulkan->heap, r->buffer, &r->alloc);
}

static void free_frame(vk_render_manager_t *m, vkr_frame_t *f)
{
	VkDevice device = m->vulkan->device;
	vkr_readback_t *r = f->readbacks;

	while (r)
	{
		vkr_readback_t *next = r->next;

		free_readback(m->vulkan, r);
		free(r);
		r = next;
	}
	vkDestroyCommandPool(device, f->init_pool, NULL);
	vkDestroyCommandPool(device, f->main_pool, NULL);
	vkDestroyFence(device, f->fence, NULL);
	vkDestroySemaphore(device, f->acquired, NULL);
	RBUF_FREE(f->waits);
	RBUF_FREE(f->wait_stages);
	RBUF_FREE(f->wait_values);
	RBUF_FREE(f->signals);
	RBUF_FREE(f->signal_values);
}

void vkr_free(vk_render_manager_t *m)
{
	VulkanContext *vulkan = m->vulkan;
	size_t i;

	vkr_stop_thread(m);
	vulkan_wait_idle(vulkan);
	drop_steps(m);
	reclaim(m);
	while (RBUF_LEN(m->free_steps))
		free_step(RBUF_POP(m->free_steps));
	while (m->free_tasks)
	{
		vkr_task_t *task = m->free_tasks;

		m->free_tasks = (vkr_task_t *)task->node.next;
		RBUF_FREE(task->steps);
		free(task);
	}
	/* Some of it needs this. */
	vulkan_delete_now(vulkan);

	for (i = 0; i < ARRAY_SIZE(m->passes); i++)
	{
		/* Starts with the handle */
		void *pass = retro_atomic_exchange_ptr(&m->passes[i], NULL);

		if (pass)
			vkDestroyRenderPass(vulkan->device, *(VkRenderPass *)pass, NULL);
		free(pass);
	}
	for (i = 0; i < ARRAY_SIZE(m->frames); i++)
		free_frame(m, &m->frames[i]);
	free_readback(vulkan, &m->sync_readback);
	for (i = 0; i < ARRAY_SIZE(m->reads); i++)
		free_readback(vulkan, &m->reads[i].to);
	vkDestroyFence(vulkan->device, m->sync_fence, NULL);
	vk_barriers_free(&m->barriers);
	vk_barriers_free(&m->runner.barriers);
	RBUF_FREE(m->runner.sorted);
	RBUF_FREE(m->runner.touched);
	RBUF_FREE(m->runner.again);
	RBUF_FREE(m->steps);
	RBUF_FREE(m->free_steps);
	RBUF_FREE(m->bound);
	RBUF_FREE(m->queued);
}

void vkr_start_thread(vk_render_manager_t *m)
{
	if (m->threaded && !m->thread)
	{
		INFO_LOG(LOG_G3D, "Starting Vulkan submission thread");
		m->thread = sthread_create(render_thread, m);
	}
}

static void end_step(vk_render_manager_t *m);

void vkr_stop_thread(vk_render_manager_t *m)
{
	if (m->current && m->current->u.render.fb)
		end_step(m);
	if (m->thread)
	{
		vkr_task_t *task = new_task(m, VKR_TASK_EXIT);

		if (task)
		{
			do_task(m, task);
			sthread_join(m->thread);
			m->thread = NULL;
		}
		INFO_LOG(LOG_G3D, "Vulkan: %u pipeline binds waited for one that was being made so far; %u were made at the bind",
			(unsigned)m->runner.waits, (unsigned)m->runner.made_at_bind);
	}
	vkr_wait_for_pipelines(m);
}

/* ---- Backbuffers ---- */

static bool create_depth(vk_render_manager_t *m)
{
	VulkanContext *vulkan = m->vulkan;
	const VkPipelineStageFlags stages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	VkImageMemoryBarrier *barrier;
	VkImageViewCreateInfo view;
	VkImageCreateInfo info;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = vulkan->depth_format;
	info.extent.width = vulkan->presentation->extent.width;
	info.extent.height = vulkan->presentation->extent.height;
	info.extent.depth = 1;
	info.mipLevels = 1;
	info.arrayLayers = 1;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
	if (vk_heap_create_image(&vulkan->heap, &info, VK_HEAP_DEVICE, &m->depth, &m->depth_alloc) != VK_SUCCESS)
	{
		m->depth = VK_NULL_HANDLE;
		return false;
	}
	barrier = vk_barriers_add(&m->barriers, m->depth, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, 0,
		VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, stages, stages);
	if (!barrier)
		return false;
	barrier->subresourceRange.aspectMask = DEPTH_STENCIL;

	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = m->depth;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = vulkan->depth_format;
	view.subresourceRange.aspectMask = DEPTH_STENCIL;
	view.subresourceRange.levelCount = 1;
	view.subresourceRange.layerCount = 1;
	return vkCreateImageView(vulkan->device, &view, NULL, &m->depth_view) == VK_SUCCESS;
}

static bool create_target(vk_render_manager_t *m, u32 index)
{
	VulkanContext *vulkan;
	const vulkan_presentation_t *p;
	VkImageViewCreateInfo view;
	VkFramebufferCreateInfo info;
	VkImageView views[2];
	static const vkr_load_store_t ops = { DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, false, true, true };
	vulkan = m->vulkan;
	p = vulkan->presentation;

	m->images[index].rendered = create_semaphore(vulkan->device);
	/* The image stays as it is: it is illegal to transition those that aren't acquired, thanks Hans-Kristian. See #11417. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = p->images[index];
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = p->format;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1;
	view.subresourceRange.layerCount = 1;
	if (vkCreateImageView(vulkan->device, &view, NULL, &m->images[index].view) != VK_SUCCESS)
		return false;

	views[0] = m->images[index].view;
	views[1] = m->depth_view;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	info.renderPass = vkr_render_pass(m, &ops, VKR_PASS_BACKBUFFER, VK_SAMPLE_COUNT_1_BIT);
	info.attachmentCount = 2;
	info.pAttachments = views;
	info.width = p->extent.width;
	info.height = p->extent.height;
	info.layers = 1;
	return info.renderPass && vkCreateFramebuffer(vulkan->device, &info, NULL, &m->images[index].handle) == VK_SUCCESS;
}

bool vkr_create_backbuffers(vk_render_manager_t *m)
{
	VulkanContext *vulkan = m->vulkan;
	u32 i;

	if (!vulkan->presentation)
	{
		ERROR_LOG(LOG_G3D, "No presentation - can't create backbuffers");
		return false;
	}
	if (!create_depth(m))
		return false;
	for (i = 0; i < vulkan->presentation->count; i++)
	{
		/* So that the other function finds it */
		m->image_count = i + 1;
		if (!create_target(m, i))
		{
			ERROR_LOG(LOG_G3D, "Can't create backbuffer %u", (unsigned)i);
			return false;
		}
	}
	if (m->new_frames)
	{
		INFO_LOG(LOG_G3D, "Vulkan: %d frames in flight", m->new_frames);
		vulkan_set_frames(vulkan, m->new_frames);
		m->new_frames = 0;
	}
	vkr_start_thread(m);
	return true;
}

void vkr_destroy_backbuffers(vk_render_manager_t *m)
{
	VulkanContext *vulkan = m->vulkan;
	u32 i;

	vkr_stop_thread(m);
	vulkan_wait_idle(vulkan);
	for (i = 0; i < m->image_count; i++)
	{
		vkDestroyFramebuffer(vulkan->device, m->images[i].handle, NULL);
		vkDestroyImageView(vulkan->device, m->images[i].view, NULL);
		vkDestroySemaphore(vulkan->device, m->images[i].rendered, NULL);
	}
	memset(m->images, 0, sizeof(m->images));
	m->image_count = 0;
	/* Made anew before a frame ran, its first transition is still pending. */
	vk_barriers_forget(&m->barriers, m->depth);
	vkDestroyImageView(vulkan->device, m->depth_view, NULL);
	if (m->depth)
		vk_heap_destroy_image(&vulkan->heap, m->depth, &m->depth_alloc);
	m->depth = VK_NULL_HANDLE;
	m->depth_view = VK_NULL_HANDLE;
	INFO_LOG(LOG_G3D, "Backbuffers destroyed");
}

void vkr_set_frames(vk_render_manager_t *m, int frames)
{
	m->new_frames = frames < 1 || frames > m->frame_count ? m->frame_count : frames;
}

static bool refresh_backbuffers(vk_render_manager_t *m)
{
	vulkan_presentation_t *p = m->vulkan->presentation;

	if (!p || !p->ops->stale || !p->ops->stale(p))
		return true;
	vkr_destroy_backbuffers(m);
	if (!p->ops->recreate(p, m->vulkan))
		return false;
	if (vkr_create_backbuffers(m))
		return true;
	/* Without images, a later frame tries all of this again. */
	vkr_destroy_backbuffers(m);
	p->ops->destroy(p, m->vulkan);
	return false;
}

/* ---- Frames ---- */

void vkr_begin_frame(vk_render_manager_t *m)
{
	VulkanContext *vulkan = m->vulkan;
	vkr_frame_t *f = &m->frames[vulkan->frame];

	/* The submission of the last time has to have happened, or this may not wait for its fence. */
	parking_wait_for_zero(&f->busy);
	/* This must be the very first Vulkan call in a new frame. */
	vkWaitForFences(vulkan->device, 1, &f->fence, VK_TRUE, ~(uint64_t)0);
	if (!refresh_backbuffers(m))
	{
		ERROR_LOG(LOG_G3D, "Failed to recreate Vulkan presentation backbuffers");
		return;
	}
	retro_atomic_store_relaxed_int(&f->busy, 1);
	vkResetFences(vulkan->device, 1, &f->fence);
	vkr_reset_descriptors(m, vulkan->frame);
	f->id = m->ids++;
	m->recording = true;
	m->inside_frame = true;
	vulkan_begin_frame(vulkan);
}

VkCommandBuffer vkr_init_cmd(vk_render_manager_t *m)
{
	vkr_frame_t *f = &m->frames[m->vulkan->frame];

	if (!f->has_init)
	{
		VkCommandBufferBeginInfo info;

		vkResetCommandPool(m->vulkan->device, f->init_pool, 0);
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		if (vkBeginCommandBuffer(f->init_cmd, &info) != VK_SUCCESS)
			return VK_NULL_HANDLE;
		f->has_init = true;
	}
	return f->init_cmd;
}

static void flush_barriers(vk_render_manager_t *m)
{
	if (RBUF_LEN(m->barriers.images))
		vk_barriers_flush(&m->barriers, vkr_init_cmd(m));
}

static void remove_if_any(vkr_step_t *step, size_t at)
{
	if (at != ~(size_t)0)
		((vkr_command_t *)(step->commands + at))->type = VKR_CMD_REMOVED;
}

/* Removes state that is set again before it is used, likely where clears removed draws. */
static void clean_commands(vkr_step_t *step)
{
	size_t last[VKR_COMMANDS];
	size_t at;
	int i;

	memset(last, -1, sizeof(last));
	for (at = 0; at < step->used;)
	{
		const vkr_command_t *c = (const vkr_command_t *)(step->commands + at);
		const size_t next = at + c->size;

		switch (c->type)
		{
		case VKR_CMD_REMOVED:
		case VKR_CMD_CLEAR:
			break;
		case VKR_CMD_VIEWPORT:
		case VKR_CMD_SCISSOR:
		case VKR_CMD_BLEND_COLOR:
		case VKR_CMD_STENCIL:
			remove_if_any(step, last[c->type]);
			last[((const vkr_command_t *)(step->commands + at))->type] = at;
			break;
		default:
			/* This needs what comes before it. */
			memset(last, -1, sizeof(last));
			break;
		}
		at = next;
	}
	for (i = 0; i < VKR_COMMANDS; i++)
		remove_if_any(step, last[i]);
}

void vkr_finish(vk_render_manager_t *m)
{
	size_t i;

	end_step(m);
	for (i = 0; i < RBUF_LEN(m->steps); i++)
		if (m->steps[i]->type == VKR_STEP_RENDER)
			clean_commands(m->steps[i]);
	flush_barriers(m);
	m->recording = false;
	do_task(m, new_task(m, VKR_TASK_SUBMIT));
}

void vkr_present(vk_render_manager_t *m)
{
	vulkan_presentation_t *p = m->vulkan->presentation;

	if (p && p->ops->begin)
		p->ops->begin(p);
	do_task(m, new_task(m, VKR_TASK_PRESENT));
	vulkan_end_frame(m->vulkan);
	m->inside_frame = false;
}

/* Bad for performance, but sometimes necessary for synchronous CPU readbacks */
static void sync_now(vk_render_manager_t *m)
{
	vkr_task_t *task;

	if (m->invalidated)
		m->invalidated(m->invalidated_user, INVALIDATE_COMMAND_BUFFER_STATE);
	flush_barriers(m);
	task = new_task(m, VKR_TASK_SYNC);
	if (!task)
		return;
	retro_atomic_store_relaxed_int(&m->syncing, 1);
	do_task(m, task);
	parking_wait_for_zero(&m->syncing);
	m->syncs++;
}

/* ---- Steps ---- */

static void reset_area(vk_render_manager_t *m)
{
	m->left = 65535;
	m->top = 65535;
	m->right = -65535;
	m->bottom = -65535;
}

static void whole_area(vk_render_manager_t *m)
{
	m->left = 0;
	m->top = 0;
	m->right = m->width;
	m->bottom = m->height;
}

static void end_step(vk_render_manager_t *m)
{
	vkr_step_t *step = m->current;
	VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
	VkRect2D *area;
	int type = VKR_PASS_BACKBUFFER;
	size_t i;

	if (!step)
		return;
	if (step->u.render.fb)
	{
		const vkr_framebuffer_t *fb = step->u.render.fb;

		type = VKR_PASS_DEFAULT;
		/* Often, this avoids loading and storing depth and stencil. */
		if (m->uses & VKR_USES_DEPTH_STENCIL)
		{
			if (fb->depth.image)
				type |= VKR_PASS_DEPTH;
			else
				WARN_LOG(LOG_G3D, "Trying to render with depth to a framebuffer without: %s", fb->tag);
		}
		/* Note that there is no rendering to just one layer of several. */
		if (fb->layers > 1)
			type |= VKR_PASS_MULTIVIEW;
		if (fb->samples != VK_SAMPLE_COUNT_1_BIT)
			type |= VKR_PASS_MULTISAMPLE;
		samples = fb->samples;
	}
	step->u.render.pass_type = type;
	for (i = 0; i < RBUF_LEN(m->bound); i++)
		vkr_want_pipeline(m->bound[i], &step->u.render.ops, type, samples);
	RBUF_CLEAR(m->bound);
	vkr_compile_queued(m);

	area = &step->u.render.area;
	/* For very small targets, it is probably not worth it. */
	if (m->right < 0 || m->width <= 32 || m->height <= 32)
		whole_area(m);
	area->offset.x = m->left;
	area->offset.y = m->top;
	area->extent.width = m->right - m->left;
	area->extent.height = m->bottom - m->top;
	reset_area(m);
	m->current = NULL;
	m->uses = 0;
}

bool vkr_pipelines_pending(vk_render_manager_t *m)
{
	end_step(m);
	return vkr_compiling(m);
}

static void record_clear(vk_render_manager_t *m, u32 color, float depth, int stencil, VkImageAspectFlags aspects)
{
	vkr_command_t *c = vkr_step_command(m->current, VKR_CMD_CLEAR, sizeof(c->u.clear));

	if (!c)
		return;
	c->u.clear.color = color;
	c->u.clear.depth = depth;
	c->u.clear.stencil = stencil;
	c->u.clear.aspects = aspects;
}

/* Goes on with one that had ended. */
static void resume_step(vk_render_manager_t *m, vkr_step_t *step)
{
	const VkRect2D *area = &step->u.render.area;

	m->current = step;
	m->left = area->offset.x;
	m->top = area->offset.y;
	m->right = area->offset.x + area->extent.width;
	m->bottom = area->offset.y + area->extent.height;
	if (VKR_PASS_HAS_DEPTH(step->u.render.pass_type))
		m->uses |= VKR_USES_DEPTH_STENCIL;
}

void vkr_bind_target(vk_render_manager_t *m, vkr_framebuffer_t *fb, const RenderPassInfo *pass, const char *tag)
{
	vkr_step_t *step = last_step(m);
	DrawLoad depth = pass->depth;
	DrawLoad stencil = pass->stencil;
	VkImageAspectFlags late = 0;

	/* What is rendered to already, where a clear isn't the first that happens there. Else, it is best left to the other
	 * thread to merge the two. */
	if (step && step->type == VKR_STEP_RENDER && step->u.render.fb == fb)
	{
		VkImageAspectFlags clear = 0;

		if (pass->color == DRAW_LOAD_CLEAR)
			clear |= VK_IMAGE_ASPECT_COLOR_BIT;
		if (depth == DRAW_LOAD_CLEAR)
			clear |= VK_IMAGE_ASPECT_DEPTH_BIT;
		if (stencil == DRAW_LOAD_CLEAR)
			clear |= VK_IMAGE_ASPECT_STENCIL_BIT;
		if (clear & DEPTH_STENCIL)
			m->uses |= VKR_USES_DEPTH_STENCIL;
		if (!clear || step->used)
		{
			if (!m->current)
				resume_step(m, step);
			if (clear)
			{
				record_clear(m, pass->clearColor, pass->clearDepth, pass->clearStencil, clear);
				whole_area(m);
			}
			return;
		}
	}

	if (m->current)
	{
		const vkr_load_store_t *ops = &m->current->u.render.ops;

		/* One without anything in it, which usually happens after uploading pixels */
		if (!m->current->used && ops->color != DRAW_LOAD_CLEAR && ops->depth != DRAW_LOAD_CLEAR && ops->stencil != DRAW_LOAD_CLEAR)
		{
			spare_step(m, RBUF_POP(m->steps));
			m->current = NULL;
		}
		end_step(m);
	}

	/* Older Mali drivers have issues if depth and stencil aren't loaded alike. One that has to be cleared then is later.
	 * TODO: Determine which versions and do this only where necessary. */
	if (depth != stencil && m->vulkan->props.vendorID == VULKAN_VENDOR_ARM)
	{
		if (stencil == DRAW_LOAD_DONT_CARE)
			stencil = depth;
		else if (depth == DRAW_LOAD_DONT_CARE)
			depth = stencil;
		else if (stencil == DRAW_LOAD_CLEAR)
		{
			depth = stencil;
			late = VK_IMAGE_ASPECT_STENCIL_BIT;
		}
		else
		{
			stencil = depth;
			late = VK_IMAGE_ASPECT_DEPTH_BIT;
		}
	}

	step = new_step(m, VKR_STEP_RENDER, tag);
	if (!step)
		return;
	step->u.render.fb = fb;
	step->u.render.ops.color = (u8)pass->color;
	step->u.render.ops.depth = (u8)depth;
	step->u.render.ops.stencil = (u8)stencil;
	step->u.render.clear_color = pass->clearColor;
	step->u.render.clear_depth = pass->clearDepth;
	step->u.render.clear_stencil = pass->clearStencil;
	step->u.render.color_layout = fb ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	step->u.render.depth_layout = fb ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	/* What is kept is read. */
	if (fb && (pass->color == DRAW_LOAD_KEEP || depth == DRAW_LOAD_KEEP || stencil == DRAW_LOAD_KEEP))
		RBUF_PUSH(step->reads, fb);

	m->current = step;
	m->width = fb ? fb->width : (int)vulkan_backbuffer_width(m->vulkan);
	m->height = fb ? fb->height : (int)vulkan_backbuffer_height(m->vulkan);
	reset_area(m);
	if (pass->color == DRAW_LOAD_CLEAR || depth == DRAW_LOAD_CLEAR || stencil == DRAW_LOAD_CLEAR)
		whole_area(m);
	if (late)
		record_clear(m, pass->clearColor, pass->clearDepth, pass->clearStencil, late);
	if (m->invalidated)
		m->invalidated(m->invalidated_user, INVALIDATE_RENDER_PASS_STATE);
}

/* The last one that renders to it, or NULL */
static vkr_step_t *last_render(const vk_render_manager_t *m, const vkr_framebuffer_t *fb)
{
	size_t i;

	for (i = RBUF_LEN(m->steps); i > 0; i--)
	{
		vkr_step_t *step = m->steps[i - 1];

		if (step->type == VKR_STEP_RENDER && step->u.render.fb == fb)
			return step;
	}
	return NULL;
}

/* If nothing else did, they are left in that layout, so that the next use needs no barrier of its own. */
static void leave_in(vkr_step_t *step, VkImageAspectFlags aspects, VkImageLayout layout)
{
	if ((aspects & VK_IMAGE_ASPECT_COLOR_BIT) && step->u.render.color_layout == VK_IMAGE_LAYOUT_UNDEFINED)
		step->u.render.color_layout = layout;
	if ((aspects & DEPTH_STENCIL) && step->u.render.depth_layout == VK_IMAGE_LAYOUT_UNDEFINED)
		step->u.render.depth_layout = layout;
}

static void add_read(vkr_step_t *step, vkr_framebuffer_t *fb)
{
	size_t i;

	for (i = 0; i < RBUF_LEN(step->reads); i++)
		if (step->reads[i] == fb)
			return;
	RBUF_PUSH(step->reads, fb);
}

VkImageView vkr_framebuffer_texture(vk_render_manager_t *m, vkr_framebuffer_t *fb, VkImageAspectFlags aspect, int layer)
{
	const vkr_image_t *image = aspect == VK_IMAGE_ASPECT_COLOR_BIT ? &fb->color : &fb->depth;
	vkr_step_t *from = last_render(m, fb);

	if (from)
	{
		leave_in(from, aspect, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		from->u.render.reads++;
	}
	if (m->current)
	{
		vkr_transition_t t;
		size_t i;

		add_read(m->current, fb);
		for (i = 0; i < RBUF_LEN(m->current->transitions); i++)
			if (m->current->transitions[i].fb == fb && m->current->transitions[i].aspect == aspect)
				break;
		if (i == RBUF_LEN(m->current->transitions))
		{
			t.fb = fb;
			t.aspect = aspect;
			RBUF_PUSH(m->current->transitions, t);
		}
	}
	return layer < 0 ? image->array : image->of_layer[layer];
}

void vkr_copy_framebuffer(vk_render_manager_t *m, vkr_framebuffer_t *src, const VkRect2D *from, vkr_framebuffer_t *dst, int x, int y,
	VkImageAspectFlags aspects, const char *tag)
{
	vkr_step_t *step = last_render(m, src);

	if (step)
	{
		leave_in(step, aspects, src == dst ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		step->u.render.reads++;
	}
	step = src != dst ? last_render(m, dst) : NULL;
	if (step)
		leave_in(step, aspects, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

	end_step(m);
	step = new_step(m, VKR_STEP_COPY, tag);
	if (!step)
		return;
	step->u.copy.src = src;
	step->u.copy.dst = dst;
	step->u.copy.from = *from;
	step->u.copy.to.offset.x = x;
	step->u.copy.to.offset.y = y;
	step->u.copy.aspects = aspects;
	add_read(step, src);
	if (x || y || from->offset.x || from->offset.y || (int)from->extent.width != dst->width || (int)from->extent.height != dst->height)
		add_read(step, dst);
}

void vkr_blit_framebuffer(vk_render_manager_t *m, vkr_framebuffer_t *src, const VkRect2D *from, vkr_framebuffer_t *dst, const VkRect2D *to,
	VkImageAspectFlags aspects, VkFilter filter, const char *tag)
{
	/* TODO: Unlike for copies, this doesn't set the layouts. */
	vkr_step_t *step = last_render(m, src);

	if (step)
		step->u.render.reads++;
	if ((aspects & DEPTH_STENCIL) && (!src->depth.image || !dst->depth.image))
		return;

	end_step(m);
	step = new_step(m, VKR_STEP_BLIT, tag);
	if (!step)
		return;
	step->u.copy.src = src;
	step->u.copy.dst = dst;
	step->u.copy.from = *from;
	step->u.copy.to = *to;
	step->u.copy.aspects = aspects;
	step->u.copy.filter = filter;
	add_read(step, src);
	if (to->offset.x || to->offset.y || (int)to->extent.width != dst->width || (int)to->extent.height != dst->height)
		add_read(step, dst);
}

void vkr_add_callback(vk_render_manager_t *m, const vkr_callback_t *callback, const char *tag)
{
	vkr_step_t *step;

	end_step(m);
	step = new_step(m, VKR_STEP_CALLBACK, tag);
	if (step)
		step->u.callback = *callback;
	else if (callback->dispose)
		callback->dispose(callback->context);
}

/* ---- Reading back ---- */

/* Allocated here, so that the render thread never touches the memory of the device */
static bool readback_reserve(vk_render_manager_t *m, vkr_readback_t *r, VkDeviceSize size)
{
	VulkanContext *vulkan = m->vulkan;
	VkBufferCreateInfo info;

	if (r->buffer && size <= r->size)
		return true;
	vulkan_delete_buffer(vulkan, &r->buffer, &r->alloc);
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = size;
	info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	if (vk_heap_create_buffer(&vulkan->heap, &info, VK_HEAP_READBACK, &r->buffer, &r->alloc) != VK_SUCCESS)
	{
		r->buffer = VK_NULL_HANDLE;
		r->size = 0;
		return false;
	}
	r->size = size;
	return true;
}

/* Of this frame, which has what it asked for the last time */
static vkr_readback_t *find_readback(vk_render_manager_t *m, const vkr_framebuffer_t *fb, const VkRect2D *rect, VkImageAspectFlags aspect)
{
	vkr_frame_t *f = &m->frames[m->vulkan->frame];
	vkr_readback_t *r;

	for (r = f->readbacks; r; r = r->next)
		if (r->fb == fb && r->aspect == aspect && memcmp(&r->rect, rect, sizeof(*rect)) == 0)
			return r;
	r = (vkr_readback_t *)calloc(1, sizeof(*r));
	if (!r)
		return NULL;
	r->fb = fb;
	r->rect = *rect;
	r->aspect = aspect;
	r->created = f->id;
	r->next = f->readbacks;
	f->readbacks = r;
	return r;
}

static bool copy_pixels(vk_render_manager_t *m, const vkr_readback_t *r, u32 width, u32 height, DataFormat from, DataFormat to, int stride, u8 *pixels)
{
	const u8 *src = (const u8 *)r->alloc.mapped;
	const size_t size = DataFormatSizeInBytes(from);
	u32 y;

	if (!r->buffer || !src)
		return false;
	/* Nothing to do if it is coherent */
	vk_heap_invalidate(&m->vulkan->heap, &r->alloc, 0, (VkDeviceSize)width * height * size);
	/* TODO: Do these conversions in a compute shader on the GPU. */
	if (from == DATA_FORMAT_R8G8B8A8_UNORM)
		ConvertFromRGBA8888(pixels, src, stride, width, width, height, to);
	else if (from == DATA_FORMAT_B8G8R8A8_UNORM)
		ConvertFromBGRA8888(pixels, src, stride, width, width, height, to);
	else if (from == to)
		for (y = 0; y < height; y++)
			memcpy(pixels + y * stride * size, src + y * width * size, width * size);
	else if (to == DATA_FORMAT_D32F)
		ConvertToD32F(pixels, src, stride, width, width, height, from);
	else if (to == DATA_FORMAT_D16)
		ConvertToD16(pixels, src, stride, width, width, height, from);
	else
		ERROR_LOG(LOG_G3D, "Reading back: unknown format");
	return true;
}

static DataFormat readback_format(const vkr_framebuffer_t *fb, VkImageAspectFlags aspects)
{
	if (aspects & VK_IMAGE_ASPECT_COLOR_BIT)
		return DATA_FORMAT_R8G8B8A8_UNORM;
	if (aspects & VK_IMAGE_ASPECT_STENCIL_BIT)
		return DATA_FORMAT_S8;
	switch (fb->depth.format)
	{
	case VK_FORMAT_D24_UNORM_S8_UINT:
		return DATA_FORMAT_D24_S8;
	case VK_FORMAT_D32_SFLOAT_S8_UINT:
		return DATA_FORMAT_D32F;
	case VK_FORMAT_D16_UNORM_S8_UINT:
		return DATA_FORMAT_D16;
	default:
		return DATA_FORMAT_UNDEFINED;
	}
}

bool vkr_read_framebuffer(vk_render_manager_t *m, vkr_framebuffer_t *src, VkImageAspectFlags aspects, const VkRect2D *rect, DataFormat format,
	u8 *pixels, int stride, DrawReadback mode, const char *tag)
{
	const bool delayed = mode == DRAW_READBACK_OLD_DATA_OK;
	vkr_step_t *step = last_render(m, src);
	vkr_readback_t *r;

	if (step)
		step->u.render.reads++;
	end_step(m);
	r = delayed ? find_readback(m, src, rect, aspects) : &m->sync_readback;
	if (!r || !readback_reserve(m, r, sizeof(u32) * (VkDeviceSize)rect->extent.width * rect->extent.height))
		return false;
	step = new_step(m, VKR_STEP_READBACK, tag);
	if (!step)
		return false;
	step->u.readback.src = src;
	step->u.readback.rect = *rect;
	step->u.readback.aspects = aspects;
	step->u.readback.to = r;
	add_read(step, src);
	if (!delayed)
		sync_now(m);
	else if (r->created == m->frames[m->vulkan->frame].id)
		return false;
	return copy_pixels(m, r, rect->extent.width, rect->extent.height, readback_format(src, aspects), format, stride, pixels);
}

/* Whether the GPU has written it */
static bool is_written(vk_render_manager_t *m, const vkr_read_t *r)
{
	vkr_frame_t *f = &m->frames[r->frame];

	/* A frame that began anew had waited for the last one in its place. */
	if (r->syncs != m->syncs || f->id != r->id)
		return true;
	return !retro_atomic_load_acquire_int(&f->busy) && vkGetFenceStatus(m->vulkan->device, f->fence) == VK_SUCCESS;
}

static vkr_read_t *unused_read(vk_render_manager_t *m, VkDeviceSize size)
{
	vkr_read_t *best = NULL;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(m->reads); i++)
	{
		vkr_read_t *r = &m->reads[i];

		if (r->used && r->given_up && is_written(m, r))
			r->used = false;
		if (r->used)
			continue;
		if (r->to.size >= size)
			return r;
		if (!best)
			best = r;
	}
	return best;
}

int vkr_start_read(vk_render_manager_t *m, vkr_framebuffer_t *src, const VkRect2D *rect, const char *tag)
{
	/* At least all of a screen, so that few are made again for a bigger one */
	const VkDeviceSize size = MAX(sizeof(u32) * (VkDeviceSize)rect->extent.width * rect->extent.height, 512 * 272 * 4);
	vkr_step_t *step;
	vkr_read_t *r;

	if (!m->recording)
		return 0;
	r = unused_read(m, size);
	if (!r || !readback_reserve(m, &r->to, size))
		return 0;
	step = last_render(m, src);
	if (step)
		step->u.render.reads++;
	end_step(m);
	step = new_step(m, VKR_STEP_READBACK, tag);
	if (!step)
		return 0;
	step->u.readback.src = src;
	step->u.readback.rect = *rect;
	step->u.readback.aspects = VK_IMAGE_ASPECT_COLOR_BIT;
	step->u.readback.to = &r->to;
	add_read(step, src);
	r->to.rect = *rect;
	r->frame = m->vulkan->frame;
	r->id = m->frames[r->frame].id;
	r->syncs = m->syncs;
	r->used = true;
	r->given_up = false;
	return (int)(r - m->reads) + 1;
}

bool vkr_read_done(vk_render_manager_t *m, int read)
{
	return is_written(m, &m->reads[read - 1]);
}

bool vkr_finish_read(vk_render_manager_t *m, int read, DataFormat format, u8 *pixels, int stride, bool *interrupted)
{
	vkr_read_t *r = &m->reads[read - 1];
	vkr_frame_t *f = &m->frames[r->frame];

	if (!pixels)
	{
		r->given_up = true;
		return true;
	}
	if (!is_written(m, r))
	{
		if (m->recording && r->frame == m->vulkan->frame)
		{
			*interrupted = true;
			end_step(m);
			sync_now(m);
		}
		else
		{
			parking_wait_for_zero(&f->busy);
			vkWaitForFences(m->vulkan->device, 1, &f->fence, VK_TRUE, ~(uint64_t)0);
		}
	}
	r->used = false;
	return copy_pixels(m, &r->to, r->to.rect.extent.width, r->to.rect.extent.height, DATA_FORMAT_R8G8B8A8_UNORM, format, stride, pixels);
}

void vkr_read_texture(vk_render_manager_t *m, const VulkanTexture *t, DataFormat format, u8 *pixels, int stride, const char *tag)
{
	vkr_readback_t *r = &m->sync_readback;
	vkr_step_t *step;

	end_step(m);
	if (!readback_reserve(m, r, sizeof(u32) * (VkDeviceSize)t->width * t->height))
		return;
	step = new_step(m, VKR_STEP_READBACK_IMAGE, tag);
	if (!step)
		return;
	step->u.readback.image = t->image;
	step->u.readback.rect.extent.width = t->width;
	step->u.readback.rect.extent.height = t->height;
	step->u.readback.aspects = VK_IMAGE_ASPECT_COLOR_BIT;
	step->u.readback.to = r;
	sync_now(m);
	copy_pixels(m, r, t->width, t->height, format, format, stride, pixels);
}

/* ---- Commands ---- */

static vkr_command_t *record(vk_render_manager_t *m, vkr_command_type_t type, size_t size)
{
	vkr_command_t *c = m->current ? vkr_step_command(m->current, type, size) : NULL;

	return c ? c : &m->lost;
}

bool vkr_bind_pipeline(vk_render_manager_t *m, vkr_pipeline_t *p)
{
	vkr_command_t *c;

	if (!m->current)
	{
		const vkr_step_t *step = last_step(m);

		ERROR_LOG_ONCE(baddraw, LOG_G3D, "Can't draw: not in a render step, but after %s", step && step->tag ? step->tag : "nothing");
		return false;
	}
	c = record(m, VKR_CMD_BIND_PIPELINE, sizeof(c->u.bind));
	c->u.bind.pipeline = p;
	c->u.bind.layout = p->desc.layout;
	RBUF_PUSH(m->bound, p);
	m->uses |= p->desc.uses;
	m->layout = p->desc.layout;
	return true;
}

void vkr_set_viewport(vk_render_manager_t *m, const VkViewport *viewport)
{
	vkr_command_t *c = record(m, VKR_CMD_VIEWPORT, sizeof(c->u.viewport));
	VkViewport *v = &c->u.viewport;

	*v = *viewport;
	/* Values outside this range need VK_EXT_depth_range_unrestricted. Sometimes state mapping produces 65536/65535, which is
	 * slightly outside. TODO: This should be fixed at the source. */
	v->minDepth = MIN(MAX(v->minDepth, 0.0f), 1.0f);
	v->maxDepth = MIN(MAX(v->maxDepth, 0.0f), 1.0f);
}

void vkr_set_scissor(vk_render_manager_t *m, int x, int y, int width, int height)
{
	vkr_command_t *c;

	if (x < 0)
	{
		width += x;
		x = 0;
	}
	if (y < 0)
	{
		height += y;
		y = 0;
	}
	width = MIN(width, m->width - x);
	height = MIN(height, m->height - y);
	/* TODO: If that leaves nothing, draws should be left out. */
	if (width < 0 || height < 0 || x >= m->width || y >= m->height)
	{
		x = 0;
		y = 0;
		width = 1;
		height = 1;
	}
	m->left = MIN(m->left, x);
	m->top = MIN(m->top, y);
	m->right = MAX(m->right, x + width);
	m->bottom = MAX(m->bottom, y + height);

	c = record(m, VKR_CMD_SCISSOR, sizeof(c->u.scissor));
	c->u.scissor.offset.x = x;
	c->u.scissor.offset.y = y;
	c->u.scissor.extent.width = width;
	c->u.scissor.extent.height = height;
}

void vkr_set_stencil(vk_render_manager_t *m, u8 write_mask, u8 compare_mask, u8 reference)
{
	vkr_command_t *c = record(m, VKR_CMD_STENCIL, sizeof(c->u.stencil));

	c->u.stencil.write_mask = write_mask;
	c->u.stencil.compare_mask = compare_mask;
	c->u.stencil.reference = reference;
}

void vkr_set_blend_color(vk_render_manager_t *m, u32 color)
{
	vkr_command_t *c = record(m, VKR_CMD_BLEND_COLOR, sizeof(c->u.blend_color));

	c->u.blend_color = color;
}

static void remove_draws(vkr_step_t *step)
{
	size_t at;

	for (at = 0; at < step->used; at += ((vkr_command_t *)(step->commands + at))->size)
	{
		vkr_command_t *c = (vkr_command_t *)(step->commands + at);

		if (c->type == VKR_CMD_DRAW || c->type == VKR_CMD_DRAW_INDEXED)
			c->type = VKR_CMD_REMOVED;
	}
}

void vkr_clear(vk_render_manager_t *m, u32 color, float depth, int stencil, VkImageAspectFlags aspects)
{
	vkr_step_t *step = m->current;

	if (!aspects || !step)
		return;
	/* As part of the pass, if nothing was drawn or nothing of that stays */
	if (!step->u.render.draws || aspects == (VK_IMAGE_ASPECT_COLOR_BIT | DEPTH_STENCIL))
	{
		vkr_load_store_t *ops = &step->u.render.ops;

		step->u.render.clear_color = color;
		step->u.render.clear_depth = depth;
		step->u.render.clear_stencil = (u8)stencil;
		ops->color = (aspects & VK_IMAGE_ASPECT_COLOR_BIT) ? DRAW_LOAD_CLEAR : DRAW_LOAD_KEEP;
		ops->depth = (aspects & VK_IMAGE_ASPECT_DEPTH_BIT) ? DRAW_LOAD_CLEAR : DRAW_LOAD_KEEP;
		ops->stencil = (aspects & VK_IMAGE_ASPECT_STENCIL_BIT) ? DRAW_LOAD_CLEAR : DRAW_LOAD_KEEP;
		if (aspects & DEPTH_STENCIL)
		{
			if (!step->u.render.fb || step->u.render.fb->depth.image)
				m->uses |= VKR_USES_DEPTH_STENCIL;
			else
				WARN_LOG(LOG_G3D, "Trying to clear depth/stencil of a framebuffer without: %s", step->u.render.fb->tag);
		}
		step->u.render.draws = 0;
		remove_draws(step);
	}
	else
		record_clear(m, color, depth, stencil, aspects);
	whole_area(m);
}

void vkr_drop_loads(vk_render_manager_t *m, VkImageAspectFlags aspects)
{
	if (!m->current)
		return;
	if (aspects & VK_IMAGE_ASPECT_COLOR_BIT)
		m->current->u.render.ops.color = DRAW_LOAD_DONT_CARE;
	if (aspects & VK_IMAGE_ASPECT_DEPTH_BIT)
		m->current->u.render.ops.depth = DRAW_LOAD_DONT_CARE;
	if (aspects & VK_IMAGE_ASPECT_STENCIL_BIT)
		m->current->u.render.ops.stencil = DRAW_LOAD_DONT_CARE;
}

void vkr_drop_stores(vk_render_manager_t *m, VkImageAspectFlags aspects)
{
	if (!m->current)
		return;
	if (aspects & VK_IMAGE_ASPECT_COLOR_BIT)
		m->current->u.render.ops.drop_color = true;
	if (aspects & VK_IMAGE_ASPECT_DEPTH_BIT)
		m->current->u.render.ops.drop_depth = true;
	if (aspects & VK_IMAGE_ASPECT_STENCIL_BIT)
		m->current->u.render.ops.drop_stencil = true;
}

vkr_descriptor_t *vkr_push_descriptors(vk_render_manager_t *m, u32 *set)
{
	vkr_layout_t *l = m->layout;
	const int frame = m->vulkan->frame;
	const size_t count = RBUF_LEN(l->frames[frame].sets);
	const size_t at = count * l->count;
	const size_t end = at + l->count;

	if (!RBUF_TRYFIT(l->frames[frame].sets, count + 1) || !RBUF_TRYFIT(l->frames[frame].descriptors, end))
	{
		*set = ~(u32)0;
		return m->lost_descriptors;
	}
	RBUF_RESIZE(l->frames[frame].sets, count + 1);
	RBUF_RESIZE(l->frames[frame].descriptors, end);
	l->frames[frame].sets[count] = VK_NULL_HANDLE;
	*set = (u32)count;
	return &l->frames[frame].descriptors[at];
}

void vkr_draw(vk_render_manager_t *m, u32 set, int uniform_count, const u32 *uniforms, VkBuffer vertices, u32 vertex_offset,
	VkBuffer indices, u32 index_offset, u32 count)
{
	vkr_command_t *c;
	int i;

	if (set == ~(u32)0 || !m->current)
		return;
	if (indices)
	{
		c = record(m, VKR_CMD_DRAW_INDEXED, sizeof(c->u.draw));
		c->u.draw.indices = indices;
		c->u.draw.index_offset = index_offset;
	}
	else
		c = record(m, VKR_CMD_DRAW, offsetof(vkr_command_t, u.draw.indices) - offsetof(vkr_command_t, u));
	c->u.draw.set = set;
	c->u.draw.uniform_count = uniform_count;
	for (i = 0; i < uniform_count; i++)
		c->u.draw.uniforms[i] = uniforms[i];
	c->u.draw.vertices = vertices;
	c->u.draw.vertex_offset = vertex_offset;
	c->u.draw.count = count;
	m->current->u.render.draws++;
}
