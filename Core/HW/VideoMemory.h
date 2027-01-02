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

/* Guest memory whose contents are still on the GPU. Its pages are protected, and filled when something
 * reads or writes them. */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>

#include "Common/CommonTypes.h"

#define VIDEO_MEMORY_ENTRIES 64

/* Writes the pixels to guest memory. False if it can't. */
typedef bool (*video_memory_fill_t)(void *owner);
typedef bool (*video_memory_protect_t)(void *context, u32 address, u32 size, bool protect);

typedef struct
{
	u32 address;
	u32 size;
	u32 page_address;
	u32 page_bytes;
	void *owner;
	video_memory_fill_t fill;
} video_memory_entry_t;

/* One CPU-thread owner. Protection covers every alias, including page padding. */
typedef struct
{
	video_memory_entry_t entries[VIDEO_MEMORY_ENTRIES];
	int count;
	video_memory_protect_t protect;
	void *context;
	u32 page_size;                  /* a power of two */
} video_memory_t;

void video_memory_init(video_memory_t *m, video_memory_protect_t protect, void *context, u32 page_size);
/* Only while nothing is tracked. */
bool video_memory_set_page_size(video_memory_t *m, u32 page_size);
bool video_memory_track(video_memory_t *m, u32 address, u32 size, void *owner, video_memory_fill_t fill);
/* Fills what is there of the range, or all, or all of an owner. False if something could not be. */
bool video_memory_resolve(video_memory_t *m, u32 address, u32 size);
bool video_memory_resolve_all(video_memory_t *m);
bool video_memory_resolve_owner(video_memory_t *m, void *owner);
/* Without filling it. */
bool video_memory_discard_owner(video_memory_t *m, void *owner);
/* Only a full overwrite can discard old pixels; partial writes resolve first. */
bool video_memory_prepare_overwrite(video_memory_t *m, u32 address, u32 size);
void video_memory_forget_all(video_memory_t *m);
bool video_memory_contains(const video_memory_t *m, u32 address, u32 size);
bool video_memory_contains_but(const video_memory_t *m, u32 address, u32 size, video_memory_fill_t fill);
bool video_memory_contains_owner(const video_memory_t *m, const void *owner);
/* Without the bits that only say which alias or mirror it is. */
u32 video_memory_canonical(u32 address);

/* The guest's own. The host's page size, or for tests a larger one to protect with: 0 for the host's own. */
extern u32 g_videoMemoryPageSizeOverride;
bool CanDeferVideoMemory(void);
bool TrackVideoMemory(u32 address, u32 size, void *owner, video_memory_fill_t fill);
bool ResolveAllVideoMemory(void);
bool ResolveVideoMemoryOwner(void *owner);
bool DiscardVideoMemoryOwner(void *owner);
bool PrepareVideoMemoryOverwrite(u32 address, u32 size);
bool HasVideoMemory(u32 address, u32 size);
/* Not counting what fill would fill */
bool HasVideoMemoryBut(u32 address, u32 size, video_memory_fill_t fill);
bool HasVideoMemoryOwner(const void *owner);
void ResetVideoMemory(void);

/* Core/MemMap.c, which knows the views of it. */
bool ProtectVideoPages(u32 address, u32 size, bool protect);
bool VideoGuestAddress(uintptr_t host_address, u32 *guest_address);
