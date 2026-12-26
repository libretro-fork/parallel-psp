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

/* This is pretty much a stub implementation. Doesn't actually do anything, just tries to return values
 * to keep games happy anyway. */

#include <string.h>

#include <retro_miscellaneous.h>
#include <string/stdstring.h>

#include "Common/LogC.h"
#include "Common/System/OSD.h"
#include "Core/ConfigC.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/sceNp.h"
#include "Core/HLE/sceRtc.h"
#include "Core/MemMapC.h"

/* TODO: These are used to generate an auth ticket */
#define PARENTAL_CONTROL       1
#define USER_AGE               24
#define CHAT_RESTRICTION       0  /* default/initial value on Patapon 3 is 1 (restricted boolean?) */
#define AVATAR_URL             "http://DummyAvatarUrl"

/* Tickets data are in big-endian based on captured packets */
#define TICKET_SIZE            248
#define TICKET_VERSION_2_1     0x21010000
#define TICKET_PARAMS          12

#define PARAM_TYPE_NULL         0
#define PARAM_TYPE_INT          1
#define PARAM_TYPE_LONG         2
#define PARAM_TYPE_STRING       4 /* PSP returns maximum 255 bytes */
#define PARAM_TYPE_DATE         7
#define PARAM_TYPE_STRING_ASCII 8 /* PSP returns maximum 255 bytes, can contains control code */

/* 30 XX 00 YY, where XX = section type, YY = section size according to https://www.psdevwiki.com/ps3/X-I-5-Ticket */
#define SECTION_TYPE_BODY       0x3000
#define SECTION_TYPE_FOOTER     0x3002

#define STATUS_PARENTAL_CONTROL 0x200

#define AUTH_HANDLERS          32
#define AUTH_EVENTS            32

typedef struct
{
	u32 entry;                 /* 0 if there is none */
	u32 argument;
} handler_t;

/* sceNpAuthCreateStartRequest's, in the order that they have */
enum
{
	REQUEST_SIZE,
	REQUEST_VERSION,           /* Highest ticket version supported by this game/device? so PSN server can return supported ticket */
	REQUEST_SERVICE_ID,        /* null-terminated string */
	REQUEST_COOKIE,
	REQUEST_COOKIE_SIZE,
	REQUEST_ENTITLEMENT_ID,    /* null-terminated string */
	REQUEST_CONSUMED_COUNT,
	REQUEST_CALLBACK,
	REQUEST_ARGUMENT,
	REQUEST_WORDS
};

typedef struct
{
	u32 data[3];               /* id, result, argument */
} event_t;

int npSigninState = NP_SIGNIN_STATUS_NONE;

static char online_id[17] = "DummyOnlineId";
static char service_id[25]; /* UNO game uses EP2006-NPEH00020_00 */
static u32 memory_stat[3];  /* size, most used, free */

/* The place is the ID, less 1. */
static handler_t handlers[AUTH_HANDLERS];
static event_t events[AUTH_EVENTS];
static int event_count;

void __NpInit(void)
{
	npSigninState = NP_SIGNIN_STATUS_NONE;
	memset(memory_stat, 0, sizeof(memory_stat));
	memset(handlers, 0, sizeof(handlers));
	event_count = 0;
}

static int unimplemented(void)
{
	return hleLogError(LOG_sceNet, 0, "UNIMPL");
}

/* --- sceNp --- */

/* PSN's rules, just to be safe from ini modifications: 3 to 16 of A-Za-z0-9_- */
static bool name_is_good(const char *name)
{
	const size_t length = strlen(name);

	return length >= 3 && length <= 16
			&& strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == length;
}

static int sceNpInit(void)
{
	const char *name = config_infra_username();

	memset(online_id, 0, sizeof(online_id));
	if (name_is_good(name))
		memcpy(online_id, name, strlen(name));
	/* NOTE: Checking validity and returning -1 here doesn't seem to work. Instead, we will fail to generate a ticket. */
	return unimplemented();
}

static int sceNpTerm(void)
{
	npSigninState = NP_SIGNIN_STATUS_NONE;
	return unimplemented();
}

static int sceNpGetContentRatingFlag(u32 parental_addr, u32 age_addr)
{
	if (!IsValidRange(parental_addr, 4) || !IsValidRange(age_addr, 4))
		return hleLogError(LOG_sceNet, SCE_NP_ERROR_INVALID_ARGUMENT, "invalid arg");
	WriteUnchecked_U32(PARENTAL_CONTROL, parental_addr);
	WriteUnchecked_U32(USER_AGE, age_addr);
	return hleLogWarning(LOG_sceNet, 0, "UNTESTED");
}

static int sceNpGetChatRestrictionFlag(u32 addr)
{
	if (!IsValidRange(addr, 4))
		return hleLogError(LOG_sceNet, SCE_NP_ERROR_INVALID_ARGUMENT, "invalid arg");
	WriteUnchecked_U32(CHAT_RESTRICTION, addr);
	return hleLogWarning(LOG_sceNet, 0, "Chat restriction: %d", CHAT_RESTRICTION);
}

/* The name and zeros */
static int put_online_id(u32 addr, u32 size)
{
	if (!IsValidRange(addr, size))
		return hleLogError(LOG_sceNet, SCE_NP_ERROR_INVALID_ARGUMENT, "invalid arg");
	MemsetGuest(addr, 0, size);
	MemcpyToGuestUnchecked(addr, online_id, 16);
	return hleLogWarning(LOG_sceNet, 0, "Online ID: %s", online_id);
}

/* 16 characters, their end, and 3 more */
static int sceNpGetOnlineId(u32 addr)
{
	return put_online_id(addr, 20);
}

/* That, 8 bytes of options and 8 reserved ones */
static int sceNpGetNpId(u32 addr)
{
	return put_online_id(addr, 36);
}

/* That, the avatar's URL and 52 reserved bytes */
static int sceNpGetUserProfile(u32 addr)
{
	const int result = put_online_id(addr, 36 + 128 + 52);

	if (result == 0)
		MemcpyToGuestUnchecked(addr + 36, AVATAR_URL, sizeof(AVATAR_URL));
	return result;
}

static int sceNpGetAccountRegion(u32 country_addr, u32 region_addr)
{
	/* dummy data taken from https://www.psdevwiki.com/ps3/X-I-5-Ticket. Mainly affects what EULA is downloaded.
	 * not sure what "c9" meant, since it was close to country code data, might be region-related data? */
	if (!IsValidRange(country_addr, 4) || !IsValidRange(region_addr, 4))
		return hleLogError(LOG_sceNet, SCE_NP_ERROR_INVALID_ARGUMENT, "invalid arg");
	MemcpyToGuestUnchecked(country_addr, "us\0", 4);
	MemcpyToGuestUnchecked(region_addr, "c9\0", 4);
	return hleLogWarning(LOG_sceNet, 0, "UNTESTED");
}

static int sceNpGetMyLanguages(u32 addr)
{
	/* Languages the user is assumed to know. No known games make use of this. */
	static const u32 languages[4] = { 1033, 2057, 1036, 0 };

	if (!IsValidRange(addr, sizeof(languages)))
		return hleLogError(LOG_sceNet, SCE_NP_ERROR_INVALID_ARGUMENT, "invalid arg");
	MemcpyToGuestUnchecked(addr, languages, sizeof(languages));
	return hleLogWarning(LOG_sceNet, 0, "UNTESTED");
}

/* --- sceNpAuth --- */

bool NpAuthProcessEvents(void)
{
	event_t e;
	int id;

	if (event_count == 0)
		return false;
	e = events[0];
	memmove(events, events + 1, --event_count * sizeof(events[0]));
	id = (int)e.data[0] - 1;
	if (id >= 0 && id < AUTH_HANDLERS && handlers[id].entry != 0)
	{
		DEBUG_LOG(LOG_sceNet, "NpAuth handler %d: result %d, argument %08x", id, e.data[1], e.data[2]);
		/* TODO: Update result with the actual ticket length (or error code?) */
		hleEnqueueCall(handlers[id].entry, 3, e.data, MIPS_ACTION_NONE, NULL);
	}
	return true;
}

static int sceNpAuthTerm(void)
{
	return hleLogWarning(LOG_sceNet, 0, "UNIMPL");
}

static int sceNpAuthInit(u32 pool_size, u32 stack_size, u32 priority)
{
	(void)stack_size;
	(void)priority;
	memory_stat[0] = pool_size - 0x20;
	memory_stat[1] = 0x4050; /* Dummy maximum foot print */
	memory_stat[2] = memory_stat[0];
	event_count    = 0;
	return hleLogWarning(LOG_sceNet, 0);
}

static int sceNpAuthGetMemoryStat(u32 addr)
{
	if (!IsValidRange(addr, sizeof(memory_stat)))
		return hleLogError(LOG_sceNet, SCE_NP_AUTH_ERROR_INVALID_ARGUMENT, "invalid arg");
	MemcpyToGuestUnchecked(addr, memory_stat, sizeof(memory_stat));
	return hleLogWarning(LOG_sceNet, 0, "UNIMPL");
}

/* The handler's place. Its own if it is there already. */
static int add_handler(u32 entry, u32 argument)
{
	int place = -1;
	int i;

	for (i = AUTH_HANDLERS - 1; i >= 0; i--)
	{
		if (handlers[i].entry == 0)
			place = i;
		else if (handlers[i].entry == entry)
			return i;
	}
	if (place >= 0 && IsValidAddress(entry))
	{
		handlers[place].entry    = entry;
		handlers[place].argument = argument;
	}
	return place;
}

/* "Authenticating matching server usage license" on Patapon 3. Could be waiting for a state change for eternity?
 * probably need to trigger a callback handler?
 * TODO: Login to "https://auth.np.ac.playstation.net/nav/auth" based on https://www.psdevwiki.com/ps3/Online_Connections
 * return value >= 0 and <0 seems to be stored at a different location by the game (valid result vs error code?) */
static int sceNpAuthCreateStartRequest(u32 addr)
{
	u32 request[REQUEST_WORDS];
	const char *text;
	u32 size;
	int id = 0;

	if (!IsValid4AlignedRange(addr, 4) || !IsValidRange(addr, ReadUnchecked_U32(addr)))
		return hleLogError(LOG_sceNet, SCE_NP_AUTH_ERROR_INVALID_ARGUMENT, "invalid arg");
	size = ReadUnchecked_U32(addr);
	memset(request, 0, sizeof(request));
	MemcpyFromGuestUnchecked(request, addr, MIN(size, (u32)sizeof(request)));

	memset(service_id, 0, sizeof(service_id));
	text = GetCharPointer(request[REQUEST_SERVICE_ID]);
	if (text && IsValidNullTerminatedString(request[REQUEST_SERVICE_ID]))
		memcpy(service_id, text, MIN(strlen(text), sizeof(service_id) - 1));
	INFO_LOG(LOG_sceNet, "sceNpAuthCreateStartRequest - Max Version: %u.%u, Service ID: %s, Consumed Count: %d",
			request[REQUEST_VERSION] & 0xffff, request[REQUEST_VERSION] >> 16, service_id, request[REQUEST_CONSUMED_COUNT]);

	if (size >= 32 && request[REQUEST_CALLBACK] != 0)
	{
		event_t *e = &events[event_count];

		/* Patapon 3 will only Abort & Destroy AuthRequest if the ID is larger than 0. Is 0 a valid request id? */
		id = add_handler(request[REQUEST_CALLBACK], request[REQUEST_ARGUMENT]) + 1;
		if (id == 0 || event_count == AUTH_EVENTS)
			return hleLogError(LOG_sceNet, SCE_NP_AUTH_ERROR_UNKNOWN, "too many requests");
		/* 1st Arg usually either an ID returned from Create/AddHandler function or an Event ID if the game is expecting
		 * a sequence of events.
		 * 2nd Arg seems to be used if not a negative number and exits the handler if it's negative (error code?)
		 * default ticket length? should be updated using the ticket length returned from login
		 * 3rd Arg seems to be a data (ie. 92 bytes of data?) pointer and tested for null within callback handler
		 * (optional callback args?) */
		e->data[0] = id;
		e->data[1] = TICKET_SIZE;
		e->data[2] = request[REQUEST_ARGUMENT];
		event_count++;
	}
	return hleLogWarning(LOG_sceNet, id);
}

static u8 *put_u16(u8 *out, u32 value)
{
	out[0] = (u8)(value >> 8);
	out[1] = (u8)value;
	return out + 2;
}

static u8 *put_u32(u8 *out, u32 value)
{
	return put_u16(put_u16(out, value >> 16), value);
}

/* data has size bytes, or is text that ends before that, and zeros follow. */
static u8 *put_param(u8 *out, int type, const char *data, u32 size, bool text)
{
	out = put_u16(put_u16(out, type), size);
	memcpy(out, data, text ? MIN((u32)strlen(data), size) : size);
	return out + size;
}

static u8 *put_param_u32(u8 *out, u32 value)
{
	return put_u32(put_u16(put_u16(out, PARAM_TYPE_INT), 4), value);
}

static u8 *put_param_u64(u8 *out, int type, u32 high, u32 low)
{
	return put_u32(put_u32(put_u16(put_u16(out, type), 8), high), low);
}

/* Used within callback of sceNpAuthCreateStartRequest (arg1 = callback's args[0], arg2 = output structPtr?, arg3 =
 * callback's args[1])
 * Dummy Login ticket returned as Login response. Dummy ticket contents were taken from
 * https://www.psdevwiki.com/ps3/X-I-5-Ticket, JPCSP is using the same length. */
static int sceNpAuthGetTicket(u32 id, u32 addr, u32 length)
{
	/* 20 random letters, token key or SceNpSignature? */
	static const char key[]    = "\x4c\x47\x56\x3b\x81\x39\x4a\x22\xd8\x6b\xc1\x57\x71\x6e\xfd\xb8\xab\x63\xcc\x51";
	static const char footer[] = "\x3a\x4b\x42\x66\x92\xda\x6b\x7c\xb7\x4c\xe8\xd9\x4f\x2b\x77\x15\x91\xb8\xa4\xa9";
	u8 ticket[TICKET_SIZE];
	u8 *const body = ticket + 12;
	u8 *out        = body;
	PSPTimeval tv;
	u64 now, expires;

	(void)id;
	if (!IsValidRange(addr, sizeof(ticket)))
		return hleLogError(LOG_sceNet, SCE_NP_AUTH_ERROR_INVALID_ARGUMENT, "invalid arg");
	/* We have validated, and this will be empty if the ID is bad. */
	if (!online_id[0])
	{
		osd_message_translated("To play in Infrastructure Mode, you must enter a username", "");
		return hleLogError(LOG_sceNet, SCE_NP_AUTH_ERROR_UNKNOWN, "Missing npOnlineId");
	}
	MemsetGuest(addr, 0, length);
	memset(ticket, 0, sizeof(ticket));
	__RtcTimeOfDay(&tv);
	now     = (u64)1000 * tv.tv_sec + tv.tv_usec / 1000; /* in milliseconds, since 1900? */
	expires = now + 10 * 60 * 1000;

	out = put_param(out, PARAM_TYPE_STRING_ASCII, key, 20, false);
	out = put_param_u32(out, 0x0100); /* a flags? */
	out = put_param_u64(out, PARAM_TYPE_DATE, (u32)(now >> 32), (u32)now);
	out = put_param_u64(out, PARAM_TYPE_DATE, (u32)(expires >> 32), (u32)expires);
	/* seems to be consistent, 8-bytes password hash may be? or related to entitlement? or console id? */
	out = put_param_u64(out, PARAM_TYPE_LONG, 0x592e71c5, 0x46e86859);
	out = put_param(out, PARAM_TYPE_STRING, online_id, 32, true);
	out = put_param(out, PARAM_TYPE_STRING_ASCII, "us", 4, true); /* SceNpCountryCode ? ie. "fr" + 00 02 */
	out = put_param(out, PARAM_TYPE_STRING, "c9", 4, true); /* 2-char code? related to country/lang code? ie. "c9" + 00 00 */
	out = put_param(out, PARAM_TYPE_STRING_ASCII, service_id, 24, true);
	out = put_param_u32(out, STATUS_PARENTAL_CONTROL | (USER_AGE << 24));
	out = put_param(out, PARAM_TYPE_NULL, "", 0, false);
	out = put_param(out, PARAM_TYPE_NULL, "", 0, false);
	put_u32(ticket, TICKET_VERSION_2_1);
	put_u32(ticket + 4, TICKET_SIZE - 8); /* size excluding the header */
	put_u16(put_u16(ticket + 8, SECTION_TYPE_BODY), (u32)(out - body));
	/* footer section? ie. 32-bytes on version 2.1 containing 4-chars ASCII + 20-chars ASCII */
	out = put_u16(put_u16(out, SECTION_TYPE_FOOTER), 32);
	out = put_param(out, PARAM_TYPE_STRING_ASCII, "\x34\xcd\x3c\xa9", 4, false);
	put_param(out, PARAM_TYPE_STRING_ASCII, footer, 20, false);
	/* includes Language list? */
	MemcpyToGuestUnchecked(addr, ticket, sizeof(ticket));
	return hleLogWarning(LOG_sceNet, TICKET_SIZE);
}

/* Used within callback of sceNpAuthCreateStartRequest (arg1 = structPtr?, arg2 = callback's args[1], arg3 = DLCcode? ie.
 * "EP9000-UCES01421_00-DLL001", arg4 = Patapon 3 always set to 0?)
 * Patapon 3 will loop (for each DLC?) through an array of 4+4 bytes, ID addr (pchar) + result (int). Each loop calls this
 * function using the same ticket addr but use different ID addr (arg3) and store the return value in result field
 * (default/initial = -1)
 * Do we return the entitlement through function result? or update the ticket content? or replace the arg3 data with
 * SceNpEntitlement struct?
 * dummy value 1 assuming it's a boolean/flag, since we don't know how to return the entitlement result yet */
static int sceNpAuthGetEntitlementById(u32 ticket_addr, u32 ticket_length, const char *entitlement, u32 unknown)
{
	(void)ticket_addr;
	(void)ticket_length;
	(void)unknown;
	return hleLogWarning(LOG_sceNet, 1, "Entitlement ID: %s", entitlement ? entitlement : "N/A");
}

/* TODO: Disconnect HTTPS connection */
static int sceNpAuthAbortRequest(u32 id)
{
	int kept = 0;
	int i;

	for (i = 0; i < event_count; i++)
		if (events[i].data[0] != id)
			events[kept++] = events[i];
	event_count = kept;
	return hleLogWarning(LOG_sceNet, 0);
}

/* Patapon 3 is checking for error code 0x80550402 */
static int sceNpAuthDestroyRequest(u32 id)
{
	if (id - 1 >= AUTH_HANDLERS || handlers[id - 1].entry == 0)
		return hleLogError(LOG_sceNet, 0, "Invalid request ID %d", id);
	handlers[id - 1].entry = 0;
	return hleLogWarning(LOG_sceNet, 0, "Deleted handler %d", id - 1);
}

static u32 read_u16(u32 addr)
{
	const u8 *data = GetPointerUnchecked(addr);

	return (data[0] << 8) | data[1];
}

static int sceNpAuthGetTicketParam(u32 ticket_addr, int ticket_length, int param, u32 out)
{
	const u32 most = 256;
	u32 in, used, i;

	MemsetGuest(out, 0, most); /* JPCSP: This clear is always done, even when an error is returned */
	if (param < 0 || param >= TICKET_PARAMS || !IsValidRange(ticket_addr, 12))
		return hleLogError(LOG_sceNet, SCE_NP_MANAGER_ERROR_INVALID_ARGUMENT);
	in   = ticket_addr + 12 + read_u16(ticket_addr + 10);
	used = 0;
	for (i = 0; i < (u32)param && IsValidRange(in, 4); i++)
	{
		const u32 size = 4 + read_u16(in + 2);

		MemcpyGuest(out + used, in, size);
		used += size;
		in   += size;
		if (used >= most || in - ticket_addr >= (u32)ticket_length)
			break;
	}
	return hleLogWarning(LOG_sceNet, 0);
}

/* --- sceNpService --- */

/* FIXME: On Patapon 3 the Arg is pointing to a String, but based on RPCS3 the Arg is an Id integer ?
 * Patapon 3 will only Destroy if returned Id > 0. Is 0 a valid id? Probably not. */
static int sceNpLookupCreateTransactionCtx(const char *title)
{
	return hleLogWarning(LOG_sceNet, 1, "UNIMPL - title ID: %s", title ? title : "N/A"); /* returning dummy transaction id */
}

/* On Resistance Retribution the address points to a struct of:
 *	32-bit pointer (ie. 08efc6c4)? or a timestamp combined with the next 32-bit value?
 *	32-bit pointer (ie. 08f9d101)? but unaligned (the lowest byte seems to be intentionally set to 1)? so probably not a
 *	pointer, may be a timestamp combined with previous 32-bit value?
 *	32-bit pointer? Seems to be pointing to dummy ticket data generated by sceNpAuthGetTicket
 *	32-bit value (248) dummy ticket length from NpAuth Ticket?
 *	There could be more data in the struct? (at least 48-bytes?) */
static int sceNpRosterCreateRequest(void)
{
	return hleLogError(LOG_sceNet, 1, "UNIMPL"); /* returning dummy roster id */
}

HLE_WRAP0(HLE_RET, unimplemented)
HLE_WRAP0(HLE_RET, sceNpInit)
HLE_WRAP0(HLE_RET, sceNpTerm)
HLE_WRAP2(HLE_RET, sceNpGetContentRatingFlag, N, N)
HLE_WRAP1(HLE_RET, sceNpGetChatRestrictionFlag, N)
HLE_WRAP1(HLE_RET, sceNpGetOnlineId, N)
HLE_WRAP1(HLE_RET, sceNpGetNpId, N)
HLE_WRAP1(HLE_RET, sceNpGetUserProfile, N)
HLE_WRAP2(HLE_RET, sceNpGetAccountRegion, N, N)
HLE_WRAP1(HLE_RET, sceNpGetMyLanguages, N)
HLE_WRAP0(HLE_RET, sceNpAuthTerm)
HLE_WRAP3(HLE_RET, sceNpAuthInit, N, N, N)
HLE_WRAP1(HLE_RET, sceNpAuthGetMemoryStat, N)
HLE_WRAP1(HLE_RET, sceNpAuthCreateStartRequest, N)
HLE_WRAP3(HLE_RET, sceNpAuthGetTicket, N, N, N)
HLE_WRAP4(HLE_RET, sceNpAuthGetEntitlementById, N, N, S, N)
HLE_WRAP1(HLE_RET, sceNpAuthAbortRequest, N)
HLE_WRAP1(HLE_RET, sceNpAuthDestroyRequest, N)
HLE_WRAP4(HLE_RET, sceNpAuthGetTicketParam, N, N, N, N)
HLE_WRAP1(HLE_RET, sceNpLookupCreateTransactionCtx, S)
HLE_WRAP0(HLE_RET, sceNpRosterCreateRequest)

static const HLEFunction sceNp[] = {
	{ 0X857B47D3, Wrap_sceNpInit,                   "sceNpInit",                   'i', ""   },
	{ 0X37E1E274, Wrap_sceNpTerm,                   "sceNpTerm",                   'i', ""   },
	{ 0XBB069A87, Wrap_sceNpGetContentRatingFlag,   "sceNpGetContentRatingFlag",   'i', "xx" },
	{ 0X1D60AE4B, Wrap_sceNpGetChatRestrictionFlag, "sceNpGetChatRestrictionFlag", 'i', "x"  },
	{ 0x4B5C71C8, Wrap_sceNpGetOnlineId,            "sceNpGetOnlineId",            'i', "x"  },
	{ 0x633B5F71, Wrap_sceNpGetNpId,                "sceNpGetNpId",                'i', "x"  },
	{ 0x7E0864DF, Wrap_sceNpGetUserProfile,         "sceNpGetUserProfile",         'i', "x"  },
	{ 0xA0BE3C4B, Wrap_sceNpGetAccountRegion,       "sceNpGetAccountRegion",       'i', "xx" },
	{ 0xCDCC21D3, Wrap_sceNpGetMyLanguages,         "sceNpGetMyLanguages",         'i', "x"  }
};

static const HLEFunction sceNpAuth[] = {
	{ 0X4EC1F667, Wrap_sceNpAuthTerm,               "sceNpAuthTerm",                 'i', ""     },
	{ 0XA1DE86F8, Wrap_sceNpAuthInit,               "sceNpAuthInit",                 'i', "xxx"  },
	{ 0XF4531ADC, Wrap_sceNpAuthGetMemoryStat,      "sceNpAuthGetMemoryStat",        'i', "x"    },
	{ 0XCD86A656, Wrap_sceNpAuthCreateStartRequest, "sceNpAuthCreateStartRequest",   'i', "x"    },
	{ 0X3F1C1F70, Wrap_sceNpAuthGetTicket,          "sceNpAuthGetTicket",            'i', "xxx"  },
	{ 0X6900F084, Wrap_sceNpAuthGetEntitlementById, "sceNpAuthGetEntitlementById",   'i', "xxxx" },
	{ 0XD99455DD, Wrap_sceNpAuthAbortRequest,       "sceNpAuthAbortRequest",         'i', "i"    },
	{ 0X72BB0467, Wrap_sceNpAuthDestroyRequest,     "sceNpAuthDestroyRequest",       'i', "i"    },
	{ 0x5A3CB57A, Wrap_sceNpAuthGetTicketParam,     "sceNpAuthGetTicketParam",       'i', "xiix" },
	{ 0x75FB0AE3, NULL,                             "sceNpAuthGetEntitlementIdList", 'i', ""     }
};

/* sceNpLookupTitleSmallStorage: Patapon 3 always set Arg5 to 0. Addr args have something to do with GameUpdate? */
static const HLEFunction sceNpService[] = {
	{ 0X00ACFAC3, Wrap_unimplemented,                   "sceNpServiceTerm",                   'i', ""        },
	{ 0X0F8F5821, Wrap_unimplemented,                   "sceNpServiceInit",                   'i', "xxx"     },
	{ 0X5494274B, Wrap_sceNpLookupCreateTransactionCtx, "sceNpLookupCreateTransactionCtx",    'i', "x"       },
	{ 0XA670D3A3, Wrap_unimplemented,                   "sceNpLookupDestroyTransactionCtx",   'i', "i"       },
	{ 0XC76F55ED, Wrap_unimplemented,                   "sceNpLookupTitleSmallStorage",       'i', "ixxxx"   },
	{ 0XBE22EEA3, Wrap_sceNpRosterCreateRequest,        "sceNpRosterCreateRequest",           'i', "x"       },
	{ 0X4E851B10, Wrap_unimplemented,                   "sceNpRosterGetFriendListEntry",      'i', "ixxxxxx" },
	{ 0X5F5E32AF, Wrap_unimplemented,                   "sceNpRosterAbort",                   'i', "i"       },
	{ 0X66C64821, Wrap_unimplemented,                   "sceNpRosterDeleteRequest",           'i', "i"       },
	{ 0X506C318D, NULL,                                 "sceNpRosterGetBlockListEntry",       'i', ""        },
	{ 0X58251346, NULL,                                 "sceNpRosterGetFriendListEntryCount", 'i', ""        },
	{ 0X788F2B5E, NULL,                                 "sceNpRosterAddFriendListEntry",      'i', ""        },
	{ 0XA01443AA, NULL,                                 "sceNpRosterGetBlockListEntryCount",  'i', ""        },
	{ 0X250488F9, NULL,                                 "sceNpServiceGetMemoryStat",          'i', ""        },
	{ 0X4B4E4E71, NULL,                                 "sceNpLookupAbortTransaction ",       'i', ""        }
};

static const HLEFunction sceNpCommerce2[] = {
	{ 0X005B5F20, NULL, "sceNpCommerce2GetProductInfoStart",               '?', "" },
	{ 0X0E9956E3, NULL, "sceNpCommerce2Init",                              '?', "" },
	{ 0X1888A9FE, NULL, "sceNpCommerce2DestroyReq",                        '?', "" },
	{ 0X1C952DCB, NULL, "sceNpCommerce2GetGameProductInfo",                '?', "" },
	{ 0X2B25F6E9, NULL, "sceNpCommerce2CreateSessionStart",                '?', "" },
	{ 0X3371D5F1, NULL, "sceNpCommerce2GetProductInfoCreateReq",           '?', "" },
	{ 0X4ECD4503, NULL, "sceNpCommerce2CreateSessionCreateReq",            '?', "" },
	{ 0X590A3229, NULL, "sceNpCommerce2GetSessionInfo",                    '?', "" },
	{ 0X6F1FE37F, NULL, "sceNpCommerce2CreateCtx",                         '?', "" },
	{ 0XA5A34EA4, NULL, "sceNpCommerce2Term",                              '?', "" },
	{ 0XAA4A1E3D, NULL, "sceNpCommerce2GetProductInfoGetResult",           '?', "" },
	{ 0XBC61FFC8, NULL, "sceNpCommerce2CreateSessionGetResult",            '?', "" },
	{ 0XC7F32242, NULL, "sceNpCommerce2AbortReq",                          '?', "" },
	{ 0XF2278B90, NULL, "sceNpCommerce2GetGameSkuInfoFromGameProductInfo", '?', "" },
	{ 0XF297AB9C, NULL, "sceNpCommerce2DestroyCtx",                        '?', "" },
	{ 0XFC30C19E, NULL, "sceNpCommerce2InitGetProductInfoResult",          '?', "" }
};

void Register_sceNp(void)
{
	RegisterHLEModule("sceNp", ARRAY_SIZE(sceNp), sceNp);
}

void Register_sceNpAuth(void)
{
	RegisterHLEModule("sceNpAuth", ARRAY_SIZE(sceNpAuth), sceNpAuth);
}

void Register_sceNpService(void)
{
	RegisterHLEModule("sceNpService", ARRAY_SIZE(sceNpService), sceNpService);
}

void Register_sceNpCommerce2(void)
{
	RegisterHLEModule("sceNpCommerce2", ARRAY_SIZE(sceNpCommerce2), sceNpCommerce2);
}
