/* Copyright (c) 2013- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */
#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Core/HLE/AdhocC.h"
#include "Core/HLE/proAdhoc.h"

/* Ad hoc's sockets, over the host's own, a relay, or the consoles that a frontend links. Everything here tries once and
 * never blocks: waiting is up to sceNetAdhoc.c. A socket goes by its ID, from 1, which has to be valid. */

enum
{
	ADHOC_DONE,
	ADHOC_AGAIN,                 /* it would block */
	ADHOC_FAILED,
	ADHOC_TOO_SMALL              /* what came doesn't fit */
};

/* One that a datagram or a connection goes to */
typedef struct
{
	u32 ip;
	u16 port;                  /* as the game has it */
	u16 offset;                /* what is added to that on its host */
	SceNetEtherAddr mac;
} adhoc_target_t;

#ifdef __cplusplus
extern "C" {
#endif

/* Over which of them, as the settings have it */
void adhoc_sockets_init(void);
void adhoc_sockets_start(void);
void adhoc_sockets_free(void);
/* On a link again, after a load */
void adhoc_sockets_on_link(void);

/* NULL if there is none. */
AdhocSocket *adhoc_socket(int id);

/* These return the ID, or an error. port can be 0 for any, and the socket then has the one it got. */
int adhoc_pdp_create(const SceNetEtherAddr *mac, int port, int size, int nonblocking);
int adhoc_ptp_open(const SceNetEtherAddr *mac, int port, const SceNetEtherAddr *peer, int peer_port, int size, int interval, int count, int nonblocking);
int adhoc_ptp_listen(const SceNetEtherAddr *mac, int port, int size, int interval, int count, int backlog, int nonblocking);
void adhoc_socket_close(int id);

int adhoc_pdp_send(int id, const adhoc_target_t *to, const void *data, int size);
/* size is the room there is, and then what there was. mac and port can be NULL. */
int adhoc_pdp_recv(int id, SceNetEtherAddr *mac, u16 *port, void *data, int *size);
/* size becomes how much was taken. ADHOC_FAILED for a stream that has ended. */
int adhoc_ptp_send(int id, const void *data, int *size);
int adhoc_ptp_recv(int id, void *data, int *size);
/* mac and port can be NULL. */
int adhoc_ptp_accept(int id, SceNetEtherAddr *mac, u16 *port, int *new_id);
/* The first attempt: 0, SCE_NET_ADHOC_ERROR_WOULD_BLOCK, or an error. to gets where it goes. */
int adhoc_ptp_connect(int id, adhoc_target_t *to);
/* And the next ones. ADHOC_DONE, or ADHOC_AGAIN. */
int adhoc_ptp_connect_again(int id, const adhoc_target_t *to);
int adhoc_ptp_flush(int id);

/* For the game's lists of sockets: how much there is to receive, and for a stream whether it is there */
void adhoc_pdp_update(int id);
void adhoc_ptp_update(int id);

/* How many of them have something, or an error */
int adhoc_poll(SceNetAdhocPollSd *sockets, int count);
bool adhoc_can_send(int id);
bool adhoc_can_recv(int id);

#ifdef __cplusplus
}
#endif
