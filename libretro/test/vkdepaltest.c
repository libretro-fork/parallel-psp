/* Copyright (c) 2012- PPSSPP Project.
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 2 of the License, or
 * (at your option) any later version.
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>. */

/* Offscreen Vulkan executor for Tools/TestVulkan*.py. Runs only in tests.
 * Samples a 32x32 source and a 512-entry palette, comparing the legacy and
 * precompiled shader equations through compute wrappers. This tests conversion
 * math, not the graphics pipeline or PSP game presentation.
 *
 * vkdepaltest <folder> <cases> <linear> [palette|fragment|vertex]
 * The folder has case_<n>_ref.spv and case_<n>_new.spv, and may have
 * uniforms.bin and pixels.bin, the source's 32x32 RGBA floats. A fragment reads
 * the source as a plain texture at binding 1, a palette as an array; binding 4
 * is always the array. A vertex may have results that aren't finite. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan.h>

#define SIDE 32
#define PALETTE 512
#define VALUES (SIDE * SIDE * 4)
#define MOST_UNIFORMS 1024
#define BINDINGS 5

typedef struct buffer
{
   VkBuffer handle;
   VkDeviceMemory memory;
   void *mapped;
   VkDeviceSize size;
} buffer_t;

typedef struct image
{
   VkImage handle;
   VkDeviceMemory memory;
} image_t;

static VkPhysicalDevice gpu;
static VkDevice device;
static VkQueue queue;
static VkCommandBuffer cmd;
static VkDescriptorSet set;
static VkPipelineLayout pipeline_layout;
static buffer_t output;

static void fail(const char *what, long code)
{
   fprintf(stderr, "ERROR %s: %ld\n", what, code);
   exit(2);
}

static void vk(VkResult result, const char *what)
{
   if (result != VK_SUCCESS)
      fail(what, result);
}

#define VK(call) vk(call, #call)
/* A Vulkan structure with nothing but its type */
#define START(s, type) do { memset(&(s), 0, sizeof(s)); (s).sType = VK_STRUCTURE_TYPE_##type; } while (0)

static uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags flags)
{
   VkPhysicalDeviceMemoryProperties p;
   uint32_t i;

   vkGetPhysicalDeviceMemoryProperties(gpu, &p);
   for (i = 0; i < p.memoryTypeCount; i++)
      if ((bits & (1u << i)) && (p.memoryTypes[i].propertyFlags & flags) == flags)
         return i;
   fail("memory type", 0);
   return 0;
}

static VkDeviceMemory allocate(const VkMemoryRequirements *req, VkMemoryPropertyFlags flags)
{
   VkMemoryAllocateInfo info;
   VkDeviceMemory memory;

   START(info, MEMORY_ALLOCATE_INFO);
   info.allocationSize = req->size;
   info.memoryTypeIndex = memory_type(req->memoryTypeBits, flags);
   VK(vkAllocateMemory(device, &info, NULL, &memory));
   return memory;
}

static buffer_t make_buffer(VkDeviceSize size, VkBufferUsageFlags usage)
{
   VkBufferCreateInfo info;
   VkMemoryRequirements req;
   buffer_t b;

   b.size = size;
   START(info, BUFFER_CREATE_INFO);
   info.size = size;
   info.usage = usage;
   VK(vkCreateBuffer(device, &info, NULL, &b.handle));
   vkGetBufferMemoryRequirements(device, b.handle, &req);
   b.memory = allocate(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   VK(vkBindBufferMemory(device, b.handle, b.memory, 0));
   VK(vkMapMemory(device, b.memory, 0, size, 0, &b.mapped));
   return b;
}

static void free_buffer(buffer_t *b)
{
   vkUnmapMemory(device, b->memory);
   vkDestroyBuffer(device, b->handle, NULL);
   vkFreeMemory(device, b->memory, NULL);
}

static image_t make_image(uint32_t w, uint32_t h)
{
   VkImageCreateInfo info;
   VkMemoryRequirements req;
   image_t image;

   START(info, IMAGE_CREATE_INFO);
   info.imageType = VK_IMAGE_TYPE_2D;
   info.format = VK_FORMAT_R32G32B32A32_SFLOAT;
   info.extent.width = w;
   info.extent.height = h;
   info.extent.depth = 1;
   info.mipLevels = 1;
   info.arrayLayers = 1;
   info.samples = VK_SAMPLE_COUNT_1_BIT;
   info.tiling = VK_IMAGE_TILING_OPTIMAL;
   info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   VK(vkCreateImage(device, &info, NULL, &image.handle));
   vkGetImageMemoryRequirements(device, image.handle, &req);
   image.memory = allocate(&req, 0);
   VK(vkBindImageMemory(device, image.handle, image.memory, 0));
   return image;
}

static VkImageView make_view(VkImage image, VkImageViewType type)
{
   VkImageViewCreateInfo info;
   VkImageView view;

   START(info, IMAGE_VIEW_CREATE_INFO);
   info.image = image;
   info.viewType = type;
   info.format = VK_FORMAT_R32G32B32A32_SFLOAT;
   info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   info.subresourceRange.levelCount = 1;
   info.subresourceRange.layerCount = 1;
   VK(vkCreateImageView(device, &info, NULL, &view));
   return view;
}

static void begin(void)
{
   VkCommandBufferBeginInfo info;

   VK(vkResetCommandBuffer(cmd, 0));
   START(info, COMMAND_BUFFER_BEGIN_INFO);
   VK(vkBeginCommandBuffer(cmd, &info));
}

static void submit(void)
{
   VkSubmitInfo info;

   VK(vkEndCommandBuffer(cmd));
   START(info, SUBMIT_INFO);
   info.commandBufferCount = 1;
   info.pCommandBuffers = &cmd;
   VK(vkQueueSubmit(queue, 1, &info, VK_NULL_HANDLE));
   VK(vkQueueWaitIdle(queue));
}

/* To be copied into, or after that to be sampled */
static void image_barrier(VkImage image, int sampled)
{
   VkImageMemoryBarrier b;

   START(b, IMAGE_MEMORY_BARRIER);
   b.oldLayout = sampled ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
   b.newLayout = sampled ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
   b.srcAccessMask = sampled ? VK_ACCESS_TRANSFER_WRITE_BIT : 0;
   b.dstAccessMask = sampled ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
   b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   b.image = image;
   b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   b.subresourceRange.levelCount = 1;
   b.subresourceRange.layerCount = 1;
   vkCmdPipelineBarrier(cmd, sampled ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
         sampled ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

static void copy_to_image(const buffer_t *from, VkDeviceSize offset, VkImage image, uint32_t w, uint32_t h)
{
   VkBufferImageCopy copy;

   memset(&copy, 0, sizeof(copy));
   copy.bufferOffset = offset;
   copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   copy.imageSubresource.layerCount = 1;
   copy.imageExtent.width = w;
   copy.imageExtent.height = h;
   copy.imageExtent.depth = 1;
   vkCmdCopyBufferToImage(cmd, from->handle, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
}

/* The file in the folder, to be freed, or NULL if it isn't there. */
static void *load(const char *folder, const char *name, size_t *size)
{
   char path[4096];
   FILE *file;
   void *data;
   long length;

   if (strlen(folder) + strlen(name) + 2 > sizeof(path))
      fail("path", 0);
   strcpy(path, folder);
   strcat(path, "/");
   strcat(path, name);
   file = fopen(path, "rb");
   if (!file)
      return NULL;
   if (fseek(file, 0, SEEK_END) || (length = ftell(file)) <= 0 || fseek(file, 0, SEEK_SET))
      fail(path, 0);
   data = malloc((size_t)length);
   if (!data || fread(data, 1, (size_t)length, file) != (size_t)length)
      fail(path, length);
   fclose(file);
   *size = (size_t)length;
   return data;
}

/* What the shader of the case gives */
static void run(const char *folder, int index, const char *which, float *result)
{
   VkShaderModuleCreateInfo module_info;
   VkComputePipelineCreateInfo info;
   VkMemoryBarrier barrier;
   VkShaderModule module;
   VkPipeline pipeline;
   char name[64];
   void *words;
   size_t size = 0;

   sprintf(name, "case_%d_%s.spv", index, which);
   words = load(folder, name, &size);
   if (!words || size % 4 || size < 20)
      fail(name, (long)size);
   START(module_info, SHADER_MODULE_CREATE_INFO);
   module_info.codeSize = size;
   module_info.pCode = (const uint32_t *)words;
   VK(vkCreateShaderModule(device, &module_info, NULL, &module));
   START(info, COMPUTE_PIPELINE_CREATE_INFO);
   START(info.stage, PIPELINE_SHADER_STAGE_CREATE_INFO);
   info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
   info.stage.module = module;
   info.stage.pName = "main";
   info.layout = pipeline_layout;
   VK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline));
   begin();
   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
   vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &set, 0, NULL);
   vkCmdDispatch(cmd, SIDE / 8, SIDE / 8, 1);
   START(barrier, MEMORY_BARRIER);
   barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
   barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier,
         0, NULL, 0, NULL);
   submit();
   memcpy(result, output.mapped, VALUES * sizeof(float));
   vkDestroyPipeline(device, pipeline, NULL);
   vkDestroyShaderModule(device, module, NULL);
   free(words);
}

static int finite_value(float f) { return f - f == 0.0f; }

/* How far the two are from each other at most, and where */
static float compare(const float *ref, const float *test, int any, int *worst)
{
   float error = 0.0f;
   int i;

   *worst = 0;
   for (i = 0; i < VALUES; i++)
   {
      float d;

      if (any && (ref[i] == test[i] || (ref[i] != ref[i] && test[i] != test[i])))
         continue;
      d = finite_value(ref[i]) && finite_value(test[i]) ? (float)fabs(ref[i] - test[i]) : 1000.0f;
      if (d > error)
      {
         error = d;
         *worst = i;
      }
   }
   return error;
}

static void fill_source(const char *folder, float *pixels)
{
   size_t size = 0;
   void *given = load(folder, "pixels.bin", &size);
   uint32_t random = 42;
   int i;

   if (given && size != VALUES * sizeof(float))
      fail("pixels.bin", (long)size);
   for (i = 0; i < VALUES; i++)
   {
      random = random * 1664525u + 1013904223u;
      pixels[i] = (i % 4 == 3 && (i / 4) % 5 == 0) ? 1.0f : (random >> 16) / 65535.0f;
   }
   if (given)
      memcpy(pixels, given, size);
   free(given);
   for (i = 0; i < PALETTE; i++)
   {
      float *p = pixels + VALUES + i * 4;

      p[0] = (i & 31) / 31.0f;
      p[1] = (i >> 5) / 15.0f;
      p[2] = ((i * 37) & 255) / 255.0f;
      p[3] = 1.0f;
   }
}

static void fill_uniforms(const char *folder, void *uniforms)
{
   static const float usual[3] = { SIDE, SIDE, 1.0f };
   size_t size = 0;
   void *given = load(folder, "uniforms.bin", &size);

   if (size > MOST_UNIFORMS)
      fail("uniforms.bin", (long)size);
   memset(uniforms, 0, MOST_UNIFORMS);
   if (given)
      memcpy(uniforms, given, size);
   else
      memcpy(uniforms, usual, sizeof(usual));
   free(given);
}

static VkInstance open_device(uint32_t *family)
{
   static const float priority = 1.0f;
   VkQueueFamilyProperties properties[16];
   VkApplicationInfo app;
   VkInstanceCreateInfo instance_info;
   VkDeviceQueueCreateInfo queue_info;
   VkDeviceCreateInfo device_info;
   VkInstance instance;
   VkResult result;
   uint32_t n = 1, i = 0;

   START(app, APPLICATION_INFO);
   app.pApplicationName = "palette shader differential test";
   app.apiVersion = VK_API_VERSION_1_0;
   START(instance_info, INSTANCE_CREATE_INFO);
   instance_info.pApplicationInfo = &app;
   VK(vkCreateInstance(&instance_info, NULL, &instance));
   result = vkEnumeratePhysicalDevices(instance, &n, &gpu);
   if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || n == 0)
      fail("no device", result);
   n = sizeof(properties) / sizeof(properties[0]);
   vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, properties);
   while (i < n && !(properties[i].queueFlags & VK_QUEUE_COMPUTE_BIT))
      i++;
   if (i == n)
      fail("queue", 0);
   START(queue_info, DEVICE_QUEUE_CREATE_INFO);
   queue_info.queueFamilyIndex = i;
   queue_info.queueCount = 1;
   queue_info.pQueuePriorities = &priority;
   START(device_info, DEVICE_CREATE_INFO);
   device_info.queueCreateInfoCount = 1;
   device_info.pQueueCreateInfos = &queue_info;
   VK(vkCreateDevice(gpu, &device_info, NULL, &device));
   vkGetDeviceQueue(device, i, 0, &queue);
   *family = i;
   return instance;
}

int main(int argc, char **argv)
{
   static const VkDescriptorType types[BINDINGS] =
   {
      VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
      VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
   };
   static float ref[VALUES], test[VALUES];
   const char *folder, *kind;
   VkInstance instance;
   VkPhysicalDeviceProperties properties;
   VkCommandPoolCreateInfo pool_info;
   VkCommandBufferAllocateInfo cmd_info;
   VkSamplerCreateInfo sampler_info;
   VkDescriptorSetLayoutBinding bindings[BINDINGS];
   VkDescriptorSetLayoutCreateInfo layout_info;
   VkDescriptorPoolSize sizes[3];
   VkDescriptorPoolCreateInfo set_pool_info;
   VkDescriptorSetAllocateInfo set_info;
   VkDescriptorBufferInfo buffer_infos[BINDINGS];
   VkDescriptorImageInfo image_infos[BINDINGS];
   VkWriteDescriptorSet writes[BINDINGS];
   VkPipelineLayoutCreateInfo pipeline_layout_info;
   VkCommandPool pool;
   VkSampler sampler;
   VkDescriptorSetLayout layout;
   VkDescriptorPool set_pool;
   VkImageView array_view, plain_view, palette_view;
   buffer_t uniforms, staging;
   image_t source, palette;
   uint32_t family;
   float max_error = 0.0f;
   int count, linear, i, worst, bad = 0, exact = 0;

   if (argc < 4 || argc > 5)
      return 2;
   folder = argv[1];
   count = atoi(argv[2]);
   linear = atoi(argv[3]);
   kind = argc > 4 ? argv[4] : "palette";

   instance = open_device(&family);
   vkGetPhysicalDeviceProperties(gpu, &properties);
   printf("Device: %s; filter: %s\n", properties.deviceName, linear ? "linear" : "nearest");
   START(pool_info, COMMAND_POOL_CREATE_INFO);
   pool_info.queueFamilyIndex = family;
   pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
   VK(vkCreateCommandPool(device, &pool_info, NULL, &pool));
   START(cmd_info, COMMAND_BUFFER_ALLOCATE_INFO);
   cmd_info.commandPool = pool;
   cmd_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cmd_info.commandBufferCount = 1;
   VK(vkAllocateCommandBuffers(device, &cmd_info, &cmd));

   uniforms = make_buffer(MOST_UNIFORMS, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
   output = make_buffer(VALUES * sizeof(float), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
   staging = make_buffer((VALUES + PALETTE * 4) * sizeof(float), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
   fill_uniforms(folder, uniforms.mapped);
   fill_source(folder, (float *)staging.mapped);
   source = make_image(SIDE, SIDE);
   palette = make_image(PALETTE, 1);
   array_view = make_view(source.handle, VK_IMAGE_VIEW_TYPE_2D_ARRAY);
   plain_view = make_view(source.handle, VK_IMAGE_VIEW_TYPE_2D);
   palette_view = make_view(palette.handle, VK_IMAGE_VIEW_TYPE_2D);
   begin();
   image_barrier(source.handle, 0);
   image_barrier(palette.handle, 0);
   copy_to_image(&staging, 0, source.handle, SIDE, SIDE);
   copy_to_image(&staging, VALUES * sizeof(float), palette.handle, PALETTE, 1);
   image_barrier(source.handle, 1);
   image_barrier(palette.handle, 1);
   submit();

   START(sampler_info, SAMPLER_CREATE_INFO);
   sampler_info.magFilter = sampler_info.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
   sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
   sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   VK(vkCreateSampler(device, &sampler_info, NULL, &sampler));
   memset(bindings, 0, sizeof(bindings));
   for (i = 0; i < BINDINGS; i++)
   {
      bindings[i].binding = i;
      bindings[i].descriptorType = types[i];
      bindings[i].descriptorCount = 1;
      bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
   }
   START(layout_info, DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
   layout_info.bindingCount = BINDINGS;
   layout_info.pBindings = bindings;
   VK(vkCreateDescriptorSetLayout(device, &layout_info, NULL, &layout));
   sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
   sizes[0].descriptorCount = 1;
   sizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   sizes[1].descriptorCount = 3;
   sizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
   sizes[2].descriptorCount = 1;
   START(set_pool_info, DESCRIPTOR_POOL_CREATE_INFO);
   set_pool_info.maxSets = 1;
   set_pool_info.poolSizeCount = 3;
   set_pool_info.pPoolSizes = sizes;
   VK(vkCreateDescriptorPool(device, &set_pool_info, NULL, &set_pool));
   START(set_info, DESCRIPTOR_SET_ALLOCATE_INFO);
   set_info.descriptorPool = set_pool;
   set_info.descriptorSetCount = 1;
   set_info.pSetLayouts = &layout;
   VK(vkAllocateDescriptorSets(device, &set_info, &set));
   memset(buffer_infos, 0, sizeof(buffer_infos));
   memset(image_infos, 0, sizeof(image_infos));
   buffer_infos[0].buffer = uniforms.handle;
   buffer_infos[0].range = uniforms.size;
   buffer_infos[3].buffer = output.handle;
   buffer_infos[3].range = output.size;
   image_infos[1].imageView = !strcmp(kind, "fragment") ? plain_view : array_view;
   image_infos[2].imageView = palette_view;
   image_infos[4].imageView = array_view;
   for (i = 0; i < BINDINGS; i++)
   {
      image_infos[i].sampler = sampler;
      image_infos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      START(writes[i], WRITE_DESCRIPTOR_SET);
      writes[i].dstSet = set;
      writes[i].dstBinding = i;
      writes[i].descriptorCount = 1;
      writes[i].descriptorType = types[i];
      writes[i].pBufferInfo = &buffer_infos[i];
      writes[i].pImageInfo = &image_infos[i];
   }
   vkUpdateDescriptorSets(device, BINDINGS, writes, 0, NULL);
   START(pipeline_layout_info, PIPELINE_LAYOUT_CREATE_INFO);
   pipeline_layout_info.setLayoutCount = 1;
   pipeline_layout_info.pSetLayouts = &layout;
   VK(vkCreatePipelineLayout(device, &pipeline_layout_info, NULL, &pipeline_layout));

   for (i = 0; i < count; i++)
   {
      float error;

      run(folder, i, "ref", ref);
      run(folder, i, "new", test);
      error = compare(ref, test, !strcmp(kind, "vertex"), &worst);
      if (error > 2e-6f)
      {
         printf("FAIL case %d max error %.9f at x=%d y=%d c=%d: %.9g != %.9g\n", i, error,
               worst / 4 % SIDE, worst / 4 / SIDE, worst % 4, ref[worst], test[worst]);
         bad++;
      }
      if (!memcmp(ref, test, sizeof(ref)))
         exact++;
      if (error > max_error)
         max_error = error;
   }
   printf("%s: %d cases, %d bit-exact, %d failures, max error %.9f\n", bad ? "FAIL" : "PASS", count, exact, bad,
         max_error);

   vkDestroyPipelineLayout(device, pipeline_layout, NULL);
   vkDestroyDescriptorPool(device, set_pool, NULL);
   vkDestroyDescriptorSetLayout(device, layout, NULL);
   vkDestroySampler(device, sampler, NULL);
   vkDestroyImageView(device, array_view, NULL);
   vkDestroyImageView(device, plain_view, NULL);
   vkDestroyImageView(device, palette_view, NULL);
   vkDestroyImage(device, source.handle, NULL);
   vkDestroyImage(device, palette.handle, NULL);
   vkFreeMemory(device, source.memory, NULL);
   vkFreeMemory(device, palette.memory, NULL);
   free_buffer(&uniforms);
   free_buffer(&output);
   free_buffer(&staging);
   vkDestroyCommandPool(device, pool, NULL);
   vkDestroyDevice(device, NULL);
   vkDestroyInstance(instance, NULL);
   return bad ? 1 : 0;
}
