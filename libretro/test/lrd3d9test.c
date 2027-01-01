/* Native D3D9 contract and reset fixture for the libretro core.
 * lrd3d9test.sh builds it, with d3d9sm2.c beside it, and runs it.
 * Usage: lrd3d9test core.dll content frames [ex]
 * LRTEST_SYSTEM and LRTEST_SAVE select isolated frontend directories.
 * LRTEST_SM2 makes the device one of shader model 2.0 (d3d9sm2.c), LRTEST_SM1 one of 1.4,
 * which is to be refused: a failed startup without a drawing context.
 * LRTEST_OPTIONS sets core options ("key=value;..."), LRTEST_PIXELS lists pixels of the
 * last frame (expect.h) and LRTEST_IMAGE names a file for it. LRTEST_PLAIN leaves out
 * the lifecycle changes, and hashes every frame to LRTEST_HASHES if that is set.
 * The frontend offers no working shader compiler, and none is to be loaded: with
 * LRTEST_COMPILER it offers the one in that file, for a core that wants one.
 * LRTEST_BENCH skips readbacks and lifecycle changes, timing after 30 warmup frames.
 * The window stays hidden. Tests three sync slots, state contamination,
 * savestate round trips, a resolution change and a device reset.
 */
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <d3d9.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libretro.h"
#include "libretro_d3d9.h"
#include "d3d9sm2.h"
#include "expect.h"

#define SLOTS 3

static IDirect3D9 *d3d;
static IDirect3DDevice9 *device;
static IDirect3DSurface9 *backbuffer;
static IDirect3DTexture9 *handed;
static IDirect3DTexture9 *retained[SLOTS];
static uint64_t retained_hash[SLOTS], last_hash;
static struct retro_hw_render_callback hw;
static struct retro_hw_render_interface_d3d9 iface;
static D3DPRESENT_PARAMETERS pp;
static unsigned slot;
static int held, errors, videos, lit, waits, resets;
static bool changed = true, update, shutdown_requested, refused, benchmark, plain;
static const char *options, *system_dir, *save_dir;
static const char *resolution = "480x272";
static FILE *hashes;
static uint8_t *image;
static unsigned image_width, image_height;

/* What the core has */
typedef struct core
{
   void (*init)(void);
   void (*deinit)(void);
   void (*set_environment)(retro_environment_t);
   void (*set_video_refresh)(retro_video_refresh_t);
   void (*set_audio_sample)(retro_audio_sample_t);
   void (*set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*set_input_poll)(retro_input_poll_t);
   void (*set_input_state)(retro_input_state_t);
   bool (*load_game)(const struct retro_game_info *);
   void (*unload_game)(void);
   void (*run)(void);
   size_t (*serialize_size)(void);
   bool (*serialize)(void *, size_t);
   bool (*unserialize)(const void *, size_t);
} core_t;

static void fail(const char *message)
{
   fprintf(stderr, "FAIL: %s\n", message);
   errors++;
}

static void log_line(enum retro_log_level level, const char *fmt, ...)
{
   va_list ap;

   if (level < RETRO_LOG_WARN)
      return;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}

/* Reads the frame back into image. 0 if that doesn't work. */
static uint64_t hash_frame(IDirect3DTexture9 *texture)
{
   const uint64_t prime = ((uint64_t)0x100 << 32) | 0x1B3;
   uint64_t value = ((uint64_t)0x14650FB0u << 32) | 0x739D0383u;
   IDirect3DSurface9 *surface = NULL, *staging = NULL;
   D3DSURFACE_DESC desc;
   D3DLOCKED_RECT locked;
   bool nonzero = false;
   unsigned x, y, b;

   memset(&desc, 0, sizeof(desc));
   IDirect3DTexture9_GetLevelDesc(texture, 0, &desc);
   if (desc.Width != image_width || desc.Height != image_height)
   {
      free(image);
      image = (uint8_t *)malloc((size_t)desc.Width * desc.Height * 4);
      image_width = desc.Width;
      image_height = desc.Height;
   }
   if (!image || FAILED(IDirect3DTexture9_GetSurfaceLevel(texture, 0, &surface))
         || FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(device, desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &staging, NULL))
         || FAILED(IDirect3DDevice9_GetRenderTargetData(device, surface, staging))
         || FAILED(IDirect3DSurface9_LockRect(staging, &locked, NULL, D3DLOCK_READONLY)))
   {
      fail("frame readback");
      if (surface)
         IDirect3DSurface9_Release(surface);
      if (staging)
         IDirect3DSurface9_Release(staging);
      return 0;
   }
   for (y = 0; y < desc.Height; y++)
   {
      const uint32_t *row = (const uint32_t *)((const uint8_t *)locked.pBits + y * locked.Pitch);

      for (x = 0; x < desc.Width; x++)
      {
         const uint32_t rgba = (row[x] & 0xFF00FF00) | ((row[x] >> 16) & 0xFF) | ((row[x] & 0xFF) << 16);

         memcpy(image + ((size_t)y * desc.Width + x) * 4, &rgba, 4);
         for (b = 0; b < 4; b++)
            value = (value ^ ((rgba >> (b * 8)) & 0xFF)) * prime;
         if (row[x] & 0xFFFFFF)
            nonzero = true;
      }
   }
   if (nonzero)
      lit++;
   IDirect3DSurface9_UnlockRect(staging);
   IDirect3DSurface9_Release(staging);
   IDirect3DSurface9_Release(surface);
   return value;
}

static HRESULT WINAPI reject_compile(LPCVOID source, SIZE_T size, LPCSTR name, const void *defines, void *include,
      LPCSTR entry, LPCSTR target, UINT flags, UINT flags2, void **code, void **messages)
{
   (void)source; (void)size; (void)name; (void)defines; (void)include;
   (void)entry; (void)target; (void)flags; (void)flags2;
   fail("the core compiles a shader");
   if (code)
      *code = NULL;
   if (messages)
      *messages = NULL;
   return E_FAIL;
}

static bool lock_context(void *handle)
{
   const bool result = changed;

   (void)handle;
   changed = false;
   held++;
   return result;
}

static void unlock_context(void *handle)
{
   (void)handle;
   if (--held < 0)
      fail("unbalanced unlock");
}

static unsigned get_index(void *handle)
{
   (void)handle;
   return slot;
}

static unsigned get_mask(void *handle)
{
   (void)handle;
   return (1 << SLOTS) - 1;
}

static void wait_index(void *handle)
{
   (void)handle;
   if (held)
      fail("wait while holding device");
   waits++;
   if (!retained[slot])
      return;
   if (!benchmark && hash_frame(retained[slot]) != retained_hash[slot])
      fail("texture reused before wait");
   IDirect3DTexture9_Release(retained[slot]);
   retained[slot] = NULL;
}

static void set_texture(void *handle, IDirect3DTexture9 *texture)
{
   (void)handle;
   if (!held)
      fail("set_texture without device");
   handed = texture;
}

static void release_frames(void)
{
   int i;

   for (i = 0; i < SLOTS; i++)
   {
      if (retained[i])
         IDirect3DTexture9_Release(retained[i]);
      retained[i] = NULL;
   }
   handed = NULL;
}

static uintptr_t framebuffer(void) { return 0; }

static void unbind(void)
{
   unsigned i;

   IDirect3DDevice9_SetRenderTarget(device, 0, backbuffer);
   IDirect3DDevice9_SetDepthStencilSurface(device, NULL);
   for (i = 0; i < 16; i++)
      IDirect3DDevice9_SetTexture(device, i, NULL);
}

static void video(const void *data, unsigned width, unsigned height, size_t pitch)
{
   (void)width;
   (void)height;
   (void)pitch;
   if (held)
      fail("video_refresh while holding device");
   if (data == RETRO_HW_FRAME_BUFFER_VALID)
   {
      if (!handed)
      {
         fail("frame without texture");
         return;
      }
      if (retained[slot])
         fail("slot was not waited");
      retained[slot] = handed;
      IDirect3DTexture9_AddRef(handed);
      if (!benchmark)
         last_hash = retained_hash[slot] = hash_frame(handed);
      if (hashes)
         fprintf(hashes, "%08lx%08lx\n", (unsigned long)(last_hash >> 32), (unsigned long)(last_hash & 0xFFFFFFFF));
      videos++;
      handed = NULL;
      slot = (slot + 1) % SLOTS;
   }
   /* A frontend changes both bindings and fixed-function state between core frames. */
   unbind();
   IDirect3DDevice9_SetVertexShader(device, NULL);
   IDirect3DDevice9_SetPixelShader(device, NULL);
   IDirect3DDevice9_SetRenderState(device, D3DRS_COLORWRITEENABLE, 0);
   IDirect3DDevice9_SetRenderState(device, D3DRS_CULLMODE, D3DCULL_CW);
   changed = true;
}

/* The value that LRTEST_OPTIONS has for the key, or NULL */
static const char *option(const char *key)
{
   static char value[256];
   const size_t length = strlen(key);
   const char *at = options;

   while (at)
   {
      const char *end = strchr(at, ';');
      const size_t size = end ? (size_t)(end - at) : strlen(at);

      if (size > length && size - length <= sizeof(value) && !strncmp(at, key, length) && at[length] == '=')
      {
         memcpy(value, at + length + 1, size - length - 1);
         value[size - length - 1] = 0;
         return value;
      }
      at = end ? end + 1 : NULL;
   }
   return NULL;
}

static bool get_variable(struct retro_variable *v)
{
   static const struct { const char *key, *value; } usual[] =
   {
      { "ppsspp_backend", "d3d9" },
      { "ppsspp_fast_memory", "disabled" },
      { "ppsspp_frame_duplication", "disabled" }
   };
   size_t i;

   v->value = option(v->key);
   if (!v->value && !strcmp(v->key, "ppsspp_internal_resolution"))
      v->value = resolution;
   for (i = 0; !v->value && i < sizeof(usual) / sizeof(usual[0]); i++)
      if (!strcmp(v->key, usual[i].key))
         v->value = usual[i].value;
   return v->value != NULL;
}

static bool environment(unsigned command, void *data)
{
   switch (command)
   {
      case RETRO_ENVIRONMENT_SHUTDOWN:
         shutdown_requested = true;
         return true;
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_line;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY:
         *(const char **)data = system_dir;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = save_dir;
         return true;
      case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
         *(enum retro_hw_context_type *)data = RETRO_HW_CONTEXT_D3D9;
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
         if (((struct retro_hw_render_callback *)data)->context_type != RETRO_HW_CONTEXT_D3D9)
            return false;
         ((struct retro_hw_render_callback *)data)->get_current_framebuffer = framebuffer;
         hw = *(struct retro_hw_render_callback *)data;
         return true;
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         *(const struct retro_hw_render_interface **)data = (const struct retro_hw_render_interface *)&iface;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
         return get_variable((struct retro_variable *)data);
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = update;
         update = false;
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool *)data = true;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
      case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
      case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
      case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
      case RETRO_ENVIRONMENT_SET_VARIABLES:
         return true;
      default:
         return false;
   }
}

static size_t audio_batch(const int16_t *data, size_t frames)
{
   (void)data;
   return frames;
}

static void audio(int16_t l, int16_t r)
{
   (void)l;
   (void)r;
}

static void input_poll(void) { }

static int16_t input_state(unsigned port, unsigned dev, unsigned index, unsigned id)
{
   (void)port;
   (void)dev;
   (void)index;
   (void)id;
   return 0;
}

static bool open_device(HWND window, bool ex)
{
   const DWORD flags = D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE;

   pp.Windowed = TRUE;
   pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
   pp.hDeviceWindow = window;
   pp.BackBufferWidth = pp.BackBufferHeight = 64;
   pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
   if (ex)
   {
      IDirect3D9Ex *d3d_ex = NULL;
      IDirect3DDevice9Ex *device_ex = NULL;

      if (FAILED(Direct3DCreate9Ex(D3D_SDK_VERSION, &d3d_ex)) ||
            FAILED(IDirect3D9Ex_CreateDeviceEx(d3d_ex, 0, D3DDEVTYPE_HAL, window, flags, &pp, NULL, &device_ex)))
         return false;
      d3d = (IDirect3D9 *)d3d_ex;
      device = (IDirect3DDevice9 *)device_ex;
      return true;
   }
   d3d = Direct3DCreate9(D3D_SDK_VERSION);
   return d3d && SUCCEEDED(IDirect3D9_CreateDevice(d3d, 0, D3DDEVTYPE_HAL, window, flags, &pp, &device));
}

/* Puts the function of that name where to points. */
static void load_function(HMODULE module, const char *name, void *to)
{
   const FARPROC function = GetProcAddress(module, name);

   if (!function)
   {
      fprintf(stderr, "no %s in the core\n", name);
      exit(3);
   }
   memcpy(to, &function, sizeof(function));
}

static void load_core(HMODULE module, core_t *core)
{
#define LOAD(name) load_function(module, "retro_" #name, &core->name)
   LOAD(init);
   LOAD(deinit);
   LOAD(set_environment);
   LOAD(set_video_refresh);
   LOAD(set_audio_sample);
   LOAD(set_audio_sample_batch);
   LOAD(set_input_poll);
   LOAD(set_input_state);
   LOAD(load_game);
   LOAD(unload_game);
   LOAD(run);
   LOAD(serialize_size);
   LOAD(serialize);
   LOAD(unserialize);
#undef LOAD
   core->set_environment(environment);
   core->set_video_refresh(video);
   core->set_audio_sample(audio);
   core->set_audio_sample_batch(audio_batch);
   core->set_input_poll(input_poll);
   core->set_input_state(input_state);
   core->init();
}

static void state_round_trip(const core_t *core)
{
   const size_t size = core->serialize_size();
   void *state = malloc(size);

   if (!state || !core->serialize(state, size) || !core->unserialize(state, size))
      fail("savestate round trip");
   free(state);
}

static bool reset_device(void)
{
   hw.context_destroy();
   release_frames();
   unbind();
   IDirect3DDevice9_SetStreamSource(device, 0, NULL, 0, 0);
   IDirect3DDevice9_SetIndices(device, NULL);
   IDirect3DSurface9_Release(backbuffer);
   backbuffer = NULL;
   if (FAILED(IDirect3DDevice9_Reset(device, &pp)))
   {
      fail("device reset with released core resources");
      return false;
   }
   IDirect3DDevice9_GetRenderTarget(device, 0, &backbuffer);
   changed = true;
   resets++;
   hw.context_reset();
   return true;
}

static void write_image(const char *path)
{
   FILE *out = fopen(path, "wb");
   size_t i;

   if (!out)
      return;
   fprintf(out, "P6\n%u %u\n255\n", image_width, image_height);
   for (i = 0; i < (size_t)image_width * image_height; i++)
      fwrite(image + i * 4, 1, 3, out);
   fclose(out);
}

int main(int argc, char **argv)
{
   struct retro_game_info content;
   LARGE_INTEGER frequency, start, end;
   DWORD boot_start;
   const char *path;
   HMODULE module;
   HWND window;
   core_t core;
   int frames, i;

   if (argc < 4)
      return 2;
   benchmark = getenv("LRTEST_BENCH") != NULL;
   plain = benchmark || getenv("LRTEST_PLAIN") != NULL;
   refused = getenv("LRTEST_SM1") != NULL;
   options = getenv("LRTEST_OPTIONS");
   path = getenv("LRTEST_HASHES");
   if (path)
      hashes = fopen(path, "wb");
   system_dir = getenv("LRTEST_SYSTEM");
   save_dir = getenv("LRTEST_SAVE");
   if (!system_dir || !save_dir)
      return 2;
   window = CreateWindowA("STATIC", "PSP D3D9 test", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, NULL, NULL, GetModuleHandle(NULL), NULL);
   if (!open_device(window, argc > 4))
   {
      printf("SKIP: no Direct3D 9 device\n");
      return 77;
   }
   if (getenv("LRTEST_SM2") || refused)
      d3d9sm2_wrap(device, refused);
   IDirect3DDevice9_GetRenderTarget(device, 0, &backbuffer);
   iface.interface_type = RETRO_HW_RENDER_INTERFACE_D3D9;
   iface.interface_version = RETRO_HW_RENDER_INTERFACE_D3D9_VERSION;
   iface.handle = &iface;
   iface.device = device;
   iface.D3DCompile = reject_compile;
   path = getenv("LRTEST_COMPILER");
   if (path)
      load_function(LoadLibraryA(path), "D3DCompile", &iface.D3DCompile);
   iface.lock_context = lock_context;
   iface.unlock_context = unlock_context;
   iface.set_texture = set_texture;
   iface.get_sync_index = get_index;
   iface.get_sync_index_mask = get_mask;
   iface.wait_sync_index = wait_index;
   module = LoadLibraryA(argv[1]);
   if (!module)
   {
      fprintf(stderr, "LoadLibrary: %lu\n", GetLastError());
      return 3;
   }
   load_core(module, &core);
   memset(&content, 0, sizeof(content));
   content.path = argv[2];
   if (!core.load_game(&content) || !hw.context_reset)
      return 5;
   hw.context_reset();
   frames = atoi(argv[3]);
   QueryPerformanceFrequency(&frequency);
   QueryPerformanceCounter(&start);
   boot_start = GetTickCount();
   for (i = 0; i < frames && !shutdown_requested; i++)
   {
      if (benchmark && i == 30)
         QueryPerformanceCounter(&start);
      core.run();
      if (shutdown_requested)
         break;
      if (!videos)
      {
         if (GetTickCount() - boot_start > 30000)
         {
            fail("boot timeout");
            break;
         }
         Sleep(1);
         i--;
         continue;
      }
      if (!plain && i == frames / 3)
      {
         state_round_trip(&core);
         resolution = "960x544";
         update = true;
      }
      if (!plain && i == 2 * frames / 3 && !reset_device())
         break;
   }
   QueryPerformanceCounter(&end);
   path = getenv("LRTEST_IMAGE");
   if (path)
      write_image(path);
   path = getenv("LRTEST_PIXELS");
   if (path && expect_pixels(path, image, image_width, image_height, image_width * 4, 0, 0, 1))
      fail("the picture is not the one expected");
   if (!getenv("LRTEST_COMPILER") && GetModuleHandleA("d3dcompiler_47.dll"))
      fail("a shader compiler was loaded");
   errors += (int)d3d9sm2_faults();
   hw.context_destroy();
   release_frames();
   core.unload_game();
   core.deinit();
   if (held)
      fail("device ownership leaked");
   if (refused)
   {
      if (!shutdown_requested || videos)
         fail("the refusal of the device did not shut down cleanly");
   }
   else if (!videos || (!benchmark && !lit) || (!plain && !resets))
      fail("fixture did not reach rendering and reset");
   printf("@@ frames=%d video=%d lit=%d waits=%d resets=%d errors=%d last=%08lx%08lx seconds=%.3f\n", frames, videos, lit,
         waits, resets, errors, (unsigned long)(last_hash >> 32), (unsigned long)(last_hash & 0xFFFFFFFF),
         (double)(end.QuadPart - start.QuadPart) / frequency.QuadPart);
   /* Unload while the calling thread and its C runtime TLS are still alive.
    * Process-detach order is not a substitute for the frontend's normal core unload. */
   if (!FreeLibrary(module))
      fail("core library unload");
   if (hashes)
      fclose(hashes);
   free(image);
   if (backbuffer)
      IDirect3DSurface9_Release(backbuffer);
   IDirect3DDevice9_Release(device);
   IDirect3D9_Release(d3d);
   DestroyWindow(window);
   return errors ? 1 : 0;
}
