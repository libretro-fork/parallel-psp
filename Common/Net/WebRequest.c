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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/msvc.h>
#include <compat/strl.h>
#include <net/net_http.h>
#include <rthreads/rthreads.h>
#include <string/stdstring.h>

#include "Common/LogC.h"
#include "Common/Net/WebRequest.h"

#define URL_SIZE       2048
/* What net_http takes for an address that doesn't answer */
#define CONNECT_TRY_MS 5000

typedef struct
{
	const u8 *data;
	size_t size;
	size_t at;
} body_t;

bool http_url_parse(http_url_t *out, const char *url)
{
	const char *host = strstr(url, "://");
	const char *end, *port;
	size_t size;

	if (!host || (size_t)(host - url) >= sizeof(out->scheme) || host - url < 2)
		return false;
	strlcpy(out->scheme, url, host - url + 1);
	host         += 3;
	end           = host + strcspn(host, "/?#");
	out->resource = end;
	out->port     = string_is_equal(out->scheme, "https") ? 443 : 80;
	for (port = end; port > host && *port != ':'; port--)
		;
	if (*port == ':')
	{
		out->port = atoi(port + 1);
		end       = port;
	}
	size = end - host;
	if (size < 2 || size >= sizeof(out->host))
		return false;
	strlcpy(out->host, host, size + 1);
	return true;
}

/* The body goes out from where it is, a run at a time. */
static int64_t read_body(void *userdata, void *out, size_t size)
{
	body_t *body = (body_t *)userdata;

	if (size > body->size - body->at)
		size = body->size - body->at;
	memcpy(out, body->data + body->at, size);
	body->at += size;
	return (int64_t)size;
}

static bool rewind_body(void *userdata)
{
	((body_t *)userdata)->at = 0;
	return true;
}

static struct http_t *start(const http_request_t *request, body_t *body)
{
	static const char format[]      = "Accept: %s\r\nConnection: close\r\n%s";
	const char *accept              = request->accept ? request->accept : "*/*";
	const char *more                = request->headers ? request->headers : "";
	const size_t size               = sizeof(format) + strlen(accept) + strlen(more);
	struct http_connection_t *conn  = net_http_connection_new(request->url, request->method, NULL);
	char *headers                   = conn ? (char *)malloc(size) : NULL;
	struct http_t *transfer         = NULL;

	if (headers && net_http_connection_iterate(conn) && net_http_connection_done(conn)
			&& net_http_connection_set_address(conn, request->address))
	{
		snprintf(headers, size, format, accept, more);
		net_http_connection_take_headers(conn, headers);
		headers = NULL;
		net_http_connection_set_user_agent(conn, request->user_agent);
		net_http_connection_set_http10(conn, request->http10);
		net_http_connection_set_redirects(conn, request->follow);
		net_http_connection_keep_head(conn, true);
		if (request->cancel)
			net_http_connection_set_cancel(conn, (int)request->cancel->wake.fd);
		if (body->size > 0)
			net_http_connection_set_content_source(conn, NULL, body->size, read_body, rewind_body, body);
		/* This thread's alone, with no part in what other transfers share */
		transfer = net_http_new_isolated(conn);
	}
	free(headers);
	net_http_connection_free(conn);
	return transfer;
}

/* The transfer if there is a whole response, or NULL and why. */
static struct http_t *try_once(const http_request_t *request, body_t *body, int *why)
{
	struct http_t *transfer = start(request, body);
	const char *stage;
	bool done;

	*why = HTTP_UNRESOLVED;
	if (!transfer)
		return NULL;
	while (!(done = net_http_update(transfer, NULL, NULL)))
		if (!net_http_wait(transfer, request->data_ms))
			break;
	if (done && net_http_status(transfer) > 0)
		return transfer;
	stage = net_http_failure(transfer, NULL);
	if (cancel_token_is_cancelled(request->cancel))
		*why = HTTP_CANCELLED;
	else if (!stage || !string_is_equal(stage, "dns_lookup_failed"))
		*why = stage && string_starts_with(stage, "socket_c") ? HTTP_NO_CONNECTION : HTTP_NO_RESPONSE;
	net_http_delete(transfer);
	return NULL;
}

int http_perform(const http_request_t *request, http_response_t *response)
{
	int tries = request->connect_ms / CONNECT_TRY_MS + 1;
	int why;
	body_t body;

	memset(response, 0, sizeof(*response));
	body.data = (const u8 *)request->body;
	body.size = request->body_size;
	do
	{
		body.at            = 0;
		response->transfer = try_once(request, &body, &why);
	} while (!response->transfer && why == HTTP_NO_CONNECTION && --tries > 0);
	if (!response->transfer)
		return why;
	response->code = net_http_status(response->transfer);
	response->head = net_http_head(response->transfer, &response->head_size);
	response->body = net_http_data(response->transfer, &response->body_size, true);
	return HTTP_OK;
}

void http_response_free(http_response_t *response)
{
	free((void *)response->body);
	net_http_delete(response->transfer);
	memset(response, 0, sizeof(*response));
}

const char *http_header(const http_response_t *response, const char *name)
{
	return net_http_header(response->transfer, name);
}

/* --- downloads --- */

struct download
{
	sthread_t *thread;
	const char *accept;
	cancel_token_t cancel;
	retro_atomic_int_t done;       /* after all else */
	bool failed;
	http_response_t response;
	char user_agent[64];
	char url[URL_SIZE];
};

static void download_run(void *arg)
{
	download_t *d = (download_t *)arg;
	http_request_t request;

	memset(&request, 0, sizeof(request));
	request.method     = "GET";
	request.url        = d->url;
	request.user_agent = d->user_agent;
	request.accept     = d->accept;
	request.follow     = true;
	request.connect_ms = 20000;
	request.data_ms    = 60000;
	request.cancel     = &d->cancel;
	d->failed          = http_perform(&request, &d->response) != HTTP_OK || d->response.code != 200;
	if (d->failed)
		ERROR_LOG(LOG_HTTP, "Error requesting '%s': %i", d->url, d->response.code);
	retro_atomic_store_release_int(&d->done, 1);
}

download_t *download_start(const char *url, const char *accept, const char *user_agent)
{
	download_t *d = (download_t *)calloc(1, sizeof(*d));

	if (!d)
		return NULL;
	INFO_LOG(LOG_HTTP, "HTTP GET request: %s", url);
	d->accept = accept;
	strlcpy(d->user_agent, user_agent, sizeof(d->user_agent));
	retro_atomic_int_init(&d->done, 0);
	cancel_token_init(&d->cancel);
	if (strlcpy(d->url, url, sizeof(d->url)) < sizeof(d->url))
		d->thread = sthread_create(download_run, d);
	if (!d->thread)
	{
		d->failed = true;
		retro_atomic_store_release_int(&d->done, 1);
	}
	return d;
}

bool download_done(const download_t *download)
{
	return retro_atomic_load_acquire_int((retro_atomic_int_t *)&download->done) != 0;
}

const char *download_data(const download_t *download, size_t *size)
{
	*size = download->failed ? 0 : download->response.body_size;
	return download->failed ? NULL : (const char *)download->response.body;
}

void download_free(download_t *download)
{
	if (!download)
		return;
	cancel_token_cancel(&download->cancel);
	if (download->thread)
		sthread_join(download->thread);
	cancel_token_free(&download->cancel);
	http_response_free(&download->response);
	free(download);
}
