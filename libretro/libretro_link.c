/* The PSP's wireless LAN over a frontend's link bus.
 *
 * One port, "psp-adhoc", on a shared medium: every console in the session
 * that has its wireless LAN switch on is in the air with the others, as
 * consoles in one room are.
 *
 * A frame is all the time there is: what a console sends in a frame is
 * stamped at that frame's end, and the port promises a frame ahead. So no
 * advance waits for a console of the same frame rate, and a message is heard
 * in the frame after the one it was sent in.
 *
 * The bus is called on the thread that runs retro_run only. The emulation may
 * run on a thread of its own (OpenGL): it reads and fills the boxes below
 * between psplink_begin_run and psplink_end_run, and that thread touches
 * them outside of those, so the boxes need no guard of their own.
 *
 * The air holds 16 KB a frame of each console's, 7.7 Mbit/s, which is more
 * than the PSP's own (802.11b, 11 Mbit/s before what the protocol takes). It
 * is also what RetroArch keeps room for in the states of rewind and run-ahead
 * (CORE_SESSION_BUS_ALLOWANCE). What is over goes out in the next frames.
 *
 * A message: 'P' 'A', the version (1), the kind, the sender's address (6
 * bytes), the receiver's (6, all 0xFF for every console), then the kind's
 * body. A beacon's body is the sender's nickname, 128 bytes. A console sends
 * a beacon every 30 frames while its switch is on, and one when it sees the
 * consoles in the air change. */

#include <string.h>

#include "libretro_link.h"

#define PSPLINK_VERSION        1
#define PSPLINK_BEACON_FRAMES  30
#define PSPLINK_HEARD_FRAMES   150   /* a console silent this long is gone */
#define PSPLINK_ANSWER_FRAMES  10    /* so is one that is silent when the room changes */
#define PSPLINK_BOX_BYTES      (512 * 1024)
#define PSPLINK_BOX_MSGS       1024
#define PSPLINK_AIR_BYTES      16384u  /* a frame's, */
#define PSPLINK_AIR_MSG        64u     /* with this much for a message itself */
#define PSPLINK_WAIT_BYTES     65536u  /* what may wait for the frames to come */

struct psplink_slot
{
   uint32_t at;                      /* in the box's bytes */
   uint16_t len;                     /* header and body */
   uint8_t  to;                      /* out: the bus index, or broadcast */
   uint8_t  from;                    /* in: the sender's index */
};

struct psplink_box
{
   struct psplink_slot slots[PSPLINK_BOX_MSGS];
   uint8_t             bytes[PSPLINK_BOX_BYTES];
   uint32_t            count, used, read;
};

static struct retro_link_interface psplink_if;
static retro_link_port_t          *psplink_port;
static retro_log_printf_t          psplink_log;
static int                         psplink_have;      /* the frontend has a bus */
static int                         psplink_in_run;
static uint64_t                    psplink_tick;
static uint32_t                    psplink_frame;
static uint32_t                    psplink_changed;   /* the frame the room last did */
static unsigned                    psplink_count;     /* ports on the bus, this one too */
static int                         psplink_self = -1;
static uint32_t                    psplink_dropped;
static int                         psplink_announce;  /* somebody came: a beacon now */
static uint8_t                     psplink_mac[PSPLINK_MAC_LEN];
static char                        psplink_nick[PSPLINK_NICK_LEN];
static struct psplink_station      psplink_heard[PSPLINK_STATIONS];
static struct psplink_box          psplink_in, psplink_out;

static const uint8_t psplink_everyone[PSPLINK_MAC_LEN] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static const struct retro_link_port_info psplink_info =
{
   0, "psp-adhoc", "Wireless LAN", PSPLINK_CLOCK_RATE, 0,
   RETRO_LINK_PORT_SHARED_MEDIUM, 0
};
static const struct retro_link_port_info *const psplink_ports[] = { &psplink_info, NULL };

static void psplink_box_clear(struct psplink_box *box)
{
   box->count = 0;
   box->used  = 0;
   box->read  = 0;
}

/* Room for a message of len bytes, or NULL */
static uint8_t *psplink_box_add(struct psplink_box *box, size_t len, unsigned to, unsigned from)
{
   struct psplink_slot *slot;

   if (box->count >= PSPLINK_BOX_MSGS || len > PSPLINK_BOX_BYTES - box->used)
      return NULL;
   slot       = &box->slots[box->count++];
   slot->at   = box->used;
   slot->len  = (uint16_t)len;
   slot->to   = (uint8_t)to;
   slot->from = (uint8_t)from;
   box->used += (uint32_t)len;
   return box->bytes + slot->at;
}

/* What of the box is for this frame's air */
static uint32_t psplink_air(const struct psplink_box *box)
{
   return box->used + box->count * PSPLINK_AIR_MSG;
}

/* The first n messages are gone. */
static void psplink_box_drop(struct psplink_box *box, uint32_t n)
{
   uint32_t at = n < box->count ? box->slots[n].at : box->used;
   uint32_t i;

   if (!n)
      return;
   memmove(box->bytes, box->bytes + at, box->used - at);
   box->used  -= at;
   box->count -= n;
   for (i = 0; i < box->count; i++)
   {
      box->slots[i]     = box->slots[i + n];
      box->slots[i].at -= at;
   }
}

static void psplink_forget(void)
{
   memset(psplink_heard, 0, sizeof(psplink_heard));
   psplink_box_clear(&psplink_in);
   psplink_box_clear(&psplink_out);
   psplink_count = 0;
   psplink_self  = -1;
}

void psplink_load(retro_environment_t env, retro_log_printf_t log)
{
   psplink_unload();
   psplink_log = log;
   memset(&psplink_if, 0, sizeof(psplink_if));
   psplink_if.interface_version = RETRO_LINK_INTERFACE_VERSION;
   psplink_if.ports             = psplink_ports;
   if (!env || !env(RETRO_ENVIRONMENT_GET_LINK_INTERFACE, &psplink_if))
      return;
   psplink_if.ports = NULL;
   psplink_have     = psplink_if.interface_version && psplink_if.attach
      && psplink_if.detach && psplink_if.peers && psplink_if.send_msg
      && psplink_if.recv_msg && psplink_if.advance && psplink_if.peek;
}

void psplink_unload(void)
{
   /* the frontend detaches what is attached at an unload */
   psplink_port    = NULL;
   psplink_have    = 0;
   psplink_in_run  = 0;
   psplink_tick    = 0;
   psplink_frame   = 0;
   psplink_changed = 0;
   psplink_dropped  = 0;
   psplink_announce = 0;
   psplink_forget();
}

void psplink_save(struct psplink_saved *saved)
{
   memset(saved, 0, sizeof(*saved));
   saved->tick     = psplink_tick;
   saved->frame    = psplink_frame;
   saved->changed  = psplink_changed;
   saved->count    = psplink_count;
   saved->self     = psplink_self;
   saved->announce = psplink_announce;
   memcpy(saved->mac, psplink_mac, sizeof(saved->mac));
   memcpy(saved->nick, psplink_nick, sizeof(saved->nick));
   memcpy(saved->heard, psplink_heard, sizeof(saved->heard));
}

void psplink_restore(const struct psplink_saved *saved)
{
   psplink_tick     = saved->tick;
   psplink_frame    = saved->frame;
   psplink_changed  = saved->changed;
   psplink_count    = saved->count;
   psplink_self     = saved->self;
   psplink_announce = saved->announce;
   memcpy(psplink_mac, saved->mac, sizeof(psplink_mac));
   memcpy(psplink_nick, saved->nick, sizeof(psplink_nick));
   memcpy(psplink_heard, saved->heard, sizeof(psplink_heard));
   psplink_box_clear(&psplink_in);
}

int psplink_state(int part, void **data, size_t *len)
{
   switch (part)
   {
      case 0:
         *data = &psplink_out.count;
         *len  = sizeof(psplink_out.count);
         return 1;
      case 1:
         *data = &psplink_out.used;
         *len  = sizeof(psplink_out.used);
         return 1;
      case 2:
         if (psplink_out.count > PSPLINK_BOX_MSGS || psplink_out.used > PSPLINK_BOX_BYTES)
            psplink_box_clear(&psplink_out);
         *data = psplink_out.slots;
         *len  = psplink_out.count * sizeof(psplink_out.slots[0]);
         return 1;
      case 3:
         *data = psplink_out.bytes;
         *len  = psplink_out.used;
         return 1;
   }
   return 0;
}

int psplink_has_bus(void)
{
   return psplink_have;
}

const uint8_t *psplink_own_mac(void)
{
   return psplink_mac;
}

unsigned psplink_others(void)
{
   return psplink_count ? psplink_count - 1 : 0;
}

static struct psplink_station *psplink_station_of(const uint8_t *mac)
{
   struct psplink_station *oldest = &psplink_heard[0];
   unsigned i;

   for (i = 0; i < PSPLINK_STATIONS; i++)
   {
      struct psplink_station *station = &psplink_heard[i];

      if (station->used && !memcmp(station->mac, mac, PSPLINK_MAC_LEN))
         return station;
      if (!station->used || (oldest->used && station->heard < oldest->heard))
         oldest = station;
   }
   memset(oldest, 0, sizeof(*oldest));
   memcpy(oldest->mac, mac, PSPLINK_MAC_LEN);
   return oldest;
}

static void psplink_hear_beacon(const uint8_t *msg, size_t len, unsigned from)
{
   struct psplink_station *station;

   if (len != PSPLINK_HEADER_LEN + PSPLINK_NICK_LEN)
      return;
   station = psplink_station_of(msg + 4);
   if (!station->used && psplink_log)
      psplink_log(RETRO_LOG_INFO, "Link: heard %02x:%02x:%02x:%02x:%02x:%02x \"%.127s\"\n",
            msg[4], msg[5], msg[6], msg[7], msg[8], msg[9], (const char *)msg + PSPLINK_HEADER_LEN);
   station->used  = 1;
   station->index = (uint8_t)from;
   station->heard = psplink_frame;
   memcpy(station->nick, msg + PSPLINK_HEADER_LEN, PSPLINK_NICK_LEN);
   station->nick[PSPLINK_NICK_LEN - 1] = '\0';
}

/* Everything the last grant made receivable: beacons are heard here, and
 * the rest that is for this console waits in the box for the emulation. */
static void psplink_take(void)
{
   const uint8_t *msg;
   unsigned       from = 0;
   size_t         len  = 0;

   psplink_box_clear(&psplink_in);
   while ((msg = (const uint8_t *)psplink_if.peek(psplink_port, NULL, &from, &len)) != NULL)
   {
      if (len >= PSPLINK_HEADER_LEN && msg[0] == 'P' && msg[1] == 'A' && msg[2] == PSPLINK_VERSION
            && memcmp(msg + 4, psplink_mac, PSPLINK_MAC_LEN))
      {
         if (msg[3] == PSPLINK_KIND_BEACON)
            psplink_hear_beacon(msg, len, from);
         else if (!memcmp(msg + 10, psplink_mac, PSPLINK_MAC_LEN)
               || !memcmp(msg + 10, psplink_everyone, PSPLINK_MAC_LEN))
         {
            uint8_t *room = psplink_box_add(&psplink_in, len, 0, from);

            if (room)
               memcpy(room, msg, len);
            else
               psplink_dropped++;
         }
      }
      psplink_if.recv_msg(psplink_port, NULL, NULL, NULL, NULL);
   }
}

void psplink_begin_run(int radio_on, const uint8_t *mac, const char *nick)
{
   const uint64_t end = psplink_tick + PSPLINK_FRAME_TICKS;
   unsigned       count = 0, i;
   int            self;

   if (!psplink_have)
      return;
   if (!radio_on)
   {
      if (psplink_port)
      {
         psplink_if.detach(psplink_port);
         psplink_port = NULL;
         psplink_forget();
      }
      return;
   }
   memcpy(psplink_mac, mac, PSPLINK_MAC_LEN);
   memset(psplink_nick, 0, sizeof(psplink_nick));
   if (nick)
      strncpy(psplink_nick, nick, sizeof(psplink_nick) - 1);
   if (!psplink_port)
   {
      psplink_port = psplink_if.attach(psplink_info.port, psplink_info.protocol_id,
            psplink_info.clock_rate);
      if (!psplink_port)
         return;
   }

   psplink_if.advance(psplink_port, psplink_tick, end, end, NULL);
   self = psplink_if.peers(psplink_port, &count);
   if (self < 0)
      count = 0;
   if (self != psplink_self || count != psplink_count)
   {
      if (psplink_log)
         psplink_log(RETRO_LOG_INFO, "Link: %u other consoles in the air\n", count ? count - 1 : 0);
      psplink_self  = self;
      psplink_count = count;
      /* the numbers on the bus may be others now: to everyone, until each
       * is heard again */
      for (i = 0; i < PSPLINK_STATIONS; i++)
         psplink_heard[i].index = RETRO_LINK_BROADCAST;
      for (i = 0; i < psplink_out.count; i++)
         psplink_out.slots[i].to = RETRO_LINK_BROADCAST;
      psplink_announce = 1;
      psplink_changed  = psplink_frame;
   }
   psplink_take();
   psplink_in_run = 1;
}

void psplink_end_run(void)
{
   const uint64_t end = psplink_tick + PSPLINK_FRAME_TICKS;
   unsigned       i;

   if (!psplink_port || !psplink_in_run)
      return;
   if (psplink_announce || psplink_frame % PSPLINK_BEACON_FRAMES == 0)
      psplink_send(NULL, PSPLINK_KIND_BEACON, psplink_nick, PSPLINK_NICK_LEN);
   psplink_announce = 0;
   if (psplink_count > 1)
   {
      uint32_t air = 0;

      for (i = 0; i < psplink_out.count; i++)
      {
         const struct psplink_slot *slot = &psplink_out.slots[i];

         air += slot->len + PSPLINK_AIR_MSG;
         if (air > PSPLINK_AIR_BYTES)
            break;
         psplink_if.send_msg(psplink_port, end, slot->to, psplink_out.bytes + slot->at, slot->len);
      }
      psplink_box_drop(&psplink_out, i);
   }
   else
      psplink_box_clear(&psplink_out);
   if (psplink_dropped && psplink_log)
   {
      psplink_log(RETRO_LOG_WARN, "Link: %u messages did not fit in the air\n", (unsigned)psplink_dropped);
      psplink_dropped = 0;
   }
   psplink_in_run = 0;
   psplink_frame++;
   psplink_tick = end;
   /* nothing before the end of the next frame either */
   psplink_if.advance(psplink_port, psplink_tick, psplink_tick + PSPLINK_FRAME_TICKS, psplink_tick, NULL);
}

int psplink_room(size_t len)
{
   return psplink_air(&psplink_out) + PSPLINK_HEADER_LEN + len + PSPLINK_AIR_MSG <= PSPLINK_AIR_BYTES;
}

int psplink_send(const uint8_t *dst, unsigned kind, const void *body, size_t len)
{
   unsigned to = RETRO_LINK_BROADCAST;
   uint8_t *msg;
   unsigned i;

   if (!psplink_port || !psplink_in_run || len > PSPLINK_MAX_BODY)
      return 0;
   if (!dst)
      dst = psplink_everyone;
   /* to that console alone, where it is known */
   for (i = 0; i < PSPLINK_STATIONS; i++)
      if (psplink_heard[i].used && !memcmp(psplink_heard[i].mac, dst, PSPLINK_MAC_LEN)
            && psplink_heard[i].index < psplink_count)
         to = psplink_heard[i].index;
   msg = psplink_air(&psplink_out) > PSPLINK_WAIT_BYTES ? NULL
      : psplink_box_add(&psplink_out, PSPLINK_HEADER_LEN + len, to, 0);
   if (!msg)
   {
      psplink_dropped++;
      return 0;
   }
   msg[0] = 'P';
   msg[1] = 'A';
   msg[2] = PSPLINK_VERSION;
   msg[3] = (uint8_t)kind;
   memcpy(msg + 4, psplink_mac, PSPLINK_MAC_LEN);
   memcpy(msg + 10, dst, PSPLINK_MAC_LEN);
   if (len)
      memcpy(msg + PSPLINK_HEADER_LEN, body, len);
   return 1;
}

int psplink_next(struct psplink_msg *msg)
{
   const struct psplink_slot *slot;
   const uint8_t             *bytes;

   if (!psplink_in_run || psplink_in.read >= psplink_in.count)
      return 0;
   slot      = &psplink_in.slots[psplink_in.read++];
   bytes     = psplink_in.bytes + slot->at;
   msg->src  = bytes + 4;
   msg->dst  = bytes + 10;
   msg->body = bytes + PSPLINK_HEADER_LEN;
   msg->len  = (uint16_t)(slot->len - PSPLINK_HEADER_LEN);
   msg->kind = bytes[3];
   msg->from = slot->from;
   return 1;
}

/* Every console says it is there when the room changes, so one that does not
 * is the one that left. */
static int psplink_is_there(const struct psplink_station *station)
{
   return station->used && psplink_frame - station->heard <= PSPLINK_HEARD_FRAMES
      && ((int32_t)(station->heard - psplink_changed) >= 0 || psplink_frame - psplink_changed <= PSPLINK_ANSWER_FRAMES);
}

int psplink_present(const uint8_t *mac)
{
   unsigned i;

   for (i = 0; i < PSPLINK_STATIONS; i++)
      if (!memcmp(psplink_heard[i].mac, mac, PSPLINK_MAC_LEN) && psplink_is_there(&psplink_heard[i]))
         return 1;
   return 0;
}

unsigned psplink_stations(struct psplink_station *out, unsigned max)
{
   unsigned i, n = 0;

   for (i = 0; i < PSPLINK_STATIONS && n < max; i++)
   {
      const struct psplink_station *station = &psplink_heard[i];

      if (psplink_is_there(station))
         out[n++] = *station;
   }
   return n;
}
