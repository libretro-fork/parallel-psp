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

#include "Common/Net/SocketCompat.h"

#include <stdio.h>
#include <string.h>

#include <net/net_socket.h>

#include "Common/LogC.h"
#include "Common/Net/Resolve.h"

#define DNS_PORT        53
#define DNS_HEADER_SIZE 12
#define DNS_TYPE_A      1
#define DNS_CLASS_IN    1
#define DNS_ID          0x1234
#define DNS_WAIT_MS     5000

/* Another user of Winsock in the process may have done this, or may have not. */
static bool sockets_ready(void)
{
#ifdef _WIN32
	return network_init();
#else
	return true;
#endif
}

struct addrinfo *net_resolve(const char *host, const char *service, int family, const char **error)
{
	struct addrinfo hints;
	struct addrinfo *addresses = NULL;
	int result;

	if (error)
		*error = "no sockets";
	if (!sockets_ready())
		return NULL;
#if PPSSPP_PLATFORM(SWITCH)
	if (family == AF_INET6)
		return NULL;
	family = AF_INET;
#endif
	memset(&hints, 0, sizeof(hints));
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_family   = family;
#ifdef AI_ADDRCONFIG
	hints.ai_flags    = AI_ADDRCONFIG;
#endif
	result = getaddrinfo_retro(host, service, &hints, &addresses);
#ifdef EAI_AGAIN
	/* Temporary failure. Since this already blocks, let's just try once more. */
	if (result == EAI_AGAIN)
		result = getaddrinfo_retro(host, service, &hints, &addresses);
#endif
	if (result == 0)
		return addresses;
	if (error)
#ifdef _WIN32
		*error = gai_strerrorA(result);
#else
		*error = gai_strerror(result);
#endif
	if (addresses)
		freeaddrinfo_retro(addresses);
	return NULL;
}

void net_resolve_free(struct addrinfo *addresses)
{
	if (addresses)
		freeaddrinfo_retro(addresses);
}

bool net_host_port_exists(const char *host, int port, int timeout_ms)
{
	char service[16];
	struct addrinfo *addresses;
	intptr_t s;

	if (!host[0] || port <= 0 || port > 65535 || timeout_ms < 0)
		return false;
	snprintf(service, sizeof(service), "%d", port);
	addresses = net_resolve(host, service, AF_UNSPEC, NULL);
	s         = net_connect(addresses, timeout_ms, NULL);
	net_resolve_free(addresses);
	if (s != -1)
		closesocket((SOCKET)s);
	return s != -1;
}

bool net_is_ipv4(const char *host, u32 *address)
{
	u8 bytes[4];
	int i;

	for (i = 0; i < 4; i++)
	{
		int value  = 0;
		int digits = 0;

		for (; *host >= '0' && *host <= '9' && digits < 4; host++, digits++)
			value = value * 10 + *host - '0';
		if (digits == 0 || value > 255 || *host != (i == 3 ? '\0' : '.'))
			return false;
		bytes[i] = (u8)value;
		host++;
	}
	if (address)
		memcpy(address, bytes, 4);
	return true;
}

/* http://www.tcpipguide.com/free/t_DNSNameNotationandMessageCompressionTechnique.htm
 * How many bytes of query that is, 0 if it is no name. */
static size_t write_query(u8 *query, size_t size, const char *host)
{
	static const u8 header[DNS_HEADER_SIZE] = { DNS_ID >> 8, DNS_ID & 0xFF, 1, 0, 0, 1 };
	size_t at = sizeof(header);

	memcpy(query, header, sizeof(header));
	while (*host)
	{
		const size_t label = strcspn(host, ".");

		if (label > 63 || at + label + 6 > size)
			return 0;
		query[at++] = (u8)label;
		memcpy(query + at, host, label);
		at   += label;
		host += label;
		if (*host)
			host++;
	}
	query[at++] = 0;
	query[at++] = 0;
	query[at++] = DNS_TYPE_A;
	query[at++] = 0;
	query[at++] = DNS_CLASS_IN;
	return at;
}

static int read_u16(const u8 *data)
{
	return data[0] << 8 | data[1];
}

/* Where the name at at ends, or size + 1 */
static size_t skip_name(const u8 *data, size_t size, size_t at)
{
	while (at < size)
	{
		if (data[at] == 0)
			return at + 1;
		if ((data[at] & 0xC0) == 0xC0)
			return at + 2;
		at += data[at] + 1;
	}
	return size + 1;
}

static bool read_answer(const u8 *data, size_t size, u32 *address)
{
	size_t at = DNS_HEADER_SIZE;
	int questions, answers;

	if (size < DNS_HEADER_SIZE || read_u16(data) != DNS_ID)
		return false;
	questions = read_u16(data + 4);
	answers   = read_u16(data + 6);
	for (; questions > 0; questions--)
	{
		at = skip_name(data, size, at) + 4;
		if (at > size)
			return false;
	}
	for (; answers > 0; answers--)
	{
		int type, length;

		at = skip_name(data, size, at);
		if (at + 10 > size)
			return false;
		type   = read_u16(data + at);
		length = read_u16(data + at + 8);
		at    += 10;
		if (at + length > size)
			return false;
		if (type == DNS_TYPE_A && length == 4)
		{
			memcpy(address, data + at, 4);
			return true;
		}
		at += length;
	}
	return false;
}

bool net_ask_dns(const char *server, const char *host, u32 *address, const cancel_token_t *cancel)
{
	struct sockaddr_in addr;
	u8 data[1024];
	size_t size;
	uintptr_t s;
	bool found = false;

	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port   = htons(DNS_PORT);
	if (!host[0] || !sockets_ready() || !net_is_ipv4(server, (u32 *)&addr.sin_addr))
	{
		WARN_LOG(LOG_Net, "Direct lookup: no name, or no DNS server: '%s'", server);
		return false;
	}
	size = write_query(data, sizeof(data), host);
	if (size == 0)
	{
		ERROR_LOG(LOG_Net, "Domain name too long or invalid: %s", host);
		return false;
	}
	s = (uintptr_t)socket(AF_INET, SOCK_DGRAM, 0);
	if ((SOCKET)s == INVALID_SOCKET)
	{
		ERROR_LOG(LOG_Net, "Socket creation for direct DNS failed");
		return false;
	}
	/* Connected, so that only the server's answers come in. */
	if (socket_nonblock((int)s) && connect((SOCKET)s, (struct sockaddr *)&addr, sizeof(addr)) == 0
			&& send((SOCKET)s, (const char *)data, (int)size, MSG_NOSIGNAL) == (int)size
			&& net_wait(&s, NULL, 1, false, DNS_WAIT_MS, NULL, cancel) == NET_WAIT_READY)
	{
		const int got = (int)recv((SOCKET)s, (char *)data, sizeof(data), 0);

		found = got > 0 && read_answer(data, (size_t)got, address);
	}
	closesocket((SOCKET)s);
	if (!found)
		ERROR_LOG(LOG_Net, "No answer for '%s' from DNS server '%s'", host, server);
	return found;
}
