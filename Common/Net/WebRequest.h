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

/* HTTP for games and for this core's own two downloads. libretro-common's net_http always connects to
 * the host in the URL and drops the status line; a game's DNS can lead somewhere else, and
 * sceHttpGetAllHeader hands out the header as it came. */

#ifdef __cplusplus
extern "C" {
#endif

#define HTTP_HOST_SIZE 256

typedef struct
{
	char scheme[16];
	char host[HTTP_HOST_SIZE];
	int port;
	const char *resource;      /* in the URL, from the / on */
} http_url_t;

/* url has to live as long as out. */
bool http_url_parse(http_url_t *out, const char *url);
/* Where a Location header of what is at base leads. */
bool http_url_join(char *out, size_t size, const char *base, const char *location, size_t location_size);

/* All of it is borrowed until http_perform() returns. */
typedef struct
{
	const char *method;
	const char *version;       /* "1.1" if NULL */
	const char *host;
	const char *address;       /* to connect to, if not host */
	int port;
	const char *resource;
	const char *user_agent;
	const char *accept;        /* anything if NULL */
	const char *headers;       /* more lines, each with its end, or NULL */
	const void *body;
	size_t body_size;
	int connect_tries;
	int connect_ms;
	int data_ms;               /* for each time it waits for the server */
	const cancel_token_t *cancel;
} http_request_t;

typedef struct
{
	int code;
	bool complete;             /* The connection didn't end before the body did. */
	char *head;                /* As it came, with the empty line. No NUL. */
	size_t head_size;
	u8 *body;                  /* Unpacked */
	size_t body_size;
	void *memory[2];
} http_response_t;

enum
{
	HTTP_OK         = 0,       /* There is a response, whatever its code. */
	HTTP_UNRESOLVED = -1,
	HTTP_NO_CONNECTION = -2,
	HTTP_NO_RESPONSE = -3,
	HTTP_CANCELLED  = -4
};

/* Blocks. */
int http_perform(const http_request_t *request, http_response_t *response);
void http_response_free(http_response_t *response);
/* The value of a header's line, NULL if there is none. */
const char *http_header(const http_response_t *response, const char *name, size_t *size);

/* A file, on a thread of its own. accept is borrowed until it is done. */
typedef struct download download_t;

download_t *download_start(const char *url, const char *accept, const char *user_agent);
bool download_done(const download_t *download);
/* Once it is done: NULL if it failed. */
const char *download_data(const download_t *download, size_t *size);
/* Cancels it if it isn't done. */
void download_free(download_t *download);

#ifdef __cplusplus
}
#endif
