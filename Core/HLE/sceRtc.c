/* Copyright (c) 2012- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceRtc.h"
#include "libretro/libretro_clock.h"

/* This is a base time that everything is relative to.
 * This way, time doesn't move strangely with savestates, turbo speed, etc. */
static PSPTimeval rtcBaseTime;
static u64 rtcBaseTicks;
/* Where the frontend has a calendar, its local time: seconds east of UTC. Else the host's rules. */
static bool rtcOffsetKnown;
static s32 rtcUtcOffset;

#define US_PER_SECOND 1000000ULL
#define US_PER_DAY    (24 * 3600 * US_PER_SECOND)

/* Grabbed from JPSCP
 * This is the # of microseconds between January 1, 0001 and January 1, 1970. */
#define RTC_UNIX_OFFSET     62135596800000000ULL
/* This is the # of microseconds between January 1, 0001 and January 1, 1601 (for Win32 FILETIME.) */
#define RTC_FILETIME_OFFSET 50491123200000000ULL

/* This is the last moment the clock was adjusted.
 * It's possible games may not like the clock being adjusted in the past hour (cheating?)
 * So this returns a static time. */
#define RTC_LAST_ADJUSTED     (RTC_UNIX_OFFSET + 41 * 365 * US_PER_DAY)
/* The reincarnated time seems related to the battery or manufacturing date.
 * On a test PSP, it was over 3 years in the past, so we again pick a fixed date. */
#define RTC_LAST_REINCARNATED (RTC_UNIX_OFFSET + 40 * 365 * US_PER_DAY)

enum {
	PSP_TIME_INVALID_YEAR         = -1,
	PSP_TIME_INVALID_MONTH        = -2,
	PSP_TIME_INVALID_DAY          = -3,
	PSP_TIME_INVALID_HOUR         = -4,
	PSP_TIME_INVALID_MINUTES      = -5,
	PSP_TIME_INVALID_SECONDS      = -6,
	PSP_TIME_INVALID_MICROSECONDS = -7
};

static const char month_names[12][4] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

u64 __RtcGetCurrentTick(void)
{
	/* TODO: It's probably expecting ticks since January 1, 0001? */
	return coretiming_us() + rtcBaseTicks;
}

static void update_base_ticks(void)
{
	rtcBaseTicks = US_PER_SECOND * rtcBaseTime.tv_sec + rtcBaseTime.tv_usec + RTC_UNIX_OFFSET;
}

s64 RtcStartTime(void)
{
	int64_t sec;
	int32_t offset;

	rtcOffsetKnown = pspclock_start(&sec, &offset) != 0;
	rtcUtcOffset   = rtcOffsetKnown ? offset : 0;
	return rtcOffsetKnown ? sec : (s64)time(NULL);
}

void __RtcInit(void)
{
	/* This is the base time, the only case we use the host's (or the frontend's) clock for.
	 * Everything else is relative to that, "virtual time." */
	rtcBaseTime.tv_sec  = (s32)RtcStartTime();
	rtcBaseTime.tv_usec = 0;
	/* Precalculate the current time in microseconds (RTC_UNIX_OFFSET is offset to 1970.) */
	update_base_ticks();
}

void __RtcDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceRtc", 1, 2);

	if (!ver)
		return;

	STATE_DO(p, rtcBaseTime);
	if (ver >= 2)
	{
		STATE_DO(p, rtcOffsetKnown);
		STATE_DO(p, rtcUtcOffset);
	}
	/* Update the precalc, pointless to savestate this as it's just based on the other value. */
	update_base_ticks();
	state_section_end(p, "sceRtc");
}

void __RtcTimeOfDay(PSPTimeval *tv)
{
	const s64 us = (s64)coretiming_us() + rtcBaseTime.tv_usec;

	tv->tv_sec  = rtcBaseTime.tv_sec + (s32)(us / 1000000);
	tv->tv_usec = (s32)(us % 1000000);
}

/* Based on http://howardhinnant.github.io/date_algorithms.html */
static s64 days_from_civil(s64 y, u32 m, u32 d)
{
	s64 era;
	u32 yoe;
	u32 doy;
	u32 doe;

	y  -= m <= 2;
	era = (y >= 0 ? y : y - 399) / 400;
	yoe = (u32)(y - era * 400);                                         /* [0, 399] */
	doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;              /* [0, 365] */
	doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;                        /* [0, 146096] */
	return era * 146097 + (s64)doe - 719468;
}

static void civil_from_days(s64 z, s64 *y, u32 *m, u32 *d)
{
	s64 era;
	u32 doe;
	u32 yoe;
	u32 doy;
	u32 mp;

	z  += 719468;
	era = (z >= 0 ? z : z - 146096) / 146097;
	doe = (u32)(z - era * 146097);                                      /* [0, 146096] */
	yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;        /* [0, 399] */
	doy = doe - (365 * yoe + yoe / 4 - yoe / 100);                      /* [0, 365] */
	mp  = (5 * doy + 2) / 153;                                          /* [0, 11] */
	*d  = doy - (153 * mp + 2) / 5 + 1;                                 /* [1, 31] */
	*m  = mp < 10 ? mp + 3 : mp - 9;                                    /* [1, 12] */
	*y  = (s64)yoe + era * 400 + (*m <= 2);
}

static void ticks_to_time(ScePspDateTime *t, u64 ticks)
{
	s64 y;
	u32 m;
	u32 d;

	civil_from_days((s64)(ticks / US_PER_DAY) - (s64)(RTC_UNIX_OFFSET / US_PER_DAY), &y, &m, &d);
	t->microsecond = (u32)(ticks % US_PER_SECOND);
	t->second      = (s16)(ticks / US_PER_SECOND % 60);
	t->minute      = (s16)(ticks / US_PER_SECOND / 60 % 60);
	t->hour        = (s16)(ticks / US_PER_SECOND / 3600 % 24);
	t->day         = (s16)d;
	t->month       = (s16)m;
	t->year        = (s16)y;
}

static u64 time_to_ticks(const ScePspDateTime *t)
{
	const s64 days = days_from_civil(t->year, t->month, t->day);

	return RTC_UNIX_OFFSET + t->microsecond + US_PER_SECOND * (t->second + 60ULL * (t->minute + 60ULL * (t->hour + 24ULL * (u64)days)));
}

static bool is_valid_time(const ScePspDateTime *t)
{
	return t->year > 0 && t->year <= 9999;
}

/* Of the host's local time then, in seconds. False if it has none. */
static bool host_local_time(s64 sec, s64 *local)
{
	const time_t host  = (time_t)sec;
	const struct tm *t = localtime(&host);

	if (!t)
		return false;
	*local = ((days_from_civil((s64)t->tm_year + 1900, t->tm_mon + 1, t->tm_mday) * 24 + t->tm_hour) * 60 + t->tm_min) * 60 + t->tm_sec;
	return true;
}

/* Seconds east of UTC. Standard time, where the host's zone gives it. */
static s64 zone_seconds(void)
{
	s64 local = 0;

	if (rtcOffsetKnown)
		return rtcUtcOffset;
#ifdef _WIN32
	local = -(s64)_timezone;
#else
	host_local_time(0, &local);
#endif
	return local;
}

static u32 sceRtcGetTickResolution(void)
{
	return hleLogDebug(LOG_sceRtc, 1000000);
}

static u32 sceRtcGetCurrentTick(u32 tickPtr)
{
	const u64 ticks = __RtcGetCurrentTick();

	if (IsValid4AlignedRange(tickPtr, 8))
		WriteUnchecked_U64(ticks, tickPtr);
	hleEatCycles(300);
	hleReSchedule("rtc current tick");
	return hleLogVerbose(LOG_sceRtc, 0);
}

static u64 sceRtcGetAccumulativeTime(void)
{
	DEBUG_LOG(LOG_sceRtc, "sceRtcGetAccumulativeTime()");
	hleEatCycles(300);
	hleReSchedule("rtc accumulative time");
	return hleNoLog64(__RtcGetCurrentTick());
}

static void write_clock(u32 pspTimePtr, s64 seconds, s32 microseconds)
{
	ScePspDateTime *pt = GUEST_PTR(ScePspDateTime, pspTimePtr);

	if (!pt)
		return;
	ticks_to_time(pt, (u64)seconds * US_PER_SECOND + RTC_UNIX_OFFSET);
	pt->microsecond = microseconds;
}

/* tz is in minutes. */
static u32 sceRtcGetCurrentClock(u32 pspTimePtr, int tz)
{
	PSPTimeval tv;

	__RtcTimeOfDay(&tv);
	write_clock(pspTimePtr, (s64)tv.tv_sec + (s64)tz * 60, tv.tv_usec);
	hleEatCycles(1900);
	hleReSchedule("rtc current clock");
	return hleLogDebug(LOG_sceRtc, 0);
}

static u32 sceRtcGetCurrentClockLocalTime(u32 pspTimePtr)
{
	PSPTimeval tv;
	s64 local;

	__RtcTimeOfDay(&tv);
	local = (s64)tv.tv_sec + rtcUtcOffset;
	if (!rtcOffsetKnown && !host_local_time(tv.tv_sec, &local))
		return hleLogError(LOG_sceRtc, 0, "Date is too high/low to handle, pretending to work");
	write_clock(pspTimePtr, local, tv.tv_usec);
	hleEatCycles(2000);
	hleReSchedule("rtc current clock local");
	return hleLogDebug(LOG_sceRtc, 0);
}

static u32 sceRtcSetTick(u32 pspTimePtr, u32 tickPtr)
{
	ScePspDateTime *pt = GUEST_PTR(ScePspDateTime, pspTimePtr);

	if (!pt || !IsValidRange(tickPtr, 8))
		return hleLogError(LOG_sceRtc, 0, "bad address");
	ticks_to_time(pt, ReadUnchecked_U64(tickPtr));
	return hleLogDebug(LOG_sceRtc, 0);
}

static u32 sceRtcGetTick(u32 pspTimePtr, u32 tickPtr)
{
	const ScePspDateTime *pt = GUEST_PTR(ScePspDateTime, pspTimePtr);

	if (!pt || !IsValidRange(tickPtr, 8))
		return hleLogError(LOG_sceRtc, 0, "bad address");
	if (!is_valid_time(pt))
		return hleLogWarning(LOG_sceRtc, SCE_KERNEL_ERROR_INVALID_VALUE, "invalid time");
	WriteUnchecked_U64(time_to_ticks(pt), tickPtr);
	return hleLogDebug(LOG_sceRtc, 0);
}

static u32 sceRtcGetDayOfWeek(u32 year, u32 month, u32 day)
{
	/* Mark month 0 as august, don't know why, but works */
	if (month == 0)
		month = 8;

	/* After month 12, psp months does 31/31/30/31/30 and repeat */
	if (month > 12)
	{
		static const u32 days[5] = { 0, 31, 31 * 2, 31 * 2 + 30, 31 * 3 + 30 };

		day  += (month - 12) / 5 * (31 * 3 + 30 * 2) + days[(month - 12) % 5];
		month = 12;
	}
	return hleLogDebug(LOG_sceRtc, (u32)((days_from_civil(year, month, day) % 7 + 11) % 7));
}

static bool is_leap_year(u32 year)
{
	return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static int days_in_month(u32 year, u32 month)
{
	switch (month)
	{
	case 4:
	case 6:
	case 9:
	case 11:
		return 30;
	case 2:
		return is_leap_year(year) ? 29 : 28;
	default:
		return 31;
	}
}

static u32 sceRtcGetDaysInMonth(u32 year, u32 month)
{
	if (year == 0 || month == 0 || month > 12)
		return hleLogDebug(LOG_sceRtc, SCE_KERNEL_ERROR_INVALID_ARGUMENT);
	return hleLogDebug(LOG_sceRtc, days_in_month(year, month));
}

static u32 sceRtcIsLeapYear(u32 year)
{
	return hleLogDebug(LOG_sceRtc, is_leap_year(year) ? 1 : 0);
}

/* TODO : Let the user select his timezone / daylight saving instead of taking system param ? */
static int sceRtcConvertLocalTimeToUTC(u32 tickLocalPtr, u32 tickUTCPtr)
{
	if (!IsValidRange(tickLocalPtr, 8) || !IsValidRange(tickUTCPtr, 8))
		return hleLogDebug(LOG_sceRtc, 1);
	WriteUnchecked_U64(ReadUnchecked_U64(tickLocalPtr) - (u64)(zone_seconds() * 1000000), tickUTCPtr);
	return hleLogDebug(LOG_sceRtc, 0);
}

static int sceRtcConvertUtcToLocalTime(u32 tickUTCPtr, u32 tickLocalPtr)
{
	if (!IsValidRange(tickLocalPtr, 8) || !IsValidRange(tickUTCPtr, 8))
		return hleLogDebug(LOG_sceRtc, 1);
	WriteUnchecked_U64(ReadUnchecked_U64(tickUTCPtr) + (u64)(zone_seconds() * 1000000), tickLocalPtr);
	return hleLogDebug(LOG_sceRtc, 0);
}

static int sceRtcCheckValid(u32 datePtr)
{
	const ScePspDateTime *pt = GUEST_PTR(ScePspDateTime, datePtr);
	int result               = 0;

	if (!pt)
		return hleLogError(LOG_sceRtc, -1, "bad address");
	if (!is_valid_time(pt))
		result = PSP_TIME_INVALID_YEAR;
	else if (pt->month < 1 || pt->month > 12)
		result = PSP_TIME_INVALID_MONTH;
	else if (pt->day < 1 || pt->day > days_in_month(pt->year, pt->month))
		result = PSP_TIME_INVALID_DAY;
	else if (pt->hour < 0 || pt->hour > 23)
		result = PSP_TIME_INVALID_HOUR;
	else if (pt->minute < 0 || pt->minute > 59)
		result = PSP_TIME_INVALID_MINUTES;
	else if (pt->second < 0 || pt->second > 59)
		result = PSP_TIME_INVALID_SECONDS;
	else if (pt->microsecond >= 1000000)
		result = PSP_TIME_INVALID_MICROSECONDS;
	return hleLogDebug(LOG_sceRtc, result);
}

static int sceRtcSetTime64_t(u32 datePtr, u64 seconds)
{
	ScePspDateTime *pt = GUEST_PTR(ScePspDateTime, datePtr);

	if (!pt)
		return hleLogError(LOG_sceRtc, 1, "bad address");
	ticks_to_time(pt, seconds * US_PER_SECOND + RTC_UNIX_OFFSET);
	return hleLogDebug(LOG_sceRtc, 0);
}

static int sceRtcSetTime_t(u32 datePtr, u32 seconds)
{
	return sceRtcSetTime64_t(datePtr, seconds);
}

static int sceRtcGetTime_t(u32 datePtr, u32 timePtr)
{
	const ScePspDateTime *pt = GUEST_PTR(ScePspDateTime, datePtr);

	if (!pt || !IsValidRange(timePtr, 4))
		return hleLogError(LOG_sceRtc, 1, "bad address");
	WriteUnchecked_U32((u32)((time_to_ticks(pt) - RTC_UNIX_OFFSET) / US_PER_SECOND), timePtr);
	return hleLogDebug(LOG_sceRtc, 0);
}

static int sceRtcGetTime64_t(u32 datePtr, u32 timePtr)
{
	const ScePspDateTime *pt = GUEST_PTR(ScePspDateTime, datePtr);

	if (!pt || !IsValidRange(timePtr, 8))
		return hleLogError(LOG_sceRtc, 1, "bad address");
	WriteUnchecked_U64((time_to_ticks(pt) - RTC_UNIX_OFFSET) / US_PER_SECOND, timePtr);
	return hleLogDebug(LOG_sceRtc, 0);
}

static int sceRtcSetDosTime(u32 datePtr, u32 dosTime)
{
	ScePspDateTime *pt = GUEST_PTR(ScePspDateTime, datePtr);
	const int hms      = dosTime & 0xFFFF;
	const int ymd      = dosTime >> 16;

	if (!pt)
		return hleLogError(LOG_sceRtc, 1, "bad address");
	pt->year        = 1980 + (ymd >> 9);
	pt->month       = (ymd >> 5) & 0xF;
	pt->day         = ymd & 0x1F;
	pt->hour        = hms >> 11;
	pt->minute      = (hms >> 5) & 0x3F;
	pt->second      = (hms << 1) & 0x3E;
	pt->microsecond = 0;
	return hleLogDebug(LOG_sceRtc, 0);
}

static int sceRtcGetDosTime(u32 datePtr, u32 dosTime)
{
	const ScePspDateTime *pt = GUEST_PTR(ScePspDateTime, datePtr);
	u32 ymd;
	u32 hms;

	if (!pt || !IsValidRange(dosTime, 4))
		return hleLogError(LOG_sceRtc, -1, "bad address");
	if (pt->year < 1980 || pt->year >= 2108)
	{
		WriteUnchecked_U32(pt->year < 1980 ? 0 : 0xFF9FBF7D, dosTime);
		return hleLogWarning(LOG_sceRtc, -1, "invalid year");
	}

	ymd = ((pt->year - 1980) & 0x7F) << 9 | (pt->month & 0xF) << 5 | (pt->day & 0x1F);
	hms = (pt->hour & 0x1F) << 11 | (pt->minute & 0x3F) << 5 | ((pt->second >> 1) & 0x1F);
	WriteUnchecked_U32(ymd << 16 | hms, dosTime);
	return hleLogDebug(LOG_sceRtc, 0);
}

static int sceRtcSetWin32FileTime(u32 datePtr, u64 win32Time)
{
	ScePspDateTime *pt = GUEST_PTR(ScePspDateTime, datePtr);

	if (!pt)
		return hleLogError(LOG_sceRtc, -1, "invalid address");
	ticks_to_time(pt, win32Time / 10 + RTC_FILETIME_OFFSET);
	return hleLogDebug(LOG_sceRtc, 0);
}

static int sceRtcGetWin32FileTime(u32 datePtr, u32 win32TimePtr)
{
	const ScePspDateTime *pt = GUEST_PTR(ScePspDateTime, datePtr);
	u64 ticks;

	if (!pt)
		return hleLogError(LOG_sceRtc, -1, "invalid address");
	if (!IsValid4AlignedRange(win32TimePtr, 8))
		return hleLogDebug(LOG_sceRtc, SCE_KERNEL_ERROR_INVALID_VALUE);

	ticks = time_to_ticks(pt);
	if (!is_valid_time(pt) || ticks < RTC_FILETIME_OFFSET)
	{
		WriteUnchecked_U64(0, win32TimePtr);
		return hleLogDebug(LOG_sceRtc, SCE_KERNEL_ERROR_INVALID_VALUE);
	}
	WriteUnchecked_U64((ticks - RTC_FILETIME_OFFSET) * 10, win32TimePtr);
	return hleLogDebug(LOG_sceRtc, 0);
}

static int sceRtcCompareTick(u32 tick1Ptr, u32 tick2Ptr)
{
	int result = 0;

	if (IsValid4AlignedRange(tick1Ptr, 8) && IsValid4AlignedRange(tick2Ptr, 8))
	{
		const u64 tick1 = ReadUnchecked_U64(tick1Ptr);
		const u64 tick2 = ReadUnchecked_U64(tick2Ptr);

		result = tick1 > tick2 ? 1 : tick1 < tick2 ? -1 : 0;
	}
	return hleLogDebug(LOG_sceRtc, result);
}

static int add_ticks(u32 destTickPtr, u32 srcTickPtr, u64 ticks)
{
	if (IsValid4AlignedRange(destTickPtr, 8) && IsValid4AlignedRange(srcTickPtr, 8))
		WriteUnchecked_U64(ReadUnchecked_U64(srcTickPtr) + ticks, destTickPtr);
	return hleLogDebug(LOG_sceRtc, 0);
}

static int sceRtcTickAddTicks(u32 destTickPtr, u32 srcTickPtr, u64 numTicks)
{
	return add_ticks(destTickPtr, srcTickPtr, numTicks);
}

static int sceRtcTickAddMicroseconds(u32 destTickPtr, u32 srcTickPtr, u64 numMS)
{
	return add_ticks(destTickPtr, srcTickPtr, numMS);
}

static int sceRtcTickAddSeconds(u32 destTickPtr, u32 srcTickPtr, u64 numSecs)
{
	return add_ticks(destTickPtr, srcTickPtr, numSecs * US_PER_SECOND);
}

static int sceRtcTickAddMinutes(u32 destTickPtr, u32 srcTickPtr, u64 numMins)
{
	return add_ticks(destTickPtr, srcTickPtr, numMins * 60 * US_PER_SECOND);
}

static int sceRtcTickAddHours(u32 destTickPtr, u32 srcTickPtr, int numHours)
{
	return add_ticks(destTickPtr, srcTickPtr, (u64)(s64)numHours * 3600 * US_PER_SECOND);
}

static int sceRtcTickAddDays(u32 destTickPtr, u32 srcTickPtr, int numDays)
{
	return add_ticks(destTickPtr, srcTickPtr, (u64)(s64)numDays * US_PER_DAY);
}

static int sceRtcTickAddWeeks(u32 destTickPtr, u32 srcTickPtr, int numWeeks)
{
	return add_ticks(destTickPtr, srcTickPtr, (u64)(s64)numWeeks * 7 * US_PER_DAY);
}

static int add_months(u32 destTickPtr, u32 srcTickPtr, int years, int months)
{
	ScePspDateTime pt;

	if (!IsValid4AlignedRange(destTickPtr, 8) || !IsValid4AlignedRange(srcTickPtr, 8))
		return hleLogWarning(LOG_sceRtc, -1, "invalid address");

	ticks_to_time(&pt, ReadUnchecked_U64(srcTickPtr));
	pt.year  += years;
	pt.month += months;
	if (pt.month < 1)
	{
		pt.month += 12;
		pt.year--;
	}
	if (pt.month > 12)
	{
		pt.month -= 12;
		pt.year++;
	}

	if (is_valid_time(&pt))
	{
		/* Did we land on a year that isn't a leap year? */
		if (pt.month == 2 && pt.day == 29 && !is_leap_year(pt.year))
			pt.day = 28;
		WriteUnchecked_U64(time_to_ticks(&pt), destTickPtr);
	}
	return hleLogDebug(LOG_sceRtc, 0);
}

static int sceRtcTickAddMonths(u32 destTickPtr, u32 srcTickPtr, int numMonths)
{
	return add_months(destTickPtr, srcTickPtr, numMonths / 12, numMonths % 12);
}

static int sceRtcTickAddYears(u32 destTickPtr, u32 srcTickPtr, int numYears)
{
	return add_months(destTickPtr, srcTickPtr, numYears, 0);
}

/* The parsers go through the text at *s, and stop where it's something else. */

static bool parse_char(const char **s, char c)
{
	if (**s != c)
		return false;
	(*s)++;
	return true;
}

static bool parse_digits(const char **s, int n, int *value)
{
	*value = 0;
	for (; n > 0; n--, (*s)++)
	{
		if (**s < '0' || **s > '9')
			return false;
		*value = *value * 10 + (**s - '0');
	}
	return true;
}

static bool parse_month(const char **s, int *month)
{
	for (*month = 1; *month <= 12; (*month)++)
	{
		if (strncmp(*s, month_names[*month - 1], 3) == 0)
		{
			*s += 3;
			return true;
		}
	}
	return false;
}

/* HH:MM:SS */
static bool parse_time(const char **s, ScePspDateTime *date)
{
	int hour;
	int minute;
	int second;

	if (!parse_digits(s, 2, &hour) || !parse_char(s, ':') || !parse_digits(s, 2, &minute) || !parse_char(s, ':') || !parse_digits(s, 2, &second))
		return false;
	date->hour   = hour;
	date->minute = minute;
	date->second = second;
	return true;
}

/* A sign, and hours and minutes with or without a colon. */
static bool parse_zone(const char **s, bool colon, int *minutes)
{
	const bool east = **s == '+';
	int hours;

	if (!parse_char(s, '+') && !parse_char(s, '-'))
		return false;
	if (!parse_digits(s, 2, &hours) || (colon && !parse_char(s, ':')) || !parse_digits(s, 2, minutes))
		return false;
	*minutes += hours * 60;
	if (!east)
		*minutes = -*minutes;
	return true;
}

/* 2000-01-31T23:59:59.99+01:00, or with Z for the zone */
static bool parse_rfc3339(const char *s, ScePspDateTime *date, int *zone)
{
	int year;
	int month;
	int day;

	memset(date, 0, sizeof(*date));
	if (!parse_digits(&s, 4, &year) || !parse_char(&s, '-') || !parse_digits(&s, 2, &month) || !parse_char(&s, '-') || !parse_digits(&s, 2, &day))
		return false;
	date->year  = year;
	date->month = month;
	date->day   = day;
	if (!parse_char(&s, 'T') || !parse_time(&s, date))
		return false;
	/* Optional fractional seconds */
	if (parse_char(&s, '.'))
	{
		int digits;

		for (digits = 0; digits < 6; digits++)
		{
			date->microsecond *= 10;
			if (*s >= '0' && *s <= '9')
				date->microsecond += *s++ - '0';
		}
	}
	if (parse_char(&s, 'Z'))
		*zone = 0;
	else if (!parse_zone(&s, true, zone))
		return false;
	/* Must consume entire string */
	return *s == '\0';
}

/* Mon, 31 Jan 2000 23:59:59 +0100 */
static bool parse_rfc2822(const char *s, ScePspDateTime *date, int *zone)
{
	int year;
	int month;
	int day;

	memset(date, 0, sizeof(*date));
	while (*s && *s != ' ' && *s != ',')
		s++;
	if (!parse_char(&s, ',') || !parse_char(&s, ' ') || !parse_digits(&s, 2, &day) || !parse_char(&s, ' ') || !parse_month(&s, &month) || !parse_char(&s, ' ') || !parse_digits(&s, 4, &year) || !parse_char(&s, ' '))
		return false;
	date->year  = year;
	date->month = month;
	date->day   = day;
	return parse_time(&s, date) && parse_char(&s, ' ') && parse_zone(&s, false, zone) && *s == '\0';
}

static int sceRtcParseDateTime(u32 destTickPtr, u32 dateStringPtr)
{
	const char *s = GetCharPointer(dateStringPtr);
	ScePspDateTime date;
	int zone      = 0;

	if (!s || !IsValid4AlignedRange(destTickPtr, 8))
		return hleLogError(LOG_sceRtc, -1, "bad address");
	/* Parse failed - return -1 without modifying destTickPtr. */
	if (!parse_rfc3339(s, &date, &zone) && !parse_rfc2822(s, &date, &zone))
		return hleLogDebug(LOG_sceRtc, -1);
	WriteUnchecked_U64(time_to_ticks(&date) - (u64)((s64)zone * 60 * 1000000), destTickPtr);
	return hleLogDebug(LOG_sceRtc, 0);
}

static int sceRtcGetLastAdjustedTime(u32 tickPtr)
{
	if (IsValid4AlignedRange(tickPtr, 8))
		WriteUnchecked_U64(RTC_LAST_ADJUSTED, tickPtr);
	return hleLogDebug(LOG_sceRtc, 0);
}

static int sceRtcGetLastReincarnatedTime(u32 tickPtr)
{
	if (IsValid4AlignedRange(tickPtr, 8))
		WriteUnchecked_U64(RTC_LAST_REINCARNATED, tickPtr);
	return hleLogDebug(LOG_sceRtc, 0);
}

/* Returns 0 on success, according to Project Diva 2nd jpcsptrace log */
static int sceRtcSetAlarmTick(u32 unknown1, u32 unknown2)
{
	(void)unknown1;
	(void)unknown2;
	return hleLogError(LOG_sceRtc, 0, "UNIMPL");
}

/* "Has the RTC alarm fired?" - we don't model one and sceRtcSetAlarmTick above is a no-op, so the
 * answer is always no. Same as JPCSP, which returns a bare 0. Left unimplemented this returned
 * SCE_KERNEL_ERROR_LIBRARY_NOT_YET_LINKED, and the 3.0x-3.5x VSH took that as "ask the hardware
 * instead" and blocked forever on a syscon reply. */
static int sceRtcIsAlarmed(void)
{
	return hleLogDebug(LOG_sceRtc, 0);
}

/* Real signature per uofw (sceRtc_C2DDBEB5, src/kd/rtc/rtc.c): s32 sceRtcGetAlarmTick(u64 *tick).
 * PPSSPP doesn't track a real hardware RTC alarm, so there's nothing meaningful to report -
 * but leaving this fully unimplemented (NULL in the function table) meant callers got back
 * PPSSPP's uninitialized-memory poison in *tick instead of a real value. On the VSH boot path
 * (see docs/VSHBootInvestigation.md) that poisoned tick was later dereferenced as a pointer by
 * vsh_module's own code, causing a wild-address SIGSEGV. Write a real (zero) tick instead, same
 * as if no alarm were currently set - matches sceRtcSetAlarmTick() above also being a no-op. */
static int sceRtcGetAlarmTick(u32 tickPtr)
{
	if (!IsValidRange(tickPtr, 8))
		return hleLogError(LOG_sceRtc, 0, "bad address");
	WriteUnchecked_U64(0, tickPtr);
	return hleLogDebug(LOG_sceRtc, 0);
}

/* tz is in minutes. The year is the one from before it: a date late in December can come out as
 * one of January in the same year. */
static int format_tick(u32 outPtr, u32 srcTickPtr, int tz, bool rfc3339)
{
	static const char day_names[7][4] = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };
	const unsigned zone               = tz < 0 ? 0u - (unsigned)tz : (unsigned)tz;
	ScePspDateTime pt;
	ScePspDateTime local;
	char text[64];
	u64 ticks;

	/* TODO: Not well tested. */
	if (!IsValidAddress(outPtr) || !IsValid4AlignedRange(srcTickPtr, 8))
		return hleLogError(LOG_sceRtc, -1, "invalid address");

	ticks = ReadUnchecked_U64(srcTickPtr);
	ticks_to_time(&pt, ticks);
	ticks += (u64)((s64)tz * 60 * 1000000);
	ticks_to_time(&local, ticks);

	if (!rfc3339)
		snprintf(text, sizeof(text), "%s, %02d %s %04d %02d:%02d:%02d %c%02u%02u", day_names[ticks / US_PER_DAY % 7], local.day, month_names[local.month - 1], pt.year,
			local.hour, local.minute, local.second, tz < 0 ? '-' : '+', zone / 60, zone % 60);
	else if (tz == 0)
		snprintf(text, sizeof(text), "%04d-%02d-%02dT%02d:%02d:%02d.00Z", pt.year, local.month, local.day, local.hour, local.minute, local.second);
	else
		snprintf(text, sizeof(text), "%04d-%02d-%02dT%02d:%02d:%02d.00%c%02u:%02u", pt.year, local.month, local.day, local.hour, local.minute, local.second,
			tz < 0 ? '-' : '+', zone / 60, zone % 60);
	text[sizeof(text) - 1] = '\0';
	MemcpyToGuest(outPtr, text, (u32)strlen(text) + 1);
	return hleLogDebug(LOG_sceRtc, 0);
}

static int sceRtcFormatRFC2822(u32 outPtr, u32 srcTickPtr, int tz)
{
	return format_tick(outPtr, srcTickPtr, tz, false);
}

static int sceRtcFormatRFC2822LocalTime(u32 outPtr, u32 srcTickPtr)
{
	return format_tick(outPtr, srcTickPtr, (int)zone_seconds() / 60, false);
}

static int sceRtcFormatRFC3339(u32 outPtr, u32 srcTickPtr, int tz)
{
	return format_tick(outPtr, srcTickPtr, tz, true);
}

static int sceRtcFormatRFC3339LocalTime(u32 outPtr, u32 srcTickPtr)
{
	return format_tick(outPtr, srcTickPtr, (int)zone_seconds() / 60, true);
}

HLE_WRAP0(HLE_RET, sceRtcGetTickResolution)
HLE_WRAP1(HLE_RET, sceRtcGetCurrentTick, N)
HLE_WRAP0(HLE_RET64, sceRtcGetAccumulativeTime)
HLE_WRAP2(HLE_RET, sceRtcGetCurrentClock, N, N)
HLE_WRAP1(HLE_RET, sceRtcGetCurrentClockLocalTime, N)
HLE_WRAP2(HLE_RET, sceRtcConvertUtcToLocalTime, N, N)
HLE_WRAP2(HLE_RET, sceRtcConvertLocalTimeToUTC, N, N)
HLE_WRAP1(HLE_RET, sceRtcIsLeapYear, N)
HLE_WRAP2(HLE_RET, sceRtcGetDaysInMonth, N, N)
HLE_WRAP3(HLE_RET, sceRtcGetDayOfWeek, N, N, N)
HLE_WRAP1(HLE_RET, sceRtcCheckValid, N)
HLE_WRAP2(HLE_RET, sceRtcSetTime_t, N, N)
HLE_WRAP2(HLE_RET, sceRtcGetTime_t, N, N)
HLE_WRAP2(HLE_RET, sceRtcSetDosTime, N, N)
HLE_WRAP2(HLE_RET, sceRtcGetDosTime, N, N)
static void Wrap_sceRtcSetWin32FileTime(void) { RETURN(sceRtcSetWin32FileTime(PARAM(0), PARAM64(2))) }
HLE_WRAP2(HLE_RET, sceRtcGetWin32FileTime, N, N)
HLE_WRAP2(HLE_RET, sceRtcSetTick, N, N)
HLE_WRAP2(HLE_RET, sceRtcGetTick, N, N)
HLE_WRAP2(HLE_RET, sceRtcCompareTick, N, N)
static void Wrap_sceRtcTickAddTicks(void) { RETURN(sceRtcTickAddTicks(PARAM(0), PARAM(1), PARAM64(2))) }
static void Wrap_sceRtcTickAddMicroseconds(void) { RETURN(sceRtcTickAddMicroseconds(PARAM(0), PARAM(1), PARAM64(2))) }
static void Wrap_sceRtcTickAddSeconds(void) { RETURN(sceRtcTickAddSeconds(PARAM(0), PARAM(1), PARAM64(2))) }
static void Wrap_sceRtcTickAddMinutes(void) { RETURN(sceRtcTickAddMinutes(PARAM(0), PARAM(1), PARAM64(2))) }
HLE_WRAP3(HLE_RET, sceRtcTickAddHours, N, N, N)
HLE_WRAP3(HLE_RET, sceRtcTickAddDays, N, N, N)
HLE_WRAP3(HLE_RET, sceRtcTickAddWeeks, N, N, N)
HLE_WRAP3(HLE_RET, sceRtcTickAddMonths, N, N, N)
HLE_WRAP3(HLE_RET, sceRtcTickAddYears, N, N, N)
HLE_WRAP3(HLE_RET, sceRtcFormatRFC2822, N, N, N)
HLE_WRAP2(HLE_RET, sceRtcFormatRFC2822LocalTime, N, N)
HLE_WRAP3(HLE_RET, sceRtcFormatRFC3339, N, N, N)
HLE_WRAP2(HLE_RET, sceRtcFormatRFC3339LocalTime, N, N)
HLE_WRAP2(HLE_RET, sceRtcParseDateTime, N, N)
HLE_WRAP2(HLE_RET, sceRtcGetTime64_t, N, N)
static void Wrap_sceRtcSetTime64_t(void) { RETURN(sceRtcSetTime64_t(PARAM(0), PARAM64(2))) }
HLE_WRAP1(HLE_RET, sceRtcGetLastAdjustedTime, N)
HLE_WRAP1(HLE_RET, sceRtcGetLastReincarnatedTime, N)
HLE_WRAP2(HLE_RET, sceRtcSetAlarmTick, N, N)
HLE_WRAP0(HLE_RET, sceRtcIsAlarmed)
HLE_WRAP1(HLE_RET, sceRtcGetAlarmTick, N)

static const HLEFunction sceRtc[] = {
	{0XC41C2853, &Wrap_sceRtcGetTickResolution,        "sceRtcGetTickResolution",        'x', ""   },
	{0X3F7AD767, &Wrap_sceRtcGetCurrentTick,           "sceRtcGetCurrentTick",           'x', "x"  },
	{0X011F03C1, &Wrap_sceRtcGetAccumulativeTime,      "sceRtcGetAccumulativeTime",      'X', ""   },
	{0X029CA3B3, &Wrap_sceRtcGetAccumulativeTime,      "sceRtcGetAccumlativeTime",       'X', ""   },
	{0X4CFA57B0, &Wrap_sceRtcGetCurrentClock,          "sceRtcGetCurrentClock",          'i', "xi" },
	{0XE7C27D1B, &Wrap_sceRtcGetCurrentClockLocalTime, "sceRtcGetCurrentClockLocalTime", 'i', "x"  },
	{0X34885E0D, &Wrap_sceRtcConvertUtcToLocalTime,    "sceRtcConvertUtcToLocalTime",    'i', "xx" },
	{0X779242A2, &Wrap_sceRtcConvertLocalTimeToUTC,    "sceRtcConvertLocalTimeToUTC",    'i', "xx" },
	{0X42307A17, &Wrap_sceRtcIsLeapYear,               "sceRtcIsLeapYear",               'x', "x"  },
	{0X05EF322C, &Wrap_sceRtcGetDaysInMonth,           "sceRtcGetDaysInMonth",           'x', "xx" },
	{0X57726BC1, &Wrap_sceRtcGetDayOfWeek,             "sceRtcGetDayOfWeek",             'x', "xxx"},
	{0X4B1B5E82, &Wrap_sceRtcCheckValid,               "sceRtcCheckValid",               'i', "x"  },
	{0X3A807CC8, &Wrap_sceRtcSetTime_t,                "sceRtcSetTime_t",                'i', "xx" },
	{0X27C4594C, &Wrap_sceRtcGetTime_t,                "sceRtcGetTime_t",                'i', "xp" },
	{0XF006F264, &Wrap_sceRtcSetDosTime,               "sceRtcSetDosTime",               'i', "xx" },
	{0X36075567, &Wrap_sceRtcGetDosTime,               "sceRtcGetDosTime",               'i', "xp" },
	{0X7ACE4C04, &Wrap_sceRtcSetWin32FileTime,         "sceRtcSetWin32FileTime",         'i', "xX" },
	{0XCF561893, &Wrap_sceRtcGetWin32FileTime,         "sceRtcGetWin32FileTime",         'i', "xx" },
	{0X7ED29E40, &Wrap_sceRtcSetTick,                  "sceRtcSetTick",                  'x', "xP" },
	{0X6FF40ACC, &Wrap_sceRtcGetTick,                  "sceRtcGetTick",                  'i', "xP" },
	{0X9ED0AE87, &Wrap_sceRtcCompareTick,              "sceRtcCompareTick",              'i', "xx" },
	{0X44F45E05, &Wrap_sceRtcTickAddTicks,             "sceRtcTickAddTicks",             'i', "xxX"},
	{0X26D25A5D, &Wrap_sceRtcTickAddMicroseconds,      "sceRtcTickAddMicroseconds",      'i', "xxX"},
	{0XF2A4AFE5, &Wrap_sceRtcTickAddSeconds,           "sceRtcTickAddSeconds",           'i', "xxX"},
	{0XE6605BCA, &Wrap_sceRtcTickAddMinutes,           "sceRtcTickAddMinutes",           'i', "xxX"},
	{0X26D7A24A, &Wrap_sceRtcTickAddHours,             "sceRtcTickAddHours",             'i', "xxi"},
	{0XE51B4B7A, &Wrap_sceRtcTickAddDays,              "sceRtcTickAddDays",              'i', "xxi"},
	{0XCF3A2CA8, &Wrap_sceRtcTickAddWeeks,             "sceRtcTickAddWeeks",             'i', "xxi"},
	{0XDBF74F1B, &Wrap_sceRtcTickAddMonths,            "sceRtcTickAddMonths",            'i', "xxi"},
	{0X42842C77, &Wrap_sceRtcTickAddYears,             "sceRtcTickAddYears",             'i', "xxi"},
	{0XC663B3B9, &Wrap_sceRtcFormatRFC2822,            "sceRtcFormatRFC2822",            'i', "xxi"},
	{0X7DE6711B, &Wrap_sceRtcFormatRFC2822LocalTime,   "sceRtcFormatRFC2822LocalTime",   'i', "xx" },
	{0X0498FB3C, &Wrap_sceRtcFormatRFC3339,            "sceRtcFormatRFC3339",            'i', "xxi"},
	{0X27F98543, &Wrap_sceRtcFormatRFC3339LocalTime,   "sceRtcFormatRFC3339LocalTime",   'i', "xx" },
	{0XDFBC5F16, &Wrap_sceRtcParseDateTime,            "sceRtcParseDateTime",            'i', "xx" },
	{0X28E1E988, NULL,                                 "sceRtcParseRFC3339",             '?', ""   },
	{0XE1C93E47, &Wrap_sceRtcGetTime64_t,              "sceRtcGetTime64_t",              'i', "xP" },
	{0X1909C99B, &Wrap_sceRtcSetTime64_t,              "sceRtcSetTime64_t",              'i', "xX" },
	{0X62685E98, &Wrap_sceRtcGetLastAdjustedTime,      "sceRtcGetLastAdjustedTime",      'i', "x"  },
	{0X203CEB0D, &Wrap_sceRtcGetLastReincarnatedTime,  "sceRtcGetLastReincarnatedTime",  'i', "x"  },
	{0X7D1FBED3, &Wrap_sceRtcSetAlarmTick,             "sceRtcSetAlarmTick",             'i', "xx" },
	{0XF5FCC995, NULL,                                 "sceRtcGetCurrentNetworkTick",    '?', ""   },
	{0X81FCDA34, &Wrap_sceRtcIsAlarmed,                "sceRtcIsAlarmed",                'i', ""   },
	{0XFB3B18CD, NULL,                                 "sceRtcRegisterCallback",         '?', ""   },
	{0X6A676D2D, NULL,                                 "sceRtcUnregisterCallback",       '?', ""   },
	{0XC2DDBEB5, &Wrap_sceRtcGetAlarmTick,             "sceRtcGetAlarmTick",             'i', "x"  },
};

static const HLEFunction sceRtc_driver[] = {
	{0XE09880CF, &Wrap_sceRtcSetAlarmTick, "sceRtcSetAlarmTick", 'i', "xx"},
	/* NOTE: new entries go at the end - the syscall opcode in a savestate is an index into this array. */
	{0X54B9C589, &Wrap_sceRtcSetAlarmTick, "sceRtcSetAlarmTick", 'i', "xx"}, /* 6.31 - 6.39 */
	{0X68AED59A, &Wrap_sceRtcSetAlarmTick, "sceRtcSetAlarmTick", 'i', "xx"}, /* 6.00 - 6.20 */
	{0XADAF231F, &Wrap_sceRtcSetAlarmTick, "sceRtcSetAlarmTick", 'i', "xx"}, /* 5.03 - 5.55 */
	{0X55AC1C23, &Wrap_sceRtcSetAlarmTick, "sceRtcSetAlarmTick", 'i', "xx"}, /* 3.95 - 4.05 */
	{0X827BCB3F, &Wrap_sceRtcSetAlarmTick, "sceRtcSetAlarmTick", 'i', "xx"}, /* 3.72 - 3.90 */
	{0X329E8E3A, &Wrap_sceRtcSetAlarmTick, "sceRtcSetAlarmTick", 'i', "xx"}, /* 3.71 */
	/* 3.51 and older didn't renumber it for kernel mode at all - the driver library exports it */
	/* under the same NID as the user-mode one. */
	{0X7D1FBED3, &Wrap_sceRtcSetAlarmTick, "sceRtcSetAlarmTick", 'i', "xx"}, /* 2.71 - 3.51 */
};

void Register_sceRtc(void)
{
	RegisterHLEModule("sceRtc", ARRAY_SIZE(sceRtc), sceRtc);
}

/* sceRtc_driver is the kernel-only alias some firmware modules (e.g. the VSH's
 * sceVshBridge_Driver) import from instead of plain sceRtc - same underlying functions,
 * just also exported under a second, kernel-suffixed module name. Confirmed by cross-
 * checking jpcsp's sceRtc.java, which registers 0xE09880CF as an alternate NID on the exact
 * same sceRtcSetAlarmTick() method (JPCSP doesn't distinguish import module names the way
 * PPSSPP's HLE dispatch does, but the NID->function mapping is the same either way).
 *
 * Sony renumbered the kernel NIDs across firmware versions, so the same function has three of
 * them. All three are the export at rtc.prx+0xB28, which every one of these builds also
 * exports as the user-mode sceRtc/0x7D1FBED3 (sceRtcSetAlarmTick) - that's how they line up.
 * Covering the older two matters for the VSH: without the HLE, sceVshBridge_Driver's alarm
 * call lands in the real rtc.prx, which goes on into syscon.prx and blocks forever on a
 * SceSysconSync semaphore that never gets signalled. */
void Register_sceRtc_driver(void)
{
	RegisterHLEModule("sceRtc_driver", ARRAY_SIZE(sceRtc_driver), sceRtc_driver);
}
