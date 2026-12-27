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
#include "Common/File/VFS/AssetC.h"
#include "Common/Net/NetWait.h"
#include "Common/System/OSD.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/AdhocServer.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/GameMode.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/InfraDNS.h"
#include "Core/HLE/NetAdhocCommon.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/NetInetConstants.h"
#include "Core/HLE/NetWaits.h"
#include "Core/HLE/adhoc_link.h"
#include "Core/HLE/proAdhoc.h"
#include "Core/HLE/sceHttp.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelThread.h"
#include "Core/HLE/sceNet.h"
#include "Core/HLE/sceNetApctl.h"
#include "Core/HLE/sceNetInet.h"
#include "Core/HLE/sceNetResolver.h"
#include "Core/HLE/sceNp.h"
#include "Core/HLE/sceRtc.h"
#include "Core/MemMapC.h"
#include "Core/Util/BlockAllocator.h"
#include "Core/CoreC.h"
#include "Core/Instance.h"
#include "ext/aemu_postoffice_client/postoffice_client.h"

#define DATA    0x08900000
#define NAME    0x08901000
#define LENGTH  0x08902000
#define SAMPLE_TEXT    0x08903000
#define THREAD  7
#ifndef SD_SEND
#define SD_SEND SHUT_WR
#endif
#define MOST_US 20000000

static int failures;

#define CHECK(what) \
	do { if (!(what)) { printf("nettest: line %d: %s\n", __LINE__, #what); failures++; } } while (0)

static MIPSState cpu;
static u64 now;
static bool waiting;
static u32 result;
static u32 wait_value;
static coretiming_callback_t event;
static coretiming_callback_t callbacks[4];
static int callback_count;
static u64 event_data;
static u64 event_at;           /* 0 if there is none */

MIPSState *currentMIPS = &cpu;
int CPU_HZ             = 222000000;
BlockAllocator userMemory     = BLOCK_ALLOC_INIT(256);
BlockAllocator kernelMemory   = BLOCK_ALLOC_INIT(256);
u64 coretiming_ticks(void) { return now * 222; }
u64 coretiming_us(void) { return now; }
int coretiming_register(const char *name, coretiming_callback_t callback)
{
	(void)name;
	callback_count            = (callback_count + 1) % 4;
	callbacks[callback_count] = callback;
	return callback_count;
}
int coretiming_restore(int id, const char *name, coretiming_callback_t callback) { (void)name; callbacks[id & 3] = callback; return id; }
void coretiming_schedule(s64 cycles, int id, u64 userdata) { event = callbacks[id & 3]; event_at = now + (u64)CYCLES_TO_US(cycles) + 1; event_data = userdata; }
s64 coretiming_unschedule(int id, u64 userdata) { (void)id; (void)userdata; event_at = 0; return 0; }
SceUID __KernelGetCurThread(void) { return THREAD; }
SceUID __KernelGetWaitID(SceUID id, WaitType type, u32 *error) { (void)type; *error = 0; return waiting && id == THREAD; }
void __KernelWaitCurThread(WaitType type, SceUID id, u32 value, u32 timeout, bool callbacks, const char *reason)
{
	(void)type; (void)id; (void)timeout;
	(void)callbacks; (void)reason;
	wait_value = value;
	waiting = true;
}
u32 __KernelResumeThreadFromWait(SceUID id, u32 value) { (void)id; waiting = false; result = value; return 0; }
u32 __KernelResumeThreadFromWait64(SceUID id, u64 value) { return __KernelResumeThreadFromWait(id, (u32)value); }
u32 __KernelGetWaitValue(SceUID id, u32 *error) { (void)id; *error = 0; return wait_value; }
void __KernelReSchedule(const char *reason) { (void)reason; }
SceUID __KernelCreateThread(const char *name, SceUID module, u32 entry, u32 priority, int stack, u32 attr, u32 option, bool kernel, int *busy, BlockAllocator *allocator)
{
	(void)name; (void)module; (void)entry; (void)priority; (void)stack; (void)attr; (void)option; (void)kernel; (void)busy; (void)allocator;
	return THREAD;
}
int __KernelStartThread(SceUID id, int size, u32 block, bool force) { (void)id; (void)size; (void)block; (void)force; return 0; }
void __KernelStopThread(SceUID id, int status, const char *reason) { (void)id; (void)status; (void)reason; }
u32 __KernelDeleteThread(SceUID id, int status, const char *reason) { (void)id; (void)status; (void)reason; return 0; }
SceUID __KernelGetCurThreadModuleId(void) { return 1; }
int sceKernelDelayThread(u32 us) { (void)us; return 0; }
void __RtcTimeOfDay(PSPTimeval *tv) { tv->tv_sec = 1766700000; tv->tv_usec = 123456; }

u8 *g_memBase;
u32 g_MemorySize = 0x02000000;
retro_atomic_int_t g_videoMemoryPending;
bool ResolveVideoMemory(u32 address, u32 size) { (void)address; (void)size; return true; }
u8 *GetPointerWriteRangeOrException(u32 address, u32 size) { return IsValidRange(address, size) ? GetPointerWriteUnchecked(address) : NULL; }

const u8 *GetPointerRangeOrException(u32 address, u32 size) { return IsValidRange(address, size) ? GetPointerUnchecked(address) : NULL; }
void WriteOrException_U32(u32 data, u32 address) { if (IsValidRange(address, 4)) WriteUnchecked_U32(data, address); }

static bool log_enabled;
bool *g_bLogEnabledSetting = &log_enabled;
retro_atomic_int_t g_log[LOG_NUMBER_OF_LOGS];
void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }
void hleLeave(void) {}
void hleEatMicro(int us) { (void)us; }
void hleSkipDeadbeef(void) {}
void hle_push_call(const char *module, const char *func) { (void)module; (void)func; }
u32 hle_syscall_op_by_name(const char *module, const char *func) { (void)module; (void)func; return 12; }
int mips_action_register(const mips_action_type_t *type) { (void)type; return 1; }
void mips_action_restore(int id, const mips_action_type_t *type) { (void)id; (void)type; }

/* What the game's handlers were called with */
static struct
{
	u32 func;
	int count;
	u32 args[8];
} calls[16];
static int call_count;
void hleEnqueueCall(u32 func, int count, const u32 *args, int action, const u32 *data)
{
	(void)action; (void)data;
	calls[call_count].func  = func;
	calls[call_count].count = count;
	memcpy(calls[call_count].args, args, count * sizeof(u32));
	call_count = (call_count + 1) % 16;
}
u32 hle_delay_result(u32 value, const char *reason, int usec) { (void)reason; (void)usec; return value; }
u32 hle_log(int type, int level, const char *file, int line, u32 value, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; return value; }

static bool loading;
/* A state, if there is one */
static u8 state[0x8000];
static size_t state_at;
static bool state_used;
void state_do(PointerWrap *p, void *data, size_t size)
{
	(void)p;
	if (!state_used)
		return;
	if (loading)
		memcpy(data, state + state_at, size);
	else
		memcpy(state + state_at, data, size);
	state_at += size;
}
bool state_loading(const PointerWrap *p) { (void)p; return loading; }
int state_section(PointerWrap *p, const char *title, int min_ver, int ver) { (void)p; (void)title; (void)min_ver; return state_used ? ver : 0; }
void state_section_end(PointerWrap *p, const char *title) { (void)p; (void)title; }
int state_count(PointerWrap *p, int count, size_t size) { (void)size; if (!state_used) return 0; state_do(p, &count, sizeof(count)); return count; }
void state_fail(PointerWrap *p) { (void)p; }
bool state_failed(const PointerWrap *p) { (void)p; return false; }
size_t state_remaining(const PointerWrap *p) { (void)p; return sizeof(state) - state_at; }

void adhoc_init(void) {}
void adhoc_init_callbacks(void) {}
void adhoc_shutdown(void) {}
void adhoc_term(void) {}
void adhoc_close_sockets(void) {}
void adhoc_clear_sockets(void) {}
bool adhoc_over_link(void) { return false; }
bool adhoc_group_tried(void) { return false; }
int adhoc_wlan_channel(void) { return 11; }
void adhoc_grouping_init(int stack, int priority, u32 product) { (void)stack; (void)priority; (void)product; }
int adhoc_grouping_connect(void) { return 0; }
void adhoc_grouping_disconnect(void) {}
void adhoc_grouping_term(void) {}

/* What proAdhoc.c has of the rest */
uint8_t PPSSPP_ID;
retro_atomic_int_t coreState;
bool netAdhocInited;
bool netAdhocctlInited;
bool netAdhocGameModeEntered;
bool serverHasRelay;
bool adhocOverLink;
static u32 handler_flag;
static int handler_calls;
void __UpdateAdhocctlHandlers(u32 flag, u32 error) { (void)error; handler_flag = flag; handler_calls++; }
static int relay_streams;
void PdpDelete(void *pdp) { (void)pdp; }
void PtpListenClose(void *listener) { (void)listener; }
void PtpClose(void *ptp) { (void)ptp; relay_streams--; }
bool __IsInInterrupt(void) { return false; }
/* A peer port of 1 answers at once, and no other does. */
void *ptp_connect_v4(const struct aemu_post_office_sock_addr *relay, const char *mac, int port, const char *peer, int peer_port, int *error, int cancel_fd)
{
	const uintptr_t cancel = (uintptr_t)(intptr_t)cancel_fd;

	(void)relay; (void)mac; (void)port; (void)peer;
	if (peer_port != 1)
	{
		net_wait(&cancel, NULL, 1, false, 30000, NULL, NULL);
		*error = -1;
		return NULL;
	}
	relay_streams++;
	return &relay_streams;
}
int adhoclink_next_event(struct adhoclink_event *news) { (void)news; return 0; }
int adhoclink_ptp_connected(void *ptp) { (void)ptp; return 0; }
void adhoclink_ptp_close(void *ptp) { (void)ptp; }
void adhoclink_login(const uint8_t *product) { (void)product; }
void adhoclink_join(const uint8_t *group) { (void)group; }
void adhoclink_leave(void) {}
void adhoclink_scan(void) {}
void adhoclink_frame(void) {}

static bool auto_dns;
static const char *asset;
static const char *user = "Some_One-1";
static int messages;
bool config_wlan_enabled(void) { return true; }
bool config_infra_auto_dns(void) { return auto_dns; }
bool config_infra_download(void) { return false; }
const char *config_infra_dns_server(void) { return ""; }
const char *config_infra_username(void) { return user; }
/* The game's host is this machine. */
const char *config_host_alias(const char *host) { return !strcmp(host, "game.example") ? "127.0.0.1" : NULL; }
const char *config_version(void) { return "test"; }
void psp_disc_id(char *out, size_t size) { strlcpy(out, "ULUS00002", size); }
u8 *asset_read(const char *name, size_t *size) { (void)name; *size = asset ? strlen(asset) : 0; return (u8 *)asset; }
void asset_free(u8 *data) { (void)data; }
void osd_message_translated(const char *text, const char *detail) { (void)text; (void)detail; messages++; }
const char *config_adhoc_server(void) { return "127.0.0.1"; }
bool config_adhoc_server_enabled(void) { return false; }
int config_adhoc_channel(void) { return 0; }
const char *config_nickname(void) { return "Tester"; }
const char *config_mac_address(void) { return "12:12:12:12:12:12"; }
const char *config_adhoc_server_list(void) { return "http://example.com/list.json"; }
int config_custom_adhoc_server(const char *host) { return !strcmp(host, "mine") ? 1 : -1; }
void SetCurrentThreadName(const char *name) { (void)name; }

static const HLEFunction *functions[16];
static int counts[16];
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
	string_at(SAMPLE_TEXT, "hello world");
	CHECK(call6("sceNetInetSend", client, SAMPLE_TEXT, 5, 0, 0, 0) == 5);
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
	WriteUnchecked_U32(SAMPLE_TEXT + 6, DATA + 0x100);
	WriteUnchecked_U32(5, DATA + 0x104);
	WriteUnchecked_U32(0, DATA + 0x108);
	WriteUnchecked_U32(0, DATA + 0x10C);
	WriteUnchecked_U32(SAMPLE_TEXT, DATA + 0x110);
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
	string_at(SAMPLE_TEXT, "x");
	CHECK(call6("sceNetInetSendto", id, SAMPLE_TEXT, 1, 0, NAME, 16) == 1);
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
	id = call3("sceHttpCreateTemplate", string_at(SAMPLE_TEXT, "agent"), 2, 0);
	CHECK(call6("sceHttpAddExtraHeader", id, string_at(SAMPLE_TEXT, "X-One"), string_at(SAMPLE_TEXT + 0x100, "1"), 0, 0, 0) == 0);
	CHECK(call6("sceHttpAddExtraHeader", id, string_at(SAMPLE_TEXT, "X-Two"), string_at(SAMPLE_TEXT + 0x100, "2"), 0, 0, 0) == 0);
	connection = call5("sceHttpCreateConnection", id, string_at(SAMPLE_TEXT, "game.example"), string_at(SAMPLE_TEXT + 0x100, "http"), port, 0);
	CHECK(call2("sceHttpDeleteHeader", connection, string_at(SAMPLE_TEXT, "x-one")) == 0);
	request = call3("sceHttpCreateRequest", connection, 1, string_at(SAMPLE_TEXT, "/path"));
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
	request = call3("sceHttpCreateRequest", connection, 0, string_at(SAMPLE_TEXT, "/"));
	call3("sceHttpSendRequest", request, 0, 0);
	loading = true;
	__NetWaitsDoState(NULL, true);
	loading = false;
	CHECK(waiting && wait_for_it() == 0);

	/* The core ends in the middle of one. */
	request = call3("sceHttpCreateRequest", connection, 0, string_at(SAMPLE_TEXT, "/"));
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
	call5("sceNetResolverStartNtoA", id, string_at(SAMPLE_TEXT, "game.example"), DATA, 1, 2);
	CHECK(waiting && wait_for_it() == 0 && ReadUnchecked_U32(DATA) == 0x0100007F);
	call5("sceNetResolverStartNtoAAsync", id, string_at(SAMPLE_TEXT, "."), DATA, 1, 2);
	CHECK(waiting && wait_for_it() == SCE_NET_RESOLVER_ERROR_INVALID_HOST);
	CHECK((int)call5("sceNetResolverStartNtoA", id, 0, DATA, 1, 2) == -1);
	CHECK(call1("sceNetResolverDelete", id) == 0);
	CHECK(call1("sceNetResolverDelete", id) == SCE_NET_RESOLVER_ERROR_BAD_ID);
	__NetResolverShutdown();
	__NetWaitsShutdown();
}

/* infra-dns.json */

static bool infra_gives(const char *host, const char *name, const char *server)
{
	char got_name[256], got_server[64];

	infra_dns_rules(host, got_name, sizeof(got_name), got_server, sizeof(got_server));
	return !strcmp(got_name, name) && !strcmp(got_server, server);
}

static bool load_infra(const char *json, const char *game)
{
	return infra_dns_load(json, strlen(json), game);
}

static void test_infra(void)
{
	static const char json[] =
		"{ \"comment\": [ { \"dns\": \"no\" }, 3, null ],"
		"  \"default\": { \"dns\": \"1.1.1.1\", \"revival_credits\": { \"group\": \"x\", \"url\": \"y\" } },"
		"  \"games\": ["
		"    { \"name\": \"None\", \"dns\": \"9.9.9.9\" },"
		"    { \"name\": \"One\", \"dns\": \"2.2.2.2\", \"score\": 4, \"domains\": { \"a.b\": \"3.3.3.3\", \"c.d\": \"4.4.4.4\" },"
		"      \"comment\": { \"en_US\": \"dns\" }, \"connect_adhoc_for_grouping\": true, \"known_working_ids\": [ \"ULUS00000\", \"ULUS00001\" ] },"
		"    { \"name\": \"Two\", \"other_ids\": [ \"ULUS00002\" ], \"dyn_dns\": \"localhost\", \"domains\": { \"a.b\": \"5.5.5.5\" } },"
		"    { \"name\": \"Three\", \"not_working_ids\": [ \"ULUS00001\", \"ULUS00003\" ], \"dns\": \"6.6.6.6\" } ] }";
	u64 before;
	bool ready = false;

	auto_dns = true;
	CHECK(load_infra(json, "ULUS00001"));
	CHECK(infra_gives("a.b", "3.3.3.3", "2.2.2.2") && infra_gives("c.d", "4.4.4.4", "2.2.2.2") && infra_gives("a", "a", "2.2.2.2"));
	CHECK(infra_dns_grouping());
	CHECK(load_infra(json, "ULUS00003"));
	CHECK(infra_gives("a.b", "a.b", "6.6.6.6") && !infra_dns_grouping());
	/* The rest of the default is for all, and a game that isn't there has only that. */
	CHECK(load_infra(json, "ULUS00002"));
	CHECK(infra_gives("a.b", "5.5.5.5", "1.1.1.1"));
	CHECK(load_infra(json, "ULUS0000"));
	CHECK(infra_gives("a.b", "a.b", "1.1.1.1"));
	auto_dns = false;
	CHECK(infra_gives("a.b", "a.b", ""));
	auto_dns = true;
	/* Not all of it, or not what it has to be */
	CHECK(!infra_dns_load(json, sizeof(json) - 20, "ULUS00001"));
	CHECK(infra_gives("a.b", "a.b", ""));
	CHECK(!load_infra("", "ULUS00001"));
	CHECK(!load_infra("[]", "ULUS00001"));
	CHECK(!load_infra("{ \"default\": { \"dns\": \"1.1.1.1\" } }", "ULUS00001"));
	CHECK(!load_infra("{ \"games\": [] }", "ULUS00001"));
	CHECK(load_infra("{ \"default\": {}, \"games\": [ 1, [ {} ], { \"known_working_ids\": 5, \"domains\": [ 1 ], \"dns\": {} } ] }", "ULUS00001"));

	/* The server's name is looked up while the emulator goes on, and the fixed addresses go with the old one. */
	asset = json;
	infra_dns_start();
	before = HOST_CLOCK_USEC();
	while (!ready && HOST_CLOCK_USEC() - before < MOST_US)
	{
		const u64 start = HOST_CLOCK_USEC();

		ready = infra_dns_ready();
		CHECK(HOST_CLOCK_USEC() - start < 2000000);
	}
	CHECK(ready && infra_gives("a.b", "a.b", "127.0.0.1"));
	infra_dns_shutdown();
	CHECK(infra_gives("a.b", "a.b", ""));
	asset    = NULL;
	auto_dns = false;
}

/* The event's end sets the state. */
static void apctl_step(void)
{
	call1("__NetApctlCallbacks", 0);
	CHECK(waiting);
	wait_for_it();
}

static bool called(int i, u32 func, u32 old_state, u32 new_state, u32 what, u32 argument)
{
	return i < call_count && calls[i].func == func && calls[i].count == 5 && calls[i].args[0] == old_state && calls[i].args[1] == new_state
		&& calls[i].args[2] == what && calls[i].args[3] == 0 && calls[i].args[4] == argument;
}

static void test_apctl(void)
{
	const u32 one = 0x08800100;
	const u32 two = 0x08800200;

	__NetInit();
	CHECK(call5("sceNetInit", 0x10000, 0x20, 0x1000, 0x20, 0x1000) == 0);
	CHECK(call2("sceNetApctlInit", 0x1000, 0x20) == 0);
	CHECK(call2("sceNetApctlAddHandler", one, 7) == 0);
	CHECK(call2("sceNetApctlAddHandler", two, 8) == 1);
	CHECK(call2("sceNetApctlAddHandler", two, 9) == 2);
	CHECK(call2("sceNetApctlGetInfo", PSP_NET_APCTL_INFO_IP, DATA) == 0 && !strcmp(GetCharPointer(DATA), "0.0.0.0"));

	/* Each event comes once, in order, to every handler. */
	call_count = 0;
	CHECK(call1("sceNetApctlConnect", 3) == 0);
	apctl_step();
	CHECK(call_count == 2 && called(0, one, 0, PSP_NET_APCTL_STATE_JOINING, PSP_NET_APCTL_EVENT_CONNECT_REQUEST, 7));
	CHECK(called(1, two, 0, PSP_NET_APCTL_STATE_JOINING, PSP_NET_APCTL_EVENT_CONNECT_REQUEST, 8));
	CHECK(call1("sceNetApctlGetState", DATA) == 0 && ReadUnchecked_U32(DATA) == PSP_NET_APCTL_STATE_JOINING);
	CHECK(call1("sceNetApctlConnect", 3) == SCE_NET_APCTL_ERROR_NOT_DISCONNECTED);
	CHECK(call1("sceNetApctlDelHandler", 1) == 0 && (int)call1("sceNetApctlDelHandler", 1) == -1);

	/* A state in the middle of it has the rest. */
	state_used = true;
	state_at   = 0;
	__NetDoState(NULL);
	call2("sceNetApctlAddHandler", two, 8);
	call1("sceNetApctlDisconnect", 0);
	netApctlState = 0;
	loading  = true;
	state_at = 0;
	__NetDoState(NULL);
	loading    = false;
	state_used = false;
	apctl_step();
	apctl_step();
	CHECK(call_count == 4 && called(2, one, 0, PSP_NET_APCTL_STATE_GETTING_IP, PSP_NET_APCTL_EVENT_ESTABLISHED, 7));
	CHECK(called(3, one, 0, PSP_NET_APCTL_STATE_GOT_IP, PSP_NET_APCTL_EVENT_GET_IP, 7));
	CHECK(netApctlState == PSP_NET_APCTL_STATE_GOT_IP);
	call1("__NetApctlCallbacks", 0);
	CHECK(call_count == 4 && !waiting);
	CHECK(call2("sceNetApctlGetInfo", PSP_NET_APCTL_INFO_PROFILE_NAME, DATA) == 0 && !strcmp(GetCharPointer(DATA), "NetConf3"));
	CHECK(call2("sceNetApctlGetInfo", PSP_NET_APCTL_INFO_GATEWAY, DATA) == 0 && !strcmp(GetCharPointer(DATA), "127.0.0.1"));
	CHECK(call2("sceNetApctlGetInfo", PSP_NET_APCTL_INFO_CHANNEL, DATA) == 0 && ReadUnchecked_U8(DATA) == 11);
	CHECK(call2("sceNetApctlGetInfo", 19, DATA) == SCE_NET_APCTL_ERROR_INVALID_CODE);

	CHECK(call1("sceNetApctlDisconnect", 0) == 0);
	apctl_step();
	CHECK(called(4, one, PSP_NET_APCTL_STATE_GOT_IP, 0, PSP_NET_APCTL_EVENT_DISCONNECT_REQUEST, 7));
	CHECK(call1("sceNetApctlScanUser", 0) == 0);
	apctl_step();
	apctl_step();
	apctl_step();
	CHECK(called(5, one, 0, PSP_NET_APCTL_STATE_SCANNING, PSP_NET_APCTL_EVENT_SCAN_REQUEST, 7));
	CHECK(called(6, one, 0, 0, PSP_NET_APCTL_EVENT_SCAN_COMPLETE, 7) && called(7, one, 0, 0, PSP_NET_APCTL_EVENT_SCAN_STOP, 7));

	/* As many as there is room for */
	WriteUnchecked_U32(20, LENGTH);
	WriteUnchecked_U32(0x55, DATA + 16);
	CHECK(call2("sceNetApctlGetBSSDescIDListUser", LENGTH, DATA) == 0 && ReadUnchecked_U32(LENGTH) == 32);
	CHECK(ReadUnchecked_U32(DATA) == DATA + 8 && ReadUnchecked_U32(DATA + 4) == 0 && ReadUnchecked_U32(DATA + 8) == 0
			&& ReadUnchecked_U32(DATA + 12) == 1 && ReadUnchecked_U32(DATA + 16) == 0x55);
	CHECK(call3("sceNetApctlGetBSSDescEntryUser", 2, PSP_NET_APCTL_DESC_SSID_NAME, DATA) == 0 && !strcmp(GetCharPointer(DATA), "WifiAP2"));

	/* Text and addresses */
	string_at(SAMPLE_TEXT, "0a:1B:2c:3D:4e:5F");
	call2("sceNetEtherStrton", SAMPLE_TEXT, DATA);
	CHECK(!memcmp(GetPointerUnchecked(DATA), "\x0a\x1b\x2c\x3d\x4e\x5f", 6));
	call2("sceNetEtherNtostr", DATA, SAMPLE_TEXT);
	CHECK(!strcmp(GetCharPointer(SAMPLE_TEXT), "0a:1b:2c:3d:4e:5f"));
	CHECK(call1("sceNetApctlTerm", 0) == 0 && call1("sceNetTerm", 0) == 0);
	__NetShutdown();
}

static void test_np(void)
{
	static const u8 known[] = {
		0x21, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf0, 0x30, 0x00, 0x00, 0xa4, 0x00, 0x08, 0x00, 0x14,
		0x4c, 0x47, 0x56, 0x3b, 0x81, 0x39, 0x4a, 0x22, 0xd8, 0x6b, 0xc1, 0x57, 0x71, 0x6e, 0xfd, 0xb8,
		0xab, 0x63, 0xcc, 0x51, 0x00, 0x01, 0x00, 0x04, 0x00, 0x00, 0x01, 0x00, 0x00, 0x07, 0x00, 0x08,
		0x00, 0x00, 0x01, 0x9b, 0x57, 0x86, 0xa3, 0x7b, 0x00, 0x07, 0x00, 0x08, 0x00, 0x00, 0x01, 0x9b,
		0x57, 0x8f, 0xcb, 0x3b, 0x00, 0x02, 0x00, 0x08, 0x59, 0x2e, 0x71, 0xc5, 0x46, 0xe8, 0x68, 0x59,
		0x00, 0x04, 0x00, 0x20, 0x53, 0x6f, 0x6d, 0x65, 0x5f, 0x4f, 0x6e, 0x65, 0x2d, 0x31, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x04, 0x75, 0x73, 0x00, 0x00, 0x00, 0x04, 0x00, 0x04,
		0x63, 0x39, 0x00, 0x00, 0x00, 0x08, 0x00, 0x18, 0x45, 0x50, 0x39, 0x30, 0x30, 0x30, 0x2d, 0x55,
		0x43, 0x45, 0x53, 0x30, 0x31, 0x34, 0x32, 0x31, 0x5f, 0x30, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x01, 0x00, 0x04, 0x18, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x30, 0x02, 0x00, 0x20, 0x00, 0x08, 0x00, 0x04, 0x34, 0xcd, 0x3c, 0xa9, 0x00, 0x08, 0x00, 0x14,
		0x3a, 0x4b, 0x42, 0x66, 0x92, 0xda, 0x6b, 0x7c, 0xb7, 0x4c, 0xe8, 0xd9, 0x4f, 0x2b, 0x77, 0x15,
		0x91, 0xb8, 0xa4, 0xa9, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
	};
	const u32 handler = 0x08800300;
	u32 id;

	__NpInit();
	call1("sceNpInit", 0);
	call3("sceNpAuthInit", 0x10000, 0x1000, 0x20);
	memset(GetPointerWriteUnchecked(NAME), 0, 36);
	WriteUnchecked_U32(36, NAME);
	WriteUnchecked_U32(string_at(SAMPLE_TEXT, "EP9000-UCES01421_00"), NAME + 8);
	WriteUnchecked_U32(handler, NAME + 28);
	WriteUnchecked_U32(0x1234, NAME + 32);
	id = call1("sceNpAuthCreateStartRequest", NAME);
	CHECK(id == 1 && call1("sceNpAuthCreateStartRequest", NAME) == 1);
	call_count = 0;
	CHECK(NpAuthProcessEvents());
	CHECK(call_count == 1 && calls[0].func == handler && calls[0].count == 3 && calls[0].args[0] == 1 && calls[0].args[1] == 248 && calls[0].args[2] == 0x1234);
	CHECK(call1("sceNpAuthAbortRequest", id) == 0 && !NpAuthProcessEvents());

	CHECK(call3("sceNpAuthGetTicket", id, DATA, 248) == 248);
	CHECK(!memcmp(GetPointerUnchecked(DATA), known, sizeof(known)));
	CHECK(call1("sceNpGetNpId", NAME) == 0 && !strcmp(GetCharPointer(NAME), "Some_One-1"));
	CHECK(call1("sceNpAuthDestroyRequest", id) == 0);
	user = "no good name";
	call1("sceNpInit", 0);
	CHECK(call3("sceNpAuthGetTicket", id, DATA, 248) == SCE_NP_AUTH_ERROR_UNKNOWN && messages == 1);
}

static void test_gamemode(void)
{
	SceNetEtherAddr mac[GAMEMODE_MEMBERS + 2];
	SceNetEtherAddr tampered;
	gamemode_area_t *area;
	int i;

	memset(mac, 0, sizeof(mac));
	for (i = 0; i < GAMEMODE_MEMBERS + 2; i++)
		mac[i].data[5] = (u8)(i + 1);
	/* The host first, then in the order they are to have */
	mac_list_add(&gamemode_joined, &mac[0]);
	mac_list_insert(&gamemode_joined, 1, &mac[2]);
	mac_list_insert(&gamemode_joined, 1, &mac[1]);
	CHECK(gamemode_joined.count == 3 && mac_list_find(&gamemode_joined, &mac[1]) == 1 && mac_list_find(&gamemode_joined, &mac[2]) == 2);
	CHECK(mac_list_find(&gamemode_joined, &mac[3]) == -1);
	tampered = mac[2];
	tampered.data[0] = 2;
	CHECK(mac_list_find(&gamemode_joined, &tampered) == 2);

	string_at(DATA, "one");
	area = gamemode_add_replica(&mac[1], DATA, 4, 5);
	CHECK(area && area->id == 1 && !strcmp((char *)area->data, "one") && !gamemode_complete());
	area = gamemode_add_replica(&mac[2], DATA, 4, 6);
	CHECK(area && area->id == 2 && gamemode_complete());
	CHECK(gamemode_find_mac(&mac[1]) == &gamemode_replicas[0] && gamemode_find_id(2) == &gamemode_replicas[1] && !gamemode_find_id(3));
	CHECK(gamemode_port(&mac[1], 31000) == 31000);
	gamemode_set_port(&mac[1], 40000);
	gamemode_set_port(&mac[2], 40001);
	gamemode_set_port(&mac[1], 40002);

	/* A state has all of it. */
	state_used = true;
	state_at   = 0;
	gamemode_do_state(NULL);
	i = (int)state_at;
	gamemode_clear();
	gamemode_clear_ports();
	CHECK(gamemode_replica_count == 0 && gamemode_joined.count == 0 && gamemode_port(&mac[1], 1) == 1);
	loading  = true;
	state_at = 0;
	gamemode_do_state(NULL);
	loading    = false;
	state_used = false;
	CHECK((int)state_at == i && gamemode_complete() && !gamemode_master.data);
	CHECK(gamemode_port(&mac[1], 1) == 40002 && gamemode_port(&mac[2], 1) == 40001);
	area = gamemode_find_mac(&mac[2]);
	CHECK(area && area->id == 2 && area->updateTimestamp == 6 && !strcmp((char *)area->data, "one"));

	gamemode_remove_replica(gamemode_find_id(1));
	CHECK(gamemode_replica_count == 1 && gamemode_replicas[0].id == 2 && !gamemode_find_mac(&mac[1]));
	gamemode_forget_port(&mac[1]);
	CHECK(gamemode_port(&mac[1], 1) == 1 && gamemode_port(&mac[2], 1) == 40001);
	/* No more than there is room for */
	for (i = 0; i < GAMEMODE_MEMBERS + 2; i++)
	{
		gamemode_set_port(&mac[i], i + 1);
		mac_list_add(&gamemode_required, &mac[i]);
		if (i > 2)
			gamemode_add_replica(&mac[i], DATA, 0, 0);
	}
	CHECK(gamemode_required.count == GAMEMODE_MEMBERS && gamemode_replica_count == GAMEMODE_MEMBERS);
	CHECK(gamemode_port(&mac[GAMEMODE_MEMBERS + 1], 0) == GAMEMODE_MEMBERS + 2 && gamemode_port(&mac[0], 0) == 0);
	CHECK(!gamemode_add_replica(&mac[0], DATA, 4, 0));
	gamemode_clear();
	gamemode_clear_ports();
}

/* The ad hoc server and its clients */

static uintptr_t client_at(u32 ip, int port)
{
	struct sockaddr_in address;
	const u64 start = HOST_CLOCK_USEC();

	/* It takes a moment to be there. */
	while (HOST_CLOCK_USEC() - start < MOST_US)
	{
		const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);

		memset(&address, 0, sizeof(address));
		address.sin_family      = AF_INET;
		address.sin_addr.s_addr = htonl(ip);
		CHECK(bind(s, (struct sockaddr *)&address, sizeof(address)) == 0);
		address.sin_addr.s_addr = htonl(0x7F000001);
		address.sin_port        = htons((u16)port);
		if (connect(s, (struct sockaddr *)&address, sizeof(address)) == 0)
			return (uintptr_t)s;
		closesocket(s);
	}
	CHECK(!"no server");
	return (uintptr_t)-1;
}

/* The next size bytes, in text */
static bool client_gets(uintptr_t s, char *out, int size)
{
	int got = 0;

	while (got < size)
	{
		int n;

		if (net_wait(&s, NULL, 1, false, 5000, NULL, NULL) != NET_WAIT_READY)
			return false;
		n = (int)recv((SOCKET)s, out + got, size - got, 0);
		if (n <= 0)
			return false;
		got += n;
	}
	return true;
}

static void client_login(uintptr_t s, const char *name, u8 mac, const char *game)
{
	char packet[144];

	memset(packet, 0, sizeof(packet));
	packet[0] = 1;
	packet[1] = 2;
	packet[6] = (char)mac;
	strcpy(packet + 7, name);
	memcpy(packet + 135, game, 9);
	/* In two, and a ping behind it */
	CHECK(send((SOCKET)s, packet, 100, MSG_NOSIGNAL) == 100 && send((SOCKET)s, packet + 100, 44, MSG_NOSIGNAL) == 44);
	CHECK(send((SOCKET)s, "\0", 1, MSG_NOSIGNAL) == 1);
}

static void test_adhoc_server(void)
{
	static const char list[] = "{ \"x\": [ {} ], \"servers\": [ { \"name\": \"a\", \"data_mode\": \"AemuPostoffice\" },"
		" { \"host\": \"a.b\", \"tags\": [ \"host\" ], \"data_mode\": \"AemuPostoffice\" }, { \"host\": \"c.d\" } ] }";
	uintptr_t one, two, three;
	char in[256];
	int port;

	asset = list;
	CHECK(adhoc_server_has_relay("a.b") && !adhoc_server_has_relay("c.d") && !adhoc_server_has_relay("e.f") && adhoc_server_has_relay("mine"));
	asset = "{ \"servers\": [ { \"host\": \"a.b\", \"data_mode\": \"AemuPostoffice\" }";
	CHECK(!adhoc_server_has_relay("a.b"));
	asset = NULL;

	/* A port that was free just now */
	one = listen_here(&port);
	closesocket((SOCKET)one);
	adhoc_server_start("127.0.0.1", port);
	one = client_at(0x7F000002, port);
	client_login(one, "one", 1, "ULES01408");
	CHECK(send((SOCKET)one, "\2Group\0\0\0", 9, MSG_NOSIGNAL) == 9);
	CHECK(client_gets(one, in, 7) && !memcmp(in, "\6\2\0\0\0\0\1", 7));
	/* The same game from another region sees the group. */
	two = client_at(0x7F000003, port);
	client_login(two, "two", 2, "ULUS10511");
	CHECK(send((SOCKET)two, "\4", 1, MSG_NOSIGNAL) == 1);
	CHECK(client_gets(two, in, 16) && !memcmp(in, "\4Group\0\0\0\2\0\0\0\0\1\5", 16));
	CHECK(send((SOCKET)two, "\2Group\0\0\0", 9, MSG_NOSIGNAL) == 9);
	CHECK(client_gets(one, in, 139) && in[0] == 2 && !strcmp(in + 1, "two") && in[134] == 2 && !memcmp(in + 135, "\177\0\0\3", 4));
	CHECK(client_gets(two, in, 146) && !strcmp(in + 1, "one") && !memcmp(in + 135, "\177\0\0\2\6\2\0\0\0\0\1", 11));
	/* Another game does not. */
	three = client_at(0x7F000004, port);
	client_login(three, "three", 3, "ULUS99999");
	CHECK(send((SOCKET)three, "\4", 1, MSG_NOSIGNAL) == 1 && client_gets(three, in, 1) && in[0] == 5);
	/* What is said goes to the others. */
	memset(in, 0, 65);
	in[0] = 7;
	strcpy(in + 1, "hello");
	CHECK(send((SOCKET)two, in, 65, MSG_NOSIGNAL) == 65);
	CHECK(client_gets(one, in, 193) && in[0] == 7 && !strcmp(in + 1, "hello") && !strcmp(in + 65, "two"));
	/* One that is gone has left. */
	closesocket((SOCKET)two);
	CHECK(client_gets(one, in, 5) && !memcmp(in, "\3\177\0\0\3", 5));
	/* A leave without a group ends it. */
	CHECK(send((SOCKET)three, "\3", 1, MSG_NOSIGNAL) == 1 && !client_gets(three, in, 1));
	closesocket((SOCKET)three);
	adhoc_server_stop();
	CHECK(client_gets(one, in, 193) && in[0] == 7 && strstr(in + 1, "SHUTTING DOWN") && !client_gets(one, in, 1));
	closesocket((SOCKET)one);
	adhoc_server_stop();
}

/* The friend finder, with this as its server */

/* Never woken */
static wake_socket_t nap;

/* Applies what it has until ready is so. */
#define FINDER_UNTIL(ready) \
	do \
	{ \
		const u64 start = HOST_CLOCK_USEC(); \
		while (!(ready) && HOST_CLOCK_USEC() - start < MOST_US) \
		{ \
			net_wait(NULL, NULL, 0, false, 1, &nap, NULL); \
			FriendFinderProcess(); \
		} \
		CHECK(ready); \
	} while (0)

static uintptr_t finder_logs_in(uintptr_t s)
{
	char in[144];
	uintptr_t client;

	isAdhocctlNeedLogin      = true;
	g_adhocServerLoginFailed = false;
	FriendFinderProcess();
	CHECK(net_wait(&s, NULL, 1, false, 20000, NULL, NULL) == NET_WAIT_READY);
	client = (uintptr_t)accept((SOCKET)s, NULL, NULL);
	CHECK(client_gets(client, in, sizeof(in)) && in[0] == 1 && !memcmp(in + 1, "\22\22\22\22\22\22", 6));
	CHECK(!strcmp(in + 7, "Tester") && !memcmp(in + 135, "ULUS10511", 9));
	FINDER_UNTIL(g_adhocServerConnected);
	CHECK(!isAdhocctlNeedLogin && !g_adhocServerLoginFailed);
	return client;
}

static bool finder_told(uintptr_t client, const char *packet, int size)
{
	return send((SOCKET)client, packet, size, MSG_NOSIGNAL) == size;
}

static void test_friend_finder(void)
{
	static const SceNetEtherAddr one = { { 1, 1, 1, 1, 1, 1 } };
	static const SceNetEtherAddr changed = { { 0, 1, 1, 1, 1, 1 } };
	struct aemu_post_office_sock_addr relay;
	struct sockaddr_in address;
	AdhocSocket stream;
	SceNetEtherAddr mac;
	const int on = 1;
	char packet[193];
	uintptr_t s, client;
	int error, i;
	u32 ip = 0;
	u64 before;

	CHECK(wake_socket_open(&nap));
	memset(&address, 0, sizeof(address));
	address.sin_family      = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port        = htons(SERVER_PORT);
	s = (uintptr_t)socket(AF_INET, SOCK_STREAM, 0);
	setsockopt((SOCKET)s, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof(on));
	CHECK(bind((SOCKET)s, (struct sockaddr *)&address, sizeof(address)) == 0 && listen((SOCKET)s, 4) == 0);

	g_localhostIP          = address;
	g_localhostIP.sin_port = 0;
	memcpy(product_code.data, "ULUS10511", 9);
	netAdhocctlInited = true;
	FriendFinderStart();
	CHECK(FriendFinderIsRunning());
	client = finder_logs_in(s);
	CHECK(parameter.channel == defaultWlanChannel && !strcmp((const char *)parameter.nickname.data, "Tester"));

	/* One joins, in two parts, and we are in. */
	memset(packet, 0, sizeof(packet));
	packet[0] = 2;
	strcpy(packet + 1, "one");
	memset(packet + 129, 1, 6);
	memcpy(packet + 135, "\12\0\0\5", 4);
	CHECK(finder_told(client, packet, 50) && finder_told(client, packet + 50, 89) && finder_told(client, "\6\1\1\1\1\1\1", 7));
	now = 5000;
	FINDER_UNTIL(handler_calls == 1);
	CHECK(handler_flag == ADHOCCTL_EVENT_CONNECT && !memcmp(&parameter.bssid.mac_addr, &one, 6));
	CHECK(count_active_friends() == 1 && findFriend(&changed) == friends && friends->last_recv == 5000);
	CHECK(getNicknameCount("one") == 1 && getNicknameCount("Tester") == 1 && getNicknameCount("two") == 0);
	mac = changed;
	fixGameMac(&mac);
	CHECK(mac.data[0] == 1 && resolveMAC(&changed, &ip, NULL) && !memcmp(&ip, "\12\0\0\5", 4));
	CHECK(resolveIP(ip, &mac) && isMacMatch(&mac, &one) && !resolveIP(ip ^ htonl(1), &mac));
	/* It leaves, but games may still ask for it. */
	CHECK(finder_told(client, "\3\12\0\0\5", 5));
	FINDER_UNTIL(count_active_friends() == 0);
	CHECK(findFriend(&one) != NULL);

	/* More than there is room for, while nobody looks: nothing gets lost. The last one ends the scan. */
	for (i = 0; i < 6000; i++)
	{
		packet[0] = 4;
		memset(packet + 1, 0, 14);
		sprintf(packet + 1, "%d", i);
		CHECK(finder_told(client, packet, 15));
	}
	CHECK(finder_told(client, "\5", 1));
	FINDER_UNTIL(handler_calls == 2);
	CHECK(handler_flag == ADHOCCTL_EVENT_SCAN && count_networks() == 6000 && !memcmp(networks->group_name.data, "5999", 5));
	networks_free(true);
	CHECK(count_networks() == 0);

	/* The server goes, after one last word. */
	packet[0] = 2;
	memset(packet + 129, 1, 6);
	memcpy(packet + 135, "\12\0\0\6", 4);
	i = messages;
	CHECK(finder_told(client, packet, 139));
	/* Closing it with pings that weren't read could drop that. */
	shutdown((SOCKET)client, SD_SEND);
	FINDER_UNTIL(!g_adhocServerConnected);
	closesocket((SOCKET)client);
	CHECK(messages == i + 1 && count_active_friends() == 0 && !memcmp(&findFriend(&one)->ip_addr, "\12\0\0\6", 4));
	/* It logs in again when asked, and is there no server, it says so. */
	client = finder_logs_in(s);
	closesocket((SOCKET)client);
	FINDER_UNTIL(!g_adhocServerConnected);
	closesocket((SOCKET)s);
	isAdhocctlNeedLogin = true;
	FINDER_UNTIL(g_adhocServerLoginFailed);
	before = HOST_CLOCK_USEC();
	FriendFinderFree();
	CHECK(!FriendFinderIsRunning() && HOST_CLOCK_USEC() - before < 2000000);
	friends_free();

	/* A stream over a relay */
	memset(&relay, 0, sizeof(relay));
	memset(&stream, 0, sizeof(stream));
	stream.type = SOCK_PTP;
	CHECK(PostofficeConnectFinished(&stream, NULL) && !stream.postofficeHandle);
	CHECK(postoffice_connect(&stream, &relay, 5, 1));
	JoinPostofficeConnect(&stream, false);
	CHECK(stream.postofficeHandle && !stream.connecting && relay_streams == 1);
	stream.postofficeHandle = NULL;
	CHECK(postoffice_connect(&stream, &relay, 5, 2) && !PostofficeConnectFinished(&stream, &error));
	before = HOST_CLOCK_USEC();
	JoinPostofficeConnect(&stream, true);
	CHECK(!stream.postofficeHandle && !stream.connecting && HOST_CLOCK_USEC() - before < 5000000);
	netAdhocctlInited = false;
	wake_socket_close(&nap);
}

int main(void)
{
	/* Aligned as the guest's is not: only the addresses matter. */
	u8 *memory = (u8 *)calloc(1, 0x02000000);

	if (!memory)
		return 1;
	g_memBase = memory - 0x08000000;
	block_alloc_init(&userMemory, 0x09000000, 0x00100000);
	block_alloc_init(&kernelMemory, 0x08000000, 0x00100000);
	Register_sceNetInet();
	Register_sceHttp();
	Register_sceNetResolver();
	Register_sceNet();
	Register_sceNetApctl();
	Register_sceNp();
	Register_sceNpAuth();
	__NetWaitsInit();
	CHECK(call1("sceNetInetInit", 0) == 0);
	test_streams();
#ifndef _WIN32
	test_high_numbers();
#endif
	call1("sceNetInetTerm", 0);
	test_http();
	test_resolver();
	test_infra();
	/* Its address is that of this machine then. */
	g_localhostIP.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	isLocalServer                 = true;
	test_apctl();
	isLocalServer = false;
	test_np();
	test_gamemode();
	test_friend_finder();
	/* Macs have only one loopback address. */
#ifndef __APPLE__
	test_adhoc_server();
#endif
	block_alloc_shutdown(&kernelMemory);
	block_alloc_shutdown(&userMemory);
	free(memory);
	printf("nettest: %d failures\n", failures);
	return failures != 0;
}
