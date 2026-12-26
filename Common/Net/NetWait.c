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

#include <retro_posix_source.h>

#include "ppsspp_config.h"

/* First, so Windows gets its socket error codes instead of the CRT's. */
#include "Common/Net/SocketCompat.h"

#include <stdlib.h>
#include <string.h>

#include <net/net_socket.h>

#include "Common/HostClock.h"
#include "Common/Net/NetWait.h"

/* As many as this without allocating */
#define FEW_SOCKETS 32

bool wake_socket_open(wake_socket_t *wake)
{
	struct sockaddr_in addr;
	socklen_t len    = sizeof(addr);
	const intptr_t s = (intptr_t)socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

	wake->fd = -1;
	if (s == (intptr_t)INVALID_SOCKET)
		return false;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family      = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind((SOCKET)s, (struct sockaddr *)&addr, sizeof(addr)) != 0
			|| getsockname((SOCKET)s, (struct sockaddr *)&addr, &len) != 0
			|| connect((SOCKET)s, (struct sockaddr *)&addr, sizeof(addr)) != 0
			|| !socket_nonblock((int)s))
	{
		closesocket((SOCKET)s);
		return false;
	}
	wake->fd = s;
	return true;
}

void wake_socket_close(wake_socket_t *wake)
{
	if (wake->fd != -1)
		closesocket((SOCKET)wake->fd);
	wake->fd = -1;
}

void wake_socket_wake(wake_socket_t *wake)
{
	const char b = 1;

	/* Not blocking: with the buffer full, a wake is already pending. */
	if (wake->fd != -1)
		(void)!send((SOCKET)wake->fd, &b, 1, MSG_NOSIGNAL);
}

void wake_socket_drain(wake_socket_t *wake)
{
	char buf[64];

	if (wake->fd != -1)
		while (recv((SOCKET)wake->fd, buf, sizeof(buf), 0) > 0)
			;
}

void cancel_token_init(cancel_token_t *cancel)
{
	retro_atomic_int_init(&cancel->cancelled, 0);
	wake_socket_open(&cancel->wake);
}

void cancel_token_free(cancel_token_t *cancel)
{
	wake_socket_close(&cancel->wake);
}

void cancel_token_cancel(cancel_token_t *cancel)
{
	retro_atomic_store_release_int(&cancel->cancelled, 1);
	/* Never drained, so it stays readable from here on. */
	wake_socket_wake(&cancel->wake);
}

bool cancel_token_is_cancelled(const cancel_token_t *cancel)
{
	return cancel && retro_atomic_load_acquire_int((retro_atomic_int_t *)&cancel->cancelled) != 0;
}

static int wait_on(struct pollfd *fds, const uintptr_t *socks, u8 *ready, int count, bool for_write,
	int timeout_ms, const wake_socket_t *wake, const cancel_token_t *cancel)
{
	const u64 deadline = timeout_ms >= 0 ? HOST_CLOCK_USEC() + (u64)timeout_ms * 1000 : 0;
	int extra          = 0;
	int used           = 0;
	int left           = timeout_ms;
	int i, at, result;
	bool any;

	memset(fds, 0, (count + 2) * sizeof(*fds));
	if (wake)
		fds[extra++].fd = (SOCKET)wake->fd;
	if (cancel)
		fds[extra++].fd = (SOCKET)cancel->wake.fd;
	for (i = 0; i < extra; i++)
		fds[i].events = POLLIN;
	for (i = 0; i < count; i++)
	{
		if ((intptr_t)socks[i] == -1)
			continue;
		fds[extra + used].fd       = (SOCKET)socks[i];
		fds[extra + used++].events = for_write ? POLLOUT : POLLIN;
	}
	/* Only the time could end this, and that would be a sleep. */
	if (extra + used == 0)
		return NET_WAIT_FAILED;

	for (;;)
	{
		if (cancel_token_is_cancelled(cancel))
			return NET_WAIT_CANCELLED;
		result = socket_poll(fds, (unsigned)(extra + used), left);
		if (result < 0 && socket_errno != EINTR)
			return NET_WAIT_FAILED;
		if (cancel_token_is_cancelled(cancel))
			return NET_WAIT_CANCELLED;
		if (result > 0)
			break;
		if (timeout_ms >= 0)
		{
			const u64 now = HOST_CLOCK_USEC();

			if (result == 0 || now >= deadline)
				return NET_WAIT_TIMEOUT;
			left = (int)((deadline - now + 999) / 1000);
		}
	}

	any = false;
	for (i = 0, at = extra; i < count; i++)
	{
		bool set = false;

		if ((intptr_t)socks[i] != -1)
		{
			if (fds[at].revents & POLLNVAL)
				return NET_WAIT_FAILED;
			/* An error or a hangup can be read and written, too. */
			set = fds[at++].revents != 0;
		}
		if (ready)
			ready[i] = set;
		any |= set;
	}
	return any ? NET_WAIT_READY : NET_WAIT_CANCELLED;
}

int net_wait(const uintptr_t *socks, u8 *ready, int count, bool for_write, int timeout_ms,
	const wake_socket_t *wake, const cancel_token_t *cancel)
{
	struct pollfd few[FEW_SOCKETS + 2];
	struct pollfd *fds = few;
	int result;

	if (count < 0 || (count && !socks) || (wake && wake->fd == -1))
		return NET_WAIT_FAILED;
	if (cancel_token_is_cancelled(cancel))
		return NET_WAIT_CANCELLED;
	if (cancel && cancel->wake.fd == -1)
		return NET_WAIT_FAILED;
	if (ready)
		memset(ready, 0, count);
	if (count > FEW_SOCKETS)
		fds = (struct pollfd *)malloc((count + 2) * sizeof(*fds));
	if (!fds)
		return NET_WAIT_FAILED;
	result = wait_on(fds, socks, ready, count, for_write, timeout_ms, wake, cancel);
	if (fds != few)
		free(fds);
	return result;
}

intptr_t net_connect(const struct addrinfo *addresses, int timeout_ms, const cancel_token_t *cancel)
{
	uintptr_t socks[FEW_SOCKETS];
	u8 ready[FEW_SOCKETS];
	const u64 deadline = HOST_CLOCK_USEC() + (u64)timeout_ms * 1000;
	intptr_t connected = -1;
	int count          = 0;
	int waiting, i;

	for (; addresses && count < FEW_SOCKETS; addresses = addresses->ai_next)
	{
		intptr_t s;

		if (addresses->ai_family != AF_INET && addresses->ai_family != AF_INET6)
			continue;
		s = (intptr_t)socket(addresses->ai_family, SOCK_STREAM, IPPROTO_TCP);
		if (s == (intptr_t)INVALID_SOCKET)
			continue;
		if (!socket_nonblock((int)s) || (connect((SOCKET)s, addresses->ai_addr, (socklen_t)addresses->ai_addrlen) < 0
				&& !connectInProgress(socket_errno)))
		{
			closesocket((SOCKET)s);
			continue;
		}
		socks[count++] = (uintptr_t)s;
	}

	for (waiting = count; waiting > 0 && connected == -1; )
	{
		const u64 now  = HOST_CLOCK_USEC();
		const int left = now < deadline ? (int)((deadline - now + 999) / 1000) : 0;

		if (net_wait(socks, ready, count, true, left, NULL, cancel) != NET_WAIT_READY)
			break;
		for (i = 0; i < count && connected == -1; i++)
		{
			int error     = 0;
			socklen_t len = sizeof(error);

			if (!ready[i])
				continue;
			/* A refused connection can be written, too: SO_ERROR says which it was. */
			if (getsockopt((SOCKET)socks[i], SOL_SOCKET, SO_ERROR, (char *)&error, &len) == 0 && error == 0)
				connected = (intptr_t)socks[i];
			else
				closesocket((SOCKET)socks[i]);
			socks[i] = (uintptr_t)-1;
			waiting--;
		}
	}
	for (i = 0; i < count; i++)
		if ((intptr_t)socks[i] != -1)
			closesocket((SOCKET)socks[i]);
	return connected;
}
