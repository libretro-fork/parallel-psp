#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceChkreg.h"

static int sceChkregCheckRegion(int unknown1, int unknown2) {
	/* region is correct. */
	return hleLogWarning(LOG_sceMisc, 1);
}

/* uofw: s32 sceChkregGetPsFlags(u8 *pPsFlags, s32 index) */
static int sceChkregGetPsFlags(u32 pPsFlags, int index) {
	if (IsValid4AlignedAddress(pPsFlags)) {
		WriteUnchecked_U32(1, pPsFlags);
	}
	return hleLogWarning(LOG_sceMisc, 0);
}

int sceChkregGetPspModel(void) {
	/* Has no parameters */
	return hleLogWarning(LOG_sceMisc, 1);
}

int sceChkregGetPsCode(u32 ptr) {
	static const u8 values[8] = {1, 0, 5, 0, 1, 0, 1, 0};
	if (IsValidRange(ptr, 8)) {
		MemcpyToGuestUnchecked(ptr, values, 8);
	}

	return hleLogWarning(LOG_sceMisc, 0);
}

HLE_WRAP2(HLE_RET, sceChkregCheckRegion, N, N)
HLE_WRAP1(HLE_RET, sceChkregGetPsCode, N)
HLE_WRAP2(HLE_RET, sceChkregGetPsFlags, N, N)
HLE_WRAP0(HLE_RET, sceChkregGetPspModel)

static const HLEFunction sceChkreg[] = {
	{0x54495B19, &Wrap_sceChkregCheckRegion, "sceChkregCheckRegion", 'i', "ii"},
	{0x59F8491D, &Wrap_sceChkregGetPsCode, "sceChkregGetPsCode", 'i', "x"},
	{0x6894A027, &Wrap_sceChkregGetPsFlags, "sceChkregGetPsFlags", 'i', "xi"},
	{0x7939C851, &Wrap_sceChkregGetPspModel, "sceChkregGetPspModel", 'i', ""},
};

void Register_sceChkreg(void) {
	RegisterHLEModule("sceChkreg_driver", ARRAY_SIZE(sceChkreg), sceChkreg);
}
