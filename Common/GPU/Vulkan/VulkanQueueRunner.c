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

#include "Common/Data/Convert/SmallDataConvert.h"
#include "Common/LogC.h"
#include "Common/Thread/Parking.h"

#define DEPTH_STENCIL (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)

/* ---- Commands of a step ---- */

static bool step_reserve(vkr_step_t *step, size_t more)
{
	size_t capacity = step->capacity ? step->capacity : 1024;
	u8 *commands;

	if (step->used + more <= step->capacity)
		return true;
	while (capacity < step->used + more)
		capacity *= 2;
	commands = (u8 *)realloc(step->commands, capacity);
	if (!commands)
		return false;
	step->commands = commands;
	step->capacity = capacity;
	return true;
}

vkr_command_t *vkr_step_command(vkr_step_t *step, vkr_command_type_t type, size_t size)
{
	vkr_command_t *c;

	size = (offsetof(vkr_command_t, u) + size + 7) & ~(size_t)7;
	if (!step_reserve(step, size))
		return NULL;
	c = (vkr_command_t *)(step->commands + step->used);
	c->type = (u16)type;
	c->size = (u16)size;
	step->last = step->used;
	step->used += size;
	step->count++;
	return c;
}

static vkr_command_t *first_command(const vkr_step_t *step)
{
	return (vkr_command_t *)step->commands;
}

static const vkr_command_t *end_command(const vkr_step_t *step)
{
	return (const vkr_command_t *)(step->commands + step->used);
}

/* A copy of that command at the end */
static void append(vkr_step_t *step, const vkr_command_t *c)
{
	if (!step_reserve(step, c->size))
		return;
	memcpy(step->commands + step->used, c, c->size);
	step->last = step->used;
	step->used += c->size;
	step->count++;
}

static void append_all(vkr_step_t *step, const vkr_step_t *from)
{
	if (!from->used || !step_reserve(step, from->used))
		return;
	memcpy(step->commands + step->used, from->commands, from->used);
	step->last = step->used + from->last;
	step->used += from->used;
	step->count += from->count;
}

static void append_draws(vkr_step_t *step, const vkr_step_t *from)
{
	const vkr_command_t *c;

	for (c = first_command(from); c < end_command(from); c = VKR_NEXT(c))
		if (c->type == VKR_CMD_DRAW || c->type == VKR_CMD_DRAW_INDEXED)
			append(step, c);
}

/* ---- Fewer render passes ---- */

static void merge_area(VkRect2D *to, const VkRect2D *from)
{
	const s32 left = MIN(to->offset.x, from->offset.x);
	const s32 top = MIN(to->offset.y, from->offset.y);
	const s32 right = MAX(to->offset.x + (s32)to->extent.width, from->offset.x + (s32)from->extent.width);
	const s32 bottom = MAX(to->offset.y + (s32)to->extent.height, from->offset.y + (s32)from->extent.height);

	to->offset.x = left;
	to->offset.y = top;
	to->extent.width = right - left;
	to->extent.height = bottom - top;
}

/* A framebuffer isn't the backbuffer, so neither or both types are of that. All that either needs, then */
static int merge_types(int a, int b)
{
	return a == VKR_PASS_BACKBUFFER ? a : a | b;
}

static bool is_render(const vkr_step_t *step)
{
	return step->type == VKR_STEP_RENDER;
}

static void drop_step(vkr_step_t *step)
{
	step->type = VKR_STEP_SKIP;
	step->used = 0;
	step->count = 0;
}

/* Pushes down empty passes that clear and store, and merges them with the first that loads the same framebuffer. */
static void merge_clears(vkr_step_t **steps, size_t count)
{
	size_t i;
	size_t j;

	for (j = 0; j + 1 < count; j++)
	{
		const vkr_step_t *clear = steps[j];

		if (!is_render(clear) || clear->u.render.draws || clear->u.render.reads || clear->u.render.ops.color != DRAW_LOAD_CLEAR || clear->u.render.ops.stencil != DRAW_LOAD_CLEAR || clear->u.render.ops.depth != DRAW_LOAD_CLEAR)
			continue;
		for (i = j + 1; i < count; i++)
		{
			vkr_step_t *step = steps[i];

			/* A game could copy from it before it's rendered to. However, this should be rare. */
			if (step->type == VKR_STEP_COPY && step->u.copy.src == clear->u.render.fb)
				break;
			if (!is_render(step) || step->u.render.fb != clear->u.render.fb)
				continue;
			if (step->u.render.ops.color != DRAW_LOAD_CLEAR)
			{
				step->u.render.ops.color = DRAW_LOAD_CLEAR;
				step->u.render.clear_color = clear->u.render.clear_color;
			}
			if (step->u.render.ops.depth != DRAW_LOAD_CLEAR)
			{
				step->u.render.ops.depth = DRAW_LOAD_CLEAR;
				step->u.render.clear_depth = clear->u.render.clear_depth;
			}
			if (step->u.render.ops.stencil != DRAW_LOAD_CLEAR)
			{
				step->u.render.ops.stencil = DRAW_LOAD_CLEAR;
				step->u.render.clear_stencil = clear->u.render.clear_stencil;
			}
			merge_area(&step->u.render.area, &clear->u.render.area);
			step->u.render.pass_type = merge_types(step->u.render.pass_type, clear->u.render.pass_type);
			steps[j]->type = VKR_STEP_SKIP;
			break;
		}
	}
}

typedef bool (*step_test_t)(const vkr_step_t *step, const void *arg);

/* Those that are it come first, the others after them, both in the order they had. Returns how many */
static size_t sort_steps(vkr_runner_t *r, vkr_step_t **steps, size_t count, step_test_t test, const void *arg)
{
	size_t first = 0;
	size_t others = 0;
	size_t i;

	if (!RBUF_TRYFIT(r->sorted, count))
		return 0;
	for (i = 0; i < count; i++)
		if (test(steps[i], arg))
			steps[first++] = steps[i];
		else
			r->sorted[others++] = steps[i];
	memcpy(steps + first, r->sorted, others * sizeof(*steps));
	return first;
}

static bool is_copy(const vkr_step_t *step, const void *arg)
{
	(void)arg;
	return step->type == VKR_STEP_COPY;
}

static bool renders_to(const vkr_step_t *step, const void *arg)
{
	return step->u.render.fb == (const vkr_framebuffer_t *)arg;
}

/* Turns a sequence of copy, render(1), copy, render(1), copy, render(1) to copy, copy, copy, render(n). */
static void mgs_copies(vkr_runner_t *r, vkr_step_t **steps, size_t count)
{
	size_t i;
	size_t j;
	size_t end;
	vkr_step_t *to;

	for (i = 0; i + 3 < count; i++)
	{
		if (steps[i]->type != VKR_STEP_COPY || !is_render(steps[i + 1]) || steps[i + 2]->type != VKR_STEP_COPY || steps[i + 1]->u.render.draws != 1 || steps[i]->u.copy.dst != steps[i + 2]->u.copy.dst)
			continue;
		/* Looks promising! Where does it end? */
		for (end = i; end < count; end++)
		{
			const vkr_step_t *step = steps[end];

			if (is_render(step))
			{
				/* Nor indexed draws. Really, this should check descriptor sets too. */
				if (step->u.render.draws > 1 || (step->count && ((const vkr_command_t *)(step->commands + step->last))->type == VKR_CMD_DRAW_INDEXED))
					break;
			}
			else if (step->type == VKR_STEP_COPY ? step->u.copy.dst != steps[i]->u.copy.dst : step->type != VKR_STEP_SKIP)
				break;
		}
		if (end == count)
			continue;
		to = NULL;
		for (j = i + sort_steps(r, steps + i, end - i, is_copy, NULL); j < end; j++)
		{
			if (!is_render(steps[j]))
				continue;
			if (!to)
			{
				to = steps[j];
				continue;
			}
			append_all(to, steps[j]);
			merge_area(&to->u.render.area, &steps[j]->u.render.area);
			drop_step(steps[j]);
		}
		return;
	}
}

static bool one_draw(const vkr_step_t *step, u8 load)
{
	return is_render(step) && step->u.render.draws == 1 && step->u.render.ops.color == load;
}

/* A post processing effect using depals, that's just brutal in some parts of the game: one draw each to two framebuffers in
 * turn. All the first ones, and all the others, become one. */
static void mgs_depal(vkr_step_t **steps, size_t count)
{
	size_t i;
	size_t j;

	for (i = 0; i + 3 < count; i++)
	{
		s32 left = 10000;
		s32 top = 10000;
		s32 right = 0;
		s32 bottom = 0;
		size_t last = 0;
		bool found = false;
		const vkr_framebuffer_t *fb[2];
		vkr_command_t *c;

		if (!one_draw(steps[i], DRAW_LOAD_DONT_CARE) || !one_draw(steps[i + 1], DRAW_LOAD_KEEP) || !one_draw(steps[i + 2], DRAW_LOAD_DONT_CARE))
			continue;
		fb[0] = steps[i]->u.render.fb;
		fb[1] = steps[i + 1]->u.render.fb;
		for (j = i; j + 3 < count; j++)
		{
			const size_t odd = (j - i) & 1;

			if (!one_draw(steps[j], odd ? DRAW_LOAD_KEEP : DRAW_LOAD_DONT_CARE) || steps[j]->count > 5 || steps[j]->u.render.fb != fb[odd])
				break;
			last = j;
			found = true;
		}
		if (!found)
			continue;
		/* Avoids some problems (oil slick crash): some additional commands get added there that confuse this. NOTE: This is
		 * not really a solution! See #20306. */
		if (last > 479)
			last = 479;

		for (j = i + 2; j <= last + 1; j += 2)
		{
			append_draws(steps[i], steps[j]);
			for (c = first_command(steps[j]); c < end_command(steps[j]); c = VKR_NEXT(c))
			{
				if (c->type == VKR_CMD_SCISSOR)
				{
					const VkRect2D *rect = &c->u.scissor;

					left = MIN(left, rect->offset.x);
					top = MIN(top, rect->offset.y);
					right = MAX(right, rect->offset.x + (s32)rect->extent.width);
					bottom = MAX(bottom, rect->offset.y + (s32)rect->extent.height);
				}
			}
			merge_area(&steps[i]->u.render.area, &steps[j]->u.render.area);
			drop_step(steps[j]);
		}
		/* The first draw has the scissor for all of them. */
		left = MAX(0, left);
		top = MAX(0, top);
		for (c = first_command(steps[i]); right > left && bottom > top && c < end_command(steps[i]); c = VKR_NEXT(c))
		{
			if (c->type == VKR_CMD_SCISSOR)
			{
				c->u.scissor.offset.x = left;
				c->u.scissor.offset.y = top;
				c->u.scissor.extent.width = right - left;
				c->u.scissor.extent.height = bottom - top;
				break;
			}
		}

		for (j = i + 3; j <= last; j += 2)
		{
			append_draws(steps[i + 1], steps[j]);
			merge_area(&steps[i + 1]->u.render.area, &steps[j]->u.render.area);
			drop_step(steps[j]);
		}
		/* Only one of these per frame is expected. */
		return;
	}
}

/* Turns a sequence of render(3), render(1), render(6), render(1), render(6), render(1), render(3) to
 * render(1), render(1), render(1), render(6), render(6), render(6). */
static void sonic(vkr_runner_t *r, vkr_step_t **steps, size_t count)
{
	size_t i;
	size_t j;
	size_t end;
	size_t same;

	for (i = 0; i + 4 < count; i++)
	{
		const vkr_framebuffer_t *fb[2];

		if (!is_render(steps[i]) || !is_render(steps[i + 1]) || !is_render(steps[i + 2]) || !is_render(steps[i + 3]) || steps[i]->u.render.draws != 3 || steps[i + 1]->u.render.draws != 1 || steps[i + 2]->u.render.draws != 6 || steps[i + 3]->u.render.draws != 1 || steps[i]->u.render.fb != steps[i + 2]->u.render.fb || steps[i + 1]->u.render.fb != steps[i + 3]->u.render.fb)
			continue;
		fb[0] = steps[i]->u.render.fb;
		fb[1] = steps[i + 1]->u.render.fb;
		for (end = i; end < count; end++)
		{
			const size_t odd = (end - i) & 1;
			const u32 draws = steps[end]->u.render.draws;

			if (!is_render(steps[end]) || steps[end]->u.render.fb != fb[odd] || (odd ? draws != 1 : draws != 3 && draws != 6))
				break;
		}
		if (end == count)
			continue;
		same = sort_steps(r, steps + i, end - i, renders_to, fb[0]);
		if (!same)
			return;
		/* The render areas are all the same. */
		for (j = i + 1; j < end; j++)
		{
			if (j == i + same)
				continue;
			append_all(steps[j < i + same ? i : i + same], steps[j]);
			drop_step(steps[j]);
		}
		return;
	}
}

static bool is_in(vkr_framebuffer_t *const *list, const vkr_framebuffer_t *fb)
{
	size_t i;

	for (i = 0; i < RBUF_LEN(list); i++)
		if (list[i] == fb)
			return true;
	return false;
}

static bool any_in(vkr_framebuffer_t *const *list, vkr_framebuffer_t *const *other)
{
	size_t i;

	for (i = 0; i < RBUF_LEN(list); i++)
		if (is_in(other, list[i]))
			return true;
	return false;
}

static bool clears(const vkr_step_t *step)
{
	return step->u.render.ops.color == DRAW_LOAD_CLEAR || step->u.render.ops.depth == DRAW_LOAD_CLEAR || step->u.render.ops.stencil == DRAW_LOAD_CLEAR;
}

/* Takes all of the other in */
static void merge_render(vkr_step_t *to, vkr_step_t *from)
{
	size_t i;

	for (i = 0; i < RBUF_LEN(from->transitions); i++)
		RBUF_PUSH(to->transitions, from->transitions[i]);
	append_all(to, from);
	merge_area(&to->u.render.area, &from->u.render.area);
	to->u.render.draws += from->u.render.draws;
	to->u.render.reads += from->u.render.reads;
	to->u.render.pass_type = merge_types(to->u.render.pass_type, from->u.render.pass_type);
	RBUF_CLEAR(from->reads);
	drop_step(from);
}

/* Scans forward from a step, and merges what can be. */
static void merge_from(vkr_runner_t *r, vkr_step_t **steps, size_t count, size_t at)
{
	vkr_step_t *to = steps[at];
	vkr_framebuffer_t *fb = to->u.render.fb;
	size_t i;

	RBUF_CLEAR(r->touched);
	for (i = at + 1; i < count; i++)
	{
		vkr_step_t *step = steps[i];
		vkr_framebuffer_t *dst = NULL;

		/* If others read from this framebuffer as it is, that's it. Reading from itself means that it is kept, which is okay. */
		if (is_in(step->reads, fb) && (!is_render(step) || step->u.render.fb != fb))
			return;
		switch (step->type)
		{
		case VKR_STEP_RENDER:
			if (step->u.render.fb == fb)
			{
				/* See Unknown's example case in https://github.com/hrydgard/ppsspp/pull/12242 */
				if (clears(step) || any_in(step->reads, r->touched))
					return;
				merge_render(to, step);
				continue;
			}
			dst = step->u.render.fb;
			break;
		case VKR_STEP_COPY:
		case VKR_STEP_BLIT:
			dst = step->u.copy.dst;
			/* Without framebuffer "renaming", there is no merging past a clobbered one. */
			if (dst == fb)
				return;
			break;
		case VKR_STEP_READBACK:
		case VKR_STEP_READBACK_IMAGE:
		case VKR_STEP_SKIP:
			continue;
		case VKR_STEP_CALLBACK:
			return;
		}
		/* Later ones that depend on it can't be merged any more. */
		if (!is_in(r->touched, dst))
		{
			if (!RBUF_TRYFIT(r->touched, RBUF_LEN(r->touched) + 1))
				return;
			RBUF_PUSH(r->touched, dst);
		}
	}
}

/* For the framebuffers rendered to more than once. This can help God of War quite a bit, and on mobile it is pretty much a
 * guaranteed neutral or win in terms of GPU power. However, what depends on what really must be perfect! */
static void merge_renders(vkr_runner_t *r, vkr_step_t **steps, size_t count)
{
	size_t i;
	size_t j;

	if (!count || !RBUF_TRYFIT(r->again, count))
		return;
	memset(r->again, 0, count);
	/* A frame has few steps. */
	for (i = 0; i < count; i++)
	{
		if (!is_render(steps[i]) || r->again[i])
			continue;
		for (j = i + 1; j < count; j++)
		{
			if (is_render(steps[j]) && steps[j]->u.render.fb == steps[i]->u.render.fb)
			{
				r->again[i] = 1;
				r->again[j] = 1;
			}
		}
	}
	for (i = 0; i < count; i++)
		if (is_render(steps[i]) && r->again[i])
			merge_from(r, steps, count, i);
}

static void optimize(vkr_runner_t *r, vkr_step_t **steps, size_t count)
{
	size_t i;

	for (i = 0; i < count; i++)
	{
		vkr_step_t *step = steps[i];

		if (!is_render(step) || !step->u.render.fb)
			continue;
		if (step->u.render.color_layout == VK_IMAGE_LAYOUT_UNDEFINED)
			step->u.render.color_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		if (step->u.render.depth_layout == VK_IMAGE_LAYOUT_UNDEFINED)
			step->u.render.depth_layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	}
	/* What those do isn't known. */
	for (i = 0; i < count; i++)
		if (steps[i]->type == VKR_STEP_CALLBACK)
			return;

	merge_clears(steps, count);
	if (r->hacks & VKR_HACK_MGS2_ACID)
	{
		mgs_copies(r, steps, count);
		mgs_depal(steps, count);
	}
	if (r->hacks & VKR_HACK_SONIC)
		sonic(r, steps, count);
	if (r->hacks & VKR_HACK_MERGE)
		merge_renders(r, steps, count);
}

/* ---- Rendering ---- */

static void color_to(vkr_runner_t *r, vkr_image_t *i, VkImageLayout layout)
{
	vk_barriers_color(&r->barriers, i->image, &i->layout, layout, i->layers);
}

static void depth_to(vkr_runner_t *r, vkr_image_t *i, VkImageLayout layout)
{
	if (i->image)
		vk_barriers_depth_stencil(&r->barriers, i->image, &i->layout, layout, i->layers);
}

static VkFramebuffer framebuffer_handle(vkr_framebuffer_t *fb, VkRenderPass pass, int type)
{
	VkFramebufferCreateInfo info;
	VkImageView views[4];
	u32 count = 0;

	if (fb->handles[type])
		return fb->handles[type];
	views[count++] = fb->color.target;
	if (VKR_PASS_HAS_DEPTH(type))
		views[count++] = fb->depth.target;
	if (type & VKR_PASS_MULTISAMPLE)
	{
		views[count++] = fb->color_samples.target;
		if (VKR_PASS_HAS_DEPTH(type))
			views[count++] = fb->depth_samples.target;
	}
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	info.renderPass = pass;
	info.attachmentCount = count;
	info.pAttachments = views;
	info.width = fb->width;
	info.height = fb->height;
	info.layers = 1; /* so with multiview as well */
	if (vkCreateFramebuffer(fb->manager->vulkan->device, &info, NULL, &fb->handles[type]) != VK_SUCCESS)
	{
		ERROR_LOG(LOG_G3D, "Can't create a framebuffer (%s)", fb->tag);
		fb->handles[type] = VK_NULL_HANDLE;
	}
	return fb->handles[type];
}

/* Begins the pass, with all barriers that are pending before it */
static VkRenderPass begin_pass(vk_render_manager_t *m, const vkr_step_t *step, VkCommandBuffer cmd)
{
	vkr_runner_t *r;
	vkr_framebuffer_t *fb;
	int type;
	bool has_depth;
	VkClearValue clear[4];
	VkRenderPassBeginInfo info;
	u32 count;
	static const vkr_load_store_t backbuffer = { DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, false, true, true };
	r = &m->runner;
	fb = step->u.render.fb;
	type = step->u.render.pass_type;
	has_depth = VKR_PASS_HAS_DEPTH(type);
	count = 0;

	memset(clear, 0, sizeof(clear));
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	if (fb)
	{
		const vkr_load_store_t *ops = &step->u.render.ops;

		info.renderPass = vkr_render_pass(m, ops, type, fb->samples);
		info.framebuffer = info.renderPass ? framebuffer_handle(fb, info.renderPass, type) : VK_NULL_HANDLE;

		/* The Mali driver on S8 (Android O) and S9 mishandles passes that do just a clear and then no draw calls. Memory
		 * transaction elimination gets mis-flagged or something. To avoid this, the image goes to GENERAL and back, which is
		 * a workaround that ARM approved. See pull request #10723. */
		if (!step->u.render.draws && ops->color == DRAW_LOAD_CLEAR && m->vulkan->props.driverVersion == 0xaa9c4b29)
		{
			const VkAccessFlags access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

			VkImageMemoryBarrier *b = vk_barriers_add(&r->barriers, fb->color.image, fb->color.layout, VK_IMAGE_LAYOUT_GENERAL, access, access,
				VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

			if (b)
				b->subresourceRange.layerCount = fb->layers;
			fb->color.layout = VK_IMAGE_LAYOUT_GENERAL;
		}
		color_to(r, &fb->color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
		if (has_depth)
			depth_to(r, &fb->depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);

		/* What is resolved to comes first, and isn't cleared. */
		if (fb->samples != VK_SAMPLE_COUNT_1_BIT)
			count = has_depth ? 2 : 1;
		if (ops->color == DRAW_LOAD_CLEAR)
			Uint8x4ToFloat4(clear[count].color.float32, step->u.render.clear_color);
		count++;
		if (has_depth)
		{
			if (ops->depth == DRAW_LOAD_CLEAR || ops->stencil == DRAW_LOAD_CLEAR)
			{
				clear[count].depthStencil.depth = step->u.render.clear_depth;
				clear[count].depthStencil.stencil = step->u.render.clear_stencil;
			}
			count++;
		}
	}
	else
	{
		info.renderPass = vkr_render_pass(m, &backbuffer, type, VK_SAMPLE_COUNT_1_BIT);
		info.framebuffer = r->backbuffer;
		Uint8x4ToFloat4(clear[0].color.float32, step->u.render.clear_color);
		count = 2;
	}
	vk_barriers_flush(&r->barriers, cmd);
	if (!info.renderPass || !info.framebuffer)
		return VK_NULL_HANDLE;
	info.renderArea = step->u.render.area;
	info.clearValueCount = count;
	info.pClearValues = clear;
	vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
	return info.renderPass;
}

/* This only happens where a clear couldn't be that of the pass, which is bad for perf. */
static void clear_attachments(VkCommandBuffer cmd, const vkr_command_t *c, u32 width, u32 height)
{
	const VkImageAspectFlags aspects = c->u.clear.aspects;
	VkClearAttachment attachments[2];
	VkClearRect rect;
	u32 count = 0;

	memset(&rect, 0, sizeof(rect));
	rect.rect.extent.width = width;
	rect.rect.extent.height = height;
	rect.layerCount = 1; /* With multiview, it is replicated to all the active layers. */
	memset(attachments, 0, sizeof(attachments));
	if (aspects & VK_IMAGE_ASPECT_COLOR_BIT)
	{
		attachments[count].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		Uint8x4ToFloat4(attachments[count].clearValue.color.float32, c->u.clear.color);
		count++;
	}
	if (aspects & DEPTH_STENCIL)
	{
		attachments[count].aspectMask = aspects & DEPTH_STENCIL;
		attachments[count].clearValue.depthStencil.depth = c->u.clear.depth;
		attachments[count].clearValue.depthStencil.stencil = c->u.clear.stencil;
		count++;
	}
	if (count)
		vkCmdClearAttachments(cmd, count, attachments, 1, &rect);
}

static void run_commands(const vkr_step_t *step, VkCommandBuffer cmd, VkRenderPass pass, int frame, u32 width, u32 height)
{
	const VkSampleCountFlagBits samples = step->u.render.fb ? step->u.render.fb->samples : VK_SAMPLE_COUNT_1_BIT;
	const vkr_command_t *c;
	const vkr_pipeline_t *bound = NULL;
	const vkr_layout_t *layout = NULL; /* while there is a pipeline */
	/* The stencil states are very commonly mostly redundant. */
	int write_mask = -1;
	int compare_mask = -1;
	int stencil_ref = -1;

	for (c = first_command(step); c < end_command(step); c = VKR_NEXT(c))
	{
		switch ((vkr_command_type_t)c->type)
		{
		case VKR_CMD_BIND_PIPELINE:
			if (c->u.bind.pipeline != bound)
			{
				const VkPipeline handle = vkr_pipeline_handle(c->u.bind.pipeline, pass, step->u.render.pass_type, samples);

				layout = NULL;
				bound = NULL;
				if (handle)
				{
					vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, handle);
					layout = c->u.bind.layout;
					bound = c->u.bind.pipeline;
				}
				/* It may not have had those. */
				write_mask = -1;
				compare_mask = -1;
				stencil_ref = -1;
			}
			break;
		case VKR_CMD_VIEWPORT:
			vkCmdSetViewport(cmd, 0, 1, &c->u.viewport);
			break;
		case VKR_CMD_SCISSOR:
			vkCmdSetScissor(cmd, 0, 1, &c->u.scissor);
			break;
		case VKR_CMD_BLEND_COLOR:
		{
			float color[4];

			Uint8x4ToFloat4(color, c->u.blend_color);
			vkCmdSetBlendConstants(cmd, color);
			break;
		}
		case VKR_CMD_STENCIL:
			if (write_mask != c->u.stencil.write_mask)
			{
				write_mask = c->u.stencil.write_mask;
				vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FRONT_AND_BACK, write_mask);
			}
			if (compare_mask != c->u.stencil.compare_mask)
			{
				compare_mask = c->u.stencil.compare_mask;
				vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FRONT_AND_BACK, compare_mask);
			}
			if (stencil_ref != c->u.stencil.reference)
			{
				stencil_ref = c->u.stencil.reference;
				vkCmdSetStencilReference(cmd, VK_STENCIL_FRONT_AND_BACK, stencil_ref);
			}
			break;
		case VKR_CMD_DRAW:
		case VKR_CMD_DRAW_INDEXED:
			if (layout)
			{
				const VkDeviceSize offset = c->u.draw.vertex_offset;

				vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout->layout, 0, 1, &layout->frames[frame].sets[c->u.draw.set],
					c->u.draw.uniform_count, c->u.draw.uniforms);
				if (c->u.draw.vertices)
					vkCmdBindVertexBuffers(cmd, 0, 1, &c->u.draw.vertices, &offset);
				if (c->type == VKR_CMD_DRAW_INDEXED)
				{
					vkCmdBindIndexBuffer(cmd, c->u.draw.indices, c->u.draw.index_offset, VK_INDEX_TYPE_UINT16);
					vkCmdDrawIndexed(cmd, c->u.draw.count, 1, 0, 0, 0);
				}
				else
					vkCmdDraw(cmd, c->u.draw.count, 1, 0, 0);
			}
			break;
		case VKR_CMD_CLEAR:
			clear_attachments(cmd, c, width, height);
			break;
		case VKR_CMD_REMOVED:
		case VKR_COMMANDS:
			break;
		}
	}
}

static void run_render(vk_render_manager_t *m, const vkr_step_t *step, VkCommandBuffer cmd, int frame)
{
	vkr_runner_t *r = &m->runner;
	vkr_framebuffer_t *fb = step->u.render.fb;
	const vkr_load_store_t *ops = &step->u.render.ops;
	VkRenderPass pass;
	size_t i;

	for (i = 0; i < RBUF_LEN(step->transitions); i++)
	{
		const vkr_transition_t *t = &step->transitions[i];
		vkr_image_t *image = t->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? &t->fb->color : &t->fb->depth;

		if (image->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
			continue;
		if (t->aspect == VK_IMAGE_ASPECT_COLOR_BIT)
			color_to(r, image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		else
			depth_to(r, image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	}
	/* Nothing to do. TODO: Though - a later step might have used the layouts that this one was to leave things in. */
	if (!step->used && ops->color == DRAW_LOAD_KEEP && ops->depth == DRAW_LOAD_KEEP && ops->stencil == DRAW_LOAD_KEEP)
	{
		vk_barriers_flush(&r->barriers, cmd);
		return;
	}

	pass = begin_pass(m, step, cmd);
	if (!pass)
		return;
	run_commands(step, cmd, pass, frame, fb ? (u32)fb->width : vulkan_backbuffer_width(m->vulkan), fb ? (u32)fb->height : vulkan_backbuffer_height(m->vulkan));
	vkCmdEndRenderPass(cmd);

	/* Early, if the next use needs another layout */
	if (fb)
	{
		if (step->u.render.color_layout != fb->color.layout)
			color_to(r, &fb->color, step->u.render.color_layout);
		if (step->u.render.depth_layout != fb->depth.layout)
			depth_to(r, &fb->depth, step->u.render.depth_layout);
	}
}

/* ---- Copies ---- */

static void copy_image(const vkr_step_t *step, VkCommandBuffer cmd, const vkr_image_t *src, const vkr_image_t *dst, VkImageAspectFlags aspects)
{
	VkImageCopy c;

	memset(&c, 0, sizeof(c));
	c.srcSubresource.aspectMask = aspects;
	c.srcSubresource.layerCount = MIN(src->layers, dst->layers);
	c.srcOffset.x = step->u.copy.from.offset.x;
	c.srcOffset.y = step->u.copy.from.offset.y;
	c.dstSubresource = c.srcSubresource;
	c.dstOffset.x = step->u.copy.to.offset.x;
	c.dstOffset.y = step->u.copy.to.offset.y;
	c.extent.width = step->u.copy.from.extent.width;
	c.extent.height = step->u.copy.from.extent.height;
	c.extent.depth = 1;
	vkCmdCopyImage(cmd, src->image, src->layout, dst->image, dst->layout, 1, &c);
}

static void run_copy(vk_render_manager_t *m, const vkr_step_t *step, VkCommandBuffer cmd)
{
	vkr_runner_t *r = &m->runner;
	vkr_framebuffer_t *src = step->u.copy.src;
	vkr_framebuffer_t *dst = step->u.copy.dst;
	const bool color = (step->u.copy.aspects & VK_IMAGE_ASPECT_COLOR_BIT) != 0;
	const VkImageAspectFlags depth = src->depth.image && dst->depth.image ? step->u.copy.aspects & DEPTH_STENCIL : 0;
	const bool multisampled = src->samples != VK_SAMPLE_COUNT_1_BIT && dst->samples != VK_SAMPLE_COUNT_1_BIT;
	/* Inside one image, there is only one layout for both. */
	const VkImageLayout from = src != dst ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;

	if (color)
	{
		color_to(r, &src->color, from);
		if (src != dst)
			color_to(r, &dst->color, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		if (multisampled)
		{
			color_to(r, &src->color_samples, from);
			if (src != dst)
				color_to(r, &dst->color_samples, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		}
	}
	if (depth)
	{
		/* Kingdom Hearts copies twice to the same depth buffer without any other use. That needs a barrier too, as this is. */
		depth_to(r, &src->depth, from);
		if (src != dst)
			depth_to(r, &dst->depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		if (multisampled)
		{
			depth_to(r, &src->depth_samples, from);
			if (src != dst)
				depth_to(r, &dst->depth_samples, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		}
	}
	vk_barriers_flush(&r->barriers, cmd);

	if (color)
	{
		copy_image(step, cmd, &src->color, &dst->color, VK_IMAGE_ASPECT_COLOR_BIT);
		if (multisampled)
			copy_image(step, cmd, &src->color_samples, &dst->color_samples, VK_IMAGE_ASPECT_COLOR_BIT);
	}
	if (depth)
	{
		copy_image(step, cmd, &src->depth, &dst->depth, depth);
		if (multisampled)
			copy_image(step, cmd, &src->depth_samples, &dst->depth_samples, depth);
	}

	/* Those with samples are always left as attachments. */
	if (multisampled)
	{
		if (color)
		{
			color_to(r, &src->color_samples, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
			if (src != dst)
				color_to(r, &dst->color_samples, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
		}
		if (depth)
		{
			depth_to(r, &src->depth_samples, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
			if (src != dst)
				depth_to(r, &dst->depth_samples, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
		}
		vk_barriers_flush(&r->barriers, cmd);
	}
}

static void blit_image(const vkr_step_t *step, VkCommandBuffer cmd, const vkr_image_t *src, const vkr_image_t *dst, VkImageAspectFlags aspects)
{
	const VkRect2D *from = &step->u.copy.from;
	const VkRect2D *to = &step->u.copy.to;
	VkImageBlit b;

	memset(&b, 0, sizeof(b));
	b.srcSubresource.aspectMask = aspects;
	b.srcSubresource.layerCount = MIN(src->layers, dst->layers);
	b.srcOffsets[0].x = from->offset.x;
	b.srcOffsets[0].y = from->offset.y;
	b.srcOffsets[1].x = from->offset.x + from->extent.width;
	b.srcOffsets[1].y = from->offset.y + from->extent.height;
	b.srcOffsets[1].z = 1;
	b.dstSubresource = b.srcSubresource;
	b.dstOffsets[0].x = to->offset.x;
	b.dstOffsets[0].y = to->offset.y;
	b.dstOffsets[1].x = to->offset.x + to->extent.width;
	b.dstOffsets[1].y = to->offset.y + to->extent.height;
	b.dstOffsets[1].z = 1;
	vkCmdBlitImage(cmd, src->image, src->layout, dst->image, dst->layout, 1, &b, step->u.copy.filter);
}

static void run_blit(vk_render_manager_t *m, const vkr_step_t *step, VkCommandBuffer cmd)
{
	vkr_runner_t *r = &m->runner;
	vkr_framebuffer_t *src = step->u.copy.src;
	vkr_framebuffer_t *dst = step->u.copy.dst;
	const VkImageAspectFlags depth = step->u.copy.aspects & DEPTH_STENCIL;

	if (step->u.copy.aspects & VK_IMAGE_ASPECT_COLOR_BIT)
	{
		color_to(r, &src->color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		color_to(r, &dst->color, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	}
	if (depth)
	{
		depth_to(r, &src->depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		depth_to(r, &dst->depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	}
	vk_barriers_flush(&r->barriers, cmd);
	if (step->u.copy.aspects & VK_IMAGE_ASPECT_COLOR_BIT)
		blit_image(step, cmd, &src->color, &dst->color, VK_IMAGE_ASPECT_COLOR_BIT);
	/* TODO: This needs a check whether the depth format can be. Almost always, copies are better for that. */
	if (depth)
		blit_image(step, cmd, &src->depth, &dst->depth, depth);
}

/* The other thread reads the buffer once the GPU is done. */
static void copy_to_buffer(const vkr_step_t *step, VkCommandBuffer cmd, VkImage image)
{
	const VkRect2D *rect = &step->u.readback.rect;
	VkBufferImageCopy c;

	if (!step->u.readback.to->buffer)
		return;
	memset(&c, 0, sizeof(c));
	c.bufferRowLength = rect->extent.width;
	c.bufferImageHeight = rect->extent.height;
	c.imageSubresource.aspectMask = step->u.readback.aspects;
	c.imageSubresource.layerCount = 1;
	c.imageOffset.x = rect->offset.x;
	c.imageOffset.y = rect->offset.y;
	c.imageExtent.width = rect->extent.width;
	c.imageExtent.height = rect->extent.height;
	c.imageExtent.depth = 1;
	vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, step->u.readback.to->buffer, 1, &c);
}

static void run_readback(vk_render_manager_t *m, const vkr_step_t *step, VkCommandBuffer cmd)
{
	vkr_runner_t *r = &m->runner;
	vkr_framebuffer_t *src = step->u.readback.src;
	const bool color = (step->u.readback.aspects & VK_IMAGE_ASPECT_COLOR_BIT) != 0;

	if (color)
		color_to(r, &src->color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	else
		depth_to(r, &src->depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	vk_barriers_flush(&r->barriers, cmd);
	if (color || src->depth.image)
		copy_to_buffer(step, cmd, color ? src->color.image : src->depth.image);
}

static void run_readback_image(vk_render_manager_t *m, const vkr_step_t *step, VkCommandBuffer cmd)
{
	vkr_runner_t *r = &m->runner;
	VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	vk_barriers_color(&r->barriers, step->u.readback.image, &layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 1);
	vk_barriers_flush(&r->barriers, cmd);
	copy_to_buffer(step, cmd, step->u.readback.image);
	vk_barriers_color(&r->barriers, step->u.readback.image, &layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1);
	vk_barriers_flush(&r->barriers, cmd);
}

/* ---- Submitting ---- */

/* Each is only there once, with the largest value. */
static void add_wait(vkr_frame_t *f, VkSemaphore semaphore, u64 value, VkPipelineStageFlags stage)
{
	size_t i;

	for (i = 0; i < RBUF_LEN(f->waits); i++)
	{
		if (f->waits[i] == semaphore)
		{
			f->wait_values[i] = MAX(f->wait_values[i], value);
			f->wait_stages[i] |= stage;
			return;
		}
	}
	RBUF_PUSH(f->waits, semaphore);
	RBUF_PUSH(f->wait_values, value);
	RBUF_PUSH(f->wait_stages, stage);
}

static void add_signal(vkr_frame_t *f, VkSemaphore semaphore, u64 value)
{
	size_t i;

	for (i = 0; i < RBUF_LEN(f->signals); i++)
	{
		if (f->signals[i] == semaphore)
		{
			f->signal_values[i] = MAX(f->signal_values[i], value);
			return;
		}
	}
	RBUF_PUSH(f->signals, semaphore);
	RBUF_PUSH(f->signal_values, value);
}

void vkr_frame_add_video(vkr_frame_t *f, const video_hw_frame_t *video)
{
	VkSemaphore wait;
	VkSemaphore done;

	memcpy(&wait, &video->wait, sizeof(wait));
	memcpy(&done, &video->done, sizeof(done));
	add_wait(f, wait, video->wait_value, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
	add_signal(f, done, video->done_value);
	f->timeline = true;
}

void vkr_submit(vk_render_manager_t *m, vkr_frame_t *f, vkr_submit_t how)
{
	VulkanContext *vulkan = m->vulkan;
	VkTimelineSemaphoreSubmitInfo timeline;
	VkCommandBuffer cmds[3];
	VkSubmitInfo info;
	VkFence fence = VK_NULL_HANDLE;
	VkResult result;
	u32 count = 0;

	if (f->has_init)
		cmds[count++] = f->init_cmd;
	if (f->has_main)
		cmds[count++] = f->main_cmd;
	if (f->has_present)
		cmds[count++] = f->present_cmd;
	if (how == VKR_SUBMIT_FRAME)
		fence = f->fence;
	else if (how == VKR_SUBMIT_SYNC && (f->has_main || f->has_present))
		fence = m->sync_fence;
	if (!count && !fence)
		return;
	f->has_init = false;
	f->has_main = false;
	f->has_present = false;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	info.commandBufferCount = count;
	info.pCommandBuffers = cmds;
	while (count)
		vkEndCommandBuffer(cmds[--count]);
	if (how == VKR_SUBMIT_FRAME && !f->skip_present && vulkan->presentation->semaphores)
	{
		add_wait(f, f->acquired, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
		add_signal(f, m->images[f->image].rendered, 0);
	}
	info.waitSemaphoreCount = (u32)RBUF_LEN(f->waits);
	info.pWaitSemaphores = f->waits;
	info.pWaitDstStageMask = f->wait_stages;
	info.signalSemaphoreCount = (u32)RBUF_LEN(f->signals);
	info.pSignalSemaphores = f->signals;
	if (f->timeline)
	{
		memset(&timeline, 0, sizeof(timeline));
		timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
		timeline.waitSemaphoreValueCount = info.waitSemaphoreCount;
		timeline.pWaitSemaphoreValues = f->wait_values;
		timeline.signalSemaphoreValueCount = info.signalSemaphoreCount;
		timeline.pSignalSemaphoreValues = f->signal_values;
		info.pNext = &timeline;
	}

	vulkan_lock_queue(vulkan);
	result = vkQueueSubmit(vulkan->queue, 1, &info, fence);
	vulkan_unlock_queue(vulkan);
	if (result != VK_SUCCESS)
		ERROR_LOG(LOG_G3D, "vkQueueSubmit failed: %s", VulkanResultToString(result));
	RBUF_CLEAR(f->waits);
	RBUF_CLEAR(f->wait_stages);
	RBUF_CLEAR(f->wait_values);
	RBUF_CLEAR(f->signals);
	RBUF_CLEAR(f->signal_values);
	f->timeline = false;

	if (how == VKR_SUBMIT_FRAME)
	{
		/* The other thread waits for the fence, and may not do that at the same time as this. */
		retro_atomic_store_release_int(&f->busy, 0);
		parking_notify(&f->busy);
	}
	else if (fence && result == VK_SUCCESS)
	{
		/* A hard stall of the GPU, not ideal, but necessary so that the CPU has the contents of the readback. */
		vkWaitForFences(vulkan->device, 1, &fence, VK_TRUE, ~(uint64_t)0);
		vkResetFences(vulkan->device, 1, &fence);
	}
}

/* ---- All of it ---- */

static void acquire_image(vk_render_manager_t *m, vkr_frame_t *f)
{
	vulkan_presentation_t *p = m->vulkan->presentation;
	const VkResult result = p->ops->acquire(p, m->vulkan, f->acquired, &f->image);

	f->has_image = (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) && f->image < m->image_count;
	if (!f->has_image)
	{
		WARN_LOG(LOG_G3D, "%s: no image for this frame, which isn't presented", VulkanResultToString(result));
		f->skip_present = true;
	}
}

/* Rendering to the backbuffer is normally the last that happens in a frame. What comes before it goes to the GPU then, and
 * the rest has a command buffer of its own. VK_NULL_HANDLE if there is nothing to render to */
static VkCommandBuffer begin_backbuffer(vk_render_manager_t *m, vkr_frame_t *f)
{
	vkr_submit(m, f, VKR_SUBMIT_PENDING);
	if (!m->image_count)
		return VK_NULL_HANDLE;
	if (!f->has_image)
		acquire_image(m, f);
	if (!f->has_image)
		return VK_NULL_HANDLE;
	m->runner.backbuffer = m->images[f->image].handle;
	if (!f->has_present)
	{
		VkCommandBufferBeginInfo info;

		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		vkBeginCommandBuffer(f->present_cmd, &info);
		f->has_present = true;
	}
	return f->present_cmd;
}

void vkr_run_steps(vk_render_manager_t *m, vkr_step_t **steps, vkr_frame_t *f, int index)
{
	const size_t count = RBUF_LEN(steps);
	VkCommandBuffer cmd = f->has_present ? f->present_cmd : f->main_cmd;
	size_t i;

	optimize(&m->runner, steps, count);
	for (i = 0; i < count; i++)
	{
		const vkr_step_t *step = steps[i];

		switch (step->type)
		{
		case VKR_STEP_RENDER:
			if (!step->u.render.fb)
			{
				const VkCommandBuffer present = begin_backbuffer(m, f);

				if (!present)
				{
					f->skip_present = true;
					break;
				}
				cmd = present;
			}
			run_render(m, step, cmd, index);
			break;
		case VKR_STEP_COPY:
			run_copy(m, step, cmd);
			break;
		case VKR_STEP_BLIT:
			run_blit(m, step, cmd);
			break;
		case VKR_STEP_READBACK:
			run_readback(m, step, cmd);
			break;
		case VKR_STEP_READBACK_IMAGE:
			run_readback_image(m, step, cmd);
			break;
		case VKR_STEP_CALLBACK:
			/* The layouts that it goes by are those after what is pending. */
			vk_barriers_flush(&m->runner.barriers, cmd);
			step->u.callback.record(step->u.callback.context, cmd, f);
			break;
		case VKR_STEP_SKIP:
			break;
		}
	}
	/* On this thread, and only once all have run */
	for (i = 0; i < count; i++)
		if (steps[i]->type == VKR_STEP_CALLBACK && steps[i]->u.callback.dispose)
			steps[i]->u.callback.dispose(steps[i]->u.callback.context);
}
