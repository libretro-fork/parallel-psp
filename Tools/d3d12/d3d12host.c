/* d3d12host: a headless libretro frontend with a Direct3D 12 hardware context,
 * for running the core's Direct3D 12 backend (Common/GPU/D3D12/psp_d3d12.c)
 * without Windows or a window: Tools/d3d12/d3d12host.sh builds it with MinGW
 * and runs it under wine on vkd3d-proton.
 *
 * It makes the device and queue, offers the Direct3D 12 hardware render
 * interface (version 2 to a core that negotiates it: two sync indices, as a
 * two-buffer swapchain; version 1 otherwise), runs content, and for each dumped
 * frame copies the texture the core handed over - after the core's fence has
 * reached its value, as the interface says - to frame_NNNN.raw (the exact
 * bytes, top row first) and, for an 8-bit format, frame_NNNN.ppm.
 *
 * It also counts what a frontend relies on and a core can get wrong: a frame
 * without a texture, a texture handed over without wait_sync_index before it,
 * the wrong version's hand-over, a fence that never reaches its value.
 *
 * Usage: d3d12host core.dll content frames outdir
 *   D3D12HOST_VARS: semicolon list of key=value core option overrides.
 *   D3D12HOST_DUMP_EVERY: dump every Nth frame (default: the last only).
 *   D3D12HOST_VERSION=1: hand out version 1 whatever the core negotiates.
 *   D3D12HOST_RESET_AT=N: before frame N, context_destroy and context_reset,
 *   as a frontend that rebuilds its video driver.
 *   D3D12HOST_SYSTEM_DIR / D3D12HOST_SAVE_DIR.
 *   D3D12HOST_UPSCALER="rw,rh[,minw,minh,maxw,maxh[,outw,outh]]": offer the
 *   core a frontend temporal upscaler (GET_HW_RENDER_UPSCALER_INTERFACE)
 *   asking for rw x rh frames, by default within a quarter to twice that for
 *   twice that on screen. The motion vectors and the depth a dumped frame
 *   brought are written beside it, each read from the state the core says it
 *   is in (frame_NNNN.mv.raw, frame_NNNN.depth.raw: four bytes a pixel).
 *   D3D12HOST_UPSCALER_AT="frame:rw,rh[,...]": from that frame on, the request
 *   is this one.
 *   D3D12HOST_UPSCALER_LOG: a file with one line per frame of the inputs it
 *   brought, formats by their Vulkan numbers.
 * Test tool only. */
#define COBJMACROS
#include <windows.h>
#include <d3d12.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <libretro.h>
#include <libretro_d3d12.h>
#include "../../libretro/test/expect.h"

#define MAX_VARS 512
static char *var_keys[MAX_VARS], *var_vals[MAX_VARS];
static int n_vars;

static ID3D12Device *device;
static ID3D12CommandQueue *queue;
static ID3D12CommandAllocator *allocator;
static ID3D12GraphicsCommandList *list;
static ID3D12Fence *host_fence;
static UINT64 host_fence_value;
static HANDLE host_event;

static struct retro_hw_render_callback hw_render;
static struct retro_hw_render_interface_d3d12 iface;
static int context_live;
static unsigned av_max_width, av_max_height;
static char sysdir[512] = ".", savedir[512] = ".";

/* The frame in hand */
static ID3D12Resource *frame_texture;
static DXGI_FORMAT frame_format;
static ID3D12Fence *frame_fence;
static UINT64 frame_fence_value;
static int frame_have_texture;
static unsigned frame_width, frame_height;
static int frame_new;

static unsigned sync_index;
static unsigned offered_version = RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2, negotiated_version = RETRO_HW_RENDER_INTERFACE_D3D12_VERSION;
static int waited_this_frame;
/* How long a frame that must show a picture is run again for one: by the
 * clock, since a core that has nothing yet returns at once. */
#define RERUN_MS 60000
static long n_boot, boot_frames, boot_dupes;
static long n_frames, n_dupes, n_no_texture, n_no_wait, n_fence_timeout, n_resets, n_wrong_version;
/* Of the frame dumped last: how many of its pixels are not black. */
static unsigned long lit_pixels, lit_of;
static int expect_wrong;

/* The temporal upscaler offered */
static struct retro_hw_render_upscaler_interface up_iface;
static struct retro_hw_upscaler_request up_req;
static struct retro_hw_upscaler_inputs up_inputs;
static int up_on, up_announced, up_have_inputs, up_dumpable, handed_this_frame;
static long up_frames, n_up_late, n_up_bad, cur_frame;
static FILE *up_log;

static bool up_get_request(void *h, struct retro_hw_upscaler_request *r)
{
   (void)h;
   *r = up_req;
   return true;
}

static void up_set_inputs(void *h, const struct retro_hw_upscaler_inputs *in)
{
   (void)h;
   /* the inputs come before the frame's texture */
   if (handed_this_frame)
      n_up_late++;
   up_have_inputs = in != NULL;
   if (in)
      up_inputs = *in;
}

static int up_parse_request(const char *e, struct retro_hw_upscaler_request *req)
{
   unsigned v[8];
   int n = sscanf(e, "%u,%u,%u,%u,%u,%u,%u,%u", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
   if (n < 2)
      return 0;
   if (n < 6)
   {
      v[2] = v[0] / 4; v[3] = v[1] / 4;
      v[4] = v[0] * 2; v[5] = v[1] * 2;
   }
   if (n < 8)
   {
      v[6] = v[0] * 2; v[7] = v[1] * 2;
   }
   memset(req, 0, sizeof(*req));
   req->render_width = v[0]; req->render_height = v[1];
   req->min_render_width = v[2]; req->min_render_height = v[3];
   req->max_render_width = v[4]; req->max_render_height = v[5];
   req->output_width = v[6]; req->output_height = v[7];
   return 1;
}

static void up_init(void)
{
   const char *e = getenv("D3D12HOST_UPSCALER");
   if (!e || !up_parse_request(e, &up_req))
      return;
   up_iface.interface_version = RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION;
   up_iface.handle = &up_iface;
   up_iface.get_request = up_get_request;
   up_iface.set_inputs = up_set_inputs;
   up_on = 1;
   if ((e = getenv("D3D12HOST_UPSCALER_LOG")))
      up_log = fopen(e, "wb");
}

/* D3D12HOST_UPSCALER_AT: the request changes at its frame */
static void up_request_at(long frame)
{
   const char *at = getenv("D3D12HOST_UPSCALER_AT");
   const char *colon;
   if (!up_on || !at || !(colon = strchr(at, ':')) || atol(at) != frame)
      return;
   if (up_parse_request(colon + 1, &up_req))
      fprintf(stderr, "[d3d12host] frame %ld: the upscaler asks for %ux%u\n", frame,
            up_req.render_width, up_req.render_height);
}

/* A DXGI format as the VkFormat a Vulkan host's log has for it */
static unsigned up_log_format(unsigned dxgi)
{
   switch (dxgi)
   {
      case DXGI_FORMAT_R16G16_FLOAT:      return 83;  /* VK_FORMAT_R16G16_SFLOAT */
      case DXGI_FORMAT_R32G32_FLOAT:      return 103; /* VK_FORMAT_R32G32_SFLOAT */
      case DXGI_FORMAT_D32_FLOAT:         return 126; /* VK_FORMAT_D32_SFLOAT */
      case DXGI_FORMAT_D16_UNORM:         return 124; /* VK_FORMAT_D16_UNORM */
      case DXGI_FORMAT_D24_UNORM_S8_UINT: return 129; /* VK_FORMAT_D24_UNORM_S8_UINT */
      case DXGI_FORMAT_R8_UNORM:          return 9;   /* VK_FORMAT_R8_UNORM */
      case DXGI_FORMAT_R8G8B8A8_UNORM:    return 37;  /* VK_FORMAT_R8G8B8A8_UNORM */
      case DXGI_FORMAT_B8G8R8A8_UNORM:    return 44;  /* VK_FORMAT_B8G8R8A8_UNORM */
      default: break;
   }
   return 0;
}

/* What the frame brought the upscaler: a line of the log. */
static void up_frame(unsigned w, unsigned h, int shown)
{
   if (up_have_inputs && shown)
   {
      const struct retro_hw_upscaler_image *mv = &up_inputs.motion_vectors, *z = &up_inputs.depth;
      /* both are required, of the picture's size */
      if (!mv->image || !z->image || mv->width != w || mv->height != h || z->width != w || z->height != h)
         n_up_bad++;
   }
   if (up_log)
   {
      if (up_have_inputs)
         fprintf(up_log, "%ld %ux%u jitter %.6f %.6f flags %u mv %ux%u fmt %u depth %ux%u fmt %u mask %ux%u fmt %u color fmt %u\n",
               cur_frame, w, h, up_inputs.jitter_x, up_inputs.jitter_y, up_inputs.flags,
               up_inputs.motion_vectors.width, up_inputs.motion_vectors.height,
               up_log_format(up_inputs.motion_vectors.format),
               up_inputs.depth.width, up_inputs.depth.height, up_log_format(up_inputs.depth.format),
               up_inputs.transparency_mask.width, up_inputs.transparency_mask.height,
               up_log_format(up_inputs.transparency_mask.format), up_log_format((unsigned)frame_format));
      else
         fprintf(up_log, "%ld %ux%u none\n", cur_frame, w, h);
      fflush(up_log);
   }
   if (up_have_inputs)
      up_frames++;
   /* the inputs stay valid as long as the frame's texture */
   up_dumpable    = up_have_inputs;
   up_have_inputs = 0;
}

static void host_log(enum retro_log_level level, const char *fmt, ...)
{
   va_list ap;
   (void)level;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}

static const char *find_var(const char *key)
{
   int i;
   for (i = 0; i < n_vars; i++)
      if (!strcmp(var_keys[i], key))
         return var_vals[i];
   return NULL;
}

static void add_var(const char *key, const char *val)
{
   int i;
   for (i = 0; i < n_vars; i++)
      if (!strcmp(var_keys[i], key))
      {
         free(var_vals[i]);
         var_vals[i] = _strdup(val);
         return;
      }
   if (n_vars < MAX_VARS)
   {
      var_keys[n_vars] = _strdup(key);
      var_vals[n_vars] = _strdup(val);
      n_vars++;
   }
}

/* ---- the interface ---- */

static unsigned if_get_sync_index(void *handle) { (void)handle; return sync_index; }
static unsigned if_get_sync_index_mask(void *handle) { (void)handle; return 3; }

/* The host reads a frame back before it runs the next, so it is never
 * still using a texture here; the call is only counted. */
static void if_wait_sync_index(void *handle) { (void)handle; waited_this_frame = 1; }

static void if_set_texture(void *handle, ID3D12Resource *texture, DXGI_FORMAT format)
{
   (void)handle;
   if (iface.interface_version != RETRO_HW_RENDER_INTERFACE_D3D12_VERSION)
   {
      fprintf(stderr, "[d3d12host] the core used the version 1 hand-over on version 2\n");
      n_wrong_version++;
   }
   /* complete once what the core has submitted has run: the host waits for
    * the queue before it reads */
   frame_texture      = texture;
   frame_format       = format;
   frame_fence        = NULL;
   frame_fence_value  = 0;
   frame_have_texture = 1;
   handed_this_frame  = 1;
}

static void if_set_texture_fenced(void *handle, ID3D12Resource *texture,
      DXGI_FORMAT format, ID3D12Fence *fence, UINT64 value)
{
   (void)handle;
   if (iface.interface_version < RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2)
      n_wrong_version++;
   if (!waited_this_frame)
      n_no_wait++;
   frame_texture      = texture;
   frame_format       = format;
   frame_fence        = fence;
   frame_fence_value  = value;
   frame_have_texture = 1;
   handed_this_frame  = 1;
}

static void host_wait_queue(void)
{
   host_fence_value++;
   ID3D12CommandQueue_Signal(queue, host_fence, host_fence_value);
   if (ID3D12Fence_GetCompletedValue(host_fence) < host_fence_value)
   {
      ID3D12Fence_SetEventOnCompletion(host_fence, host_fence_value, host_event);
      WaitForSingleObject(host_event, INFINITE);
   }
}

static void host_reinit_context(void)
{
   host_wait_queue();
   hw_render.context_destroy();
   frame_have_texture = 0;
   frame_texture = NULL;
   hw_render.context_reset();
   n_resets++;
}

static bool RETRO_CALLCONV env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = host_log;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
         *(const char **)data = sysdir;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = savedir;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool *)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
         *(unsigned *)data = RETRO_HW_CONTEXT_D3D12;
         return true;
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
      {
         const struct retro_core_options_v2 *o2 =
            (cmd == RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL)
            ? ((const struct retro_core_options_v2_intl *)data)->us
            : (const struct retro_core_options_v2 *)data;
         const struct retro_core_option_v2_definition *d;
         if (!o2)
            return true;
         for (d = o2->definitions; d && d->key; d++)
            if (d->default_value && !find_var(d->key))
               add_var(d->key, d->default_value);
         return true;
      }
      case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
         *(unsigned *)data = 2;
         return true;
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
      {
         /* As RetroArch: a new maximum size reinitialises the video
          * driver, the core's context destroyed and reset. */
         struct retro_system_av_info *info = (struct retro_system_av_info *)data;
         bool reinit = info->geometry.max_width != av_max_width
               || info->geometry.max_height != av_max_height;
         av_max_width  = info->geometry.max_width;
         av_max_height = info->geometry.max_height;
         if (reinit && context_live && hw_render.context_destroy && hw_render.context_reset)
            host_reinit_context();
         return true;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *var = (struct retro_variable *)data;
         var->value = find_var(var->key);
         return var->value != NULL;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = false;
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
      {
         struct retro_hw_render_callback *cb = (struct retro_hw_render_callback *)data;
         if (cb->context_type != RETRO_HW_CONTEXT_D3D12)
            return false;
         hw_render = *cb;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT:
      {
         struct retro_hw_render_context_negotiation_interface *probe =
            (struct retro_hw_render_context_negotiation_interface *)data;
         if (probe->interface_type != RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12)
            return false;
         probe->interface_version = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12_VERSION;
         return true;
      }
      case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:
      {
         const struct retro_hw_render_context_negotiation_interface_d3d12 *n =
            (const struct retro_hw_render_context_negotiation_interface_d3d12 *)data;
         if (!n || n->interface_type != RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12)
            return false;
         negotiated_version = n->max_render_interface_version;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         if (!context_live)
            return false;
         /* min(what the core can use, what this frontend implements) */
         iface.interface_version = negotiated_version < offered_version ? negotiated_version : offered_version;
         if (iface.interface_version < RETRO_HW_RENDER_INTERFACE_D3D12_VERSION)
            iface.interface_version = RETRO_HW_RENDER_INTERFACE_D3D12_VERSION;
         *(const struct retro_hw_render_interface_d3d12 **)data = &iface;
         return true;
      case RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE:
         if (!up_on)
            return false;
         /* before there is a context: a frontend readies its upscaler */
         if (!context_live)
         {
            up_announced++;
            return false;
         }
         *(const struct retro_hw_render_upscaler_interface **)data = &up_iface;
         return true;
      default:
         return false;
   }
}

static void RETRO_CALLCONV video_cb(const void *data, unsigned width, unsigned height, size_t pitch)
{
   (void)pitch;
   n_frames++;
   if (up_on)
      up_frame(width, height, data == RETRO_HW_FRAME_BUFFER_VALID);
   if (!data)
   {
      n_dupes++;
      return;
   }
   if (data != RETRO_HW_FRAME_BUFFER_VALID || !frame_have_texture)
   {
      n_no_texture++;
      return;
   }
   frame_width  = width;
   frame_height = height;
   frame_new    = 1;
}

static void RETRO_CALLCONV input_poll_cb(void) { }
static int16_t RETRO_CALLCONV input_state_cb(unsigned port, unsigned dev, unsigned index, unsigned id)
{
   (void)port; (void)dev; (void)index; (void)id;
   return 0;
}
static void RETRO_CALLCONV audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t RETRO_CALLCONV audio_batch_cb(const int16_t *d, size_t frames) { (void)d; return frames; }

static unsigned format_bytes(DXGI_FORMAT f)
{
   switch (f)
   {
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
      case DXGI_FORMAT_R10G10B10A2_UNORM:
         return 4;
      case DXGI_FORMAT_R16G16B16A16_FLOAT:
      case DXGI_FORMAT_R16G16B16A16_UNORM:
         return 8;
      default:
         return 0;
   }
}

/* An image the frame brought the upscaler, read from the state the core says
 * it is in and put back: four bytes a pixel, top row first. A depth texture's
 * depth is its plane 0. */
static void dump_input(const char *outdir, long number, const char *name, const struct retro_hw_upscaler_image *img)
{
   ID3D12Resource *texture = (ID3D12Resource *)(uintptr_t)img->image;
   D3D12_RESOURCE_DESC desc;
   D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
   D3D12_HEAP_PROPERTIES hp;
   D3D12_RESOURCE_DESC bd;
   D3D12_RESOURCE_BARRIER b;
   D3D12_TEXTURE_COPY_LOCATION src, dst;
   D3D12_RANGE range;
   ID3D12Resource *buf = NULL;
   ID3D12CommandList *lists[1];
   UINT64 total = 0, row_size = 0;
   UINT rows = 0;
   unsigned y;
   uint8_t *map = NULL;
   char path[700];
   FILE *f;
   typedef void (STDMETHODCALLTYPE *get_desc_t)(ID3D12Resource *, D3D12_RESOURCE_DESC *);

   if (!texture)
      return;
   ((get_desc_t)texture->lpVtbl->GetDesc)(texture, &desc);
   ID3D12Device_GetCopyableFootprints(device, &desc, 0, 1, 0, &fp, &rows, &row_size, &total);
   if (desc.Width != img->width || desc.Height != img->height || row_size < (UINT64)desc.Width * 4)
   {
      fprintf(stderr, "[d3d12host] the %s image is %ux%u, format %d, said to be %ux%u\n", name,
            (unsigned)desc.Width, (unsigned)desc.Height, (int)desc.Format, img->width, img->height);
      n_up_bad++;
      return;
   }
   memset(&hp, 0, sizeof(hp));
   hp.Type = D3D12_HEAP_TYPE_READBACK;
   memset(&bd, 0, sizeof(bd));
   bd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
   bd.Width            = total;
   bd.Height           = 1;
   bd.DepthOrArraySize = 1;
   bd.MipLevels        = 1;
   bd.SampleDesc.Count = 1;
   bd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   if (FAILED(ID3D12Device_CreateCommittedResource(device, &hp, D3D12_HEAP_FLAG_NONE, &bd,
               D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&buf)))
      return;
   ID3D12CommandAllocator_Reset(allocator);
   ID3D12GraphicsCommandList_Reset(list, allocator, NULL);
   memset(&b, 0, sizeof(b));
   b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
   b.Transition.pResource   = texture;
   b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
   b.Transition.StateBefore = (D3D12_RESOURCE_STATES)img->state;
   b.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
   ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
   memset(&src, 0, sizeof(src));
   memset(&dst, 0, sizeof(dst));
   src.pResource        = texture;
   src.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   dst.pResource        = buf;
   dst.Type             = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   dst.PlacedFootprint  = fp;
   ID3D12GraphicsCommandList_CopyTextureRegion(list, &dst, 0, 0, 0, &src, NULL);
   b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
   b.Transition.StateAfter  = (D3D12_RESOURCE_STATES)img->state;
   ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
   ID3D12GraphicsCommandList_Close(list);
   lists[0] = (ID3D12CommandList *)list;
   ID3D12CommandQueue_ExecuteCommandLists(queue, 1, lists);
   host_wait_queue();
   range.Begin = 0;
   range.End   = (SIZE_T)total;
   if (SUCCEEDED(ID3D12Resource_Map(buf, 0, &range, (void **)&map)) && map)
   {
      snprintf(path, sizeof(path), "%s/frame_%04ld.%s.raw", outdir, number, name);
      f = fopen(path, "wb");
      if (f)
      {
         for (y = 0; y < desc.Height; y++)
            fwrite(map + fp.Offset + (size_t)y * fp.Footprint.RowPitch, 1, (size_t)desc.Width * 4, f);
         fclose(f);
      }
      range.End = 0;
      ID3D12Resource_Unmap(buf, 0, &range);
   }
   ID3D12Resource_Release(buf);
}

/* The frame in hand, copied out once the core's fence says it is whole.
 * The texture is in the interface's required_state and is put back. */
static int dump_frame(const char *outdir, long number)
{
   D3D12_RESOURCE_DESC desc;
   D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
   D3D12_HEAP_PROPERTIES hp;
   D3D12_RESOURCE_DESC bd;
   D3D12_RESOURCE_BARRIER b;
   D3D12_TEXTURE_COPY_LOCATION src, dst;
   D3D12_RANGE range;
   ID3D12Resource *buf = NULL;
   ID3D12CommandList *lists[1];
   UINT64 total = 0;
   UINT rows = 0;
   UINT64 row_size = 0;
   unsigned bpp, y;
   uint8_t *map = NULL;
   char path[700];
   FILE *f;
   typedef void (STDMETHODCALLTYPE *get_desc_t)(ID3D12Resource *, D3D12_RESOURCE_DESC *);

   if (frame_fence && ID3D12Fence_GetCompletedValue(frame_fence) < frame_fence_value)
   {
      ID3D12Fence_SetEventOnCompletion(frame_fence, frame_fence_value, host_event);
      if (WaitForSingleObject(host_event, 20000) != WAIT_OBJECT_0)
      {
         n_fence_timeout++;
         return 0;
      }
   }
   if (!frame_fence)
      host_wait_queue();
   ((get_desc_t)frame_texture->lpVtbl->GetDesc)(frame_texture, &desc);
   bpp = format_bytes(desc.Format);
   if (!bpp)
   {
      fprintf(stderr, "[d3d12host] frame format %d is not one the host reads\n", (int)desc.Format);
      return 0;
   }
   ID3D12Device_GetCopyableFootprints(device, &desc, 0, 1, 0, &fp, &rows, &row_size, &total);

   memset(&hp, 0, sizeof(hp));
   hp.Type = D3D12_HEAP_TYPE_READBACK;
   memset(&bd, 0, sizeof(bd));
   bd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
   bd.Width            = total;
   bd.Height           = 1;
   bd.DepthOrArraySize = 1;
   bd.MipLevels        = 1;
   bd.SampleDesc.Count = 1;
   bd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   if (FAILED(ID3D12Device_CreateCommittedResource(device, &hp, D3D12_HEAP_FLAG_NONE, &bd,
               D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&buf)))
      return 0;

   ID3D12CommandAllocator_Reset(allocator);
   ID3D12GraphicsCommandList_Reset(list, allocator, NULL);
   memset(&b, 0, sizeof(b));
   b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
   b.Transition.pResource   = frame_texture;
   b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
   b.Transition.StateBefore = iface.required_state;
   b.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
   ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
   memset(&src, 0, sizeof(src));
   memset(&dst, 0, sizeof(dst));
   src.pResource        = frame_texture;
   src.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   dst.pResource        = buf;
   dst.Type             = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   dst.PlacedFootprint  = fp;
   ID3D12GraphicsCommandList_CopyTextureRegion(list, &dst, 0, 0, 0, &src, NULL);
   b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
   b.Transition.StateAfter  = iface.required_state;
   ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
   ID3D12GraphicsCommandList_Close(list);
   lists[0] = (ID3D12CommandList *)list;
   ID3D12CommandQueue_ExecuteCommandLists(queue, 1, lists);
   host_wait_queue();

   range.Begin = 0;
   range.End   = (SIZE_T)total;
   if (FAILED(ID3D12Resource_Map(buf, 0, &range, (void **)&map)) || !map)
   {
      ID3D12Resource_Release(buf);
      return 0;
   }
   snprintf(path, sizeof(path), "%s/frame_%04ld.raw", outdir, number);
   f = fopen(path, "wb");
   if (f)
   {
      for (y = 0; y < desc.Height; y++)
         fwrite(map + fp.Offset + (size_t)y * fp.Footprint.RowPitch, 1, (size_t)desc.Width * bpp, f);
      fclose(f);
   }
   if (bpp == 4 && desc.Format != DXGI_FORMAT_R10G10B10A2_UNORM)
   {
      int bgr = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
      snprintf(path, sizeof(path), "%s/frame_%04ld.ppm", outdir, number);
      f = fopen(path, "wb");
      if (f)
      {
         unsigned x;
         /* D3D12HOST_PIXELS: pixels the frame dumped last must have (libretro/test/expect.h) */
         if (getenv("D3D12HOST_PIXELS"))
            expect_wrong = expect_pixels(getenv("D3D12HOST_PIXELS"), map + fp.Offset, (unsigned)desc.Width,
                  (unsigned)desc.Height, fp.Footprint.RowPitch, bgr, 0, 1);
         lit_pixels = 0;
         lit_of = (unsigned long)desc.Width * desc.Height;
         fprintf(f, "P6\n%u %u\n255\n", (unsigned)desc.Width, (unsigned)desc.Height);
         for (y = 0; y < desc.Height; y++)
         {
            const uint8_t *row = map + fp.Offset + (size_t)y * fp.Footprint.RowPitch;
            for (x = 0; x < desc.Width; x++)
            {
               uint8_t px[3];
               px[0] = row[x * 4 + (bgr ? 2 : 0)];
               px[1] = row[x * 4 + 1];
               px[2] = row[x * 4 + (bgr ? 0 : 2)];
               if (px[0] | px[1] | px[2])
                  lit_pixels++;
               fwrite(px, 1, 3, f);
            }
         }
         fclose(f);
      }
   }
   fprintf(stderr, "[d3d12host] frame %ld: %ux%u texture, format %d, shown %ux%u\n", number,
         (unsigned)desc.Width, (unsigned)desc.Height, (int)desc.Format, frame_width, frame_height);
   range.End = 0;
   ID3D12Resource_Unmap(buf, 0, &range);
   ID3D12Resource_Release(buf);
   /* (the fence that covers the frame covers what it brought) */
   if (up_dumpable)
   {
      dump_input(outdir, number, "mv", &up_inputs.motion_vectors);
      dump_input(outdir, number, "depth", &up_inputs.depth);
   }
   return 1;
}

int main(int argc, char **argv)
{
   HMODULE core;
   D3D12_COMMAND_QUEUE_DESC qd;
   struct retro_game_info info;
   struct retro_system_av_info av;
   const char *outdir;
   long frames, i, dump_every = 0, dumped = 0, reset_at = 0, ticks = 0, n_again = 0;
   const char *e;

   if (argc < 5)
   {
      fprintf(stderr, "usage: %s core.dll content frames outdir\n", argv[0]);
      return 2;
   }
   frames = atol(argv[3]);
   outdir = argv[4];
   if ((e = getenv("D3D12HOST_DUMP_EVERY")))
      dump_every = atol(e);
   if ((e = getenv("D3D12HOST_SYSTEM_DIR")))
      snprintf(sysdir, sizeof(sysdir), "%s", e);
   if ((e = getenv("D3D12HOST_SAVE_DIR")))
      snprintf(savedir, sizeof(savedir), "%s", e);
   CreateDirectoryA(outdir, NULL);

   if ((e = getenv("D3D12HOST_RESET_AT")))
      reset_at = atol(e);
   up_init();
   if ((e = getenv("D3D12HOST_VERSION")) && atoi(e) == 1)
      offered_version = RETRO_HW_RENDER_INTERFACE_D3D12_VERSION;
   if ((e = getenv("D3D12HOST_VARS")))
   {
      char *dup = _strdup(e), *tok = strtok(dup, ";");
      while (tok)
      {
         char *eq = strchr(tok, '=');
         if (eq)
         {
            *eq = 0;
            add_var(tok, eq + 1);
         }
         tok = strtok(NULL, ";");
      }
   }

   if (FAILED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device)))
   {
      fprintf(stderr, "[d3d12host] no D3D12 device\n");
      return 2;
   }
   memset(&qd, 0, sizeof(qd));
   qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
   if (FAILED(ID3D12Device_CreateCommandQueue(device, &qd, &IID_ID3D12CommandQueue, (void **)&queue)) ||
         FAILED(ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT,
               &IID_ID3D12CommandAllocator, (void **)&allocator)) ||
         FAILED(ID3D12Device_CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator,
               NULL, &IID_ID3D12GraphicsCommandList, (void **)&list)) ||
         FAILED(ID3D12Device_CreateFence(device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence,
               (void **)&host_fence)))
   {
      fprintf(stderr, "[d3d12host] could not set the device up\n");
      return 2;
   }
   ID3D12GraphicsCommandList_Close(list);
   host_event = CreateEventA(NULL, FALSE, FALSE, NULL);

   memset(&iface, 0, sizeof(iface));
   iface.interface_type      = RETRO_HW_RENDER_INTERFACE_D3D12;
   iface.interface_version   = RETRO_HW_RENDER_INTERFACE_D3D12_VERSION;
   iface.handle              = &iface;
   iface.device              = device;
   iface.queue               = queue;
   iface.required_state      = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
   iface.set_texture         = if_set_texture;
   iface.get_sync_index      = if_get_sync_index;
   iface.get_sync_index_mask = if_get_sync_index_mask;
   iface.wait_sync_index     = if_wait_sync_index;
   iface.set_texture_fenced  = if_set_texture_fenced;

   core = LoadLibraryA(argv[1]);
   if (!core)
   {
      fprintf(stderr, "[d3d12host] could not load %s (%lu)\n", argv[1], GetLastError());
      return 2;
   }
#define SYM(ret, name, args) ret (RETRO_CALLCONV *name) args = \
      (ret (RETRO_CALLCONV *) args)GetProcAddress(core, #name)
   {
      SYM(void, retro_set_environment, (retro_environment_t));
      SYM(void, retro_init, (void));
      SYM(void, retro_set_video_refresh, (retro_video_refresh_t));
      SYM(void, retro_set_input_poll, (retro_input_poll_t));
      SYM(void, retro_set_input_state, (retro_input_state_t));
      SYM(void, retro_set_audio_sample, (retro_audio_sample_t));
      SYM(void, retro_set_audio_sample_batch, (retro_audio_sample_batch_t));
      SYM(bool, retro_load_game, (const struct retro_game_info *));
      SYM(void, retro_get_system_av_info, (struct retro_system_av_info *));
      SYM(void, retro_run, (void));
      SYM(void, retro_unload_game, (void));
      SYM(void, retro_deinit, (void));

      retro_set_environment(env_cb);
      retro_init();
      retro_set_video_refresh(video_cb);
      retro_set_input_poll(input_poll_cb);
      retro_set_input_state(input_state_cb);
      retro_set_audio_sample(audio_cb);
      retro_set_audio_sample_batch(audio_batch_cb);

      memset(&info, 0, sizeof(info));
      info.path = argv[2];
      if (!retro_load_game(&info))
      {
         fprintf(stderr, "[d3d12host] retro_load_game failed\n");
         return 3;
      }
      if (hw_render.context_type != RETRO_HW_CONTEXT_D3D12)
      {
         fprintf(stderr, "[d3d12host] the core did not ask for a D3D12 context\n");
         return 3;
      }
      retro_get_system_av_info(&av);
      av_max_width  = av.geometry.max_width;
      av_max_height = av.geometry.max_height;
      context_live  = 1;
      hw_render.context_reset();

      /* The core boots on a thread of its own and hands nothing over until it
       * has: the frames are counted from the first picture, however long that
       * takes on a busy machine, and not from the first retro_run. */
      {
         DWORD start = GetTickCount();
         do
         {
            sync_index        = (unsigned)(ticks++ & 1);
            waited_this_frame = 0;
            handed_this_frame = 0;
            frame_new         = 0;
            up_dumpable       = 0;
            retro_run();
            if (!frame_new)
            {
               n_boot++;
               Sleep(1);
            }
         } while (!frame_new && GetTickCount() - start < RERUN_MS);
         boot_frames = n_frames;
         boot_dupes  = n_dupes;
      }

      for (i = 0; i < frames; i++)
      {
         int want = (dump_every && !((i + 1) % dump_every)) || i + 1 == frames;
         long again = 0;
         DWORD start = GetTickCount();
         if (reset_at && i + 1 == reset_at)
            host_reinit_context();
         cur_frame = i + 1;
         up_request_at(cur_frame);
         /* A frame to dump that the core did not hand over (its draws wait
          * for a pipeline state) is run again until one is. */
         do
         {
            sync_index        = (unsigned)(ticks++ & 1);
            waited_this_frame = 0;
            handed_this_frame = 0;
            frame_new         = 0;
            up_dumpable       = 0;
            retro_run();
            /* (a frontend is paced: a run that shows nothing new is not followed at once) */
            if (!frame_new)
               Sleep(1);
            if (want && !frame_new)
               again++;
         } while (want && !frame_new && GetTickCount() - start < RERUN_MS);
         n_again += again;
         if (frame_new && want)
            dumped += dump_frame(outdir, i + 1);
      }

      host_wait_queue();
      hw_render.context_destroy();
      context_live = 0;
      retro_unload_game();
      retro_deinit();
   }
   fprintf(stderr, "[d3d12host] frames %ld, dupes %ld, dumped %ld, context resets %ld, run again for a picture %ld\n",
         n_frames - boot_frames, n_dupes - boot_dupes, dumped, n_resets, n_again);
   if (n_boot)
      fprintf(stderr, "[d3d12host] %ld runs before the first picture\n", n_boot);
   fprintf(stderr, "[d3d12host] interface version %u; contract: no texture %ld, no wait before hand-over %ld, "
         "wrong version's hand-over %ld, fence timeouts %ld\n",
         iface.interface_version, n_no_texture, n_no_wait, n_wrong_version, n_fence_timeout);
   if (up_on)
      fprintf(stderr, "[d3d12host] upscaler: asked for before the context %d, frames with inputs %ld; "
            "contract: inputs after the texture %ld, missing or of another size %ld\n",
            up_announced, up_frames, n_up_late, n_up_bad);
   if (up_log)
      fclose(up_log);
   {
      /* D3D12HOST_MIN_LIT=<percent>: a frame dumped last that shows less fails the run */
      const char *min_lit = getenv("D3D12HOST_MIN_LIT");
      fprintf(stderr, "[d3d12host] last frame dumped: %lu of %lu pixels lit\n", lit_pixels, lit_of);
      if (min_lit && lit_pixels * 100 < (unsigned long)atoi(min_lit) * lit_of)
      {
         fprintf(stderr, "[d3d12host] FAIL: less than %s%% of the picture is lit\n", min_lit);
         return 1;
      }
      if (expect_wrong)
      {
         fprintf(stderr, "[d3d12host] FAIL: %d of the expected pixels are not in the last frame dumped\n", expect_wrong);
         return 1;
      }
   }
   return (n_no_texture || n_no_wait || n_wrong_version || n_fence_timeout || n_up_late || n_up_bad || !dumped) ? 1 : 0;
}
