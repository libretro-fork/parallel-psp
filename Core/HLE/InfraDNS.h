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

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"

/* infra-dns.json has the DNS server that is best for each game in infrastructure mode, mostly those of the teams
 * that keep them alive. */

#ifdef __cplusplus
extern "C" {
#endif

/* Of the game that runs. Empty as long as nothing is known. */
const char *infra_dns_server(void);
/* It wants the ad hoc server's grouping. */
bool infra_dns_grouping(void);

/* Gets the file: polled until infra_dns_ready() is true. Neither waits for the network. */
void infra_dns_start(void);
bool infra_dns_ready(void);
/* The game ended the network: forgets what there is. */
void infra_dns_reset(void);
/* The game ends. */
void infra_dns_shutdown(void);

/* What the text says about a game. False if it is none of these. */
bool infra_dns_load(const char *json, size_t size, const char *game);

#ifdef __cplusplus
}
#endif
