/* The calendar that the console's clock starts from: libretro_clock.h. */

#include <string.h>

#include "libretro_clock.h"

static int                         pspclock_have;
static struct retro_calendar_time  pspclock_time;

void pspclock_load(retro_environment_t env)
{
   struct retro_calendar_time_interface calendar;

   pspclock_unload();
   memset(&calendar, 0, sizeof(calendar));
   calendar.interface_version = RETRO_CALENDAR_TIME_INTERFACE_VERSION;
   pspclock_have = env && env(RETRO_ENVIRONMENT_GET_CALENDAR_TIME_INTERFACE, &calendar)
      && calendar.interface_version && calendar.get_start_time
      && calendar.get_start_time(&pspclock_time);
}

void pspclock_unload(void)
{
   pspclock_have = 0;
   memset(&pspclock_time, 0, sizeof(pspclock_time));
}

int pspclock_start(int64_t *sec, int32_t *utc_offset)
{
   if (!pspclock_have)
      return 0;
   *sec        = pspclock_time.sec;
   *utc_offset = pspclock_time.utc_offset;
   return 1;
}

void pspclock_go_on_from(int64_t sec)
{
   pspclock_time.sec = sec;
}
