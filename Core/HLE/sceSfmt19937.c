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

/* Mersenne Twister random number generator module. */

#define SFMT_MEXP 19937
#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceSfmt19937.h"
#include "ext/sfmt19937/SFMT.h"

static int sceSfmt19937InitGenRand(u32 sfmt, u32 seed) {
	sfmt_t *psfmt;
	if (!IsValidAddress(sfmt)) {
		ERROR_LOG(LOG_HLE, "sceSfmt19937InitGenRand(sfmt=%08x, seed=%08x) - bad address(es)", sfmt, seed);
		return -1;
	}
	INFO_LOG(LOG_HLE, "sceSfmt19937InitGenRand(sfmt=%08x, seed=%08x)", sfmt, seed);

	psfmt = (sfmt_t *)GetPointerUnchecked(sfmt);
	sfmt_init_gen_rand(psfmt, seed);

	return 0;
}

static int sceSfmt19937InitByArray(u32 sfmt, u32 seeds, int seedslen) {
	sfmt_t *psfmt;
	uint32_t *pseeds;
	if (!IsValidAddress(sfmt) || !IsValidAddress(seeds) || !IsValidAddress(seeds + 4 * (seedslen - 1))) {
		ERROR_LOG(LOG_HLE, "sceSfmt19937InitByArray(sfmt=%08x, seeds=%08x, seedslen=%08x)  - bad address(es)", sfmt, seeds, seedslen);
		return -1;
	}
	INFO_LOG(LOG_HLE, "sceSfmt19937InitByArray(sfmt=%08x, seeds=%08x, seedslen=%08x)", sfmt, seeds, seedslen);

	psfmt = (sfmt_t *)GetPointerUnchecked(sfmt);
	pseeds = (uint32_t *)GetPointerUnchecked(seeds);
	sfmt_init_by_array(psfmt, pseeds, seedslen);

	return 0;
}

static u32 sceSfmt19937GenRand32(u32 sfmt) {
	sfmt_t *psfmt;
	u32 ret;
	if (!IsValidAddress(sfmt)) {
		ERROR_LOG(LOG_HLE, "sceSfmt19937GenRand32(sfmt=%08x)  - bad address(es)", sfmt);
		return -1;
	}
	INFO_LOG(LOG_HLE, "sceSfmt19937GenRand32(sfmt=%08x)", sfmt);

	psfmt = (sfmt_t *)GetPointerUnchecked(sfmt);
	ret = sfmt_genrand_uint32(psfmt);

	return ret;
}

static u64 sceSfmt19937GenRand64(u32 sfmt) {
	sfmt_t *psfmt;
	u64 ret;
	if (!IsValidAddress(sfmt)) {
		ERROR_LOG(LOG_HLE, "sceSfmt19937GenRand64(sfmt=%08x)  - bad address(es)", sfmt);
		return -1;
	}
	INFO_LOG(LOG_HLE, "sceSfmt19937GenRand64(sfmt=%08x)", sfmt);

	psfmt = (sfmt_t *)GetPointerUnchecked(sfmt);
	ret = sfmt_genrand_uint64(psfmt);

	return ret;
}

static int sceSfmt19937FillArray32(u32 sfmt, u32 array, int arraylen) {
	sfmt_t *psfmt;
	uint32_t *parray;
	if (!IsValidAddress(sfmt) || !IsValidAddress(array) || !IsValidAddress(array + 4 * (arraylen - 1))) {
		ERROR_LOG(LOG_HLE, "sceSfmt19937FillArray32(sfmt=%08x, ar=%08x, arlen=%08x)  - bad address(es)", sfmt, array, arraylen);
		return -1;
	}
	INFO_LOG(LOG_HLE, "sceSfmt19937FillArray32(sfmt=%08x, ar=%08x, arlen=%08x)", sfmt, array, arraylen);

	psfmt = (sfmt_t *)GetPointerUnchecked(sfmt);
	parray = (uint32_t *)GetPointerUnchecked(array);
	sfmt_fill_array32(psfmt, parray, arraylen);

	return 0;
}

static int sceSfmt19937FillArray64(u32 sfmt, u32 array, int arraylen) {
	sfmt_t *psfmt;
	uint64_t *parray;
	if (!IsValidAddress(sfmt) || !IsValidAddress(array) || !IsValidAddress(array + 8 * (arraylen - 1))) {
		ERROR_LOG(LOG_HLE, "sceSfmt19937FillArray64(sfmt=%08x, ar=%08x, arlen=%08x)  - bad address(es)", sfmt, array, arraylen);
		return -1;
	}
	INFO_LOG(LOG_HLE, "sceSfmt19937FillArray64(sfmt=%08x, ar=%08x, arlen=%08x)", sfmt, array, arraylen);

	psfmt = (sfmt_t *)GetPointerUnchecked(sfmt);
	parray = (uint64_t *)GetPointerUnchecked(array);
	sfmt_fill_array64(psfmt, parray, arraylen);

	return 0;
}

HLE_WRAP2(HLE_RET, sceSfmt19937InitGenRand, N, N)
HLE_WRAP3(HLE_RET, sceSfmt19937InitByArray, N, N, N)
HLE_WRAP1(HLE_RET, sceSfmt19937GenRand32, N)
HLE_WRAP1(HLE_RET64, sceSfmt19937GenRand64, N)
HLE_WRAP3(HLE_RET, sceSfmt19937FillArray32, N, N, N)
HLE_WRAP3(HLE_RET, sceSfmt19937FillArray64, N, N, N)

static const HLEFunction sceSfmt19937[] = {
	{0x161ACEB2, &Wrap_sceSfmt19937InitGenRand, "sceSfmt19937InitGenRand", 'i', "xx"},
	{0xDD5A5D6C, &Wrap_sceSfmt19937InitByArray, "sceSfmt19937InitByArray", 'i', "xxi"},
	{0xB33FE749, &Wrap_sceSfmt19937GenRand32, "sceSfmt19937GenRand32", 'x', "x"},
	{0xD5AC9F99, &Wrap_sceSfmt19937GenRand64, "sceSfmt19937GenRand64", 'X', "x"},
	{0xDB025BFA, &Wrap_sceSfmt19937FillArray32, "sceSfmt19937FillArray32", 'i', "xxi"},
	{0xEE2938C4, &Wrap_sceSfmt19937FillArray64, "sceSfmt19937FillArray64", 'i', "xxi"},
};

void Register_sceSfmt19937(void)
{
	RegisterHLEModule("sceSfmt19937", ARRAY_SIZE(sceSfmt19937), sceSfmt19937);
}
