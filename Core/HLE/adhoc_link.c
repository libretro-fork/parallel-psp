/* Ad hoc networking over a frontend's link bus: adhoc_link.h.
 *
 * Every message is one of libretro_link.c's, of a kind below. Numbers are
 * little-endian.
 *
 *   GROUP, to every console, every 30 frames, when it changes, and when a
 *   console is heard that was not known:
 *     0  the product code (9), 9 in a group or not (1), 10 the group (8),
 *     18 the group's address (6), 24 the frames since the sender joined (4)
 *   PDP: 0 the sender's port, 2 the receiver's, 4 the datagram's length,
 *     6 where in it this piece goes, 8 the piece
 *   PTP: 0 what, 1 whether the sender is the one that connected, 2 0,
 *     4 the stream's number, which the one that connects gives, 8 the
 *     sender's port, 10 the receiver's, 12 a number (4), 16 the data
 *       CONNECT  asked again every 6 frames until answered
 *       ACCEPT   somebody listens there
 *       DATA     the number is where in the stream it goes
 *       WINDOW   the number is how much of the stream has been read
 *       CLOSE
 *
 * The bus loses nothing and keeps the order, so nothing is sent twice. A
 * stream has at most a buffer's worth under way, by what WINDOW tells. */

#include <string.h>

#include "Core/HLE/adhoc_link.h"
#include "libretro/libretro_link.h"

#define KIND_GROUP       2
#define KIND_PDP         3
#define KIND_PTP         4

#define PTP_CONNECT      1
#define PTP_ACCEPT       2
#define PTP_DATA         3
#define PTP_WINDOW       4
#define PTP_CLOSE        5

#define GROUP_BODY       28
#define PDP_HEAD         8
#define PTP_HEAD         16
#define PTP_LEAST        1024    /* not worth a message below it, while there is more */
#define PDP_RECORD       10      /* in the buffer: length, port, address */

#define SOCKETS          32
#define BUFFER           65536u  /* a power of two */
#define PDP_MAX          (10 * 1024)   /* as the relay's */
#define MEMBERS          PSPLINK_STATIONS
#define EVENTS           64

#define CONNECT_FRAMES   6
#define GROUP_FRAMES     30
/* A console tells of its joining in the frame after, so two that join at
 * once have heard each other by then, and agree on who was first. */
#define JOIN_FRAMES      2

enum { FREE = 0, PDP, LISTEN, PTP };
enum { CONNECTING = 0, OPEN, DEAD };

struct link_socket
{
   uint8_t  type, state, accepted, connector;
   uint8_t  peer[ADHOCLINK_MAC_LEN];
   uint16_t port, peer_port;
   uint32_t number;
   uint32_t sent, read_there;    /* of the stream, and how far the peer has read */
   uint32_t received, told;      /* of the stream, and what the peer knows is read */
   uint32_t asked;               /* the frame of the last CONNECT */
   uint32_t first, used;         /* the buffer's */
   uint32_t payload;             /* datagram bytes in it */
   uint8_t  buffer[BUFFER];
};

struct link_member
{
   uint8_t  used, in_group, joined, seen;
   uint8_t  mac[ADHOCLINK_MAC_LEN];
   uint8_t  product[ADHOCLINK_PRODUCT_LEN];
   uint8_t  group[ADHOCLINK_GROUP_LEN];
   uint8_t  bssid[ADHOCLINK_MAC_LEN];
   uint32_t since;               /* our frame number when it joined its group */
};

static struct
{
   uint32_t frame, next_number;
   uint16_t next_port;

   uint8_t  online, in_group, joining, scanning, tell;
   uint8_t  product[ADHOCLINK_PRODUCT_LEN];
   uint8_t  group[ADHOCLINK_GROUP_LEN];
   uint8_t  bssid[ADHOCLINK_MAC_LEN];
   uint32_t since;

   struct link_member     members[MEMBERS];
   struct adhoclink_event events[EVENTS];
   uint32_t               event_first, event_count;

   /* the datagram that is coming in pieces */
   uint8_t  piece[PDP_MAX];
   uint8_t  piece_from[ADHOCLINK_MAC_LEN];
   uint32_t piece_have;
} net;
static struct link_socket sockets[SOCKETS];

static void put16(uint8_t *p, unsigned v)
{
   p[0] = (uint8_t)v;
   p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
   put16(p, v & 0xFFFF);
   put16(p + 2, v >> 16);
}

static unsigned get16(const uint8_t *p) { return p[0] | ((unsigned)p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return get16(p) | ((uint32_t)get16(p + 2) << 16); }

static int same_mac(const uint8_t *a, const uint8_t *b) { return !memcmp(a, b, ADHOCLINK_MAC_LEN); }

int adhoclink_active(void)
{
   return psplink_has_bus();
}

void adhoclink_reset(void)
{
   int i;

   memset(&net, 0, sizeof(net));
   for (i = 0; i < SOCKETS; i++)
      sockets[i].type = FREE;
}

int adhoclink_state(int part, void **data, size_t *len)
{
   struct link_socket *s;

   if (part == 0)
   {
      *data = &net;
      *len  = sizeof(net);
      return 1;
   }
   if (part > 2 * SOCKETS)
      return 0;
   s     = &sockets[(part - 1) / 2];
   *data = part & 1 ? (void *)s : (void *)s->buffer;
   *len  = part & 1 ? offsetof(struct link_socket, buffer) : s->type != FREE && s->used ? BUFFER : 0;
   return 1;
}

size_t adhoclink_state_size(void)
{
   return sizeof(net) + sizeof(sockets);
}

int adhoclink_socket_number(const void *socket)
{
   return socket ? (int)((const struct link_socket *)socket - sockets) + 1 : 0;
}

void *adhoclink_socket(int number)
{
   return number > 0 && number <= SOCKETS ? &sockets[number - 1] : NULL;
}

/* ---- buffers ---- */

static void buffer_put(struct link_socket *s, const void *data, uint32_t len)
{
   uint32_t at   = (s->first + s->used) & (BUFFER - 1);
   uint32_t part = BUFFER - at < len ? BUFFER - at : len;

   memcpy(s->buffer + at, data, part);
   memcpy(s->buffer, (const uint8_t *)data + part, len - part);
   s->used += len;
}

static void buffer_look(const struct link_socket *s, void *data, uint32_t len)
{
   uint32_t part = BUFFER - s->first < len ? BUFFER - s->first : len;

   memcpy(data, s->buffer + s->first, part);
   memcpy((uint8_t *)data + part, s->buffer, len - part);
}

static void buffer_get(struct link_socket *s, void *data, uint32_t len)
{
   buffer_look(s, data, len);
   s->first  = (s->first + len) & (BUFFER - 1);
   s->used  -= len;
}

static struct link_socket *new_socket(int type, uint16_t port)
{
   int i;

   for (i = 0; i < SOCKETS; i++)
   {
      struct link_socket *s = &sockets[i];

      if (s->type != FREE)
         continue;
      memset(s, 0, offsetof(struct link_socket, buffer));
      s->type = (uint8_t)type;
      s->port = port;
      return s;
   }
   return NULL;
}

/* ---- the air ---- */

static void hear(const uint8_t *src, unsigned kind, const uint8_t *body, uint32_t len);

/* A game may talk to its own console: that needs no air. */
static int say(const uint8_t *dst, unsigned kind, const uint8_t *body, uint32_t len)
{
   if (dst && same_mac(dst, psplink_own_mac()))
   {
      hear(dst, kind, body, len);
      return 1;
   }
   return psplink_send(dst, kind, body, len);
}

static int say_ptp(const struct link_socket *s, int what, uint32_t number, const void *data, uint32_t len)
{
   uint8_t body[PSPLINK_MAX_BODY];

   memset(body, 0, PTP_HEAD);
   body[0] = (uint8_t)what;
   body[1] = s->connector;
   put32(body + 4, s->number);
   put16(body + 8, s->port);
   put16(body + 10, s->peer_port);
   put32(body + 12, number);
   if (len)
      memcpy(body + PTP_HEAD, data, len);
   return say(s->peer, KIND_PTP, body, PTP_HEAD + len);
}

/* ---- datagrams ---- */

static void hear_datagram(const uint8_t *src, unsigned from, unsigned to, const uint8_t *data, uint32_t len)
{
   uint8_t record[PDP_RECORD];
   int     i;

   for (i = 0; i < SOCKETS; i++)
   {
      struct link_socket *s = &sockets[i];

      if (s->type != PDP || s->port != to)
         continue;
      /* a full buffer loses it, as on the PSP */
      if (PDP_RECORD + len > BUFFER - s->used)
         return;
      put16(record, len);
      put16(record + 2, from);
      memcpy(record + 4, src, ADHOCLINK_MAC_LEN);
      buffer_put(s, record, PDP_RECORD);
      buffer_put(s, data, len);
      s->payload += len;
      return;
   }
}

static void hear_pdp(const uint8_t *src, const uint8_t *body, uint32_t len)
{
   uint32_t total, at;

   if (len <= PDP_HEAD)
      return;
   total = get16(body + 4);
   at    = get16(body + 6);
   len  -= PDP_HEAD;
   if (total > PDP_MAX || len > total || at > total - len)
      return;
   if (len == total)
   {
      hear_datagram(src, get16(body), get16(body + 2), body + PDP_HEAD, len);
      return;
   }
   /* the pieces of one follow each other */
   if (at == 0)
   {
      memcpy(net.piece_from, src, ADHOCLINK_MAC_LEN);
      net.piece_have = 0;
   }
   if (at != net.piece_have || !same_mac(src, net.piece_from))
      return;
   memcpy(net.piece + at, body + PDP_HEAD, len);
   net.piece_have = at + len;
   if (net.piece_have == total)
   {
      hear_datagram(src, get16(body), get16(body + 2), net.piece, total);
      net.piece_have = 0;
   }
}

void *adhoclink_pdp_create(uint16_t port)
{
   if (!port)
      port = (uint16_t)(0xC000 + (net.next_port++ & 0x3FFF));
   return new_socket(PDP, port);
}

void adhoclink_pdp_delete(void *pdp)
{
   ((struct link_socket *)pdp)->type = FREE;
}

int adhoclink_pdp_send(void *pdp, const uint8_t *mac, uint16_t port, const void *data, int len)
{
   const struct link_socket *s = (const struct link_socket *)pdp;
   uint8_t body[PSPLINK_MAX_BODY];
   int     at = 0;

   if (len < 0 || len > PDP_MAX)
      return ADHOCLINK_NO_ROOM;
   put16(body, s->port);
   put16(body + 2, port);
   put16(body + 4, (unsigned)len);
   while (at < len)
   {
      int part = len - at < PSPLINK_MAX_BODY - PDP_HEAD ? len - at : PSPLINK_MAX_BODY - PDP_HEAD;

      put16(body + 6, (unsigned)at);
      memcpy(body + PDP_HEAD, (const uint8_t *)data + at, (size_t)part);
      /* nobody there, or too much for a frame's air: lost, as in any air */
      if (!say(mac, KIND_PDP, body, (uint32_t)(PDP_HEAD + part)))
         break;
      at += part;
   }
   return ADHOCLINK_OK;
}

int adhoclink_pdp_next_size(void *pdp)
{
   const struct link_socket *s = (const struct link_socket *)pdp;
   uint8_t record[PDP_RECORD];

   if (!s->used)
      return 0;
   buffer_look(s, record, PDP_RECORD);
   return (int)get16(record);
}

int adhoclink_pdp_buffered(void *pdp)
{
   return (int)((const struct link_socket *)pdp)->payload;
}

int adhoclink_pdp_recv(void *pdp, uint8_t *mac, int *port, void *data, int *len)
{
   struct link_socket *s = (struct link_socket *)pdp;
   uint8_t  record[PDP_RECORD];
   uint32_t size, part;

   if (!s->used)
      return ADHOCLINK_WOULD_BLOCK;
   buffer_get(s, record, PDP_RECORD);
   size = get16(record);
   part = *len < 0 ? 0 : (uint32_t)*len < size ? (uint32_t)*len : size;
   buffer_get(s, data, part);
   /* what does not fit is lost */
   s->first    = (s->first + (size - part)) & (BUFFER - 1);
   s->used    -= size - part;
   s->payload -= size;
   *port = (int)get16(record + 2);
   memcpy(mac, record + 4, ADHOCLINK_MAC_LEN);
   *len = (int)part;
   return part < size ? ADHOCLINK_TRUNCATED : ADHOCLINK_OK;
}

/* ---- streams ---- */

static struct link_socket *stream_of(const uint8_t *peer, uint32_t number, int connector)
{
   int i;

   for (i = 0; i < SOCKETS; i++)
   {
      struct link_socket *s = &sockets[i];

      if (s->type == PTP && s->number == number && s->connector == connector && same_mac(s->peer, peer))
         return s;
   }
   return NULL;
}

static struct link_socket *listener_at(unsigned port)
{
   int i;

   for (i = 0; i < SOCKETS; i++)
      if (sockets[i].type == LISTEN && sockets[i].port == port)
         return &sockets[i];
   return NULL;
}

static void hear_ptp(const uint8_t *src, const uint8_t *body, uint32_t len)
{
   struct link_socket *s;
   uint32_t number;

   if (len < PTP_HEAD)
      return;
   number = get32(body + 12);
   s      = stream_of(src, get32(body + 4), !body[1]);
   if (body[0] == PTP_CONNECT)
   {
      if (!s)
      {
         if (!body[1] || !listener_at(get16(body + 10)) || !(s = new_socket(PTP, (uint16_t)get16(body + 10))))
            return;
         s->state     = OPEN;
         s->number    = get32(body + 4);
         s->peer_port = (uint16_t)get16(body + 8);
         memcpy(s->peer, src, ADHOCLINK_MAC_LEN);
      }
      say_ptp(s, PTP_ACCEPT, 0, NULL, 0);
      return;
   }
   if (!s)
      return;
   switch (body[0])
   {
      case PTP_ACCEPT:
         if (s->state == CONNECTING)
            s->state = OPEN;
         break;
      case PTP_DATA:
         len -= PTP_HEAD;
         if (s->state != OPEN)
            break;
         /* a hole: it was more than the air held */
         if (number != s->received || len > BUFFER - s->used)
         {
            say_ptp(s, PTP_CLOSE, 0, NULL, 0);
            s->state = DEAD;
            break;
         }
         buffer_put(s, body + PTP_HEAD, len);
         s->received += len;
         break;
      case PTP_WINDOW:
         s->read_there = number;
         break;
      case PTP_CLOSE:
         s->state = DEAD;
         break;
   }
}

void *adhoclink_ptp_listen(uint16_t port)
{
   return new_socket(LISTEN, port);
}

static struct link_socket *request_for(const struct link_socket *listener)
{
   int i;

   for (i = 0; i < SOCKETS; i++)
   {
      struct link_socket *s = &sockets[i];

      if (s->type == PTP && !s->connector && !s->accepted && s->port == listener->port)
         return s;
   }
   return NULL;
}

int adhoclink_ptp_has_request(void *listener)
{
   return request_for((const struct link_socket *)listener) != NULL;
}

void *adhoclink_ptp_accept(void *listener, uint8_t *mac, int *port)
{
   struct link_socket *s = request_for((const struct link_socket *)listener);

   if (!s)
      return NULL;
   s->accepted = 1;
   memcpy(mac, s->peer, ADHOCLINK_MAC_LEN);
   *port = s->peer_port;
   return s;
}

void adhoclink_ptp_listen_close(void *listener)
{
   struct link_socket *l = (struct link_socket *)listener, *s;

   while ((s = request_for(l)) != NULL)
      adhoclink_ptp_close(s);
   l->type = FREE;
}

static void ask(struct link_socket *s)
{
   s->asked = net.frame;
   say_ptp(s, PTP_CONNECT, 0, NULL, 0);
}

void *adhoclink_ptp_connect(uint16_t port, const uint8_t *mac, uint16_t peer_port)
{
   struct link_socket *s = new_socket(PTP, port);

   if (!s)
      return NULL;
   s->connector = 1;
   s->accepted  = 1;
   s->state     = CONNECTING;
   s->number    = net.next_number++;
   s->peer_port = peer_port;
   memcpy(s->peer, mac, ADHOCLINK_MAC_LEN);
   ask(s);
   return s;
}

int adhoclink_ptp_connected(void *ptp)
{
   return ((const struct link_socket *)ptp)->state != CONNECTING;
}

int adhoclink_ptp_is_dead(void *ptp)
{
   return ((const struct link_socket *)ptp)->state == DEAD;
}

static uint32_t room_there(const struct link_socket *s)
{
   return BUFFER - (s->sent - s->read_there);
}

int adhoclink_ptp_can_send(void *ptp)
{
   const struct link_socket *s = (const struct link_socket *)ptp;

   return s->state == OPEN && room_there(s) != 0 && (same_mac(s->peer, psplink_own_mac()) || psplink_room(PTP_LEAST));
}

int adhoclink_ptp_send(void *ptp, const void *data, int *len)
{
   struct link_socket *s = (struct link_socket *)ptp;
   uint32_t want, done = 0;

   if (s->state == DEAD)
      return ADHOCLINK_DEAD;
   want = *len < 0 ? 0 : (uint32_t)*len;
   while (s->state == OPEN && done < want)
   {
      uint32_t part = want - done;

      if (part > PSPLINK_MAX_BODY - PTP_HEAD)
         part = PSPLINK_MAX_BODY - PTP_HEAD;
      if (part > room_there(s))
         part = room_there(s);
      /* a stream waits here, and not in the air's queue before what the
       * other sockets have to say */
      if (!same_mac(s->peer, psplink_own_mac()) && !psplink_room(PTP_HEAD + part))
      {
         if (part <= PTP_LEAST || !psplink_room(PTP_LEAST))
            break;
         part = PTP_LEAST - PTP_HEAD;
      }
      if (!part || !say_ptp(s, PTP_DATA, s->sent, (const uint8_t *)data + done, part))
         break;
      s->sent += part;
      done    += part;
   }
   if (!done && want)
      return ADHOCLINK_WOULD_BLOCK;
   *len = (int)done;
   return ADHOCLINK_OK;
}

int adhoclink_ptp_buffered(void *ptp)
{
   const struct link_socket *s = (const struct link_socket *)ptp;

   return !s->used && s->state == DEAD ? ADHOCLINK_DEAD : (int)s->used;
}

int adhoclink_ptp_recv(void *ptp, void *data, int *len)
{
   struct link_socket *s = (struct link_socket *)ptp;
   uint32_t part = *len < 0 ? 0 : (uint32_t)*len;

   /* what came before the end is still there to read */
   if (!s->used)
      return s->state == DEAD ? ADHOCLINK_DEAD : ADHOCLINK_WOULD_BLOCK;
   if (part > s->used)
      part = s->used;
   buffer_get(s, data, part);
   *len = (int)part;
   return ADHOCLINK_OK;
}

void adhoclink_ptp_close(void *ptp)
{
   struct link_socket *s = (struct link_socket *)ptp;

   if (s->state != DEAD)
      say_ptp(s, PTP_CLOSE, 0, NULL, 0);
   s->type = FREE;
}

/* ---- groups ---- */

static struct adhoclink_event *new_event(int type)
{
   struct adhoclink_event *event;

   if (net.event_count >= EVENTS)
      return NULL;
   event = &net.events[(net.event_first + net.event_count++) % EVENTS];
   memset(event, 0, sizeof(*event));
   event->type = type;
   return event;
}

int adhoclink_next_event(struct adhoclink_event *event)
{
   if (!net.event_count)
      return 0;
   *event = net.events[net.event_first];
   net.event_first = (net.event_first + 1) % EVENTS;
   net.event_count--;
   return 1;
}

static void hear_group(const uint8_t *src, const uint8_t *body, uint32_t len)
{
   struct link_member *m = NULL, *unused = NULL;
   int i;

   if (len != GROUP_BODY)
      return;
   for (i = 0; i < MEMBERS && !m; i++)
   {
      if (net.members[i].used && same_mac(net.members[i].mac, src))
         m = &net.members[i];
      else if (!net.members[i].used && !unused)
         unused = &net.members[i];
   }
   if (!m)
   {
      if (!unused)
         return;
      m = unused;
      memset(m, 0, sizeof(*m));
      m->used = 1;
      memcpy(m->mac, src, ADHOCLINK_MAC_LEN);
      net.tell = 1;
   }
   memcpy(m->product, body, ADHOCLINK_PRODUCT_LEN);
   m->in_group = body[9] != 0;
   memcpy(m->group, body + 10, ADHOCLINK_GROUP_LEN);
   memcpy(m->bssid, body + 18, ADHOCLINK_MAC_LEN);
   /* it said so in the frame before this one */
   m->since = net.frame - 1 - get32(body + 24);
}

static void tell_group(void)
{
   uint8_t body[GROUP_BODY];

   memcpy(body, net.product, ADHOCLINK_PRODUCT_LEN);
   body[9] = net.in_group;
   memcpy(body + 10, net.group, ADHOCLINK_GROUP_LEN);
   memcpy(body + 18, net.bssid, ADHOCLINK_MAC_LEN);
   put32(body + 24, net.frame - net.since);
   say(NULL, KIND_GROUP, body, GROUP_BODY);
   net.tell = 0;
}

void adhoclink_login(const uint8_t *product)
{
   memcpy(net.product, product, ADHOCLINK_PRODUCT_LEN);
   net.online = 1;
   net.tell   = 1;
}

void adhoclink_join(const uint8_t *group)
{
   memcpy(net.group, group, ADHOCLINK_GROUP_LEN);
   memcpy(net.bssid, psplink_own_mac(), ADHOCLINK_MAC_LEN);
   net.since    = net.frame;
   net.in_group = 1;
   net.joining  = 1;
   net.tell     = 1;
}

void adhoclink_leave(void)
{
   int i;

   /* the game forgets its peers by itself */
   for (i = 0; i < MEMBERS; i++)
      net.members[i].joined = 0;
   net.in_group = 0;
   net.joining  = 0;
   net.tell     = 1;
}

void adhoclink_logout(void)
{
   adhoclink_leave();
   net.scanning    = 0;
   net.event_count = 0;
}

void adhoclink_scan(void)
{
   net.scanning = 1;
}

static int with_us(const struct link_member *m)
{
   return m->used && m->in_group && !memcmp(m->group, net.group, ADHOCLINK_GROUP_LEN)
      && !memcmp(m->product, net.product, ADHOCLINK_PRODUCT_LEN);
}

/* a was in the group before b, by the frame and then by the address */
static int before(uint32_t a, const uint8_t *a_mac, uint32_t b, const uint8_t *b_mac)
{
   return a != b ? (int32_t)(a - b) < 0 : memcmp(a_mac, b_mac, ADHOCLINK_MAC_LEN) < 0;
}

static void peer_joined(struct link_member *m)
{
   struct psplink_station  stations[PSPLINK_STATIONS];
   struct adhoclink_event *event = new_event(ADHOCLINK_PEER_JOINED);
   unsigned i, n;

   if (!event)
      return;
   m->joined     = 1;
   event->number = (int)(m - net.members) + 1;
   memcpy(event->mac, m->mac, ADHOCLINK_MAC_LEN);
   n = psplink_stations(stations, PSPLINK_STATIONS);
   for (i = 0; i < n; i++)
      if (same_mac(stations[i].mac, m->mac))
         memcpy(event->nick, stations[i].nick, ADHOCLINK_NICK_LEN);
}

/* The next of those who were there before this console (the last one of them
 * first, as the ad hoc server tells) or who came after it (the first one
 * first). */
static struct link_member *next_peer(int earlier)
{
   struct link_member *best = NULL;
   int i;

   for (i = 0; i < MEMBERS; i++)
   {
      struct link_member *m = &net.members[i];

      if (!with_us(m) || m->joined || before(m->since, m->mac, net.since, psplink_own_mac()) != earlier)
         continue;
      if (!best || before(m->since, m->mac, best->since, best->mac) != earlier)
         best = m;
   }
   return best;
}

static void groups_frame(void)
{
   struct adhoclink_event *event;
   struct link_member     *m;
   int i, j;

   for (i = 0; i < MEMBERS; i++)
   {
      m = &net.members[i];
      if (!m->used)
         continue;
      if (m->joined && (!net.in_group || !with_us(m) || !psplink_present(m->mac)))
      {
         event = new_event(ADHOCLINK_PEER_LEFT);
         if (!event)
            continue;
         event->number = i + 1;
         m->joined     = 0;
      }
      if (!psplink_present(m->mac))
         m->used = 0;
   }

   if (net.joining && net.frame - net.since >= JOIN_FRAMES)
   {
      while ((m = next_peer(1)) != NULL)
      {
         peer_joined(m);
         if (!m->joined)
            break;
      }
      /* the group's address is that of the console that made it */
      for (i = 0; i < MEMBERS; i++)
      {
         m = &net.members[i];
         if (with_us(m) && before(m->since, m->mac, net.since, psplink_own_mac()))
            memcpy(net.bssid, m->bssid, ADHOCLINK_MAC_LEN);
      }
      if ((event = new_event(ADHOCLINK_JOINED)) != NULL)
      {
         memcpy(event->mac, net.bssid, ADHOCLINK_MAC_LEN);
         net.joining = 0;
         net.tell    = 1;
      }
   }
   if (net.in_group && !net.joining)
   {
      while ((m = next_peer(0)) != NULL || (m = next_peer(1)) != NULL)
      {
         peer_joined(m);
         if (!m->joined)
            break;
      }
   }

   if (net.scanning)
   {
      for (i = 0; i < MEMBERS; i++)
         net.members[i].seen = 0;
      for (i = 0; i < MEMBERS; i++)
      {
         m = &net.members[i];
         if (!m->used || !m->in_group || m->seen || memcmp(m->product, net.product, ADHOCLINK_PRODUCT_LEN))
            continue;
         for (j = i; j < MEMBERS; j++)
            if (!memcmp(net.members[j].group, m->group, ADHOCLINK_GROUP_LEN))
               net.members[j].seen = 1;
         if ((event = new_event(ADHOCLINK_GROUP_FOUND)) != NULL)
         {
            memcpy(event->mac, m->bssid, ADHOCLINK_MAC_LEN);
            memcpy(event->group, m->group, ADHOCLINK_GROUP_LEN);
         }
      }
      if (new_event(ADHOCLINK_SCAN_DONE))
         net.scanning = 0;
   }

   if (net.online && (net.tell || net.frame % GROUP_FRAMES == 0))
      tell_group();
}

/* ---- the frame ---- */

static void hear(const uint8_t *src, unsigned kind, const uint8_t *body, uint32_t len)
{
   switch (kind)
   {
      case KIND_GROUP:
         hear_group(src, body, len);
         break;
      case KIND_PDP:
         hear_pdp(src, body, len);
         break;
      case KIND_PTP:
         hear_ptp(src, body, len);
         break;
   }
}

void adhoclink_frame(void)
{
   struct psplink_msg msg;
   int i;

   if (!adhoclink_active())
      return;
   net.frame++;
   while (psplink_next(&msg))
      hear(msg.src, msg.kind, msg.body, msg.len);
   groups_frame();
   for (i = 0; i < SOCKETS; i++)
   {
      struct link_socket *s = &sockets[i];
      const uint32_t   read = s->received - s->used;

      if (s->type != PTP)
         continue;
      if (s->state == CONNECTING && net.frame - s->asked >= CONNECT_FRAMES)
         ask(s);
      else if (s->state == OPEN && !same_mac(s->peer, psplink_own_mac()) && !psplink_present(s->peer))
         s->state = DEAD;
      else if (s->state == OPEN && read != s->told && say_ptp(s, PTP_WINDOW, read, NULL, 0))
         s->told = read;
   }
}
