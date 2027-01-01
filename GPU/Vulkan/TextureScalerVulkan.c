/* Copyright (c) 2017- PPSSPP Project.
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

#include <compat/strl.h>
#include <retro_miscellaneous.h>

#include "GPU/Vulkan/GPU_Vulkan.h"

#include "Common/File/VFS/Asset.h"
#include "Core/Config.h"
#include "GPU/Common/TextureShaderInfo.h"

/* The program around a scaler, in two parts. Tools/CompileTextureShader.py and Tools/BuildVulkanShaderBank.py read it here. */
static const char *const upload_before[] = {
	"\n"
	"#version 450\n"
	"#extension GL_ARB_separate_shader_objects : enable\n"
	"\n"
	"// 8x8 is the most common compute shader workgroup size, and works great on all major\n"
	"// hardware vendors. TODO: However, we should probably change to 16x16, as Qualcomm now has\n"
	"// support for bigger groups...\n"
	"layout (local_size_x = 8, local_size_y = 8, local_size_z = 1) in;\n"
	"\n"
	"uniform layout(set = 0, binding = 0, rgba8) writeonly image2D img;\n"
	"\n"
	"layout(std430, set = 0, binding = 1) buffer Buf {\n"
	"\tuint data[];\n",
	"} buf;\n"
	"\n"
	"layout(push_constant) uniform Params {\n"
	"\tint width;\n"
	"\tint height;\n"
	"} params;\n"
	"\n"
	"// The cbuffer, if present, is self-declared for layout flexibility\n"
	"#define CBUFFER_SET 0\n"
	"#define CBUFFER_BINDING 4\n"
	"\n"
	"uint readColoru(uvec2 p) {\n"
	"\treturn buf.data[p.y * params.width + p.x];\n"
	"}\n"
	"\n"
	"vec4 readColorf(uvec2 p) {\n"
	"\t// Unpack the color (we could look it up in a CLUT here if we wanted...)\n"
	"\t// The imageStore repack is free.\n"
	"\treturn unpackUnorm4x8(readColoru(p));\n"
	"}\n"
	"\n",
	"void writeColorf(ivec2 p, vec4 c) {\n"
	"\timageStore(img, p, c);\n"
	"}\n"
	"\n"
};

static const char *const upload_after[] = {
	"\n"
	"\n"
	"// Note that main runs once per INPUT pixel, unlike the old model.\n"
	"void main() {\n"
	"\tuvec2 xy = gl_GlobalInvocationID.xy;\n"
	"\t// Kill off any out-of-image threads to avoid stray writes.\n"
	"\t// Should only happen on the tiniest mipmaps as PSP textures are power-of-2,\n"
	"\t// and we use a 8x8 workgroup size. Probably not really necessary.\n"
	"\tif (xy.x >= params.width || xy.y >= params.height)\n"
	"\t\treturn;\n"
	"\t// applyScaling will write the upscaled pixels, using writeColorf above.\n",
	"\t// It's expected to write a square of scale*scale pixels, at the location xy*scale.\n"
	"\tapplyScaling(xy);\n"
	"}\n"
	"\n"
};

char *vk_scaler_source(const char *scaler)
{
	size_t size = strlen(scaler) + 1;
	char *source;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(upload_before); i++)
		size += strlen(upload_before[i]);
	for (i = 0; i < ARRAY_SIZE(upload_after); i++)
		size += strlen(upload_after[i]);
	source = (char *)malloc(size);
	if (!source)
		return NULL;
	source[0] = '\0';
	for (i = 0; i < ARRAY_SIZE(upload_before); i++)
		strlcat(source, upload_before[i], size);
	strlcat(source, scaler, size);
	for (i = 0; i < ARRAY_SIZE(upload_after); i++)
		strlcat(source, upload_after[i], size);
	return source;
}

/* ---- Pipelines ---- */

/* A program that doesn't come with the core has to have its SPIR-V next to it, as path.spv. */
static VkShaderModule create_shader(VulkanContext *vulkan, const char *path, const char *source)
{
	VkShaderModule shader = vulkan_create_shader(vulkan, VK_SHADER_STAGE_COMPUTE_BIT, source);
	VkShaderModuleCreateInfo info;
	char binary[1024 + 4];
	u8 *words;
	size_t size = 0;

	if (shader)
		return shader;
	strlcpy(binary, path, sizeof(binary));
	strlcat(binary, ".spv", sizeof(binary));
	words = asset_read(binary, &size);
	if (!words || size < 20 || size % 4 != 0 || *(const u32 *)(const void *)words != 0x07230203)
		ERROR_LOG(LOG_G3D, "A custom texture shader requires its SPIR-V beside it: %s is missing or no good", binary);
	else
	{
		memset(&info, 0, sizeof(info));
		info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
		info.codeSize = size;
		info.pCode = (const u32 *)(const void *)words;
		if (vkCreateShaderModule(vulkan->device, &info, NULL, &shader) != VK_SUCCESS)
			shader = VK_NULL_HANDLE;
	}
	if (words)
		asset_free(words);
	return shader;
}

static VkPipeline create_pipeline(const vk_scaler_t *s, const char *path, bool wrap)
{
	VkDevice device = s->vulkan->device;
	size_t size = 0;
	char *text = (char *)asset_read(path, &size);
	char *wrapped = text && wrap ? vk_scaler_source(text) : NULL;
	const char *source = wrap ? wrapped : text;
	VkShaderModule shader = source ? create_shader(s->vulkan, path, source) : VK_NULL_HANDLE;
	VkPipeline pipeline = VK_NULL_HANDLE;
	VkComputePipelineCreateInfo info;

	free(wrapped);
	if (text)
		asset_free((u8 *)text);
	if (!shader)
		return VK_NULL_HANDLE;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	info.stage.module = shader;
	info.stage.pName = "main";
	info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	info.layout = s->layout;
	if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline) != VK_SUCCESS)
	{
		ERROR_LOG(LOG_G3D, "Failed to create a compute pipeline from %s", path);
		pipeline = VK_NULL_HANDLE;
	}
	vkDestroyShaderModule(device, shader, NULL);
	return pipeline;
}

/* Layouts and pools, which every scaler can use */
static bool create_layouts(vk_scaler_t *s)
{
	static const vk_binding_t bindings[] = {
		VK_BINDING_STORAGE_IMAGE, /* that is written */
		VK_BINDING_STORAGE_BUFFER, /* the texture */
		VK_BINDING_STORAGE_BUFFER,
		VK_BINDING_STORAGE_IMAGE, /* what an earlier pass wrote */
		VK_BINDING_UNIFORMS
	};
	VkPushConstantRange push;
	VkPipelineLayoutCreateInfo info;
	int i;

	if (s->layout)
		return true;
	s->set_layout = vk_desc_layout_create(s->vulkan, bindings, ARRAY_SIZE(bindings));
	if (!s->set_layout)
		return false;
	push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	push.offset = 0;
	push.size = 16;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	info.setLayoutCount = 1;
	info.pSetLayouts = &s->set_layout;
	info.pushConstantRangeCount = 1;
	info.pPushConstantRanges = &push;
	if (vkCreatePipelineLayout(s->vulkan->device, &info, NULL, &s->layout) != VK_SUCCESS)
	{
		s->layout = VK_NULL_HANDLE;
		vulkan_delete_desc_layout(s->vulkan, &s->set_layout);
		return false;
	}
	for (i = 0; i < VULKAN_FRAMES; i++)
		vk_desc_pool_init(&s->sets[i], s->vulkan, "texture scaler", bindings, ARRAY_SIZE(bindings), 256);
	return true;
}

/* So that textures are not scaled, or by the CPU */
static void drop_pipelines(vk_scaler_t *s)
{
	int i;

	for (i = 0; i < VK_SCALER_PASSES; i++)
		vulkan_delete_pipeline(s->vulkan, &s->pipelines[i]);
	s->passes = 0;
	vulkan_delete_buffer(s->vulkan, &s->constants, &s->constants_alloc);
	s->constants_path[0] = '\0';
}

void vk_scaler_device_lost(vk_scaler_t *s)
{
	int i;

	if (!s->vulkan)
		return;
	drop_pipelines(s);
	for (i = 0; i < VULKAN_FRAMES; i++)
		vk_desc_pool_free(&s->sets[i]);
	vulkan_delete_pipeline_layout(s->vulkan, &s->layout);
	vulkan_delete_desc_layout(s->vulkan, &s->set_layout);
	memset(s, 0, sizeof(*s));
}

bool vk_scaler_choose(vk_scaler_t *s, VulkanContext *vulkan)
{
	const char *name = g_Config.bTexHardwareScaling ? g_Config.sTextureShaderName : "";
	texture_shader_t *shader;
	bool ok;
	int i;

	if (s->vulkan && !strcmp(name, s->name))
		return false;
	s->vulkan = vulkan;
	drop_pipelines(s);
	s->scale = 0;
	strlcpy(s->name, name, sizeof(s->name));
	shader = name[0] ? (texture_shader_t *)malloc(sizeof(*shader)) : NULL;
	if (!shader)
		return true;
	if (texture_shader_find(name, shader))
	{
		/* More than one pass is NNEDI3, whose programs are known. */
		ok = shader->pass_count == 1 || shader->pass_count == (shader->scale == 2 ? 3 : shader->scale == 4 ? 4 :
																											 0);
		if (!ok)
			ERROR_LOG(LOG_G3D, "A scaler of %dx can't have %d passes", shader->scale, shader->pass_count);
		ok = ok && create_layouts(s);
		for (i = 0; ok && i < shader->pass_count; i++)
		{
			s->pipelines[i] = create_pipeline(s, shader->passes[i], shader->pass_count == 1);
			ok = s->pipelines[i] != VK_NULL_HANDLE;
		}
		if (ok)
		{
			s->passes = shader->pass_count;
			s->scale = shader->scale;
			strlcpy(s->constants_path, shader->constants, sizeof(s->constants_path));
		}
		else
			drop_pipelines(s);
	}
	free(shader);
	return true;
}

void vk_scaler_begin_frame(vk_scaler_t *s)
{
	if (s->vulkan)
		vk_desc_pool_reset(&s->sets[s->vulkan->frame]);
}

/* ---- Running ---- */

/* The programs declare the constants, and couldn't run without them. */
static bool load_constants(vk_scaler_t *s, const vk_scaler_job_t *job)
{
	const u32 alignment = (u32)s->vulkan->props.limits.minUniformBufferOffsetAlignment;
	size_t size = 0;
	VkBufferMemoryBarrier barrier;
	VkBufferCreateInfo info;
	VkBufferCopy copy;
	VkBuffer from;
	u8 *data;

	if (!s->constants_path[0])
		return true;
	data = asset_read(s->constants_path, &size);
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = size;
	info.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	if (!data || !size || vk_heap_create_buffer(&s->vulkan->heap, &info, VK_HEAP_DEVICE, &s->constants, &s->constants_alloc) != VK_SUCCESS)
	{
		ERROR_LOG(LOG_G3D, "Failed to load %s: no hardware scaling", s->constants_path);
		s->constants = VK_NULL_HANDLE;
		if (data)
			asset_free(data);
		drop_pipelines(s);
		return false;
	}
	s->constants_size = (u32)size;
	s->constants_path[0] = '\0';
	copy.srcOffset = vk_push(job->push, data, (u32)size, alignment, &from);
	copy.dstOffset = 0;
	copy.size = size;
	asset_free(data);
	if (!from)
	{
		drop_pipelines(s);
		return false;
	}
	vkCmdCopyBuffer(job->cmd, from, s->constants, 1, &copy);
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_UNIFORM_READ_BIT;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.buffer = s->constants;
	barrier.size = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier(job->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 1, &barrier, 0, NULL);
	return true;
}

static void begin_write(VkWriteDescriptorSet *w, VkDescriptorSet set, u32 binding, vk_binding_t type)
{
	memset(w, 0, sizeof(*w));
	w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	w->dstSet = set;
	w->dstBinding = binding;
	w->descriptorCount = 1;
	w->descriptorType = vk_binding_type(type);
}

/* One program, over width by height pixels. image is what it reads, or VK_NULL_HANDLE for the texture of the job. */
static bool dispatch(vk_scaler_t *s, const vk_scaler_job_t *job, VkPipeline pipeline, VkImageView image, VkImageView to, const int *params, int param_count,
	int width, int height)
{
	VkWriteDescriptorSet writes[3];
	VkDescriptorImageInfo images[2];
	VkDescriptorSet set;
	int n;

	VkDescriptorBufferInfo texture, constants;
	n = 0;

	if (!vk_desc_pool_alloc(&s->sets[s->vulkan->frame], &set, 1, &s->set_layout))
		return false;
	memset(images, 0, sizeof(images));
	images[0].imageLayout = images[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	images[0].imageView = to;
	images[1].imageView = image;
	begin_write(&writes[n], set, 0, VK_BINDING_STORAGE_IMAGE);
	writes[n++].pImageInfo = &images[0];
	if (image)
	{
		begin_write(&writes[n], set, 3, VK_BINDING_STORAGE_IMAGE);
		writes[n++].pImageInfo = &images[1];
	}
	else
	{
		texture.buffer = job->from;
		texture.offset = job->offset;
		texture.range = job->size;
		begin_write(&writes[n], set, 1, VK_BINDING_STORAGE_BUFFER);
		writes[n++].pBufferInfo = &texture;
	}
	if (s->constants)
	{
		constants.buffer = s->constants;
		constants.offset = 0;
		constants.range = s->constants_size;
		begin_write(&writes[n], set, 4, VK_BINDING_UNIFORMS);
		writes[n++].pBufferInfo = &constants;
	}
	vkUpdateDescriptorSets(s->vulkan->device, n, writes, 0, NULL);
	vkCmdBindPipeline(job->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
	vkCmdBindDescriptorSets(job->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s->layout, 0, 1, &set, 0, NULL);
	vkCmdPushConstants(job->cmd, s->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, param_count * sizeof(*params), params);
	vkCmdDispatch(job->cmd, (width + 7) / 8, (height + 7) / 8, 1);
	return true;
}

/* NNEDI3: each run doubles one dimension, or fixes up the color, into an image of its own. The next one reads that, and the last
 * one writes the texture. */
typedef struct scaler_run
{
	u8 program;
	u8 width; /* that it makes, in those of the texture */
	u8 height;
} scaler_run_t;

static const scaler_run_t runs2[] = { { 0, 1, 2 }, { 1, 2, 2 }, { 2, 2, 2 } };
static const scaler_run_t runs4[] = { { 0, 1, 2 }, { 2, 2, 2 }, { 1, 2, 4 }, { 2, 4, 4 }, { 3, 4, 4 } };

static bool run_passes(vk_scaler_t *s, const vk_scaler_job_t *job)
{
	const scaler_run_t *runs = s->scale == 2 ? runs2 : runs4;
	const int last = (s->scale == 2 ? (int)ARRAY_SIZE(runs2) : (int)ARRAY_SIZE(runs4)) - 1;
	VulkanTexture scratch[ARRAY_SIZE(runs4) - 1];
	VkImageView from = VK_NULL_HANDLE;
	vk_barriers_t barriers;
	vk_texture_desc_t desc;
	int size[4]; /* of what it reads, and of what it makes */
	bool ok = true;
	int i;

	memset(scratch, 0, sizeof(scratch));
	memset(&barriers, 0, sizeof(barriers));
	memset(&desc, 0, sizeof(desc));
	desc.depth = 1;
	desc.levels = 1;
	desc.format = VK_FORMAT_R16G16B16A16_SFLOAT;
	desc.usage = VK_IMAGE_USAGE_STORAGE_BIT;
	for (i = 0; ok && i < last; i++)
	{
		desc.width = job->width * runs[i].width;
		desc.height = job->height * runs[i].height;
		ok = vulkan_texture_create(&scratch[i], s->vulkan, &desc, VK_IMAGE_LAYOUT_GENERAL, job->cmd, "texture scaler");
	}

	size[0] = job->width;
	size[1] = job->height;
	for (i = 0; ok && i <= last; i++)
	{
		const VkImageView to = i == last ? job->to : scratch[i].view;

		size[2] = i == last && s->scale == 4 ? job->to_width : job->width * runs[i].width;
		size[3] = i == last && s->scale == 4 ? job->to_height : job->height * runs[i].height;
		ok = dispatch(s, job, s->pipelines[runs[i].program], from, to, size, 4, size[2], size[3]);
		if (!ok || i == last)
			break;
		vk_barriers_add(&barriers, scratch[i].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
		vk_barriers_flush(&barriers, job->cmd);
		from = to;
		size[0] = size[2];
		size[1] = size[3];
	}
	vk_barriers_free(&barriers);
	for (i = 0; i < last; i++)
		vulkan_texture_free(&scratch[i]);
	return ok;
}

bool vk_scaler_run(vk_scaler_t *s, const vk_scaler_job_t *job)
{
	int size[2];

	if (!s->passes || !load_constants(s, job))
		return false;
	if (s->passes > 1)
		return run_passes(s, job);
	size[0] = job->width;
	size[1] = job->height;
	return dispatch(s, job, s->pipelines[0], VK_NULL_HANDLE, job->to, size, 2, job->width, job->height);
}
