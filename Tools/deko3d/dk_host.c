/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
/* A deko3d frontend with no console, for the core's deko3d renderer
 * (Tools/deko3d/check.sh).
 *
 *   dk_host core content frames [key=value ...]
 *
 * Loads the core as RetroArch's deko3d video driver does (its device's flags,
 * its sync indexes and when they move on: gfx/drivers/deko3d.c), serves each
 * key=value as a core option and runs the content for
 * that many frames from the first picture on. The library is dk_mock.h's,
 * which draws in software with the shaders' own machine code, as late as it
 * may, and counts every use the API, the GPU or the frontend's interface does
 * not allow: one fails the run.
 *
 *   dk_host --none core content
 *
 * The frontend asks for deko3d but has no library (this one, built with
 * DKH_NO_LIBRARY): the core must not ask it for the context.
 *
 * DKH_DIR=dir      the system and save directory
 * DKH_PIXELS=list  pixels the picture shown last must have (libretro/test/expect.h)
 * DKH_OUT=file     the picture shown last, as PPM
 * DKH_RAW=file     ...and its RGBA texels alone
 * DKH_RESET_AT=n   the context taken away before frame n and given back, on a new
 *                  device
 * DKH_SKIP=n       every n-th picture is not shown (fast-forward): the index
 *                  stays, as RetroArch's does
 * DKH_INDEXES=n    sync indexes (3)
 * DKH_DRAW_FROM=n  draws left out before frame n
 * DKH_ALLOCS=n     what is allocated from frame n on: one block of the GPU's
 *                  memory, or one call of malloc() by the core, fails the run
 * DKH_OPTS_AT=n:key=value  an option changed before frame n. A change of the
 *                  video mode makes the driver anew, as RetroArch does
 * DKH_VERBOSE=1    the core's log. C89. */
#include <dlfcn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <libretro_deko3d.h>
#include "dk_mock.h"
#include "../../libretro/test/expect.h"

#define MAX_INDEXES 8

static const char *opt_keys[64], *opt_vals[64];
static int nopts, opts_changed;
static struct retro_hw_render_callback hw;
static bool have_hw, allow_deko3d = true, over;
static unsigned errors;

/* The calls of the heap while the core runs (the stand-in library has its own: dk_mock_internal.h) */
static unsigned long heap_calls;
static bool in_run;
#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void *__libc_memalign(size_t, size_t);
#define COUNT() do { if (in_run) __sync_fetch_and_add(&heap_calls, 1); } while (0)
void *malloc(size_t size) { COUNT(); return __libc_malloc(size); }
void *calloc(size_t n, size_t size) { COUNT(); return __libc_calloc(n, size); }
void *realloc(void *p, size_t size) { COUNT(); return __libc_realloc(p, size); }
void *memalign(size_t align, size_t size) { COUNT(); return __libc_memalign(align, size); }
#endif

static void fail(const char *what)
{
   fprintf(stderr, "dk_host: %s\n", what);
   errors++;
}

static int env_int(const char *name, int none)
{
   const char *e = getenv(name);
   return e != NULL && *e ? atoi(e) : none;
}

/* ---- the frontend's side of the interface ---- */

#ifndef DKH_NO_LIBRARY
static struct retro_hw_render_interface_deko3d iface;
static DkImage image, given[MAX_INDEXES];
static struct retro_deko3d_image last;
static DkFence acquire, given_fence[MAX_INDEXES];
static bool have_image, is_new, was_given[MAX_INDEXES], have_context;
static unsigned index_now, indexes = 3;
static unsigned char *pixels, *kept[MAX_INDEXES];
static unsigned given_w[MAX_INDEXES], given_h[MAX_INDEXES];
static unsigned frame_w, frame_h, handed, repeated, skip, rebuilt;

static void set_image(void *handle, const struct retro_deko3d_image *img, const DkFence *fence)
{
   (void)handle;
   if (!in_run && img)
      fail("a picture handed over outside retro_run");
   have_image = img != NULL;
   is_new     = have_image;
   if (!img)
      return;
   if (!fence)
      fail("a picture without a fence");
   else
      acquire = *fence;
   last  = *img;
   image = *img->image;
   if (img->image_width != img->width || img->image_height != img->height || img->x || img->y)
      fail("the picture is not the whole image");
}

static uint32_t get_sync_index(void *handle) { (void)handle; return index_now; }
static uint32_t get_sync_index_mask(void *handle) { (void)handle; return (1u << indexes) - 1; }

/* What was given under the index is read as late as it may be, and must still
 * be what it was: the frontend has not been told it changed */
static void index_wait(unsigned i)
{
   if (!was_given[i])
      return;
   if (mock_read_image(&given[i], &given_fence[i], given_w[i], given_h[i], pixels))
      fail("the picture could not be read");
   else if (kept[i] && memcmp(kept[i], pixels, (size_t)given_w[i] * given_h[i] * 4))
      fail("a picture was written while the frontend had it");
   free(kept[i]);
   kept[i]      = NULL;
   was_given[i] = false;
}

static void wait_sync_index(void *handle) { (void)handle; index_wait(index_now); }
#endif

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   (void)pitch;
   if (data && data != RETRO_HW_FRAME_BUFFER_VALID)
      fail("a software frame");
#ifndef DKH_NO_LIBRARY
   if (data == RETRO_HW_FRAME_BUFFER_VALID && !is_new)
      fail("a frame with no picture handed over");
   if (!data && is_new)
      fail("a picture handed over and not shown");
   if (!data)
      repeated++;
   if (!have_image)
      return;
   if (data && (last.width != w || last.height != h))
      fail("a picture of another size than the frame");
   if (is_new)
   {
      handed++;
      frame_w = last.width;
      frame_h = last.height;
      if (!(skip && handed % skip == 0))
      {
         index_wait(index_now);
         given[index_now]       = image;
         given_fence[index_now] = acquire;
         given_w[index_now]     = frame_w;
         given_h[index_now]     = frame_h;
         was_given[index_now]   = true;
         index_now              = (index_now + 1) % indexes;
      }
   }
   is_new = false;
#else
   (void)w;
   (void)h;
#endif
}

/* ---- the rest of the frontend ---- */

static void log_cb(enum retro_log_level level, const char *fmt, ...)
{
   va_list ap;
   if (level < (getenv("DKH_VERBOSE") ? RETRO_LOG_DEBUG : RETRO_LOG_ERROR))
      return;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}

#ifndef DKH_NO_LIBRARY
static void context_make(void)
{
   DkDeviceMaker dm;
   dkDeviceMakerDefaults(&dm);
   dm.flags     = DkDeviceFlags_DepthZeroToOne | DkDeviceFlags_OriginUpperLeft;
   iface.device = dkDeviceCreate(&dm);
   index_now    = 0;
   have_context = true;
   hw.context_reset();
}

static void context_break(void)
{
   int i;
   hw.context_destroy();
   have_context = false;
   if (have_image)
      fail("the picture was not taken back with the context");
   for (i = 0; i < MAX_INDEXES; i++)
   {
      was_given[i] = false;
      free(kept[i]);
      kept[i] = NULL;
   }
   dkDeviceDestroy(iface.device);
}
#endif

static bool environ_cb(unsigned cmd, void *data)
{
   int i;
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback*)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char**)data = getenv("DKH_DIR") ? getenv("DKH_DIR") : ".";
         return true;
      case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
         *(unsigned*)data = 2;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable*)data;
         for (i = 0; i < nopts; i++)
            if (!strcmp(opt_keys[i], v->key))
            {
               v->value = opt_vals[i];
               return true;
            }
         v->value = NULL;
         return false;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool*)data = opts_changed != 0;
         opts_changed = 0;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         return *(const enum retro_pixel_format*)data == RETRO_PIXEL_FORMAT_XRGB8888;
      case RETRO_ENVIRONMENT_SHUTDOWN:
         over = true;
         return true;
      case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
         *(unsigned*)data = RETRO_HW_CONTEXT_DEKO3D;
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
         /* (a deko3d driver: any other context is refused) */
         if (((struct retro_hw_render_callback*)data)->context_type != RETRO_HW_CONTEXT_DEKO3D)
            return false;
         if (!allow_deko3d)
            fail("a deko3d context asked of a frontend without the library");
         hw      = *(struct retro_hw_render_callback*)data;
         have_hw = true;
         return true;
#ifndef DKH_NO_LIBRARY
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         if (!have_context)
            fail("the interface asked for with no context");
         *(const struct retro_hw_render_interface_deko3d**)data = &iface;
         return true;
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
         /* (RetroArch makes its video driver anew, within the call) */
         if (have_context)
         {
            context_break();
            context_make();
            rebuilt++;
         }
         return true;
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
         return true;
#endif
      default:
         return false;
   }
}

static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch_cb(const int16_t *d, size_t n) { (void)d; return n; }
static void input_poll_cb(void) { }
static int16_t input_state_cb(unsigned a, unsigned b, unsigned c, unsigned d)
{
   (void)a; (void)b; (void)c; (void)d;
   return 0;
}

/* ---- */

typedef void (*set_env_t)(retro_environment_t);
typedef void (*set_video_t)(retro_video_refresh_t);
typedef void (*set_audio_t)(retro_audio_sample_t);
typedef void (*set_batch_t)(retro_audio_sample_batch_t);
typedef void (*set_poll_t)(retro_input_poll_t);
typedef void (*set_state_t)(retro_input_state_t);
typedef void (*plain_t)(void);
typedef bool (*load_t)(const struct retro_game_info*);

/* (ISO C has no cast from an object's pointer to a function's) */
static void *core;
static void get(const char *name, void *fn)
{
   void *p = dlsym(core, name);
   if (!p)
   {
      fprintf(stderr, "dk_host: no %s\n", name);
      exit(2);
   }
   memcpy(fn, &p, sizeof(p));
}

int main(int argc, char **argv)
{
   struct retro_game_info game;
   set_env_t set_env;
   set_video_t set_video;
   set_audio_t set_audio;
   set_batch_t set_batch;
   set_poll_t set_poll;
   set_state_t set_state;
   plain_t init, run, unload, deinit;
   load_t load;
   bool loaded;
   int i;
#ifndef DKH_NO_LIBRARY
   const char *at;
   int frames, n, reset_at, allocs, boot = 0;
   unsigned blocks = 0;
#endif
   if (argc == 4 && !strcmp(argv[1], "--none"))
   {
      allow_deko3d = false;
      argv++;
      argc--;
   }
   else if (argc < 4)
   {
      fprintf(stderr, "usage: dk_host core content frames [key=value ...]\n");
      return 2;
   }
   for (i = 4; i < argc && nopts < 63; i++)
   {
      char *eq = strchr(argv[i], '=');
      if (!eq)
         continue;
      *eq             = '\0';
      opt_keys[nopts] = argv[i];
      opt_vals[nopts++] = eq + 1;
   }
   if (!(core = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
   {
      fprintf(stderr, "dk_host: %s\n", dlerror());
      return 2;
   }
   get("retro_set_environment", &set_env);
   get("retro_set_video_refresh", &set_video);
   get("retro_set_audio_sample", &set_audio);
   get("retro_set_audio_sample_batch", &set_batch);
   get("retro_set_input_poll", &set_poll);
   get("retro_set_input_state", &set_state);
   get("retro_init", &init);
   get("retro_run", &run);
   get("retro_unload_game", &unload);
   get("retro_deinit", &deinit);
   get("retro_load_game", &load);
   set_env(environ_cb);
   init();
   set_video(video_cb);
   set_audio(audio_cb);
   set_batch(audio_batch_cb);
   set_poll(input_poll_cb);
   set_state(input_state_cb);
   memset(&game, 0, sizeof(game));
   game.path = argv[2];
   loaded    = load(&game);
   if (!allow_deko3d)
   {
      printf("dk_host: no library: deko3d %s, the content %s\n", errors ? "WAS ASKED FOR" : "not asked for",
            loaded ? "loaded without it" : "DID NOT LOAD");
      return errors || !loaded;
   }
   if (!loaded || !have_hw)
   {
      fprintf(stderr, "dk_host: the core did not take deko3d\n");
      return 1;
   }
#ifdef DKH_NO_LIBRARY
   (void)run; (void)unload; (void)deinit;
   return 2;
#else
   frames   = atoi(argv[3]);
   indexes  = (unsigned)env_int("DKH_INDEXES", 3);
   skip     = (unsigned)env_int("DKH_SKIP", 0);
   reset_at = env_int("DKH_RESET_AT", -1);
   allocs   = env_int("DKH_ALLOCS", -1);
   pixels   = (unsigned char*)malloc(4096u * 4096u * 4u);
   iface.interface_type      = RETRO_HW_RENDER_INTERFACE_DEKO3D;
   iface.interface_version   = RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION;
   iface.set_image           = set_image;
   iface.get_sync_index      = get_sync_index;
   iface.get_sync_index_mask = get_sync_index_mask;
   iface.wait_sync_index     = wait_sync_index;
   context_make();
   for (n = 0; n < frames && !over; n++)
   {
      if (n == reset_at)
      {
         context_break();
         context_make();
      }
      at = getenv("DKH_OPTS_AT");
      if (at && atoi(at) == n && strchr(at, ':') && strchr(at, '='))
      {
         static char kv[256];
         sprintf(kv, "%.250s", strchr(at, ':') + 1);
         *strchr(kv, '=') = '\0';
         for (i = 0; i < nopts && strcmp(opt_keys[i], kv); i++)
            ;
         opt_keys[i]  = kv;
         opt_vals[i]  = kv + strlen(kv) + 1;
         nopts       += i == nopts;
         opts_changed = 1;
      }
      mock_draws(n >= env_int("DKH_DRAW_FROM", 0));
      if (n == allocs)
      {
         blocks     = mock_blocks_made();
         heap_calls = 0;
      }
      index_wait(index_now);
      in_run = true;
      run();
      in_run = false;
      if (!handed && boot++ < 20000)
      {
         /* (the content is still loading, on a thread of the core's: these are no frames) */
         struct timespec ms;
         ms.tv_sec  = 0;
         ms.tv_nsec = 1000000;
         nanosleep(&ms, NULL);
         n--;
      }
   }
   if (allocs >= 0)
   {
      printf("dk_host: %lu heap allocations and %u memory blocks from frame %d on\n", heap_calls,
            mock_blocks_made() - blocks, allocs);
      if (heap_calls || mock_blocks_made() != blocks)
         errors++;
   }
   if (!have_image || !frame_w)
      fail("no picture was handed over");
   else if (mock_read_image(&image, &acquire, frame_w, frame_h, pixels))
      fail("the last picture could not be read");
   else
   {
      const size_t size = (size_t)frame_w * frame_h;
      size_t k, lit = 0;
      FILE *f;
      for (k = 0; k < size; k++)
         lit += (pixels[k * 4] | pixels[k * 4 + 1] | pixels[k * 4 + 2]) != 0;
      printf("dk_host: the last picture %ux%u, %lu%% of it lit\n", frame_w, frame_h, (unsigned long)(lit * 100 / size));
      if (getenv("DKH_PIXELS"))
      {
         const int wrong = expect_pixels(getenv("DKH_PIXELS"), pixels, frame_w, frame_h, (size_t)frame_w * 4, 0, 0, 1);
         if (wrong)
         {
            printf("dk_host: %d of the expected pixels are not in the last picture\n", wrong);
            errors++;
         }
      }
      if (getenv("DKH_OUT") && (f = fopen(getenv("DKH_OUT"), "wb")) != NULL)
      {
         fprintf(f, "P6\n%u %u\n255\n", frame_w, frame_h);
         for (k = 0; k < size; k++)
            fwrite(pixels + k * 4, 1, 3, f);
         fclose(f);
      }
      if (getenv("DKH_RAW") && (f = fopen(getenv("DKH_RAW"), "wb")) != NULL)
      {
         fwrite(pixels, 4, size, f);
         fclose(f);
      }
   }
   hw.context_destroy();
   unload();
   deinit();
   dkDeviceDestroy(iface.device);
   for (i = 0; i < MAX_INDEXES; i++)
      free(kept[i]);
   free(pixels);
   mock_print_counts();
   if (rebuilt)
      printf("dk_host: the driver was made anew %u times\n", rebuilt);
   printf("dk_host: %d frames, %u pictures, %u shown again, %u errors\n", n, handed, repeated, errors + mock_errors());
   return errors || mock_errors();
#endif
}
