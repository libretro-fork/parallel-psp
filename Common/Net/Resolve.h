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
#include <stddef.h>

#include "Common/CommonTypes.h"
#include "Common/Net/NetWait.h"

/* Finding the address of a host. These block, but for net_is_ipv4(). */

struct addrinfo;

#ifdef __cplusplus
extern "C" {
#endif

/* The host's own way. family is an AF_ of the host's, 0 for any, and service can be NULL. error, if not
 * NULL, is why there is none. */
struct addrinfo *net_resolve(const char *host, const char *service, int family, const char **error);
void net_resolve_free(struct addrinfo *addresses);

/* Whether something listens there. */
bool net_host_port_exists(const char *host, int port, int timeout_ms);

/* address, if not NULL, is in network order. */
bool net_is_ipv4(const char *host, u32 *address);

/* Asks a DNS server itself, for the games that need another one than the host's. */
bool net_ask_dns(const char *server, const char *host, u32 *address, const cancel_token_t *cancel);

#ifdef __cplusplus
}
#endif
