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
#include "Core/HLE/sceImpose.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/SystemParam.h"

/* sceImpose handles overlays like low-battery icons, and some other popup/UI related things. */

#define PSP_UMD_POPUP_DISABLE 0
#define PSP_UMD_POPUP_ENABLE 1

#define	PSP_IMPOSE_BATTICON_NONE    0x80000000
#define	PSP_IMPOSE_BATTICON_VISIBLE 0x00000000
#define	PSP_IMPOSE_BATTICON_BLINK   0x00000001

static u32 language = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
static u32 buttonValue = PSP_SYSTEMPARAM_BUTTON_CIRCLE;
static u32 umdPopup = PSP_UMD_POPUP_DISABLE;
static u32 backlightOffTime;
/* See sceImposeChanges, further down. */
static u32 imposeChanges;
static u32 imposeAvls;

void __ImposeInit(void) {
	language = GetPSPLanguage();
	if (psp_compat_flags()->EnglishOrJapaneseOnly) {
		if (language != PSP_SYSTEMPARAM_LANGUAGE_ENGLISH && language != PSP_SYSTEMPARAM_LANGUAGE_JAPANESE) {
			language = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
		}
	}
	buttonValue = psp_compat_flags()->ForceCircleButtonConfirm ? PSP_SYSTEMPARAM_BUTTON_CIRCLE : config_button_preference();
	umdPopup = PSP_UMD_POPUP_DISABLE;
	backlightOffTime = 0;
	imposeChanges = 0;
	imposeAvls = 0;
}

void __ImposeDoState(PointerWrap *p) {
	const int s = state_section(p, "sceImpose", 1, 2);
	if (!s)
		return;

	STATE_DO(p, language);
	STATE_DO(p, buttonValue);
	STATE_DO(p, umdPopup);
	STATE_DO(p, backlightOffTime);
	if (s >= 2) {
		STATE_DO(p, imposeChanges);
		STATE_DO(p, imposeAvls);
	} else if (state_loading(p)) {
		imposeChanges = 0;
		imposeAvls = 0;
	}

	state_section_end(p, "sceImpose");
}

static u32 sceImposeGetBatteryIconStatus(u32 chargingPtr, u32 iconStatusPtr)
{
	/* The first output is a plain "is it charging" boolean, not a BATTICON_ value - we used to
	 * write PSP_IMPOSE_BATTICON_NONE (0x80000000) here, which games ignore but which the VSH
	 * reads as "no battery" and draws the empty-battery indicator for. Matches JPCSP now:
	 * charging is 0/1, and the icon status is the charge level in four steps. */
	if (IsValidAddress(chargingPtr))
		WriteUnchecked_U32(0, chargingPtr);
	if (IsValidAddress(iconStatusPtr))
		WriteUnchecked_U32(3, iconStatusPtr);
	return hleLogDebug(LOG_sceUtility, 0);
}

static u32 sceImposeSetLanguageMode(u32 languageVal, u32 buttonVal) {
	language = languageVal;
	buttonValue = buttonVal;
	if (language != (u32)GetPSPLanguage()) {
		return hleLogWarning(LOG_sceUtility, 0, "ignoring requested language");
	}
	return hleLogDebug(LOG_sceUtility, 0);
}

static u32 sceImposeGetLanguageMode(u32 languagePtr, u32 btnPtr) {
	if (IsValidAddress(languagePtr))
		WriteUnchecked_U32(language, languagePtr);
	if (IsValidAddress(btnPtr))
		WriteUnchecked_U32(buttonValue, btnPtr);
	return hleLogDebug(LOG_sceUtility, 0);
}

static u32 sceImposeSetUMDPopup(int mode) {
	umdPopup = mode;
	return hleLogDebug(LOG_sceUtility, 0);
}

static u32 sceImposeGetUMDPopup(void) {
	return hleLogDebug(LOG_sceUtility, umdPopup);
}

static u32 sceImposeSetBacklightOffTime(int time) {
	backlightOffTime = time;
	return hleLogDebug(LOG_sceUtility, 0);
}

static u32 sceImposeGetBacklightOffTime(void) {
	return hleLogDebug(LOG_sceUtility, backlightOffTime);
}

HLE_WRAP2(HLE_RET, sceImposeSetLanguageMode, N, N)
HLE_WRAP2(HLE_RET, sceImposeGetLanguageMode, N, N)
HLE_WRAP2(HLE_RET, sceImposeGetBatteryIconStatus, N, N)
HLE_WRAP1(HLE_RET, sceImposeSetUMDPopup, N)
HLE_WRAP0(HLE_RET, sceImposeGetUMDPopup)
HLE_WRAP0(HLE_RET, sceImposeGetBacklightOffTime)
HLE_WRAP1(HLE_RET, sceImposeSetBacklightOffTime, N)

/* OSD stuff? home button? */
static const HLEFunction sceImpose[] = {
	{0x36AA6E91, &Wrap_sceImposeSetLanguageMode, "sceImposeSetLanguageMode", 'i', "ii"},
	{0x381BD9E7, NULL, "sceImposeHomeButton", '?', ""},
	{0x0F341BE4, NULL, "sceImposeGetHomePopup", '?', ""},
	{0x5595A71A, NULL, "sceImposeSetHomePopup", '?', ""},
	{0x24FD7BCF, &Wrap_sceImposeGetLanguageMode, "sceImposeGetLanguageMode", 'x', "xx"},
	{0x8C943191, &Wrap_sceImposeGetBatteryIconStatus, "sceImposeGetBatteryIconStatus", 'x', "xx"},
	{0x72189C48, &Wrap_sceImposeSetUMDPopup, "sceImposeSetUMDPopup", 'x', "i"},
	{0xE0887BC8, &Wrap_sceImposeGetUMDPopup, "sceImposeGetUMDPopup", 'x', ""},
	{0x8F6E3518, &Wrap_sceImposeGetBacklightOffTime, "sceImposeGetBacklightOffTime", 'x', ""},
	{0x967F6D4A, &Wrap_sceImposeSetBacklightOffTime, "sceImposeSetBacklightOffTime", 'x', "i"},
	{0xFCD44963, NULL, "sceImpose_FCD44963", '?', ""},
	{0xA9884B00, NULL, "sceImpose_A9884B00", '?', ""},
	{0xBB3F5DEC, NULL, "sceImpose_BB3F5DEC", '?', ""},
	{0x9BA61B49, NULL, "sceImpose_9BA61B49", '?', ""}, /* jpcsp: isHomeButtonPressed() -> bool */
	{0xFF1A2F07, NULL, "sceImpose_FF1A2F07", '?', ""},
};

void Register_sceImpose(void) {
	RegisterHLEModule("sceImpose", ARRAY_SIZE(sceImpose), sceImpose);
}

static int sceImpose_driver_B497314D(int param, u32 resultAddr) {
	guest_u64 *result = GUEST_PTR(guest_u64, resultAddr);
	if (result)
		*result = 0;
	return hleLogDebug(LOG_sceUtility, 0, "UNTESTED");
}

/* The settings sceImposeGetParam/SetParam address, as a bitfield - sceImposeChanges reports which
 * of them have been changed since it was last asked, so the VSH can refresh only what moved. */
#define PSP_IMPOSE_MAIN_VOLUME 0x1u
#define PSP_IMPOSE_BACKLIGHT_BRIGHTNESS 0x2u
#define PSP_IMPOSE_EQUALIZER_MODE 0x4u
#define PSP_IMPOSE_MUTE 0x8u
#define PSP_IMPOSE_AVLS 0x10u
#define PSP_IMPOSE_TIME_FORMAT 0x20u
#define PSP_IMPOSE_DATE_FORMAT 0x40u
#define PSP_IMPOSE_LANGUAGE 0x80u
#define PSP_IMPOSE_00000100 0x100u
#define PSP_IMPOSE_BACKLIGHT_OFF_INTERVAL 0x200u
#define PSP_IMPOSE_SOUND_REDUCTION 0x400u
/* Real meanings of the below are unknown. */
#define PSP_IMPOSE_20000000 0x20000000u
#define PSP_IMPOSE_40000000 0x40000000u
#define PSP_IMPOSE_80000001 0x80000001u
#define PSP_IMPOSE_80000002 0x80000002u
#define PSP_IMPOSE_80000003 0x80000003u
#define PSP_IMPOSE_80000004 0x80000004u
#define PSP_IMPOSE_80000005 0x80000005u
#define PSP_IMPOSE_80000006 0x80000006u
#define PSP_IMPOSE_80000007 0x80000007u
#define PSP_IMPOSE_80000008 0x80000008u
#define PSP_IMPOSE_80000009 0x80000009u
#define PSP_IMPOSE_8000000A 0x8000000Au
#define PSP_IMPOSE_8000000B 0x8000000Bu

/* Returns the current value of one setting. Values follow JPCSP's, which are the plausible
 * defaults for a console with nothing unusual configured. */

/* The split between the last two cases matters and matches JPCSP: a parameter that exists but that
 * we don't model reads as 0, while one that isn't a parameter at all is rejected. Answering 0 to
 * everything tells a caller probing for a feature that the feature is there and switched off,
 * which is a different thing from "no such setting". */
static int sceImposeGetParam(int param) {
	switch ((u32)param) {
	case PSP_IMPOSE_MAIN_VOLUME:
		return hleLogDebug(LOG_sceUtility, 30);  /* Full, on a 0-30 scale. */
	case PSP_IMPOSE_BACKLIGHT_BRIGHTNESS:
		return hleLogDebug(LOG_sceUtility, 3);
	case PSP_IMPOSE_AVLS:
		return hleLogDebug(LOG_sceUtility, imposeAvls);
	case PSP_IMPOSE_MUTE:
	case PSP_IMPOSE_SOUND_REDUCTION:
	case PSP_IMPOSE_BACKLIGHT_OFF_INTERVAL:
		return hleLogDebug(LOG_sceUtility, 0);
	case PSP_IMPOSE_EQUALIZER_MODE:
	case PSP_IMPOSE_TIME_FORMAT:
	case PSP_IMPOSE_DATE_FORMAT:
	case PSP_IMPOSE_LANGUAGE:
	case PSP_IMPOSE_00000100:
	case PSP_IMPOSE_40000000:
	case PSP_IMPOSE_20000000:
	case PSP_IMPOSE_80000001:
	case PSP_IMPOSE_80000002:
	case PSP_IMPOSE_80000003:
	case PSP_IMPOSE_80000004:
	case PSP_IMPOSE_80000005:
	case PSP_IMPOSE_80000006:
	case PSP_IMPOSE_80000007:
	case PSP_IMPOSE_80000008:
	case PSP_IMPOSE_80000009:
	case PSP_IMPOSE_8000000A:
	case PSP_IMPOSE_8000000B:
		return hleLogDebug(LOG_sceUtility, 0, "param %08x not modelled", param);
	default:
		return hleLogWarning(LOG_sceUtility, SCE_KERNEL_ERROR_INVALID_MODE, "invalid param %08x", param);
	}
}

static int sceImposeSetParam(int param, int value) {
	switch (param) {
	case PSP_IMPOSE_AVLS:
		if (value < 0 || value > 1)
			return hleLogWarning(LOG_sceUtility, SCE_KERNEL_ERROR_INVALID_VALUE);
		imposeAvls = value;
		imposeChanges |= PSP_IMPOSE_AVLS | PSP_IMPOSE_MAIN_VOLUME;
		break;
	case PSP_IMPOSE_MAIN_VOLUME:
		if (value < 0 || value >= 31)
			return hleLogWarning(LOG_sceUtility, SCE_KERNEL_ERROR_INVALID_VALUE);
		imposeChanges |= PSP_IMPOSE_MAIN_VOLUME;
		break;
	default:
		/* Recording the change is the part callers actually observe, through sceImposeChanges. */
		imposeChanges |= param;
		break;
	}
	return hleLogDebug(LOG_sceUtility, 0);
}

/* Which settings changed since the last call - reading clears them. */
static int sceImposeChanges(void) {
	const u32 changes = imposeChanges;
	imposeChanges = 0;
	return hleLogDebug(LOG_sceUtility, changes);
}

static int sceImposeSetStatus(int status) {
	return hleLogDebug(LOG_sceUtility, 0, "UNIMPL");
}

HLE_WRAP2(HLE_RET, sceImpose_driver_B497314D, N, N)
HLE_WRAP1(HLE_RET, sceImposeGetParam, N)
HLE_WRAP2(HLE_RET, sceImposeSetParam, N, N)
HLE_WRAP0(HLE_RET, sceImposeChanges)
HLE_WRAP1(HLE_RET, sceImposeSetStatus, N)

static const HLEFunction sceImpose_driver[] = {
	{0xB497314D, &Wrap_sceImpose_driver_B497314D, "sceImpose_driver_B497314D", 'i', "ix"},
	{0xDC3BECFF, &Wrap_sceImposeGetParam, "sceImposeGetParam", 'i', "i"},
	{0x3C318569, &Wrap_sceImposeSetParam, "sceImposeSetParam", 'i', "ii"},
	{0x0F067E16, &Wrap_sceImposeChanges, "sceImposeChanges", 'i', ""},
	{0xBB12F974, &Wrap_sceImposeSetStatus, "sceImposeSetStatus", 'i', "i"},
	/* The 6.60 name for the same call the user-mode module exports as 0x8C943191. */
	{0x5557F4E2, &Wrap_sceImposeGetBatteryIconStatus, "sceImposeGetBatteryIconStatus", 'x', "xx"},
	/* The 1.50 - 2.xx NIDs for the same two calls - impose.prx of that era exports them to kernel
	 * mode only, with no user-mode alias to match them against, so these were identified from the
	 * function bodies. */
	{0x531C9778, &Wrap_sceImposeGetParam, "sceImposeGetParam", 'i', "i"},
	{0xB415FC59, &Wrap_sceImposeChanges, "sceImposeChanges", 'i', ""},
	/* And the 5.xx NIDs for four of them, identified by code. */
	{0xC860DB52, &Wrap_sceImposeSetStatus, "sceImposeSetStatus", 'i', "i"},
	{0x4B02F047, &Wrap_sceImposeGetParam, "sceImposeGetParam", 'i', "i"},
	{0xD1E9019F, &Wrap_sceImposeSetParam, "sceImposeSetParam", 'i', "ii"},
	{0x0BBCA0BF, &Wrap_sceImposeChanges, "sceImposeChanges", 'i', ""},
	/* sceImposeSetStatus again, for 3.95/4.05, 6.00/6.20 and 6.31/6.39 - identical bodies, and the
	 * only sceImpose_driver import those shells call. */
	{0x8434B075, &Wrap_sceImposeSetStatus, "sceImposeSetStatus", 'i', "i"},
	{0x01EF0650, &Wrap_sceImposeSetStatus, "sceImposeSetStatus", 'i', "i"},
	{0x2462EFE4, &Wrap_sceImposeSetStatus, "sceImposeSetStatus", 'i', "i"},
	{0xC10C3D39, &Wrap_sceImposeSetStatus, "sceImposeSetStatus", 'i', "i"},
};

void Register_sceImpose_driver(void) {
	RegisterHLEModule("sceImpose_driver", ARRAY_SIZE(sceImpose_driver), sceImpose_driver);
}
