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

/* Read-only block devices, such as PSP UMD discs: plain images, images wrapped in a DVD-R image,
 * CSO, CHD, and the encrypted ones in PBP files. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Core/FileLoaders/FileLoader.h"

/* A device that uses bigger blocks internally caches and virtualizes. */
#define BLOCK_DEVICE_SECTOR 2048

typedef struct block_device block_device_t;

/* Reads come from one thread at a time. What can't be read is zeroes, and makes them false. */
struct block_device {
	bool (*read_blocks)(block_device_t *device, u32 first, u32 count, u8 *out);
	/* At any alignment. Straight into out where the device can address bytes. */
	bool (*read_bytes)(block_device_t *device, u64 offset, size_t len, u8 *out);
	void (*close)(block_device_t *device);
	file_loader_t *loader;  /* not owned */
	u64 size;               /* uncompressed */
	u32 num_blocks;
	bool is_disc;
	bool reported_error;
	bool error_to_tell;     /* the user */
	/* For DiscReads.h: whether it shares nothing with the rest of the core, and from how many bytes on */
	bool any_thread;
	u32 worth_a_thread;
};

/* After those of DiscReads.h */
bool block_device_read_blocks(block_device_t *device, u32 first, u32 count, u8 *out);
bool block_device_read_bytes(block_device_t *device, u64 offset, size_t len, u8 *out);
/* NULL is fine. */
void block_device_close(block_device_t *device);

/* NULL if it can't be one, with the reason in error. */
block_device_t *block_device_open(file_loader_t *loader, char *error, size_t error_size);

/* Has the user told that the disc is bad, once: by the next block_device_tell_error(), on the emulation thread. */
void block_device_report_error(block_device_t *device);
void block_device_tell_error(block_device_t *device);
/* Both */
void block_device_show_error(block_device_t *device);

/* In Core/PSPLoaders.c. */
void notify_disc_read_error(const char *path);
