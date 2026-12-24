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
#include "Core/HLE/sceDmac.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "GPU/GPUC.h"

static u64 dmacMemcpyDeadline;

void __DmacInit(void) {
	dmacMemcpyDeadline = 0;
}

void __DmacDoState(PointerWrap *p) {
	const int s = state_section(p, "sceDmac", 0, 1);
	if (s == 0) {
		dmacMemcpyDeadline = 0;
		return;
	}

	STATE_DO(p, dmacMemcpyDeadline);

	state_section_end(p, "sceDmac");
}

static int __DmacMemcpy(u32 dst, u32 src, u32 size) {
	bool skip = false;
	if (IsVRAMAddress(src) || IsVRAMAddress(dst)) {
		/* We let the GPU deal with invalid range. */
		skip = gpu_memory_copy(dst, src, size);
	}
	gpu_notify_video_copy(dst, src, size);
	if (!skip && size != 0) {
		mips_invalidate_icache(src, size);
		if (IsValidRange(dst, size) && IsValidRange(src, size)) {
			memcpy(GetPointerWriteUnchecked(dst), GetPointerUnchecked(src), size);
		}
		mips_invalidate_icache(dst, size);
	}

	/* This number seems strangely reproducible. */
	if (size >= 272) {
		/* Approx. 225 MiB/s or 235929600 B/s, so let's go with 236 B/us. */
		int delayUs = size / 236;
		dmacMemcpyDeadline = coretiming_ticks() + (s64)(CPU_HZ / 1000000) * delayUs;
		return delayUs;
	} else {
		return 0;
	}
}

static u32 sceDmacMemcpy(u32 dst, u32 src, u32 size) {
	int delay;
	int result;
	if (size == 0) {
		/* Some games seem to do this frequently. */
		return hleLogDebug(LOG_HLE, SCE_KERNEL_ERROR_INVALID_SIZE, "invalid size");
	}
	if (!IsValidAddress(dst) || !IsValidAddress(src)) {
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_INVALID_POINTER, "invalid address (dst or src)");
	}
	if (dst + size >= 0x80000000 || src + size >= 0x80000000 || size >= 0x80000000) {
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_PRIV_REQUIRED, "illegal size");
	}

	if (dmacMemcpyDeadline > coretiming_ticks()) {
		WARN_LOG(LOG_HLE, "sceDmacMemcpy(dest=%08x, src=%08x, size=%d): overlapping read", dst, src, size);
		/* TODO: Should block, seems like copy doesn't start until previous finishes.
		 * Might matter for overlapping copies. */
	}

	delay = __DmacMemcpy(dst, src, size);
	result = hleLogDebug(LOG_HLE, 0);
	return delay ? hleDelayResult(result, "dmac-memcpy", delay) : delay;
}

static u32 sceDmacTryMemcpy(u32 dst, u32 src, u32 size) {
	int delay;
	int result;
	if (size == 0) {
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_INVALID_SIZE, "invalid size");
	}
	if (!IsValidAddress(dst) || !IsValidAddress(src)) {
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_INVALID_POINTER, "invalid address");
	}
	if (dst + size >= 0x80000000 || src + size >= 0x80000000 || size >= 0x80000000) {
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_PRIV_REQUIRED, "illegal size");
	}

	if (dmacMemcpyDeadline > coretiming_ticks()) {
		return hleLogDebug(LOG_HLE, SCE_KERNEL_ERROR_BUSY, "busy");
	}

	delay = __DmacMemcpy(dst, src, size);
	result = hleLogDebug(LOG_HLE, 0);
	return delay ? hleDelayResult(result, "dmac-memcpy", delay) : delay;
}

HLE_WRAP3(HLE_RET, sceDmacMemcpy, N, N, N)
HLE_WRAP3(HLE_RET, sceDmacTryMemcpy, N, N, N)

static const HLEFunction sceDmac[] = {
	{0x617F3FE6, &Wrap_sceDmacMemcpy, "sceDmacMemcpy", 'x', "xxx"},
	{0xD97F94D8, &Wrap_sceDmacTryMemcpy, "sceDmacTryMemcpy", 'x', "xxx"},
};

void Register_sceDmac(void) {
	RegisterHLEModule("sceDmac", ARRAY_SIZE(sceDmac), sceDmac);
}
