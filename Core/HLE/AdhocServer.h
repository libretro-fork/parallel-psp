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

#ifdef __cplusplus
extern "C" {
#endif

/* The server that ad hoc's consoles find each other with, on a thread of its own. This is a port of Coldbird's
 * code from http://code.google.com/p/aemu/: all credit goes to him! */

/* Not if there is one at host already. */
void adhoc_server_start(const char *host, int port);
void adhoc_server_stop(void);

/* Whether the server at host is known to have a relay for what the consoles send each other. */
bool adhoc_server_has_relay(const char *host);

#ifdef __cplusplus
}
#endif
