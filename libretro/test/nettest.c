/* The network's system calls, against sockets of this machine: what blocks on a PSP makes the guest's
 * thread wait, and only that. The threads and the clock are what the test says they are. */

#include <retro_posix_source.h>

#include "Common/Net/SocketCompat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/resource.h>
#endif

#include <compat/strl.h>
#include <retro_miscellaneous.h>
#include <rthreads/rthreads.h>

#include "Common/HostClock.h"
#include "Common/Net/NetWait.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/NetInetConstants.h"
#include "Core/HLE/NetWaits.h"
#include "Core/HLE/sceHttp.h"
#include "Core/HLE/sceNetInet.h"
#include "Core/HLE/sceNetResolver.h"
#include "Core/MemMapC.h"
#include "Core/Util/BlockAllocator.h"

#define DATA    0x08900000
#define NAME    0x08901000
#define LENGTH  0x08902000
#define TEXT    0x08903000
#define THREAD  7
#define MOST_US 20000000

static int failures;

#define CHECK(what) \
	do { if (!(what)) { printf("nettest: line %d: %s\n", __LINE__, #what); failures++; } } while (0)

static MIPSState cpu;
static u64 now;
static bool waiting;
static u32 result;
static coretiming_callback_t event;
static u64 event_data;
static u64 event_at;           /* 0 if there is none */

MIPSState *currentMIPS = &cpu;
int CPU_HZ             = 222000000;
BlockAllocator userMemory     = BLOCK_ALLOC_INIT(256);
u64 coretiming_ticks(void) { return now * 222; }
u64 coretiming_us(void) { return now; }
int coretiming_register(const char *name, coretiming_callback_t callback) { (void)name; event = callback; return 1; }
void coretiming_restore(int id, const char *name, coretiming_callback_t callback) { (void)id; (void)name; event = callback; }
void coretiming_schedule(s64 cycles, int id, u64 userdata) { (void)id; event_at = now + (u64)CYCLES_TO_US(cycles) + 1; event_data = userdata; }
s64 coretiming_unschedule(int id, u64 userdata) { (void)id; (void)userdata; event_at = 0; return 0; }
SceUID __KernelGetCurThread(void) { return THREAD; }
SceUID __KernelGetWaitID(SceUID id, WaitType type, u32 *error) { (void)type; *error = 0; return waiting && id == THREAD; }
void __KernelWaitCurThread(WaitType type, SceUID id, u32 value, u32 timeout, bool callbacks, const char *reason)
{
	(void)type; (void)id; (void)value; (void)timeout; (void)callbacks; (void)reason;
	waiting = true;
}
u32 __KernelResumeThreadFromWait(SceUID id, u32 value) { (void)id; waiting = false; result = value; return 0; }
void __KernelReSchedule(const char *reason) { (void)reason; }

u8 *g_memBase;
u32 g_MemorySize = 0x02000000;
retro_atomic_int_t g_videoMemoryPending;
bool ResolveVideoMemory(u32 address, u32 size) { (void)address; (void)size; return true; }
u8 *GetPointerWriteRangeOrException(u32 address, u32 size) { return IsValidRange(address, size) ? GetPointerWriteUnchecked(address) : NULL; }

static bool log_enabled;
bool *g_bLogEnabledSetting = &log_enabled;
retro_atomic_int_t g_log[LOG_NUMBER_OF_LOGS];
void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }
void hleLeave(void) {}
u32 hle_delay_result(u32 value, const char *reason, int usec) { (void)reason; (void)usec; return value; }
u32 hle_log(int type, int level, const char *file, int line, u32 value, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; return value; }

static bool loading;
void state_do(PointerWrap *p, void *data, size_t size) { (void)p; (void)data; (void)size; }
bool state_loading(const PointerWrap *p) { (void)p; return loading; }
int state_section(PointerWrap *p, const char *title, int min_ver, int ver) { (void)p; (void)title; (void)min_ver; (void)ver; return 0; }
void state_section_end(PointerWrap *p, const char *title) { (void)p; (void)title; }
int state_count(PointerWrap *p, int count, size_t size) { (void)p; (void)count; (void)size; return 0; }
void state_fail(PointerWrap *p) { (void)p; }

bool adhoc_server_is_local(void) { return false; }
bool adhoc_server_enabled(void) { return false; }
bool adhoc_local_ip(u32 *ip) { (void)ip; return false; }
int adhoc_peers(u32 *ips, int most) { (void)ips; (void)most; return 0; }
/* The game's host is this machine. */
void infra_dns_rules(const char *host, char *name, size_t name_size, char *server, size_t server_size)
{
	strlcpy(name, !strcmp(host, "game.example") ? "127.0.0.1" : host, name_size);
	strlcpy(server, "", server_size);
}

static const HLEFunction *functions[4];
static int counts[4];
static int modules;
void RegisterHLEModule(const char *name, int count, const HLEFunction *table) { (void)name; functions[modules] = table; counts[modules++] = count; }

static u32 call6(const char *name, u32 a, u32 b, u32 c, u32 d, u32 e, u32 f)
{
	int m, i;

	cpu.r[MIPS_REG_A0]     = a;
	cpu.r[MIPS_REG_A0 + 1] = b;
	cpu.r[MIPS_REG_A0 + 2] = c;
	cpu.r[MIPS_REG_A0 + 3] = d;
	cpu.r[MIPS_REG_A0 + 4] = e;
	cpu.r[MIPS_REG_A0 + 5] = f;
	for (m = 0; m < modules; m++)
		for (i = 0; i < counts[m]; i++)
			if (!strcmp(functions[m][i].name, name))
			{
				functions[m][i].func();
				return cpu.r[MIPS_REG_V0];
			}
	CHECK(!"no such function");
	return 0;
}
#define call5(name, a, b, c, d, e) call6(name, a, b, c, d, e, 0)
#define call3(name, a, b, c)       call6(name, a, b, c, 0, 0, 0)
#define call2(name, a, b)          call6(name, a, b, 0, 0, 0, 0)
#define call1(name, a)             call6(name, a, 0, 0, 0, 0, 0)

/* Until the guest's thread goes on. How long that takes is up to the host, but the emulator's calls
 * all have to be short. */
static u32 wait_for_it(void)
{
	const u64 start = HOST_CLOCK_USEC();

	while (waiting && event_at && HOST_CLOCK_USEC() - start < MOST_US)
	{
		u64 before = HOST_CLOCK_USEC();

		now      = event_at;
		event_at = 0;
		event(event_data, 0);
		before = HOST_CLOCK_USEC() - before;
		CHECK(before < 2000000);
	}
	CHECK(!waiting);
	waiting = false;
	return result;
}

static u32 string_at(u32 address, const char *s)
{
	MemcpyToGuestUnchecked(address, s, (u32)strlen(s) + 1);
	return address;
}

/* The guest's sockaddr_in for a port here */
static u32 local_address(int port)
{
	u8 address[16];

	memset(address, 0, sizeof(address));
	address[0] = 16;
	address[1] = 2;
	address[2] = (u8)(port >> 8);
	address[3] = (u8)port;
	address[4] = 127;
	address[7] = 1;
	MemcpyToGuestUnchecked(NAME, address, 16);
	return NAME;
}

static int guest_port(void)
{
	return ReadUnchecked_U8(NAME + 2) << 8 | ReadUnchecked_U8(NAME + 3);
}

static int bound_port(int id)
{
	WriteUnchecked_U32(16, LENGTH);
	CHECK(call3("sceNetInetGetsockname", id, NAME, LENGTH) == 0);
	CHECK(ReadUnchecked_U32(LENGTH) == 16 && ReadUnchecked_U8(NAME + 1) == 2);
	return guest_port();
}

static uintptr_t listen_here(int *port)
{
	struct sockaddr_in address;
	socklen_t size = sizeof(address);
	uintptr_t s    = (uintptr_t)socket(AF_INET, SOCK_STREAM, 0);

	memset(&address, 0, sizeof(address));
	address.sin_family      = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	CHECK(bind((SOCKET)s, (struct sockaddr *)&address, sizeof(address)) == 0 && listen((SOCKET)s, 4) == 0);
	getsockname((SOCKET)s, (struct sockaddr *)&address, &size);
	*port = ntohs(address.sin_port);
	return s;
}

static u32 select_on(int id, int set, u32 us)
{
	const u32 fds = DATA + set * 0x40;

	MemsetGuest(DATA, 0, 0xC0);
	WriteUnchecked_U32(1u << (id & 31), fds + (id >> 5) * 4);
	WriteUnchecked_U32(us / 1000000, LENGTH);
	WriteUnchecked_U32(us % 1000000, LENGTH + 4);
	return call5("sceNetInetSelect", 256, set == 0 ? DATA : 0, set == 1 ? DATA + 0x40 : 0, set == 2 ? DATA + 0x80 : 0, LENGTH);
}

static bool is_set(int id, int set)
{
	return (ReadUnchecked_U32(DATA + set * 0x40 + (id >> 5) * 4) >> (id & 31) & 1) != 0;
}

static void test_streams(void)
{
	const int listener = call3("sceNetInetSocket", 2, 1, 0);
	int client, server, port;
	u64 before;

	CHECK(call3("sceNetInetBind", listener, local_address(0), 16) == 0);
	port = bound_port(listener);
	CHECK(port != 0);
	CHECK(call2("sceNetInetListen", listener, 4) == 0);

	/* Nobody is there: it returns at once, or waits as long as it is told to. */
	CHECK((int)call3("sceNetInetAccept", listener, NAME, 0) == -1);
	CHECK(call1("sceNetInetGetErrno", 0) == ERROR_INET_EAGAIN);
	CHECK(select_on(listener, 0, 0) == 0 && !waiting && !is_set(listener, 0));
	before = now;
	select_on(listener, 0, 50000);
	CHECK(waiting && wait_for_it() == 0 && !is_set(listener, 0));
	CHECK(now - before >= 50000 && now - before < 60000);

	/* A socket that blocks connects, and a listener has someone then. */
	client = call3("sceNetInetSocket", 2, 1, 0);
	call3("sceNetInetConnect", client, local_address(port), 16);
	if (waiting)
		CHECK(wait_for_it() == 0);
	else
		CHECK(cpu.r[MIPS_REG_V0] == 0);
	if (select_on(listener, 0, 5000000) == 0)
		CHECK(waiting && wait_for_it() == 1);
	CHECK(is_set(listener, 0));
	WriteUnchecked_U32(16, LENGTH);
	server = call3("sceNetInetAccept", listener, NAME, LENGTH);
	CHECK(server > 0 && guest_port() == bound_port(client));

	/* Data in both directions; three pieces are one. */
	string_at(TEXT, "hello world");
	CHECK(call6("sceNetInetSend", client, TEXT, 5, 0, 0, 0) == 5);
	WriteUnchecked_U32(server, DATA);
	WriteUnchecked_U32(INET_POLLIN | INET_POLLOUT, DATA + 4);
	WriteUnchecked_U32(9999, DATA + 8);
	WriteUnchecked_U32(INET_POLLIN, DATA + 12);
	if (select_on(server, 0, 5000000) == 0)
		CHECK(wait_for_it() == 1);
	WriteUnchecked_U32(server, DATA);
	WriteUnchecked_U32(INET_POLLIN | INET_POLLOUT, DATA + 4);
	WriteUnchecked_U32(200, DATA + 8);
	WriteUnchecked_U32(INET_POLLIN, DATA + 12);
	CHECK(call3("sceNetInetPoll", DATA, 2, 0) == 2);
	CHECK(ReadUnchecked_U16(DATA + 6) == (INET_POLLIN | INET_POLLOUT));
	CHECK(ReadUnchecked_U16(DATA + 14) == INET_POLLNVAL);
	CHECK(call6("sceNetInetRecv", server, DATA, 100, 0, 0, 0) == 5 && !memcmp(GetPointerUnchecked(DATA), "hello", 5));
	WriteUnchecked_U32(0, DATA);                        /* no name */
	WriteUnchecked_U32(0, DATA + 4);
	WriteUnchecked_U32(DATA + 0x100, DATA + 8);
	WriteUnchecked_U32(3, DATA + 12);
	MemsetGuest(DATA + 16, 0, 12);
	WriteUnchecked_U32(TEXT + 6, DATA + 0x100);
	WriteUnchecked_U32(5, DATA + 0x104);
	WriteUnchecked_U32(0, DATA + 0x108);
	WriteUnchecked_U32(0, DATA + 0x10C);
	WriteUnchecked_U32(TEXT, DATA + 0x110);
	WriteUnchecked_U32(1, DATA + 0x114);
	CHECK(call3("sceNetInetSendmsg", server, DATA, 0) == 6);
	if (select_on(client, 0, 5000000) == 0)
		CHECK(wait_for_it() == 1);
	CHECK(call6("sceNetInetRecv", client, DATA, 100, 0, 0, 0) == 6 && !memcmp(GetPointerUnchecked(DATA), "worldh", 6));

	/* Memory that isn't there */
	CHECK((int)call6("sceNetInetSend", client, 0x09FFFFF0, 0x100, 0, 0, 0) == -1);
	CHECK((int)call6("sceNetInetRecv", client, 0, 4, 0, 0, 0) == -1);
	CHECK(call1("sceNetInetGetErrno", 0) == ERROR_INET_EFAULT);

	/* Options: as long as the guest says. */
	WriteUnchecked_U32(1, DATA);
	CHECK(call5("sceNetInetSetsockopt", client, PSP_NET_INET_SOL_SOCKET, PSP_NET_INET_SO_KEEPALIVE, DATA, 4) == 0);
	WriteUnchecked_U32(0x55555555, DATA);
	WriteUnchecked_U32(0x55555555, DATA + 4);
	WriteUnchecked_U32(4, LENGTH);
	CHECK(call5("sceNetInetGetsockopt", client, PSP_NET_INET_SOL_SOCKET, PSP_NET_INET_SO_KEEPALIVE, DATA, LENGTH) == 0);
	CHECK(ReadUnchecked_U32(DATA) != 0 && ReadUnchecked_U32(DATA) != 0x55555555 && ReadUnchecked_U32(DATA + 4) == 0x55555555);
	WriteUnchecked_U32(1500000, DATA);
	CHECK(call5("sceNetInetSetsockopt", client, PSP_NET_INET_SOL_SOCKET, PSP_NET_INET_SO_RCVTIMEO, DATA, 4) == 0);
	CHECK(call5("sceNetInetGetsockopt", client, PSP_NET_INET_SOL_SOCKET, PSP_NET_INET_SO_RCVTIMEO, DATA, LENGTH) == 0);
	CHECK(ReadUnchecked_U32(DATA) >= 1500000 && ReadUnchecked_U32(DATA) < 1600000);

	CHECK(call1("sceNetInetClose", client) == 0);
	CHECK(call1("sceNetInetClose", client) == ERROR_INET_EBADF);
	CHECK(call1("sceNetInetCloseWithRST", server) == 0);
	CHECK(call1("sceNetInetClose", listener) == 0);

	/* Nothing listens there any more, whether the socket blocks or not. */
	client = call3("sceNetInetSocket", 2, 1, 0);
	call3("sceNetInetConnect", client, local_address(port), 16);
	CHECK((int)(waiting ? wait_for_it() : cpu.r[MIPS_REG_V0]) == -1);
	CHECK(call1("sceNetInetGetErrno", 0) == ERROR_INET_ECONNREFUSED);
	call1("sceNetInetClose", client);
	client = call3("sceNetInetSocket", 2, 1, 0);
	WriteUnchecked_U32(1, DATA);
	CHECK(call5("sceNetInetSetsockopt", client, PSP_NET_INET_SOL_SOCKET, PSP_NET_INET_SO_NBIO, DATA, 4) == 0);
	CHECK((int)call3("sceNetInetConnect", client, local_address(port), 16) == -1 && !waiting);
	if (call1("sceNetInetGetErrno", 0) == ERROR_INET_EINPROGRESS)
	{
		if (select_on(client, 1, 5000000) == 0)
			CHECK(wait_for_it() >= 1);
		WriteUnchecked_U32(4, LENGTH);
		CHECK(call5("sceNetInetGetsockopt", client, PSP_NET_INET_SOL_SOCKET, PSP_NET_INET_SO_ERROR, DATA, LENGTH) == 0);
		CHECK(ReadUnchecked_U32(DATA) == ERROR_INET_ECONNREFUSED);
	}
	call1("sceNetInetClose", client);
}

#ifndef _WIN32
/* The frontend can have any number of files open: a socket's number is no index into anything. */
static void test_high_numbers(void)
{
	struct rlimit limit;
	int files[1100];
	int count = 0;
	int id;

	if (getrlimit(RLIMIT_NOFILE, &limit) != 0)
		return;
	if (limit.rlim_cur < 1200)
	{
		limit.rlim_cur = limit.rlim_max < 1200 ? limit.rlim_max : 1200;
		setrlimit(RLIMIT_NOFILE, &limit);
	}
	for (; count < 1100; count++)
		if ((files[count] = dup(0)) < 0)
			break;
	id = call3("sceNetInetSocket", 2, 2, 0);
	CHECK(id > 0 && id < 256);
	CHECK(call3("sceNetInetBind", id, local_address(0), 16) == 0);
	CHECK(select_on(id, 1, 0) == 1 && is_set(id, 1));
	/* To itself */
	bound_port(id);
	string_at(TEXT, "x");
	CHECK(call6("sceNetInetSendto", id, TEXT, 1, 0, NAME, 16) == 1);
	if (select_on(id, 0, 5000000) == 0)
		CHECK(wait_for_it() == 1);
	CHECK(is_set(id, 0));
	WriteUnchecked_U32(16, LENGTH);
	CHECK(call6("sceNetInetRecvfrom", id, DATA, 10, 0, NAME, LENGTH) == 1 && ReadUnchecked_U8(DATA) == 'x');
	call1("sceNetInetClose", id);
	while (count > 0)
		close(files[--count]);
}
#endif

typedef struct
{
	uintptr_t listener;
	char request[2048];
	size_t size;
} server_t;

static void serve(void *arg)
{
	static const char answer[] = "HTTP/1.1 201 Made\r\nContent-Length: 4\r\nX: y\r\n\r\nbody";
	server_t *server           = (server_t *)arg;
	const uintptr_t s          = (uintptr_t)accept((SOCKET)server->listener, NULL, NULL);
	int got;

	while (!strstr(server->request, "\r\n\r\nposted") && server->size < sizeof(server->request) - 1
			&& (got = (int)recv((SOCKET)s, server->request + server->size, sizeof(server->request) - 1 - server->size, 0)) > 0)
		server->size += got;
	CHECK(send((SOCKET)s, answer, sizeof(answer) - 1, MSG_NOSIGNAL) == sizeof(answer) - 1);
	closesocket((SOCKET)s);
}

static void test_http(void)
{
	static const char head[] = "HTTP/1.1 201 Made\r\nContent-Length: 4\r\nX: y\r\n\r\n";
	server_t server;
	sthread_t *thread;
	int port, id, connection, request;
	u32 header;

	memset(&server, 0, sizeof(server));
	server.listener = listen_here(&port);
	CHECK(call1("sceHttpInit", 0) == 0);
	id = call3("sceHttpCreateTemplate", string_at(TEXT, "agent"), 2, 0);
	CHECK(call6("sceHttpAddExtraHeader", id, string_at(TEXT, "X-One"), string_at(TEXT + 0x100, "1"), 0, 0, 0) == 0);
	CHECK(call6("sceHttpAddExtraHeader", id, string_at(TEXT, "X-Two"), string_at(TEXT + 0x100, "2"), 0, 0, 0) == 0);
	connection = call5("sceHttpCreateConnection", id, string_at(TEXT, "game.example"), string_at(TEXT + 0x100, "http"), port, 0);
	CHECK(call2("sceHttpDeleteHeader", connection, string_at(TEXT, "x-one")) == 0);
	request = call3("sceHttpCreateRequest", connection, 1, string_at(TEXT, "/path"));
	CHECK(id > 0 && connection > 0 && request > 0);
	CHECK(call3("sceHttpSendRequest", connection, 0, 0) == SCE_HTTP_ERROR_INVALID_ID);

	/* The server isn't there yet, and nothing but the thread waits for it. */
	CHECK(call3("sceHttpSendRequest", request, string_at(DATA, "posted"), 6) == 0);
	CHECK(waiting);
	thread = sthread_create(serve, &server);
	CHECK(wait_for_it() == 0);
	sthread_join(thread);
	CHECK(!strncmp(server.request, "POST /path HTTP/1.1\r\nHost: game.example:", 40) && strstr(server.request, "\r\nUser-Agent: agent\r\n"));
	CHECK(strstr(server.request, "X-Two: 2\r\n") && !strstr(server.request, "X-One") && strstr(server.request, "Content-Length: 6\r\n"));
	CHECK(call2("sceHttpGetStatusCode", request, DATA) == 0 && ReadUnchecked_U32(DATA) == 201);
	CHECK(call2("sceHttpGetContentLength", request, DATA) == 0 && ReadUnchecked_U64(DATA) == 4);
	CHECK(call3("sceHttpGetAllHeader", request, DATA, DATA + 4) == 0);
	header = ReadUnchecked_U32(DATA);
	CHECK(ReadUnchecked_U32(DATA + 4) == sizeof(head) && !memcmp(GetPointerUnchecked(header), head, sizeof(head)));
	CHECK(call3("sceHttpReadData", request, DATA, 3) == 3 && !memcmp(GetPointerUnchecked(DATA), "bod", 3));
	CHECK(call3("sceHttpReadData", request, DATA, 3) == 1 && ReadUnchecked_U8(DATA) == 'y');
	CHECK(call3("sceHttpReadData", request, DATA, 3) == 0);

	/* Another thread ends it, or deletes it. */
	call3("sceHttpSendRequest", request, 0, 0);
	CHECK(waiting && call3("sceHttpSendRequest", request, 0, 0) == SCE_HTTP_ERROR_BUSY);
	CHECK(call1("sceHttpAbortRequest", request) == 0);
	CHECK(wait_for_it() == SCE_HTTP_ERROR_ABORTED);
	call3("sceHttpSendRequest", request, 0, 0);
	CHECK(waiting && call1("sceHttpDeleteRequest", request) == 0);
	CHECK(wait_for_it() == SCE_HTTP_ERROR_ABORTED);

	/* A state that was made while a thread waited: it gets no answer, and what is still going on ends. */
	request = call3("sceHttpCreateRequest", connection, 0, string_at(TEXT, "/"));
	call3("sceHttpSendRequest", request, 0, 0);
	loading = true;
	__NetWaitsDoState(NULL, true);
	loading = false;
	CHECK(waiting && wait_for_it() == 0);

	/* The core ends in the middle of one. */
	request = call3("sceHttpCreateRequest", connection, 0, string_at(TEXT, "/"));
	call3("sceHttpSendRequest", request, 0, 0);
	waiting = false;
	__HttpShutdown();
	__NetWaitsShutdown();
	closesocket((SOCKET)server.listener);
	CHECK(block_is_free(&userMemory, header));
}

static void test_resolver(void)
{
	int id;

	__NetWaitsInit();
	CHECK(call1("sceNetResolverInit", 0) == 0);
	CHECK(call3("sceNetResolverCreate", DATA, 0, 0) == 0);
	id = (int)ReadUnchecked_U32(DATA);
	call5("sceNetResolverStartNtoA", id, string_at(TEXT, "game.example"), DATA, 1, 2);
	CHECK(waiting && wait_for_it() == 0 && ReadUnchecked_U32(DATA) == 0x0100007F);
	call5("sceNetResolverStartNtoAAsync", id, string_at(TEXT, "."), DATA, 1, 2);
	CHECK(waiting && wait_for_it() == SCE_NET_RESOLVER_ERROR_INVALID_HOST);
	CHECK((int)call5("sceNetResolverStartNtoA", id, 0, DATA, 1, 2) == -1);
	CHECK(call1("sceNetResolverDelete", id) == 0);
	CHECK(call1("sceNetResolverDelete", id) == SCE_NET_RESOLVER_ERROR_BAD_ID);
	__NetResolverShutdown();
	__NetWaitsShutdown();
}

int main(void)
{
	/* Aligned as the guest's is not: only the addresses matter. */
	u8 *memory = (u8 *)calloc(1, 0x02000000);

	if (!memory)
		return 1;
	g_memBase = memory - 0x08000000;
	block_alloc_init(&userMemory, 0x09000000, 0x00100000);
	Register_sceNetInet();
	Register_sceHttp();
	Register_sceNetResolver();
	__NetWaitsInit();
	CHECK(call1("sceNetInetInit", 0) == 0);
	test_streams();
#ifndef _WIN32
	test_high_numbers();
#endif
	call1("sceNetInetTerm", 0);
	test_http();
	test_resolver();
	block_alloc_shutdown(&userMemory);
	free(memory);
	printf("nettest: %d failures\n", failures);
	return failures != 0;
}
