/* Copyright (c) 2013- PPSSPP Project.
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

#include <string.h>

#include <retro_endianness.h>

#include "Common/LogC.h"
#include "Core/ELF/PBPReader.h"

/* What is read whole, PARAM.SFO and an updater's archive, is far below this. */
#define PBP_MAX_FILE_SIZE (256 * 1024 * 1024)

bool pbp_reader_open(pbp_reader_t *pbp, file_loader_t *loader)
{
	struct {
		char magic[4];
		u32 version;
		u32 offsets[PBP_NUM_FILES];
	} header;
	int i;

	if (!loader->exists)
	{
		ERROR_LOG(LOG_Loader, "Failed to open PBP file %s", loader->path);
		return false;
	}
	if (file_loader_read(loader, 0, &header, sizeof(header)) != sizeof(header))
	{
		ERROR_LOG(LOG_Loader, "PBP is too small to be valid: %s", loader->path);
		return false;
	}
	if (memcmp(header.magic, "\0PBP", 4) != 0)
	{
		/* Split string so the \x7f escape doesn't swallow the E. */
		if (memcmp(header.magic, "\x7f" "ELF", 4) == 0)
			VERBOSE_LOG(LOG_Loader, "%s: File actually an ELF, not a PBP", loader->path);
		else
			ERROR_LOG(LOG_Loader, "Magic number in %s indicates neither PBP nor ELF: %02x %02x %02x %02x",
				loader->path, (u8)header.magic[0], (u8)header.magic[1], (u8)header.magic[2], (u8)header.magic[3]);
		return false;
	}
	pbp->loader = loader;
	for (i = 0; i < PBP_NUM_FILES; i++)
		pbp->offsets[i] = retro_le_to_cpu32(header.offsets[i]);
	return true;
}

u32 pbp_file_size(const pbp_reader_t *pbp, int file)
{
	const u32 start = pbp->offsets[file];
	/* The last file runs to the end of the PBP, the rest to where the next one starts. */
	const s64 stop  = file + 1 < PBP_NUM_FILES ? (s64)pbp->offsets[file + 1] : pbp->loader->size;
	/* The offsets aren't necessarily in order or even inside the PBP. */
	if (stop < (s64)start || stop > pbp->loader->size)
		return 0;
	if (stop - start > PBP_MAX_FILE_SIZE)
	{
		ERROR_LOG(LOG_Loader, "Bad subfile size: %lld", (long long)(stop - start));
		return 0;
	}
	return (u32)(stop - start);
}

u32 pbp_read_file(const pbp_reader_t *pbp, int file, void *out)
{
	const u32 size = pbp_file_size(pbp, file);
	const u32 got  = size ? (u32)file_loader_read(pbp->loader, pbp->offsets[file], out, size) : 0;
	if (got != size)
		ERROR_LOG(LOG_Loader, "PBP file read truncated: %d -> %d", (int)size, (int)got);
	return got;
}
