/* The host's clock, for sockets on a real network and nothing else: how long
 * a peer or a server has been silent. Never what day it is, and never for
 * anything the console, a renderer or a saved state can see: those count
 * emulated time or frames. */

#ifndef HOST_CLOCK_H
#define HOST_CLOCK_H

#include <features/features_cpu.h>

#define HOST_CLOCK_USEC()    ((uint64_t)cpu_features_get_time_usec())
#define HOST_CLOCK_SECONDS() ((int64_t)(cpu_features_get_time_usec() / 1000000))

#endif
