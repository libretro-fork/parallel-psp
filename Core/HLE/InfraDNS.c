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

#include "Common/Net/SocketCompat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/msvc.h>
#include <compat/strl.h>
#include <formats/rjson.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <string/stdstring.h>

#include "Common/File/VFS/AssetC.h"
#include "Common/LogC.h"
#include "Common/Net/Resolve.h"
#include "Common/Net/WebRequest.h"
#include "Core/ConfigC.h"
#include "Core/HLE/InfraDNS.h"
#include "Core/HLE/sceNet.h"
#include "Core/HLE/sceNetApctl.h"
#include "Core/HLE/sceNetResolver.h"

#define INFRA_DNS_URL  "http://metadata.ppsspp.org/infra-dns.json"
#define INFRA_DNS_FILE "infra-dns.json"

/* What is known of a game there, the most certain last */
enum
{
	GAME_NOT_FOUND,
	GAME_UNKNOWN,              /* we're gonna try this, but less confidently */
	GAME_NOT_WORKING,
	GAME_WORKING
};

/* An address in place of a lookup */
typedef struct
{
	char name[128];
	char address[64];
} fixed_t;

typedef struct
{
	int state;                 /* GAME_* */
	bool has_grouping;
	bool grouping;
	char name[64];
	char dns[128];
	char dyn_dns[128];         /* the server's name, if its address isn't always the same */
	fixed_t *fixed;
	int fixed_count;
	int fixed_size;
} entry_t;

/* On a thread of its own: the host's lookups only block. */
typedef struct
{
	sthread_t *thread;
	retro_atomic_int_t done;
	bool found;
	u32 address;               /* in network order */
	char name[128];
} lookup_t;

static entry_t infra;
static download_t *download;
static lookup_t lookup;

const char *infra_dns_server(void)
{
	return infra.dns;
}

bool infra_dns_grouping(void)
{
	return infra.grouping;
}

/* --- the file --- */

static void clear_entry(entry_t *entry)
{
	fixed_t *fixed  = entry->fixed;
	const int size  = entry->fixed_size;

	memset(entry, 0, sizeof(*entry));
	entry->fixed      = fixed;
	entry->fixed_size = size;
}

/* What is in it goes by. */
static void skip_value(rjson_t *json, enum rjson_type type)
{
	const unsigned depth = rjson_get_context_depth(json);

	if (type != RJSON_OBJECT && type != RJSON_ARRAY)
		return;
	do
		type = rjson_next(json);
	while (type != RJSON_ERROR && type != RJSON_DONE && rjson_get_context_depth(json) >= depth);
}

static void read_text(rjson_t *json, char *out, size_t size)
{
	const enum rjson_type type = rjson_next(json);

	if (type == RJSON_STRING)
		strlcpy(out, rjson_get_string(json, NULL), size);
	else
		skip_value(json, type);
}

static void read_ids(rjson_t *json, entry_t *entry, const char *game, int state)
{
	enum rjson_type type = rjson_next(json);

	if (type != RJSON_ARRAY)
	{
		skip_value(json, type);
		return;
	}
	while ((type = rjson_next(json)) != RJSON_ARRAY_END && type != RJSON_ERROR)
	{
		if (type != RJSON_STRING)
			skip_value(json, type);
		else if (state > entry->state && string_is_equal(rjson_get_string(json, NULL), game))
			entry->state = state;
	}
}

static void read_domains(rjson_t *json, entry_t *entry)
{
	enum rjson_type type = rjson_next(json);

	if (type != RJSON_OBJECT)
	{
		skip_value(json, type);
		return;
	}
	while (rjson_next(json) == RJSON_STRING)
	{
		fixed_t *fixed;

		if (entry->fixed_count == entry->fixed_size)
		{
			const int size = entry->fixed_size + 8;

			fixed = (fixed_t *)realloc(entry->fixed, size * sizeof(*fixed));
			if (!fixed)
			{
				rjson_set_error(json, "no memory");
				return;
			}
			entry->fixed      = fixed;
			entry->fixed_size = size;
		}
		fixed             = &entry->fixed[entry->fixed_count];
		fixed->address[0] = '\0';
		strlcpy(fixed->name, rjson_get_string(json, NULL), sizeof(fixed->name));
		read_text(json, fixed->address, sizeof(fixed->address));
		if (fixed->address[0])
			entry->fixed_count++;
	}
}

/* The default or a game, the object of which has just begun */
static void read_entry(rjson_t *json, entry_t *entry, const char *game)
{
	clear_entry(entry);
	while (rjson_next(json) == RJSON_STRING)
	{
		const char *key = rjson_get_string(json, NULL);

		if (string_is_equal(key, "dns"))
			read_text(json, entry->dns, sizeof(entry->dns));
		else if (string_is_equal(key, "connect_adhoc_for_grouping"))
		{
			const enum rjson_type type = rjson_next(json);

			skip_value(json, type);
			entry->has_grouping = type == RJSON_TRUE || type == RJSON_FALSE;
			entry->grouping     = type == RJSON_TRUE;
		}
		else if (string_is_equal(key, "name"))
			read_text(json, entry->name, sizeof(entry->name));
		else if (string_is_equal(key, "dyn_dns"))
			read_text(json, entry->dyn_dns, sizeof(entry->dyn_dns));
		else if (string_is_equal(key, "domains"))
			read_domains(json, entry);
		else if (string_is_equal(key, "known_working_ids"))
			read_ids(json, entry, game, GAME_WORKING);
		else if (string_is_equal(key, "not_working_ids"))
			read_ids(json, entry, game, GAME_NOT_WORKING);
		else if (string_is_equal(key, "other_ids"))
			read_ids(json, entry, game, GAME_UNKNOWN);
		else
			skip_value(json, rjson_next(json));
	}
}

/* The first game that has the ID ends up in infra. */
static void read_games(rjson_t *json, const char *game)
{
	enum rjson_type type;
	entry_t entry;

	memset(&entry, 0, sizeof(entry));
	while ((type = rjson_next(json)) != RJSON_ARRAY_END && type != RJSON_ERROR)
	{
		if (type != RJSON_OBJECT || infra.state != GAME_NOT_FOUND)
		{
			skip_value(json, type);
			continue;
		}
		read_entry(json, &entry, game);
		if (entry.state != GAME_NOT_FOUND)
		{
			const entry_t old = infra;

			infra = entry;
			entry = old;
		}
	}
	free(entry.fixed);
}

bool infra_dns_load(const char *json, size_t size, const char *game)
{
	static const char *const states[] = { "not in the list", "unknown", "not working", "working" };
	bool has_default = false;
	bool has_games   = false;
	bool ok          = false;
	rjson_t *reader  = rjson_open_buffer(json, size);
	entry_t common;

	memset(&common, 0, sizeof(common));
	clear_entry(&infra);
	if (reader && rjson_next(reader) == RJSON_OBJECT)
	{
		while (rjson_next(reader) == RJSON_STRING)
		{
			const char *key             = rjson_get_string(reader, NULL);
			const bool is_default       = string_is_equal(key, "default");
			const bool is_games         = string_is_equal(key, "games");
			const enum rjson_type type  = rjson_next(reader);

			if (is_default && type == RJSON_OBJECT)
			{
				read_entry(reader, &common, game);
				has_default = true;
			}
			else if (is_games && type == RJSON_ARRAY)
			{
				read_games(reader, game);
				has_games = true;
			}
			else
				skip_value(reader, type);
		}
		/* At the end of the object */
		ok = rjson_get_context_depth(reader) == 0 && !*rjson_get_error(reader);
	}
	if (!ok)
		ERROR_LOG(LOG_sceNet, "Error parsing the infra DNS JSON: %s", reader ? rjson_get_error(reader) : "no memory");
	else if (!has_default || !has_games)
	{
		ERROR_LOG(LOG_sceNet, "Infra DNS JSON has no default or no games");
		ok = false;
	}
	if (reader)
		rjson_free(reader);
	if (!ok)
		clear_entry(&infra);
	else
	{
		if (!infra.dns[0])
			strlcpy(infra.dns, common.dns, sizeof(infra.dns));
		if (!infra.has_grouping)
			infra.grouping = common.grouping;
		NOTICE_LOG(LOG_sceNet, "Infra DNS for %s: %s (%s), server %s%s%s, %d fixed addresses%s", game,
				infra.name[0] ? infra.name : "this game", states[infra.state], infra.dns,
				infra.dyn_dns[0] ? " or " : "", infra.dyn_dns, infra.fixed_count, infra.grouping ? ", grouping" : "");
	}
	free(common.fixed);
	return ok;
}

/* --- getting it --- */

static void lookup_run(void *data)
{
	lookup_t *l = (lookup_t *)data;
	struct addrinfo *addresses = net_resolve(l->name, NULL, AF_INET, NULL);
	const struct addrinfo *at;

	for (at = addresses; at && !l->found; at = at->ai_next)
	{
		if (at->ai_family != AF_INET)
			continue;
		memcpy(&l->address, &((const struct sockaddr_in *)at->ai_addr)->sin_addr, 4);
		l->found = true;
	}
	net_resolve_free(addresses);
	retro_atomic_store_release_int(&l->done, 1);
}

static void lookup_end(void)
{
	if (lookup.thread)
		sthread_join(lookup.thread);
	lookup.thread = NULL;
}

/* The server's name is there to replace its address, and the fixed ones with it. */
static void start_lookup(void)
{
	if (!infra.dyn_dns[0])
		return;
	INFO_LOG(LOG_sceNet, "DynDNS requested, trying to resolve '%s'...", infra.dyn_dns);
	memset(&lookup, 0, sizeof(lookup));
	retro_atomic_int_init(&lookup.done, 0);
	strlcpy(lookup.name, infra.dyn_dns, sizeof(lookup.name));
	lookup.thread = sthread_create(lookup_run, &lookup);
}

static void use_lookup(void)
{
	const u8 *ip = (const u8 *)&lookup.address;
	char text[16];

	lookup_end();
	/* The network can have ended since. */
	if (!string_is_equal(lookup.name, infra.dyn_dns))
		return;
	if (!lookup.found)
	{
		ERROR_LOG(LOG_sceNet, "Error resolving, falling back to '%s'", infra.dns);
		return;
	}
	snprintf(text, sizeof(text), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
	INFO_LOG(LOG_sceNet, "Resolved '%s' to '%s', in place of %s", lookup.name, text, infra.dns);
	if (string_is_equal(infra.dns, text))
		return;
	strlcpy(infra.dns, text, sizeof(infra.dns));
	infra.fixed_count = 0;
}

static void load_asset(const char *game)
{
	size_t size;
	u8 *text = asset_read(INFRA_DNS_FILE, &size);

	if (text)
		infra_dns_load((const char *)text, size, game);
	else
		WARN_LOG(LOG_sceNet, "No " INFRA_DNS_FILE ": autoconfig will not work.");
	asset_free(text);
}

static void drop_download(void)
{
	download_free(download);
	download = NULL;
}

void infra_dns_start(void)
{
	char agent[64];

	/* One lookup is as good as the next, and it can't be stopped. */
	if (!config_infra_auto_dns() || !config_infra_download() || lookup.thread)
		return;
	drop_download();
	snprintf(agent, sizeof(agent), "PPSSPP/%s", config_version());
	download = download_start(INFRA_DNS_URL, "application/json, text/*; q=0.9, */*; q=0.8", agent);
}

bool infra_dns_ready(void)
{
	char game[32];

	if (!config_infra_auto_dns())
	{
		drop_download();
		return true;
	}
	if (!lookup.thread)
	{
		if (download && !download_done(download))
			return false;
		psp_disc_id(game, sizeof(game));
		if (download)
		{
			size_t size      = 0;
			const char *text = download_data(download, &size);

			if (!text || !size || !infra_dns_load(text, size, game))
				load_asset(game);
			drop_download();
		}
		else
			load_asset(game);
		start_lookup();
	}
	if (lookup.thread)
	{
		if (!retro_atomic_load_acquire_int(&lookup.done))
			return false;
		use_lookup();
	}
	/* The connection usually gets its IP (and copies the DNS server) before the json has arrived,
	 * so a game asking for the DNS server afterwards would otherwise get the empty one. */
	if (netApctlState == PSP_NET_APCTL_STATE_GOT_IP)
	{
		INFO_LOG(LOG_sceNet, "Updating the connection's DNS server to %s", infra.dns);
		strlcpy(netApctlInfo.primaryDns, infra.dns, sizeof(netApctlInfo.primaryDns));
	}
	return true;
}

void infra_dns_reset(void)
{
	clear_entry(&infra);
}

void infra_dns_shutdown(void)
{
	drop_download();
	lookup_end();
	free(infra.fixed);
	memset(&infra, 0, sizeof(infra));
}

/* --- using it --- */

void infra_dns_rules(const char *host, char *name, size_t name_size, char *server, size_t server_size)
{
	/* Resolve any aliases. First check the ini file, then check the hardcoded DNS config. */
	const char *alias = config_host_alias(host);
	const char *found = alias ? alias : host;
	int i;

	if (alias)
		INFO_LOG(LOG_sceNet, "Alias %s for hostname %s", alias, host);
	if (config_infra_auto_dns())
	{
		for (i = infra.fixed_count - 1; i >= 0; i--)
		{
			if (!string_is_equal(infra.fixed[i].name, found))
				continue;
			INFO_LOG(LOG_sceNet, "Fixed address %s for '%s'", infra.fixed[i].address, found);
			found = infra.fixed[i].address;
			break;
		}
	}
	strlcpy(name, found, name_size);
	/* This one is to do the lookup, if it is no address yet. */
	strlcpy(server, config_infra_auto_dns() && infra.dns[0] ? infra.dns : config_infra_dns_server(), server_size);
}
