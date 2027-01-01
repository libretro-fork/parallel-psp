/* The GPU's per-frame statistics count one frame: the libretro core used to leave them growing
 * for the whole session, until the hashed-bytes count overflowed its int. Runs a gpu test and
 * checks the draw count falls back to zero on frames that draw nothing. */
#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libretro.h>
#include <retro_timers.h>

#include "GPU/GPU.h"

static const char *system_dir, *save_dir;
static bool shutdown_requested;
static unsigned long video_frames;

static void log_nothing(enum retro_log_level level, const char *fmt, ...)
{
   (void)level;
   (void)fmt;
}

static bool environment(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_nothing;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
         *(const char **)data = system_dir;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = save_dir;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
      case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
      case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
      case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = false;
         return true;
      case RETRO_ENVIRONMENT_SHUTDOWN:
         shutdown_requested = true;
         return true;
      default:
         return false;
   }
}

static void video(const void *data, unsigned width, unsigned height, size_t pitch)
{
   (void)width;
   (void)height;
   (void)pitch;
   if (data)
      video_frames++;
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

static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
   (void)port;
   (void)device;
   (void)index;
   (void)id;
   return 0;
}

int main(int argc, char **argv)
{
   struct retro_game_info info;
   int draw_frames = 0, idle_after_draws = 0, polls = 0, frame = 0;
   bool ok;

   if (argc < 2)
   {
      fprintf(stderr, "usage: gpustatstest test.prx\n");
      return 2;
   }
   system_dir = getenv("LRTEST_SYSTEM") ? getenv("LRTEST_SYSTEM") : "/tmp";
   save_dir = getenv("LRTEST_SAVE") ? getenv("LRTEST_SAVE") : "/tmp";
   retro_set_environment(environment);
   retro_set_video_refresh(video);
   retro_set_audio_sample(audio);
   retro_set_audio_sample_batch(audio_batch);
   retro_set_input_poll(input_poll);
   retro_set_input_state(input_state);
   retro_init();
   memset(&info, 0, sizeof(info));
   info.path = argv[1];
   if (!retro_load_game(&info))
   {
      fprintf(stderr, "gpustatstest: retro_load_game failed: FAIL\n");
      return 1;
   }

   /* The boot is deferred: frames before it come back as dupes. */
   while (frame < 120 && !shutdown_requested && polls < 60000)
   {
      const unsigned long before = video_frames;
      int draws;

      retro_run();
      if (video_frames == before)
      {
         polls++;
         retro_sleep(1);
         continue;
      }
      frame++;
      draws = gpuStats.perFrame.numEnqueue + gpuStats.perFrame.numDrawSyncs + gpuStats.perFrame.numListSyncs;
      if (getenv("GPUSTATS_VERBOSE"))
         printf("%d ", draws);
      if (draws > 0)
         draw_frames++;
      else if (draw_frames > 0)
         idle_after_draws++;
   }
   retro_unload_game();
   retro_deinit();

   ok = draw_frames > 0 && idle_after_draws > 0;
   printf("gpustatstest: %d frames drew, %d idle frames after them counted no draws: %s\n",
         draw_frames, idle_after_draws, ok ? "ok" : "FAIL");
   return ok ? 0 : 1;
}
