/* The client of the ad hoc relay (aemu_postoffice). See README.md, and LICENSE.txt for the GPL 3.
 *
 * The emulation thread calls all of it. Nothing here waits. */

#pragma once

#include <boolean.h>
#include <stdint.h>

/* The most that one datagram has */
#define AEMU_POSTOFFICE_PDP_BLOCK_MAX (10 * 1024)

enum aemu_postoffice_client_errors
{
	AEMU_POSTOFFICE_CLIENT_OK = 0,
	AEMU_POSTOFFICE_CLIENT_OUT_OF_MEMORY = -2,
	AEMU_POSTOFFICE_CLIENT_SESSION_DEAD = -3,
	AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK = -4,
	AEMU_POSTOFFICE_CLIENT_SESSION_DATA_TRUNC = -5,
	AEMU_POSTOFFICE_CLIENT_SESSION_NETWORK = -6
};

/* Both in network order */
struct aemu_post_office_sock_addr
{
	uint32_t addr;
	uint16_t port;
};

/* Closes all there are. */
void aemu_post_office_reset(void);
/* Once a frame: goes on with what is connecting, and with what hasn't been sent yet. */
void aemu_post_office_frame(void);
/* Of any of them: WOULD_BLOCK while it connects, NETWORK if that failed, and OK once it was there, even if it has ended since. */
int aemu_post_office_state(void *session);

/* These return at once, with one that isn't connected yet. NULL, with the reason in error, if there can't be one. */
void *pdp_create_v4(const struct aemu_post_office_sock_addr *relay, const char *mac, int port, int *error);
void *ptp_listen_v4(const struct aemu_post_office_sock_addr *relay, const char *mac, int port, int *error);
/* A stream is there once the other console has accepted it. */
void *ptp_connect_v4(const struct aemu_post_office_sock_addr *relay, const char *mac, int port, const char *peer, int peer_port, int *error);

/* What is on its way out still goes there. */
void pdp_delete(void *pdp);
void ptp_close(void *ptp);
void ptp_listen_close(void *listener);

/* Datagrams. The first ones are taken before it is connected. */
int pdp_send(void *pdp, const char *mac, int port, const char *data, int size);
int pdp_recv(void *pdp, char *mac, int *port, char *data, int *size);
/* 0 if none is there */
int pdp_peek_next_size(void *pdp);
/* Of all that are there */
int pdp_buffered_data_size(void *pdp);
bool pdp_can_send(void *pdp);

/* size comes back as what was taken. */
int ptp_send(void *ptp, const char *data, int *size);
int ptp_recv(void *ptp, char *data, int *size);
int ptp_peek_next_size(void *ptp);
bool ptp_can_send(void *ptp);

/* 1 if ptp_accept has one to give. It answers NULL and WOULD_BLOCK if not. */
int ptp_listen_has_request(void *listener);
void *ptp_accept(void *listener, char *mac, int *port, int *state);
