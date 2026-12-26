// Sockets: a wake or a cancel ends a wait at once, data ends one, and a timeout still does. And HTTP, against
// a server that sends its answers in awkward pieces.

#include "Common/Net/SocketCompat.h"

#include <string>
#include <vector>

#include "Common/HostClock.h"
#include "Common/Net/WebRequest.h"
#include "Common/Net/NetWait.h"
#include "Common/Net/Resolve.h"

#include "UnitTest.h"
#include "Common/Thread/Thread.h"

static uintptr_t LoopbackUDP(sockaddr_in *addr) {
	uintptr_t s = (uintptr_t)socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	memset(addr, 0, sizeof(*addr));
	addr->sin_family = AF_INET;
	addr->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	socklen_t len = sizeof(*addr);
	bind(s, (sockaddr *)addr, sizeof(*addr));
	getsockname(s, (sockaddr *)addr, &len);
	return s;
}

static uintptr_t Listen(int *port) {
	sockaddr_in addr{};
	socklen_t len = sizeof(addr);
	uintptr_t l = (uintptr_t)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	bind(l, (sockaddr *)&addr, sizeof(addr));
	listen(l, 8);
	getsockname(l, (sockaddr *)&addr, &len);
	*port = ntohs(addr.sin_port);
	return l;
}

// Answers one request per entry, a piece at a time. Keeps what was asked.
struct Server {
	explicit Server(std::vector<std::vector<std::string>> answers) {
		listener = Listen(&port);
		thread = Thread([this, answers] {
			for (const auto &pieces : answers) {
				uintptr_t s = (uintptr_t)accept(listener, nullptr, nullptr);
				std::string request;
				char buf[1024];
				int got;
				while (request.find("\r\n\r\n") == std::string::npos && (got = (int)recv(s, buf, sizeof(buf), 0)) > 0)
					request.append(buf, got);
				const size_t length = request.find("Content-Length: ");
				if (length != std::string::npos) {
					const size_t want = request.find("\r\n\r\n") + 4 + atoi(request.c_str() + length + 16);
					while (request.size() < want && (got = (int)recv(s, buf, sizeof(buf), 0)) > 0)
						request.append(buf, got);
				}
				requests.push_back(request);
				int on = 1;
				setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof(on));
				for (const std::string &piece : pieces) {
					// A piece of its own for the client: it has read the one before.
					uintptr_t quiet = (uintptr_t)-1;
					sockaddr_in addr;
					quiet = LoopbackUDP(&addr);
					net_wait(&quiet, nullptr, 1, false, 5, nullptr, nullptr);
					closesocket(quiet);
					send(s, piece.data(), (int)piece.size(), MSG_NOSIGNAL);
				}
				closesocket(s);
			}
		});
	}
	~Server() {
		if (thread.joinable())
			thread.join();
		closesocket(listener);
	}
	uintptr_t listener;
	int port = 0;
	std::vector<std::string> requests;
	Thread thread;
};

static int Get(int port, http_response_t *response, const char *method = "GET", const std::string &body = "", const cancel_token_t *cancel = nullptr) {
	char length[48];
	snprintf(length, sizeof(length), "Content-Length: %d\r\n", (int)body.size());
	http_request_t request{};
	request.method = method;
	// The name is for the server, the address for the connection.
	request.host = "game.example";
	request.address = "127.0.0.1";
	request.port = port;
	request.resource = "/a?b";
	request.user_agent = "test";
	request.headers = body.empty() ? nullptr : length;
	request.body = body.data();
	request.body_size = body.size();
	request.connect_tries = 1;
	request.connect_ms = 5000;
	request.data_ms = 5000;
	request.cancel = cancel;
	return http_perform(&request, response);
}

static std::string Body(const http_response_t &r) {
	return std::string((const char *)r.body, r.body_size);
}

static bool TestHttpAnswers() {
	http_response_t r;
	// "hello hello hello hello\n"
	static const char packed[] = "\037\213\010\000\000\000\000\000\002\377\313\110\315\311\311\127\310\100\047\271\000\000\210\131\013\030\000\000\000";

	{
		Server server({
			// The header in three pieces, the middle of its end between two of them, and more than was promised.
			{ "HTTP/1.1 200 OK\r\nContent-Le", "ngth: 5\r\nX-A:  b \r\n\r", "\nhel", "loXX" },
			// An interim answer, then chunks cut anywhere, with an extension and a trailer.
			{ "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5;x=", "y\r\nhel", "lo\r", "\n1\r\n!\r\n0\r\nT: 1\r\n\r\n" },
			// No length: until the connection ends.
			{ "HTTP/1.0 404 Not Found\r\n\r\nno", "pe" },
			// It ends too soon.
			{ "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc" },
			{ "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nFFFFFFFF\r\nabc" },
			// The length is of what GET would get.
			{ "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n" },
			{ "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n" },
			{ "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\n\r\n", std::string(packed, sizeof(packed) - 1) },
			{ "nonsense\r\n\r\n" },
			{},
		});
		size_t size = 0;
		EXPECT_EQ_INT(Get(server.port, &r), HTTP_OK);
		EXPECT_EQ_INT(r.code, 200);
		EXPECT_TRUE(r.complete && Body(r) == "hello");
		EXPECT_TRUE(std::string(r.head, r.head_size) == "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nX-A:  b \r\n\r\n");
		const char *value = http_header(&r, "x-a", &size);
		EXPECT_TRUE(value && std::string(value, size) == "b");
		EXPECT_TRUE(http_header(&r, "X", &size) == nullptr);
		http_response_free(&r);

		EXPECT_EQ_INT(Get(server.port, &r), HTTP_OK);
		EXPECT_EQ_INT(r.code, 200);
		EXPECT_TRUE(r.complete && Body(r) == "hello!");
		http_response_free(&r);

		EXPECT_EQ_INT(Get(server.port, &r), HTTP_OK);
		EXPECT_EQ_INT(r.code, 404);
		EXPECT_TRUE(r.complete && Body(r) == "nope");
		http_response_free(&r);

		EXPECT_EQ_INT(Get(server.port, &r), HTTP_OK);
		EXPECT_TRUE(!r.complete && Body(r) == "abc");
		http_response_free(&r);

		EXPECT_EQ_INT(Get(server.port, &r), HTTP_OK);
		EXPECT_TRUE(!r.complete && r.body_size <= 3);
		http_response_free(&r);

		EXPECT_EQ_INT(Get(server.port, &r, "HEAD"), HTTP_OK);
		EXPECT_TRUE(r.complete && r.body_size == 0);
		http_response_free(&r);

		const std::string body(300000, 'x');
		EXPECT_EQ_INT(Get(server.port, &r, "POST", body), HTTP_OK);
		http_response_free(&r);

		EXPECT_EQ_INT(Get(server.port, &r), HTTP_OK);
		EXPECT_TRUE(Body(r) == "hello hello hello hello\n");
		http_response_free(&r);

		EXPECT_EQ_INT(Get(server.port, &r), HTTP_NO_RESPONSE);
		EXPECT_EQ_INT(Get(server.port, &r), HTTP_NO_RESPONSE);
		server.thread.join();
		EXPECT_TRUE(server.requests[0] == "GET /a?b HTTP/1.1\r\nHost: game.example\r\nUser-Agent: test\r\nAccept: */*\r\nConnection: close\r\n\r\n");
		EXPECT_TRUE(server.requests[6].size() > body.size() && server.requests[6].substr(server.requests[6].size() - body.size()) == body);
	}

	// A download follows redirects, and one that is cut off is none.
	{
		Server server({
			{ "HTTP/1.1 302 Found\r\nLocation: next\r\nContent-Length: 0\r\n\r\n" },
			{ "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}" },
			{ "HTTP/1.1 200 OK\r\nContent-Length: 20\r\n\r\n{}" },
		});
		char url[64];
		snprintf(url, sizeof(url), "http://127.0.0.1:%d/dir/file", server.port);
		for (int i = 0; i < 2; i++) {
			download_t *d = download_start(url, "text/*", "test");
			const double start = (HOST_CLOCK_USEC() * 0.000001);
			while (!download_done(d) && (HOST_CLOCK_USEC() * 0.000001) - start < 10.0) {}
			size_t size = 0;
			const char *data = download_data(d, &size);
			EXPECT_TRUE(i ? data == nullptr : data && std::string(data, size) == "{}");
			download_free(d);
		}
		server.thread.join();
		EXPECT_TRUE(server.requests[1].find("GET /dir/next HTTP/1.1") == 0);
	}

	// A cancel ends a request the server never answers.
	{
		int port;
		uintptr_t l = Listen(&port);
		cancel_token_t cancel;
		cancel_token_init(&cancel);
		Thread canceller([&] { cancel_token_cancel(&cancel); });
		EXPECT_EQ_INT(Get(port, &r, "GET", "", &cancel), HTTP_CANCELLED);
		canceller.join();
		cancel_token_free(&cancel);
		closesocket(l);
	}

	// URLs
	{
		http_url_t url;
		char joined[64];
		EXPECT_TRUE(http_url_parse(&url, "http://a.b:8080/c?d=http://e") && !strcmp(url.host, "a.b") && url.port == 8080 && !strcmp(url.resource, "/c?d=http://e"));
		EXPECT_TRUE(http_url_parse(&url, "https://a.b") && url.port == 443 && !strcmp(url.resource, "/"));
		EXPECT_FALSE(http_url_parse(&url, "a.b/c"));
		EXPECT_FALSE(http_url_parse(&url, ("http://" + std::string(300, 'a')).c_str()));
		EXPECT_TRUE(http_url_join(joined, sizeof(joined), "http://a.b/c/d", "/e", 2) && !strcmp(joined, "http://a.b/e"));
		EXPECT_TRUE(http_url_join(joined, sizeof(joined), "http://a.b/c/d", "e", 1) && !strcmp(joined, "http://a.b/c/e"));
		EXPECT_TRUE(http_url_join(joined, sizeof(joined), "http://a.b", "e", 1) && !strcmp(joined, "http://a.b/e"));
		EXPECT_TRUE(http_url_join(joined, sizeof(joined), "http://a.b/c", "//d.e/f", 7) && !strcmp(joined, "http://d.e/f"));
		EXPECT_TRUE(http_url_join(joined, sizeof(joined), "http://a.b/c", "https://d.e", 11) && !strcmp(joined, "https://d.e"));
	}
	return true;
}

bool TestNetWait() {
#ifdef _WIN32
	network_init();
#endif
	// A wake ends a wait that has no socket and no timeout, whether it comes first or second.
	{
		wake_socket_t wake;
		EXPECT_TRUE(wake_socket_open(&wake));
		Thread waker([&] { wake_socket_wake(&wake); });
		EXPECT_EQ_INT(net_wait(nullptr, nullptr, 0, false, NET_WAIT_FOREVER, &wake, nullptr), NET_WAIT_CANCELLED);
		waker.join();
		wake_socket_drain(&wake);
		// Drained, so nothing is pending: a zero timeout times out.
		EXPECT_EQ_INT(net_wait(nullptr, nullptr, 0, false, 0, &wake, nullptr), NET_WAIT_TIMEOUT);
		wake_socket_close(&wake);
		EXPECT_EQ_INT(net_wait(nullptr, nullptr, 0, false, 0, &wake, nullptr), NET_WAIT_FAILED);
		EXPECT_EQ_INT(net_wait(nullptr, nullptr, 0, false, 0, nullptr, nullptr), NET_WAIT_FAILED);
	}

	// Data ends a wait; a quiet socket times out. More sockets than fit on the stack, and holes between them.
	{
		sockaddr_in addrA, addrB;
		std::vector<uintptr_t> socks(100, (uintptr_t)-1);
		std::vector<u8> ready(socks.size(), 7);
		uintptr_t a = LoopbackUDP(&addrA);
		uintptr_t b = LoopbackUDP(&addrB);
		socks[50] = b;
		socks[90] = a;
		EXPECT_EQ_INT(net_wait(&a, nullptr, 1, false, 50, nullptr, nullptr), NET_WAIT_TIMEOUT);
		const char x = 'x';
		sendto(b, &x, 1, 0, (sockaddr *)&addrA, sizeof(addrA));
		EXPECT_EQ_INT(net_wait(&a, nullptr, 1, false, 5000, nullptr, nullptr), NET_WAIT_READY);
		EXPECT_EQ_INT(net_wait(socks.data(), ready.data(), (int)socks.size(), false, 5000, nullptr, nullptr), NET_WAIT_READY);
		for (size_t i = 0; i < ready.size(); i++)
			EXPECT_EQ_INT(ready[i], i == 90 ? 1 : 0);
		closesocket(a);
		closesocket(b);
	}

	// A cancelled token ends every wait on it, before or during, and stays cancelled.
	{
		sockaddr_in addr;
		uintptr_t a = LoopbackUDP(&addr);
		cancel_token_t cancel;
		cancel_token_init(&cancel);
		Thread canceller([&] { cancel_token_cancel(&cancel); });
		EXPECT_EQ_INT(net_wait(&a, nullptr, 1, false, NET_WAIT_FOREVER, nullptr, &cancel), NET_WAIT_CANCELLED);
		canceller.join();
		EXPECT_EQ_INT(net_wait(&a, nullptr, 1, false, NET_WAIT_FOREVER, nullptr, &cancel), NET_WAIT_CANCELLED);
		cancel_token_free(&cancel);
		closesocket(a);
	}

	// A connect is answered: a listening port connects, and a port nothing listens on is
	// refused, which is not a connection though it makes the socket writable.
	{
		int port;
		uintptr_t l = Listen(&port);
		EXPECT_TRUE(net_host_port_exists("127.0.0.1", port, 5000));
		closesocket(l);
		EXPECT_FALSE(net_host_port_exists("127.0.0.1", port, 5000));
	}

	// A cancel ends a connect that would otherwise wait out its timeout (nothing answers here).
	{
		addrinfo *addresses = net_resolve("10.255.255.1", "9", AF_INET, nullptr);
		if (addresses) {
			cancel_token_t cancel;
			cancel_token_init(&cancel);
			const double start = (HOST_CLOCK_USEC() * 0.000001);
			Thread canceller([&] { cancel_token_cancel(&cancel); });
			EXPECT_TRUE(net_connect(addresses, 30000, &cancel) == -1);
			canceller.join();
			EXPECT_TRUE((HOST_CLOCK_USEC() * 0.000001) - start < 5.0);
			cancel_token_free(&cancel);
			net_resolve_free(addresses);
		}
	}

	{
		u32 ip = 0;
		EXPECT_TRUE(net_is_ipv4("1.2.3.255", &ip) && ip == htonl(0x010203FF));
		for (const char *bad : { "", "1.2.3", "1.2.3.4.", "1.2.3.256", "1..3.4", "a.b.c.d", "1.2.3.4x", "00001.2.3.4" })
			EXPECT_FALSE(net_is_ipv4(bad, &ip));
	}

	return TestHttpAnswers();
}
