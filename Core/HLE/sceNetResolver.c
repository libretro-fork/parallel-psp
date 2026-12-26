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

#include "ppsspp_config.h"

#include "Common/Net/SocketCompat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/msvc.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>

#include "Common/Net/Resolve.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/NetWaits.h"
#include "Core/HLE/sceNetResolver.h"
#include "Core/MemMapC.h"

/* A PSP may well have fewer. */
#define RESOLVERS 32
#define ANSWERS   32

typedef struct
{
	int id;                    /* 0 if it isn't used */
	bool running;
} resolver_t;

typedef struct
{
	net_job_t job;
	host_lookup_t lookup;
	char host[256];
	int id;
	u32 out;
	int tries;
	int failure;               /* what the guest gets if nothing is found */
	u32 address;
	bool found;
} resolve_job_t;

typedef struct
{
	char server[64];
	char name[256];
	u32 address;
} answer_t;

static resolver_t resolvers[RESOLVERS];
static int next_id = 1;
/* NOTE: It starts as true, needed for Outrun 2006. */
static bool initialized = true;

static answer_t answers[ANSWERS];
static int next_answer;

/* --- names --- */

static void use_address(host_lookup_t *lookup)
{
	const u8 *ip = (const u8 *)&lookup->address;

	lookup->known = true;
	snprintf(lookup->text, sizeof(lookup->text), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

void host_lookup_start(host_lookup_t *lookup, const char *host)
{
	int i;

	memset(lookup, 0, sizeof(*lookup));
	infra_dns_rules(host, lookup->name, sizeof(lookup->name), lookup->server, sizeof(lookup->server));
	if (net_is_ipv4(lookup->name, &lookup->address))
		use_address(lookup);
	for (i = 0; i < ANSWERS && !lookup->known; i++)
	{
		if (!answers[i].name[0] || !string_is_equal(answers[i].name, lookup->name)
				|| !string_is_equal(answers[i].server, lookup->server))
			continue;
		lookup->address = answers[i].address;
		use_address(lookup);
	}
}

void host_lookup_run(host_lookup_t *lookup, const cancel_token_t *cancel)
{
	if (lookup->known || !net_ask_dns(lookup->server, lookup->name, &lookup->address, cancel))
		return;
	use_address(lookup);
	lookup->asked = true;
}

void host_lookup_finish(const host_lookup_t *lookup)
{
	answer_t *answer = &answers[next_answer];

	if (!lookup->asked)
		return;
	strlcpy(answer->server, lookup->server, sizeof(answer->server));
	strlcpy(answer->name, lookup->name, sizeof(answer->name));
	answer->address = lookup->address;
	next_answer     = (next_answer + 1) % ANSWERS;
}

/* --- sceNetResolver --- */

static resolver_t *find_resolver(int id)
{
	int i;

	for (i = 0; id > 0 && i < RESOLVERS; i++)
		if (resolvers[i].id == id)
			return &resolvers[i];
	return NULL;
}

static int sceNetResolverInit(void)
{
	/* Hardcoded aliases that were here have been moved to the infra-dns.json file. */
	initialized = true;
	return hleLogInfo(LOG_sceNet, 0);
}

void __NetResolverShutdown(void)
{
	memset(resolvers, 0, sizeof(resolvers));
	initialized = false;
}

static int sceNetResolverTerm(void)
{
	__NetResolverShutdown();
	return hleLogInfo(LOG_sceNet, 0);
}

/* TODO: Add DoState, store the ID gen and active resolvers. */

static void resolve_run(net_job_t *job)
{
	resolve_job_t *r = (resolve_job_t *)job;
	int i;

	for (i = 0; i < r->tries && !r->found && !cancel_token_is_cancelled(&job->cancel); i++)
	{
		struct addrinfo *addresses, *at;

		host_lookup_run(&r->lookup, &job->cancel);
		if (r->lookup.known)
		{
			r->address = r->lookup.address;
			r->found   = true;
			break;
		}
		addresses = net_resolve(r->lookup.name, NULL, AF_UNSPEC, NULL);
		r->found  = addresses != NULL;
		for (at = addresses; at; at = at->ai_next)
			if (at->ai_family == AF_INET)
				memcpy(&r->address, &((const struct sockaddr_in *)at->ai_addr)->sin_addr, 4);
		net_resolve_free(addresses);
	}
}

static int resolve_finish(net_job_t *job, SceUID thread)
{
	resolve_job_t *r     = (resolve_job_t *)job;
	resolver_t *resolver = find_resolver(r->id);
	const u8 *ip         = (const u8 *)&r->address;

	(void)thread;
	if (resolver)
		resolver->running = false;
	if (!r->found)
	{
		ERROR_LOG(LOG_sceNet, "Error resolving %s", r->lookup.name);
		return r->failure;
	}
	host_lookup_finish(&r->lookup);
	if (IsValidRange(r->out, 4))
		WriteUnchecked_U32(r->address, r->out);
	INFO_LOG(LOG_sceNet, "sceNetResolver - Hostname: %s => IPv4: %u.%u.%u.%u", r->host, ip[0], ip[1], ip[2], ip[3]);
	return 0;
}

static void resolve_release(net_job_t *job)
{
	free(job);
}

/* The thread waits, whichever of the two the game calls: note that timeouts are in seconds. */
static int start_ntoa(int id, const char *host, u32 out, int tries, int failure)
{
	resolver_t *resolver;
	resolve_job_t *r;

	if (!initialized)
		return hleLogError(LOG_sceNet, SCE_NET_RESOLVER_ERROR_STOPPED, "Resolver subsystem not running");
	resolver = find_resolver(id);
	if (!resolver)
		return hleLogError(LOG_sceNet, SCE_NET_RESOLVER_ERROR_BAD_ID, "Bad Resolver Id: %i", id);
	if (tries <= 0 || !host || !IsValidRange(out, 4))
		return hleLogError(LOG_sceNet, failure);
	r = (resolve_job_t *)calloc(1, sizeof(*r));
	if (!r)
		return hleLogError(LOG_sceNet, failure, "no memory");
	host_lookup_start(&r->lookup, host);
	strlcpy(r->host, host, sizeof(r->host));
	r->job.run        = resolve_run;
	r->job.finish     = resolve_finish;
	r->job.release    = resolve_release;
	r->id             = id;
	r->out            = out;
	r->tries          = tries;
	r->failure        = failure;
	resolver->running = true;
	return hleLogDebug(LOG_sceNet, net_job_wait(&r->job, "inet resolve"), "waiting");
}

static int sceNetResolverStartNtoA(int id, const char *host, u32 out, int timeout, int retry)
{
	(void)timeout;
	return start_ntoa(id, host, out, retry, -1);
}

static int sceNetResolverStartNtoAAsync(int id, const char *host, u32 out, int timeout, int retry)
{
	(void)timeout;
	(void)retry;
	return start_ntoa(id, host, out, 1, (int)SCE_NET_RESOLVER_ERROR_INVALID_HOST);
}

static int not_there_yet(void)
{
	if (!initialized)
		return hleLogError(LOG_sceNet, SCE_NET_RESOLVER_ERROR_STOPPED, "Resolver subsystem not running");
	return hleLogError(LOG_sceNet, 0, "UNIMPL");
}

/* TODO: Implement after confirming that this returns the state of running */
static int sceNetResolverPollAsync(int id, u32 unknown)
{
	(void)id;
	(void)unknown;
	return not_there_yet();
}

/* TODO: Implement after confirming that this blocks current thread until running flips to false */
static int sceNetResolverWaitAsync(int id, u32 unknown)
{
	(void)id;
	(void)unknown;
	return not_there_yet();
}

/* TODO: Implement via getnameinfo */
static int sceNetResolverStartAtoN(int id, u32 address, u32 host, int size, int timeout, int retry)
{
	(void)id;
	(void)address;
	(void)host;
	(void)size;
	(void)timeout;
	(void)retry;
	return not_there_yet();
}

static int sceNetResolverStartAtoNAsync(int id, u32 address, u32 host, int size, int timeout, int retry)
{
	return sceNetResolverStartAtoN(id, address, host, size, timeout, retry);
}

static int sceNetResolverCreate(u32 id_address, u32 buffer, int buffer_size)
{
	int i;

	if (!IsValidRange(id_address, 4))
		return hleLogError(LOG_sceNet, SCE_NET_RESOLVER_ERROR_INVALID_PTR, "Invalid Ptr: %08x", id_address);
	if (IsValidRange(buffer, 4) && buffer_size < 1)
		return hleLogError(LOG_sceNet, SCE_NET_RESOLVER_ERROR_INVALID_BUFLEN, "Invalid Buffer Length: %i", buffer_size);
	/* Outrun calls this without init. Something else must have initialized it, unclear what. */
	/* TODO: Consider using SceUidManager instead of this 1-indexed id - not sure what the PSP does. Actually, probably not using SceUID. */
	for (i = 0; i < RESOLVERS && resolvers[i].id; i++)
		;
	if (i == RESOLVERS)
		return hleLogError(LOG_sceNet, SCE_NET_RESOLVER_ERROR_ID_MAX, "too many");
	resolvers[i].id      = next_id++;
	resolvers[i].running = false;
	WriteUnchecked_U32(resolvers[i].id, id_address);
	return hleLogDebug(LOG_sceNet, 0, "ID: %d", resolvers[i].id);
}

static int sceNetResolverStop(int id)
{
	resolver_t *resolver;

	if (!initialized)
		return hleLogError(LOG_sceNet, SCE_NET_RESOLVER_ERROR_STOPPED, "Resolver subsystem not running");
	resolver = find_resolver(id);
	if (!resolver)
		return hleLogError(LOG_sceNet, SCE_NET_RESOLVER_ERROR_BAD_ID, "Bad Resolver Id: %i", id);
	if (resolver->running)
		return hleLogError(LOG_sceNet, SCE_NET_RESOLVER_ERROR_ALREADY_STOPPED, "Resolver Already Stopped (Id: %i)", id);
	return hleLogDebug(LOG_sceNet, 0);
}

static int sceNetResolverDelete(int id)
{
	resolver_t *resolver;

	if (!initialized)
		return hleLogError(LOG_sceNet, SCE_NET_RESOLVER_ERROR_STOPPED, "Resolver subsystem not running");
	resolver = find_resolver(id);
	if (!resolver)
		return hleLogError(LOG_sceNet, SCE_NET_RESOLVER_ERROR_BAD_ID, "Bad Resolver Id: %i", id);
	resolver->id = 0;
	return hleLogDebug(LOG_sceNet, 0);
}

HLE_WRAP5(HLE_RET, sceNetResolverStartNtoA, N, S, N, N, N)
HLE_WRAP3(HLE_RET, sceNetResolverCreate, N, N, N)
HLE_WRAP1(HLE_RET, sceNetResolverDelete, N)
HLE_WRAP0(HLE_RET, sceNetResolverInit)
HLE_WRAP1(HLE_RET, sceNetResolverStop, N)
HLE_WRAP0(HLE_RET, sceNetResolverTerm)
HLE_WRAP6(HLE_RET, sceNetResolverStartAtoN, N, N, N, N, N, N)
HLE_WRAP5(HLE_RET, sceNetResolverStartNtoAAsync, N, S, N, N, N)
HLE_WRAP6(HLE_RET, sceNetResolverStartAtoNAsync, N, N, N, N, N, N)
HLE_WRAP2(HLE_RET, sceNetResolverWaitAsync, N, N)
HLE_WRAP2(HLE_RET, sceNetResolverPollAsync, N, N)

static const HLEFunction sceNetResolver[] =
{
	{ 0x224C5F44, Wrap_sceNetResolverStartNtoA, "sceNetResolverStartNtoA", 'i', "ixxii", 0, 0 },
	{ 0x244172AF, Wrap_sceNetResolverCreate, "sceNetResolverCreate", 'i', "xxi", 0, 0 },
	{ 0x94523E09, Wrap_sceNetResolverDelete, "sceNetResolverDelete", 'i', "i", 0, 0 },
	{ 0xF3370E61, Wrap_sceNetResolverInit, "sceNetResolverInit", 'i', "", 0, 0 },
	{ 0x808F6063, Wrap_sceNetResolverStop, "sceNetResolverStop", 'i', "i", 0, 0 },
	{ 0x6138194A, Wrap_sceNetResolverTerm, "sceNetResolverTerm", 'i', "", 0, 0 },
	{ 0x629E2FB7, Wrap_sceNetResolverStartAtoN, "sceNetResolverStartAtoN", 'i', "ixxiii", 0, 0 },
	{ 0x14C17EF9, Wrap_sceNetResolverStartNtoAAsync, "sceNetResolverStartNtoAAsync", 'i', "ixxii", 0, 0 },
	{ 0xAAC09184, Wrap_sceNetResolverStartAtoNAsync, "sceNetResolverStartAtoNAsync", 'i', "ixxiii", 0, 0 },
	{ 0x12748EB9, Wrap_sceNetResolverWaitAsync, "sceNetResolverWaitAsync", 'i', "ix", 0, 0 },
	{ 0x4EE99358, Wrap_sceNetResolverPollAsync, "sceNetResolverPollAsync", 'i', "ix", 0, 0 }
};

void Register_sceNetResolver(void)
{
	RegisterHLEModule("sceNetResolver", ARRAY_SIZE(sceNetResolver), sceNetResolver);
}
