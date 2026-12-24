/* The calendar that the console's clock starts from: the frontend's where it
 * has one (RETRO_ENVIRONMENT_GET_CALENDAR_TIME_INTERFACE), so that a replay, a
 * netplay peer or a linked session sees the same time in every run. */

#ifndef LIBRETRO_CLOCK_H
#define LIBRETRO_CLOCK_H

#include <stdint.h>

#include <libretro.h>

#ifdef __cplusplus
extern "C" {
#endif

/* retro_load_game: reads the frontend's clock, once. */
void pspclock_load(retro_environment_t env);
void pspclock_unload(void);

/* UTC seconds that a boot starts at, and the seconds east of UTC of local
 * time. Returns 0 with no calendar from the frontend: the host's it is. */
int pspclock_start(int64_t *sec, int32_t *utc_offset);

/* A reset: the clock goes on from here, as on its battery. */
void pspclock_go_on_from(int64_t sec);

#ifdef __cplusplus
}
#endif

#endif
