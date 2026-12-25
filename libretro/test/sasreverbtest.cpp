// SAS reverb across a savestate: a reverb loaded from another's state goes on exactly as that
// one would, for every preset, and one that only had its preset set does not.
#include <cstdio>
#include <cstring>
#include <vector>

#include "Common/Serialize/Serializer.h"
#include "Core/HW/SasAudio.h"
#include "Core/HW/SasReverb.h"

static const int GRAIN = 256;  // input samples a channel at 22 kHz, as SasInstance feeds it
static int failures;

static void Feed(sas_reverb_t &r, int grain, int16_t *out) {
	int16_t in[GRAIN * 2];
	for (int i = 0; i < GRAIN * 2; i++) {
		// A burst, then silence: what follows the burst is the reverb tail alone.
		in[i] = grain < 4 ? (int16_t)(((i * 7919 + grain * 104729) & 0x3FFF) - 0x2000) : 0;
	}
	sas_reverb_process(&r, out, in, GRAIN, 0x8000, 0x8000, 1.0f);
}

static std::vector<u8> Save(sas_reverb_t &r) {
	u8 *ptr = nullptr;
	PointerWrap measure(&ptr, PointerWrap::MODE_MEASURE);
	sas_reverb_do_state(&measure, &r);
	std::vector<u8> buf(measure.Offset());
	ptr = buf.data();
	PointerWrap write(&ptr, PointerWrap::MODE_WRITE);
	sas_reverb_do_state(&write, &r);
	return buf;
}

static void Preset(int preset) {
	static sas_reverb_t a, b, fresh;
	sas_reverb_init(&a);
	sas_reverb_init(&b);
	sas_reverb_init(&fresh);
	sas_reverb_set_preset(&a, preset);
	sas_reverb_set_params(&a, 40, 90);
	int16_t outA[GRAIN * 4], outB[GRAIN * 4];
	for (int g = 0; g < 6; g++)
		Feed(a, g, outA);
	std::vector<u8> state = Save(a);

	sas_reverb_set_preset(&b, preset);
	sas_reverb_set_params(&b, 40, 90);
	u8 *ptr = state.data();
	PointerWrap read(&ptr, PointerWrap::MODE_READ);
	read.SetReadEnd(state.data() + state.size());
	sas_reverb_do_state(&read, &b);
	if (read.Failed()) {
		printf("FAIL: preset %d: load refused\n", preset);
		failures++;
		return;
	}
	sas_reverb_set_preset(&fresh, preset);
	sas_reverb_set_params(&fresh, 40, 90);

	bool freshDiffers = false;
	for (int g = 6; g < 40; g++) {
		int16_t outFresh[GRAIN * 4];
		Feed(a, g, outA);
		Feed(b, g, outB);
		Feed(fresh, g, outFresh);
		if (memcmp(outA, outB, sizeof(outA)) != 0) {
			printf("FAIL: preset %d (%s): grain %d differs after a load\n", preset, sas_reverb_preset_name(preset), g);
			failures++;
			return;
		}
		if (memcmp(outA, outFresh, sizeof(outA)) != 0)
			freshDiffers = true;
	}
	if (!freshDiffers) {
		printf("FAIL: preset %d (%s): the tail does not depend on the history\n", preset, sas_reverb_preset_name(preset));
		failures++;
	}
}

int main() {
	for (int preset = PSP_SAS_EFFECT_TYPE_ROOM; preset <= PSP_SAS_EFFECT_TYPE_MAX; preset++)
		Preset(preset);

	// A state from another preset does not fit.
	static sas_reverb_t hall, room;
	sas_reverb_init(&hall);
	sas_reverb_init(&room);
	sas_reverb_set_preset(&hall, PSP_SAS_EFFECT_TYPE_HALL);
	sas_reverb_set_preset(&room, PSP_SAS_EFFECT_TYPE_ROOM);
	std::vector<u8> state = Save(hall);
	u8 *ptr = state.data();
	PointerWrap read(&ptr, PointerWrap::MODE_READ);
	read.SetReadEnd(state.data() + state.size());
	sas_reverb_do_state(&read, &room);
	if (!read.Failed()) {
		printf("FAIL: a hall state loaded into a room reverb\n");
		failures++;
	}

	if (failures)
		return 1;
	printf("sasreverbtest: every preset carries its tail across a load\n");
	return 0;
}
