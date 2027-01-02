/* Headless libretro frontend for running pspautotests against the core.
 * Prints the emulated program's stdout/stderr lines, then a summary with
 * frame/audio counts and FNV-1a digests of the video and audio output.
 * LRTEST_AUDIO names a file to write the audio to, as raw s16 stereo;
 * LRTEST_VIDEO one to write each frame to, packed rows of the core's pixels.
 * LRTEST_ALLOCS=n counts what the process takes from the heap from frame n on
 * and prints it: the core is to take nothing once a game is running. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "libretro.h"

/* Files have the dates of start_time() below and the disk the same room, whenever and wherever
 * this runs: a program that keeps them in its memory then has the same memory each time. Linked
 * with -rdynamic, for the core to find these. */
#if defined(__GLIBC__) && __GLIBC_PREREQ(2, 33)
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#define SAME_DATES(st) ((st)->st_atim = (st)->st_mtim = (st)->st_ctim = same_date)
static const struct timespec same_date = { 1000000000, 0 };
#define STAT_CALL(name, params, args) \
int name params \
{ \
   static int (*real) params; \
   int result; \
   if (!real) \
      *(void **)&real = dlsym(RTLD_NEXT, #name); \
   result = real args; \
   if (!result) \
      SAME_DATES(st); \
   return result; \
}
STAT_CALL(stat, (const char *path, struct stat *st), (path, st))
STAT_CALL(stat64, (const char *path, struct stat64 *st), (path, st))
STAT_CALL(lstat, (const char *path, struct stat *st), (path, st))
STAT_CALL(fstat, (int fd, struct stat *st), (fd, st))
STAT_CALL(fstatat, (int fd, const char *path, struct stat *st, int flags), (fd, path, st, flags))
int statvfs(const char *path, struct statvfs *vfs)
{
   static int (*real)(const char *, struct statvfs *);
   int result;
   if (!real)
      *(void **)&real = dlsym(RTLD_NEXT, "statvfs");
   result = real(path, vfs);
   if (!result)
      vfs->f_bavail = vfs->f_bfree = vfs->f_blocks / 2;
   return result;
}
#endif

/* Every allocation in the process comes through here (glibc only), so that a
 * run can count those made after a given frame. */
static unsigned long heap_calls;
#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void *__libc_memalign(size_t, size_t);
void *malloc(size_t size) { __sync_fetch_and_add(&heap_calls, 1); return __libc_malloc(size); }
void *calloc(size_t n, size_t size) { __sync_fetch_and_add(&heap_calls, 1); return __libc_calloc(n, size); }
void *realloc(void *p, size_t size) { __sync_fetch_and_add(&heap_calls, 1); return __libc_realloc(p, size); }
void *memalign(size_t align, size_t size) { __sync_fetch_and_add(&heap_calls, 1); return __libc_memalign(align, size); }
void *aligned_alloc(size_t align, size_t size) { __sync_fetch_and_add(&heap_calls, 1); return __libc_memalign(align, size); }
int posix_memalign(void **out, size_t align, size_t size)
{
   __sync_fetch_and_add(&heap_calls, 1);
   *out = __libc_memalign(align, size);
   return *out ? 0 : 12;
}
#endif

static bool shutdown_requested;
static bool exit_seen;
static unsigned pixel_format = RETRO_PIXEL_FORMAT_0RGB1555;
static uint64_t video_digest = 1469598103934665603ULL;
static uint32_t swfb[(1024 + 13) * 1024];
static unsigned long frames_swfb;

static bool swfb_enabled(void)
{
   const char *e = getenv("LRTEST_SWFB");
   return e && *e;
}
static uint64_t audio_digest = 1469598103934665603ULL;
static unsigned long frames_video, frames_dupe;
static unsigned long audio_frames;
/* LRTEST_TIME=1: mean time spent in retro_serialize/retro_unserialize. */
static unsigned long long save_ns, load_ns;
static unsigned long state_rounds;

/* The last section title before off: printable runs of 4+ chars starting with a capital. */
static const char *section_before(const unsigned char *b, size_t off)
{
   static char name[64];
   size_t k = off;
   name[0] = '\0';
   while (k-- > 0)
   {
      size_t e = k, n;
      if (!(b[k] >= 'A' && b[k] <= 'Z') || (k > 0 && b[k - 1] >= 0x20 && b[k - 1] < 0x7f))
         continue;
      while (e < off && b[e] >= 0x20 && b[e] < 0x7f)
         e++;
      n = e - k;
      if (n >= 4 && n < sizeof(name))
      {
         memcpy(name, b + k, n);
         name[n] = '\0';
         break;
      }
   }
   return name;
}

static void *state_buf, *again_buf;
static size_t state_cap, again_cap;

static void *state_buffer(void **buf, size_t *cap, size_t size)
{
   if (size > *cap)
   {
      void *grown = realloc(*buf, size);
      if (!grown)
         return NULL;
      *buf = grown;
      *cap = size;
   }
   return *buf;
}

static unsigned long long now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (unsigned long long)ts.tv_sec * 1000000000ull + (unsigned long long)ts.tv_nsec;
}
static const char *system_dir;
static const char *save_dir;
static FILE *log_out;
static FILE *audio_out;
static FILE *video_out;
static bool verbose;

static void fnv(uint64_t *h, const void *data, size_t len)
{
   const unsigned char *p = (const unsigned char *)data;
   size_t i;
   for (i = 0; i < len; i++)
   {
      *h ^= p[i];
      *h *= 1099511628211ULL;
   }
}

static void core_log(enum retro_log_level level, const char *fmt, ...)
{
   char buf[4096];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(buf, sizeof(buf), fmt, ap);
   va_end(ap);
   /* The call itself, "[sceKernel] sceKernelExitGame...", not a mention of it
    * (a savestate load logs the syscalls it reimports). */
   {
      const char *msg = strstr(buf, "] ");
      if (msg && !strncmp(msg + 2, "sceKernelExitGame", 17))
         exit_seen = true;
   }
   /* The emulated program's output is logged as "stdout: ..." / "stderr: ...". */
   {
      const char *p = strstr(buf, "stdout: ");
      if (!p)
         p = strstr(buf, "stderr: ");
      if (p)
         fputs(p, stdout);
   }
   if (log_out)
      fputs(buf, log_out);
   if (verbose)
      fputs(buf, stderr);
   (void)level;
}

static const char *option_value(const char *key)
{
   /* LRTEST_OPT="key=value;key=value" */
   static char storage[64][256];
   static int used;
   const char *env = getenv("LRTEST_OPT");
   size_t klen = strlen(key);
   while (env && *env)
   {
      const char *end = strchr(env, ';');
      size_t len = end ? (size_t)(end - env) : strlen(env);
      if (len > klen && !strncmp(env, key, klen) && env[klen] == '=')
      {
         char *dst = storage[used++ & 63];
         size_t vlen = len - klen - 1;
         if (vlen > 255)
            vlen = 255;
         memcpy(dst, env + klen + 1, vlen);
         dst[vlen] = '\0';
         return dst;
      }
      env = end ? end + 1 : NULL;
   }
   return NULL;
}

/* The same start for every run: 2001-09-09 01:46:40 UTC, an hour east of it */
static bool start_time(struct retro_calendar_time *t)
{
   t->sec        = 1000000000;
   t->nsec       = 0;
   t->utc_offset = 3600;
   return true;
}

static bool environ_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = core_log;
         return true;
      case RETRO_ENVIRONMENT_GET_CALENDAR_TIME_INTERFACE:
      {
         struct retro_calendar_time_interface *calendar = (struct retro_calendar_time_interface *)data;
         calendar->interface_version = RETRO_CALENDAR_TIME_INTERFACE_VERSION;
         calendar->get_start_time    = start_time;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
         *(const char **)data = system_dir;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = save_dir;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         pixel_format = *(const enum retro_pixel_format *)data;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *var = (struct retro_variable *)data;
         var->value = option_value(var->key);
         return var->value != NULL;
      }
      case RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER:
      {
         /* Rows padded past the width, so a core that ignores the pitch shows up in the digest. */
         struct retro_framebuffer *fb = (struct retro_framebuffer *)data;
         if (!swfb_enabled() || pixel_format != RETRO_PIXEL_FORMAT_XRGB8888
               || fb->width > 1024 || fb->height > 1024)
            return false;
         fb->data = swfb;
         fb->pitch = (fb->width + 13) * 4;
         fb->format = RETRO_PIXEL_FORMAT_XRGB8888;
         fb->memory_flags = 0;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = false;
         return true;
      case RETRO_ENVIRONMENT_SHUTDOWN:
         shutdown_requested = true;
         return true;
      case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
         return true;
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
      case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
      case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
      case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
      case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
         /* Software rendering only. */
         return false;
      default:
         return false;
   }
}

static void video_cb(const void *data, unsigned width, unsigned height, size_t pitch)
{
   unsigned y;
   unsigned bpp = pixel_format == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2;
   if (data == swfb)
      frames_swfb++;
   if (!data)
   {
      frames_dupe++;
      return;
   }
   frames_video++;
   for (y = 0; y < height; y++)
   {
      fnv(&video_digest, (const char *)data + y * pitch, (size_t)width * bpp);
      if (video_out)
         fwrite((const char *)data + y * pitch, bpp, width, video_out);
   }
}

static size_t audio_batch_cb(const int16_t *data, size_t frames)
{
   fnv(&audio_digest, data, frames * 4);
   if (audio_out)
      fwrite(data, 4, frames, audio_out);
   audio_frames += frames;
   return frames;
}

static void audio_cb(int16_t l, int16_t r)
{
   int16_t s[2];
   s[0] = l;
   s[1] = r;
   audio_batch_cb(s, 1);
}

static void input_poll_cb(void) { }
static int16_t input_state_cb(unsigned port, unsigned device, unsigned index, unsigned id) { return 0; }

#define SYM(name) do { *(void **)&p_##name = dlsym(h, #name); if (!p_##name) { fprintf(stderr, "missing %s\n", #name); return 2; } } while (0)

int main(int argc, char **argv)
{
   void (*p_retro_init)(void);
   void (*p_retro_deinit)(void);
   void (*p_retro_set_environment)(retro_environment_t);
   void (*p_retro_set_video_refresh)(retro_video_refresh_t);
   void (*p_retro_set_audio_sample)(retro_audio_sample_t);
   void (*p_retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*p_retro_set_input_poll)(retro_input_poll_t);
   void (*p_retro_set_input_state)(retro_input_state_t);
   bool (*p_retro_load_game)(const struct retro_game_info *);
   void (*p_retro_unload_game)(void);
   void (*p_retro_run)(void);
   size_t (*p_retro_serialize_size)(void);
   bool (*p_retro_serialize)(void *, size_t);
   bool (*p_retro_unserialize)(const void *, size_t);
   void (*p_retro_reset)(void);
   struct retro_game_info info;
   void *h;
   int max_frames, i;
   int state_errors = 0;
   const char *state_dir = getenv("LRTEST_STATE_DIR");
   int state_every = 0;
   const int rewind_every = getenv("LRTEST_REWIND") ? atoi(getenv("LRTEST_REWIND")) : 0;
   void *rewind_buf = NULL;
   size_t rewind_cap = 0, rewind_size = 0;
   bool rewind_ok = false;
   unsigned long rewinds = 0;
   const int load_at = getenv("LRTEST_LOAD") && strchr(getenv("LRTEST_LOAD"), ':') ? atoi(getenv("LRTEST_LOAD")) : -1;
   unsigned long long t0;
   bool ok;
   int reset_at = -1;
   int frames_after_exit = 5;
   unsigned long state_heap = 0;
   const int allocs_from = getenv("LRTEST_ALLOCS") ? atoi(getenv("LRTEST_ALLOCS")) : -1;
   unsigned long heap_before = 0, heap_after = 0;
   int ran = 0;
   int boot_polls = 0;
   bool booted = false;

   if (argc < 4)
   {
      fprintf(stderr, "usage: %s core.so content max_frames [state_every] [reset_at]\n", argv[0]);
      return 2;
   }
   max_frames = atoi(argv[3]);
   if (argc > 4)
      state_every = atoi(argv[4]);
   if (argc > 5)
      reset_at = atoi(argv[5]);
   system_dir = getenv("LRTEST_SYSTEM") ? getenv("LRTEST_SYSTEM") : "/tmp";
   save_dir = getenv("LRTEST_SAVE") ? getenv("LRTEST_SAVE") : "/tmp";
   verbose = getenv("LRTEST_VERBOSE") != NULL;
   if (getenv("LRTEST_LOG"))
      log_out = fopen(getenv("LRTEST_LOG"), "w");
   if (getenv("LRTEST_VIDEO"))
      video_out = fopen(getenv("LRTEST_VIDEO"), "wb");
   if (getenv("LRTEST_AUDIO"))
      audio_out = fopen(getenv("LRTEST_AUDIO"), "wb");

   h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
   if (!h)
   {
      fprintf(stderr, "dlopen: %s\n", dlerror());
      return 2;
   }
   SYM(retro_init); SYM(retro_deinit); SYM(retro_set_environment);
   SYM(retro_set_video_refresh); SYM(retro_set_audio_sample);
   SYM(retro_set_audio_sample_batch); SYM(retro_set_input_poll);
   SYM(retro_set_input_state); SYM(retro_load_game); SYM(retro_unload_game);
   SYM(retro_run); SYM(retro_serialize_size); SYM(retro_serialize);
   SYM(retro_unserialize); SYM(retro_reset);

   p_retro_set_environment(environ_cb);
   p_retro_set_video_refresh(video_cb);
   p_retro_set_audio_sample(audio_cb);
   p_retro_set_audio_sample_batch(audio_batch_cb);
   p_retro_set_input_poll(input_poll_cb);
   p_retro_set_input_state(input_state_cb);
   p_retro_init();

   memset(&info, 0, sizeof(info));
   info.path = argv[2];
   if (!p_retro_load_game(&info))
   {
      fprintf(stderr, "retro_load_game failed\n");
      p_retro_deinit();
      return 3;
   }

   for (i = 0; i < max_frames && !shutdown_requested; i++)
   {
      unsigned long before = frames_video + audio_frames;
      if (i == allocs_from)
         heap_before = heap_calls;
      p_retro_run();
      heap_after = heap_calls;
      /* While booting, retro_run returns straight away with a dupe frame.
       * Those don't count; give up after 60 s of them. */
      if (frames_video + audio_frames == before && !booted)
      {
         if (++boot_polls > 60000)
         {
            fprintf(stderr, "boot timeout\n");
            break;
         }
         usleep(1000);
         i--;
         continue;
      }
      booted = true;
      ran++;
      if (exit_seen && --frames_after_exit <= 0)
         break;
      if (state_every > 0 && i > 0 && i % state_every == 0)
      {
         size_t size = p_retro_serialize_size();
         /* One buffer reused across rounds, as a frontend's run-ahead does. */
         void *buf = state_buffer(&state_buf, &state_cap, size);
         /* A buffer too small for the state is refused, and nothing after it is touched. */
         unsigned char small[4096 + 64];
         size_t k;
         memset(small, 0xA5, sizeof(small));
         if (p_retro_serialize(small, 4096))
            state_errors++;
         for (k = 4096; k < sizeof(small); k++)
            if (small[k] != 0xA5)
               break;
         if (k != sizeof(small))
            state_errors++;
         t0 = now_ns();
         ok = buf && p_retro_serialize(buf, size);
         save_ns += now_ns() - t0;
         if (ok)
         {
            /* LRTEST_STATE_FROM=N: states kept or compared from frame N on */
            const bool keep = i >= (getenv("LRTEST_STATE_FROM") ? atoi(getenv("LRTEST_STATE_FROM")) : 0);
            if (state_dir && keep)
            {
               char path[4096];
               FILE *f;
               snprintf(path, sizeof(path), "%s/state%05d.bin", state_dir, i);
               if ((f = fopen(path, "wb")))
               {
                  fwrite(buf, 1, size, f);
                  fclose(f);
               }
            }
            /* LRTEST_COMPARE=dir: each state against the one another run saved
             * at the same frame there, past the SaveStart header's counter. */
            if (getenv("LRTEST_COMPARE") && keep)
            {
               char path[4096];
               FILE *f;
               size_t off = 32;
               unsigned char *other = NULL;
               snprintf(path, sizeof(path), "%s/state%05d.bin", getenv("LRTEST_COMPARE"), i);
               if ((f = fopen(path, "rb")) && !fseek(f, 0, SEEK_END) && ftell(f) == (long)size
                     && !fseek(f, 0, SEEK_SET) && (other = (unsigned char *)malloc(size))
                     && fread(other, 1, size, f) == size)
               {
                  while (off < size && other[off] == ((unsigned char *)buf)[off])
                     off++;
                  if (off < size)
                  {
                     state_errors++;
                     printf("FAIL: frame %d: state differs from %s at offset %zu (%s)\n",
                           i, path, off, section_before((const unsigned char *)buf, off));
                  }
               }
               else
               {
                  state_errors++;
                  printf("FAIL: frame %d: no state of size %zu in %s\n", i, size, path);
               }
               free(other);
               if (f)
                  fclose(f);
            }
            t0 = now_ns();
            if (!getenv("LRTEST_SAVE_ONLY"))
               p_retro_unserialize(buf, size);
            load_ns += now_ns() - t0;
            state_rounds++;
            /* LRTEST_IDEMPOTENT=1: a state saved right after loading must be the one loaded. */
            if (getenv("LRTEST_IDEMPOTENT") && !getenv("LRTEST_SAVE_ONLY"))
            {
               unsigned char *again = (unsigned char *)state_buffer(&again_buf, &again_cap, size);
               if (again && p_retro_serialize(again, size))
               {
                  size_t off;
                  for (off = 0; off < size && ((unsigned char *)buf)[off] == again[off]; off++)
                     ;
                  if (off < size)
                  {
                     state_errors++;
                     if (state_errors < 4)
                        printf("FAIL: frame %d: state changes across a load at offset %zu (%s)\n",
                              i, off, section_before((const unsigned char *)buf, off));
                  }
               }
            }
         }
         else
            state_errors++;
      }
      /* LRTEST_REWIND=N: save every N frames and load it N/2 frames later, the way rewind
       * and run-ahead go back over code that has run since. */
      if (rewind_every >= 2 && i > 0)
      {
         if (i % rewind_every == 0)
         {
            unsigned long taken;
            size_t size = p_retro_serialize_size();
            rewind_ok = state_buffer(&rewind_buf, &rewind_cap, size);
            taken     = heap_calls;
            rewind_ok = rewind_ok && p_retro_serialize(rewind_buf, size);
            if (allocs_from >= 0 && i >= allocs_from)
               state_heap += heap_calls - taken;
            rewind_size = size;
         }
         else if (i % rewind_every == rewind_every / 2 && rewind_ok)
         {
            const unsigned long taken = heap_calls;
            if (p_retro_unserialize(rewind_buf, rewind_size))
               rewinds++;
            else
               state_errors++;
            if (allocs_from >= 0 && i >= allocs_from)
               state_heap += heap_calls - taken;
         }
      }
      /* LRTEST_LOAD=frame:path loads a state file (from LRTEST_STATE_DIR) at that frame. */
      if (load_at == i)
      {
         FILE *f = fopen(strchr(getenv("LRTEST_LOAD"), ':') + 1, "rb");
         long len = -1;
         void *data = NULL;
         if (f && !fseek(f, 0, SEEK_END) && (len = ftell(f)) > 0 && !fseek(f, 0, SEEK_SET)
               && (data = malloc((size_t)len)) && fread(data, 1, (size_t)len, f) == (size_t)len
               && p_retro_unserialize(data, (size_t)len))
            printf("@@ loaded at %d\n", i);
         else
            state_errors++;
         free(data);
         if (f)
            fclose(f);
      }
      if (i == reset_at)
         p_retro_reset();
   }

   free(state_buf);
   free(again_buf);
   free(rewind_buf);
   p_retro_unload_game();
   p_retro_deinit();
   printf("@@ frames=%d video=%lu dupe=%lu audio_frames=%lu video_digest=%016llx audio_digest=%016llx exit=%d\n",
         ran, frames_video, frames_dupe, audio_frames,
         (unsigned long long)video_digest, (unsigned long long)audio_digest, exit_seen ? 1 : 0);
   if (swfb_enabled())
      printf("@@ swfb=%lu\n", frames_swfb);
   if (allocs_from >= 0)
      printf("@@ allocs from=%d count=%lu\n", allocs_from, ran > allocs_from ? heap_after - heap_before : 0);
   if (rewind_every >= 2)
      printf("@@ rewinds=%lu allocs=%lu\n", rewinds, state_heap);
   if (getenv("LRTEST_TIME") && state_rounds)
      printf("@@ states=%lu save_us=%llu load_us=%llu\n", state_rounds,
            save_ns / state_rounds / 1000, load_ns / state_rounds / 1000);
   if (state_errors)
      printf("FAIL: %d savestate errors\n", state_errors);
   if (log_out)
      fclose(log_out);
   if (audio_out)
      fclose(audio_out);
   if (video_out)
      fclose(video_out);
   if (!getenv("LRTEST_KEEP_CORE"))
      dlclose(h);
   return state_errors ? 4 : 0;
}
