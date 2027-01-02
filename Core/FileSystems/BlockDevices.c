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
#include <stdlib.h>
#include <string.h>

#include <encodings/deflate.h>
#include <formats/rchd.h>
#include <retro_atomic.h>
#include <retro_endianness.h>
#include <retro_miscellaneous.h>

#include "Common/Data/Encoding/Inflate.h"
#include "Common/LogC.h"
#include "Common/Thread/Workers.h"
#include "Core/FileSystems/BlockDevices.h"
#include "Core/FileSystems/DiscReads.h"
#include "Core/FileSystems/IsoImage.h"
#include "Core/FileSystems/tlzrc.h"
#include "ext/libkirk/amctrl.h"
#include "ext/libkirk/kirk_engine.h"

#define SECTOR BLOCK_DEVICE_SECTOR

static u16 read_le16(const u8 *p)
{
	return (u16)(p[0] | (p[1] << 8));
}

static u32 read_le32(const u8 *p)
{
	return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

void block_device_close(block_device_t *device)
{
	if (!device)
		return;
	disc_reads_finish();
	device->close(device);
}

void block_device_report_error(block_device_t *device)
{
	if (device->reported_error)
		return;
	device->reported_error = true;
	device->error_to_tell  = true;
}

void block_device_show_error(block_device_t *device)
{
	block_device_report_error(device);
	block_device_tell_error(device);
}

void block_device_tell_error(block_device_t *device)
{
	if (!device->error_to_tell)
		return;
	device->error_to_tell = false;
	notify_disc_read_error(device->loader->path);
}

bool block_device_read_blocks(block_device_t *device, u32 first, u32 count, u8 *out)
{
	bool good;

	disc_reads_finish();
	good = device->read_blocks(device, first, count, out);
	block_device_tell_error(device);
	return good;
}

bool block_device_read_bytes(block_device_t *device, u64 offset, size_t len, u8 *out)
{
	bool good;

	disc_reads_finish();
	good = device->read_bytes(device, offset, len, out);
	block_device_tell_error(device);
	return good;
}

static void device_init(block_device_t *device, file_loader_t *loader, u64 size)
{
	device->loader     = loader;
	device->size       = size;
	device->num_blocks = (u32)(size / SECTOR);
	device->is_disc    = true;
}

/* The partial sectors at either end go through a buffer, the rest straight to out. */
static bool read_bytes_by_block(block_device_t *device, u64 offset, size_t len, u8 *out)
{
	u8 sector[SECTOR];
	u32 block         = (u32)(offset / SECTOR);
	const size_t skip = (size_t)(offset % SECTOR);
	bool ok           = true;
	if (skip != 0 && len > 0)
	{
		const size_t n = len < SECTOR - skip ? len : SECTOR - skip;
		ok = device->read_blocks(device, block++, 1, sector);
		memcpy(out, sector + skip, n);
		out += n;
		len -= n;
	}
	if (len >= SECTOR)
	{
		const u32 count = (u32)(len / SECTOR);
		ok     = device->read_blocks(device, block, count, out) && ok;
		block += count;
		out   += (size_t)count * SECTOR;
		len   -= (size_t)count * SECTOR;
	}
	if (len > 0)
	{
		ok = device->read_blocks(device, block, 1, sector) && ok;
		memcpy(out, sector, len);
	}
	return ok;
}

/* The image as it is in the file, in up to two pieces. PSP UMD images are found wrapped in a
 * DVD-R image, one file in it for each layer. */

typedef struct {
	u64 start;
	u64 size;
} extent_t;

typedef struct {
	block_device_t base;
	extent_t layers[2];
} plain_device_t;

static bool plain_read_bytes(block_device_t *base, u64 offset, size_t len, u8 *out)
{
	const plain_device_t *device = (const plain_device_t *)base;
	int i;
	for (i = 0; i < 2 && len > 0; i++)
	{
		const extent_t *layer = &device->layers[i];
		size_t want, got;
		if (offset >= layer->size)
		{
			offset -= layer->size;
			continue;
		}
		want = layer->size - offset < len ? (size_t)(layer->size - offset) : len;
		got  = file_loader_read(base->loader, layer->start + offset, out, want);
		out += got;
		len -= got;
		if (got != want)
			break;
		offset = 0;
	}
	if (len == 0)
		return true;
	memset(out, 0, len);
	return false;
}

static bool plain_read_blocks(block_device_t *base, u32 first, u32 count, u8 *out)
{
	const u64 offset = (u64)first * SECTOR;
	size_t len       = (size_t)count * SECTOR;
	/* Not every image is a whole number of sectors: tools that build pre-patched ISOs write
	 * images that stop in their last sector, with a file legitimately ending there. The bytes
	 * that are present are real, the rest of the sector is zeroes, and all is well. */
	if (offset < base->size && base->size - offset < len && base->size - offset > len - SECTOR)
	{
		const size_t present = (size_t)(base->size - offset);
		memset(out + present, 0, len - present);
		len = present;
	}
	if (plain_read_bytes(base, offset, len, out))
		return true;
	DEBUG_LOG(LOG_FileSystem, "Could not read %u blocks, at block %u", (unsigned)count, (unsigned)first);
	return false;
}

static void plain_close(block_device_t *base)
{
	free(base);
}

static block_device_t *plain_open(file_loader_t *loader, const extent_t *layers)
{
	plain_device_t *device = (plain_device_t *)calloc(1, sizeof(*device));
	if (!device)
		return NULL;
	device->layers[0]        = layers[0];
	device->layers[1]        = layers[1];
	device->base.read_blocks = plain_read_blocks;
	device->base.read_bytes  = plain_read_bytes;
	device->base.close       = plain_close;
	device_init(&device->base, loader, layers[0].size + layers[1].size);
	device->base.any_thread     = true;
	device->base.worth_a_thread = 16 * 1024;
	return &device->base;
}

/* DVD-R images with UDF */

static bool read_sector(file_loader_t *loader, u32 sector, u8 *out)
{
	return file_loader_read(loader, (u64)sector * SECTOR, out, SECTOR) == SECTOR;
}

/* The one extent a file or a directory has, by its file entry: in bytes within the partition. */
static bool udf_file_extent(file_loader_t *loader, u32 sector, u32 partition, extent_t *extent)
{
	u8 block[SECTOR];
	u32 attr_len, desc;
	if (!read_sector(loader, sector, block) || read_le16(block) != 0x0105)
		return false;
	attr_len = read_le32(block + 0xA8);
	if (read_le32(block + 0xAC) < 8 || attr_len > SECTOR - 0xB0 - 8)
		return false;
	desc          = 0xB0 + attr_len;
	extent->size  = read_le32(block + desc) & 0x3FFFFFFF;
	extent->start = (u64)(partition + read_le32(block + desc + 4)) * SECTOR;
	return extent->size != 0;
}

static bool udf_find_root(file_loader_t *loader, u32 *root, u32 *partition)
{
	u8 block[SECTOR];
	bool have_partition = false;
	bool have_volume    = false;
	u32 length, location, i;
	u32 file_set = 0;

	if (!read_sector(loader, 256, block) || read_le16(block) != 0x0002)
		return false;
	length   = read_le32(block + 16);
	location = read_le32(block + 20);
	for (i = 0; i < length / SECTOR; i++)
	{
		if (!read_sector(loader, location + i, block))
			return false;
		switch (read_le16(block))
		{
		case 0x0005:
			/* Partition Descriptor. */
			*partition     = read_le32(block + 188);
			have_partition = true;
			break;
		case 0x0006:
			/* Logical Volume Descriptor. The file set descriptor sequence is stored in
			 * logicalVolumeContentsUse as an extent_ad. */
			file_set    = read_le32(block + 252);
			have_volume = true;
			break;
		default:
			break;
		}
	}
	if (!have_partition || !have_volume)
		return false;
	if (!read_sector(loader, *partition + file_set, block) || read_le16(block) != 0x0100)
		return false;
	/* In another partition */
	if (read_le16(block + 408) != 0)
		return false;
	*root = *partition + read_le32(block + 404);
	return true;
}

/* 8 or 16 bits a character, by the first byte. */
static bool udf_name_is(const u8 *data, size_t size, const char *name)
{
	const size_t len  = strlen(name);
	const size_t step = size > 0 && data[0] == 16 ? 2 : 1;
	size_t i;
	if (size == 0 || (data[0] != 8 && data[0] != 16) || (size - 1) / step != len)
		return false;
	for (i = 0; i < len; i++)
		if (data[step + i * step] != (u8)name[i])
			return false;
	return true;
}

/* False if this is no such image. */
static bool udf_find_layers(file_loader_t *loader, extent_t *layers)
{
	u32 root, partition;
	u32 sectors[2] = { 0, 0 };
	extent_t extent;
	size_t size, offset;
	u8 *dir;

	if (!udf_find_root(loader, &root, &partition) || !udf_file_extent(loader, root, partition, &extent))
		return false;
	if (extent.start + extent.size > (u64)loader->size)
		return false;
	size = (size_t)extent.size;
	dir  = (u8 *)malloc(size);
	if (!dir)
		return false;
	if (file_loader_read(loader, extent.start, dir, size) != size)
		size = 0;

	for (offset = 0; offset + 38 <= size;)
	{
		const u8 *entry      = dir + offset;
		const u16 crc_len    = read_le16(entry + 10);
		const size_t len     = (16 + (size_t)crc_len + 3) & ~(size_t)3;
		const size_t name    = 38 + (size_t)read_le16(entry + 36);
		const u8 name_len    = entry[19];
		if (len > size - offset)
			break;
		if (read_le16(entry) == 0x0101 && crc_len >= 20 && name + name_len <= size - offset && read_le16(entry + 28) == 0)
		{
			if (udf_name_is(entry + name, name_len, "USER_L0.IMG"))
				sectors[0] = partition + read_le32(entry + 24);
			else if (udf_name_is(entry + name, name_len, "USER_L1.IMG"))
				sectors[1] = partition + read_le32(entry + 24);
		}
		offset += len;
	}
	free(dir);

	if (sectors[0] == 0 || !udf_file_extent(loader, sectors[0], partition, &layers[0]))
		return false;
	if (sectors[1] == 0 || !udf_file_extent(loader, sectors[1], partition, &layers[1]))
		layers[1].size = 0;
	layers[0].size -= layers[0].size % SECTOR;
	layers[1].size -= layers[1].size % SECTOR;
	return layers[0].size + layers[1].size != 0;
}

/* and with ISO9660 */
static bool iso_find_layers(file_loader_t *loader, extent_t *layers)
{
	static const char *const names[2] = { "/USER_L0.IMG", "/USER_L1.IMG" };
	extent_t whole[2];
	block_device_t *device;
	iso_image_t *iso;
	const char *error;
	int i;

	whole[0].start = 0;
	whole[0].size  = (u64)loader->size;
	whole[1].start = 0;
	whole[1].size  = 0;
	device = plain_open(loader, whole);
	if (!device)
		return false;
	iso = iso_image_open(device, &error);
	for (i = 0; i < 2 && iso; i++)
	{
		const iso_entry_t *entry = iso_image_find_str(iso, names[i]);
		layers[i].start = entry ? (u64)entry->first_sector * SECTOR : 0;
		layers[i].size  = entry ? ((u64)entry->size + SECTOR - 1) / SECTOR * SECTOR : 0;
		if (!entry && i == 0)
			break;
	}
	iso_image_close(iso);
	block_device_close(device);
	return i == 2 && layers[0].size + layers[1].size != 0;
}

/* Large reads of a compressed image: its bytes are read by who asks for them, in order, and then the
 * workers decompress them along with it. Each piece of the work has a decoder of its own. */

#define LANES          4
#define PARALLEL_BYTES (32 * 1024)

/* The smallest piece, for no more than that many of them. */
static int lane_share(int count, int lanes)
{
	return (count + lanes - 1) / lanes;
}

static int take_lane(retro_atomic_int_t *taken)
{
	int i;

	for (i = 0; !retro_atomic_cas_int(&taken[i], 0, 1); i = (i + 1) % LANES)
		;
	return i;
}

static void give_lane(retro_atomic_int_t *taken, int lane)
{
	retro_atomic_store_release_int(&taken[lane], 0);
}

static void init_lanes(retro_atomic_int_t *taken)
{
	int i;

	for (i = 0; i < LANES; i++)
		retro_atomic_int_init(&taken[i], 0);
}

/* CSO: an index of where each frame of the image is, compressed or not. */

#define CSO_HEADER_SIZE 0x18  /* most tools do not write it in the header */
#define CSO_READ_BUFFER_SIZE (256 * 1024)
/* The frame size decides how big the buffers are, straight from the header. Real images use 2KB
 * through 64KB; this leaves a lot of room above that and still bounds what a header can cost. */
#define CSO_MAX_FRAME_SIZE (16 * 1024 * 1024)
#define CSO_PLAIN 0x80000000U

typedef struct {
	block_device_t base;
	void *inflate;       /* one rinflate stream, reset per frame */
	void *inflates[LANES];  /* of the workers, if they are used */
	retro_atomic_int_t taken[LANES];
	u32 *index;          /* these three are in one piece with the device */
	u8 *read_buffer;
	u8 *frame_buffer;
	u32 read_buffer_size;
	u32 buffered_frame;  /* the frame in there, num_frames for none */
	u32 frame_size;
	u32 num_frames;
	u8 index_shift;
	u8 block_shift;      /* from block to frame */
} cso_device_t;

static u64 cso_frame_pos(const cso_device_t *device, u32 frame)
{
	return (u64)(device->index[frame] & ~CSO_PLAIN) << device->index_shift;
}

/* What a frame takes in the file. A crafted index may have huge gaps. */
static u32 cso_frame_stored_size(const cso_device_t *device, u32 frame)
{
	const u64 size = cso_frame_pos(device, frame + 1) - cso_frame_pos(device, frame);
	return size < device->read_buffer_size ? (u32)size : device->read_buffer_size;
}

static bool cso_inflate(cso_device_t *device, u32 frame, const u8 *in, u32 in_size, u8 *out)
{
	const s64 produced = InflateWith(device->inflate, -15, in, in_size, out, device->frame_size, NULL);
	if (produced == (s64)device->frame_size)
		return true;
	ERROR_LOG(LOG_Loader, "Inflate frame %u: failed (%d of %u bytes)", (unsigned)frame, (int)produced, (unsigned)device->frame_size);
	block_device_report_error(&device->base);
	if (out == device->frame_buffer)
		device->buffered_frame = device->num_frames;  /* partly overwritten */
	return false;
}

static bool cso_read_block(cso_device_t *device, u32 block, u8 *out)
{
	file_loader_t *loader = device->base.loader;
	const u32 frame       = block >> device->block_shift;
	const u32 offset      = (block & ((1U << device->block_shift) - 1)) * SECTOR;
	const u64 pos         = cso_frame_pos(device, frame);

	if (device->index[frame] & CSO_PLAIN)
	{
		const size_t got = file_loader_read(loader, pos + offset, out, SECTOR);
		if (got < SECTOR)
			memset(out + got, 0, SECTOR - got);
		return true;
	}
	if (device->buffered_frame != frame)
	{
		/* A one-block frame inflates straight into the caller's buffer. */
		u8 *dst        = device->frame_size == SECTOR ? out : device->frame_buffer;
		const u32 size = (u32)file_loader_read(loader, pos, device->read_buffer, cso_frame_stored_size(device, frame));
		if (!cso_inflate(device, frame, device->read_buffer, size, dst))
		{
			memset(out, 0, SECTOR);
			return false;
		}
		if (dst == out)
			return true;
		device->buffered_frame = frame;
	}
	memcpy(out, device->frame_buffer + offset, SECTOR);
	return true;
}

/* A frame kept as it is, its bytes in the file exactly a frame long: one that a read can take
 * from the file straight to where it goes. */
static bool cso_is_plain_frame(const cso_device_t *device, u32 frame)
{
	return (device->index[frame] & CSO_PLAIN) != 0
		&& cso_frame_pos(device, frame + 1) - cso_frame_pos(device, frame) == device->frame_size;
}

typedef struct {
	cso_device_t *device;
	const u8 *raw;       /* what is at raw_pos in the file */
	u64 raw_pos;
	u32 first;
	u8 *out;
	retro_atomic_int_t failed;
} cso_frames_t;

static void cso_inflate_frames(void *arg, int lower, int upper)
{
	cso_frames_t *f      = (cso_frames_t *)arg;
	cso_device_t *device = f->device;
	const u32 frame_size = device->frame_size;
	const int lane       = take_lane(device->taken);
	int i;

	for (i = lower; i < upper; i++)
	{
		const u32 frame = f->first + i;
		const u8 *raw   = f->raw + (size_t)(cso_frame_pos(device, frame) - f->raw_pos);
		u8 *out         = f->out + (size_t)i * frame_size;

		if (device->index[frame] & CSO_PLAIN)
			memcpy(out, raw, frame_size);
		else if (InflateWith(device->inflates[lane], -15, raw, cso_frame_stored_size(device, frame), out, frame_size, NULL) != (s64)frame_size)
		{
			ERROR_LOG(LOG_Loader, "Inflate frame %u: failed", (unsigned)frame);
			memset(out, 0, frame_size);
			retro_atomic_store_relaxed_int(&f->failed, 1);
		}
	}
	give_lane(device->taken, lane);
}

/* How many whole frames from frame on, up to end, are in the file up to pos. */
static u32 cso_frames_up_to(const cso_device_t *device, u32 frame, u32 end, u64 pos)
{
	u32 i = frame;

	while (i < end && cso_frame_pos(device, i + 1) <= pos
			&& (!(device->index[i] & CSO_PLAIN) || cso_is_plain_frame(device, i)))
		i++;
	return i - frame;
}

static bool cso_read_blocks(block_device_t *base, u32 first, u32 count, u8 *out)
{
	cso_device_t *device       = (cso_device_t *)base;
	file_loader_t *loader      = base->loader;
	const u32 blocks_per_frame = 1U << device->block_shift;
	u32 block                  = first;
	u64 buffer_start           = 0;
	u64 buffer_end             = 0;
	u64 read_end;
	u32 frame, last_block, last_frame;

	if (count == 0)
		return true;
	if (first >= base->num_blocks)
	{
		memset(out, 0, (size_t)count * SECTOR);
		return false;
	}
	if (count == 1)
		return cso_read_block(device, first, out);

	if (count > base->num_blocks - first)
	{
		const u32 present = base->num_blocks - first;
		memset(out + (size_t)present * SECTOR, 0, (size_t)(count - present) * SECTOR);
		count = present;
	}
	last_block = first + count - 1;
	last_frame = last_block >> device->block_shift;
	read_end   = cso_frame_pos(device, last_frame + 1);

	for (frame = first >> device->block_shift; frame <= last_frame; frame++)
	{
		const u64 pos      = cso_frame_pos(device, frame);
		const u64 end      = cso_frame_pos(device, frame + 1);
		const u32 stored   = cso_frame_stored_size(device, frame);
		const u32 skip     = block & (blocks_per_frame - 1);
		const u32 left     = last_block - block + 1;
		const u32 blocks   = left < blocks_per_frame - skip ? left : blocks_per_frame - skip;
		const size_t bytes = (size_t)blocks * SECTOR;
		const u8 *raw;

		if (end > buffer_end)
		{
			/* The rest of the request in plain frames, each exactly a frame long, lies in the
			 * file as it is to go out: one read straight to the destination. (A run that stops
			 * short of the end goes through the buffer, with what follows it.) */
			u32 run = frame;
			u32 want, got;
			while (run <= last_frame && cso_is_plain_frame(device, run))
				run++;
			if (run > last_frame)
			{
				const size_t all  = (size_t)left * SECTOR;
				const size_t read = file_loader_read(loader, pos + (u64)skip * SECTOR, out, all);
				if (read < all)
				{
					memset(out + read, 0, all - read);
					block_device_report_error(base);
				}
				break;
			}

			want = stored > CSO_READ_BUFFER_SIZE ? stored : CSO_READ_BUFFER_SIZE;
			if (want > read_end - pos)
				want = (u32)(read_end - pos);
			got = (u32)file_loader_read(loader, pos, device->read_buffer, want);
			if (got < want)
				memset(device->read_buffer + got, 0, want - got);
			buffer_start = pos;
			buffer_end   = pos + got;
		}

		if (skip == 0 && device->inflates[0])
		{
			const u32 frames = cso_frames_up_to(device, frame, (last_block + 1) >> device->block_shift, buffer_end);

			if ((u64)frames * device->frame_size >= PARALLEL_BYTES && frames > 1)
			{
				cso_frames_t job;

				job.device  = device;
				job.raw     = device->read_buffer;
				job.raw_pos = buffer_start;
				job.first   = frame;
				job.out     = out;
				retro_atomic_int_init(&job.failed, 0);
				parallel_range(cso_inflate_frames, &job, 0, (int)frames, lane_share((int)frames, LANES));
				if (retro_atomic_load_relaxed_int(&job.failed))
					block_device_report_error(base);
				block += frames * blocks_per_frame;
				out   += (size_t)frames * device->frame_size;
				frame += frames - 1;
				continue;
			}
		}

		raw = device->read_buffer + (size_t)(pos - buffer_start);
		if (device->index[frame] & CSO_PLAIN)
			memcpy(out, raw + (size_t)skip * SECTOR, bytes);
		else
		{
			/* Whole frames inflate straight into the caller's buffer. */
			u8 *dst = blocks == blocks_per_frame ? out : device->frame_buffer;
			if (!cso_inflate(device, frame, raw, stored, dst))
				memset(out, 0, bytes);
			else if (dst != out)
			{
				memcpy(out, dst + (size_t)skip * SECTOR, bytes);
				/* In case we end up reusing it in a single read later. */
				device->buffered_frame = frame;
			}
		}
		block += blocks;
		out   += bytes;
	}
	return true;
}

static void cso_close(block_device_t *base)
{
	cso_device_t *device = (cso_device_t *)base;
	int i;

	for (i = 0; i < LANES; i++)
		if (device->inflates[i])
			rinflate_free(device->inflates[i]);
	if (device->inflate)
		rinflate_free(device->inflate);
	free(device);
}

static block_device_t *cso_open(file_loader_t *loader, char *error, size_t error_size)
{
	u8 header[CSO_HEADER_SIZE];
	cso_device_t *device;
	u64 total_size, num_frames, index_size, expected_size;
	u32 frame_size, read_buffer_size, padded_frame, i;
	u8 index_shift;

	if (file_loader_read(loader, 0, header, sizeof(header)) != sizeof(header))
	{
		snprintf(error, error_size, "Invalid CSO!");
		return NULL;
	}
	total_size  = read_le32(header + 8) | ((u64)read_le32(header + 12) << 32);
	frame_size  = read_le32(header + 16);
	index_shift = header[21];
	/* CSOv2 isn't actually a thing. It was partially implemented in maxcso but it has never
	 * been in active use. */
	if (header[20] > 1)
	{
		snprintf(error, error_size, "CSO version too high!");
		return NULL;
	}
	if ((frame_size & (frame_size - 1)) != 0 || frame_size < SECTOR || frame_size > CSO_MAX_FRAME_SIZE)
	{
		snprintf(error, error_size, "CSO block size %u unsupported, must be a power of two from one sector to 16 MB", (unsigned)frame_size);
		return NULL;
	}
	/* Bogus above a couple dozen, and the sizes below could overflow. */
	if (index_shift > 20)
	{
		snprintf(error, error_size, "CSO index alignment %d unsupported", index_shift);
		return NULL;
	}
	num_frames = total_size / frame_size + (total_size % frame_size != 0);
	index_size = (num_frames + 1) * 4;
	/* At 2 KB a frame this is 128 GB. */
	if (num_frames >= 0x4000000 || total_size / SECTOR > 0xFFFFFFFFU)
	{
		snprintf(error, error_size, "Invalid CSO header (image is too large)");
		return NULL;
	}
	if (index_size > (u64)loader->size - sizeof(header) || index_size != (size_t)index_size)
	{
		snprintf(error, error_size, "Invalid CSO header (index table is truncated)");
		return NULL;
	}

	/* We might read a bit of alignment too, so be prepared. */
	padded_frame     = frame_size + (1U << index_shift);
	read_buffer_size = padded_frame < CSO_READ_BUFFER_SIZE ? CSO_READ_BUFFER_SIZE : padded_frame;
	device           = (cso_device_t *)malloc(sizeof(*device) + (size_t)index_size + read_buffer_size + padded_frame);
	if (!device)
	{
		snprintf(error, error_size, "CSO: out of memory");
		return NULL;
	}
	memset(device, 0, sizeof(*device));
	device->base.read_blocks = cso_read_blocks;
	device->base.read_bytes  = read_bytes_by_block;
	device->base.close       = cso_close;
	device_init(&device->base, loader, total_size / SECTOR * SECTOR);
	device->base.any_thread     = true;
	device->base.worth_a_thread = 4 * 1024;
	device->index            = (u32 *)(device + 1);
	device->read_buffer      = (u8 *)(device->index + num_frames + 1);
	device->frame_buffer     = device->read_buffer + read_buffer_size;
	device->read_buffer_size = read_buffer_size;
	device->frame_size       = frame_size;
	device->num_frames       = (u32)num_frames;
	device->buffered_frame   = (u32)num_frames;
	device->index_shift      = index_shift;
	for (i = frame_size; i > SECTOR; i >>= 1)
		device->block_shift++;
	init_lanes(device->taken);

	device->inflate = rinflate_new(-15);
	if (!device->inflate)
	{
		snprintf(error, error_size, "CSO: out of memory");
		goto fail;
	}
	if (file_loader_read(loader, sizeof(header), device->index, (size_t)index_size) != (size_t)index_size)
	{
		snprintf(error, error_size, "CSO index can't be read");
		goto fail;
	}
	for (i = 0; i <= device->num_frames; i++)
		device->index[i] = retro_le_to_cpu32(device->index[i]);

	/* Double check that the CSO is not truncated. In most cases, this will be the exact size. */
	expected_size = cso_frame_pos(device, device->num_frames);
	if (expected_size > (u64)loader->size)
	{
		snprintf(error, error_size, "CSO file incomplete: expected %u KB, but is %u KB",
			(unsigned)(expected_size >> 10), (unsigned)(loader->size >> 10));
		goto fail;
	}
	/* Going back, a frame would have a negative size. */
	for (i = 0; i < device->num_frames; i++)
	{
		if ((device->index[i] & ~CSO_PLAIN) > (device->index[i + 1] & ~CSO_PLAIN))
		{
			snprintf(error, error_size, "CSO index is not monotonic at entry %u", (unsigned)i);
			goto fail;
		}
	}
	/* All of them or none. */
	for (i = workers_count() > 1 ? LANES : 0; i > 0; i--)
	{
		device->inflates[i - 1] = rinflate_new(-15);
		if (!device->inflates[i - 1])
			break;
	}
	return &device->base;

fail:
	cso_close(&device->base);
	return NULL;
}

/* Encrypted images in PBP files */

#define NP_BATCH 8

typedef struct {
	u8 mac[16];
	u32 offset;
	u32 size;
	u32 flag;
	u32 unk_1c;
} np_block_t;

typedef struct {
	block_device_t base;
	np_block_t *table;     /* in one piece with the device, with the two buffers */
	u8 *block_buffer;
	u8 *temp_buffer;       /* for as many blocks as batch */
	int batch;
	u32 psar_offset;
	u32 block_sectors;
	u32 num_blocks;        /* of block_sectors */
	u32 buffered_block;    /* num_blocks for none */
	u8 version_key[16];
	u8 header_key[16];
} np_device_t;

/* A block on its way: read, and not decrypted or decompressed yet */
typedef struct {
	u32 index;
	u8 *data;              /* out if it isn't compressed, NULL if it is done */
	u8 *out;
	bool ok;
	bool bad;
} np_work_t;

/* Reads a whole block that is to go to out, by way of temp if it is compressed. */
static void np_start_block(np_device_t *device, np_work_t *w, u32 index, u8 *temp, u8 *out)
{
	const np_block_t *block = &device->table[index];
	const u32 block_size    = device->block_sectors * SECTOR;
	const bool last         = index == device->num_blocks - 1;

	w->index = index;
	w->out   = out;
	w->data  = NULL;
	w->bad   = false;
	/* Demos made by fake_np stop short of the last block. */
	w->ok    = last;
	if (block->unk_1c != 0)
	{
		memset(out, 0, block_size);
		return;
	}
	/* The table isn't otherwise validated. */
	if (block->size > block_size)
	{
		memset(out, 0, block_size);
		w->ok = false;
		return;
	}
	w->data = block->size < block_size ? temp : out;
	if (file_loader_read(device->base.loader, (u64)device->psar_offset + block->offset, w->data, block->size) != block->size)
	{
		memset(out, 0, block_size);
		w->data = NULL;
		return;
	}
	w->ok = true;
}

/* Any thread can do this. */
static void np_finish_block(const np_device_t *device, np_work_t *w)
{
	const np_block_t *block = &device->table[w->index];
	const int block_size    = (int)(device->block_sectors * SECTOR);

	if (!w->data)
		return;
	if ((block->flag & 4) == 0)
	{
		CIPHER_KEY key;
		sceDrmBBCipherInit(&key, 1, device->header_key, device->version_key, block->offset >> 4);
		sceDrmBBCipherUpdate(&key, w->data, (int)block->size);
	}
	if (w->data != w->out)
	{
		const int size = lzrc_decompress(w->out, block_size, w->data, (int)block->size);
		if (size != block_size)
		{
			ERROR_LOG(LOG_Loader, "LZRC decompress error! lzsize=%d", size);
			memset(w->out, 0, block_size);
			w->ok  = false;
			w->bad = true;
		}
	}
}

typedef struct {
	const np_device_t *device;
	np_work_t *works;
} np_batch_t;

static void np_finish_blocks(void *arg, int lower, int upper)
{
	const np_batch_t *batch = (const np_batch_t *)arg;
	int i;

	for (i = lower; i < upper; i++)
		np_finish_block(batch->device, &batch->works[i]);
}

/* Whole blocks to out, no more than batch of them. */
static bool np_read_whole(np_device_t *device, u32 index, int count, u8 *out)
{
	const size_t block_size = (size_t)device->block_sectors * SECTOR;
	np_work_t works[NP_BATCH];
	np_batch_t batch;
	bool ok = true;
	int i;

	for (i = 0; i < count; i++)
		np_start_block(device, &works[i], index + i, device->temp_buffer + i * block_size, out + i * block_size);
	batch.device = device;
	batch.works  = works;
	parallel_range(np_finish_blocks, &batch, 0, count, 1);
	for (i = 0; i < count; i++)
	{
		ok = ok && works[i].ok;
		if (works[i].bad)
			block_device_report_error(&device->base);
	}
	return ok;
}

static bool np_read_blocks(block_device_t *base, u32 first, u32 count, u8 *out)
{
	np_device_t *device = (np_device_t *)base;
	bool ok             = true;
	while (count > 0)
	{
		const u32 index = first / device->block_sectors;
		const u32 skip  = first % device->block_sectors;
		u32 n           = device->block_sectors - skip;
		if (n > count)
			n = count;
		if (index >= device->num_blocks)
		{
			memset(out, 0, (size_t)count * SECTOR);
			return false;
		}
		/* A whole one goes straight to where it is wanted. */
		if (n == device->block_sectors && index != device->buffered_block)
		{
			u32 blocks = count / device->block_sectors;

			blocks = MIN(blocks, device->num_blocks - index);
			blocks = MIN(blocks, (u32)device->batch);
			if (device->buffered_block > index && device->buffered_block < device->num_blocks)
				blocks = MIN(blocks, device->buffered_block - index);
			ok = np_read_whole(device, index, (int)blocks, out) && ok;
			n  = blocks * device->block_sectors;
		}
		else
		{
			if (index != device->buffered_block)
			{
				device->buffered_block = index;
				if (!np_read_whole(device, index, 1, device->block_buffer))
				{
					device->buffered_block = device->num_blocks;
					ok = false;
				}
			}
			memcpy(out, device->block_buffer + (size_t)skip * SECTOR, (size_t)n * SECTOR);
		}
		first += n;
		count -= n;
		out   += (size_t)n * SECTOR;
	}
	return ok;
}

static void np_close(block_device_t *base)
{
	free(base);
}

static block_device_t *np_open(file_loader_t *loader, u32 psar_offset, char *error, size_t error_size)
{
	MAC_KEY mac_key;
	CIPHER_KEY cipher_key;
	u8 version_key[16];
	u8 header_key[16];
	u8 header[256];
	np_device_t *device;
	u32 start, end, sectors, block_sectors, num_blocks, table_offset, i;
	size_t table_size, block_size;
	int batch;

	if (file_loader_read(loader, psar_offset, header, sizeof(header)) != sizeof(header))
	{
		snprintf(error, error_size, "Invalid NPUMDIMG header!");
		return NULL;
	}
	if (memcmp(header, "NPUMDIMG", 8) != 0)
	{
		/* This is not something we can deal with here. Might be an oversized/misdetected
		 * regular PBP. */
		snprintf(error, error_size, "Not a NPDRM PBP ISO");
		return NULL;
	}

	sceDrmBBMacInit(&mac_key, 3);
	sceDrmBBMacUpdate(&mac_key, header, 0xc0);
	bbmac_getkey(&mac_key, header + 0xc0, version_key);

	memcpy(header_key, header + 0xa0, 0x10);
	sceDrmBBCipherInit(&cipher_key, 1, header_key, version_key, 0);
	sceDrmBBCipherUpdate(&cipher_key, header + 0x40, 0x60);

	start         = read_le32(header + 0x54);
	end           = read_le32(header + 0x64);
	block_sectors = read_le32(header + 0x0c);
	table_offset  = read_le32(header + 0x6c);
	if (end < start || end - start == 0xFFFFFFFFU)
	{
		snprintf(error, error_size, "Bad LBA range in header");
		return NULL;
	}
	if (block_sectors == 0 || block_sectors > 4096)
	{
		snprintf(error, error_size, "Bad blockLBAs in header: %08x (%s)", (unsigned)block_sectors, loader->path);
		return NULL;
	}
	if ((s64)table_offset > loader->size)
	{
		snprintf(error, error_size, "Invalid table offset");
		return NULL;
	}
	sectors    = end - start + 1;
	num_blocks = sectors / block_sectors + (sectors % block_sectors != 0);
	if (num_blocks >= 0x1000000 || (u64)num_blocks * sizeof(np_block_t) > (u64)loader->size)
	{
		snprintf(error, error_size, "Invalid NPUMDIMG table size");
		return NULL;
	}
	table_size = (size_t)num_blocks * sizeof(np_block_t);
	block_size = (size_t)block_sectors * SECTOR;

	/* They are 32 KB, but don't have to be. */
	batch      = workers_count() > 1 && block_size <= 128 * 1024 ? NP_BATCH : 1;

	device = (np_device_t *)malloc(sizeof(*device) + table_size + (1 + batch) * block_size);
	if (!device)
	{
		snprintf(error, error_size, "Out of memory");
		return NULL;
	}
	memset(device, 0, sizeof(*device));
	device->base.read_blocks = np_read_blocks;
	device->base.read_bytes  = read_bytes_by_block;
	device->base.close       = np_close;
	device_init(&device->base, loader, (u64)sectors * SECTOR);
	device->base.is_disc     = false;
	device->table            = (np_block_t *)(device + 1);
	device->block_buffer     = (u8 *)device->table + table_size;
	device->temp_buffer      = device->block_buffer + block_size;
	device->batch            = batch;
	device->psar_offset      = psar_offset;
	device->block_sectors    = block_sectors;
	device->num_blocks       = num_blocks;
	device->buffered_block   = num_blocks;
	memcpy(device->version_key, version_key, sizeof(version_key));
	memcpy(device->header_key, header_key, sizeof(header_key));

	if (file_loader_read(loader, (u64)psar_offset + table_offset, device->table, table_size) != table_size)
	{
		snprintf(error, error_size, "Invalid NPUMDIMG table!");
		free(device);
		return NULL;
	}
	for (i = 0; i < num_blocks; i++)
	{
		np_block_t *block = &device->table[i];
		u32 key[4];
		int j;
		for (j = 0; j < 4; j++)
			key[j] = read_le32(block->mac + j * 4);
		block->offset = retro_le_to_cpu32(block->offset) ^ key[2] ^ key[3];
		block->size   = retro_le_to_cpu32(block->size)   ^ key[1] ^ key[2];
		block->flag   = retro_le_to_cpu32(block->flag)   ^ key[0] ^ key[3];
		block->unk_1c = retro_le_to_cpu32(block->unk_1c) ^ key[0] ^ key[1];
	}
	return &device->base;
}

/* CHD. rchd does no I/O: it names the byte ranges it needs and is fed them. Those ranges go
 * straight from the loader into one scratch buffer the decoder borrows, so a hunk's compressed
 * bytes are never copied twice. */

typedef struct {
	block_device_t base;
	rchd_t *chd;
	u8 *scratch;
	size_t scratch_size;
	/* Decoders for the workers, if they are used. The first is chd, and each has a map of the image. */
	rchd_t *chds[LANES];
	int lanes;
	retro_atomic_int_t taken[LANES];
} chd_device_t;

/* What is read at once for the workers, and how many hunks are decoded of it */
#define CHD_WINDOW (1024 * 1024)
#define CHD_BATCH  256
/* For the maps of all but the first, of which the entries are about that large */
#define CHD_MAPS   (32 * 1024 * 1024)
#define CHD_ENTRY  24

static bool chd_serve(chd_device_t *device, rchd_t *chd, const rchd_request_t *req, bool borrow)
{
	size_t got;
	if (req->source != RCHD_SOURCE_SELF)
		return false;
	if (device->scratch_size < req->length)
	{
		/* What it held isn't needed, so nothing is copied. */
		free(device->scratch);
		device->scratch_size = 0;
		device->scratch      = (u8 *)malloc(req->length);
		if (!device->scratch)
			return false;
		device->scratch_size = req->length;
	}
	got = file_loader_read(device->base.loader, req->offset, device->scratch, req->length);
	if (got == 0)
		return false;
	if (borrow)
		return rchd_feed_borrow(chd, req->offset, req->source, device->scratch, got) == RCHD_OK;
	return rchd_feed(chd, device->scratch, got) == RCHD_OK;
}

static const char *chd_error_string(int err)
{
	switch (err)
	{
	case RCHD_ERROR_DATA:        return "invalid data";
	case RCHD_ERROR_PARAM:       return "invalid parameter";
	case RCHD_ERROR_MEM:         return "out of memory";
	case RCHD_ERROR_UNSUPPORTED: return "unsupported format";
	case RCHD_ERROR_CRC:         return "checksum mismatch";
	case RCHD_ERROR_NO_PARENT:   return "parent CHD not supported";
	case RCHD_ERROR_STATE:       return "invalid state";
	default:                     return "error";
	}
}

/* An error of rchd's, or RCHD_OK. */
static int chd_read_here(chd_device_t *device, u64 offset, size_t len, u8 *out)
{
	rchd_request_t req;
	int err = rchd_read_begin(device->chd, offset, out, len);

	if (err != RCHD_OK)
		return err;
	while ((err = rchd_read_step(device->chd, &req)) == RCHD_PENDING)
		if (!chd_serve(device, device->chd, &req, true))
			return RCHD_ERROR_DATA;
	return err;
}

typedef struct {
	chd_device_t *device;
	u64 start;             /* of what of the file is in scratch */
	size_t size;
	u32 first;
	u32 hunk_bytes;
	u8 *out;
	bool done[CHD_BATCH];
} chd_hunks_t;

static bool chd_read_hunk(const chd_hunks_t *h, rchd_t *chd, u32 hunk, u8 *out)
{
	rchd_request_t req;
	int err;

	if (rchd_read_hunk_begin(chd, hunk, out) != RCHD_OK)
		return false;
	while ((err = rchd_read_step(chd, &req)) == RCHD_PENDING)
	{
		if (req.source != RCHD_SOURCE_SELF || req.offset < h->start || req.offset - h->start > h->size
				|| req.length > h->size - (size_t)(req.offset - h->start)
				|| rchd_feed_borrow(chd, req.offset, req.source, h->device->scratch + (size_t)(req.offset - h->start), req.length) != RCHD_OK)
			return false;
	}
	return err == RCHD_OK;
}

static void chd_read_hunks(void *arg, int lower, int upper)
{
	chd_hunks_t *h = (chd_hunks_t *)arg;
	const int lane = take_lane(h->device->taken);
	int i;

	for (i = lower; i < upper; i++)
		h->done[i] = chd_read_hunk(h, h->device->chds[lane], h->first + i, h->out + (size_t)i * h->hunk_bytes);
	give_lane(h->device->taken, lane);
}

/* Reads the bytes of the hunks from first on, up to count. The number of them. */
static int chd_read_window(chd_device_t *device, chd_hunks_t *h, u32 first, u32 count)
{
	u64 start = 0;
	u64 end   = 0;
	u64 used  = 0;
	int i;

	count = MIN(count, CHD_BATCH);
	for (i = 0; i < (int)count; i++)
	{
		rchd_request_t at;
		u64 from, to;

		if (rchd_hunk_location(device->chd, first + i, &at) != RCHD_OK)
			break;
		/* One that isn't compressed, or is the same as another. */
		if (at.length == 0 || at.source != RCHD_SOURCE_SELF)
			continue;
		from = end ? MIN(start, at.offset) : at.offset;
		to   = MAX(end, at.offset + at.length);
		used += at.length;
		if (to - from > CHD_WINDOW || to - from > used * 2 + 65536)
			break;
		start = from;
		end   = to;
	}
	h->start = start;
	h->size  = end > start ? file_loader_read(device->base.loader, start, device->scratch, (size_t)(end - start)) : 0;
	h->first = first;
	return i;
}

/* Whole hunks. What the workers can't do with what was read for them is read here. */
static int chd_read_parallel(chd_device_t *device, u32 first, u32 count, u32 hunk_bytes, u8 *out)
{
	while (count > 0)
	{
		chd_hunks_t h;
		int hunks = chd_read_window(device, &h, first, count);
		int i, next;

		if (hunks < 1)
			hunks = 1;
		memset(h.done, 0, sizeof(h.done));
		h.device     = device;
		h.hunk_bytes = hunk_bytes;
		h.out        = out;
		if (h.size > 0 && hunks > 1)
			parallel_range(chd_read_hunks, &h, 0, hunks, lane_share(hunks, device->lanes));
		for (i = 0; i < hunks; i = next + 1)
		{
			int err;

			for (next = i; next < hunks && !h.done[next]; next++)
				;
			if (next == i)
				continue;
			err = chd_read_here(device, (u64)(first + i) * hunk_bytes, (size_t)(next - i) * hunk_bytes, out + (size_t)i * hunk_bytes);
			if (err != RCHD_OK)
				return err;
		}
		first += hunks;
		count -= hunks;
		out   += (size_t)hunks * hunk_bytes;
	}
	return RCHD_OK;
}

static int chd_read_all(chd_device_t *device, u64 offset, size_t len, u8 *out)
{
	const u32 hunk_bytes = rchd_info(device->chd)->hunk_bytes;
	const u32 into       = (u32)(offset % hunk_bytes);
	const size_t head    = into ? hunk_bytes - into : 0;
	u32 hunks;
	int err = RCHD_OK;

	if (device->lanes < 2 || len < head + PARALLEL_BYTES || len < head + 2 * (size_t)hunk_bytes)
		return chd_read_here(device, offset, len, out);
	hunks = (u32)((len - head) / hunk_bytes);
	if (head)
		err = chd_read_here(device, offset, head, out);
	offset += head;
	out    += head;
	len    -= head;
	if (err == RCHD_OK)
		err = chd_read_parallel(device, (u32)(offset / hunk_bytes), hunks, hunk_bytes, out);
	offset += (u64)hunks * hunk_bytes;
	out    += (size_t)hunks * hunk_bytes;
	len    -= (size_t)hunks * hunk_bytes;
	if (err == RCHD_OK && len)
		err = chd_read_here(device, offset, len, out);
	return err;
}

/* rchd addresses bytes, so any read decodes straight into place. */
static bool chd_read_bytes(block_device_t *base, u64 offset, size_t len, u8 *out)
{
	chd_device_t *device = (chd_device_t *)base;
	size_t present       = len;
	int err;

	if (offset >= base->size)
		present = 0;
	else if (base->size - offset < len)
		present = (size_t)(base->size - offset);
	if (present < len)
		memset(out + present, 0, len - present);
	if (present == 0)
		return len == 0;

	err = chd_read_all(device, offset, present, out);
	if (err != RCHD_OK)
	{
		ERROR_LOG(LOG_Loader, "CHD read failed at %llu (%d bytes): %s", (unsigned long long)offset, (int)present, chd_error_string(err));
		block_device_report_error(base);
		memset(out, 0, present);
		return false;
	}
	return present == len;
}

static bool chd_read_blocks(block_device_t *base, u32 first, u32 count, u8 *out)
{
	return chd_read_bytes(base, (u64)first * SECTOR, (size_t)count * SECTOR, out);
}

static void chd_close(block_device_t *base)
{
	chd_device_t *device = (chd_device_t *)base;
	int i;

	for (i = 1; i < device->lanes; i++)
		rchd_free(device->chds[i]);
	if (device->chd)
		rchd_free(device->chd);
	free(device->scratch);
	free(device);
}

/* RCHD_OK, or why it can't be opened. */
static int chd_open_image(chd_device_t *device, rchd_t *chd)
{
	rchd_request_t req;
	int err;

	while ((err = rchd_open_step(chd, &req)) == RCHD_PENDING)
		if (!chd_serve(device, chd, &req, false))
			return req.source == RCHD_SOURCE_SELF ? RCHD_ERROR_DATA : RCHD_ERROR_NO_PARENT;
	return err;
}

static void chd_open_lanes(chd_device_t *device, const rchd_info_t *info)
{
	const int most = (int)MIN(LANES, 1 + CHD_MAPS / ((u64)info->hunk_count * CHD_ENTRY + 1));
	u8 *scratch;

	init_lanes(device->taken);
	if (workers_count() < 2 || info->compressors[0] == RCHD_CODEC_NONE || most < 2)
		return;
	/* So that none is needed as the game runs. */
	scratch = (u8 *)malloc(CHD_WINDOW);
	if (!scratch)
		return;
	if (device->scratch_size < CHD_WINDOW)
	{
		free(device->scratch);
		device->scratch      = scratch;
		device->scratch_size = CHD_WINDOW;
	}
	else
		free(scratch);
	device->chds[device->lanes++] = device->chd;
	while (device->lanes < most)
	{
		rchd_t *chd = rchd_new();

		if (!chd || chd_open_image(device, chd) != RCHD_OK)
		{
			if (chd)
				rchd_free(chd);
			break;
		}
		device->chds[device->lanes++] = chd;
	}
}

static block_device_t *chd_open(file_loader_t *loader, char *error, size_t error_size)
{
	chd_device_t *device    = (chd_device_t *)calloc(1, sizeof(*device));
	const rchd_info_t *info = NULL;
	int err = RCHD_ERROR_MEM;

	if (!device)
	{
		snprintf(error, error_size, "CHD error: out of memory");
		return NULL;
	}
	device->base.read_blocks = chd_read_blocks;
	device->base.read_bytes  = chd_read_bytes;
	device->base.close       = chd_close;
	device->base.loader      = loader;
	device->chd              = rchd_new();
	if (device->chd)
		err = chd_open_image(device, device->chd);
	if (err == RCHD_OK)
	{
		info = rchd_info(device->chd);
		if (info && info->has_parent)
			err = RCHD_ERROR_NO_PARENT;
		else if (!info || info->unit_bytes != SECTOR)
			err = RCHD_ERROR_UNSUPPORTED;
	}
	if (err != RCHD_OK)
	{
		snprintf(error, error_size, "CHD error: %s: %s", loader->path, chd_error_string(err));
		chd_close(&device->base);
		return NULL;
	}
	device_init(&device->base, loader, info->logical_bytes / SECTOR * SECTOR);
	device->base.any_thread     = true;
	device->base.worth_a_thread = 4 * 1024;
	chd_open_lanes(device, info);
	return &device->base;
}

block_device_t *block_device_open(file_loader_t *loader, char *error, size_t error_size)
{
	block_device_t *device;
	extent_t layers[2];
	u8 header[8];

	error[0] = '\0';
	if (!loader->exists)
	{
		/* Shouldn't get here really. */
		snprintf(error, error_size, "File not readable or doesn't exist");
		return NULL;
	}
	if (loader->is_directory)
	{
		snprintf(error, error_size, "Can't open directory directly as block device: %s", loader->path);
		return NULL;
	}
	if (loader->size < 8)
	{
		snprintf(error, error_size, "File is too small to read the header.");
		return NULL;
	}
	if (file_loader_read(loader, 0, header, 8) != 8)
	{
		snprintf(error, error_size, "Failed to read 8-byte header");
		return NULL;
	}

	if (!memcmp(header, "CISO", 4))
		return cso_open(loader, error, error_size);
	if (!memcmp(header, "MComprHD", 8))
		return chd_open(loader, error, error_size);
	if (!memcmp(header, "\0PBP", 4))
	{
		u8 offset[4];
		if (file_loader_read(loader, 0x24, offset, 4) == 4 && (s64)read_le32(offset) < loader->size)
			return np_open(loader, read_le32(offset), error, error_size);
	}

	/* What is no image wrapped in another should be just a regular ISO file. Let the other
	 * systems take over. */
	if (!udf_find_layers(loader, layers) && !iso_find_layers(loader, layers))
	{
		layers[0].start = 0;
		layers[0].size  = (u64)loader->size;
		layers[1].start = 0;
		layers[1].size  = 0;
	}
	device = plain_open(loader, layers);
	if (!device)
		snprintf(error, error_size, "Out of memory");
	return device;
}
