/* What Vulkan's push pools (Common/GPU/Vulkan/VulkanObjects.c) give out, on a stub device: it has to be inside of
 * the buffer, with the slack that vertex decoders may write over after it, overlap nothing else of the frame,
 * and frames that are all the same may not go on making blocks. */
#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/GPU/Vulkan/VulkanObjects.h"

enum
{
   BLOCK = 4096,
   SLACK = 64,
   MAX_BUFFERS = 256,
   WARM_UP = 60                         /* frames, until the blocks are in order */
};

static int failures;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s (line %d)\n", m, __LINE__); failures++; } } while (0)

static VkDeviceSize buffers[MAX_BUFFERS];
static u32 buffer_count;
static int live_memory;

static u32 index_of(VkBuffer buffer)
{
   return (u32)(size_t)buffer - 1;
}

static VkResult VKAPI_CALL allocate(VkDevice d, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *cb, VkDeviceMemory *out)
{
   *out = (VkDeviceMemory)(size_t)malloc((size_t)info->allocationSize);
   live_memory++;
   (void)d;
   (void)cb;
   return VK_SUCCESS;
}

static void VKAPI_CALL release(VkDevice d, VkDeviceMemory memory, const VkAllocationCallbacks *cb)
{
   free((void *)(size_t)memory);
   live_memory--;
   (void)d;
   (void)cb;
}

static VkResult VKAPI_CALL map(VkDevice d, VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size, VkMemoryMapFlags flags, void **data)
{
   *data = (u8 *)(size_t)memory + offset;
   (void)d;
   (void)size;
   (void)flags;
   return VK_SUCCESS;
}

static void VKAPI_CALL unmap(VkDevice d, VkDeviceMemory memory)
{
   (void)d;
   (void)memory;
}

static VkResult VKAPI_CALL create_buffer(VkDevice d, const VkBufferCreateInfo *info, const VkAllocationCallbacks *cb, VkBuffer *out)
{
   (void)d;
   (void)cb;
   if (buffer_count == MAX_BUFFERS)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   buffers[buffer_count++] = info->size;
   *out = (VkBuffer)(size_t)buffer_count;
   return VK_SUCCESS;
}

static void VKAPI_CALL destroy_buffer(VkDevice d, VkBuffer buffer, const VkAllocationCallbacks *cb)
{
   (void)d;
   (void)buffer;
   (void)cb;
}

static void VKAPI_CALL requirements(VkDevice d, VkBuffer buffer, VkMemoryRequirements *to)
{
   to->size = buffers[index_of(buffer)];
   to->alignment = 256;
   to->memoryTypeBits = 1;
   (void)d;
}

static VkResult VKAPI_CALL bind(VkDevice d, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset)
{
   (void)d;
   (void)buffer;
   (void)memory;
   (void)offset;
   return VK_SUCCESS;
}

static VkResult VKAPI_CALL invalidate(VkDevice d, u32 count, const VkMappedMemoryRange *ranges)
{
   (void)d;
   (void)count;
   (void)ranges;
   return VK_SUCCESS;
}

/* Never called, but it has to have them. */
static VkResult VKAPI_CALL create_image(VkDevice d, const VkImageCreateInfo *info, const VkAllocationCallbacks *cb, VkImage *out)
{
   (void)d;
   (void)info;
   (void)cb;
   (void)out;
   return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}
static void VKAPI_CALL destroy_image(VkDevice d, VkImage image, const VkAllocationCallbacks *cb)
{
   (void)d;
   (void)image;
   (void)cb;
}
static void VKAPI_CALL image_requirements(VkDevice d, VkImage image, VkMemoryRequirements *to)
{
   (void)d;
   (void)image;
   (void)to;
}
static VkResult VKAPI_CALL bind_image(VkDevice d, VkImage image, VkDeviceMemory memory, VkDeviceSize offset)
{
   (void)d;
   (void)image;
   (void)memory;
   (void)offset;
   return VK_SUCCESS;
}

static bool start(VulkanContext *vulkan)
{
   vk_heap_fns_t f;

   memset(vulkan, 0, sizeof(*vulkan));
   vulkan->memory.memoryHeapCount = 1;
   vulkan->memory.memoryHeaps[0].size = (VkDeviceSize)1 << 30;
   vulkan->memory.memoryTypeCount = 1;
   vulkan->memory.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
   memset(&f, 0, sizeof(f));
   f.allocate_memory = allocate;
   f.free_memory = release;
   f.map_memory = map;
   f.unmap_memory = unmap;
   f.invalidate_ranges = invalidate;
   f.create_buffer = create_buffer;
   f.destroy_buffer = destroy_buffer;
   f.create_image = create_image;
   f.destroy_image = destroy_image;
   f.buffer_requirements = requirements;
   f.image_requirements = image_requirements;
   f.bind_buffer = bind;
   f.bind_image = bind_image;
   vulkan->heap_ready = vk_heap_init(&vulkan->heap, VK_NULL_HANDLE, &vulkan->memory, 64, &f, 1024 * 1024) != 0;
   return vulkan->heap_ready;
}

/* The pieces of a frame, one after the other. Each is filled, so that one that overlaps is seen at the end. */
static void run_frame(vk_push_pool_t *p, const u32 *sizes, int count)
{
   u8 *pieces[32];
   u32 used = 0;
   int i;
   u32 n;

   for (i = 0; i < count; i++)
   {
      VkBuffer buffer = VK_NULL_HANDLE;
      u32 offset = 1;

      pieces[i] = vk_push_alloc(p, sizes[i], 16, &buffer, &offset);
      CHECK(pieces[i] && buffer, "there is memory");
      if (!pieces[i] || !buffer)
         return;
      CHECK(offset % 16 == 0, "it is aligned");
      CHECK((VkDeviceSize)offset + sizes[i] + SLACK <= buffers[index_of(buffer)], "it and the slack are in the buffer");
      memset(pieces[i], i + 1, sizes[i]);
      used += sizes[i];
   }
   for (i = 0; i < count; i++)
      for (n = 0; n < sizes[i]; n++)
         if (pieces[i][n] != i + 1)
         {
            CHECK(false, "nothing else is written there");
            return;
         }
   CHECK(vk_push_used(p) >= used, "what was used is counted");
}

int main(void)
{
   /* Just below a power of two, with the slack just above it, and exactly that */
   static const u32 sizes[] = {
      16, 4000, 2 * BLOCK - SLACK, 2 * BLOCK - 1, 2 * BLOCK, 100, 4 * BLOCK - 32, BLOCK - SLACK, BLOCK - SLACK + 1, 0, BLOCK, 7
   };
   static VulkanContext vulkan;
   vk_push_pool_t pool;
   u32 made;
   int frame, i;

   if (!start(&vulkan))
   {
      printf("FAIL: no heap\n");
      return 1;
   }
   vulkan.frames = VULKAN_FRAMES;
   vk_push_init(&pool, &vulkan, "test", BLOCK, SLACK, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);

   for (frame = 0; frame < WARM_UP; frame++)
   {
      vulkan.frame = frame % VULKAN_FRAMES;
      vk_push_begin_frame(&pool);
      run_frame(&pool, sizes, sizeof(sizes) / sizeof(sizes[0]));
   }
   made = buffer_count;
   for (i = 0; i < 200; i++, frame++)
   {
      vulkan.frame = frame % VULKAN_FRAMES;
      vk_push_begin_frame(&pool);
      run_frame(&pool, sizes, sizeof(sizes) / sizeof(sizes[0]));
   }
   CHECK(buffer_count == made, "the same frame again makes no more blocks");

   vk_push_free(&pool);
   vulkan_delete_now(&vulkan);
   vk_heap_shutdown(&vulkan.heap);
   CHECK(live_memory == 0, "all memory is freed");
   printf("vkpushtest: %s (%u blocks)\n", failures ? "FAIL" : "ok", (unsigned)made);
   return failures != 0;
}
