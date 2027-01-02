/* A PSP program for link.sh: CONSOLES consoles meet in a group, talk by
 * datagrams, send the first of them a long stream each, match up with it, and
 * share memory in GameMode. Console 1, by the
 * last byte of its address, makes the group; the others look for it. What it
 * prints is the test's. */

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;

#define FOREVER    0
#define NO_WAIT    1
#define PDP_PORT   0x100
#define PTP_PORT   0x200
#define STREAM     100000
#define CONNECTED  1
#define GAMEMODE   3
#define ROUNDS     120
#define WOULD_BLOCK ((int)0x80410709)
#define TIMED_OUT   ((int)0x80410715)
#define BUSY        ((int)0x80410b10)

int sceIoWrite(int fd, const void *data, u32 size);
int sceDisplayWaitVblankStart(void);
int sceNetInit(u32 pool, u32 prio, u32 stack, u32 intr_prio, u32 intr_stack);
int sceNetTerm(void);
int sceWlanGetEtherAddr(u8 *mac);
int sceWlanGetSwitchState(void);
int sceNetAdhocInit(void);
int sceNetAdhocTerm(void);
int sceNetAdhocPdpCreate(u8 *mac, u32 port, u32 buffer, u32 flag);
int sceNetAdhocPdpSend(int id, const u8 *mac, u32 port, const void *data, u32 len, u32 timeout, int flag);
int sceNetAdhocPdpRecv(int id, u8 *mac, u16 *port, void *data, int *len, u32 timeout, int flag);
int sceNetAdhocPdpDelete(int id, int flag);
int sceNetAdhocPtpOpen(u8 *mac, u32 port, u8 *peer, u32 peer_port, u32 buffer, u32 delay, int count, int flag);
int sceNetAdhocPtpListen(u8 *mac, u32 port, u32 buffer, u32 delay, int count, int queue, int flag);
int sceNetAdhocPtpAccept(int id, u8 *mac, u16 *port, u32 timeout, int flag);
int sceNetAdhocPtpConnect(int id, u32 timeout, int flag);
int sceNetAdhocPtpSend(int id, const void *data, int *len, u32 timeout, int flag);
int sceNetAdhocPtpRecv(int id, void *data, int *len, u32 timeout, int flag);
int sceNetAdhocPtpClose(int id, int flag);
int sceNetAdhocctlInit(int stack, int prio, const void *product);
int sceNetAdhocctlTerm(void);
int sceNetAdhocctlCreate(const char *group);
int sceNetAdhocctlConnect(const char *group);
int sceNetAdhocctlDisconnect(void);
int sceNetAdhocctlScan(void);
int sceNetAdhocctlGetScanInfo(int *size, void *buffer);
int sceNetAdhocctlGetState(int *state);
int sceNetAdhocctlGetPeerList(int *size, void *buffer);

int sceNetAdhocctlCreateEnterGameMode(const char *group, int type, int count, const void *macs, u32 timeout, int flag);
int sceNetAdhocctlJoinEnterGameMode(const char *group, const u8 *host, u32 timeout, int flag);
int sceNetAdhocctlExitGameMode(void);
int sceNetAdhocctlGetGameModeInfo(void *info);
int sceNetAdhocGameModeCreateMaster(const void *area, int size);
int sceNetAdhocGameModeCreateReplica(const u8 *mac, void *area, int size);
int sceNetAdhocGameModeUpdateMaster(void);
int sceNetAdhocGameModeUpdateReplica(int id, void *info);
int sceNetAdhocGameModeDeleteMaster(void);
int sceNetAdhocGameModeDeleteReplica(int id);
int sceNetAdhocMatchingInit(u32 pool);
int sceNetAdhocMatchingTerm(void);
int sceNetAdhocMatchingCreate(int mode, int peers, int port, int buffer, u32 hello, u32 ping, int tries, u32 resend,
      void (*called)(void));
int sceNetAdhocMatchingStart(int id, int prio, int stack, int in_prio, int in_stack, int len, const void *hello);
int sceNetAdhocMatchingStop(int id);
int sceNetAdhocMatchingDelete(int id);
int sceNetAdhocMatchingSelectTarget(int id, const u8 *mac, int len, const void *data);
int sceNetAdhocMatchingSendData(int id, const u8 *mac, int len, const void *data);
int sceNetAdhocMatchingGetMembers(int id, int *size, void *buffer);
void matching_called(void);

struct peer
{
   u32  next;
   char nick[128];
   u8   mac[6];
   u16  pad;
   u32  flags;
   u32  last_recv[2];
};

struct group
{
   u32  next;
   int  channel;
   char name[8];
   u8   rest[32];
};

static const struct { int type; char id[9]; } product = { 0, "PSPL00001" };
static u8          data[8192], self[6];
static u8          macs[CONSOLES][6];   /* by the last byte, from 1 */
static struct peer peers[8];
static char        text[256];
static int         text_len;

void *memset(void *to, int value, u32 len)
{
   u8 *p = to;

   while (len--)
      *p++ = (u8)value;
   return to;
}

void *memcpy(void *to, const void *from, u32 len)
{
   u8       *p = to;
   const u8 *q = from;

   while (len--)
      *p++ = *q++;
   return to;
}

static void put(const char *s)
{
   while (*s && text_len < (int)sizeof(text) - 1)
      text[text_len++] = *s++;
}

static void number(u32 v)
{
   char digits[12];
   int  n = 11;

   digits[n] = 0;
   do digits[--n] = (char)('0' + v % 10); while (v /= 10);
   put(digits + n);
}

static void hex(u32 v)
{
   static const char digit[] = "0123456789abcdef";
   char s[9];
   int  i;

   for (i = 0; i < 8; i++)
      s[i] = digit[(v >> (28 - 4 * i)) & 15];
   s[8] = 0;
   put(s);
}

static void line(void)
{
   text[text_len++] = '\n';
   sceIoWrite(1, text, (u32)text_len);
   text_len = 0;
}

static void say(const char *what, int value)
{
   put(what);
   if (value < 0)
      hex((u32)value);
   else
      number((u32)value);
   line();
}

/* byte at of what console who sends */
static u8 pattern(int who, u32 at) { return (u8)(at * 7 + (at >> 8) * 13 + (u32)who * 31); }

static void fill(int who, u32 at, int len)
{
   int i;

   for (i = 0; i < len; i++)
      data[i] = pattern(who, at + (u32)i);
}

static int right(int who, u32 at, int len)
{
   int i;

   for (i = 0; i < len; i++)
      if (data[i] != pattern(who, at + (u32)i))
         return 0;
   return 1;
}

static int state(void)
{
   int s = -1;

   sceNetAdhocctlGetState(&s);
   return s;
}

static int peer_count(void)
{
   int size = sizeof(peers);

   if (sceNetAdhocctlGetPeerList(&size, peers) < 0)
      return 0;
   return size / (int)sizeof(peers[0]);
}

static void meet(void)
{
   int i, size, tries, result = BUSY;

   /* It is busy until it has logged in, where there is a server. */
   if (self[5] == 1)
   {
      for (tries = 0; tries < 1200 && (result = sceNetAdhocctlCreate("ROOM")) == BUSY; tries++)
         sceDisplayWaitVblankStart();
      say("create ", result);
   }
   else
   {
      for (tries = 0; tries < 600; tries++)
      {
         struct group groups[4];

         if (state() == 0 && tries % 20 == 0)
            sceNetAdhocctlScan();
         sceDisplayWaitVblankStart();
         size = sizeof(groups);
         if (state() == 0 && sceNetAdhocctlGetScanInfo(&size, groups) >= 0 && size > 0)
         {
            groups[0].rest[0] = 0;
            put("found ");
            put(groups[0].name);
            line();
            break;
         }
      }
      for (tries = 0; tries < 1200 && (result = sceNetAdhocctlConnect("ROOM")) == BUSY; tries++)
         sceDisplayWaitVblankStart();
      say("connect ", result);
   }
   for (tries = 0; tries < 600 && state() != CONNECTED; tries++)
      sceDisplayWaitVblankStart();
   say("state ", state());
   for (tries = 0; tries < 600 && peer_count() != CONSOLES - 1; tries++)
      sceDisplayWaitVblankStart();
   size = peer_count();
   memcpy(macs[self[5] - 1], self, 6);
   for (i = 0; i < size; i++)
   {
      if (peers[i].mac[5] >= 1 && peers[i].mac[5] <= CONSOLES)
         memcpy(macs[peers[i].mac[5] - 1], peers[i].mac, 6);
      put("peer ");
      put(peers[i].nick);
      say(" at ", peers[i].mac[5]);
   }
}

/* A stream to a port where nobody listens: each attempt waits, and ends. */
static void refused(void)
{
   int id = sceNetAdhocPtpOpen(self, 0x301, macs[self[5] == 1 ? 1 : 0], PTP_PORT + 1, 0x2000, 200000, 5, 0);
   int i;

   for (i = 0; i < 2; i++)
      say("nobody listens ", sceNetAdhocPtpConnect(id, 100000, 0) == TIMED_OUT);
   sceNetAdhocPtpClose(id, 0);
}

/* Everybody to everybody, short and long: more than one message on the bus */
static void datagrams(void)
{
   static const u8 everyone[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
   int id = sceNetAdhocPdpCreate(self, PDP_PORT, 0x8000, 0);
   int i, got;

   say("pdp ", id > 0);
   refused();
   /* until every other one's socket is there */
   for (i = 0; i < 228; i++)
      sceDisplayWaitVblankStart();
   got = sizeof(data);
   {
      u8  from[6];
      u16 port;
      int other = sceNetAdhocPdpCreate(self, PDP_PORT + 1, 0x2000, 0);

      say("nothing there ", sceNetAdhocPdpRecv(other, from, &port, data, &got, 0, NO_WAIT) == WOULD_BLOCK);
      sceNetAdhocPdpDelete(other, 0);
   }
   for (i = 0; i < 2; i++)
   {
      int len = i ? 6000 : 40;

      fill(self[5], 0, len);
      sceNetAdhocPdpSend(id, everyone, PDP_PORT, data, (u32)len, FOREVER, 0);
   }
   for (i = 0; i < 2 * (CONSOLES - 1); i++)
   {
      u8  from[6];
      u16 port = 0;
      int len = sizeof(data), result;

      result = sceNetAdhocPdpRecv(id, from, &port, data, &len, 5000000, 0);
      if (result < 0)
      {
         say("recv ", result);
         break;
      }
      put("datagram from ");
      number(from[5]);
      put(" port ");
      number(port);
      put(right(from[5], 0, len) ? " right " : " wrong ");
      say("", len);
   }
   sceNetAdhocPdpDelete(id, 0);
}

static void serve(void)
{
   int id = sceNetAdhocPtpListen(self, PTP_PORT, 0x8000, 200000, 5, 4, 0);
   int n;

   say("listen ", id > 0);
   for (n = 0; n < CONSOLES - 1; n++)
   {
      u8  from[6];
      u16 port;
      int s = sceNetAdhocPtpAccept(id, from, &port, 10000000, 0), len, ok = 1;
      u32 at = 0;

      if (s < 0)
      {
         say("accept ", s);
         break;
      }
      while (at < STREAM)
      {
         len = 3000;
         if (sceNetAdhocPtpRecv(s, data, &len, 5000000, 0) < 0 || len <= 0)
            break;
         ok &= right(from[5], at, len);
         at += (u32)len;
      }
      put("stream from ");
      number(from[5]);
      put(ok ? " right " : " wrong ");
      say("", (int)at);
      len = 4;
      memcpy(data, &at, 4);
      sceNetAdhocPtpSend(s, data, &len, 5000000, 0);
      /* the other end closes it */
      len = 100;
      say("the end ", sceNetAdhocPtpRecv(s, data, &len, 5000000, 0) < 0);
      sceNetAdhocPtpClose(s, 0);
   }
   sceNetAdhocPtpClose(id, 0);
}

static void stream(void)
{
   u8  host[6];
   int id, len, result = 0;
   u32 at = 0, answer = 0;

   memcpy(host, macs[0], 6);
   id      = sceNetAdhocPtpOpen(self, 0x300, host, PTP_PORT, 0x8000, 200000, 5, 0);
   result  = sceNetAdhocPtpConnect(id, 10000000, 0);
   say("connected ", result);
   while (result >= 0 && at < STREAM)
   {
      len = STREAM - at < 4096 ? (int)(STREAM - at) : 4096;
      fill(self[5], at, len);
      result = sceNetAdhocPtpSend(id, data, &len, 5000000, 0);
      if (result < 0)
         say("send ", result);
      else
         at += (u32)len;
   }
   len = 4;
   sceNetAdhocPtpRecv(id, &answer, &len, 10000000, 0);
   say("answer ", (int)answer);
   sceNetAdhocPtpClose(id, 0);
}

/* Matching: what the system tells, kept until the program gets to it */
enum { HELLO = 1, REQUEST, LEAVE, DENY, CANCEL, ACCEPT, ESTABLISHED, TIMEOUT, ERROR, BYE, DATA, DATA_ACK };

static volatile struct { int event, len; u8 mac[6], data[256]; } told[64];
static volatile u32 told_count;

void matching_event(int id, int event, const u8 *mac, int len, const u8 *opt)
{
   u32 at = told_count % 64;
   int i;

   (void)id;
   told[at].event = event;
   told[at].len   = len;
   for (i = 0; i < 6; i++)
      told[at].mac[i] = mac[i];
   for (i = 0; i < len && i < 256; i++)
      told[at].data[i] = opt[i];
   told_count++;
}

static void matching(void)
{
   static const u8 names[2][8] = { "welcome", "request" };
   const int host = self[5] == 1;
   int id, i, frame, asked = 0, up = 0, sent = 0, got = 0, acks = 0, gone = 0, size;
   u32 at = 0;
   u8  mac[6];

   say("matching ", sceNetAdhocMatchingInit(0x20000));
   id = sceNetAdhocMatchingCreate(host ? 1 : 2, CONSOLES, 0x400, 0x1000, 300000, 300000, 5, 300000, matching_called);
   say("matching id ", id);
   say("matching starts ", sceNetAdhocMatchingStart(id, 0x20, 0x1000, 0x20, 0x1000, host ? 8 : 0, names[0]));
   for (frame = 0; frame < 900 && gone < (host ? CONSOLES - 1 : 1); frame++)
   {
      sceDisplayWaitVblankStart();
      while (at != told_count)
      {
         int event = told[at % 64].event, len = told[at % 64].len;

         for (i = 0; i < 6; i++)
            mac[i] = told[at % 64].mac[i];
         for (i = 0; i < len && i < 256; i++)
            data[i] = told[at % 64].data[i];
         at++;
         if (event == HELLO)
         {
            /* it says so again and again */
            if (host || asked)
               continue;
            asked = 1;
            sceNetAdhocMatchingSelectTarget(id, mac, 8, names[1]);
         }
         if (event == REQUEST)
            sceNetAdhocMatchingSelectTarget(id, mac, 0, 0);
         up   += event == ESTABLISHED;
         acks += event == DATA_ACK;
         gone += event == BYE || event == LEAVE || event == TIMEOUT;
         got  += event == DATA;
         put("matching event ");
         number((u32)event);
         put(" from ");
         number(mac[5]);
         if (event == DATA)
            put(right(mac[5], 0, len) ? " right" : " wrong");
         else if (len == 8)
         {
            put(" ");
            put((const char *)data);
         }
         say(" ", len);
      }
      if (host && up == CONSOLES - 1 && !sent)
      {
         sent = 1;
         fill(1, 0, 200);
         for (i = 2; i <= CONSOLES; i++)
         {
            memcpy(mac, macs[i - 1], 6);
            sceNetAdhocMatchingSendData(id, mac, 200, data);
         }
      }
      if (!host && got)
      {
         /* the other's answer first, and everybody's as well */
         for (i = 0; i < 30; i++)
            sceDisplayWaitVblankStart();
         size = sizeof(data);
         sceNetAdhocMatchingGetMembers(id, &size, data);
         say("members ", size / 12);
         break;
      }
   }
   if (host)
      say("answers ", acks);
   say("matching stops ", sceNetAdhocMatchingStop(id));
   say("matching goes ", sceNetAdhocMatchingDelete(id));
   sceNetAdhocMatchingTerm();
}

/* GameMode: everyone writes an area of its own, and reads the others' */
static void gamemode(void)
{
   static u32 master[16], replica[CONSOLES][16];
   u32 info[4 + 2 + 16 * 2], last[CONSOLES], late[CONSOLES], seen[CONSOLES];
   int id[CONSOLES], i, j, frame, whole = 1;

   for (i = 0; i < CONSOLES; i++)
      last[i] = late[i] = seen[i] = 0;
   if (self[5] == 1)
      say("gamemode ", sceNetAdhocctlCreateEnterGameMode("GAME", 1, CONSOLES, macs, 10000000, 0));
   else
   {
      /* the host first */
      for (i = 0; i < 30; i++)
         sceDisplayWaitVblankStart();
      say("gamemode ", sceNetAdhocctlJoinEnterGameMode("GAME", macs[0], 10000000, 0));
   }
   for (i = 0; i < 900 && state() != GAMEMODE; i++)
      sceDisplayWaitVblankStart();
   say("state ", state());
   memset(info, 0, sizeof(info));
   sceNetAdhocctlGetGameModeInfo(info);
   put("in it");
   for (i = 0; i < CONSOLES; i++)
      say(" ", ((u8 *)&info[1])[i * 6 + 5]);
   for (i = 0; i < 16; i++)
      master[i] = 0;
   say("master ", sceNetAdhocGameModeCreateMaster(master, sizeof(master)));
   for (i = 0; i < CONSOLES; i++)
      if (i + 1 != self[5])
      {
         id[i] = sceNetAdhocGameModeCreateReplica(macs[i], replica[i], sizeof(replica[i]));
         say("replica ", id[i]);
      }
   for (frame = 1; frame <= ROUNDS; frame++)
   {
      for (i = 0; i < 16; i++)
         master[i] = (u32)frame * 16 + (u32)i + ((u32)self[5] << 24);
      sceNetAdhocGameModeUpdateMaster();
      sceDisplayWaitVblankStart();
      for (i = 0; i < CONSOLES; i++)
      {
         u32 now;

         if (i + 1 == self[5])
            continue;
         sceNetAdhocGameModeUpdateReplica(id[i], 0);
         now = (replica[i][0] & 0xFFFFFF) / 16;
         if (!now)
            continue;
         for (j = 0; j < 16; j++)
            whole &= replica[i][j] == now * 16 + (u32)j + ((u32)(i + 1) << 24);
         whole   &= now >= last[i];
         seen[i] += now != last[i];
         last[i]  = now;
         if (frame > 30 && now < (u32)frame && (u32)frame - now > late[i])
            late[i] = (u32)frame - now;
      }
   }
   for (i = 0; i < CONSOLES; i++)
   {
      if (i + 1 == self[5])
         continue;
      put("area of ");
      number((u32)i + 1);
      put(whole ? " right, seen " : " wrong, seen ");
      number(seen[i]);
      say(" late ", (int)late[i]);
   }
   for (i = 0; i < 30; i++)
      sceDisplayWaitVblankStart();
   for (i = 0; i < CONSOLES; i++)
      if (i + 1 != self[5])
         sceNetAdhocGameModeDeleteReplica(id[i]);
   sceNetAdhocGameModeDeleteMaster();
   say("gamemode ends ", sceNetAdhocctlExitGameMode());
}

int start(void)
{
   int i;

   while (!sceWlanGetSwitchState())
      sceDisplayWaitVblankStart();
   sceNetInit(0x20000, 0x20, 0x1000, 0x20, 0x1000);
   say("init ", sceNetAdhocInit());
   say("ctl ", sceNetAdhocctlInit(0x2000, 0x20, &product));
   sceWlanGetEtherAddr(self);
   meet();
   datagrams();
   if (self[5] == 1)
      serve();
   else
      stream();
   for (i = 0; i < 30; i++)
      sceDisplayWaitVblankStart();
   matching();
   say("leave ", sceNetAdhocctlDisconnect());
   for (i = 0; i < 30; i++)
      sceDisplayWaitVblankStart();
   say("state ", state());
   gamemode();
   for (i = 0; i < 30; i++)
      sceDisplayWaitVblankStart();
   say("state ", state());
   sceNetAdhocctlTerm();
   sceNetAdhocTerm();
   sceNetTerm();
   put("done");
   line();
   for (;;)
      sceDisplayWaitVblankStart();
}
