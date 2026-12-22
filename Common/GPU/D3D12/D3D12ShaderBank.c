/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdlib.h>

#include <encodings/rzstd.h>

#include "Common/GPU/D3D12/D3D12ShaderBank.h"
#include "Common/GPU/D3D12/D3D12ShaderBank.inl"

static uint8_t *d3d12_bank_bytes;

bool d3d12_bank_open(void)
{
	uint8_t *bytes;
	size_t wrote = 0;
	if (d3d12_bank_bytes)
		return true;
	bytes = (uint8_t *)malloc(D3D12_BANK_BYTES);
	if (!bytes)
		return false;
	if (rzstd_decode(bytes, D3D12_BANK_BYTES, d3d12_bank_frame, sizeof(d3d12_bank_frame), &wrote) != RZSTD_PROCESS_END
		|| wrote != D3D12_BANK_BYTES)
	{
		free(bytes);
		return false;
	}
	d3d12_bank_bytes = bytes;
	return true;
}

void d3d12_bank_close(void)
{
	free(d3d12_bank_bytes);
	d3d12_bank_bytes = NULL;
}

unsigned d3d12_bank_count(void)
{
	return D3D12_BANK_ENTRIES;
}

uint32_t d3d12_bank_source_crc(void)
{
	return D3D12_BANK_SOURCE_CRC;
}

const d3d12_bank_entry_t *d3d12_bank_entry(unsigned index)
{
	return index < D3D12_BANK_ENTRIES ? &d3d12_bank_entries[index] : NULL;
}

const void *d3d12_bank_container(unsigned index, unsigned mask, size_t *size)
{
	const d3d12_bank_entry_t *entry = d3d12_bank_entry(index);
	unsigned i = 0;
	if (!entry || !entry->count || !d3d12_bank_bytes)
		return NULL;
	if (entry->stage == D3D12_BANK_STAGE_VERTEX)
	{
		while (i < entry->count && entry->mask[i] != mask)
			i++;
		if (i == entry->count)
			return NULL;
	}
	*size = d3d12_bank_blobs[entry->blob[i]][1];
	return d3d12_bank_bytes + d3d12_bank_blobs[entry->blob[i]][0];
}
