/* Several copies of the core in one room: each console its own copy of the
 * core, all on one thread on RetroArch's own link bus and scheduler
 * (libretro-common/link), with the software renderer and the wireless LAN
 * switch on.
 *
 *   linktest <core.so> <work-dir> <frames> <content>...
 *
 * One content file per console. From the environment:
 *   LINK_PICK    reversed: consoles run in the other order
 *   LINK_GONE    console:frame: that console is unloaded before that frame
 *   LINK_OFF     console:frame: its wireless LAN switch goes off before that frame
 *   LINK_ALONE   the frontend has no link bus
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
#include <unistd.h>
#include <sys/stat.h>

#include <libretro.h>
#include <link/link_bus.h>
#include <link/link_sched.h>

#define MAX_CONSOLES 4

typedef struct
{
   int      n, on, wlan, updated, booted;
   unsigned frame;
   uint64_t picture, sound;
   char     dir[2048];
   char     nick[32];
   char     digit[2];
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
   unsigned frame;
   uint64_t picture, sound;
   size_t   size;
   void    *data;
} states[MAX_CONSOLES];
static int           nconsoles, alone;
static link_bus_t   *bus;
static link_sched_t *sched;

static void fnv(uint64_t *h, const void *data, size_t len)
{
   const unsigned char *p = (const unsigned char *)data;
   size_t i;

   for (i = 0; i < len; i++)
      *h = (*h ^ p[i]) * 1099511628211ULL;
}

static void enter(console_t *c)
{
   link_sched_enter(sched, c->n);
   cur = c;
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
         *(const char **)data = c->nick;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *var = (struct retro_variable *)data;

         var->value = NULL;
         if (!strcmp(var->key, "ppsspp_enable_wlan"))
            var->value = c->wlan ? "enabled" : "disabled";
         else if (!strcmp(var->key, "ppsspp_software_rendering"))
            var->value = "enabled";
         /* 0a:00:00:00:00:0<n + 1>: each console an address of its own */
         else if (!strcmp(var->key, "ppsspp_change_mac_address02"))
            var->value = "a";
         else if (!strcmp(var->key, "ppsspp_change_mac_address12"))
            var->value = c->digit;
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
   unsigned y;

   if (!data)
      return;
   for (y = 0; y < height; y++)
      fnv(&cur->picture, (const char *)data + y * pitch, (size_t)width * 4);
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

#define SYM(field, name) do { *(void **)&c->field = dlsym(lib, name); if (!c->field) return 1; } while (0)

static int start(console_t *c, const char *core, const char *work, const char *content)
{
   struct retro_game_info game;
   char  path[4096];
   void *lib;

   memset(&game, 0, sizeof(game));
   snprintf(c->dir, sizeof(c->dir), "%s/console%d", work, c->n);
   mkdir(c->dir, 0777);
   snprintf(c->nick, sizeof(c->nick), "Console %d", c->n);
   c->digit[0] = (char)('1' + c->n);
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
   link_sched_leave(sched);
   c->on = 0;
}

static void run_console(void *user)
{
   console_t *c = (console_t *)user;

   cur = c;
   c->run();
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
      c->picture = states[i].picture;
      c->sound   = states[i].sound;
   }
   for (i = 0; i < nconsoles; i++)
      link_bus_renumbered(bus, i);
   ok = ok && (alone || link_bus_load(bus, bus_state, bus_size));
   free(bus_state);
   return !ok;
}

static void resumed(void *user) { cur = (console_t *)user; }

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
   alone  = getenv("LINK_ALONE") != NULL;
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

         if (again == 1 && !alone && !(differs & 1 << i) && (was[0] != consoles[i].picture || was[1] != consoles[i].sound))
         {
            printf("console %d frame %u: another %s after a load\n", i, frame,
                  was[0] != consoles[i].picture ? "picture" : "sound");
            differs |= 1 << i;
            fails++;
         }
         was[0] = consoles[i].picture;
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
      printf("console %d: %u frames picture %016llx sound %016llx\n", i, consoles[i].frame,
            (unsigned long long)consoles[i].picture, (unsigned long long)consoles[i].sound);
   }
   stop_all();
   free(seen);
   printf("%d problems\n", fails);
   return fails != 0;
}
