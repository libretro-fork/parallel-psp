/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* The shader bank of Common/GPU/D3D12/D3D12ShaderBank.h for deko3d: the GPU's own
 * code (DKSH), made ahead by Tools/BuildDeko3DShaderBank.py. The Switch and the
 * Switch 2 have a bank each. A shader links with any that has its locations, so
 * each module has one container, for mask 0, and an entry's family is something
 * else: a pixel shader's texture bindings that are arrays, a bit each, or how many
 * distances a vertex shader clips by, and culls by in the high four bits. C89. */
#include <stdlib.h>

#include <encodings/rzstd.h>

#include "Common/GPU/D3D12/D3D12ShaderBank.h"
#ifdef __SWITCH2__
#include "Common/GPU/Deko3D/dksh2.inl"
#else
#include "Common/GPU/Deko3D/dksh1.inl"
#endif

static uint8_t *dksh_bank_bytes;
static d3d12_bank_entry_t dksh_bank_entries[DKSH_BANK_ENTRIES];

bool d3d12_bank_open(void)
{
	uint8_t *bytes;
	size_t wrote = 0;
	unsigned i;
	if (dksh_bank_bytes)
		return true;
	bytes = (uint8_t *)malloc(DKSH_BANK_BYTES);
	if (!bytes)
		return false;
	if (rzstd_decode(bytes, DKSH_BANK_BYTES, dksh_bank_frame, sizeof(dksh_bank_frame), &wrote) != RZSTD_PROCESS_END
		|| wrote != DKSH_BANK_BYTES)
	{
		free(bytes);
		return false;
	}
	for (i = 0; i < DKSH_BANK_ENTRIES; i++)
	{
		dksh_bank_entries[i].stage = dksh_bank_stages[i];
		dksh_bank_entries[i].count = dksh_bank_blobs[i][1] != 0;
		dksh_bank_entries[i].family = dksh_bank_bits[i];
	}
	dksh_bank_bytes = bytes;
	return true;
}

void d3d12_bank_close(void)
{
	free(dksh_bank_bytes);
	dksh_bank_bytes = NULL;
}

unsigned d3d12_bank_count(void)
{
	return DKSH_BANK_ENTRIES;
}

uint32_t d3d12_bank_source_crc(void)
{
	return DKSH_BANK_SOURCE_CRC;
}

const d3d12_bank_entry_t *d3d12_bank_entry(unsigned index)
{
	return index < DKSH_BANK_ENTRIES ? &dksh_bank_entries[index] : NULL;
}

const void *d3d12_bank_container(unsigned index, unsigned mask, size_t *size)
{
	if (index >= DKSH_BANK_ENTRIES || dksh_bank_blobs[index][1] == 0 || !dksh_bank_bytes || mask != 0)
		return NULL;
	*size = dksh_bank_blobs[index][1];
	return dksh_bank_bytes + dksh_bank_blobs[index][0];
}
