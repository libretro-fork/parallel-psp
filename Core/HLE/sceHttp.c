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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/msvc.h>
#include <compat/posix_string.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>

#include "Common/LogC.h"
#include "Common/Net/WebRequest.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/NetWaits.h"
#include "Core/HLE/sceHttp.h"
#include "Core/HLE/sceNetResolver.h"
#include "Core/MemMapC.h"
#include "Core/Util/BlockAllocator.h"

#define DEFAULT_CONNECT_US (30 * 1000 * 1000)
#define DEFAULT_DATA_US    (120 * 1000 * 1000)
#define DEFAULT_TRIES      5

enum
{
	METHOD_GET,
	METHOD_POST,
	METHOD_HEAD
};

enum
{
	VERSION_1_0 = 1,
	VERSION_1_1 = 2
};

enum
{
	KIND_TEMPLATE   = 1,
	KIND_CONNECTION = 2,
	KIND_REQUEST    = 4,
	KIND_SETTINGS   = KIND_TEMPLATE | KIND_CONNECTION,
	KIND_ANY        = 7
};

/* What a job sends, and gets. The strings are behind it. */
typedef struct
{
	net_job_t job;
	http_request_t request;
	host_lookup_t lookup;
	http_url_t url;
	http_response_t response;
	int result;
	int id;
	u32 serial;
	char length[48];
	char text[1];
} http_job_t;

/* A template, a connection made with it, or a request on that, which start with what those have set. */
typedef struct
{
	int kind;
	u32 serial;
	/* all */
	char *user_agent;
	char *headers;             /* "Name: value\r\n" and so on */
	int version;
	u32 connect_us;
	u32 receive_us;
	int tries;
	/* connections and requests */
	char *host;
	char *scheme;
	u16 port;
	/* requests */
	int method;
	char *url;
	http_job_t *sending;
	int code;
	http_response_t response;
	size_t read;
	u32 header_address;        /* the guest's copy */
	u32 header_size;
} object_t;

static object_t **objects;     /* by id - 1; can have holes */
static int object_count;
static u32 next_serial;
static bool http_inited;

static char *copy_string(const char *s)
{
	const size_t size = strlen(s ? s : "") + 1;
	char *copy        = (char *)malloc(size);

	if (copy)
		memcpy(copy, s ? s : "", size);
	return copy;
}

static void replace_string(char **where, const char *s)
{
	char *copy = copy_string(s);

	if (!copy)
		return;
	free(*where);
	*where = copy;
}

static void free_object(object_t *o)
{
	if (!o)
		return;
	if (o->sending)
		cancel_token_cancel(&o->sending->job.cancel);
	if (o->header_address)
		block_free(&userMemory, o->header_address);
	http_response_free(&o->response);
	free(o->user_agent);
	free(o->headers);
	free(o->host);
	free(o->scheme);
	free(o->url);
	free(o);
}

/* The id, or 0 */
static int add_object(object_t *o)
{
	int i;

	for (i = 0; i < object_count && objects[i]; i++)
		;
	if (i == object_count)
	{
		object_t **grown = (object_t **)realloc(objects, (object_count + 1) * sizeof(*objects));

		if (!grown)
			return 0;
		objects = grown;
		object_count++;
	}
	objects[i] = o;
	return i + 1;
}

/* A new object with the settings of from, if any. */
static int new_object(int kind, const object_t *from, const char *user_agent, const char *host, const char *scheme,
	const char *url)
{
	object_t *o = (object_t *)calloc(1, sizeof(*o));
	int id      = 0;

	if (!o)
		return 0;
	o->kind       = kind;
	o->serial     = ++next_serial;
	o->version    = from ? from->version : VERSION_1_0;
	o->connect_us = from ? from->connect_us : DEFAULT_CONNECT_US;
	o->receive_us = from ? from->receive_us : DEFAULT_DATA_US;
	o->tries      = from ? from->tries : DEFAULT_TRIES;
	o->port       = from ? from->port : 80;
	o->code       = -1;
	o->user_agent = copy_string(from ? from->user_agent : user_agent);
	o->headers    = copy_string(from ? from->headers : NULL);
	o->host       = copy_string(host);
	o->scheme     = copy_string(scheme);
	o->url        = copy_string(url);
	if (o->user_agent && o->headers && o->host && o->scheme && o->url)
		id = add_object(o);
	if (!id)
		free_object(o);
	return id;
}

static object_t *find_object(int id, int kinds)
{
	object_t *o = id > 0 && id <= object_count ? objects[id - 1] : NULL;

	return o && (o->kind & kinds) ? o : NULL;
}

static int invalid_id(void)
{
	return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_INVALID_ID, "invalid id");
}

static int delete_object(int id, int kind)
{
	object_t *o = find_object(id, kind);

	if (!o)
		return invalid_id();
	objects[id - 1] = NULL;
	free_object(o);
	while (object_count > 0 && !objects[object_count - 1])
		object_count--;
	return hleLogDebug(LOG_sceNet, 0);
}

static void clear_objects(void)
{
	int i;

	for (i = 0; i < object_count; i++)
		free_object(objects[i]);
	free(objects);
	objects      = NULL;
	object_count = 0;
}

void __HttpShutdown(void)
{
	http_inited = false;
	clear_objects();
}

static int unimplemented(void)
{
	return hleLogWarning(LOG_sceNet, 0, "UNIMPL");
}

static int sceHttpInit(int pool_size)
{
	(void)pool_size;
	if (http_inited)
		return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_ALREADY_INITED, "http already inited");
	clear_objects();
	http_inited = true;
	return hleLogDebug(LOG_sceNet, 0);
}

static int sceHttpEnd(void)
{
	clear_objects();
	http_inited = false;
	return hleLogDebug(LOG_sceNet, 0);
}

/* --- templates, connections and requests --- */

/* PSP Browser seems to set userAgent to 0 and later set the User-Agent header using sceHttpAddExtraHeader */
static int sceHttpCreateTemplate(const char *user_agent, int version, int proxy)
{
	const int id = new_object(KIND_TEMPLATE, NULL, user_agent, NULL, NULL, NULL);

	(void)proxy;
	if (!id)
		return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_OUT_OF_MEMORY);
	objects[id - 1]->version = version;
	return hleLogDebug(LOG_sceNet, id);
}

static int create_connection(int template_id, const char *host, const char *scheme, u32 port)
{
	const object_t *from = find_object(template_id, KIND_TEMPLATE);
	int id;

	if (!from)
		return invalid_id();
	id = new_object(KIND_CONNECTION, from, NULL, host, scheme, NULL);
	if (!id)
		return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_OUT_OF_MEMORY);
	objects[id - 1]->port = (u16)port;
	return hleLogDebug(LOG_sceNet, id);
}

static int sceHttpCreateConnection(int template_id, const char *host, const char *scheme, u32 port, int keep_alive)
{
	(void)keep_alive;
	return create_connection(template_id, host, scheme, port);
}

static int sceHttpCreateConnectionWithURL(int template_id, const char *url, int keep_alive)
{
	http_url_t parsed;

	(void)keep_alive;
	if (!find_object(template_id, KIND_TEMPLATE))
		return invalid_id();
	if (!url || !http_url_parse(&parsed, url))
		return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_INVALID_URL, "invalid url");
	return create_connection(template_id, parsed.host, parsed.scheme, parsed.port);
}

/* The content's length comes after these. */
static int sceHttpCreateRequest(int connection_id, int method, const char *path)
{
	const object_t *from = find_object(connection_id, KIND_CONNECTION);
	int id;

	if (!from)
		return invalid_id();
	if (method < METHOD_GET || method > METHOD_HEAD)
		return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_UNKNOWN_METHOD, "unknown method");
	id = new_object(KIND_REQUEST, from, NULL, from->host, from->scheme, path);
	if (!id)
		return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_OUT_OF_MEMORY);
	objects[id - 1]->method = method;
	return hleLogDebug(LOG_sceNet, id);
}

static int sceHttpCreateRequestWithURL(int connection_id, int method, const char *url)
{
	http_url_t parsed;

	if (!find_object(connection_id, KIND_CONNECTION))
		return invalid_id();
	if (!url || !http_url_parse(&parsed, url))
		return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_INVALID_URL, "invalid url");
	return sceHttpCreateRequest(connection_id, method, url);
}

static int sceHttpDeleteTemplate(int id)
{
	return delete_object(id, KIND_TEMPLATE);
}

static int sceHttpDeleteConnection(int id)
{
	return delete_object(id, KIND_CONNECTION);
}

static int sceHttpDeleteRequest(int id)
{
	return delete_object(id, KIND_REQUEST);
}

/* --- settings --- */

static int sceHttpSetResolveRetry(int id, int tries)
{
	object_t *o = find_object(id, KIND_SETTINGS);

	if (!o)
		return invalid_id();
	o->tries = tries;
	return hleLogDebug(LOG_sceNet, 0);
}

static int sceHttpSetConnectTimeOut(int id, u32 us)
{
	object_t *o = find_object(id, KIND_ANY);

	if (!o)
		return invalid_id();
	o->connect_us = us;
	return hleLogDebug(LOG_sceNet, 0);
}

static int sceHttpSetSendTimeOut(int id, u32 us)
{
	(void)us;
	return find_object(id, KIND_ANY) ? (int)hleLogDebug(LOG_sceNet, 0) : invalid_id();
}

static int sceHttpSetRecvTimeOut(int id, u32 us)
{
	object_t *o = find_object(id, KIND_SETTINGS);

	if (!o)
		return invalid_id();
	o->receive_us = us;
	return hleLogDebug(LOG_sceNet, 0);
}

static int sceHttpSetResolveTimeOut(int id, u32 us)
{
	(void)us;
	return find_object(id, KIND_SETTINGS) ? (int)hleLogDebug(LOG_sceNet, 0) : invalid_id();
}

/* Takes the line of that name out. */
static void remove_header(char *headers, const char *name)
{
	const size_t chars = strlen(name);

	while (*headers)
	{
		char *next = strstr(headers, "\r\n");

		next = next ? next + 2 : headers + strlen(headers);
		if (!strncasecmp(headers, name, chars) && headers[chars] == ':')
			memmove(headers, next, strlen(next) + 1);
		else
			headers = next;
	}
}

static int sceHttpDeleteHeader(int id, const char *name)
{
	object_t *o = find_object(id, KIND_ANY);

	if (!o)
		return invalid_id();
	if (name)
		remove_header(o->headers, name);
	return hleLogDebug(LOG_sceNet, 0);
}

/* FIXME: PSP might not support a mode other than overwriting (0) */
static int sceHttpAddExtraHeader(int id, const char *name, const char *value, int mode)
{
	object_t *o = find_object(id, KIND_ANY);
	size_t used, size;
	char *grown;

	if (!o)
		return invalid_id();
	if (!name)
		return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_INVALID_VALUE, "no name");
	/* PSP Browser adds the User-Agent this way. */
	if (mode == 0 && !strcasecmp(name, "User-Agent"))
	{
		replace_string(&o->user_agent, value);
		return hleLogDebug(LOG_sceNet, 0);
	}
	remove_header(o->headers, name);
	value = value ? value : "";
	used  = strlen(o->headers);
	size  = used + strlen(name) + strlen(value) + 5;
	grown = (char *)realloc(o->headers, size);
	if (!grown)
		return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_OUT_OF_MEMORY);
	o->headers = grown;
	snprintf(grown + used, size - used, "%s: %s\r\n", name, value);
	return hleLogDebug(LOG_sceNet, 0);
}

/* --- sending --- */

static void http_run(net_job_t *job)
{
	http_job_t *h = (http_job_t *)job;

	host_lookup_run(&h->lookup, &job->cancel);
	h->request.address = h->lookup.known ? h->lookup.text : h->lookup.name;
	h->result          = http_perform(&h->request, &h->response);
}

static int http_finish(net_job_t *job, SceUID thread)
{
	http_job_t *h = (http_job_t *)job;
	object_t *o   = find_object(h->id, KIND_REQUEST);

	(void)thread;
	host_lookup_finish(&h->lookup);
	/* It can have been deleted, and another be there. */
	if (!o || o->serial != h->serial || o->sending != h)
		return (int)SCE_HTTP_ERROR_ABORTED;
	o->sending = NULL;
	if (h->result == HTTP_CANCELLED)
		return (int)SCE_HTTP_ERROR_ABORTED;
	if (h->result != HTTP_OK)
	{
		ERROR_LOG(LOG_sceNet, "No answer from %s (%d)", h->url.host, h->result);
		return -1;
	}
	o->code     = h->response.code;
	o->response = h->response;
	memset(&h->response, 0, sizeof(h->response));
	return 0;
}

static void http_release(net_job_t *job)
{
	http_job_t *h = (http_job_t *)job;
	object_t *o   = find_object(h->id, KIND_REQUEST);

	if (o && o->sending == h)
		o->sending = NULL;
	http_response_free(&h->response);
	free(h);
}

static http_job_t *new_job(const object_t *o, u32 body, u32 body_size)
{
	static const char *const methods[] = { "GET", "POST", "HEAD" };
	/* LittleBigPlanet only gave the path (/LITTLEBIGPLANETPSP_XML/login?) to sceHttpCreateRequest:
	 * the rest comes from the connection. */
	const bool path      = o->url[0] == '/';
	const size_t agent   = strlen(o->user_agent) + 1;
	const size_t headers = strlen(o->headers) + sizeof(((http_job_t *)0)->length);
	const size_t url     = strlen(o->url) + strlen(o->scheme) + strlen(o->host) + 16;
	http_job_t *h        = (http_job_t *)calloc(1, sizeof(*h) + agent + headers + url);
	http_request_t *request;
	char *text;

	if (!h)
		return NULL;
	request             = &h->request;
	text                = h->text;
	request->user_agent = text;
	memcpy(text, o->user_agent, agent);
	text                += agent;
	request->headers     = text;
	strlcpy(text, o->headers, headers);
	if (body_size > 0)
	{
		size_t used;

		remove_header(text, "Content-Length");
		used = strlen(text);
		snprintf(text + used, headers - used, "Content-Length: %u\r\n", body_size);
		request->body      = GetPointerUnchecked(body);
		request->body_size = body_size;
	}
	text += headers;
	if (path)
		snprintf(text, url, "%s://%s:%u%s", o->scheme, o->host, o->port, o->url);
	else
		strlcpy(text, o->url, url);
	if (!http_url_parse(&h->url, text))
	{
		free(h);
		return NULL;
	}
	request->method        = methods[o->method];
	request->version       = o->version == VERSION_1_0 ? "1.0" : "1.1";
	request->host          = h->url.host;
	request->port          = h->url.port;
	request->resource      = h->url.resource;
	request->connect_tries = o->tries;
	request->connect_ms    = (int)(o->connect_us / 1000);
	request->data_ms       = (int)(o->receive_us / 1000);
	request->cancel        = &h->job.cancel;
	h->job.run             = http_run;
	h->job.finish          = http_finish;
	h->job.release         = http_release;
	return h;
}

/* FIXME: JPCSP didn't do anything other than appending the data into internal buffer, does sceHttpSendRequest can be
 * called multiple times before using sceHttpGetStatusCode or sceHttpReadData? any game do this? */
static int sceHttpSendRequest(int id, u32 data, u32 size)
{
	object_t *o = find_object(id, KIND_REQUEST);
	http_job_t *h;

	if (!http_inited)
		return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_BEFORE_INIT, "http not initialized yet");
	if (!o)
		return invalid_id();
	if (size > 0 && !IsValidRange(data, size))
		return hleLogError(LOG_sceNet, -1, "invalid arg");
	if (o->sending)
		return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_BUSY, "still sending");
	/* The body is sent from where the game has it: its thread waits until it is. */
	if (size > 0)
		PrepareVideoMemoryAccess(data, size);
	h = new_job(o, data, size);
	if (!h)
		return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_INVALID_URL);
	host_lookup_start(&h->lookup, h->url.host);
	http_response_free(&o->response);
	o->code    = -1;
	o->read    = 0;
	o->sending = h;
	h->id      = id;
	h->serial  = o->serial;
	return hleLogDebug(LOG_sceNet, net_job_wait(&h->job, "http request"), "waiting");
}

static int sceHttpAbortRequest(int id)
{
	object_t *o = find_object(id, KIND_REQUEST);

	if (!o)
		return invalid_id();
	if (o->sending)
		cancel_token_cancel(&o->sending->job.cancel);
	return hleLogDebug(LOG_sceNet, 0);
}

/* --- what came back ---
 * FIXME: According to JPCSP, these try to connect the request first. */

static int sceHttpGetStatusCode(int id, u32 out)
{
	const object_t *o = find_object(id, KIND_REQUEST);

	if (!o)
		return invalid_id();
	if (!IsValidRange(out, 4))
		return hleLogError(LOG_sceNet, -1, "invalid arg");
	WriteUnchecked_U32(o->code, out);
	return hleLogDebug(LOG_sceNet, 0, "status %d", o->code);
}

/* Games will repeatedly call sceHttpReadData until it returns (the size read into the data buffer) 0. */
static int sceHttpReadData(int id, u32 data, u32 size)
{
	object_t *o = find_object(id, KIND_REQUEST);

	if (!o)
		return invalid_id();
	if (!IsValidRange(data, size))
		return hleLogError(LOG_sceNet, -1, "invalid arg");
	if (size > o->response.body_size - o->read)
		size = (u32)(o->response.body_size - o->read);
	if (size > 0)
		MemcpyToGuestUnchecked(data, o->response.body + o->read, size);
	o->read += size;
	/* Faking latency to slow down download progressbar, since the full content is already here. */
	return hleDelayResult(hleLogDebug(LOG_sceNet, size), "fake read data latency", 5000);
}

/* Note: Megaman PoweredUp seems to have an invalid address stored at the headerAddrPtr location, may be the game expecting us
 * (network library) to give them a valid header address? */
static int sceHttpGetAllHeader(int id, u32 address_out, u32 size_out)
{
	object_t *o = find_object(id, KIND_REQUEST);
	u32 size;

	if (!o)
		return invalid_id();
	if (!IsValidRange(address_out, 4) || !IsValidRange(size_out, 4))
		return hleLogError(LOG_sceNet, -1, "invalid arg");
	/* libhttp.prx (6.60) keeps the header block as received, up to and including the blank line
	 * that ends it, and sceHttpGetAllHeader hands it out NUL-terminated with the NUL counted in the size. */
	size = (u32)o->response.head_size + 1;
	if (o->header_size != size)
	{
		u32 rounded = size;

		if (o->header_address)
			block_free(&userMemory, o->header_address);
		o->header_size    = 0;
		o->header_address = block_alloc(&userMemory, &rounded, false, "sceHttp response headers");
		if (o->header_address == (u32)-1)
		{
			o->header_address = 0;
			return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_OUT_OF_MEMORY);
		}
		o->header_size = size;
	}
	if (size > 1)
		MemcpyToGuestUnchecked(o->header_address, o->response.head, size - 1);
	WriteUnchecked_U8(0, o->header_address + size - 1);
	WriteUnchecked_U32(size, size_out);
	WriteUnchecked_U32(o->header_address, address_out);
	return hleLogDebug(LOG_sceNet, 0);
}

/* FIXME: the length is SceULong64 but this argument should be a 32bit pointer instead of 64bit, right? */
static int sceHttpGetContentLength(int id, u32 out)
{
	const object_t *o = find_object(id, KIND_REQUEST);
	const char *length;
	size_t size;

	if (!o)
		return invalid_id();
	if (!IsValidRange(out, 8))
		return hleLogError(LOG_sceNet, -1, "invalid arg");
	length = http_header(&o->response, "Content-Length", &size);
	if (!length)
		return hleLogError(LOG_sceNet, SCE_HTTP_ERROR_NO_CONTENT_LENGTH, "no content length");
	WriteUnchecked_U64(strtoul(length, NULL, 10), out);
	return hleLogDebug(LOG_sceNet, 0);
}

static int sceHttpGetNetworkErrno(int id, u32 out)
{
	(void)id;
	if (IsValidRange(out, 4))
		WriteUnchecked_U32(0, out); /* dummy error code 0 (no error?) */
	return unimplemented();
}

HLE_WRAP1(HLE_RET, sceHttpInit, N)
HLE_WRAP0(HLE_RET, sceHttpEnd)
HLE_WRAP0(HLE_RET, unimplemented)
HLE_WRAP2(HLE_RET, sceHttpGetStatusCode, N, N)
HLE_WRAP3(HLE_RET, sceHttpReadData, N, N, N)
HLE_WRAP3(HLE_RET, sceHttpSendRequest, N, N, N)
HLE_WRAP1(HLE_RET, sceHttpDeleteRequest, N)
HLE_WRAP2(HLE_RET, sceHttpDeleteHeader, N, S)
HLE_WRAP1(HLE_RET, sceHttpDeleteConnection, N)
HLE_WRAP2(HLE_RET, sceHttpSetConnectTimeOut, N, N)
HLE_WRAP2(HLE_RET, sceHttpSetSendTimeOut, N, N)
HLE_WRAP3(HLE_RET, sceHttpCreateRequest, N, N, S)
HLE_WRAP5(HLE_RET, sceHttpCreateConnection, N, S, S, N, N)
HLE_WRAP2(HLE_RET, sceHttpGetNetworkErrno, N, N)
HLE_WRAP4(HLE_RET, sceHttpAddExtraHeader, N, S, S, N)
HLE_WRAP1(HLE_RET, sceHttpAbortRequest, N)
HLE_WRAP1(HLE_RET, sceHttpDeleteTemplate, N)
HLE_WRAP2(HLE_RET, sceHttpSetResolveRetry, N, N)
HLE_WRAP2(HLE_RET, sceHttpSetResolveTimeOut, N, N)
HLE_WRAP3(HLE_RET, sceHttpCreateTemplate, S, N, N)
HLE_WRAP3(HLE_RET, sceHttpCreateRequestWithURL, N, N, S)
HLE_WRAP3(HLE_RET, sceHttpCreateConnectionWithURL, N, S, N)
HLE_WRAP2(HLE_RET, sceHttpSetRecvTimeOut, N, N)
HLE_WRAP3(HLE_RET, sceHttpGetAllHeader, N, N, N)
HLE_WRAP2(HLE_RET, sceHttpGetContentLength, N, N)

static const HLEFunction sceHttp[] =
{
	{ 0xAB1ABE07, Wrap_sceHttpInit, "sceHttpInit", 'i', "i", 0, 0 },
	{ 0xD1C8945E, Wrap_sceHttpEnd, "sceHttpEnd", 'i', "", 0, 0 },
	{ 0xA6800C34, Wrap_unimplemented, "sceHttpInitCache", 'i', "i", 0, 0 },
	{ 0x78B54C09, Wrap_unimplemented, "sceHttpEndCache", 'i', "", 0, 0 },
	{ 0x59E6D16F, Wrap_unimplemented, "sceHttpEnableCache", 'i', "i", 0, 0 },
	{ 0xCCBD167A, Wrap_unimplemented, "sceHttpDisableCache", 'i', "i", 0, 0 },
	{ 0xD70D4847, Wrap_unimplemented, "sceHttpGetProxy", 'x', "xxxxxx", 0, 0 },
	{ 0x4CC7D78F, Wrap_sceHttpGetStatusCode, "sceHttpGetStatusCode", 'i', "ix", 0, 0 },
	{ 0xEDEEB999, Wrap_sceHttpReadData, "sceHttpReadData", 'i', "ixx", 0, 0 },
	{ 0xBB70706F, Wrap_sceHttpSendRequest, "sceHttpSendRequest", 'i', "ixx", 0, 0 },
	{ 0xA5512E01, Wrap_sceHttpDeleteRequest, "sceHttpDeleteRequest", 'i', "i", 0, 0 },
	{ 0x15540184, Wrap_sceHttpDeleteHeader, "sceHttpDeleteHeader", 'i', "is", 0, 0 },
	{ 0x5152773B, Wrap_sceHttpDeleteConnection, "sceHttpDeleteConnection", 'i', "i", 0, 0 },
	{ 0x8ACD1F73, Wrap_sceHttpSetConnectTimeOut, "sceHttpSetConnectTimeOut", 'i', "ix", 0, 0 },
	{ 0x9988172D, Wrap_sceHttpSetSendTimeOut, "sceHttpSetSendTimeOut", 'i', "ix", 0, 0 },
	{ 0xF0F46C62, Wrap_unimplemented, "sceHttpSetProxy", 'x', "xxxxx", 0, 0 },
	{ 0x0DAFA58F, Wrap_unimplemented, "sceHttpEnableCookie", 'i', "i", 0, 0 },
	{ 0x78A0D3EC, Wrap_unimplemented, "sceHttpEnableKeepAlive", 'i', "i", 0, 0 },
	{ 0x0B12ABFB, Wrap_unimplemented, "sceHttpDisableCookie", 'i', "i", 0, 0 },
	{ 0xC7EF2559, Wrap_unimplemented, "sceHttpDisableKeepAlive", 'i', "i", 0, 0 },
	{ 0xE4D21302, Wrap_unimplemented, "sceHttpsInit", 'i', "iiii", 0, 0 },
	{ 0xF9D8EB63, Wrap_unimplemented, "sceHttpsEnd", 'i', "", 0, 0 },
	{ 0x47347B50, Wrap_sceHttpCreateRequest, "sceHttpCreateRequest", 'i', "iisX", 0, 0 },
	{ 0x8EEFD953, Wrap_sceHttpCreateConnection, "sceHttpCreateConnection", 'i', "issxi", 0, 0 },
	{ 0xD081EC8F, Wrap_sceHttpGetNetworkErrno, "sceHttpGetNetworkErrno", 'i', "ix", 0, 0 },
	{ 0x3EABA285, Wrap_sceHttpAddExtraHeader, "sceHttpAddExtraHeader", 'i', "issi", 0, 0 },
	{ 0xC10B6BD9, Wrap_sceHttpAbortRequest, "sceHttpAbortRequest", 'i', "i", 0, 0 },
	{ 0xFCF8C055, Wrap_sceHttpDeleteTemplate, "sceHttpDeleteTemplate", 'i', "i", 0, 0 },
	{ 0xF49934F6, Wrap_unimplemented, "sceHttpSetMallocFunction", 'i', "xxx", 0, 0 },
	{ 0x03D9526F, Wrap_sceHttpSetResolveRetry, "sceHttpSetResolveRetry", 'i', "ii", 0, 0 },
	{ 0x47940436, Wrap_sceHttpSetResolveTimeOut, "sceHttpSetResolveTimeOut", 'i', "ix", 0, 0 },
	{ 0x2A6C3296, Wrap_unimplemented, "sceHttpSetAuthInfoCB", 'i', "ix", 0, 0 },
	{ 0x0809C831, Wrap_unimplemented, "sceHttpEnableRedirect", 'i', "i", 0, 0 },
	{ 0x9FC5F10D, Wrap_unimplemented, "sceHttpEnableAuth", 'i', "i", 0, 0 },
	{ 0x1A0EBB69, Wrap_unimplemented, "sceHttpDisableRedirect", 'i', "i", 0, 0 },
	{ 0xAE948FEE, Wrap_unimplemented, "sceHttpDisableAuth", 'i', "i", 0, 0 },
	{ 0x76D1363B, Wrap_unimplemented, "sceHttpSaveSystemCookie", 'i', "", 0, 0 },
	{ 0x87797BDD, Wrap_unimplemented, "sceHttpsLoadDefaultCert", 'i', "ii", 0, 0 },
	{ 0xF1657B22, Wrap_unimplemented, "sceHttpLoadSystemCookie", 'i', "", 0, 0 },
	{ 0x9B1F1F36, Wrap_sceHttpCreateTemplate, "sceHttpCreateTemplate", 'i', "sii", 0, 0 },
	{ 0xB509B09E, Wrap_sceHttpCreateRequestWithURL, "sceHttpCreateRequestWithURL", 'i', "iisX", 0, 0 },
	{ 0xCDF8ECB9, Wrap_sceHttpCreateConnectionWithURL, "sceHttpCreateConnectionWithURL", 'i', "isi", 0, 0 },
	{ 0x1F0FC3E3, Wrap_sceHttpSetRecvTimeOut, "sceHttpSetRecvTimeOut", 'i', "ix", 0, 0 },
	{ 0xDB266CCF, Wrap_sceHttpGetAllHeader, "sceHttpGetAllHeader", 'i', "ixx", 0, 0 },
	{ 0x0282A3BD, Wrap_sceHttpGetContentLength, "sceHttpGetContentLength", 'i', "ix", 0, 0 },
	{ 0x7774BF4C, NULL, "sceHttpAddCookie", '?', "", 0, 0 },
	{ 0x68AB0F86, Wrap_unimplemented, "sceHttpsInitWithPath", 'i', "iii", 0, 0 },
	{ 0xB3FAF831, Wrap_unimplemented, "sceHttpsDisableOption", 'i', "i", 0, 0 },
	{ 0x2255551E, NULL, "sceHttpGetNetworkPspError", '?', "", 0, 0 },
	{ 0xAB1540D5, NULL, "sceHttpsGetSslError", '?', "", 0, 0 },
	{ 0xA4496DE5, Wrap_unimplemented, "sceHttpSetRedirectCallback", 'i', "ixx", 0, 0 },
	{ 0x267618F4, Wrap_unimplemented, "sceHttpSetAuthInfoCallback", 'i', "ixx", 0, 0 },
	{ 0x569A1481, Wrap_unimplemented, "sceHttpsSetSslCallback", 'i', "ixx", 0, 0 },
	{ 0xBAC31BF1, NULL, "sceHttpsEnableOption", '?', "", 0, 0 },
	{ 0xCC920C12, NULL, "sceHttpEnableNagle", '?', "", 0, 0 },
	{ 0xD29163DA, NULL, "sceHttpDisableNagle", '?', "", 0, 0 }
};

void Register_sceHttp(void)
{
	RegisterHLEModule("sceHttp", ARRAY_SIZE(sceHttp), sceHttp);
}
