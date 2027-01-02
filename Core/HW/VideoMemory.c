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

#include "Core/HW/VideoMemory.h"

void video_memory_init(video_memory_t *m, video_memory_protect_t protect, void *context, u32 page_size)
{
	m->count     = 0;
	m->protect   = protect;
	m->context   = context;
	m->page_size = page_size;
}

bool video_memory_set_page_size(video_memory_t *m, u32 page_size)
{
	if (m->count || !page_size || (page_size & (page_size - 1)))
		return false;
	m->page_size = page_size;
	return true;
}

u32 video_memory_canonical(u32 address)
{
	address &= 0x3FFFFFFF;
	if ((address & 0x3F800000) == 0x04000000)
		address &= 0x041FFFFF;
	return address;
}

static bool overlap(u32 a, u32 n, u32 b, u32 m)
{
	return n && m && (u64)a < (u64)b + m && (u64)b < (u64)a + n;
}

/* VRAM mirrors wrap every 2 MiB, including ranges crossing a mirror boundary. */
static bool overlaps_entry(u32 address, u32 size, const video_memory_entry_t *e)
{
	if (address >= 0x04000000 && address < 0x04200000)
	{
		const u32 first = size < 0x04200000 - address ? size : 0x04200000 - address;
		const u32 rest  = size - first < 0x00200000 ? size - first : 0x00200000;

		return overlap(address, first, e->page_address, e->page_bytes)
			|| overlap(0x04000000, rest, e->page_address, e->page_bytes);
	}
	return overlap(address, size, e->page_address, e->page_bytes);
}

bool video_memory_track(video_memory_t *m, u32 address, u32 size, void *owner, video_memory_fill_t fill)
{
	const u32 page_mask = m->page_size - 1;
	video_memory_entry_t *e;
	u64 end, page_end;
	u32 page_address, page_bytes;
	int i;

	address = video_memory_canonical(address);
	if (!size || !owner || !fill || !m->protect || !m->page_size || (m->page_size & page_mask))
		return false;
	end      = (u64)address + size;
	page_end = (end + page_mask) & ~(u64)page_mask;
	if (end > 0xFFFFFFFF || page_end > 0xFFFFFFFF)
		return false;
	page_address = address & ~page_mask;
	page_bytes   = (u32)page_end - page_address;
	/* Shared pages cannot have independent protection lifetimes. */
	for (i = 0; i < m->count;)
	{
		if (m->entries[i].owner != owner && overlaps_entry(page_address, page_bytes, &m->entries[i]))
		{
			if (!video_memory_resolve_owner(m, m->entries[i].owner))
				return false;
			i = 0;
		}
		else
			i++;
	}
	if (m->count == VIDEO_MEMORY_ENTRIES && !video_memory_resolve_owner(m, m->entries[0].owner))
		return false;
	if (!m->protect(m->context, page_address, page_bytes, true))
		return false;
	e               = &m->entries[m->count++];
	e->address      = address;
	e->size         = size;
	e->page_address = page_address;
	e->page_bytes   = page_bytes;
	e->owner        = owner;
	e->fill         = fill;
	return true;
}

bool video_memory_resolve(video_memory_t *m, u32 address, u32 size)
{
	int i;

	address = video_memory_canonical(address);
	for (i = 0; i < m->count;)
	{
		if (overlaps_entry(address, size, &m->entries[i]))
		{
			if (!video_memory_resolve_owner(m, m->entries[i].owner))
				return false;
			i = 0;
		}
		else
			i++;
	}
	return true;
}

bool video_memory_resolve_all(video_memory_t *m)
{
	while (m->count)
		if (!video_memory_resolve_owner(m, m->entries[m->count - 1].owner))
			return false;
	return true;
}

bool video_memory_discard_owner(video_memory_t *m, void *owner)
{
	int i;

	for (i = 0; i < m->count;)
	{
		if (m->entries[i].owner == owner)
		{
			if (!m->protect(m->context, m->entries[i].page_address, m->entries[i].page_bytes, false))
				return false;
			m->entries[i] = m->entries[--m->count];
		}
		else
			i++;
	}
	return true;
}

/* Failed ones must never make stale RAM available to the CPU. */
static void put_back(video_memory_t *m, const video_memory_entry_t *removed, int count)
{
	int i;

	for (i = 0; i < count; i++)
	{
		m->entries[m->count++] = removed[i];
		m->protect(m->context, removed[i].page_address, removed[i].page_bytes, true);
	}
}

bool video_memory_resolve_owner(video_memory_t *m, void *owner)
{
	/* All components of a tiled frame must be writable before its callback runs. */
	video_memory_entry_t removed[VIDEO_MEMORY_ENTRIES];
	int count = 0;
	int i;

	for (i = 0; i < m->count;)
	{
		if (m->entries[i].owner == owner)
		{
			if (!m->protect(m->context, m->entries[i].page_address, m->entries[i].page_bytes, false))
			{
				put_back(m, removed, count);
				return false;
			}
			removed[count++] = m->entries[i];
			m->entries[i]    = m->entries[--m->count];
		}
		else
			i++;
	}
	if (!count || removed[0].fill(owner))
		return true;
	put_back(m, removed, count);
	return false;
}

bool video_memory_prepare_overwrite(video_memory_t *m, u32 address, u32 size)
{
	int i, k;

	address = video_memory_canonical(address);
	for (i = 0; i < m->count;)
	{
		void *owner = m->entries[i].owner;
		bool covered;

		if (!overlaps_entry(address, size, &m->entries[i]))
		{
			i++;
			continue;
		}
		covered = !(address >= 0x04000000 && address < 0x04200000 && (u64)address + size > 0x04200000);
		for (k = 0; k < m->count; k++)
		{
			const video_memory_entry_t *e = &m->entries[k];

			if (e->owner == owner && !(address <= e->address && (u64)address + size >= (u64)e->address + e->size))
				covered = false;
		}
		if (!(covered ? video_memory_discard_owner(m, owner) : video_memory_resolve_owner(m, owner)))
			return false;
		i = 0;
	}
	return true;
}

void video_memory_forget_all(video_memory_t *m)
{
	while (m->count)
	{
		const video_memory_entry_t *e = &m->entries[--m->count];

		m->protect(m->context, e->page_address, e->page_bytes, false);
	}
}

bool video_memory_contains(const video_memory_t *m, u32 address, u32 size)
{
	return video_memory_contains_but(m, address, size, NULL);
}

bool video_memory_contains_but(const video_memory_t *m, u32 address, u32 size, video_memory_fill_t fill)
{
	int i;

	address = video_memory_canonical(address);
	for (i = 0; i < m->count; i++)
		if (m->entries[i].fill != fill && overlaps_entry(address, size, &m->entries[i]))
			return true;
	return false;
}

bool video_memory_contains_owner(const video_memory_t *m, const void *owner)
{
	int i;

	for (i = 0; i < m->count; i++)
		if (m->entries[i].owner == owner)
			return true;
	return false;
}
