/* Copyright (c) 2013- PPSSPP Project.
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
#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Core/HLE/AdhocC.h"

/* What sceNetAdhoc stands on: the friend finder, which is a client of the ad hoc server, the other consoles and
 * groups it tells of, and the host's sockets. All of it belongs to the emulation thread. */

struct sockaddr_in;
struct aemu_post_office_sock_addr;

/* Server Listening Port */
#define SERVER_PORT 27312

/* Default GameMode definitions */
#define ADHOC_GAMEMODE_PORT      31000
/* 12000 usec on JPCSP, but lower value works better on BattleZone (in order to get full speed 60 FPS) */
#define GAMEMODE_UPDATE_INTERVAL 500
#define GAMEMODE_INIT_DELAY      10000
#define GAMEMODE_SYNC_TIMEOUT    250000
/* Just to differentiate WaitID with other ID on WAITTYPE_NET */
#define GAMEMODE_WAITID          0x2001

/* GameMode Type */
#define ADHOCCTL_GAMETYPE_1A 1
#define ADHOCCTL_GAMETYPE_1B 2
#define ADHOCCTL_GAMETYPE_2A 3

/* We only use this internally as initial value before attempting to create/connect/join/scan any group */
#define ADHOCCTL_MODE_NONE     -1
#define ADHOCCTL_MODE_NORMAL   0 /* ADHOCCTL_MODE_ADHOC */
#define ADHOCCTL_MODE_GAMEMODE 1

/* Event Types for Event Handler */
#define ADHOCCTL_EVENT_ERROR         0 /* Used to pass error code to Adhocctl Handler? */
#define ADHOCCTL_EVENT_CONNECT       1
#define ADHOCCTL_EVENT_DISCONNECT    2
#define ADHOCCTL_EVENT_SCAN          3
#define ADHOCCTL_EVENT_GAME          4
#define ADHOCCTL_EVENT_DISCOVER      5
#define ADHOCCTL_EVENT_WOL           6
#define ADHOCCTL_EVENT_WOL_INTERRUPT 7

/* Internal Thread States */
#define ADHOCCTL_STATE_DISCONNECTED 0
#define ADHOCCTL_STATE_CONNECTED    1
#define ADHOCCTL_STATE_SCANNING     2
#define ADHOCCTL_STATE_GAMEMODE     3
#define ADHOCCTL_STATE_DISCOVER     4
#define ADHOCCTL_STATE_WOL          5

/* Event Flags */
#define ADHOC_EV_SEND       0x0001
#define ADHOC_EV_RECV       0x0002
#define ADHOC_EV_CONNECT    0x0004
#define ADHOC_EV_ACCEPT     0x0008
#define ADHOC_EV_FLUSH      0x0010
#define ADHOC_EV_INVALID    0x0100 /* ignored on events but can be raised on revents? similar to POLLNVAL on posix poll? */
#define ADHOC_EV_DELETE     0x0200 /* ignored on events but can be raised on revents? similar to POLLERR on posix poll? */
#define ADHOC_EV_ALERT      0x0400
#define ADHOC_EV_DISCONNECT 0x0800 /* ignored on events but can be raised on revents? similar to POLLHUP on posix poll? */

/* PTP Connection States */
#define ADHOC_PTP_STATE_CLOSED      0
#define ADHOC_PTP_STATE_LISTEN      1
/* 3-way handshake normally: [client]send SYN -> [server]recv SYN and reply with ACK+SYN -> [client]recv SYN and reply
 * with ACK -> Established */
#define ADHOC_PTP_STATE_SYN_SENT    2
#define ADHOC_PTP_STATE_SYN_RCVD    3
#define ADHOC_PTP_STATE_ESTABLISHED 4

/* PDP Maximum Fragment Size, PTP Maximum Segment Size */
#define PSP_ADHOC_PDP_MFS 1444
#define PSP_ADHOC_PTP_MSS 1444

#define PSP_ADHOCCTL_PING_TIMEOUT 2000000

#define ADHOCCTL_GROUPNAME_LEN       8
#define ADHOCCTL_NICKNAME_LEN        128
#define ADHOCCTL_GAMEMODE_MAX_MEMBERS 16
#define ADHOCCTL_ADHOCID_LEN         9
/* PSP Product Code */
#define PRODUCT_CODE_LENGTH          9

#define MAX_ADHOCCTL_HANDLERS 32 /* 4 */

/* FIXME: PSP might not allows more than 255 sockets? Hotshots Tennis doesn't seems to works with socketId > 255 */
#define MAX_SOCKET 255
#define SOCK_PDP   1
#define SOCK_PTP   2

/* What the ad hoc server is told */
#define OPCODE_LOGIN      1
#define OPCODE_CONNECT    2
#define OPCODE_DISCONNECT 3
#define OPCODE_SCAN       4

/* How a group was entered */
enum
{
	ADHOC_CONNECT = 0,
	ADHOC_CREATE  = 1,
	ADHOC_JOIN    = 2
};

/* The guest's structures, of which the alignment isn't sure, and what is in save states as it is */
#pragma pack(push, 1)

/* Adhoc Virtual Network Name */
typedef struct
{
	u8 data[ADHOCCTL_GROUPNAME_LEN];
} SceNetAdhocctlGroupName;

/* Virtual Network Host Information */
typedef struct
{
	SceNetEtherAddr mac_addr;
	u8 padding[2];
} SceNetAdhocctlBSSId;

/* Virtual Network Information */
typedef struct SceNetAdhocctlScanInfo
{
	struct SceNetAdhocctlScanInfo *next;
	s32 channel;
	SceNetAdhocctlGroupName group_name;
	SceNetAdhocctlBSSId bssid;
	s32 mode;
} SceNetAdhocctlScanInfo;

/* The same with u32 pointers */
typedef struct
{
	u32 next;
	s32 channel;
	SceNetAdhocctlGroupName group_name;
	SceNetAdhocctlBSSId bssid;
	s32 mode;
} SceNetAdhocctlScanInfoEmu;

/* Player Nickname */
typedef struct
{
	u8 data[ADHOCCTL_NICKNAME_LEN];
} SceNetAdhocctlNickname;

/* Active Virtual Network Information (Adhoc Group Host/Creator's device info, similar to AP?) */
typedef struct
{
	s32 channel;
	SceNetAdhocctlGroupName group_name; /* This group name is probably similar to SSID name on AP */
	/* According to the old PSPSDK this is the bssid, but according to the dumped content when using newer firmware this
	 * is the nickname (this is also the nickname on VitaSDK) */
	SceNetAdhocctlNickname nickname;
	SceNetAdhocctlBSSId bssid; /* FIXME: bssid and nickname position might be swapped on older/newer firmware? */
} SceNetAdhocctlParameter;

/* Peer Information (internal use only) */
typedef struct SceNetAdhocctlPeerInfo
{
	struct SceNetAdhocctlPeerInfo *next;
	SceNetAdhocctlNickname nickname;
	SceNetEtherAddr mac_addr;
	u16 padding; /* a copy of the padding(?) from SceNetAdhocctlPeerInfoEmu */
	u32 flags;
	u64 last_recv; /* 0 for one that has left. In emulated time, as sceKernelGetSystemTimeWide */
	u32 ip_addr; /* in network order */
	u16 port_offset; /* IP-specific port offset */
} SceNetAdhocctlPeerInfo;

/* Peer Information with u32 pointers */
typedef struct
{
	u32 next;
	SceNetAdhocctlNickname nickname;
	SceNetEtherAddr mac_addr;
	u16 padding; /* 00 00: Not sure whether this is really padding or reserved/unknown field */
	/* 00 04 00 00 on KHBBS and FF FF FF FF on Ys vs. Sora no Kiseki: State of the peer? Or related to
	 * sceNetAdhocAuth_CF4D9BED ? */
	u32 flags;
	guest_u64 last_recv;
} SceNetAdhocctlPeerInfoEmu;

/* Game Mode Peer List */
typedef struct
{
	s32 num;
	SceNetEtherAddr members[ADHOCCTL_GAMEMODE_MAX_MEMBERS];
} SceNetAdhocctlGameModeInfo;

typedef struct
{
	u32 length; /* size of GameModeUpdateInfo (16 bytes) */
	s32 updated;
	guest_u64 timeStamp;
} GameModeUpdateInfo;

/* Socket Polling Event Listener */
typedef struct
{
	s32 id;
	s32 events;
	s32 revents;
} SceNetAdhocPollSd;

/* PDP Socket Status */
typedef struct
{
	u32 next;
	s32 id; /* posix socket id */
	SceNetEtherAddr laddr;
	u16 lport;
	/* Obscure The Aftermath will check if this is 0 or not before calling PdpRecv, Might to be number of bytes available
	 * to be Received? */
	u32 rcv_sb_cc;
} SceNetAdhocPdpStat;

/* PTP Socket Status */
typedef struct
{
	u32 next;
	s32 id; /* posix socket id */
	SceNetEtherAddr laddr;
	SceNetEtherAddr paddr;
	u16 lport;
	u16 pport;
	u32 snd_sb_cc; /* Number of bytes existed in sendBuffer to be sent/flushed */
	u32 rcv_sb_cc; /* Number of bytes available in recvBuffer to be received */
	s32 state;
} SceNetAdhocPtpStat;

/* PDP & PTP Socket Union (Internal use only). A state has what is in front of postofficeHandle. */
typedef struct AdhocSocket
{
	s32 type; /* SOCK_PDP/SOCK_PTP */
	s32 flags; /* Socket Alert Flags */
	s32 alerted_flags; /* Socket Alerted Flags */
	s32 nonblocking; /* last non-blocking flag */
	u32 buffer_size;
	u32 send_timeout; /* default connect timeout */
	u32 recv_timeout; /* default accept timeout */
	s32 retry_interval; /* related to keepalive */
	s32 retry_count; /* multiply with retry interval to be used as keepalive timeout */
	s32 attemptCount; /* connect/accept attempts */
	u64 lastAttempt; /* timestamp to retry again (attempted by the game) */
	u64 internalLastAttempt; /* timestamp to retry again (internal use only) */
	bool isClient; /* true if the game is using local port 0 when creating the socket */
	union
	{
		SceNetAdhocPdpStat pdp;
		SceNetAdhocPtpStat ptp;
	} data;
	void *postofficeHandle; /* aemu_postoffice mode handle */
	struct postoffice_connect *connecting; /* on a thread, or not taken over yet */
	void *linkConnect; /* a stream over the link that isn't there yet */
} AdhocSocket;

/* Adhoc ID (Game Product Key) */
typedef struct
{
	s32 type; /* Air Conflicts - Aces Of World War 2 is using 2 for GameSharing? */
	u8 data[ADHOCCTL_ADHOCID_LEN]; /* Air Conflicts - Aces Of World War 2 is using "000000001" for GameSharing? */
	u8 padding[3];
} SceNetAdhocctlAdhocId;

#pragma pack(pop)

typedef struct
{
	u32 entryPoint;
	u32 argument;
} AdhocctlHandler;

#ifdef __cplusplus
extern "C" {
#endif

/* --- the library's state, which sceNetAdhoc has a part in --- */

extern SceNetAdhocctlParameter parameter;
extern SceNetAdhocctlAdhocId product_code;
extern u16 portOffset;
extern u32 minSocketTimeoutUS;
extern bool isLocalServer;
extern struct sockaddr_in g_adhocServerIP; /* once it is resolved */
extern struct sockaddr_in g_localhostIP;   /* Used to differentiate localhost IP on multiple-instance */
extern int defaultWlanChannel;             /* Default WLAN Channel for Auto, JPCSP uses 11 */
extern u32 fakePoolSize;
extern u64 adhocctlStartTime;
extern bool isAdhocctlNeedLogin;
extern bool isAdhocctlBusy;
extern int adhocctlState;
extern int adhocctlCurrentMode;
extern int adhocConnectionType;
extern AdhocSocket *adhocSockets[MAX_SOCKET];
extern int gameModeSocket;
extern int gameModeBuffSize;
extern u8 *gameModeBuffer;

/* sceNetAdhoc.c and what is beside it */
extern bool netAdhocInited;
extern bool netAdhocctlInited;
extern bool netAdhocGameModeEntered;
extern bool serverHasRelay;
extern bool adhocOverLink; /* Consoles that a frontend runs together (adhoc_link.h) */
void __UpdateAdhocctlHandlers(u32 flag, u32 error);
void PdpDelete(void *pdp);
void PtpListenClose(void *listener);
void PtpClose(void *ptp);

/* --- after a handler of adhocctl: its data is the ID, the event and the argument --- */

void adhocctl_action_init(void);
/* -1 for none */
void adhocctl_action_restore(int action);
int adhocctl_action(void);

/* --- the friend finder: a thread that is logged in to the ad hoc server --- */

/* On a link it has no thread. */
void FriendFinderStart(void);
void FriendFinderStop(void);
bool FriendFinderIsRunning(void);
/* For a state of a link */
void FriendFinderSetRunning(bool running);
/* After what it acts on has changed */
void FriendFinderWake(void);
/* Applies what it received, and asks it to log in when needed. Called often (the adhoc HLE loop, pending adhocctl
 * requests). */
void FriendFinderProcess(void);
void FriendFinderFree(void);
/* Its connection, to send on, or INVALID_SOCKET */
int MetaSocket(void);
void CloseMetaSocket(void);

/* For timeouts: the emulated clock on the link, the host's otherwise */
u64 AdhocNowUs(void);
/* What the game tells the ad hoc server, for the consoles in the room instead */
int SendToRoom(const u8 *packet, int len);
/* Once a frame, before the game runs */
void AdhocLinkFrame(void);

/* --- other consoles and groups --- */

extern SceNetAdhocctlPeerInfo *friends;
extern SceNetAdhocctlScanInfo *networks;
extern SceNetAdhocctlScanInfo *newnetworks; /* of a scan that isn't done yet */

SceNetAdhocctlPeerInfo *findFriend(const SceNetEtherAddr *mac);
/* Those that haven't left */
int count_active_friends(void);
/* It counts as if they had left. Games are moving to a different group when the mission started. */
void friends_time_out(void);
void friends_free(void);
int getNicknameCount(const char *nickname);
int count_networks(void);
/* What the last scan found, or with a new one what that did so far too */
void networks_free(bool new_too);

/* --- addresses --- */

/* The first byte doesn't count: there are games (ie. Gran Turismo) who tamper with it to change the unicast/multicast
 * bit. */
bool isMacMatch(const SceNetEtherAddr *a, const SceNetEtherAddr *b);
bool isLocalMAC(const SceNetEtherAddr *mac);
bool isZeroMAC(const SceNetEtherAddr *mac);
bool isBroadcastMAC(const SceNetEtherAddr *mac);
void getLocalMac(SceNetEtherAddr *mac);
/* With the first byte as its console has it */
void fixGameMac(SceNetEtherAddr *mac);
/* IPs are in network order. */
bool resolveIP(u32 ip, SceNetEtherAddr *mac);
/* offset can be NULL. */
bool resolveMAC(const SceNetEtherAddr *mac, u32 *ip, u16 *offset);
/* 0, or -1 if it can't be found out */
int getLocalIp(struct sockaddr_in *address);
/* For the log, in 16 bytes: a public one isn't shown whole. */
const char *ip_text(u32 ip, char *text);
bool validNetworkName(const char *name);

/* --- sockets --- */

bool isPDPPortInUse(u16 port);
/* One that listens, or else one that is connected with that peer */
bool isPTPPortInUse(u16 port, bool listening, const SceNetEtherAddr *peer, u16 peer_port);
int count_sockets(int type);
void deleteAllAdhocSockets(void);
/* And the areas */
void deleteAllGMB(void);

/* Connects a stream with a relay, on a thread. False if there is no memory. */
bool postoffice_connect(AdhocSocket *sock, const struct aemu_post_office_sock_addr *relay, u16 port, u16 peer_port);
/* Whether the last attempt is over, if there was one: then postofficeHandle has what came of it. error, if not NULL, is
 * its error. */
bool PostofficeConnectFinished(AdhocSocket *sock, int *error);
/* Waits for it, and ends it first if cancel is set. */
void JoinPostofficeConnect(AdhocSocket *sock, bool cancel);

/* Above 0 if it is, 0 after the timeout, -1 for an error, which error, if not NULL, gets: of the wait, not of the
 * socket */
int IsSocketReady(int fd, bool for_read, bool for_write, int *error, int timeout_us);
void changeBlockingMode(int fd, bool nonblocking);
int getLocalPort(int fd);
/* In bytes */
int getAvailToRecv(int fd);
int setSockBufferSize(int fd, int opt, int size);
int setSockMSS(int fd, int size);
/* opt is SO_SNDTIMEO or SO_RCVTIMEO. */
int setSockTimeout(int fd, int opt, unsigned long usec);
int getSockNoDelay(int fd);
int setSockNoDelay(int fd, int on);
int setSockNoSIGPIPE(int fd, int on);
int setSockReuseAddrPort(int fd);
int setUDPConnReset(int fd, bool enabled);
int setSockKeepAlive(int fd, bool on, int interval, int count);

#ifdef __cplusplus
}
#endif
