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

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Net/NetWait.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The address of a game's host, by the rules for infrastructure mode. */
typedef struct
{
	char name[256];            /* what the host's DNS is to be asked for, or an address */
	char server[64];           /* the DNS server to ask first */
	bool known;                /* the address, that is */
	u32 address;               /* in network order */
	char text[16];             /* the same */
	bool asked;
} host_lookup_t;

/* Emulator thread */
void host_lookup_start(host_lookup_t *lookup, const char *host);
/* Any thread. Blocks. */
void host_lookup_run(host_lookup_t *lookup, const cancel_token_t *cancel);
/* Emulator thread: keeps the answer. */
void host_lookup_finish(const host_lookup_t *lookup);

/* sceNet.cpp: the name after aliases and fixed addresses, and the DNS server for it. */
void infra_dns_rules(const char *host, char *name, size_t name_size, char *server, size_t server_size);

void __NetResolverShutdown(void);

void Register_sceNetResolver(void);

#ifdef __cplusplus
}
#endif
