/* core_test: the Direct3D 12 device core (Common/GPU/D3D12/psp_d3d12.h) by
 * itself, on a device and queue made here: texels uploaded and read back, a
 * copy between textures, clears of colour, depth and stencil read back, buffers,
 * the frame handed over with both versions of the libretro interface, and a
 * teardown that leaves nothing of the core's on the device. Exits 1 on a
 * difference.
 *
 * Windows (MinGW); Tools/d3d12/core_test.sh builds and runs it under wine on
 * vkd3d-proton. C89. Test tool only. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <stdio.h>
#include <string.h>

#include <libretro.h>
#include <libretro_d3d12.h>

#include "Common/GPU/D3D12/psp_d3d12.h"

#define W 96
#define H 40

static unsigned failures, handed_v1, handed_v2, waits;
static ID3D12Resource *handed;

static void check(int ok, const char *what)
{
   if (!ok)
   {
      printf("FAILED: %s\n", what);
      failures++;
   }
}

static void core_log(void *user, int level, const char *text)
{
   (void)user;
   printf("[core %d] %s\n", level, text);
}

static void if_set_texture(void *handle, ID3D12Resource *texture, DXGI_FORMAT format)
{
   (void)handle; (void)format;
   handed = texture;
   handed_v1++;
}
static unsigned if_sync_index(void *handle) { (void)handle; return 1; }
static unsigned if_sync_mask(void *handle) { (void)handle; return 3; }
static void if_wait(void *handle) { (void)handle; waits++; }
static void if_set_texture_fenced(void *handle, ID3D12Resource *texture, DXGI_FORMAT format, ID3D12Fence *fence, UINT64 value)
{
   (void)handle; (void)format;
   handed = texture;
   check(fence != NULL && value != 0, "a fence with the frame");
   handed_v2++;
}

static void run(ID3D12Device *device, ID3D12CommandQueue *queue, unsigned version)
{
   static uint32_t source[W * H], result[W * H];
   static uint8_t stencil[W * H];
   static const float red[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
   static const uint8_t bytes[64] = { 1, 2, 3 };
   struct retro_hw_render_interface_d3d12 iface;
   pd3d12_texture_desc_t desc;
   pd3d12_texture_t *plain, *target, *depth;
   pd3d12_buffer_t *fixed, *dynamic;
   pd3d12_t *d;
   unsigned i, w, h;

   memset(&iface, 0, sizeof(iface));
   iface.interface_type = RETRO_HW_RENDER_INTERFACE_D3D12;
   iface.interface_version = version;
   iface.device = device;
   iface.queue = queue;
   iface.required_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
   iface.set_texture = if_set_texture;
   if (version >= 2)
   {
      iface.get_sync_index = if_sync_index;
      iface.get_sync_index_mask = if_sync_mask;
      iface.wait_sync_index = if_wait;
      iface.set_texture_fenced = if_set_texture_fenced;
   }
   d = pd3d12_create(&iface, core_log, NULL);
   check(d != NULL, "the device core");
   if (d == NULL)
      return;
   check(pd3d12_interface_version(d) == version, "the interface version");

   for (i = 0; i < W * H; i++)
      source[i] = 0xff000000u | (i * 2654435761u >> 8);
   memset(&desc, 0, sizeof(desc));
   desc.width = W;
   desc.height = H;
   desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
   plain = pd3d12_texture_create(d, &desc);
   desc.flags = PD3D12_TEX_RENDER_TARGET;
   target = pd3d12_texture_create(d, &desc);
   desc.flags = PD3D12_TEX_DEPTH;
   desc.format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   depth = pd3d12_texture_create(d, &desc);
   check(plain != NULL && target != NULL && depth != NULL, "textures");
   if (plain == NULL || target == NULL || depth == NULL)
   {
      pd3d12_destroy(d);
      return;
   }

   /* up and back */
   check(pd3d12_texture_upload(d, plain, 0, 0, 0, W, H, source, W * 4), "upload");
   memset(result, 0, sizeof(result));
   check(pd3d12_texture_read(d, plain, 0, 0, 0, W, H, result, W * 4), "read");
   check(!memcmp(source, result, sizeof(source)), "the texels read are the texels uploaded");
   /* a box of it */
   check(pd3d12_texture_read(d, plain, 0, 8, 4, 16, 8, result, 16 * 4), "read of a box");
   for (i = 0; i < 8; i++)
      check(!memcmp(result + i * 16, source + (4 + i) * W + 8, 16 * 4), "the box read");

   /* cleared, then a box copied in */
   pd3d12_bind_target(d, target, depth, PD3D12_CLEAR_COLOR | PD3D12_CLEAR_DEPTH | PD3D12_CLEAR_STENCIL, red, 0.5f, 7);
   pd3d12_target_size(d, &w, &h);
   check(w == W && h == H, "the target's size");
   check(pd3d12_texture_copy(d, target, 32, 8, plain, 0, 0, 16, 8), "copy");
   check(pd3d12_texture_read(d, target, 0, 0, 0, W, H, result, W * 4), "read of a target");
   check(result[0] == 0xff0000ffu && result[W * H - 1] == 0xff0000ffu, "the clear colour");
   for (i = 0; i < 8; i++)
      check(!memcmp(result + (8 + i) * W + 32, source + i * W, 16 * 4), "the box copied");
   check(pd3d12_texture_read(d, depth, 0, 0, 0, W, H, result, W * 4), "read of depth");
   check((result[5] & 0xffffffu) >= 0x7ffffeu && (result[5] & 0xffffffu) <= 0x800001u, "the depth cleared to");
   check(pd3d12_texture_read(d, depth, 1, 4, 4, 8, 8, stencil, 8), "read of stencil");
   check(stencil[0] == 7 && stencil[63] == 7, "the stencil cleared to");

   /* reads that the queue gets to in its turn: of what was there when they began */
   {
      static uint64_t pushed;
      int reads[PD3D12_READS_MAX];
      unsigned pitch, serial;
      const uint8_t *rows;
      bool sent = false;
      void *memory;

      reads[0] = pd3d12_read_start(d, plain, 8, 4, 16, 8);
      check(reads[0] != 0 && !pd3d12_read_done(d, reads[0]), "a read that isn't sent isn't done");
      check(pd3d12_texture_upload(d, plain, 0, 0, 0, W, H, result, W * 4), "upload after it");
      serial = pd3d12_serial(d);
      memory = pd3d12_push(d, 64, 16, &pushed);
      if (memory != NULL)
         memcpy(memory, bytes, sizeof(bytes));
      rows = (const uint8_t *)pd3d12_read_lend(d, reads[0], &pitch, &w, &h, &sent);
      check(rows != NULL && sent && w == 16 && h == 8, "its rows");
      for (i = 0; rows != NULL && i < 8; i++)
         check(!memcmp(rows + i * pitch, source + (4 + i) * W + 8, 16 * 4), "the box as it was");
      check(pd3d12_read_done(d, reads[0]), "done");
      pd3d12_read_end(d, reads[0]);
      check(pd3d12_serial(d) == serial && memory != NULL && !memcmp(memory, bytes, sizeof(bytes)), "what was pushed for the next draw stays");

      /* once it was sent, it doesn't interrupt */
      reads[0] = pd3d12_read_start(d, target, 0, 0, W, H);
      pd3d12_flush(d);
      sent = false;
      rows = (const uint8_t *)pd3d12_read_lend(d, reads[0], &pitch, &w, &h, &sent);
      check(rows != NULL && !sent && rows[0] == 0xff && rows[1] == 0, "a read that was sent");
      pd3d12_read_end(d, reads[0]);

      for (i = 0; i < PD3D12_READS_MAX; i++)
         reads[i] = pd3d12_read_start(d, target, 0, 0, W, H);
      check(reads[PD3D12_READS_MAX - 1] != 0 && pd3d12_read_start(d, target, 0, 0, W, H) == 0, "no more than there is room for");
      for (i = 0; i < PD3D12_READS_MAX; i++)
         pd3d12_read_end(d, reads[i]);
      check(pd3d12_read_start(d, target, 0, 0, W, H) == 0, "none in the place of one that is still written");
      check(pd3d12_texture_read(d, target, 0, 0, 0, W, H, result, W * 4), "a wait for them");
      reads[0] = pd3d12_read_start(d, target, 0, 0, W, H);
      check(reads[0] != 0, "room again");
      pd3d12_read_end(d, reads[0]);
      check(pd3d12_read_start(d, target, W - 1, 0, 2, 1) == 0, "nothing beyond the texture");
   }

   /* buffers take their bytes without a draw to show them */
   fixed = pd3d12_buffer_create(d, sizeof(bytes), 0);
   dynamic = pd3d12_buffer_create(d, sizeof(bytes), PD3D12_BUF_DYNAMIC);
   check(fixed != NULL && dynamic != NULL, "buffers");
   pd3d12_buffer_update(d, fixed, 0, bytes, sizeof(bytes));
   pd3d12_buffer_update(d, dynamic, 8, bytes, 16);

   /* two frames, the second read back */
   check(pd3d12_backbuffer_size(d, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, PD3D12_BACKBUFFER_DEPTH), "backbuffers");
   for (i = 0; i < 2; i++)
   {
      handed = NULL;
      pd3d12_frame_begin(d);
      pd3d12_bind_target(d, NULL, NULL, PD3D12_CLEAR_COLOR | PD3D12_CLEAR_DEPTH, red, 1.0f, 0);
      if (i == 1)
      {
         check(pd3d12_texture_read(d, NULL, 0, 0, 0, W, H, result, W * 4), "read of the backbuffer");
         check(result[W + 1] == 0xff0000ffu, "the backbuffer's clear colour");
      }
      check(pd3d12_frame_end(d), "the frame");
      check(handed != NULL, "a texture handed over");
   }
   check(pd3d12_stats(d)->frames == 2, "two frames counted");

   /* what the renderer of the draws builds on */
   {
      static uint32_t words[16];
      pd3d12_sampler_desc_t sd;
      pd3d12_pipeline_key_t key;
      uint64_t first, second, pushed = 0;
      unsigned serial, lod0, lod1;
      uint8_t *memory;

      words[12] = 7;
      first = pd3d12_spec_block(d, words);
      second = pd3d12_spec_block(d, words);
      check(first != 0 && first == second, "one block for equal specialization words");
      words[12] = 8;
      check(pd3d12_spec_block(d, words) != first, "another block for other words");

      memset(&sd, 0, sizeof(sd));
      sd.address[0] = sd.address[1] = sd.address[2] = 3;
      sd.max_lod = 4.0f;
      lod0 = pd3d12_sampler(d, &sd);
      sd.min_lod = 1.0f;
      sd.lod_bias = 0.5f;
      lod1 = pd3d12_sampler(d, &sd);
      check(lod0 != lod1 && pd3d12_sampler(d, &sd) == lod1, "samplers told apart by their levels");

      pd3d12_bind_texture(d, 2, target);
      check(pd3d12_bound_texture(d, 2) == target, "the texture bound to a parameter");
      pd3d12_bind_texture(d, 2, NULL);
      pd3d12_texture_size(target, &w, &h);
      check(w == W && h == H, "a texture's size");

      /* a list later, what was pushed for the one before can still be read */
      serial = pd3d12_serial(d);
      memory = (uint8_t *)pd3d12_push(d, 64, 16, &pushed);
      check(memory != NULL, "pushed memory");
      if (memory != NULL)
         memcpy(memory, bytes, sizeof(bytes));
      pd3d12_flush(d);
      check(pd3d12_serial(d) != serial, "another list, another serial");
      check(pd3d12_push(d, 64, 16, &pushed) != (void *)memory, "the next list pushes elsewhere");
      check(memory != NULL && !memcmp(memory, bytes, sizeof(bytes)), "the last list's memory still reads");

      check(pd3d12_pipeline_keys(d, &key, 1) == 0, "no pipeline state in the cache");
      memset(&key, 0, sizeof(key));
      check(!pd3d12_pipeline_preload(d, &key, NULL, NULL, 0, NULL, 0), "a key without names is not preloaded");
   }

   pd3d12_buffer_release(d, fixed);
   pd3d12_buffer_release(d, dynamic);
   pd3d12_texture_release(d, plain);
   pd3d12_texture_release(d, target);
   pd3d12_texture_release(d, depth);
   pd3d12_destroy(d);
}

int main(void)
{
   D3D12_COMMAND_QUEUE_DESC qd;
   ID3D12Device *device = NULL;
   ID3D12CommandQueue *queue = NULL;
   ULONG left;
   if (FAILED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device)))
   {
      printf("no Direct3D 12 device\n");
      return 2;
   }
   memset(&qd, 0, sizeof(qd));
   qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
   if (FAILED(ID3D12Device_CreateCommandQueue(device, &qd, &IID_ID3D12CommandQueue, (void **)&queue)))
      return 2;
   run(device, queue, 1);
   run(device, queue, 2);
   check(handed_v1 == 2 && handed_v2 == 2 && waits == 2, "each version's hand-over, with the wait before version 2's");
   ID3D12CommandQueue_Release(queue);
   left = ID3D12Device_Release(device);
   check(left == 0, "nothing of the core's left on the device");
   printf("core_test: %u failures\n", failures);
   return failures ? 1 : 0;
}
