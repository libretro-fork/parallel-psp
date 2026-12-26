#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>

#include "Common/Serialize/Serializer.h"
#include "Common/Serialize/SerializeFuncs.h"
#include "Common/Serialize/SerializeMap.h"
#include "Core/HLE/AdhocLinkState.h"
#include "Core/HLE/GameMode.h"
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
extern bool relayDisabled;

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

static void DoGameMode(PointerWrap &p) {
	Do(p, adhocctlCurrentMode);
	Do(p, gameModeSocket);
	Do(p, gameModeBuffSize);
	// What is in it is read and used up within one call.
	bool buffer = gameModeBuffer != nullptr;
	Do(p, buffer);
	if (p.mode == p.MODE_READ)
		gameModeBuffer = buffer && gameModeBuffSize > 0 ? (u8 *)calloc(1, gameModeBuffSize) : nullptr;
	gamemode_do_state(&p);
}

static void Forget() {
	for (int i = 0; i < MAX_SOCKET; i++) {
		free(adhocSockets[i]);
		adhocSockets[i] = nullptr;
	}
	adhoclink_reset();
	adhocSocketRequests.clear();
	sendTargetPeers.clear();
	friends_free();
	networks_free(true);
	deleteAllGMB();
	matching_forget();
	adhocctlEvents.clear();
}

void DoAdhocLinkState(PointerWrap &p, bool netInited, bool ctlInited) {
	const bool reading = p.mode == p.MODE_READ;
	if (reading)
		Forget();

	DoLink(p);
	DoSockets(p);
	DoBlockedCalls(p);
	DoList(p, friends);
	DoList(p, networks);
	bool scanning = newnetworks != nullptr;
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
	int unused = 0;
	Do(p, unused);
	DoGameMode(p);
	matching_state_link(&p);

	if (!reading)
		return;
	if (!adhocOverLink || p.error == p.ERROR_FAILURE) {
		Forget();
		adhocctlCurrentMode = ADHOCCTL_MODE_NONE;
		isAdhocctlNeedLogin = false;
		g_adhocServerConnected = false;
		matching_state_undo();
		return;
	}
	netAdhocInited = netInited;
	netAdhocctlInited = ctlInited;
	FriendFinderSetRunning(ctlInited);
	serverHasRelay = true;
	relayDisabled = false;
	portOffset = 0;
}
