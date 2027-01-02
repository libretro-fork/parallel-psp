/* Several copies of the core in one room: each console its own copy of the
 * core, all on one thread on RetroArch's own link bus and scheduler
 * (libretro-common/link), with the wireless LAN switch on, and the software
 * renderer or OpenGL.
 *
 *   linktest <core.so> <work-dir> <frames> <content>...
 *
 * One content file per console. From the environment:
 *   LINK_PICK    reversed: consoles run in the other order
 *   LINK_GONE    console:frame: that console is unloaded before that frame
 *   LINK_OFF     console:frame: its wireless LAN switch goes off before that frame
 *   LINK_GL      on OpenGL, each console in a context of its own (EGL without
 *                a surface: Mesa's llvmpipe will do), its emulation on its own thread
 *   LINK_ALONE   the frontend has no link bus
 *   LINK_RELAY   no link bus, but the ad hoc server and the relay on this machine
 *                (relay.py), at 240 frames a second. It tells how long
 *                the longest frame took.
 *   LINK_STATE   from:to: the session (each core and the bus) is saved before
 *                frame from, goes on to frame to, is loaded and goes there
 *                again: each frame's picture and sound have to be the same,
 *                and the bus at the end of it
 *   LINK_FRESH   with it: loaded into a room just started, not the one it is of;
 *                alone: with no link bus, where it only has to go on
 * Prints what each console's link says ("Link: ..."), a line of hashes for
 * each console, and fails when the bus had to put a call right. */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>

#include <libretro.h>
#include <link/link_bus.h>
#include <link/link_sched.h>

#define MAX_CONSOLES 4

#ifdef __SANITIZE_THREAD__
/* ThreadSanitizer has to be told which stack is running: built with
 * -Wl,--wrap=co_switch */
#include <libco.h>
#include <sanitizer/tsan_interface.h>
void __real_co_switch(cothread_t to);
void __wrap_co_switch(cothread_t to);
void __wrap_co_switch(cothread_t to)
{
   static struct { cothread_t co; void *fiber; } known[2 * MAX_CONSOLES + 1];
   static int count;
   int i;

   if (!count)
   {
      known[0].co          = co_active();
      known[count++].fiber = __tsan_get_current_fiber();
   }
   for (i = 0; i < count && known[i].co != to; i++);
   if (i == count)
   {
      if (count == (int)(sizeof(known) / sizeof(known[0])))
         abort();
      known[count].co      = to;
      known[count++].fiber = __tsan_create_fiber(0);
   }
   __tsan_switch_to_fiber(known[i].fiber, 0);
   __real_co_switch(to);
}
#endif

typedef struct
{
   int      n, on, wlan, updated, booted;
   unsigned frame;
   uint64_t picture, sound, shown;     /* of all frames, and of the last one shown */
   unsigned lit;                       /* frames shown that are not black */
   EGLContext ctx;
   GLuint   fbo, rb[2];
   struct retro_hw_render_callback hw;
   char     dir[2048];
   void (*set_environment)(retro_environment_t);
   void (*set_video)(retro_video_refresh_t);
   void (*set_audio)(retro_audio_sample_t);
   void (*set_batch)(retro_audio_sample_batch_t);
   void (*set_poll)(retro_input_poll_t);
   void (*set_state)(retro_input_state_t);
   void (*init)(void);
   void (*deinit)(void);
   void (*run)(void);
   bool (*load)(const struct retro_game_info *);
   void (*unload)(void);
   size_t (*measure)(void);
   bool (*save)(void *, size_t);
   bool (*restore)(const void *, size_t);
} console_t;

static console_t     consoles[MAX_CONSOLES], *cur;
static struct
{
   int      on;
   unsigned frame, lit;
   uint64_t picture, sound;
   size_t   size;
   void    *data;
} states[MAX_CONSOLES];
static int           nconsoles, alone, relay;
static link_bus_t   *bus;
static link_sched_t *sched;
static int           gl;
static double        slowest;
static EGLDisplay    dpy;

#define FB_W 1024
#define FB_H 1024
#define GL_CALLS(DO) \
   DO(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers) DO(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer) \
   DO(PFNGLGENRENDERBUFFERSPROC, glGenRenderbuffers) DO(PFNGLBINDRENDERBUFFERPROC, glBindRenderbuffer) \
   DO(PFNGLRENDERBUFFERSTORAGEPROC, glRenderbufferStorage) \
   DO(PFNGLFRAMEBUFFERRENDERBUFFERPROC, glFramebufferRenderbuffer) \
   DO(PFNGLBINDBUFFERPROC, glBindBuffer)
#define DECLARE(type, name) static type p_##name;
#define FIND(type, name) p_##name = (type)eglGetProcAddress(#name);
GL_CALLS(DECLARE)
typedef void (*read_pixels_t)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
static read_pixels_t p_glReadPixels;

static void fnv(uint64_t *h, const void *data, size_t len)
{
   const unsigned char *p = (const unsigned char *)data;
   size_t i;

   for (i = 0; i < len; i++)
      *h = (*h ^ p[i]) * 1099511628211ULL;
}

static double now_ms(void)
{
   struct timespec t;

   clock_gettime(CLOCK_MONOTONIC, &t);
   return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static void become(console_t *c)
{
   cur = c;
   if (gl && c->ctx)
      eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, c->ctx);
}

static void enter(console_t *c)
{
   link_sched_enter(sched, c->n);
   become(c);
}

static uintptr_t get_fb(void) { return cur->fbo; }
static retro_proc_address_t get_proc(const char *sym) { return (retro_proc_address_t)eglGetProcAddress(sym); }

static int make_context(console_t *c)
{
   static const EGLint config_attr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
   EGLint    context_attr[] = { EGL_CONTEXT_MAJOR_VERSION, 0, EGL_CONTEXT_MINOR_VERSION, 0,
      EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
   EGLConfig config;
   EGLint    n = 0;

   context_attr[1] = (EGLint)c->hw.version_major;
   context_attr[3] = (EGLint)c->hw.version_minor;
   if (c->hw.context_type != RETRO_HW_CONTEXT_OPENGL_CORE)
      context_attr[0] = EGL_NONE;
   eglBindAPI(EGL_OPENGL_API);
   if (!eglChooseConfig(dpy, config_attr, &config, 1, &n) || !n)
      return 1;
   c->ctx = eglCreateContext(dpy, config, EGL_NO_CONTEXT, context_attr);
   if (c->ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, c->ctx))
      return 1;
   GL_CALLS(FIND)
   p_glReadPixels = (read_pixels_t)eglGetProcAddress("glReadPixels");
   p_glGenFramebuffers(1, &c->fbo);
   p_glBindFramebuffer(GL_FRAMEBUFFER, c->fbo);
   p_glGenRenderbuffers(2, c->rb);
   p_glBindRenderbuffer(GL_RENDERBUFFER, c->rb[0]);
   p_glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, FB_W, FB_H);
   p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, c->rb[0]);
   p_glBindRenderbuffer(GL_RENDERBUFFER, c->rb[1]);
   p_glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, FB_W, FB_H);
   p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, c->rb[1]);
   return 0;
}

static void core_log(enum retro_log_level level, const char *fmt, ...)
{
   char    line[1024];
   char   *said;
   va_list ap;

   (void)level;
   va_start(ap, fmt);
   vsnprintf(line, sizeof(line), fmt, ap);
   va_end(ap);
   if (!strncmp(line, "Link: ", 6))
      printf("console %d frame %u: %s", cur->n, cur->frame, line + 6);
   /* what the PSP program prints */
   else if ((said = strstr(line, "stdout: ")) != NULL)
      printf("console %d says %s", cur->n, said + 8);
   else if (getenv("LINK_LOG"))
      printf("console %d frame %u log %s", cur->n, cur->frame, line);
}

static bool env_cb(unsigned cmd, void *data)
{
   console_t *c = cur;

   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = core_log;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = c->dir;
         return true;
      case RETRO_ENVIRONMENT_GET_USERNAME:
         *(const char **)data = "Console";
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *var = (struct retro_variable *)data;

         var->value = NULL;
         if (!strcmp(var->key, "ppsspp_enable_wlan"))
            var->value = c->wlan || relay ? "enabled" : "disabled";
         else if (!strcmp(var->key, "ppsspp_software_rendering"))
            var->value = gl ? "disabled" : "enabled";
         else if (!strcmp(var->key, "ppsspp_backend"))
            var->value = "opengl";
         else if (!strcmp(var->key, "ppsspp_internal_resolution"))
            var->value = "480x272";
         /* 0a:00:00:00:00:01 for each: as RetroArch, one set of options and
          * one user name. The core tells itself apart by its folder. */
         else if (!strcmp(var->key, "ppsspp_change_mac_address02"))
            var->value = "a";
         else if (!strcmp(var->key, "ppsspp_change_mac_address12"))
         {
            static const char *const last[MAX_CONSOLES] = { "1", "2", "3", "4" };

            var->value = last[relay ? c->n : 0];
         }
         else if (relay && !strcmp(var->key, "ppsspp_change_pro_ad_hoc_server_address"))
            var->value = "localhost";
         else if (!strncmp(var->key, "ppsspp_change_mac_address", 25))
            var->value = "0";
         return var->value != NULL;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         /* asked in every run once the core has booted */
         c->booted = 1;
         *(bool *)data = c->updated != 0;
         c->updated = 0;
         return true;
      case RETRO_ENVIRONMENT_GET_LINK_INTERFACE:
         return !alone && link_sched_environment(sched, data);
      case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
         *(unsigned *)data = RETRO_HW_CONTEXT_OPENGL_CORE;
         return gl != 0;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
      {
         struct retro_hw_render_callback *hw = (struct retro_hw_render_callback *)data;

         if (!gl || (hw->context_type != RETRO_HW_CONTEXT_OPENGL && hw->context_type != RETRO_HW_CONTEXT_OPENGL_CORE))
            return false;
         hw->get_current_framebuffer = get_fb;
         hw->get_proc_address        = get_proc;
         c->hw                       = *hw;
         return true;
      }
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
      case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
      case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
      case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
      case RETRO_ENVIRONMENT_SHUTDOWN:
         return true;
      default:
         return false;
   }
}

static void video_cb(const void *data, unsigned width, unsigned height, size_t pitch)
{
   static unsigned char pixels[FB_W * FB_H * 4];
   unsigned y;
   size_t   i;

   if (!data)
      return;
   if (data == RETRO_HW_FRAME_BUFFER_VALID)
   {
      if (width > FB_W || height > FB_H)
         return;
      p_glBindFramebuffer(GL_FRAMEBUFFER, cur->fbo);
      p_glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      p_glReadPixels(0, 0, (GLsizei)width, (GLsizei)height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
      data  = pixels;
      pitch = (size_t)width * 4;
   }
   cur->shown = 14695981039346656037ULL;
   for (y = 0; y < height; y++)
      fnv(&cur->shown, (const char *)data + y * pitch, (size_t)width * 4);
   fnv(&cur->picture, &cur->shown, sizeof(cur->shown));
   for (i = 0; i < pitch * height; i++)
      if ((i & 3) != 3 && ((const unsigned char *)data)[i])
      {
         cur->lit++;
         break;
      }
}

static void audio_cb(int16_t left, int16_t right) { (void)left; (void)right; }
static size_t audio_batch_cb(const int16_t *data, size_t frames)
{
   fnv(&cur->sound, data, frames * 4);
   return frames;
}
static void poll_cb(void) { }
static int16_t state_cb(unsigned port, unsigned device, unsigned index, unsigned id)
{
   (void)port; (void)device; (void)index; (void)id;
   return 0;
}

static int copy_file(const char *from, const char *to)
{
   char   buf[65536];
   size_t n;
   FILE  *in = fopen(from, "rb"), *out;

   /* one of the same name may still be in use */
   unlink(to);
   out = fopen(to, "wb");

   if (!in || !out)
      return 1;
   while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
      fwrite(buf, 1, n, out);
   fclose(in);
   return fclose(out) != 0;
}

/* a folder for the assets, with a list that says this machine has a relay */
static int write_server_list(const char *dir)
{
   char  path[4096];
   FILE *f;

   snprintf(path, sizeof(path), "%s/PPSSPP", dir);
   mkdir(path, 0777);
   snprintf(path, sizeof(path), "%s/PPSSPP/adhoc-servers.json", dir);
   f = fopen(path, "w");
   if (!f)
      return 1;
   fputs("{ \"servers\": [ { \"host\": \"localhost\", \"data_mode\": \"AemuPostoffice\" } ] }\n", f);
   return fclose(f) != 0;
}

#define SYM(field, name) do { *(void **)&c->field = dlsym(lib, name); if (!c->field) return 1; } while (0)

static int start(console_t *c, const char *core, const char *work, const char *content)
{
   struct retro_game_info game;
   char  path[4096];
   void *lib;

   memset(&game, 0, sizeof(game));
   /* as RetroArch's: the first console has the frontend's own folder */
   if (c->n)
      snprintf(c->dir, sizeof(c->dir), "%s/player%d", work, c->n + 1);
   else
      snprintf(c->dir, sizeof(c->dir), "%s/saves", work);
   mkdir(c->dir, 0777);
   if (relay && write_server_list(c->dir))
      return 1;
   /* a copy of its own: a library opened twice is one */
   snprintf(path, sizeof(path), "%s/core%d.so", work, c->n);
   if (copy_file(core, path) || !(lib = dlopen(path, RTLD_NOW | RTLD_LOCAL)))
   {
      fprintf(stderr, "%s\n", dlerror());
      return 1;
   }
   SYM(set_environment, "retro_set_environment"); SYM(set_video, "retro_set_video_refresh");
   SYM(set_audio, "retro_set_audio_sample"); SYM(set_batch, "retro_set_audio_sample_batch");
   SYM(set_poll, "retro_set_input_poll"); SYM(set_state, "retro_set_input_state");
   SYM(init, "retro_init"); SYM(deinit, "retro_deinit"); SYM(run, "retro_run");
   SYM(load, "retro_load_game"); SYM(unload, "retro_unload_game");
   SYM(measure, "retro_serialize_size"); SYM(save, "retro_serialize"); SYM(restore, "retro_unserialize");

   enter(c);
   c->set_environment(env_cb); c->set_video(video_cb); c->set_audio(audio_cb);
   c->set_batch(audio_batch_cb); c->set_poll(poll_cb); c->set_state(state_cb);
   c->init();
   game.path = content;
   if (!c->load(&game))
   {
      fprintf(stderr, "console %d does not load\n", c->n);
      return 1;
   }
   if (gl)
   {
      if (!c->hw.context_reset || make_context(c))
      {
         fprintf(stderr, "console %d has no OpenGL\n", c->n);
         return 1;
      }
      c->hw.context_reset();
   }
   link_sched_leave(sched);
   c->on = 1;
   return 0;
}

static void stop(console_t *c)
{
   enter(c);
   c->unload();
   link_bus_console_gone(bus, c->n);
   c->deinit();
   if (gl)
   {
      eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
      eglDestroyContext(dpy, c->ctx);
      c->ctx = EGL_NO_CONTEXT;
   }
   link_sched_leave(sched);
   c->on = 0;
}

static void run_console(void *user)
{
   console_t *c = (console_t *)user;

   const double before = now_ms();
   double       took;

   become(c);
   c->run();
   took = now_ms() - before;
   /* it boots in the first ones */
   if (c->frame > 30 && took > slowest)
      slowest = took;
   c->frame++;
}

static int save_session(void **bus_state, size_t *bus_size)
{
   int i;

   *bus_size  = link_bus_save_size(bus);
   *bus_state = malloc(*bus_size);
   if (!link_bus_save(bus, *bus_state, *bus_size))
      return 1;
   for (i = 0; i < nconsoles; i++)
   {
      console_t *c = &consoles[i];
      bool       ok;

      states[i].on = c->on;
      if (!c->on)
         continue;
      enter(c);
      states[i].size = c->measure();
      states[i].data = malloc(states[i].size);
      ok             = c->save(states[i].data, states[i].size);
      link_sched_leave(sched);
      states[i].frame   = c->frame;
      states[i].lit     = c->lit;
      states[i].picture = c->picture;
      states[i].sound   = c->sound;
      if (!ok)
         return 1;
   }
   return 0;
}

static int load_session(void *bus_state, size_t bus_size)
{
   bool ok = true;
   int  i;

   for (i = 0; i < nconsoles && ok; i++)
   {
      console_t *c = &consoles[i];

      if (!states[i].on)
         continue;
      enter(c);
      ok = c->restore(states[i].data, states[i].size);
      link_sched_leave(sched);
      free(states[i].data);
      c->frame   = states[i].frame;
      c->lit     = states[i].lit;
      c->picture = states[i].picture;
      c->sound   = states[i].sound;
   }
   for (i = 0; i < nconsoles; i++)
      link_bus_renumbered(bus, i);
   ok = ok && (alone || link_bus_load(bus, bus_state, bus_size));
   free(bus_state);
   return !ok;
}

static void resumed(void *user) { become((console_t *)user); }

/* A room with every console in it, booted */
static int start_all(const char *core, const char *work, char **content)
{
   uint64_t targets[MAX_CONSOLES];
   int      i;

   bus   = link_bus_new(nconsoles);
   sched = link_sched_new(bus);
   link_sched_set_resume(sched, resumed);
   if (getenv("LINK_PICK"))
      link_sched_set_pick(sched, LINK_SCHED_PICK_REVERSED, 0);
   for (i = 0; i < nconsoles; i++)
   {
      memset(&consoles[i], 0, sizeof(consoles[i]));
      consoles[i].n = i;
      link_sched_add(sched, run_console, &consoles[i], 16 << 20);
   }
   for (i = 0; i < nconsoles; i++)
      if (start(&consoles[i], core, work, content[i]))
         return 1;

   /* Each console boots with its switch off, and stands still once it has:
    * a core that boots returns at once, for as many runs as its loader
    * takes. Then every switch goes on in the same frame. */
   for (;;)
   {
      int booting = 0;

      for (i = 0; i < nconsoles; i++)
      {
         targets[i] = link_sched_frames(sched, i) + !consoles[i].booted;
         booting   += !consoles[i].booted;
      }
      if (!booting)
         break;
      link_sched_run(sched, targets);
      usleep(1000);
   }
   for (i = 0; i < nconsoles; i++)
   {
      console_t *c = &consoles[i];

      c->wlan    = 1;
      c->updated = 1;
      c->frame   = 0;
      c->lit     = 0;
      c->picture = c->sound = 14695981039346656037ULL;
   }
   return 0;
}

static void stop_all(void)
{
   int i;

   for (i = 0; i < nconsoles; i++)
      if (consoles[i].on)
         stop(&consoles[i]);
   link_sched_free(sched);
   link_bus_free(bus);
}

int main(int argc, char **argv)
{
   unsigned frames, frame, gone_at = 0, off_at = 0, from = 0, to = 0;
   int      gone = -1, off = -1, fails = 0, again = 0, differs = 0, i;
   uint64_t *seen = NULL, bus_end = 0;
   void     *bus_state = NULL;
   size_t    bus_size = 0;
   uint64_t targets[MAX_CONSOLES];
   struct link_bus_counts counts;

   nconsoles = argc - 4;
   if (nconsoles < 1 || nconsoles > MAX_CONSOLES)
      return 2;
   frames = (unsigned)atoi(argv[3]);
   relay  = getenv("LINK_RELAY") != NULL;
   alone  = relay || getenv("LINK_ALONE") != NULL;
   gl     = getenv("LINK_GL") != NULL;
   if (gl)
   {
      dpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
      if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, NULL, NULL))
      {
         fprintf(stderr, "no EGL\n");
         return 1;
      }
   }
   if (getenv("LINK_GONE"))
      sscanf(getenv("LINK_GONE"), "%d:%u", &gone, &gone_at);
   if (getenv("LINK_OFF"))
      sscanf(getenv("LINK_OFF"), "%d:%u", &off, &off_at);
   if (getenv("LINK_STATE"))
   {
      if (sscanf(getenv("LINK_STATE"), "%u:%u", &from, &to) != 2 || from >= to || to >= frames)
         return 2;
      seen = (uint64_t *)calloc((size_t)(to - from) * nconsoles, 2 * sizeof(*seen));
   }

   if (start_all(argv[1], argv[2], &argv[4]))
      return 1;

   for (frame = 0; frame < frames; frame++)
   {
      if (to && frame == from && !again && save_session(&bus_state, &bus_size))
      {
         printf("the session does not save\n");
         return 1;
      }
      if (to && frame == to && again == 1)
      {
         if (!alone && link_bus_hash(bus) != bus_end)
         {
            printf("the bus ends up different after a load\n");
            fails++;
         }
         again = 2;
      }
      if (to && frame == to && !again)
      {
         bus_end = link_bus_hash(bus);
         if (getenv("LINK_FRESH"))
         {
            stop_all();
            alone = !strcmp(getenv("LINK_FRESH"), "alone");
            if (start_all(argv[1], argv[2], &argv[4]))
               return 1;
         }
         if (load_session(bus_state, bus_size))
         {
            printf("the session does not load\n");
            return 1;
         }
         again = 1;
         frame = from;
      }
      if (gone >= 0 && gone < nconsoles && frame == gone_at && consoles[gone].on)
         stop(&consoles[gone]);
      if (off >= 0 && off < nconsoles && frame == off_at)
      {
         consoles[off].wlan    = 0;
         consoles[off].updated = 1;
      }
      if (relay)
         usleep(4167);
      link_sched_targets_to(sched, 0, targets);
      targets[0] = link_sched_frames(sched, 0) + 1;
      for (i = 0; i < nconsoles; i++)
         if (!consoles[i].on)
            targets[i] = link_sched_frames(sched, i);
      if (link_sched_run(sched, targets) == LINK_SCHED_FRAME_RELEASED)
      {
         printf("frame %u: the bus was released: no console could go on\n", frame);
         return 1;
      }
      for (i = 0; i < nconsoles && to && frame >= from && frame < to; i++)
      {
         uint64_t *was = &seen[((frame - from) * nconsoles + i) * 2];

         /* what OpenGL drew last is not in a state: the first picture may be the next one */
         const int picture = was[0] != consoles[i].shown
            && (!gl || frame > from || from + 1 >= to || was[nconsoles * 2] != consoles[i].shown);

         if (again == 1 && !alone && !(differs & 1 << i) && (picture || was[1] != consoles[i].sound))
         {
            printf("console %d frame %u: another %s after a load\n", i, frame, picture ? "picture" : "sound");
            differs |= 1 << i;
            fails++;
         }
         was[0] = consoles[i].shown;
         was[1] = consoles[i].sound;
      }
   }

   link_bus_get_counts(bus, &counts);
   if (counts.lowered_promise || counts.low_stamp || counts.request_past_promise || counts.request_past_frame_end
         || counts.skipped_publish || counts.left_out || counts.misplaced_call)
   {
      printf("the bus had to put right: promises %llu stamps %llu requests %llu %llu publishes %llu ports %llu calls %llu\n",
            (unsigned long long)counts.lowered_promise, (unsigned long long)counts.low_stamp,
            (unsigned long long)counts.request_past_promise, (unsigned long long)counts.request_past_frame_end,
            (unsigned long long)counts.skipped_publish, (unsigned long long)counts.left_out,
            (unsigned long long)counts.misplaced_call);
      fails++;
   }
   for (i = 0; i < nconsoles; i++)
   {
      printf("console %d: %u frames, %u not black, picture %016llx sound %016llx\n", i, consoles[i].frame, consoles[i].lit,
            (unsigned long long)consoles[i].picture, (unsigned long long)consoles[i].sound);
   }
   if (relay)
      printf("the longest frame took %d ms\n", (int)slowest);
   stop_all();
   free(seen);
   printf("%d problems\n", fails);
   return fails != 0;
}
