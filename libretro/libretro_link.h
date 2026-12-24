/* The PSP's wireless LAN switch and what is in the air, over a frontend's link
 * bus (RETRO_ENVIRONMENT_GET_LINK_INTERFACE): libretro_link.c. */

#ifndef LIBRETRO_LINK_H
#define LIBRETRO_LINK_H

#include <stddef.h>
#include <stdint.h>

#include <libretro.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Ticks of the port's clock a second and a frame: 60 a microsecond, and a
 * frame of 1001/60000 s a whole number of them. */
#define PSPLINK_CLOCK_RATE   60000000u
#define PSPLINK_FRAME_TICKS  1001000u

#define PSPLINK_MAC_LEN      6
#define PSPLINK_NICK_LEN     128
#define PSPLINK_STATIONS     16

/* What a message starts with; the rest is its kind's. */
#define PSPLINK_HEADER_LEN   16
#define PSPLINK_KIND_BEACON  1
/* The longest body a message carries */
#define PSPLINK_MAX_BODY     (RETRO_LINK_MAX_PAYLOAD - PSPLINK_HEADER_LEN)

/* A console that has been heard */
struct psplink_station
{
   uint8_t  mac[PSPLINK_MAC_LEN];
   uint8_t  index;                    /* on the bus, when last heard */
   uint8_t  used;
   uint32_t heard;                    /* the frame it was last heard in */
   char     nick[PSPLINK_NICK_LEN];
};

/* What a save state holds of it: all but the port, which stays attached. */
struct psplink_saved
{
   uint64_t tick;
   uint32_t frame, changed, count;
   int32_t  self, announce;
   uint8_t  mac[PSPLINK_MAC_LEN];
   char     nick[PSPLINK_NICK_LEN];
   struct psplink_station heard[PSPLINK_STATIONS];
};

/* A message taken off the bus, lent until the next psplink_begin_run */
struct psplink_msg
{
   const uint8_t *src;                /* PSPLINK_MAC_LEN bytes */
   const uint8_t *dst;
   const uint8_t *body;
   uint16_t       len;                /* of the body */
   uint8_t        kind;
   uint8_t        from;               /* the sender's index on the bus */
};

/* retro_load_game: asks the frontend for a bus. Nothing attaches yet. */
void psplink_load(retro_environment_t env, retro_log_printf_t log);
void psplink_unload(void);

/* The thread that runs retro_run calls these two around each frame it
 * emulates. radio_on is the wireless LAN switch: the port is attached while
 * it is on. mac and nick are this console's. */
void psplink_begin_run(int radio_on, const uint8_t *mac, const char *nick);
void psplink_end_run(void);

/* Between two runs */
void psplink_save(struct psplink_saved *saved);
void psplink_restore(const struct psplink_saved *saved);
/* and what waits to go out, as adhoclink_state() has its parts */
int psplink_state(int part, void **data, size_t *len);

/* The frontend has a bus, whether or not the switch is on. */
int psplink_has_bus(void);
/* The other ports on the bus as of this frame; 0 with no bus. */
unsigned psplink_others(void);

/* For the emulation, inside a frame: on the thread that runs retro_run or on
 * one that only runs between psplink_begin_run and psplink_end_run.
 * A message goes out at the frame's end and is heard in the next frame, or
 * later where more than a frame's air holds is waiting.
 * dst is a console's address, or NULL for every console. Returns 0 when it
 * is dropped: no bus, too long, or too much waiting already. */
int psplink_send(const uint8_t *dst, unsigned kind, const void *body, size_t len);
/* A body of len bytes still goes out in this frame. */
int psplink_room(size_t len);
/* The next message this frame brought that is for this console, in the order
 * the bus gave them; 0 when there is none left. */
int psplink_next(struct psplink_msg *msg);
/* The consoles that are there: at most max of them. */
unsigned psplink_stations(struct psplink_station *out, unsigned max);
int psplink_present(const uint8_t *mac);
/* This console's address, as of this frame */
const uint8_t *psplink_own_mac(void);

#ifdef __cplusplus
}
#endif

#endif
