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
#include "Core/HLE/sceUsbGps.h"
#include <time.h>

#include "Core/HLE/sceRtcC.h"

typedef enum GpsStatus {
	GPS_STATE_OFF = 0,
	GPS_STATE_ACTIVATING1 = 1,
	GPS_STATE_ACTIVATING2 = 2,
	GPS_STATE_ON = 3
} GpsStatus;

static GpsStatus gpsStatus = GPS_STATE_OFF;
static GpsData gpsData;
static SatData satData;

/* The console's clock. */
static time_t GpsClock(void) {
	PSPTimeval tv;
	__RtcTimeOfDay(&tv);
	return (time_t)tv.tv_sec;
}

static void GpsSetTime(const time_t *time) {
	struct tm *gpsTime;
	gpsTime = gmtime(time);

	gpsData.year   = (short)(gpsTime->tm_year + 1900);
	gpsData.month  = (short)(gpsTime->tm_mon + 1);
	gpsData.date   = (short)gpsTime->tm_mday;
	gpsData.hour   = (short)gpsTime->tm_hour;
	gpsData.minute = (short)gpsTime->tm_min;
	gpsData.second = (short)gpsTime->tm_sec;
}

static void GpsReset(void) {
	const time_t currentTime = GpsClock();
	unsigned char i;
	GpsSetTime(&currentTime);

	gpsData.hdop      = 1.0f;
	gpsData.latitude  = 51.510357f;
	gpsData.longitude = -0.116773f;
	gpsData.altitude  = 19.0f;
	gpsData.speed     = 3.0f;
	gpsData.bearing   = 35.0f;
	gpsData.garbage2  = 513;

	satData.satellites_in_view = 12;
	for (i = 0; i < satData.satellites_in_view; i++) {
		satData.satInfo[i].id = i + 1; /* 1 .. 32 */
		satData.satInfo[i].elevation = 20;
		satData.satInfo[i].azimuth = i * (360/satData.satellites_in_view);
		satData.satInfo[i].snr = 45;
		satData.satInfo[i].good = !!(i % 3);
	}
}

void __UsbGpsInit(void) {
	gpsStatus = GPS_STATE_OFF;
}

void __UsbGpsDoState(PointerWrap *p) {
	const int s = state_section(p, "sceUsbGps", 0, 1);
	if (!s) {
		/* Older states didn't save it, so leave it off. */
		if (state_loading(p))
			gpsStatus = GPS_STATE_OFF;
		return;
	}

	STATE_DO(p, gpsStatus);
	if (state_loading(p) && gpsStatus == GPS_STATE_ON)
		GpsReset();

	state_section_end(p, "sceUsbGps");
}

void __UsbGpsShutdown(void) {
	gpsStatus = GPS_STATE_OFF;
}

static int sceUsbGpsGetInitDataLocation(u32 addr) {
	return 0;
}

static int sceUsbGpsGetState(u32 stateAddr) {
	if (IsValidRange(stateAddr, 4)) {
		WriteUnchecked_U32(gpsStatus, stateAddr);
	}
	return 0;
}

static int sceUsbGpsOpen(void) {
	GpsReset();
	gpsStatus = GPS_STATE_ON;
	return 0;
}

static int sceUsbGpsClose(void) {
	gpsStatus = GPS_STATE_OFF;
	return 0;
}

static int sceUsbGpsGetData(u32 gpsDataAddr, u32 satDataAddr) {
	GpsData *gpsOut = GUEST_PTR(GpsData, gpsDataAddr);
	SatData *satOut = GUEST_PTR(SatData, satDataAddr);
	const time_t now = GpsClock();

	/* Simulate fresh updates to satisfy MAPLUS 1/2 apps when real GPS data isn't available */
	GpsSetTime(&now);
	if (gpsOut)
		*gpsOut = gpsData;
	if (satOut)
		*satOut = satData;
	return 0;
}

HLE_WRAP1(HLE_RET, sceUsbGpsGetInitDataLocation, N)
HLE_WRAP0(HLE_RET, sceUsbGpsClose)
HLE_WRAP1(HLE_RET, sceUsbGpsGetState, N)
HLE_WRAP2(HLE_RET, sceUsbGpsGetData, N, N)
HLE_WRAP0(HLE_RET, sceUsbGpsOpen)

static const HLEFunction sceUsbGps[] = {
	{0x268F95CA, NULL, "sceUsbGpsSetInitDataLocation", '?', ""},
	{0x31F95CDE, NULL, "sceUsbGpsGetPowerSaveMode", '?', ""},
	{0x54D26AA4, &Wrap_sceUsbGpsGetInitDataLocation, "sceUsbGpsGetInitDataLocation", 'i', "x"},
	{0x5881C826, NULL, "sceUsbGpsGetStaticNavMode", '?', ""},
	{0x63D1F89D, NULL, "sceUsbGpsResetInitialPosition", '?', ""},
	{0x69E4AAA8, NULL, "sceUsbGpsSaveInitData", '?', ""},
	{0x6EED4811, &Wrap_sceUsbGpsClose, "sceUsbGpsClose", 'i', ""},
	{0x7C16AC3A, &Wrap_sceUsbGpsGetState, "sceUsbGpsGetState", 'i', "x"},
	{0x934EC2B2, &Wrap_sceUsbGpsGetData, "sceUsbGpsGetData", 'i', "xx"},
	{0x9D8F99E8, NULL, "sceUsbGpsSetPowerSaveMode", '?', ""},
	{0x9F267D34, &Wrap_sceUsbGpsOpen, "sceUsbGpsOpen", 'i', ""},
	{0xA259CD67, NULL, "sceUsbGpsReset", '?', ""},
	{0xA8ED0BC2, NULL, "sceUsbGpsSetStaticNavMode", '?', ""},
};

void Register_sceUsbGps(void)
{
	RegisterHLEModule("sceUsbGps", ARRAY_SIZE(sceUsbGps), sceUsbGps);
}
