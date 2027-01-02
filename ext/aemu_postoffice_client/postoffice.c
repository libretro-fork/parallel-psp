/* The client of the ad hoc relay (aemu_postoffice). See README.md, and LICENSE.txt for the GPL 3. */

#include <retro_posix_source.h>

#include "ppsspp_config.h"

#include <stddef.h>
#include <string.h>
#include <net/net_socket.h>
#include <retro_endianness.h>
#include <retro_miscellaneous.h>

#include "Common/CommonTypes.h"
#include "Common/HostClock.h"
#include "Common/LogC.h"
#include "Common/Net/SocketCompat.h"
#include "ext/aemu_postoffice_client/postoffice_client.h"

/* What goes over the wire, little endian. An address has 6 bytes and 2 of padding. */
enum
{
	HELLO_SIZE = 24,      /* Kind, address, port, the other's address, its port */
	DATAGRAM_HEADER = 14, /* Address, port, size */
	STREAM_HEADER = 4,    /* Size */
	GREETING_SIZE = 10,   /* Address, port */
	STREAM_BLOCK_MAX = 50 * 1024
};

enum
{
	HELLO_PDP = 0,
	HELLO_LISTEN = 1,
	HELLO_CONNECT = 2,
	HELLO_ACCEPT = 3
};

enum
{
	PER_KIND = 32,
	OUT_SIZE = HELLO_SIZE + DATAGRAM_HEADER + AEMU_POSTOFFICE_PDP_BLOCK_MAX,
	PDP_RING = DATAGRAM_HEADER + AEMU_POSTOFFICE_PDP_BLOCK_MAX,
	PTP_RING = STREAM_BLOCK_MAX,
	/* What a stream sends isn't cut into smaller ones than this. */
	STREAM_PIECE = 1024,
	SOCKET_BUFFER = 2626560,
	CONNECT_SECONDS = 5
};

typedef enum
{
	KIND_PDP,
	KIND_LISTENER,
	KIND_STREAM,
	KIND_COUNT
} kind_t;

typedef enum
{
	STATE_FREE,
	STATE_CONNECTING,
	STATE_GREETING,       /* A stream waits for the relay to tell that the other end is there. */
	STATE_OPEN,
	STATE_ENDED
} state_t;

typedef struct session
{
	kind_t kind;
	state_t state;
	int fd;
	bool was_open;
	bool has_data;        /* The game sent something. */
	bool closing;         /* The game is done with it, and not all of that is out yet. */
	bool hurry;           /* The greeting has to come as soon as the connection. */
	int64_t started;
	struct sockaddr_in address;
	struct addrinfo target;
	u8 mac[6];
	u16 port;
	/* A stream's greeting, or a listener's next request */
	u8 greeting[GREETING_SIZE];
	unsigned greeting_size;
	struct session *accepting; /* A listener's, until the game takes it */
	/* As it came, headers and all. Only what is before scanned has been looked at. */
	u8 *ring;
	unsigned ring_size;
	unsigned first;
	unsigned used;
	unsigned scanned;
	unsigned block;       /* The size of the one that scanned is in, and what is left of it */
	unsigned block_left;
	unsigned read_left;   /* Of the one that a stream is read from */
	unsigned there;       /* Bytes for the game: of whole datagrams, or of a stream */
	unsigned out_first;
	unsigned out_used;
	u8 out[OUT_SIZE];
} session_t;

static session_t sessions[KIND_COUNT][PER_KIND];
static u8 pdp_rings[PER_KIND][PDP_RING];
static u8 ptp_rings[PER_KIND][PTP_RING];

/* ---- the connection ---- */

static void end_session(session_t *s, const char *why)
{
	if (s->was_open)
		INFO_LOG(LOG_sceNet, "Relay: %s", why);
	else
		ERROR_LOG(LOG_sceNet, "Relay, before it was connected: %s", why);
	socket_close(s->fd);
	s->state    = STATE_ENDED;
	s->out_used = 0;
}

/* 0 if nothing is there. The session may have ended then. */
static unsigned receive(session_t *s, void *to, unsigned size)
{
	const int got = (int)recv(s->fd, (char *)to, size, 0);

	if (got > 0)
		return (unsigned)got;
	if (got == 0)
		end_session(s, "the other end has closed it");
	else if (!isagain(got) && socket_errno != EINTR)
		end_session(s, "receiving failed");
	return 0;
}

static void flush(session_t *s)
{
	if (s->state != STATE_GREETING && s->state != STATE_OPEN)
		return;
	while (s->out_used)
	{
		const int sent = (int)send(s->fd, (const char *)s->out + s->out_first, s->out_used, MSG_NOSIGNAL);

		if (sent <= 0)
		{
			if (sent < 0 && !isagain(sent) && socket_errno != EINTR)
				end_session(s, "sending failed");
			return;
		}
		s->out_first += sent;
		s->out_used  -= sent;
	}
}

/* NULL if there is no room. */
static u8 *out_room(session_t *s, unsigned size)
{
	u8 *to;

	if (s->out_used + size > OUT_SIZE)
		return NULL;
	if (s->out_first + s->out_used + size > OUT_SIZE)
	{
		memmove(s->out, s->out + s->out_first, s->out_used);
		s->out_first = 0;
	}
	to = s->out + s->out_first + s->out_used;
	s->out_used += size;
	return to;
}

static bool collect_greeting(session_t *s)
{
	if (s->greeting_size < GREETING_SIZE)
		s->greeting_size += receive(s, s->greeting + s->greeting_size, GREETING_SIZE - s->greeting_size);
	return s->greeting_size == GREETING_SIZE;
}

/* Goes on with what there is to do. */
static void advance(session_t *s)
{
	if (s->state == STATE_CONNECTING)
	{
		switch (socket_connect_step(s->fd, &s->target))
		{
			case SOCKET_CONNECT_READY:
				s->state    = s->kind == KIND_STREAM ? STATE_GREETING : STATE_OPEN;
				s->was_open = s->state == STATE_OPEN;
				break;
			case SOCKET_CONNECT_PENDING:
				break;
			default:
				end_session(s, "no connection");
				return;
		}
	}
	flush(s);
	if (s->state == STATE_GREETING && collect_greeting(s))
	{
		s->state    = STATE_OPEN;
		s->was_open = true;
	}
	if ((s->state == STATE_CONNECTING || (s->state == STATE_GREETING && s->hurry)) && HOST_CLOCK_SECONDS() - s->started > CONNECT_SECONDS)
		end_session(s, "no answer");
}

static void free_session(session_t *s)
{
	if (s->state != STATE_FREE && s->state != STATE_ENDED)
		socket_close(s->fd);
	s->state   = STATE_FREE;
	s->closing = false;
}

static void close_session(session_t *s)
{
	if (!s)
		return;
	if (s->accepting)
		free_session(s->accepting);
	s->accepting = NULL;
	flush(s);
	s->closing = s->out_used && s->has_data;
	if (!s->closing)
		free_session(s);
}

/* If all are taken, one goes that the game has closed. */
static session_t *free_place(kind_t kind)
{
	session_t *last = NULL;
	unsigned i;

	for (i = 0; i < PER_KIND; i++)
	{
		session_t *s = &sessions[kind][i];

		if (s->state == STATE_FREE)
			return s;
		if (s->closing)
			last = s;
	}
	if (last)
		free_session(last);
	return last;
}

static void put_address(u8 *to, const void *mac, int port)
{
	memcpy(to, mac, 6);
	to[6] = 0;
	to[7] = 0;
	retro_set_unaligned_16le(to + 8, (u16)port);
}

static void set_option(int fd, int level, int name, int value)
{
	setsockopt(fd, level, name, (const char *)&value, sizeof(value));
}

static session_t *open_session(kind_t kind, unsigned hello, const struct sockaddr_in *address, const void *mac, int port, const void *peer, int peer_port, int *error)
{
	static const u8 nobody[6] = { 0, 0, 0, 0, 0, 0 };
	session_t *s = free_place(kind);
	size_t place;
	u8 *out;

	*error = AEMU_POSTOFFICE_CLIENT_OUT_OF_MEMORY;
	if (!s)
	{
		ERROR_LOG(LOG_sceNet, "Relay: too many sockets");
		return NULL;
	}
	place = (size_t)(s - sessions[kind]);
	memset(s, 0, offsetof(session_t, out));
	s->kind      = kind;
	s->address   = *address;
	s->port      = (u16)port;
	s->started   = HOST_CLOCK_SECONDS();
	s->hurry     = hello == HELLO_ACCEPT;
	s->ring      = kind == KIND_PDP ? pdp_rings[place] : ptp_rings[place];
	s->ring_size = kind == KIND_PDP ? PDP_RING : PTP_RING;
	memcpy(s->mac, mac, 6);
	s->target.ai_family   = AF_INET;
	s->target.ai_socktype = SOCK_STREAM;
	s->target.ai_addr     = (struct sockaddr *)&s->address;
	s->target.ai_addrlen  = sizeof(s->address);

	out = out_room(s, HELLO_SIZE);
	retro_set_unaligned_32le(out, hello);
	put_address(out + 4, mac, port);
	put_address(out + 14, peer ? peer : nobody, peer_port);

	*error = AEMU_POSTOFFICE_CLIENT_SESSION_NETWORK;
	network_init();
	s->fd = (int)socket(AF_INET, SOCK_STREAM, 0);
	if (s->fd == (int)INVALID_SOCKET)
	{
		ERROR_LOG(LOG_sceNet, "Relay: no socket, %d", socket_errno);
		return NULL;
	}
	set_option(s->fd, IPPROTO_TCP, TCP_NODELAY, 1);
	set_option(s->fd, SOL_SOCKET, SO_SNDBUF, SOCKET_BUFFER);
	set_option(s->fd, SOL_SOCKET, SO_RCVBUF, SOCKET_BUFFER);
#if defined(SO_NOSIGPIPE) && !PPSSPP_PLATFORM(LINUX)
	set_option(s->fd, SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
	s->state = STATE_CONNECTING;
	if (socket_connect_begin(s->fd, &s->target) == SOCKET_CONNECT_ERROR)
	{
		ERROR_LOG(LOG_sceNet, "Relay: can't connect, %d", socket_errno);
		free_session(s);
		return NULL;
	}
	*error = AEMU_POSTOFFICE_CLIENT_OK;
	return s;
}

static session_t *open_v4(kind_t kind, unsigned hello, const struct aemu_post_office_sock_addr *relay, const void *mac, int port, const void *peer, int peer_port, int *error)
{
	struct sockaddr_in address;

	memset(&address, 0, sizeof(address));
	address.sin_family      = AF_INET;
	address.sin_addr.s_addr = relay->addr;
	address.sin_port        = relay->port;
	return open_session(kind, hello, &address, mac, port, peer, peer_port, error);
}

/* ---- what came ---- */

static void ring_peek(const session_t *s, unsigned at, void *to, unsigned size)
{
	const unsigned from = (s->first + at) % s->ring_size;
	const unsigned part = MIN(size, s->ring_size - from);

	memcpy(to, s->ring + from, part);
	memcpy((u8 *)to + part, s->ring, size - part);
}

static u32 ring_u32(const session_t *s, unsigned at)
{
	u8 v[4];

	ring_peek(s, at, v, 4);
	return retro_get_unaligned_32le(v);
}

static void ring_drop(session_t *s, unsigned size)
{
	s->first    = (s->first + size) % s->ring_size;
	s->used    -= size;
	s->scanned -= size;
}

/* Counts what is there. False if it makes no sense. */
static bool scan(session_t *s)
{
	const unsigned header = s->kind == KIND_PDP ? DATAGRAM_HEADER : STREAM_HEADER;
	const unsigned most   = s->kind == KIND_PDP ? AEMU_POSTOFFICE_PDP_BLOCK_MAX : STREAM_BLOCK_MAX;

	while (s->scanned < s->used)
	{
		const unsigned left = s->used - s->scanned;

		if (s->block_left)
		{
			const unsigned part = MIN(left, s->block_left);

			s->scanned    += part;
			s->block_left -= part;
			if (s->kind == KIND_STREAM)
				s->there += part;
			else if (!s->block_left)
				s->there += s->block;
			continue;
		}
		if (left < header)
			break;
		/* The size comes last. */
		s->block      = ring_u32(s, s->scanned + header - 4);
		s->block_left = s->block;
		s->scanned   += header;
		if (s->block > most)
			return false;
	}
	return true;
}

/* A header that isn't followed by anything for the game: it can't be told from there being nothing. */
static void drop_empty(session_t *s)
{
	if (s->kind == KIND_PDP)
	{
		while (s->scanned >= DATAGRAM_HEADER && !ring_u32(s, DATAGRAM_HEADER - 4))
			ring_drop(s, DATAGRAM_HEADER);
	}
	else
	{
		while (!s->read_left && s->scanned >= STREAM_HEADER)
		{
			s->read_left = ring_u32(s, 0);
			ring_drop(s, STREAM_HEADER);
		}
	}
}

/* Takes what the host has. */
static void fill(session_t *s)
{
	advance(s);
	while (s->state == STATE_OPEN)
	{
		const unsigned end  = (s->first + s->used) % s->ring_size;
		const unsigned room = MIN(s->ring_size - s->used, s->ring_size - end);
		const unsigned got  = room ? receive(s, s->ring + end, room) : 0;

		if (!got)
			break;
		s->used += got;
		if (!scan(s))
		{
			s->used  = 0;
			s->there = 0;
			end_session(s, "it sent something else than blocks");
			break;
		}
		drop_empty(s);
	}
}

/* Once all has been read */
static bool is_dead(const session_t *s)
{
	return s->state == STATE_ENDED && !s->there;
}

/* ---- all of them ---- */

void aemu_post_office_reset(void)
{
	unsigned kind, i;

	for (kind = 0; kind < KIND_COUNT; kind++)
	{
		for (i = 0; i < PER_KIND; i++)
			free_session(&sessions[kind][i]);
	}
}

void aemu_post_office_frame(void)
{
	unsigned kind, i;

	for (kind = 0; kind < KIND_COUNT; kind++)
	{
		for (i = 0; i < PER_KIND; i++)
		{
			session_t *s = &sessions[kind][i];

			if (s->state == STATE_FREE)
				continue;
			advance(s);
			if (s->closing && !s->out_used)
				free_session(s);
		}
	}
}

int aemu_post_office_state(void *session)
{
	session_t *s = (session_t *)session;

	if (!s->was_open)
		advance(s);
	if (s->was_open)
		return AEMU_POSTOFFICE_CLIENT_OK;
	return s->state == STATE_ENDED ? AEMU_POSTOFFICE_CLIENT_SESSION_NETWORK : AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK;
}

/* ---- datagrams ---- */

void *pdp_create_v4(const struct aemu_post_office_sock_addr *relay, const char *mac, int port, int *error)
{
	return open_v4(KIND_PDP, HELLO_PDP, relay, mac, port, NULL, 0, error);
}

void pdp_delete(void *pdp)
{
	close_session((session_t *)pdp);
}

int pdp_send(void *pdp, const char *mac, int port, const char *data, int size)
{
	session_t *s = (session_t *)pdp;
	u8 *out;

	if (size < 0 || size > AEMU_POSTOFFICE_PDP_BLOCK_MAX)
		return AEMU_POSTOFFICE_CLIENT_OUT_OF_MEMORY;
	advance(s);
	if (s->state == STATE_ENDED)
		return AEMU_POSTOFFICE_CLIENT_SESSION_DEAD;
	out = out_room(s, DATAGRAM_HEADER + size);
	if (!out)
		return AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK;
	put_address(out, mac, port);
	retro_set_unaligned_32le(out + 10, (u32)size);
	memcpy(out + DATAGRAM_HEADER, data, size);
	s->has_data = true;
	flush(s);
	return s->state == STATE_ENDED ? AEMU_POSTOFFICE_CLIENT_SESSION_DEAD : AEMU_POSTOFFICE_CLIENT_OK;
}

static unsigned next_datagram(const session_t *s)
{
	unsigned size;

	if (!s->there)
		return 0;
	size = ring_u32(s, DATAGRAM_HEADER - 4);
	return s->scanned >= DATAGRAM_HEADER + size ? size : 0;
}

int pdp_peek_next_size(void *pdp)
{
	session_t *s = (session_t *)pdp;

	fill(s);
	return is_dead(s) ? AEMU_POSTOFFICE_CLIENT_SESSION_DEAD : (int)next_datagram(s);
}

int pdp_buffered_data_size(void *pdp)
{
	session_t *s = (session_t *)pdp;

	fill(s);
	return is_dead(s) ? AEMU_POSTOFFICE_CLIENT_SESSION_DEAD : (int)s->there;
}

int pdp_recv(void *pdp, char *mac, int *port, char *data, int *size)
{
	session_t *s    = (session_t *)pdp;
	const int there = pdp_peek_next_size(pdp);
	u8 header[DATAGRAM_HEADER];

	if (there <= 0)
		return there ? there : AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK;
	ring_peek(s, 0, header, DATAGRAM_HEADER);
	memcpy(mac, header, 6);
	*port = retro_get_unaligned_16le(header + 8);
	if (there > *size)
	{
		*size = there;
		return AEMU_POSTOFFICE_CLIENT_SESSION_DATA_TRUNC;
	}
	ring_peek(s, DATAGRAM_HEADER, data, there);
	ring_drop(s, DATAGRAM_HEADER + there);
	s->there -= there;
	drop_empty(s);
	*size = there;
	return AEMU_POSTOFFICE_CLIENT_OK;
}

/* Something may be out of the buffer but the hello. */
static bool can_send(session_t *s)
{
	advance(s);
	return s->state != STATE_ENDED && s->out_used <= HELLO_SIZE;
}

bool pdp_can_send(void *pdp)
{
	return can_send((session_t *)pdp);
}

/* ---- streams ---- */

void *ptp_connect_v4(const struct aemu_post_office_sock_addr *relay, const char *mac, int port, const char *peer, int peer_port, int *error)
{
	return open_v4(KIND_STREAM, HELLO_CONNECT, relay, mac, port, peer, peer_port, error);
}

void ptp_close(void *ptp)
{
	close_session((session_t *)ptp);
}

int ptp_send(void *ptp, const char *data, int *size)
{
	session_t *s = (session_t *)ptp;
	int done = 0;

	advance(s);
	while (s->state != STATE_ENDED && done < *size)
	{
		const int left = *size - done;
		const int room = OUT_SIZE - STREAM_HEADER - (int)s->out_used;
		const int part = MIN(left, room);
		u8 *out;

		if (part < MIN(left, STREAM_PIECE))
			break;
		out = out_room(s, STREAM_HEADER + part);
		retro_set_unaligned_32le(out, (u32)part);
		memcpy(out + STREAM_HEADER, data + done, part);
		s->has_data = true;
		done += part;
		flush(s);
	}
	if (s->state == STATE_ENDED)
		return AEMU_POSTOFFICE_CLIENT_SESSION_DEAD;
	if (!done && *size > 0)
		return AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK;
	*size = done;
	return AEMU_POSTOFFICE_CLIENT_OK;
}

int ptp_peek_next_size(void *ptp)
{
	session_t *s = (session_t *)ptp;

	fill(s);
	return is_dead(s) ? AEMU_POSTOFFICE_CLIENT_SESSION_DEAD : (int)s->there;
}

int ptp_recv(void *ptp, char *data, int *size)
{
	session_t *s    = (session_t *)ptp;
	const int there = ptp_peek_next_size(ptp);
	int done = 0;

	if (there <= 0)
		return there ? there : AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK;
	while (s->there && done < *size)
	{
		const unsigned part = MIN(MIN(s->there, s->read_left), (unsigned)(*size - done));

		ring_peek(s, 0, data + done, part);
		ring_drop(s, part);
		s->read_left -= part;
		s->there     -= part;
		done         += part;
		drop_empty(s);
	}
	*size = done;
	return AEMU_POSTOFFICE_CLIENT_OK;
}

bool ptp_can_send(void *ptp)
{
	return can_send((session_t *)ptp);
}

/* ---- listeners ---- */

void *ptp_listen_v4(const struct aemu_post_office_sock_addr *relay, const char *mac, int port, int *error)
{
	return open_v4(KIND_LISTENER, HELLO_LISTEN, relay, mac, port, NULL, 0, error);
}

void ptp_listen_close(void *listener)
{
	close_session((session_t *)listener);
}

/* Each request is answered with a connection of its own. Whether that is there */
static bool accept_next(session_t *s)
{
	int error;

	advance(s);
	if (!s->accepting && s->state == STATE_OPEN && collect_greeting(s))
	{
		s->accepting = open_session(KIND_STREAM, HELLO_ACCEPT, &s->address, s->mac, s->port, s->greeting, retro_get_unaligned_16le(s->greeting + 8), &error);
		/* Without a place for it, the request stays. */
		if (s->accepting || error != AEMU_POSTOFFICE_CLIENT_OUT_OF_MEMORY)
			s->greeting_size = 0;
	}
	if (!s->accepting)
		return false;
	if (aemu_post_office_state(s->accepting) == AEMU_POSTOFFICE_CLIENT_SESSION_NETWORK)
	{
		free_session(s->accepting);
		s->accepting = NULL;
		return false;
	}
	return s->accepting->was_open;
}

int ptp_listen_has_request(void *listener)
{
	session_t *s = (session_t *)listener;

	if (accept_next(s))
		return 1;
	return s->state == STATE_ENDED && !s->accepting ? AEMU_POSTOFFICE_CLIENT_SESSION_DEAD : 0;
}

void *ptp_accept(void *listener, char *mac, int *port, int *state)
{
	session_t *s      = (session_t *)listener;
	const int there   = ptp_listen_has_request(listener);
	session_t *stream = s->accepting;

	if (there <= 0)
	{
		*state = there ? there : AEMU_POSTOFFICE_CLIENT_SESSION_WOULD_BLOCK;
		return NULL;
	}
	s->accepting = NULL;
	memcpy(mac, stream->greeting, 6);
	*port  = retro_get_unaligned_16le(stream->greeting + 8);
	*state = AEMU_POSTOFFICE_CLIENT_OK;
	return stream;
}
