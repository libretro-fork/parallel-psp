/* Copyright (c) 2012- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceHprm.h"

static u32 sceHprmPeekCurrentKey(u32 keyAddress) {
	WriteOrException_U32(0, keyAddress);
	return hleLogDebug(LOG_HLE, 0);
}

/* TODO: Might make sense to reflect the headphone status of the host here,
 * if the games adjust their sound. */
static u32 sceHprmIsHeadphoneExist(void) {
	return hleLogDebug(LOG_HLE, 0);
}

static u32 sceHprmIsMicrophoneExist(void) {
	return hleLogDebug(LOG_HLE, 0);
}

static u32 sceHprmIsRemoteExist(void) {
	return hleLogDebug(LOG_HLE, 0);
}

static u32 sceHprmRegisterCallback(void) {
	return hleLogError(LOG_HLE, 0, "UNIMPL");
}

static u32 sceHprmUnregisterCallback(void) {
	return hleLogError(LOG_HLE, 0, "UNIMPL");
}

static u32 sceHprmPeekLatch(u32 latchAddr) {
	return hleLogDebug(LOG_HLE,0, "latchAddr %08x", latchAddr);
}

static u32 sceHprmReadLatch(u32 latchAddr) {
	int i;
	/* Real hardware/JPCSP: 4 x u32 output struct, dummied out to all-zero (nothing held/pressed). */
	for (i = 0; i < 4; i++)
		WriteOrException_U32(0, latchAddr + i * 4);
	return hleLogDebug(LOG_HLE, 0, "latchAddr %08x", latchAddr);
}

HLE_WRAP1(HLE_RET, sceHprmPeekCurrentKey, N)
HLE_WRAP0(HLE_RET, sceHprmIsRemoteExist)
HLE_WRAP0(HLE_RET, sceHprmIsHeadphoneExist)
HLE_WRAP0(HLE_RET, sceHprmIsMicrophoneExist)
HLE_WRAP0(HLE_RET, sceHprmRegisterCallback)
HLE_WRAP0(HLE_RET, sceHprmUnregisterCallback)
HLE_WRAP1(HLE_RET, sceHprmPeekLatch, N)
HLE_WRAP1(HLE_RET, sceHprmReadLatch, N)

static const HLEFunction sceHprm[] = {
	{0x089FDFA4, NULL, "sceHprm_089fdfa4", '?', ""},
	{0x1910B327, &Wrap_sceHprmPeekCurrentKey, "sceHprmPeekCurrentKey", 'x', "x"},
	{0x208DB1BD, &Wrap_sceHprmIsRemoteExist, "sceHprmIsRemoteExist", 'x', ""},
	{0x7E69EDA4, &Wrap_sceHprmIsHeadphoneExist, "sceHprmIsHeadphoneExist", 'x', ""},
	{0x219C58F1, &Wrap_sceHprmIsMicrophoneExist, "sceHprmIsMicrophoneExist", 'x', ""},
	{0xC7154136, &Wrap_sceHprmRegisterCallback, "sceHprmRegisterCallback", 'x', ""},
	{0xFD7DE6CD, &Wrap_sceHprmUnregisterCallback,"sceHprmUnregisterCallback", 'x', ""},
	{0x444ED0B7, NULL, "sceHprmUnregitserCallback", '?', ""}, /* Typo. */
	{0x2BCEC83E, &Wrap_sceHprmPeekLatch, "sceHprmPeekLatch", 'x', "x"},
	{0x40D2F9F0, &Wrap_sceHprmReadLatch, "sceHprmReadLatch", 'x', "x"},
};

void Register_sceHprm(void)
{
	RegisterHLEModule("sceHprm", ARRAY_SIZE(sceHprm), sceHprm);
}

/* Kernel-mode variant library used by VSH modules (e.g. vshbridge). NID 0xE9B776BE is the
 * firmware 6.60+ alias of sceHprmReadLatch, listed as nid=0xE9B776BE version=660 alongside the
 * 0x40D2F9F0 version=150 NID in JPCSP's sceHprm.java - both resolve to the same function there. */
static u32 sceHprm_driver_DC895B2B(void) {
	return hleLogWarning(LOG_sceMisc, 0, "UNIMPL");
}

HLE_WRAP0(HLE_RET, sceHprm_driver_DC895B2B)

static const HLEFunction sceHprm_driver[] = {
	{0xE9B776BE, &Wrap_sceHprmReadLatch, "sceHprmReadLatch", 'x', "x"},
	/* Purpose unknown - JPCSP names it after its NID too, and returns 0. Present so the VSH's
	 * one startup call resolves instead of trapping. */
	{0xDC895B2B, &Wrap_sceHprm_driver_DC895B2B, "sceHprm_driver_DC895B2B", 'x', ""},
	/* Older firmwares number these two differently. Same functions - matched by address against
	 * the same module's user-mode sceHprm exports (sceHprmReadLatch is sceHprm/0x40D2F9F0 in
	 * every build). The VSH calls ReadLatch once a frame, so without these an older firmware's
	 * XMB spends the whole boot trapping on an unresolved import.
	 * NOTE: new entries go at the end - the syscall opcode in a savestate is an index into this array. */
	{0xA3A87975, &Wrap_sceHprmReadLatch, "sceHprmReadLatch", 'x', "x"}, /* 6.31 - 6.39 */
	{0x5FC5E53B, &Wrap_sceHprmReadLatch, "sceHprmReadLatch", 'x', "x"}, /* 6.00 - 6.20 */
	{0x748FC3C8, &Wrap_sceHprm_driver_DC895B2B, "sceHprm_driver_DC895B2B", 'x', ""}, /* 6.31 - 6.39 */
	{0x605DEA7A, &Wrap_sceHprmReadLatch, "sceHprmReadLatch", 'x', "x"}, /* 5.03 - 5.55 */
	{0xA6E8D4F0, &Wrap_sceHprmReadLatch, "sceHprmReadLatch", 'x', "x"}, /* 3.95 - 4.05 */
	{0x8C728076, &Wrap_sceHprmReadLatch, "sceHprmReadLatch", 'x', "x"}, /* 3.72 - 3.90 */
	{0xF0AA1FB9, &Wrap_sceHprmReadLatch, "sceHprmReadLatch", 'x', "x"}, /* 3.71 */
	/* Same story as sceRtc_driver: 3.51 and older export it to kernel mode under the user-mode NID. */
	{0x40D2F9F0, &Wrap_sceHprmReadLatch, "sceHprmReadLatch", 'x', "x"}, /* 1.50 - 3.51 */
};

void Register_sceHprm_driver(void)
{
	RegisterHLEModule("sceHprm_driver", ARRAY_SIZE(sceHprm_driver), sceHprm_driver);
}
