/* Reads of a disc that go on next to the emulation, straight into the guest's memory. The game is told of one some
 * time after it asked: only what isn't there by then is waited for.
 *
 * One thread does all of them, in their order. What else reads a device waits for that first. */

#pragma once

#include <stddef.h>

#include "Common/CommonTypes.h"
#include "Core/FileSystems/BlockDevices.h"

/* For each file system that uses it. Without a thread, reads are done at once. */
void disc_reads_open(void);
void disc_reads_close(void);

/* To be waited for with what they return. 0 if it is done. */
u32 disc_read_start(block_device_t *device, u64 offset, size_t len, u8 *out);
u32 disc_read_start_blocks(block_device_t *device, u32 first, u32 count, u8 *out);
/* 0 is fine. */
void disc_read_wait(u32 read);
/* All of them */
void disc_reads_finish(void);
