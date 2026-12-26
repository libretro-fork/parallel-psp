/* Copyright (c) 2026- PPSSPP Project.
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
#include <retro_atomic.h>
#include <stdint.h>

#include "Common/CommonTypes.h"

/* Waiting on sockets, which another thread can end. */

struct addrinfo;

#ifdef __cplusplus
extern "C" {
#endif

/* A loopback UDP socket connected to itself: another thread makes it readable, which wakes the
 * wait it is in. fd is -1 if there is none, and waiting for it then fails. */
typedef struct
{
	intptr_t fd;
} wake_socket_t;

bool wake_socket_open(wake_socket_t *wake);
void wake_socket_close(wake_socket_t *wake);
/* Any thread. Wakes stack up into one until drained. */
void wake_socket_wake(wake_socket_t *wake);
/* The waiting thread, after it wakes and before it looks at its state. */
void wake_socket_drain(wake_socket_t *wake);

/* Ends every wait it is in, for good. */
typedef struct
{
	retro_atomic_int_t cancelled;
	wake_socket_t wake;
} cancel_token_t;

void cancel_token_init(cancel_token_t *cancel);
void cancel_token_free(cancel_token_t *cancel);
/* Any thread */
void cancel_token_cancel(cancel_token_t *cancel);
/* NULL is never cancelled. */
bool cancel_token_is_cancelled(const cancel_token_t *cancel);

enum
{
	NET_WAIT_READY,
	NET_WAIT_TIMEOUT,
	NET_WAIT_CANCELLED, /* or woken */
	NET_WAIT_FAILED
};

#define NET_WAIT_FOREVER -1

/* Until one of the sockets can be read (or written), wake or cancel (either can be NULL) ends it, or
 * the time is over. Sockets of -1 are skipped. ready, if not NULL, says which ones are. */
int net_wait(const uintptr_t *socks, u8 *ready, int count, bool for_write, int timeout_ms,
	const wake_socket_t *wake, const cancel_token_t *cancel);

/* Tries all addresses at once: the socket of the first that answers, not blocking, or -1. */
intptr_t net_connect(const struct addrinfo *addresses, int timeout_ms, const cancel_token_t *cancel);

#ifdef __cplusplus
}
#endif
