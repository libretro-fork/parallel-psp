#pragma once

#include <vector>
#include <string>

#include <retro_atomic.h>
#include <queues/mpsc_stack.h>
#include <functional>
#include <string_view>

#include "Common/System/System.h"
#include "Common/File/Path.h"

class Path;

typedef std::function<void(std::string_view responseString, int responseValue)> RequestCallback;
typedef std::function<void(int responseValue)> RequestFailedCallback;

typedef int RequesterToken;

#define NO_REQUESTER_TOKEN -1
#define NON_EPHEMERAL_TOKEN -2

// Used on Android for file browsing requests and similar.
#define NO_ACTIVITY_AVAILABLE 1

// Platforms often have to process requests asynchronously, on wildly different threads,
// and then somehow pass a response back to the main thread (especially Android...)
// This acts as bridge and buffer.
// However - the actual request is performed on the current thread, it's the callbacks that are "made threadsafe"
// by running them on the main thread. So beware in your implementations!
class RequestManager {
public:
	// These requests are to be handled by platform implementations.
	// The callback you pass in will be called on the main thread later.
	// Params are at the end since it's the part most likely to recieve additions in the future,
	// now that we have both callbacks.
	// Pointers can be passed through param3 and param4 if needed, by casting.
	bool MakeSystemRequest(SystemRequestType type, RequesterToken token, RequestCallback callback, RequestFailedCallback failedCallback, std::string_view param1, std::string_view param2, int64_t param3, int64_t param4 = 0);

	// Called by the platform implementation, when it's finished with a request.
	void PostSystemSuccess(int requestId, std::string_view responseString, int responseValue = 0);
	void PostSystemFailure(int requestId, int responseValue = 0);

	// Unclear if we need this...
	void Clear();

	RequestManager();

private:
	// One outstanding request with callbacks. state holds the request id while it waits,
	// so a response claims its slot with one CAS on the id itself.
	enum : int { SLOT_FREE = 0, SLOT_FILLING = -1, SLOT_POSTING = -2, SLOT_POSTED = -3 };
	struct Slot;
	struct SlotLink {
		mpsc_stack_node_t node;  // first, so a node pointer is a link pointer
		Slot *self;
	};
	struct Slot {
		SlotLink link;
		retro_atomic_int_t state;
		retro_atomic_int_t forgotten;
		RequestCallback callback;
		RequestFailedCallback failedCallback;
		RequesterToken token;
		bool success;
		std::string responseString;
		int responseValue;
	};
	enum { MAX_PENDING = 64 };

	void Post(int requestId, bool success, std::string_view responseString, int responseValue);
	void Release(Slot *slot);

	Slot slots_[MAX_PENDING];
	mpsc_stack_t responses_;  // posted slots, drained by ProcessRequests()

	// Let's start at 10 to get a recognizably valid ID in logs.
	retro_atomic_int_t idCounter_;
	retro_atomic_int_t tokenGen_;
};

const char *RequestTypeAsString(SystemRequestType type);

extern RequestManager g_requestManager;

// Wrappers for easy requests.
// NOTE: Semantics have changed - this no longer calls the callback on cancellation, instead you
// can specify a different callback for that.
inline void System_InputBoxGetString(RequesterToken token, std::string_view title, std::string_view defaultValue, bool passwordMasking, RequestCallback callback, RequestFailedCallback failedCallback = nullptr) {
	g_requestManager.MakeSystemRequest(SystemRequestType::INPUT_TEXT_MODAL, token, callback, failedCallback, title, defaultValue, passwordMasking ? 1 : 0);
}

enum class BrowseFileType {
	BOOTABLE,
	SAVE_STATE,
	IMAGE,
	INI,
	DB,
	SOUND_EFFECT,
	ZIP,
	SYMBOL_MAP,
	SYMBOL_MAP_NOCASH,
	ATRAC3,
	ANY,
};

inline void System_CameraCommand(std::string_view command) {
	g_requestManager.MakeSystemRequest(SystemRequestType::CAMERA_COMMAND, NO_REQUESTER_TOKEN, nullptr, nullptr, command, "", 0);
}

inline void System_GPSCommand(std::string_view command) {
	g_requestManager.MakeSystemRequest(SystemRequestType::GPS_COMMAND, NO_REQUESTER_TOKEN, nullptr, nullptr, command, "", 0);
}

inline void System_InfraredCommand(std::string_view command) {
	g_requestManager.MakeSystemRequest(SystemRequestType::INFRARED_COMMAND, NO_REQUESTER_TOKEN, nullptr, nullptr, command, "", 0);
}

inline void System_MicrophoneCommand(std::string_view command) {
	g_requestManager.MakeSystemRequest(SystemRequestType::MICROPHONE_COMMAND, NO_REQUESTER_TOKEN, nullptr, nullptr, command, "", 0);
}

inline void System_SetWindowTitle(std::string_view param) {
	g_requestManager.MakeSystemRequest(SystemRequestType::SET_WINDOW_TITLE, NO_REQUESTER_TOKEN, nullptr, nullptr, param, "", 0);
}



void System_ShowFileInFolder(const Path &path);
