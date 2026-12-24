/* Ad hoc networking over a frontend's link bus: the sockets the games open and
 * the groups they join, for consoles in one room (libretro/libretro_link.c).
 *
 * It stands where the ad hoc server and the relay stand on the internet. The
 * emulation thread calls all of it, inside a frame; nothing here waits, and
 * nothing depends on the host's clock, threads or sockets.
 *
 * The socket calls answer as the relay's client does (postoffice_client.h),
 * and never block. */

#ifndef ADHOC_LINK_H
#define ADHOC_LINK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ADHOCLINK_MAC_LEN      6
#define ADHOCLINK_PRODUCT_LEN  9
#define ADHOCLINK_GROUP_LEN    8
#define ADHOCLINK_NICK_LEN     128

/* AEMU_POSTOFFICE_CLIENT_*, by the same numbers */
#define ADHOCLINK_OK             0
#define ADHOCLINK_NO_ROOM        (-2)
#define ADHOCLINK_DEAD           (-3)
#define ADHOCLINK_WOULD_BLOCK    (-4)
#define ADHOCLINK_TRUNCATED      (-5)

/* The frontend has a bus: ad hoc goes over it, and not to a server. */
int adhoclink_active(void);
/* Forgets every socket and group. */
void adhoclink_reset(void);
/* Once a frame, before the game runs: takes what the frame brought. */
void adhoclink_frame(void);

/* A save state's: its parts from 0 on, each to be written, or read into place
 * in that order, as what a part holds says what the next ones are. A part may
 * be empty. Returns 0 past the last. */
int adhoclink_state(int part, void **data, size_t *len);
/* A socket by a number for the state, 0 for none */
int   adhoclink_socket_number(const void *socket);
void *adhoclink_socket(int number);
/* The most the parts come to */
size_t adhoclink_state_size(void);

/* Datagrams (PDP). A port of 0 is given one of its own. */
void *adhoclink_pdp_create(uint16_t port);
void  adhoclink_pdp_delete(void *pdp);
int   adhoclink_pdp_send(void *pdp, const uint8_t *mac, uint16_t port, const void *data, int len);
int   adhoclink_pdp_recv(void *pdp, uint8_t *mac, int *port, void *data, int *len);
int   adhoclink_pdp_next_size(void *pdp);
int   adhoclink_pdp_buffered(void *pdp);

/* Streams (PTP). connect returns at once with a stream that is not there yet:
 * it asks again until somebody listens, as the PSP does, or until it is closed. */
void *adhoclink_ptp_listen(uint16_t port);
int   adhoclink_ptp_has_request(void *listener);
void *adhoclink_ptp_accept(void *listener, uint8_t *mac, int *port);
void  adhoclink_ptp_listen_close(void *listener);
void *adhoclink_ptp_connect(uint16_t port, const uint8_t *mac, uint16_t peer_port);
int   adhoclink_ptp_connected(void *ptp);
/* *len: how much was taken, less than asked for when the peer's buffer fills */
int   adhoclink_ptp_send(void *ptp, const void *data, int *len);
int   adhoclink_ptp_recv(void *ptp, void *data, int *len);
int   adhoclink_ptp_buffered(void *ptp);
int   adhoclink_ptp_can_send(void *ptp);
int   adhoclink_ptp_is_dead(void *ptp);
void  adhoclink_ptp_close(void *ptp);

/* Groups. What comes of these calls arrives as events in later frames. */
void adhoclink_login(const uint8_t *product);
/* Out of the group, with no more events */
void adhoclink_logout(void);
void adhoclink_join(const uint8_t *group);
void adhoclink_leave(void);
void adhoclink_scan(void);

enum adhoclink_event_type
{
   ADHOCLINK_PEER_JOINED = 1,  /* mac, nick, number */
   ADHOCLINK_PEER_LEFT,        /* number */
   ADHOCLINK_JOINED,           /* mac: the group's */
   ADHOCLINK_GROUP_FOUND,      /* mac: the group's; group */
   ADHOCLINK_SCAN_DONE
};

struct adhoclink_event
{
   int     type;
   int     number;             /* a console's, from 1, for as long as it is heard */
   uint8_t mac[ADHOCLINK_MAC_LEN];
   uint8_t group[ADHOCLINK_GROUP_LEN];
   char    nick[ADHOCLINK_NICK_LEN];
};

int adhoclink_next_event(struct adhoclink_event *event);

#ifdef __cplusplus
}
#endif

#endif
