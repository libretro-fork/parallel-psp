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
#include <stdlib.h>
#include <string.h>

#include <compat/msvc.h>
#include <compat/posix_string.h>
#include <compat/strl.h>
#include <rthreads/rthreads.h>
#include <string/stdstring.h>

#include "Common/Data/Encoding/Inflate.h"
#include "Common/LogC.h"
#include "Common/Net/WebRequest.h"
#include "Common/Net/Resolve.h"

#define FIRST_BYTES   4096
#define MOST_HEAD     0x10000
#define MOST_BYTES    0x10000000
#define MOST_UNPACKED 1032         /* times: deflate can't do more */
#define REDIRECTS     8
#define URL_SIZE      2048

/* --- URLs --- */

bool http_url_parse(http_url_t *out, const char *url)
{
	const char *host = strstr(url, "://");
	const char *end, *port;
	size_t size;

	if (!host || (size_t)(host - url) >= sizeof(out->scheme) || host - url < 2)
		return false;
	strlcpy(out->scheme, url, host - url + 1);
	host += 3;
	end   = strchr(host, '/');
	if (!end)
		end = host + strlen(host);
	out->resource = *end ? end : "/";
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

bool http_url_join(char *out, size_t size, const char *base, const char *location, size_t location_size)
{
	const char *host = strstr(base, "://");
	const char *path;
	size_t keep, i;

	if (!host || !location_size)
		return false;
	host += 3;
	path  = strchr(host, '/');
	for (i = 0; i + 3 <= location_size && memcmp(location + i, "://", 3); i++)
		;
	if (i + 3 <= location_size)
		keep = 0;                                     /* all of one */
	else if (location_size > 2 && location[0] == '/' && location[1] == '/')
		keep = host - 2 - base;                       /* another host */
	else if (location[0] == '/')
		keep = path ? (size_t)(path - base) : strlen(base);
	else
		keep = path ? (size_t)(strrchr(path, '/') + 1 - base) : strlen(base);
	if (keep + location_size + 2 > size)
		return false;
	memcpy(out, base, keep);
	if (keep && !path && location[0] != '/')
		out[keep++] = '/';
	memcpy(out + keep, location, location_size);
	out[keep + location_size] = '\0';
	return true;
}

/* --- the connection --- */

static bool send_all(uintptr_t s, const char *data, size_t size, const http_request_t *request)
{
	while (size > 0)
	{
		const int most = size > 0x100000 ? 0x100000 : (int)size;
		int sent;

		if (net_wait(&s, NULL, 1, true, request->data_ms, NULL, request->cancel) != NET_WAIT_READY)
			return false;
		sent = (int)send((SOCKET)s, data, most, MSG_NOSIGNAL);
		if (sent < 0)
		{
			if (socket_errno == EAGAIN || socket_errno == EWOULDBLOCK || socket_errno == EINTR)
				continue;
			return false;
		}
		data += sent;
		size -= sent;
	}
	return true;
}

static bool send_request(uintptr_t s, const http_request_t *request)
{
	static const char format[] = "%s %s HTTP/%s\r\nHost: %s\r\nUser-Agent: %s\r\nAccept: %s\r\nConnection: close\r\n%s\r\n";
	const char *version  = request->version ? request->version : "1.1";
	const char *accept   = request->accept ? request->accept : "*/*";
	const char *headers  = request->headers ? request->headers : "";
	const size_t size    = sizeof(format) + strlen(request->method) + strlen(request->resource) + strlen(version)
		+ strlen(request->host) + strlen(request->user_agent) + strlen(accept) + strlen(headers);
	char *text           = (char *)malloc(size);
	bool sent;

	if (!text)
		return false;
	snprintf(text, size, format, request->method, request->resource, version, request->host,
		request->user_agent, accept, headers);
	sent = send_all(s, text, strlen(text), request) && send_all(s, (const char *)request->body, request->body_size, request);
	free(text);
	return sent;
}

/* What has been received. The parts of a chunked body are moved together where they are. */
typedef struct
{
	uintptr_t s;
	const http_request_t *request;
	u8 *data;
	size_t size;
	size_t capacity;
} reader_t;

/* The bytes there are more now: 0 at the end, < 0 if there won't be any more. */
static int receive(reader_t *r, size_t expected)
{
	for (;;)
	{
		int got;

		if (r->size + 1024 > r->capacity || expected > r->capacity)
		{
			size_t capacity = r->capacity ? r->capacity * 2 : FIRST_BYTES;
			u8 *grown;

			if (capacity < expected)
				capacity = expected;
			if (capacity > MOST_BYTES)
				return -1;
			grown = (u8 *)realloc(r->data, capacity);
			if (!grown)
				return -1;
			r->data     = grown;
			r->capacity = capacity;
		}
		if (net_wait(&r->s, NULL, 1, false, r->request->data_ms, NULL, r->request->cancel) != NET_WAIT_READY)
			return -1;
		got = (int)recv((SOCKET)r->s, (char *)r->data + r->size, r->capacity - r->size, 0);
		if (got >= 0)
		{
			r->size += got;
			return got;
		}
		if (socket_errno != EAGAIN && socket_errno != EWOULDBLOCK && socket_errno != EINTR)
			return -1;
	}
}

/* Where the empty line ends, from from on, 0 if it isn't there yet. */
static size_t find_head_end(const u8 *data, size_t from, size_t size)
{
	size_t i;

	for (i = from; i < size; i++)
		if (data[i] == '\n' && i > from && (data[i - 1] == '\n' || (i > from + 1 && data[i - 1] == '\r' && data[i - 2] == '\n')))
			return i + 1;
	return 0;
}

static const char *find_header(const char *head, size_t head_size, const char *name, size_t *size)
{
	const char *end    = head + head_size;
	const size_t chars = strlen(name);

	while (head < end)
	{
		const char *line = (const char *)memchr(head, '\n', end - head);

		if (!line)
			break;
		line++;
		if ((size_t)(line - head) > chars && head[chars] == ':' && !strncasecmp(head, name, chars))
		{
			const char *last = line;

			head += chars + 1;
			while (head < last && (*head == ' ' || *head == '\t'))
				head++;
			while (last > head && (last[-1] == '\n' || last[-1] == '\r' || last[-1] == ' '))
				last--;
			*size = last - head;
			return head;
		}
		head = line;
	}
	return NULL;
}

static bool header_has(const char *head, size_t head_size, const char *name, const char *what)
{
	const size_t chars = strlen(what);
	size_t size        = 0;
	const char *value  = find_header(head, head_size, name, &size);

	for (; value && size >= chars; value++, size--)
		if (!strncasecmp(value, what, chars))
			return true;
	return false;
}

/* A line's end from from on, or 0 */
static size_t find_line_end(const reader_t *r, size_t from)
{
	const u8 *end = from < r->size ? (const u8 *)memchr(r->data + from, '\n', r->size - from) : NULL;

	return end ? (size_t)(end - r->data) + 1 : 0;
}

/* The body from start on, in chunks. Returns where it ends. */
static size_t read_chunks(reader_t *r, size_t start, bool *complete)
{
	size_t out = start;
	size_t in  = start;

	for (;;)
	{
		unsigned long chunk;
		size_t line;

		while ((line = find_line_end(r, in)) == 0)
			if (r->size - in > FIRST_BYTES || receive(r, 0) <= 0)
				return out;
		if (r->data[in] == '\r' || r->data[in] == '\n')
			return out;
		chunk = strtoul((const char *)r->data + in, NULL, 16);
		in    = line;
		if (chunk == 0)
		{
			*complete = true;
			return out;
		}
		if (chunk > MOST_BYTES)
			return out;
		while (chunk > 0)
		{
			size_t there = r->size - in;

			if (there > chunk)
				there = chunk;
			memmove(r->data + out, r->data + in, there);
			out   += there;
			in    += there;
			chunk -= (unsigned long)there;
			if (in == r->size)
				in = r->size = out;
			if (chunk > 0 && receive(r, 0) <= 0)
				return out;
		}
		/* The line end after it */
		while ((line = find_line_end(r, in)) == 0)
			if (r->size - in > 2 || receive(r, 0) <= 0)
				return out;
		in = line;
	}
}

static void unpack(http_response_t *response)
{
	const u8 *end = response->body + response->body_size;
	size_t size;
	u8 *plain;
	s64 got;

	if (response->body_size < 18)
		return;
	/* A gzip file ends with its size. */
	size = end[-4] | end[-3] << 8 | end[-2] << 16 | (size_t)end[-1] << 24;
	if (size > MOST_BYTES || size / MOST_UNPACKED > response->body_size)
		return;
	plain = (u8 *)malloc(size + 1);
	if (!plain)
		return;
	got = InflateBuffer(31, response->body, response->body_size, plain, size, NULL);
	if (got < 0)
	{
		ERROR_LOG(LOG_HTTP, "Error decompressing using zlib");
		free(plain);
		return;
	}
	response->memory[1] = plain;
	response->body      = plain;
	response->body_size = (size_t)got;
}

static bool read_response(reader_t *r, http_response_t *response)
{
	size_t head = 0;
	size_t end, length_size, body;
	const char *text, *length;

	do
	{
		int code;

		while ((end = find_head_end(r->data, head, r->size)) == 0)
			if (r->size - head > MOST_HEAD || receive(r, 0) <= 0)
				return false;
		/* "HTTP/1.1 200 OK" */
		text = (const char *)memchr(r->data + head, ' ', end - head);
		code = text ? atoi(text) : 0;
		if (code < 100)
		{
			ERROR_LOG(LOG_HTTP, "Could not parse HTTP status code");
			return false;
		}
		response->code = code;
		if (code >= 200 || code == 101)
			break;
		/* 100 Continue is not it yet. */
		head = end;
	} while (true);

	text = (const char *)r->data + head;
	body = end;
	if (string_is_equal(r->request->method, "HEAD") || response->code == 204 || response->code == 304)
	{
		response->complete = true;
		end                = r->size = body;
	}
	else if (header_has(text, body - head, "Transfer-Encoding", "chunked"))
		end = read_chunks(r, body, &response->complete);
	else if ((length = find_header(text, body - head, "Content-Length", &length_size)) != NULL)
	{
		const unsigned long wanted = strtoul(length, NULL, 10);

		while (r->size - body < wanted && receive(r, wanted <= MOST_BYTES ? body + wanted + 1024 : 0) > 0)
			;
		response->complete = r->size - body >= wanted;
		end                = response->complete ? body + wanted : r->size;
	}
	else
	{
		int got;

		while ((got = receive(r, 0)) > 0)
			;
		response->complete = got == 0;
		end                = r->size;
	}
	response->head      = (char *)r->data + head;
	response->head_size = body - head;
	response->body      = r->data + body;
	response->body_size = end - body;
	if (header_has(response->head, response->head_size, "Content-Encoding", "gzip"))
		unpack(response);
	return true;
}

int http_perform(const http_request_t *request, http_response_t *response)
{
	const char *error = "";
	const char *host  = request->address ? request->address : request->host;
	char service[16];
	struct addrinfo *addresses;
	reader_t reader;
	intptr_t s = -1;
	int tries;

	memset(response, 0, sizeof(*response));
	snprintf(service, sizeof(service), "%d", request->port);
	addresses = request->port > 0 && request->port < 0x10000 ? net_resolve(host, service, AF_UNSPEC, &error) : NULL;
	if (!addresses)
	{
		WARN_LOG(LOG_Net, "Failed to resolve host '%s': '%s'", host, error);
		return HTTP_UNRESOLVED;
	}
	for (tries = 0; s == -1 && tries < request->connect_tries && !cancel_token_is_cancelled(request->cancel); tries++)
		s = net_connect(addresses, request->connect_ms, request->cancel);
	net_resolve_free(addresses);
	if (s != -1)
	{
		memset(&reader, 0, sizeof(reader));
		reader.s       = (uintptr_t)s;
		reader.request = request;
		if (!send_request((uintptr_t)s, request) || !read_response(&reader, response))
		{
			free(reader.data);
			reader.data = NULL;
		}
		response->memory[0] = reader.data;
		closesocket((SOCKET)s);
		if (reader.data && !cancel_token_is_cancelled(request->cancel))
			return HTTP_OK;
		http_response_free(response);
	}
	if (cancel_token_is_cancelled(request->cancel))
		return HTTP_CANCELLED;
	return s == -1 ? HTTP_NO_CONNECTION : HTTP_NO_RESPONSE;
}

void http_response_free(http_response_t *response)
{
	free(response->memory[0]);
	free(response->memory[1]);
	memset(response, 0, sizeof(*response));
}

const char *http_header(const http_response_t *response, const char *name, size_t *size)
{
	return find_header(response->head, response->head_size, name, size);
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
	char next[URL_SIZE];
};

static bool download_try(download_t *d)
{
	http_request_t request;
	http_url_t url;
	int redirects;

	for (redirects = 0; redirects < REDIRECTS; redirects++)
	{
		const char *location;
		size_t size;

		if (!http_url_parse(&url, d->url))
			return false;
		memset(&request, 0, sizeof(request));
		request.method        = "GET";
		request.host          = url.host;
		request.port          = url.port;
		request.resource      = url.resource;
		request.user_agent    = d->user_agent;
		request.accept        = d->accept;
		request.headers       = "Accept-Encoding: gzip\r\n";
		request.connect_tries = 2;
		request.connect_ms    = 20000;
		request.data_ms       = 60000;
		request.cancel        = &d->cancel;
		if (http_perform(&request, &d->response) != HTTP_OK)
			return false;
		if (d->response.code == 200)
			return d->response.complete;
		location = d->response.code / 100 == 3 ? http_header(&d->response, "Location", &size) : NULL;
		if (!location || !http_url_join(d->next, sizeof(d->next), d->url, location, size))
			break;
		INFO_LOG(LOG_HTTP, "Download of %s redirected to %s", d->url, d->next);
		strlcpy(d->url, d->next, sizeof(d->url));
		http_response_free(&d->response);
	}
	ERROR_LOG(LOG_HTTP, "Error requesting '%s': %i", d->url, d->response.code);
	return false;
}

static void download_run(void *arg)
{
	download_t *d = (download_t *)arg;

	d->failed = !download_try(d);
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
