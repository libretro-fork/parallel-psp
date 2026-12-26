/* Copyright (c) 2012- PPSSPP Project.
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

#include "Common/Net/SocketCompat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/msvc.h>
#include <net/net_socket.h>
#include <retro_miscellaneous.h>

#include "Common/LogC.h"
#include "Common/Net/NetWait.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/NetInetConstants.h"
#include "Core/HLE/NetWaits.h"
#include "Core/HLE/sceNetInet.h"
#include "Core/MemMapC.h"

/* PSP can support up to 256 fds. Not a good idea to give out 0. */
#define SOCKETS         256
#define FIRST_SOCKET    1
#define ERROR_THREADS   64
#define PEERS           64
#define MOST_SEGMENTS   64
#define OPTION_BYTES    64
/* What a wait without a limit gets: these calls never blocked forever. */
#define WAIT_DEFAULT_US 5543210
#define CONNECT_US      5000000
#define DELAY_REASON    "workaround until blocking-socket"

/* What the host's poll says, in terms of select(): in its sets for errors, Winsock has the
 * connections that failed, and others have urgent data. */
#ifdef _WIN32
#define ASK_READ   POLLIN
#define CAN_READ   (POLLIN | POLLHUP)
#define CAN_WRITE  POLLOUT
#define ASK_EXCEPT 0
#define EXCEPT     POLLERR
#else
#define ASK_READ   POLLIN
#define CAN_READ   (POLLIN | POLLHUP | POLLERR)
#define CAN_WRITE  (POLLOUT | POLLERR)
#define ASK_EXCEPT POLLPRI
#define EXCEPT     POLLPRI
#endif

/* --- the guest's structures --- */

typedef struct
{
	u32 bits[SOCKETS / 32];
} fd_set_t;

typedef struct
{
	u32 seconds;
	u32 us;
} timeval_t;

typedef struct
{
	u8 length;
	u8 family;
	u16 port;                  /* big endian, as ip */
	u32 ip;
	u8 zero[8];
} address_t;

typedef struct
{
	u32 base;
	u32 length;
} segment_t;

typedef struct
{
	u32 name;                  /* an address, or 0 */
	u32 name_length;
	u32 segments;
	s32 segment_count;
	u32 control;
	u32 control_length;
	s32 flags;
} message_t;

typedef struct
{
	s32 fd;
	s16 events;
	s16 revents;
} pollfd_t;

/* --- sockets --- */

typedef struct
{
	bool used;
	bool nonblocking;          /* for the game: the host's never block */
	u32 serial;
	uintptr_t host;
} inet_socket_t;

typedef struct
{
	SceUID thread;
	int error;
} thread_error_t;

typedef struct
{
	int nfds;
	u32 addresses[3];          /* read, write, except */
	fd_set_t asked[3];
} select_wait_t;

typedef struct
{
	u32 fds;
	u32 count;
} poll_wait_t;

typedef struct
{
	int id;
	u32 serial;
} connect_wait_t;

typedef char check_select_size[sizeof(select_wait_t) <= NET_CHECK_BYTES ? 1 : -1];

bool netInetInited = false;

static inet_socket_t sockets[SOCKETS];
static u32 next_serial;
/* This is the PSP networking errno: each thread has its own. */
static thread_error_t errors[ERROR_THREADS];
static int next_error;

static inet_socket_t *find_socket(int id)
{
	return id >= FIRST_SOCKET && id < SOCKETS && sockets[id].used ? &sockets[id] : NULL;
}

static int bad_socket(int id)
{
	return hleLogError(LOG_sceNet, ERROR_INET_EBADF, "Bad socket #%d", id);
}

/* The id, or 0 if there is no room for it. */
static int add_socket(uintptr_t host)
{
	int i;

	for (i = FIRST_SOCKET; i < SOCKETS; i++)
	{
		if (sockets[i].used)
			continue;
		sockets[i].used        = true;
		sockets[i].nonblocking = false;
		sockets[i].serial      = ++next_serial;
		sockets[i].host        = host;
		return i;
	}
	ERROR_LOG(LOG_sceNet, "Ran out of socket handles! This is BAD.");
	closesocket((SOCKET)host);
	return 0;
}

static void close_socket(inet_socket_t *s)
{
	if (closesocket((SOCKET)s->host) != 0)
		ERROR_LOG(LOG_sceNet, "closesocket(%d) failed", (int)s->host);
	s->used = false;
}

static int last_error(SceUID thread)
{
	int i;

	for (i = 0; i < ERROR_THREADS; i++)
		if (errors[i].thread == thread)
			return errors[i].error;
	return 0;
}

/* Functions should only call this on error, NOT on success. Returns the PSP's errno. */
static int set_error(SceUID thread, int host_error)
{
	const int error = convertInetErrnoHost2PSP(host_error);
	int i;

	for (i = 0; i < ERROR_THREADS && errors[i].thread != thread; i++)
		;
	if (i == ERROR_THREADS)
	{
		i          = next_error;
		next_error = (next_error + 1) % ERROR_THREADS;
	}
	errors[i].thread = thread;
	errors[i].error  = error;
	DEBUG_LOG(LOG_sceNet, "errno set to %s (host: %d)", convertInetErrno2str(error), host_error);
	return error;
}

static int set_own_error(int host_error)
{
	return set_error(__KernelGetCurThread(), host_error);
}

static int fail(int host_error)
{
	set_own_error(host_error);
	return hleLogError(LOG_sceNet, -1);
}

/* What the host's call returned, having set its error if that is below 0. Nothing yet is no news. */
static int host_result(int result)
{
	const int error = result < 0 ? socket_errno : 0;

	if (result >= 0)
		return hleLogDebug(LOG_sceNet, result);
	if (set_own_error(error) == ERROR_INET_EAGAIN)
		return hleLogDebug(LOG_sceNet, result, "EAGAIN");
	return hleLogError(LOG_sceNet, result);
}

static void clear_sockets(void)
{
	int i;

	for (i = FIRST_SOCKET; i < SOCKETS; i++)
		if (sockets[i].used)
			close_socket(&sockets[i]);
	memset(errors, 0, sizeof(errors));
}

void __NetInetShutdown(void)
{
	if (!netInetInited)
		return;
	netInetInited = false;
	clear_sockets();
}

/* --- addresses --- */

/* For a log. Addresses out there aren't written out in full. */
static const char *address_name(char *out, size_t size, const struct sockaddr_in *address)
{
	const u8 *ip       = (const u8 *)&address->sin_addr;
	const bool private_ip = ip[0] == 10 || ip[0] == 127 || (ip[0] == 192 && ip[1] == 168)
		|| (ip[0] == 172 && (ip[1] & 0xF0) == 16) || (ip[0] == 169 && ip[1] == 254);

	if (private_ip)
		snprintf(out, size, "%u.%u.%u.%u:%u", ip[0], ip[1], ip[2], ip[3], ntohs(address->sin_port));
	else
		snprintf(out, size, "%u.%u.xx.%u:%u", ip[0], ip[1], ip[3], ntohs(address->sin_port));
	return out;
}

static void address_to_host(struct sockaddr_in *out, const address_t *in)
{
	memset(out, 0, sizeof(*out));
	out->sin_family = in->family;
	out->sin_port   = in->port;
	memcpy(&out->sin_addr, &in->ip, 4);
}

static void address_to_guest(address_t *out, const struct sockaddr_in *in, u32 length)
{
	memset(out, 0, sizeof(*out));
	out->length = (u8)length;
	out->family = (u8)in->sin_family;
	out->port   = in->sin_port;
	memcpy(&out->ip, &in->sin_addr, 4);
}

/* A length of the guest's, which can be more or less than an address has. */
static int address_length(s32 length)
{
	return length < 0 ? 0 : length > (int)sizeof(struct sockaddr_in) ? (int)sizeof(struct sockaddr_in) : length;
}

/* The guest's memory for the host's functions, NULL if it isn't all there. */
static char *guest_bytes(u32 address, u32 size)
{
	if (!IsValidRange(address, size))
		return NULL;
	PrepareVideoMemoryAccess(address, size);
	return (char *)GetPointerWriteUnchecked(address);
}

/* --- sceNetInet --- */

static int sceNetInetInit(void)
{
	if (netInetInited)
		return hleLogError(LOG_sceNet, SCE_NET_INET_ERROR_ALREADY_INITIALIZED);
	memset(errors, 0, sizeof(errors));
#ifdef _WIN32
	network_init();
#endif
	netInetInited = true;
	return hleLogDebug(LOG_sceNet, 0);
}

static int sceNetInetTerm(void)
{
	__NetInetShutdown();
	return hleLogDebug(LOG_sceNet, 0);
}

static int sceNetInetGetErrno(void)
{
	const int error = last_error(__KernelGetCurThread());

	if (error == ERROR_INET_EAGAIN)
		return hleLogVerbose(LOG_sceNet, error, "%s", convertInetErrno2str(error));
	return hleLogDebug(LOG_sceNet, error, "%s", convertInetErrno2str(error));
}

static int sceNetInetGetPspError(void)
{
	const int error = last_error(__KernelGetCurThread());

	return hleLogInfo(LOG_sceNet, convertInetErrno2PSPError(error), "from %s", convertInetErrno2str(error));
}

static int sceNetInetInetPton(int family, const char *host, u32 out)
{
	const int host_family = convertSocketDomainPSP2Host(family);
	u8 address[16];
	int result;

	if (!IsValidRange(out, 4) || !host)
		return hleLogError(LOG_sceNet, 0, "invalid arg");
	result = inet_pton(host_family, host, address);
	if (result < 0)
		return host_result(result);
	if (result > 0)
		MemcpyToGuestUnchecked(out, address, 4);
	return hleLogDebug(LOG_sceNet, result);
}

static int sceNetInetInetAton(const char *host, u32 out)
{
	u32 address;
	int result;

	if (!IsValidRange(out, 4) || !host)
		return hleLogError(LOG_sceNet, 0, "invalid arg");
	/* TODO: Wait what, we're calling pton in aton? */
	result = inet_pton(AF_INET, host, &address);
	if (result > 0)
		WriteUnchecked_U32(address, out);
	return hleLogDebug(LOG_sceNet, result);
}

/* TODO: Need to find out whether it's possible to get partial output or not, since Coded Arms Contagion is using a small
 * size of 4, where 16 is usual. */
static u32 sceNetInetInetNtop(int family, u32 in, u32 out, u32 size)
{
	const char *address;
	char *text;

	if (!IsValidRange(in, 4))
		return hleLogError(LOG_sceNet, 0, "invalid arg");
	address = guest_bytes(in, 4);
	text    = size > 0 ? guest_bytes(out, size) : NULL;
	if (!text)
	{
		set_own_error(ENOSPC);
		return hleLogError(LOG_sceNet, 0, "invalid arg");
	}
	if (!inet_ntop(convertSocketDomainPSP2Host(family), address, text, size))
		text[0] = '\0';
	return hleLogDebug(LOG_sceNet, out, "%s", text);
}

static u32 sceNetInetInetAddr(const char *host)
{
	u32 address = 0xFFFFFFFF;

	if (!host || !host[0])
		return hleLogError(LOG_sceNet, address, "invalid arg");
	inet_pton(AF_INET, host, &address);
	return hleLogDebug(LOG_sceNet, address);
}

/* The other's name, or its own */
static int get_name(int id, u32 name, u32 length, bool peer)
{
	inet_socket_t *s = find_socket(id);
	address_t *out   = GUEST_PTR(address_t, name);
	struct sockaddr_in address;
	socklen_t size;
	char text[32];
	int result;

	if (!out || !IsValidRange(length, 4))
		return fail(EFAULT);
	if (!s)
		return bad_socket(id);
	size = (socklen_t)address_length((s32)ReadUnchecked_U32(length));
	memset(&address, 0, sizeof(address));
	if (peer)
		result = getpeername((SOCKET)s->host, (struct sockaddr *)&address, &size);
	else
		result = getsockname((SOCKET)s->host, (struct sockaddr *)&address, &size);
	if (result < 0)
		return host_result(result);
	WriteUnchecked_U32((u32)size, length);
	address_to_guest(out, &address, (u32)size);
	return hleLogInfo(LOG_sceNet, 0, "%s", address_name(text, sizeof(text), &address));
}

static int sceNetInetGetpeername(int id, u32 name, u32 length)
{
	return get_name(id, name, length, true);
}

static int sceNetInetGetsockname(int id, u32 name, u32 length)
{
	return get_name(id, name, length, false);
}

/* --- waiting for sockets --- */

/* One look at the sockets, never blocking: reads the requested sets and writes the result over them. */
static int look_select(const select_wait_t *w, SceUID thread)
{
	static const int bits[3] = { ASK_READ, POLLOUT, ASK_EXCEPT };
	static const int can[3]  = { CAN_READ, CAN_WRITE, EXCEPT };
	struct pollfd fds[SOCKETS];
	u8 ids[SOCKETS];
	fd_set_t found[3];
	/* FIXME: is nfds a number of fds as in poll, or the highest one as in select? Star Wars Battlefront Renegade seems to
	 * set it to 64, while Coded Arms Contagion is using 256 */
	const int nfds = w->nfds > SOCKETS ? SOCKETS : w->nfds;
	int count      = 0;
	int result     = 0;
	int i, k;

	memset(found, 0, sizeof(found));
	memset(fds, 0, sizeof(fds));
	for (i = FIRST_SOCKET; i < nfds; i++)
	{
		const inet_socket_t *s = find_socket(i);
		bool asked             = false;

		for (k = 0; k < 3; k++)
		{
			if (!w->addresses[k] || !(w->asked[k].bits[i / 32] >> (i % 32) & 1))
				continue;
			asked              = true;
			fds[count].events |= (short)bits[k];
		}
		if (!asked)
			continue;
		if (!s)
		{
			ERROR_LOG(LOG_sceNet, "Bad socket #%d in select", i);
			fds[count].events = 0;
			continue;
		}
		fds[count].fd = (SOCKET)s->host;
		ids[count++]  = (u8)i;
	}
	if (count > 0 && socket_poll(fds, (unsigned)count, 0) < 0)
	{
		set_error(thread, socket_errno);
		result = -1;
	}
	for (i = 0; i < count && result >= 0; i++)
	{
		const int id = ids[i];

		for (k = 0; k < 3; k++)
		{
			if (!w->addresses[k] || !(w->asked[k].bits[id / 32] >> (id % 32) & 1) || !(fds[i].revents & can[k]))
				continue;
			found[k].bits[id / 32] |= 1u << (id % 32);
			result++;
		}
	}
	for (k = 0; k < 3; k++)
		if (w->addresses[k] && IsValidRange(w->addresses[k], sizeof(fd_set_t)))
			MemcpyToGuestUnchecked(w->addresses[k], &found[k], sizeof(fd_set_t));
	return result;
}

static bool check_select(void *data, SceUID thread, int *result)
{
	*result = look_select((const select_wait_t *)data, thread);
	return *result != 0;
}

static int sceNetInetSelect(int nfds, u32 read, u32 write, u32 except, u32 timeout)
{
	const timeval_t *limit = GUEST_PTR(const timeval_t, timeout);
	const u64 wait_us      = limit ? (u64)limit->seconds * 1000000 + limit->us : WAIT_DEFAULT_US;
	select_wait_t w;
	int result, k;

	memset(&w, 0, sizeof(w));
	w.nfds         = nfds;
	w.addresses[0] = read;
	w.addresses[1] = write;
	w.addresses[2] = except;
	for (k = 0; k < 3; k++)
	{
		if (!w.addresses[k])
			continue;
		if (!IsValidRange(w.addresses[k], sizeof(fd_set_t)))
			return fail(EFAULT);
		MemcpyFromGuestUnchecked(&w.asked[k], w.addresses[k], sizeof(fd_set_t));
	}
	result = look_select(&w, __KernelGetCurThread());
	/* The delay is a workaround for games that need blocking sockets to be implemented (ie. Coded Arms Contagion) */
	if (result != 0 || wait_us == 0)
		return hleDelayResult(hleLogDebug(LOG_sceNet, result), DELAY_REASON, 500);
	return hleLogDebug(LOG_sceNet, net_check_wait(check_select, &w, sizeof(w), wait_us, 0, "inet select"), "waiting");
}

/* One look at the sockets, never blocking: fills in revents. */
static int look_poll(const poll_wait_t *w, SceUID thread)
{
	struct pollfd fds[SOCKETS];
	pollfd_t *guest;
	u32 count = 0;
	int ready = 0;
	u32 i;

	if (!IsValidRange(w->fds, w->count * sizeof(pollfd_t)))
	{
		set_error(thread, EFAULT);
		return -1;
	}
	PrepareVideoMemoryAccess(w->fds, w->count * sizeof(pollfd_t));
	guest = (pollfd_t *)GetPointerWriteUnchecked(w->fds);
	memset(fds, 0, w->count * sizeof(fds[0]));
	for (i = 0; i < w->count; i++)
	{
		const inet_socket_t *s = find_socket(guest[i].fd);

		/* In Unix, this is OK and means that the fd should be ignored. */
		if (guest[i].fd < 0)
		{
			set_error(thread, EINVAL);
			return -1;
		}
		if (!s)
			continue;
		fds[count].fd       = (SOCKET)s->host;
		fds[count++].events = ASK_READ | POLLOUT | ASK_EXCEPT;
	}
	if (count > 0 && socket_poll(fds, count, 0) < 0)
	{
		set_error(thread, EINTR);
		return -1;
	}
	for (i = count = 0; i < w->count; i++)
	{
		int events = 0;

		if (!find_socket(guest[i].fd))
			events = INET_POLLNVAL;
		else
		{
			const int got = fds[count++].revents;

			if (got & CAN_READ)
				events |= guest[i].events & (INET_POLLRDNORM | INET_POLLIN);
			if (got & CAN_WRITE)
				events |= guest[i].events & (INET_POLLWRNORM | INET_POLLOUT);
			/* Can be raised regardless of what was asked? */
			if (got & EXCEPT)
				events |= INET_POLLRDBAND | INET_POLLPRI | INET_POLLERR;
		}
		guest[i].revents = (s16)events;
		if (events)
			ready++;
	}
	return ready;
}

static bool check_poll(void *data, SceUID thread, int *result)
{
	*result = look_poll((const poll_wait_t *)data, thread);
	return *result != 0;
}

/* timeout in milliseconds just like posix poll? or in microseconds as other PSP timeouts? */
static int sceNetInetPoll(u32 fds, u32 count, int timeout)
{
	const u64 wait_us = timeout >= 0 ? (u64)timeout : WAIT_DEFAULT_US;
	poll_wait_t w;
	int result;

	w.fds   = fds;
	w.count = count > SOCKETS ? SOCKETS : count;
	result  = look_poll(&w, __KernelGetCurThread());
	if (result < 0)
		return hleDelayResult(hleLogError(LOG_sceNet, result), DELAY_REASON, 500);
	if (result != 0 || wait_us == 0)
		return hleDelayResult(hleLogDebug(LOG_sceNet, result), DELAY_REASON, 1000);
	return hleLogDebug(LOG_sceNet, net_check_wait(check_poll, &w, sizeof(w), wait_us, 0, "inet poll"), "waiting");
}

/* --- sockets --- */

static void set_option(uintptr_t s, int level, int name, int value)
{
	setsockopt((SOCKET)s, level, name, (const char *)&value, sizeof(value));
}

static void prepare_socket(uintptr_t s)
{
	/* Ignore SIGPIPE when supported (ie. BSD/MacOS) */
#ifdef SO_NOSIGPIPE
	set_option(s, SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
	socket_nonblock((int)s);
	/* Enable Port Re-use, required for multiple-instance */
#ifdef SO_REUSEPORT
	set_option(s, SOL_SOCKET, SO_REUSEPORT, 1);
#endif
	set_option(s, SOL_SOCKET, SO_REUSEADDR, 1);
#ifdef _WIN32
	{
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
		/* Connection Reset error on UDP could cause a strange behavior
		 * https://stackoverflow.com/questions/34242622/windows-udp-sockets-recvfrom-fails-with-error-10054 */
		BOOL reset = FALSE;
		DWORD got  = 0;

		WSAIoctl((SOCKET)s, SIO_UDP_CONNRESET, &reset, sizeof(reset), NULL, 0, &got, NULL, NULL);
	}
#endif
}

static int sceNetInetSocket(int domain, int type, int protocol)
{
	const uintptr_t host = (uintptr_t)socket(convertSocketDomainPSP2Host(domain), convertSocketTypePSP2Host(type),
		convertSocketProtoPSP2Host(protocol));
	int id;

	if ((SOCKET)host == INVALID_SOCKET)
		return host_result(-1);
	id = add_socket(host);
	if (!id)
		return fail(ENOBUFS);
	prepare_socket(host);
	return hleLogInfo(LOG_sceNet, id, "%s, %s, %s", inetSocketDomain2str(domain), inetSocketType2str(type),
		inetSocketProto2str(protocol));
}

static bool is_timeout(int level, int name)
{
	return level == PSP_NET_INET_SOL_SOCKET && (name == PSP_NET_INET_SO_RCVTIMEO || name == PSP_NET_INET_SO_SNDTIMEO);
}

static int sceNetInetSetsockopt(int id, int level, int name, u32 value_address, int length)
{
	inet_socket_t *s = find_socket(id);
	u32 data[OPTION_BYTES / 4];
	int host_level, host_name;

	if (!s)
		return bad_socket(id);
	memset(data, 0, sizeof(data));
	if (length < 0 || length > OPTION_BYTES)
		return fail(EINVAL);
	if (value_address && length > 0)
	{
		if (!IsValidRange(value_address, length))
			return fail(EFAULT);
		MemcpyFromGuestUnchecked(data, value_address, length);
	}
	DEBUG_LOG(LOG_sceNet, "%s, %s: %d", inetSockoptLevel2str(level), inetSockoptName2str(name, level), data[0]);

	if (level == PSP_NET_INET_SOL_SOCKET)
	{
		switch (name)
		{
		case PSP_NET_INET_SO_NBIO:
			s->nonblocking = data[0] != 0;
			return hleLogDebug(LOG_sceNet, 0);
		/* Not to disrupt multiple instances. (not sure if PSP has SO_REUSEPORT or not tho, defined as 15 on Android) */
		case PSP_NET_INET_SO_REUSEADDR:
		case PSP_NET_INET_SO_REUSEPORT:
			return hleLogDebug(LOG_sceNet, 0);
		/* WARNING: Not sure about this one. But we definitely don't want signals, so we ignore it. */
		case PSP_NET_INET_SO_NOSIGPIPE:
			return hleLogWarning(LOG_sceNet, 0, "NOSIGPIPE should never be modified (should always be off)");
		/* It seems UNO game will try to set socket buffer size with a very large size and ended getting error (-1), so we
		 * should also limit the buffer size to replicate PSP behavior */
		case PSP_NET_INET_SO_RCVBUF:
		case PSP_NET_INET_SO_SNDBUF:
			/* TODO: For SOCK_STREAM max buffer size is 8 Mb on BSD, while max SOCK_DGRAM is 65535 minus the IP & UDP Header size */
			if (data[0] > 8 * 1024 * 1024)
				return fail(ENOBUFS); /* FIXME: return ENOBUFS for SOCK_STREAM, and EINVAL for SOCK_DGRAM */
			break;
		/* Seen in Outrun 2006 (account registration), assuming that the flag mapping is correct, we can't support this. */
		case PSP_NET_INET_SO_ONESBCAST:
			return hleLogWarning(LOG_sceNet, 0, "PSP_NET_INET_SO_ONESBCAST unsupported, ignoring");
		default:
			break;
		}
	}

	host_level = convertSockoptLevelPSP2Host(level);
	host_name  = convertSockoptNamePSP2Host(name, level);
	/* PSP timeouts are a single 32-bit value (micro seconds) */
	if (is_timeout(level, name))
	{
#ifdef _WIN32
		const DWORD limit = data[0] ? data[0] / 1000 + 1 : 0;
#else
		struct timeval limit;

		limit.tv_sec  = data[0] / 1000000;
		limit.tv_usec = data[0] % 1000000;
#endif
		return host_result(setsockopt((SOCKET)s->host, host_level, host_name, (const char *)&limit, sizeof(limit)));
	}
	return host_result(setsockopt((SOCKET)s->host, host_level, host_name, (const char *)data, length));
}

static int sceNetInetGetsockopt(int id, int level, int name, u32 value_address, u32 length_address)
{
	inet_socket_t *s = find_socket(id);
	u32 data[OPTION_BYTES / 4];
	socklen_t size = sizeof(data);
	u32 room;
	int result;

	if (!s)
		return bad_socket(id);
	if (!IsValidRange(length_address, 4))
		return fail(EFAULT);
	room = ReadUnchecked_U32(length_address);
	if (room > 0 && !IsValidRange(value_address, room))
		return fail(EFAULT);
	/* These are left alone, as above. */
	if (level == PSP_NET_INET_SOL_SOCKET && (name == PSP_NET_INET_SO_NBIO || name == PSP_NET_INET_SO_REUSEADDR
			|| name == PSP_NET_INET_SO_REUSEPORT || name == PSP_NET_INET_SO_NOSIGPIPE))
		return hleLogDebug(LOG_sceNet, 0);

	memset(data, 0, sizeof(data));
	if (is_timeout(level, name))
	{
#ifdef _WIN32
		DWORD limit = 0;
#else
		struct timeval limit;

		memset(&limit, 0, sizeof(limit));
#endif
		size   = sizeof(limit);
		result = getsockopt((SOCKET)s->host, convertSockoptLevelPSP2Host(level), convertSockoptNamePSP2Host(name, level),
			(char *)&limit, &size);
#ifdef _WIN32
		data[0] = limit * 1000;
#else
		data[0] = (u32)(limit.tv_sec * 1000000 + limit.tv_usec);
#endif
		size    = 4;
	}
	else
		result = getsockopt((SOCKET)s->host, convertSockoptLevelPSP2Host(level), convertSockoptNamePSP2Host(name, level),
			(char *)data, &size);
	if (result < 0)
		return host_result(result);
	if (level == PSP_NET_INET_SOL_SOCKET && name == PSP_NET_INET_SO_ERROR)
		data[0] = (u32)convertInetErrnoHost2PSP((int)data[0]);
	/* Winsock has some in one byte. */
	if (size < 4)
		size = 4;
	if (room > (u32)size)
		room = (u32)size;
	if (room > 0)
		MemcpyToGuestUnchecked(value_address, data, room);
	WriteUnchecked_U32(room, length_address);
	return hleLogDebug(LOG_sceNet, 0, "%s, %s: %d", inetSockoptLevel2str(level), inetSockoptName2str(name, level), data[0]);
}

static int sceNetInetBind(int id, u32 name, int length)
{
	inet_socket_t *s       = find_socket(id);
	const address_t *guest = GUEST_PTR(const address_t, name);
	struct sockaddr_in address;
	char text[32];
	u32 ip;
	int result;

	if (!s)
		return bad_socket(id);
	if (!guest)
		return fail(EFAULT);
	address_to_host(&address, guest);
	if (adhoc_server_is_local() && adhoc_local_ip(&ip))
		memcpy(&address.sin_addr, &ip, 4);
	/* FIXME: On non-Windows broadcast to INADDR_BROADCAST(255.255.255.255) might not be received by the sender itself when
	 *        bound to specific IP (ie. 192.168.0.2) or INADDR_BROADCAST.
	 *        Meanwhile, it might be received by itself when bound to subnet (ie. 192.168.0.255) or INADDR_ANY(0.0.0.0).
	 *
	 * Replace INADDR_ANY (and INADDR_BROADCAST too) with a specific IP (using AdhocServer IP address as reference) in order
	 * not to send data through the wrong interface (especially during broadcast).
	 * But let's do this only when using built-in Adhoc Server, otherwise UNO won't works */
	if (adhoc_server_enabled() && (address.sin_addr.s_addr == INADDR_ANY || address.sin_addr.s_addr == INADDR_BROADCAST))
		if (adhoc_local_ip(&ip))
			memcpy(&address.sin_addr, &ip, 4);
	/* TODO: Make use Port Offset only for PPSSPP to PPSSPP communications (ie. IP addresses available in the
	 * group/friendlist), otherwise should be considered as Online Service thus should use the port as is. */
	result = bind((SOCKET)s->host, (struct sockaddr *)&address, address_length(length));
	if (result < 0)
		return host_result(result);
	return hleLogInfo(LOG_sceNet, result, "%s", address_name(text, sizeof(text), &address));
}

/* Whether it is connected by now, or never will be. */
static bool check_connect(void *data, SceUID thread, int *result)
{
	const connect_wait_t *w = (const connect_wait_t *)data;
	const inet_socket_t *s  = find_socket(w->id);
	int error               = 0;
	socklen_t size          = sizeof(error);

	*result = -1;
	if (!s || s->serial != w->serial)
	{
		set_error(thread, EBADF);
		return true;
	}
	if (net_wait(&s->host, NULL, 1, true, 0, NULL, NULL) == NET_WAIT_TIMEOUT)
		return false;
	if (getsockopt((SOCKET)s->host, SOL_SOCKET, SO_ERROR, (char *)&error, &size) < 0)
		error = socket_errno;
	if (error != 0)
		set_error(thread, error);
	else
		*result = 0;
	return true;
}

static int sceNetInetConnect(int id, u32 name, int length)
{
	inet_socket_t *s       = find_socket(id);
	const address_t *guest = GUEST_PTR(const address_t, name);
	struct sockaddr_in address;
	connect_wait_t w;
	char text[32];
	int result, error;

	if (!s)
		return bad_socket(id);
	if (!guest)
		return fail(EFAULT);
	address_to_host(&address, guest);
	address_name(text, sizeof(text), &address);
	result = connect((SOCKET)s->host, (struct sockaddr *)&address, address_length(length));
	if (result >= 0)
		return hleLogInfo(LOG_sceNet, result, "%s", text);
	error = socket_errno;
	if (!connectInProgress(error))
	{
		error = set_own_error(error);
		return hleLogError(LOG_sceNet, result, "%s: %s", text, convertInetErrno2str(error));
	}
	if (s->nonblocking)
	{
		set_own_error(error);
		return hleLogDebug(LOG_sceNet, result, "%s: connecting", text);
	}
	/* Only the game's thread waits. EAGAIN is what it gets if it takes too long. */
	set_own_error(EAGAIN);
	w.id     = id;
	w.serial = s->serial;
	return hleLogInfo(LOG_sceNet, net_check_wait(check_connect, &w, sizeof(w), CONNECT_US, -1, "inet connect"),
		"%s: waiting", text);
}

static int sceNetInetListen(int id, int backlog)
{
	inet_socket_t *s = find_socket(id);

	if (!s)
		return bad_socket(id);
	return host_result(listen((SOCKET)s->host, backlog == PSP_NET_INET_SOMAXCONN ? SOMAXCONN : backlog));
}

/* A sender's address for the guest, if it wants it. */
static void write_sender(u32 name, u32 length, const struct sockaddr_in *address, socklen_t size)
{
	address_t *out = GUEST_PTR(address_t, name);

	if (IsValidRange(length, 4))
		WriteUnchecked_U32((u32)size, length);
	if (out)
		address_to_guest(out, address, IsValidRange(length, 4) ? (u32)size : 0);
}

static int sceNetInetAccept(int id, u32 name, u32 length)
{
	inet_socket_t *s = find_socket(id);
	struct sockaddr_in address;
	socklen_t size = sizeof(address);
	char text[32];
	uintptr_t host;
	bool nonblocking;
	int new_id;

	if (!s)
		return bad_socket(id);
	memset(&address, 0, sizeof(address));
	host = (uintptr_t)accept((SOCKET)s->host, (struct sockaddr *)&address, &size);
	if ((SOCKET)host == INVALID_SOCKET)
		return host_result(-1);
	nonblocking = s->nonblocking;
	new_id      = add_socket(host);
	if (!new_id)
		return fail(ENOBUFS);
	/* Whether it inherits this depends on the host. */
	socket_nonblock((int)host);
	sockets[new_id].nonblocking = nonblocking;
	write_sender(name, length, &address, size);
	return hleLogInfo(LOG_sceNet, new_id, "%s", address_name(text, sizeof(text), &address));
}

static int sceNetInetShutdown(int id, int how)
{
	inet_socket_t *s = find_socket(id);

	if (!s)
		return bad_socket(id);
	if (how == PSP_NET_INET_SHUT_RD)
		how = SHUT_RD;
	else if (how == PSP_NET_INET_SHUT_WR)
		how = SHUT_WR;
	else if (how == PSP_NET_INET_SHUT_RDWR)
		how = SHUT_RDWR;
	return hleLogInfo(LOG_sceNet, shutdown((SOCKET)s->host, how));
}

/* FIXME: either using shutdown/close or select? */
static int sceNetInetSocketAbort(int id)
{
	return sceNetInetShutdown(id, PSP_NET_INET_SHUT_RDWR);
}

static int sceNetInetClose(int id)
{
	inet_socket_t *s = find_socket(id);

	if (!s)
		return bad_socket(id);
	close_socket(s);
	return hleLogInfo(LOG_sceNet, 0);
}

static int sceNetInetCloseWithRST(int id)
{
	inet_socket_t *s = find_socket(id);
	struct linger now;

	if (!s)
		return bad_socket(id);
	/* Based on http://deepix.github.io/2016/10/21/tcprst.html */
	now.l_onoff  = 1;
	now.l_linger = 0;
	setsockopt((SOCKET)s->host, SOL_SOCKET, SO_LINGER, (const char *)&now, sizeof(now));
	close_socket(s);
	return hleLogInfo(LOG_sceNet, 0);
}

/* --- data --- */

/* Every host socket is nonblocking already. */
static int host_flags(int flags)
{
	return convertMSGFlagsPSP2Host(flags & ~PSP_NET_INET_MSG_DONTWAIT) | MSG_NOSIGNAL;
}

static int sceNetInetRecvfrom(int id, u32 buffer, int size, int flags, u32 name, u32 length)
{
	inet_socket_t *s = find_socket(id);
	char *data       = size >= 0 ? guest_bytes(buffer, size) : NULL;
	struct sockaddr_in address;
	socklen_t address_size = sizeof(address);
	int result;

	if (!s)
		return bad_socket(id);
	if (!data)
		return fail(EFAULT);
	memset(&address, 0, sizeof(address));
	result = (int)recvfrom((SOCKET)s->host, data, size, host_flags(flags), (struct sockaddr *)&address, &address_size);
	if (result >= 0)
		write_sender(name, length, &address, address_size);
	return hleDelayResult(host_result(result), DELAY_REASON, 500);
}

static int sceNetInetRecv(int id, u32 buffer, u32 size, u32 flags)
{
	return sceNetInetRecvfrom(id, buffer, (int)size, (int)flags, 0, 0);
}

static int sceNetInetSend(int id, u32 buffer, u32 size, u32 flags)
{
	inet_socket_t *s = find_socket(id);
	const char *data = guest_bytes(buffer, size);

	if (!s)
		return bad_socket(id);
	if (!data)
		return fail(EFAULT);
	return host_result((int)send((SOCKET)s->host, data, (int)size, host_flags((int)flags)));
}

#ifdef _WIN32
typedef WSABUF host_segment_t;
#else
typedef struct iovec host_segment_t;
#endif

static void set_segment(host_segment_t *segment, char *data, u32 size)
{
#ifdef _WIN32
	segment->buf = data;
	segment->len = size;
#else
	segment->iov_base = data;
	segment->iov_len  = size;
#endif
}

static int send_segments(uintptr_t s, host_segment_t *segments, int count, int flags, const struct sockaddr_in *to, int length)
{
#ifdef _WIN32
	DWORD sent = 0;

	return WSASendTo((SOCKET)s, segments, (DWORD)count, &sent, (DWORD)flags, (const struct sockaddr *)to, length, NULL, NULL) == 0
		? (int)sent : -1;
#else
	struct msghdr message;

	memset(&message, 0, sizeof(message));
	message.msg_name    = (void *)to;
	message.msg_namelen = (socklen_t)length;
	message.msg_iov     = segments;
	message.msg_iovlen  = count;
	return (int)sendmsg((int)s, &message, flags);
#endif
}

/* to can be NULL. */
static int send_to(inet_socket_t *s, host_segment_t *segments, int count, int size, int flags, const address_t *to, int length)
{
	struct sockaddr_in address;
	u32 peers[PEERS];
	char text[32];
	int result, i;
	int peer_count = 0;

	flags = host_flags(flags);
	if (!to)
		return host_result(send_segments(s->host, segments, count, flags, NULL, 0));
	address_to_host(&address, to);
	length = address_length(length);
	/* Broadcast/Multicast: use a real one if there is no one in the list of peers */
	if (((const u8 *)&address.sin_addr)[3] == 0xFF)
		peer_count = adhoc_peers(peers, PEERS);
	if (peer_count > 0)
	{
		for (i = 0; i < peer_count; i++)
		{
			memcpy(&address.sin_addr, &peers[i], 4);
			result = send_segments(s->host, segments, count, flags, &address, length);
			DEBUG_LOG(LOG_sceNet, "Broadcast to %s: %d", address_name(text, sizeof(text), &address), result);
		}
		return hleLogDebug(LOG_sceNet, size);
	}
	/* FIXME: On non-Windows(including PSP too?) broadcast to INADDR_BROADCAST(255.255.255.255) might not be received by the
	 *        sender itself when bound to specific IP (ie. 192.168.0.2) or INADDR_BROADCAST.
	 *        Meanwhile, it might be received by itself when bound to subnet (ie. 192.168.0.255) or INADDR_ANY(0.0.0.0). */
	return host_result(send_segments(s->host, segments, count, flags, &address, length));
}

static int sceNetInetSendto(int id, u32 buffer, int size, int flags, u32 to, int length)
{
	inet_socket_t *s = find_socket(id);
	char *data       = size >= 0 ? guest_bytes(buffer, size) : NULL;
	host_segment_t segment;

	if (!s)
		return bad_socket(id);
	if (!data)
		return fail(EFAULT);
	set_segment(&segment, data, size);
	return send_to(s, &segment, 1, size, flags, GUEST_PTR(const address_t, to), length);
}

/* Similar to POSIX's sendmsg: the buffers are sent as one.
 * Games using this: The Warrior's Code */
static int sceNetInetSendmsg(int id, u32 message_address, int flags)
{
	const message_t *message = GUEST_PTR(const message_t, message_address);
	inet_socket_t *s         = find_socket(id);
	host_segment_t segments[MOST_SEGMENTS];
	const segment_t *guest;
	int size = 0;
	int i;

	if (!message)
		return fail(EFAULT);
	if (!s)
		return bad_socket(id);
	if (message->segment_count < 0 || message->segment_count > MOST_SEGMENTS)
		return fail(EINVAL);
	if (!IsValidRange(message->segments, message->segment_count * sizeof(segment_t)))
		return fail(EFAULT);
	guest = (const segment_t *)GetPointerUnchecked(message->segments);
	for (i = 0; i < message->segment_count; i++)
	{
		char *data = guest[i].base ? guest_bytes(guest[i].base, guest[i].length) : NULL;

		if (guest[i].base && !data)
			return fail(EFAULT);
		set_segment(&segments[i], data, data ? guest[i].length : 0);
		size += data ? guest[i].length : 0;
	}
	/* TODO: the guest's is laid out differently from a 64-bit host's. */
	if (message->control && message->control_length)
		WARN_LOG(LOG_sceNet, "sceNetInetSendmsg: %d bytes of control data ignored", message->control_length);
	return send_to(s, segments, message->segment_count, size, flags, GUEST_PTR(const address_t, message->name),
		(int)message->name_length);
}

/* Games using this: World of Poker */
static int sceNetInetRecvmsg(int id, u32 message, int flags)
{
	(void)message;
	(void)flags;
	if (!find_socket(id))
		return bad_socket(id);
	return hleLogError(LOG_sceNet, -1, "UNIMPL");
}

HLE_WRAP0(HLE_RET, sceNetInetInit)
HLE_WRAP2(HLE_RET, sceNetInetShutdown, N, N)
HLE_WRAP0(HLE_RET, sceNetInetTerm)
HLE_WRAP3(HLE_RET, sceNetInetSocket, N, N, N)
HLE_WRAP5(HLE_RET, sceNetInetSetsockopt, N, N, N, N, N)
HLE_WRAP5(HLE_RET, sceNetInetGetsockopt, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceNetInetConnect, N, N, N)
HLE_WRAP1(HLE_RET, sceNetInetCloseWithRST, N)
HLE_WRAP2(HLE_RET, sceNetInetListen, N, N)
HLE_WRAP3(HLE_RET, sceNetInetAccept, N, N, N)
HLE_WRAP3(HLE_RET, sceNetInetPoll, N, N, N)
HLE_WRAP5(HLE_RET, sceNetInetSelect, N, N, N, N, N)
HLE_WRAP1(HLE_RET, sceNetInetClose, N)
HLE_WRAP4(HLE_RET, sceNetInetRecv, N, N, N, N)
HLE_WRAP6(HLE_RET, sceNetInetRecvfrom, N, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceNetInetRecvmsg, N, N, N)
HLE_WRAP4(HLE_RET, sceNetInetSend, N, N, N, N)
HLE_WRAP6(HLE_RET, sceNetInetSendto, N, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceNetInetSendmsg, N, N, N)
HLE_WRAP0(HLE_RET, sceNetInetGetErrno)
HLE_WRAP3(HLE_RET, sceNetInetBind, N, N, N)
HLE_WRAP1(HLE_RET, sceNetInetInetAddr, S)
HLE_WRAP2(HLE_RET, sceNetInetInetAton, S, N)
HLE_WRAP4(HLE_RET, sceNetInetInetNtop, N, N, N, N)
HLE_WRAP3(HLE_RET, sceNetInetInetPton, N, S, N)
HLE_WRAP0(HLE_RET, sceNetInetGetPspError)
HLE_WRAP3(HLE_RET, sceNetInetGetpeername, N, N, N)
HLE_WRAP3(HLE_RET, sceNetInetGetsockname, N, N, N)
HLE_WRAP1(HLE_RET, sceNetInetSocketAbort, N)

static const HLEFunction sceNetInet[] =
{
	{ 0x17943399, Wrap_sceNetInetInit, "sceNetInetInit", 'i', "", 0, 0 },
	{ 0x4CFE4E56, Wrap_sceNetInetShutdown, "sceNetInetShutdown", 'i', "ii", 0, 0 },
	{ 0xA9ED66B9, Wrap_sceNetInetTerm, "sceNetInetTerm", 'i', "", 0, 0 },
	{ 0x8B7B220F, Wrap_sceNetInetSocket, "sceNetInetSocket", 'i', "iii", 0, 0 },
	{ 0x2FE71FE7, Wrap_sceNetInetSetsockopt, "sceNetInetSetsockopt", 'i', "iiixi", 0, 0 },
	{ 0x4A114C7C, Wrap_sceNetInetGetsockopt, "sceNetInetGetsockopt", 'i', "iiixx", 0, 0 },
	{ 0x410B34AA, Wrap_sceNetInetConnect, "sceNetInetConnect", 'i', "ixi", 0, 0 },
	{ 0x805502DD, Wrap_sceNetInetCloseWithRST, "sceNetInetCloseWithRST", 'i', "i", 0, 0 },
	{ 0xD10A1A7A, Wrap_sceNetInetListen, "sceNetInetListen", 'i', "ii", 0, 0 },
	{ 0xDB094E1B, Wrap_sceNetInetAccept, "sceNetInetAccept", 'i', "ixx", 0, 0 },
	{ 0xFAABB1DD, Wrap_sceNetInetPoll, "sceNetInetPoll", 'i', "xxi", 0, 0 },
	{ 0x5BE8D595, Wrap_sceNetInetSelect, "sceNetInetSelect", 'i', "ixxxx", 0, 0 },
	{ 0x8D7284EA, Wrap_sceNetInetClose, "sceNetInetClose", 'i', "i", 0, 0 },
	{ 0xCDA85C99, Wrap_sceNetInetRecv, "sceNetInetRecv", 'i', "ixxx", 0, 0 },
	{ 0xC91142E4, Wrap_sceNetInetRecvfrom, "sceNetInetRecvfrom", 'i', "ixiixx", 0, 0 },
	{ 0xEECE61D2, Wrap_sceNetInetRecvmsg, "sceNetInetRecvmsg", 'i', "ixi", 0, 0 },
	{ 0x7AA671BC, Wrap_sceNetInetSend, "sceNetInetSend", 'i', "ixxx", 0, 0 },
	{ 0x05038FC7, Wrap_sceNetInetSendto, "sceNetInetSendto", 'i', "ixiixi", 0, 0 },
	{ 0x774E36F4, Wrap_sceNetInetSendmsg, "sceNetInetSendmsg", 'i', "ixi", 0, 0 },
	{ 0xFBABE411, Wrap_sceNetInetGetErrno, "sceNetInetGetErrno", 'i', "", 0, 0 },
	{ 0x1A33F9AE, Wrap_sceNetInetBind, "sceNetInetBind", 'i', "ixi", 0, 0 },
	{ 0xB75D5B0A, Wrap_sceNetInetInetAddr, "sceNetInetInetAddr", 'x', "s", 0, 0 },
	{ 0x1BDF5D13, Wrap_sceNetInetInetAton, "sceNetInetInetAton", 'i', "sx", 0, 0 },
	{ 0xD0792666, Wrap_sceNetInetInetNtop, "sceNetInetInetNtop", 'x', "ixxx", 0, 0 },
	{ 0xE30B8C19, Wrap_sceNetInetInetPton, "sceNetInetInetPton", 'i', "isx", 0, 0 },
	{ 0x8CA3A97E, Wrap_sceNetInetGetPspError, "sceNetInetGetPspError", 'i', "", 0, 0 },
	{ 0xE247B6D6, Wrap_sceNetInetGetpeername, "sceNetInetGetpeername", 'i', "ixx", 0, 0 },
	{ 0x162E6FD5, Wrap_sceNetInetGetsockname, "sceNetInetGetsockname", 'i', "ixx", 0, 0 },
	{ 0x80A21ABD, Wrap_sceNetInetSocketAbort, "sceNetInetSocketAbort", 'i', "i", 0, 0 },
	{ 0x39B0C7D3, NULL, "sceNetInetGetUdpcbstat", '?', "", 0, 0 },
	{ 0xB3888AD4, NULL, "sceNetInetGetTcpcbstat", '?', "", 0, 0 },
	{ 0x2D5868C0, NULL, "sceNetInetDelArp", '?', "", 0, 0 },
	{ 0xCCC18C45, NULL, "sceNetInetAddArp", '?', "", 0, 0 }
};

void Register_sceNetInet(void)
{
	RegisterHLEModule("sceNetInet", ARRAY_SIZE(sceNetInet), sceNetInet);
}
