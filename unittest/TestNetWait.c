/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
/* Waiting for sockets and for being woken (Common/Net/NetWait.h), and requests to a server of this test's own. */

#include <retro_posix_source.h>

#include <stdlib.h>

#include "Common/Net/SocketCompat.h"

#include <rthreads/rthreads.h>

#include "Common/CommonFuncs.h"
#include "Common/HostClock.h"
#include "Common/Net/NetWait.h"
#include "Common/Net/Resolve.h"
#include "Common/Net/WebRequest.h"
#include "unittest/UnitTest.h"

#define NO_SOCKET ((uintptr_t)-1)
#define MOST_PIECES 5
#define MOST_ANSWERS 9
#define MOST_REQUEST 400000

static bool slow_since(uint64_t start, int seconds) { return HOST_CLOCK_USEC() - start >= (uint64_t)seconds * 1000000; }

/* A socket on this machine, on a port that the system picks */
static uintptr_t open_socket(int type, struct sockaddr_in *addr)
{
	const uintptr_t s = (uintptr_t)socket(AF_INET, type, 0);
	socklen_t size = sizeof(*addr);

	memset(addr, 0, sizeof(*addr));
	addr->sin_family = AF_INET;
	addr->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	bind(s, (struct sockaddr *)addr, sizeof(*addr));
	getsockname(s, (struct sockaddr *)addr, &size);
	return s;
}

static uintptr_t open_listener(int *port)
{
	struct sockaddr_in addr;
	const uintptr_t s = open_socket(SOCK_STREAM, &addr);

	listen(s, 8);
	*port = ntohs(addr.sin_port);
	return s;
}

/* Answers one request with each of them, a piece at a time. */
typedef const char *answer_t[MOST_PIECES];

typedef struct server
{
	uintptr_t listener;
	int port;
	const answer_t *answers;
	int count;
	sthread_t *thread;
	char *requests[MOST_ANSWERS];  /* what was asked */
	size_t sizes[MOST_ANSWERS];
} server_t;

static void read_request(server_t *server, int index, uintptr_t s)
{
	char *request = server->requests[index] = (char *)test_alloc(MOST_REQUEST + 1);
	size_t size = 0, want = MOST_REQUEST;
	bool head = true;

	while (size < want)
	{
		const int got = (int)recv(s, request + size, MIN(want - size, 65536), 0);

		if (got <= 0)
			break;
		size += got;
		if (head)
		{
			const char *end = strstr(request, "\r\n\r\n"), *length = strstr(request, "Content-Length: ");

			if (!end)
				continue;
			head = false;
			want = (size_t)(end + 4 - request) + (length ? strtoul(length + 16, NULL, 10) : 0);
			if (want > MOST_REQUEST)
				break;
		}
	}
	server->sizes[index] = size;
}

static void serve(void *arg)
{
	server_t *server = (server_t *)arg;
	int i, piece;

	for (i = 0; i < server->count; i++)
	{
		const uintptr_t s = (uintptr_t)accept(server->listener, NULL, NULL);
		int on = 1;

		read_request(server, i, s);
		setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof(on));
		for (piece = 0; piece < MOST_PIECES && server->answers[i][piece]; piece++)
		{
			/* A piece of its own for the client: it has read the one before. */
			struct sockaddr_in addr;
			uintptr_t quiet = open_socket(SOCK_DGRAM, &addr);

			net_wait(&quiet, NULL, 1, false, 5, NULL, NULL);
			closesocket(quiet);
			send(s, server->answers[i][piece], (int)strlen(server->answers[i][piece]), MSG_NOSIGNAL);
		}
		closesocket(s);
	}
}

static bool start_server(server_t *server, const answer_t *answers, int count)
{
	memset(server, 0, sizeof(*server));
	server->listener = open_listener(&server->port);
	server->answers = answers;
	server->count = count;
	server->thread = sthread_create(serve, server);
	return server->thread != NULL;
}

static void stop_server(server_t *server)
{
	sthread_join(server->thread);
	closesocket(server->listener);
}

static void free_requests(server_t *server)
{
	int i;

	for (i = 0; i < server->count; i++)
		free(server->requests[i]);
}

static int perform(int port, http_response_t *response, const char *method, const char *body, size_t body_size, const cancel_token_t *cancel)
{
	http_request_t request;
	char url[64];

	sprintf(url, "http://game.example:%d/a?b", port);
	memset(&request, 0, sizeof(request));
	request.method = method;
	/* The name is for the server, the address for the connection. */
	request.url = url;
	request.address = "127.0.0.1";
	request.user_agent = "test";
	request.body = body;
	request.body_size = body_size;
	request.connect_ms = 1000;
	request.data_ms = 5000;
	request.cancel = cancel;
	return http_perform(&request, response);
}

static int get(int port, http_response_t *response) { return perform(port, response, "GET", "", 0, NULL); }

static bool has_body(const http_response_t *r, const char *want)
{
	return r->body_size == strlen(want) && !memcmp(r->body, want, r->body_size);
}

static bool test_answers(void)
{
	static const answer_t answers[] =
	{
		/* The header in three pieces, the middle of its end between two of them, and more than was promised. */
		{ "HTTP/1.1 200 OK\r\nContent-Le", "ngth: 5\r\nX-A:  b \r\n\r", "\nhel", "loXX" },
		/* An interim answer, then chunks cut anywhere, with an extension and a trailer. */
		{ "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5;x=", "y\r\nhel", "lo\r", "\n1\r\n!\r\n0\r\nT: 1\r\n\r\n" },
		/* No length: until the connection ends. */
		{ "HTTP/1.0 404 Not Found\r\n\r\nno", "pe" },
		/* It ends too soon. */
		{ "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc" },
		{ "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nFFFFFFFF\r\nabc" },
		/* The length is of what GET would get. */
		{ "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n" },
		{ "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n" },
		{ "nonsense\r\n\r\n" },
		{ NULL }
	};
	static const char head[] = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nX-A:  b \r\n\r\n";
	static char body[300000];
	http_response_t r;
	const char *value;
	server_t server;

	EXPECT_TRUE(start_server(&server, answers, ARRAY_SIZE(answers)));
	EXPECT_EQ_INT(get(server.port, &r), HTTP_OK);
	EXPECT_EQ_INT(r.code, 200);
	EXPECT_TRUE(has_body(&r, "hello"));
	EXPECT_TRUE(r.head_size == sizeof(head) - 1 && !memcmp(r.head, head, r.head_size));
	value = http_header(&r, "x-a");
	EXPECT_TRUE(value && value[0] == 'b');
	EXPECT_TRUE(!http_header(&r, "X"));
	http_response_free(&r);

	EXPECT_EQ_INT(get(server.port, &r), HTTP_OK);
	EXPECT_EQ_INT(r.code, 200);
	EXPECT_TRUE(has_body(&r, "hello!"));
	http_response_free(&r);

	EXPECT_EQ_INT(get(server.port, &r), HTTP_OK);
	EXPECT_EQ_INT(r.code, 404);
	EXPECT_TRUE(has_body(&r, "nope"));
	http_response_free(&r);

	EXPECT_EQ_INT(get(server.port, &r), HTTP_NO_RESPONSE);
	EXPECT_EQ_INT(get(server.port, &r), HTTP_NO_RESPONSE);

	EXPECT_EQ_INT(perform(server.port, &r, "HEAD", "", 0, NULL), HTTP_OK);
	EXPECT_TRUE(r.body_size == 0);
	http_response_free(&r);

	memset(body, 'x', sizeof(body));
	EXPECT_EQ_INT(perform(server.port, &r, "POST", body, sizeof(body), NULL), HTTP_OK);
	http_response_free(&r);

	EXPECT_EQ_INT(get(server.port, &r), HTTP_NO_RESPONSE);
	EXPECT_EQ_INT(get(server.port, &r), HTTP_NO_RESPONSE);
	stop_server(&server);
	EXPECT_TRUE(strstr(server.requests[0], "GET /a?b HTTP/1.1\r\nHost: game.example:") == server.requests[0]);
	EXPECT_TRUE(strstr(server.requests[0], "\r\nUser-Agent: test\r\n"));
	EXPECT_TRUE(strstr(server.requests[0], "\r\nAccept: */*\r\nConnection: close\r\n"));
	EXPECT_TRUE(server.sizes[6] > sizeof(body) && !memcmp(server.requests[6] + server.sizes[6] - sizeof(body), body, sizeof(body)));
	free_requests(&server);
	return true;
}

/* A download follows redirects, and one that is cut off is none. */
static bool test_download(void)
{
	static const answer_t answers[] =
	{
		{ "HTTP/1.1 302 Found\r\nLocation: next\r\nContent-Length: 0\r\n\r\n" },
		{ "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}" },
		{ "HTTP/1.1 200 OK\r\nContent-Length: 20\r\n\r\n{}" }
	};
	server_t server;
	char url[64];
	int i;

	EXPECT_TRUE(start_server(&server, answers, ARRAY_SIZE(answers)));
	sprintf(url, "http://127.0.0.1:%d/dir/file", server.port);
	for (i = 0; i < 2; i++)
	{
		download_t *d = download_start(url, "text/*", "test");
		const uint64_t start = HOST_CLOCK_USEC();
		const char *data;
		size_t size = 0;

		while (!download_done(d) && !slow_since(start, 10))
			;
		data = download_data(d, &size);
		if (i == 0)
			EXPECT_TRUE(data && size == 2 && !memcmp(data, "{}", 2));
		else
			EXPECT_TRUE(!data);
		download_free(d);
	}
	stop_server(&server);
	EXPECT_TRUE(strstr(server.requests[1], "GET /dir/next HTTP/1.1") == server.requests[1]);
	free_requests(&server);
	return true;
}

static void cancel_it(void *arg) { cancel_token_cancel((cancel_token_t *)arg); }
static void wake_it(void *arg) { wake_socket_wake((wake_socket_t *)arg); }

/* A cancel ends a request the server never answers. */
static bool test_cancelled_request(void)
{
	cancel_token_t cancel;
	http_response_t r;
	sthread_t *canceller;
	int port;
	const uintptr_t l = open_listener(&port);

	cancel_token_init(&cancel);
	canceller = sthread_create(cancel_it, &cancel);
	EXPECT_EQ_INT(perform(port, &r, "GET", "", 0, &cancel), HTTP_CANCELLED);
	sthread_join(canceller);
	cancel_token_free(&cancel);
	closesocket(l);
	return true;
}

static bool test_urls(void)
{
	char text[320];
	http_url_t url;

	EXPECT_TRUE(http_url_parse(&url, "http://a.b:8080/c?d=http://e") && !strcmp(url.host, "a.b") && url.port == 8080 && !strcmp(url.resource, "/c?d=http://e"));
	EXPECT_TRUE(http_url_parse(&url, "https://a.b") && url.port == 443 && !strcmp(url.resource, ""));
	EXPECT_FALSE(http_url_parse(&url, "a.b/c"));
	memset(text, 'a', sizeof(text));
	memcpy(text, "http://", 7);
	text[307] = 0;
	EXPECT_FALSE(http_url_parse(&url, text));
	return true;
}

/* A wake ends a wait that has no socket and no timeout, whether it comes first or second. */
static bool test_wake(void)
{
	wake_socket_t wake;
	sthread_t *waker;

	EXPECT_TRUE(wake_socket_open(&wake));
	waker = sthread_create(wake_it, &wake);
	EXPECT_EQ_INT(net_wait(NULL, NULL, 0, false, NET_WAIT_FOREVER, &wake, NULL), NET_WAIT_CANCELLED);
	sthread_join(waker);
	wake_socket_drain(&wake);
	/* Drained, so nothing is pending: a zero timeout times out. */
	EXPECT_EQ_INT(net_wait(NULL, NULL, 0, false, 0, &wake, NULL), NET_WAIT_TIMEOUT);
	wake_socket_close(&wake);
	EXPECT_EQ_INT(net_wait(NULL, NULL, 0, false, 0, &wake, NULL), NET_WAIT_FAILED);
	EXPECT_EQ_INT(net_wait(NULL, NULL, 0, false, 0, NULL, NULL), NET_WAIT_FAILED);
	return true;
}

/* Data ends a wait; a quiet socket times out. More sockets than fit on the stack, and holes between them. */
static bool test_data(void)
{
	struct sockaddr_in addr_a, addr_b;
	uintptr_t a = open_socket(SOCK_DGRAM, &addr_a), b = open_socket(SOCK_DGRAM, &addr_b);
	uintptr_t socks[100];
	u8 ready[100];
	int i;

	for (i = 0; i < 100; i++)
		socks[i] = NO_SOCKET;
	memset(ready, 7, sizeof(ready));
	socks[50] = b;
	socks[90] = a;
	EXPECT_EQ_INT(net_wait(&a, NULL, 1, false, 50, NULL, NULL), NET_WAIT_TIMEOUT);
	sendto(b, "x", 1, 0, (struct sockaddr *)&addr_a, sizeof(addr_a));
	EXPECT_EQ_INT(net_wait(&a, NULL, 1, false, 5000, NULL, NULL), NET_WAIT_READY);
	EXPECT_EQ_INT(net_wait(socks, ready, 100, false, 5000, NULL, NULL), NET_WAIT_READY);
	for (i = 0; i < 100; i++)
		EXPECT_EQ_INT(ready[i], i == 90);
	closesocket(a);
	closesocket(b);
	return true;
}

/* A cancelled token ends every wait on it, before or during, and stays cancelled. */
static bool test_cancel(void)
{
	struct sockaddr_in addr;
	uintptr_t a = open_socket(SOCK_DGRAM, &addr);
	cancel_token_t cancel;
	sthread_t *canceller;

	cancel_token_init(&cancel);
	canceller = sthread_create(cancel_it, &cancel);
	EXPECT_EQ_INT(net_wait(&a, NULL, 1, false, NET_WAIT_FOREVER, NULL, &cancel), NET_WAIT_CANCELLED);
	sthread_join(canceller);
	EXPECT_EQ_INT(net_wait(&a, NULL, 1, false, NET_WAIT_FOREVER, NULL, &cancel), NET_WAIT_CANCELLED);
	cancel_token_free(&cancel);
	closesocket(a);
	return true;
}

static bool test_connect(void)
{
	struct addrinfo *addresses;
	int port;
	const uintptr_t l = open_listener(&port);

	/* A connect is answered: a listening port connects, and a port nothing listens on is
	 * refused, which is not a connection though it makes the socket writable. */
	EXPECT_TRUE(net_host_port_exists("127.0.0.1", port, 5000));
	closesocket(l);
	EXPECT_FALSE(net_host_port_exists("127.0.0.1", port, 5000));

	/* A cancel ends a connect that would otherwise wait out its timeout (nothing answers here). */
	addresses = net_resolve("10.255.255.1", "9", AF_INET, NULL);
	if (addresses)
	{
		const uint64_t start = HOST_CLOCK_USEC();
		cancel_token_t cancel;
		sthread_t *canceller;

		cancel_token_init(&cancel);
		canceller = sthread_create(cancel_it, &cancel);
		EXPECT_TRUE(net_connect(addresses, 30000, &cancel) == -1);
		sthread_join(canceller);
		EXPECT_FALSE(slow_since(start, 5));
		cancel_token_free(&cancel);
		net_resolve_free(addresses);
	}
	return true;
}

static bool test_ipv4(void)
{
	static const char *const bad[] = { "", "1.2.3", "1.2.3.4.", "1.2.3.256", "1..3.4", "a.b.c.d", "1.2.3.4x", "00001.2.3.4" };
	u32 ip = 0;
	int i;

	EXPECT_TRUE(net_is_ipv4("1.2.3.255", &ip) && ip == htonl(0x010203FF));
	for (i = 0; i < (int)ARRAY_SIZE(bad); i++)
		EXPECT_FALSE(net_is_ipv4(bad[i], &ip));
	return true;
}

bool TestNetWait(void)
{
#ifdef _WIN32
	network_init();
#endif
	return test_wake() && test_data() && test_cancel() && test_connect() && test_ipv4() &&
		test_answers() && test_download() && test_cancelled_request() && test_urls();
}
