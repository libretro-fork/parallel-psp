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

/* HTTP on libretro-common's net_http, for threads that can wait. */

#ifdef __cplusplus
extern "C" {
#endif

#define HTTP_HOST_SIZE 256

typedef struct
{
	char scheme[16];
	char host[HTTP_HOST_SIZE];
	int port;
	const char *resource;      /* in the URL, from after the host and port on */
} http_url_t;

/* url has to live as long as out. */
bool http_url_parse(http_url_t *out, const char *url);

/* All of it is borrowed until http_perform() returns. */
typedef struct
{
	const char *method;
	const char *url;           /* http:// only */
	const char *address;       /* to connect to, or NULL for the URL's host */
	const char *user_agent;
	const char *accept;        /* anything if NULL */
	const char *headers;       /* more lines, each with its end, or NULL */
	const void *body;
	size_t body_size;          /* It says so itself. */
	bool http10;
	bool follow;               /* redirects */
	int connect_ms;            /* over all tries */
	int data_ms;               /* for each time it waits for the server */
	const cancel_token_t *cancel;
} http_request_t;

typedef struct
{
	int code;
	const char *head;          /* As it came, with the empty line. No NUL. */
	size_t head_size;
	const u8 *body;
	size_t body_size;
	struct http_t *transfer;
} http_response_t;

enum
{
	HTTP_OK            = 0,    /* There is a response, whatever its code, and all of it. */
	HTTP_UNRESOLVED    = -1,
	HTTP_NO_CONNECTION = -2,
	HTTP_NO_RESPONSE   = -3,
	HTTP_CANCELLED     = -4
};

/* Blocks. */
int http_perform(const http_request_t *request, http_response_t *response);
void http_response_free(http_response_t *response);
/* The value of a header's line, NULL if there is none. */
const char *http_header(const http_response_t *response, const char *name);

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
