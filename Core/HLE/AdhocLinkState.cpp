#include <cstddef>
#include <cstdlib>
#include <cstring>

#include "Common/Serialize/Serializer.h"
#include "Common/Serialize/SerializeDeque.h"
#include "Common/Serialize/SerializeFuncs.h"
#include "Common/Serialize/SerializeMap.h"
#include "Core/HLE/AdhocLinkState.h"
#include "Core/HLE/NetAdhocCommon.h"
#include "Core/HLE/adhoc_link.h"
#include "Core/HLE/proAdhoc.h"
#include "Core/HLE/sceNetAdhoc.h"
#include "Core/HLE/sceNetAdhocMatching.h"
#include "Core/MemMap.h"
#include "libretro/libretro_link.h"

extern std::map<u64, AdhocSocketRequest> adhocSocketRequests;
extern std::map<u64, AdhocSendTargets> sendTargetPeers;
extern std::deque<std::pair<u32, u32>> adhocctlEvents;
extern std::deque<MatchingArgs> matchingEvents;
extern bool netAdhocMatchingInited;
extern bool netAdhocInited;
extern bool netAdhocctlInited;
extern bool serverHasRelay;
extern bool relayDisabled;
extern SceNetAdhocctlScanInfo *newnetworks;
extern int netAdhocMatchingStarted;
extern int gameModeSocket;
extern int gameModeBuffSize;
extern u8 *gameModeBuffer;

// Bytes as they are: many of the structures are packed, so no references into them.
#define DO_BYTES(field) p.DoVoid((void *)&(field), (int)sizeof(field))

// A list of nodes that begin with their next pointer, without it, in order.
template <typename T>
static void DoList(PointerWrap &p, T *&list) {
	u32 count = 0;
	for (T *node = list; node; node = node->next)
		count++;
	Do(p, count);
	if (p.mode == p.MODE_READ)
		list = nullptr;
	T *last = nullptr;
	for (u32 i = 0; i < count && p.error != p.ERROR_FAILURE; i++) {
		T *node = last ? last->next : list;
		if (p.mode == p.MODE_READ) {
			node = (T *)calloc(1, sizeof(T));
			if (!node) {
				p.SetError(p.ERROR_FAILURE);
				return;
			}
			if (last)
				last->next = node;
			else
				list = node;
		}
		p.DoVoid((u8 *)node + sizeof(node->next), (int)(sizeof(T) - sizeof(node->next)));
		last = node;
	}
}

// A malloc'ed block, or null.
static void DoBlock(PointerWrap &p, u8 *&block, int size) {
	bool there = block != nullptr && size > 0;
	Do(p, there);
	if (p.mode == p.MODE_READ) {
		block = there && size > 0 ? (u8 *)malloc(size) : nullptr;
		if (there && !block) {
			p.SetError(p.ERROR_FAILURE);
			return;
		}
	}
	if (there)
		p.DoVoid(block, size);
}

// A pointer into the PSP's memory.
template <typename T>
static void DoGuestPointer(PointerWrap &p, T *&pointer) {
	u32 addr = pointer ? Memory::GetAddressFromHostPointerUnchecked(pointer) : 0;
	Do(p, addr);
	if (p.mode == p.MODE_READ)
		pointer = Memory::IsValidAddress(addr) ? (T *)Memory::GetPointerWriteUnchecked(addr) : nullptr;
}

static void DoLink(PointerWrap &p) {
	psplink_saved saved;
	psplink_save(&saved);
	DO_BYTES(saved);
	if (p.mode == p.MODE_READ)
		psplink_restore(&saved);
	void *data;
	size_t len;
	for (int part = 0; psplink_state(part, &data, &len); part++) {
		if (len)
			p.DoVoid(data, (int)len);
	}
	for (int part = 0; adhoclink_state(part, &data, &len); part++) {
		if (len)
			p.DoVoid(data, (int)len);
	}
}

static void DoSockets(PointerWrap &p) {
	for (int i = 0; i < MAX_SOCKET; i++) {
		bool used = adhocSockets[i] != nullptr;
		Do(p, used);
		if (!used)
			continue;
		if (p.mode == p.MODE_READ) {
			adhocSockets[i] = (AdhocSocket *)calloc(1, sizeof(AdhocSocket));
			if (!adhocSockets[i]) {
				p.SetError(p.ERROR_FAILURE);
				return;
			}
		}
		AdhocSocket *sock = adhocSockets[i];
		p.DoVoid(sock, (int)offsetof(AdhocSocket, postofficeHandle));
		int handle = adhoclink_socket_number(sock->postofficeHandle);
		int connecting = adhoclink_socket_number(sock->linkConnect);
		Do(p, handle);
		Do(p, connecting);
		if (p.mode == p.MODE_READ) {
			sock->postofficeHandle = adhoclink_socket(handle);
			sock->linkConnect = adhoclink_socket(connecting);
		}
	}
}

static void DoBlockedCalls(PointerWrap &p) {
	u32 count = (u32)adhocSocketRequests.size();
	Do(p, count);
	if (p.mode == p.MODE_READ)
		adhocSocketRequests.clear();
	auto it = adhocSocketRequests.begin();
	for (u32 i = 0; i < count && p.error != p.ERROR_FAILURE; i++) {
		u64 key = p.mode == p.MODE_READ ? 0 : it->first;
		AdhocSocketRequest req = p.mode == p.MODE_READ ? AdhocSocketRequest{} : it->second;
		Do(p, key);
		Do(p, req.type);
		Do(p, req.id);
		DoGuestPointer(p, req.buffer);
		DoGuestPointer(p, req.length);
		Do(p, req.timeout);
		Do(p, req.startTime);
		DoGuestPointer(p, req.remoteMAC);
		DoGuestPointer(p, req.remotePort);
		if (p.mode == p.MODE_READ)
			adhocSocketRequests[key] = req;
		else
			++it;
	}

	count = (u32)sendTargetPeers.size();
	Do(p, count);
	if (p.mode == p.MODE_READ)
		sendTargetPeers.clear();
	auto target = sendTargetPeers.begin();
	for (u32 i = 0; i < count && p.error != p.ERROR_FAILURE; i++) {
		u64 key = p.mode == p.MODE_READ ? 0 : target->first;
		AdhocSendTargets targets{};
		if (p.mode != p.MODE_READ)
			targets = target->second;
		Do(p, key);
		Do(p, targets.length);
		Do(p, targets.isBroadcast);
		u32 peers = (u32)targets.peers.size();
		Do(p, peers);
		for (u32 j = 0; j < peers && p.error != p.ERROR_FAILURE; j++) {
			AdhocSendTarget peer{};
			if (p.mode != p.MODE_READ)
				peer = targets.peers[j];
			Do(p, peer.ip);
			Do(p, peer.port);
			Do(p, peer.portOffset);
			DO_BYTES(peer.mac);
			if (p.mode == p.MODE_READ)
				targets.peers.push_back(peer);
		}
		if (p.mode == p.MODE_READ)
			sendTargetPeers[key] = targets;
		else
			++target;
	}
}

static void DoMacs(PointerWrap &p, std::vector<SceNetEtherAddr> &macs) {
	u32 count = (u32)macs.size();
	Do(p, count);
	if (p.mode == p.MODE_READ)
		macs.clear();
	for (u32 i = 0; i < count && p.error != p.ERROR_FAILURE; i++) {
		SceNetEtherAddr mac{};
		if (p.mode != p.MODE_READ)
			mac = macs[i];
		DO_BYTES(mac);
		if (p.mode == p.MODE_READ)
			macs.push_back(mac);
	}
}

static void DoPorts(PointerWrap &p, std::map<SceNetEtherAddr, u16_le> &ports) {
	u32 count = (u32)ports.size();
	Do(p, count);
	if (p.mode == p.MODE_READ)
		ports.clear();
	auto it = ports.begin();
	for (u32 i = 0; i < count && p.error != p.ERROR_FAILURE; i++) {
		SceNetEtherAddr mac{};
		u16_le port = 0;
		if (p.mode != p.MODE_READ) {
			mac = it->first;
			port = it->second;
			++it;
		}
		DO_BYTES(mac);
		DO_BYTES(port);
		if (p.mode == p.MODE_READ)
			ports[mac] = port;
	}
}

static void DoGameModeArea(PointerWrap &p, GameModeArea &area) {
	p.DoVoid(&area, (int)offsetof(GameModeArea, data));
	u8 *data = area.data;
	DoBlock(p, data, area.size);
	area.data = data;
}

static void DoGameMode(PointerWrap &p) {
	Do(p, adhocctlCurrentMode);
	Do(p, gameModeSocket);
	Do(p, gameModeBuffSize);
	// What is in it is read and used up within one call.
	bool buffer = gameModeBuffer != nullptr;
	Do(p, buffer);
	if (p.mode == p.MODE_READ)
		gameModeBuffer = buffer && gameModeBuffSize > 0 ? (u8 *)calloc(1, gameModeBuffSize) : nullptr;
	DoGameModeArea(p, masterGameModeArea);
	u32 count = (u32)replicaGameModeAreas.size();
	Do(p, count);
	for (u32 i = 0; i < count && p.error != p.ERROR_FAILURE; i++) {
		if (p.mode == p.MODE_READ)
			replicaGameModeAreas.push_back(GameModeArea{});
		DoGameModeArea(p, replicaGameModeAreas[i]);
	}
	DoMacs(p, requiredGameModeMacs);
	DoMacs(p, gameModeMacs);
	DoPorts(p, gameModePeerPorts);
}

static void FreeMessages(ThreadMessage *msg) {
	while (msg) {
		ThreadMessage *next = msg->next;
		free(msg);
		msg = next;
	}
}

static void DoMessages(PointerWrap &p, ThreadMessage *&list) {
	u32 count = 0;
	for (ThreadMessage *msg = list; msg; msg = msg->next)
		count++;
	Do(p, count);
	ThreadMessage **link = &list;
	if (p.mode == p.MODE_READ)
		list = nullptr;
	for (u32 i = 0; i < count && p.error != p.ERROR_FAILURE; i++) {
		int optlen = p.mode == p.MODE_READ ? 0 : (int)(*link)->optlen;
		Do(p, optlen);
		if (p.mode == p.MODE_READ) {
			*link = optlen < 0 ? nullptr : (ThreadMessage *)calloc(1, sizeof(ThreadMessage) + optlen);
			if (!*link) {
				p.SetError(p.ERROR_FAILURE);
				return;
			}
			(*link)->optlen = optlen;
		}
		ThreadMessage *msg = *link;
		DO_BYTES(msg->opcode);
		DO_BYTES(msg->mac);
		if (optlen > 0)
			p.DoVoid(msg + 1, optlen);
		link = &msg->next;
	}
}

static void FreeContexts() {
	while (contexts) {
		SceNetAdhocMatchingContext *context = contexts;
		contexts = context->next;
		while (context->peerlist) {
			auto next = context->peerlist->next;
			free(context->peerlist);
			context->peerlist = next;
		}
		FreeMessages(context->event_stack);
		FreeMessages(context->input_stack);
		delete context->peerPort;
		free(context->rxbuf);
		free(context->hello);
		delete context;
	}
}

static void DoContext(PointerWrap &p, SceNetAdhocMatchingContext *c) {
	DO_BYTES(c->id);
	DO_BYTES(c->mode);
	DO_BYTES(c->running);
	DO_BYTES(c->maxpeers);
	DoList(p, c->peerlist);
	bool ports = c->peerPort != nullptr;
	Do(p, ports);
	if (ports) {
		if (p.mode == p.MODE_READ)
			c->peerPort = new std::map<SceNetEtherAddr, u16_le>();
		DoPorts(p, *c->peerPort);
	}
	DO_BYTES(c->mac);
	DO_BYTES(c->port);
	DO_BYTES(c->socket);
	DO_BYTES(c->rxbuflen);
	DoBlock(p, c->rxbuf, c->rxbuflen);
	DO_BYTES(c->hello_int);
	DO_BYTES(c->keepalive_int);
	DO_BYTES(c->resend_int);
	DO_BYTES(c->resendcounter);
	DO_BYTES(c->keepalivecounter);
	DO_BYTES(c->handler);
	DO_BYTES(c->handlerArgs);
	DO_BYTES(c->hellolen);
	DO_BYTES(c->helloAddr);
	DoBlock(p, c->hello, c->hellolen);
	DO_BYTES(c->timeout);
	Do(p, c->matching_thid);
	Do(p, c->eventRunning);
	Do(p, c->IsMatchingInCB);
	Do(p, c->inputRunning);
	DO_BYTES(c->inputLastPing);
	DO_BYTES(c->inputLastHello);
	DoMessages(p, c->event_stack);
	DoMessages(p, c->input_stack);
}

static void DoMatching(PointerWrap &p) {
	Do(p, netAdhocMatchingInited);
	Do(p, netAdhocMatchingStarted);
	Do(p, matchingEvents);
	u32 count = 0;
	for (SceNetAdhocMatchingContext *context = contexts; context; context = context->next)
		count++;
	Do(p, count);
	SceNetAdhocMatchingContext **link = &contexts;
	if (p.mode == p.MODE_READ)
		contexts = nullptr;
	for (u32 i = 0; i < count && p.error != p.ERROR_FAILURE; i++) {
		if (p.mode == p.MODE_READ) {
			*link = new SceNetAdhocMatchingContext();
		}
		DoContext(p, *link);
		link = &(*link)->next;
	}
}

// Whatever a state holds of the above, let go of. The link's sockets are not told.
static void Forget() {
	for (int i = 0; i < MAX_SOCKET; i++) {
		free(adhocSockets[i]);
		adhocSockets[i] = nullptr;
	}
	adhoclink_reset();
	adhocSocketRequests.clear();
	sendTargetPeers.clear();
	int32_t count = 0;
	freeFriendsRecursive(friends, &count);
	friends = nullptr;
	if (newnetworks != networks)
		freeGroupsRecursive(newnetworks);
	freeGroupsRecursive(networks);
	networks = nullptr;
	newnetworks = nullptr;
	deleteAllGMB();
	FreeContexts();
	matchingEvents.clear();
	adhocctlEvents.clear();
}

void DoAdhocLinkState(PointerWrap &p, bool netInited, bool ctlInited) {
	const bool reading = p.mode == p.MODE_READ;
	const bool matchingInited = netAdhocMatchingInited;
	const int matchingStarted = netAdhocMatchingStarted;
	if (reading)
		Forget();

	DoLink(p);
	DoSockets(p);
	DoBlockedCalls(p);
	DoList(p, friends);
	DoList(p, networks);
	bool scanning = newnetworks != nullptr && newnetworks != networks;
	Do(p, scanning);
	if (scanning)
		DoList(p, newnetworks);
	u32 events = (u32)adhocctlEvents.size();
	Do(p, events);
	if (reading)
		adhocctlEvents.clear();
	for (u32 i = 0; i < events && p.error != p.ERROR_FAILURE; i++) {
		std::pair<u32, u32> event{};
		if (!reading)
			event = adhocctlEvents[i];
		Do(p, event.first);
		Do(p, event.second);
		if (reading)
			adhocctlEvents.push_back(event);
	}
	DO_BYTES(parameter);
	DO_BYTES(product_code);
	Do(p, adhocctlStartTime);
	Do(p, isAdhocctlNeedLogin);
	Do(p, g_adhocServerConnected);
	Do(p, g_adhocServerLoginFailed);
	Do(p, IsAdhocctlInCB);
	DoGameMode(p);
	DoMatching(p);

	if (!reading)
		return;
	if (!adhocOverLink || p.error == p.ERROR_FAILURE) {
		Forget();
		adhocctlCurrentMode = ADHOCCTL_MODE_NONE;
		isAdhocctlNeedLogin = false;
		g_adhocServerConnected = false;
		netAdhocMatchingInited = matchingInited;
		netAdhocMatchingStarted = matchingStarted;
		return;
	}
	netAdhocInited = netInited;
	netAdhocctlInited = ctlInited;
	retro_atomic_store_release_int(&friendFinderRunning, ctlInited ? 1 : 0);
	serverHasRelay = true;
	relayDisabled = false;
	portOffset = 0;
}
