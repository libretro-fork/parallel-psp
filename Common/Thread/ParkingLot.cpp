#include "Common/Thread/Parking.h"
#include "Common/Thread/ParkingLot.h"

static constexpr int PARKING_SHARDS = 64;

namespace {

struct ParkingLotShards {
	retro_eventcount_t ec[PARKING_SHARDS];
	ParkingLotShards() {
		for (int i = 0; i < PARKING_SHARDS; i++)
			retro_eventcount_init(&ec[i]);
	}
	~ParkingLotShards() {
		for (int i = 0; i < PARKING_SHARDS; i++)
			retro_eventcount_free(&ec[i]);
	}
};

// Function-local so it exists before any static constructor that might wait.
ParkingLotShards &Shards() {
	static ParkingLotShards shards;
	return shards;
}

}  // namespace

retro_eventcount_t *ParkingLotFor(const void *addr) {
	uintptr_t h = (uintptr_t)addr;
	h ^= h >> 17;
	h *= (uintptr_t)0x9E3779B97F4A7C15ULL;
	h ^= h >> 29;
	return &Shards().ec[h & (PARKING_SHARDS - 1)];
}

void parking_notify(const void *address) {
	ParkingLotNotify(address);
}

void parking_wait(const void *address, parking_done_t done, void *arg) {
	ParkingLotWait(address, [done, arg] { return done(arg); });
}

void parking_wait_for_zero(retro_atomic_int_t *value) {
	ParkingLotWait(value, [value] { return retro_atomic_load_acquire_int(value) == 0; });
}
