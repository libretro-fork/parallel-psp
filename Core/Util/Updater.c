/* Copyright (c) 2026- PPSSPP Project.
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

/* The firmware inside an official PSP updater.
 *
 * Its archive is a flat sequence of encrypted, compressed file records, which the updater installs
 * by running on the PSP. The archive can be walked directly: each record carries its own name,
 * sizes and a PRX-style encryption header, which PrxDecrypter knows. docs/PsarFileFormat.md has
 * the details.
 *
 * Most UMDs carry an updater. It is read a record at a time, through the mounted disc. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/posix_string.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>

#include "Common/Data/Encoding/Inflate.h"
#include "Common/Data/Text/Translate.h"
#include "Common/File/HostFile.h"
#include "Common/LogC.h"
#include "Common/System/OSD.h"
#include "Core/Config.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/ELF/PrxDecrypter.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/MemMapC.h"
#include "Core/Util/PathC.h"
#include "Core/Util/Updater.h"

#include "ext/libkirk/kirk_engine.h"

/* Both files are unwrapped: DATA.BIN is the bare archive, with no PBP around it. */
#define DISC_ARCHIVE "disc0:/PSP_GAME/SYSDIR/UPDATE/DATA.BIN"
#define DISC_SFO     "disc0:/PSP_GAME/SYSDIR/UPDATE/PARAM.SFO"

/* A record is [header][entry]. Already decrypted archives, which only other tools make, have no
 * header at all. */
#define PSAR_MAGIC            0x52415350  /* "PSAR" */
#define PSAR_DECRYPTED_MARKER 0x2C333333
#define PSAR_HEADER_SIZE      0x150
#define PSAR_ENTRY_SIZE       0x110
#define PSAR_NAME_SIZE        (PSAR_ENTRY_SIZE - 4 + 1)
/* The KIRK CMD7 key that hides the PRX tag, the same for every firmware. */
#define PSAR_KEYSEED          0x55
/* The decrypter reads a little past a block. */
#define PSAR_SLACK            0x10
/* No file in an updater comes close: a corrupt one mustn't ask for a huge allocation. */
#define PSAR_MAX_ENTRY_BYTES  (64 * 1024 * 1024)

/* There is a file list for every model, 1 to 12, and in 3.x one for all of them, 0. */
#define MODEL_COUNT 13

/* An install is put together in here, on the same volume, and only swapped into place once it is
 * known to be complete. */
#define STAGING_DIRECTORY "install-staging"

typedef struct buffer
{
	u8 *data;
	size_t size;
} buffer_t;

typedef struct updater
{
	int file;
	u32 pos;
	/* Where the records stop. A few bytes of padding can come after that. */
	u32 limit;
	u32 size;
	u32 overhead;
	bool decrypted;
	bool oldschool;
	int model;
	char version[PSAR_ENTRY_SIZE];

	/* The current entry. What is in it is only decrypted once it is asked for: that is by far
	 * the most expensive thing here, and an archive has well over a thousand of them. */
	char name[PSAR_NAME_SIZE];
	u32 content_pos;
	u32 content_chunk;
	u32 content_size;  /* 0 for a directory */

	buffer_t block;
	buffer_t content;
	/* The file lists: "shortname<separator>path" a line. */
	buffer_t names[MODEL_COUNT];

	int written;
	int failed;
	char error[256];
	char nand[HOST_PATH_SIZE];
	char path[HOST_PATH_SIZE];
	char from[HOST_PATH_SIZE];
} updater_t;

static u32 read_u32(const u8 *p)
{
	u32 value;

	memcpy(&value, p, sizeof(value));
	return value;
}

/* What is in it is gone if it has to grow. */
static bool buffer_reserve(buffer_t *b, size_t size)
{
	if (b->size >= size)
		return true;
	free(b->data);
	b->data = (u8 *)malloc(size);
	b->size = b->data ? size : 0;
	return b->data != NULL;
}

/* The file lists are DES-CBC encrypted, with a PRX blob underneath. This is plain DES with the
 * standard tables, which count from 1. */
static const u8 des_ip[64] =
{
	58,50,42,34,26,18,10,2, 60,52,44,36,28,20,12,4, 62,54,46,38,30,22,14,6, 64,56,48,40,32,24,16,8,
	57,49,41,33,25,17, 9,1, 59,51,43,35,27,19,11,3, 61,53,45,37,29,21,13,5, 63,55,47,39,31,23,15,7 };
static const u8 des_fp[64] =
{
	40,8,48,16,56,24,64,32, 39,7,47,15,55,23,63,31, 38,6,46,14,54,22,62,30, 37,5,45,13,53,21,61,29,
	36,4,44,12,52,20,60,28, 35,3,43,11,51,19,59,27, 34,2,42,10,50,18,58,26, 33,1,41, 9,49,17,57,25 };
static const u8 des_e[48] =
{
	32,1,2,3,4,5, 4,5,6,7,8,9, 8,9,10,11,12,13, 12,13,14,15,16,17,
	16,17,18,19,20,21, 20,21,22,23,24,25, 24,25,26,27,28,29, 28,29,30,31,32,1 };
static const u8 des_p[32] =
{
	16,7,20,21, 29,12,28,17, 1,15,23,26, 5,18,31,10, 2,8,24,14, 32,27,3,9, 19,13,30,6, 22,11,4,25 };
static const u8 des_pc1[56] =
{
	57,49,41,33,25,17, 9, 1,58,50,42,34,26,18, 10, 2,59,51,43,35,27, 19,11, 3,60,52,44,36,
	63,55,47,39,31,23,15, 7,62,54,46,38,30,22, 14, 6,61,53,45,37,29, 21,13, 5,28,20,12, 4 };
static const u8 des_pc2[48] =
{
	14,17,11,24, 1, 5, 3,28,15, 6,21,10, 23,19,12, 4,26, 8, 16, 7,27,20,13, 2,
	41,52,31,37,47,55, 30,40,51,45,33,48, 44,49,39,56,34,53, 46,42,50,36,29,32 };
static const u8 des_shifts[16] =
{ 1,1,2,2,2,2,2,2,1,2,2,2,2,2,2,1 };
static const u8 des_sbox[8][64] =
{
	{ 14,4,13,1,2,15,11,8,3,10,6,12,5,9,0,7,  0,15,7,4,14,2,13,1,10,6,12,11,9,5,3,8,
	   4,1,14,8,13,6,2,11,15,12,9,7,3,10,5,0, 15,12,8,2,4,9,1,7,5,11,3,14,10,0,6,13 },
	{ 15,1,8,14,6,11,3,4,9,7,2,13,12,0,5,10,  3,13,4,7,15,2,8,14,12,0,1,10,6,9,11,5,
	   0,14,7,11,10,4,13,1,5,8,12,6,9,3,2,15, 13,8,10,1,3,15,4,2,11,6,7,12,0,5,14,9 },
	{ 10,0,9,14,6,3,15,5,1,13,12,7,11,4,2,8, 13,7,0,9,3,4,6,10,2,8,5,14,12,11,15,1,
	  13,6,4,9,8,15,3,0,11,1,2,12,5,10,14,7,  1,10,13,0,6,9,8,7,4,15,14,3,11,5,2,12 },
	{  7,13,14,3,0,6,9,10,1,2,8,5,11,12,4,15, 13,8,11,5,6,15,0,3,4,7,2,12,1,10,14,9,
	  10,6,9,0,12,11,7,13,15,1,3,14,5,2,8,4,   3,15,0,6,10,1,13,8,9,4,5,11,12,7,2,14 },
	{  2,12,4,1,7,10,11,6,8,5,3,15,13,0,14,9, 14,11,2,12,4,7,13,1,5,0,15,10,3,9,8,6,
	   4,2,1,11,10,13,7,8,15,9,12,5,6,3,0,14, 11,8,12,7,1,14,2,13,6,15,0,9,10,4,5,3 },
	{ 12,1,10,15,9,2,6,8,0,13,3,4,14,7,5,11,  10,15,4,2,7,12,9,5,6,1,13,14,0,11,3,8,
	   9,14,15,5,2,8,12,3,7,0,4,10,1,13,11,6,  4,3,2,12,9,5,15,10,11,14,1,7,6,0,8,13 },
	{  4,11,2,14,15,0,8,13,3,12,9,7,5,10,6,1, 13,0,11,7,4,9,1,10,14,3,5,12,2,15,8,6,
	   1,4,11,13,12,3,7,14,10,15,6,8,0,5,9,2,  6,11,13,8,1,4,10,7,9,5,0,15,14,2,3,12 },
	{ 13,2,8,4,6,15,11,1,10,9,3,14,5,0,12,7,   1,15,13,8,10,3,7,4,12,5,6,11,0,14,9,2,
	   7,11,4,1,9,12,14,2,0,6,10,13,15,3,5,8,  2,1,14,7,4,10,8,13,15,12,9,0,3,5,6,11 } };

/* One bit per byte throughout: there are a few tens of KB of this in all, and the permutations are
 * much easier to read this way. */
static void bytes_to_bits(const u8 *bytes, int count, u8 *bits)
{
	int i;

	for (i = 0; i < count * 8; i++)
		bits[i] = (bytes[i / 8] >> (7 - i % 8)) & 1;
}

static void permute(const u8 *in, u8 *out, const u8 *table, int count)
{
	int i;

	for (i = 0; i < count; i++)
		out[i] = in[table[i] - 1];
}

static void des_start(u8 subkeys[16][48], const u8 key[8])
{
	u8 bits[64];
	u8 cd[56];
	int round, shift, half;

	bytes_to_bits(key, 8, bits);
	permute(bits, cd, des_pc1, 56);
	for (round = 0; round < 16; round++)
	{
		for (shift = 0; shift < des_shifts[round]; shift++)
		{
			for (half = 0; half < 56; half += 28)
			{
				const u8 first = cd[half];

				memmove(cd + half, cd + half + 1, 27);
				cd[half + 27] = first;
			}
		}
		permute(cd, subkeys[round], des_pc2, 48);
	}
}

static void des_decrypt(u8 subkeys[16][48], const u8 in[8], u8 out[8])
{
	u8 bits[64];
	u8 halves[64];
	int round, i, box;

	bytes_to_bits(in, 8, bits);
	permute(bits, halves, des_ip, 64);

	/* Subkeys in reverse order is what makes this a decrypt. */
	for (round = 15; round >= 0; round--)
	{
		u8 expanded[48];
		u8 substituted[32];
		u8 mixed[32];

		permute(halves + 32, expanded, des_e, 48);
		for (i = 0; i < 48; i++)
			expanded[i] ^= subkeys[round][i];
		for (box = 0; box < 8; box++)
		{
			const u8 *six = expanded + box * 6;
			const int row = (six[0] << 1) | six[5];
			const int column = (six[1] << 3) | (six[2] << 2) | (six[3] << 1) | six[4];
			const u8 value = des_sbox[box][row * 16 + column];

			for (i = 0; i < 4; i++)
				substituted[box * 4 + i] = (value >> (3 - i)) & 1;
		}
		permute(substituted, mixed, des_p, 32);
		for (i = 0; i < 32; i++)
		{
			const u8 next = halves[i] ^ mixed[i];

			halves[i] = halves[32 + i];
			halves[32 + i] = next;
		}
	}

	memcpy(bits, halves + 32, 32);
	memcpy(bits + 32, halves, 32);
	permute(bits, halves, des_fp, 64);
	memset(out, 0, 8);
	for (i = 0; i < 64; i++)
		out[i / 8] |= halves[i] << (7 - i % 8);
}

/* One key and IV per firmware series. */
static const struct
{
	u32 low;
	u32 high;
	u8 iv[8];
} table_keys[] =
{
	{ 0xB730E5C7, 0x95620B49, { 0x9E, 0xA4, 0x33, 0x81, 0x86, 0x0C, 0x52, 0x85 } },
	{ 0x45C9DC95, 0x5A7B3D9D, { 0xB2, 0xFE, 0xD9, 0x79, 0x8A, 0x02, 0xB1, 0x87 } },
	{ 0x6F20585A, 0x4CCE495B, { 0x81, 0x08, 0xC1, 0xF2, 0x35, 0x98, 0x69, 0xB0 } },
	{ 0x620BF15A, 0x73F45262, { 0x6D, 0x52, 0x1B, 0xA3, 0xC2, 0x36, 0xF9, 0x2B } },
	{ 0xFD9D4498, 0xA664C8F8, { 0xDB, 0x4E, 0x79, 0x41, 0xF5, 0x97, 0x30, 0xAD } },
	{ 0x3D6426E7, 0xD7BD7481, { 0xA6, 0x83, 0x0C, 0x2F, 0x63, 0x0B, 0x96, 0x29 } },
};

static int table_key(const char *version)
{
	if (!strncmp(version, "3.8", 3) || !strncmp(version, "3.9", 3))
		return 1;
	if (version[0] >= '4' && version[0] <= '6' && version[1] == '.')
		return version[0] - '2';
	return 0;
}

/* In place. The length of the text in it, or not above 0 if it isn't a file list. */
static int decrypt_name_table(u8 *table, u32 size, int index)
{
	u8 subkeys[16][48];
	u8 key[8];
	u8 previous[8];
	u32 offset;
	int i;

	for (i = 0; i < 4; i++)
	{
		key[i] = (u8)(table_keys[index].high >> (24 - i * 8));
		key[4 + i] = (u8)(table_keys[index].low >> (24 - i * 8));
	}
	des_start(subkeys, key);

	memcpy(previous, table_keys[index].iv, 8);
	for (offset = 0; offset + 8 <= size; offset += 8)
	{
		u8 *at = table + offset;
		u8 cipher[8];

		memcpy(cipher, at, 8);
		des_decrypt(subkeys, cipher, at);
		for (i = 0; i < 8; i++)
			at[i] ^= previous[i];
		memcpy(previous, cipher, 8);
	}

	return pspDecryptPRX(table, table, size, NULL);
}

/* Entries have a path, "flash0:/...", up to 2.x. Later ones are named by the file lists:
 *
 * 6.x has a five digit number, where "00001" to "00012" are the lists of the models and any of
 * them can name the rest.
 *
 * 3.x has a group before it, "com:00123" or "01g:00005": "com" for the files that every model
 * gets. "<group>:00000" is the list of that group, which has just the numbers.
 *
 * Gives the model, 0 for "com" and in 6.x. */
static bool split_name(const char *name, int *model, int *number, bool *grouped)
{
	const char *digits = strchr(name, ':');
	int i;

	*model = 0;
	*number = 0;
	*grouped = digits != NULL;
	if (!digits)
		digits = name;
	else
	{
		if (digits - name != 3)
			return false;
		if (strncmp(name, "com", 3))
		{
			if (name[2] != 'g' || name[0] < '0' || name[0] > '9' || name[1] < '0' || name[1] > '9')
				return false;
			*model = (name[0] - '0') * 10 + name[1] - '0';
		}
		digits++;
	}

	if (strlen(digits) != 5)
		return false;
	for (i = 0; i < 5; i++)
	{
		if (digits[i] < '0' || digits[i] > '9')
			return false;
		*number = *number * 10 + digits[i] - '0';
	}
	return true;
}

/* The path that a list has for a short name, NULL without one. */
static const char *find_name(const buffer_t *list, const char *name, size_t *length)
{
	const size_t name_length = strlen(name);
	const char *line = (const char *)list->data;
	const char *end = line + list->size;

	while (line < end)
	{
		const char *stop = line;

		while (stop < end && *stop != '\r' && *stop != '\n')
			stop++;
		/* 6.x separates with a comma, 3.x with a bar. */
		if ((size_t)(stop - line) > name_length && !memcmp(line, name, name_length) &&
			(line[name_length] == ',' || line[name_length] == '|'))
		{
			*length = stop - line - name_length - 1;
			return line + name_length + 1;
		}
		line = stop + 1;
	}
	return NULL;
}

/* Decrypts a record into out, which has room for it. What it gives, or not above 0. */
static int read_block(updater_t *u, u32 offset, u32 size, buffer_t *out)
{
	u32 slack;
	int decrypted;

	if (size == 0 || size > PSAR_MAX_ENTRY_BYTES + PSAR_HEADER_SIZE || offset >= u->size || size > u->size - offset)
		return -1;
	if (!buffer_reserve(out, (size_t)size + PSAR_SLACK))
		return -1;

	/* It uses what it finds in the slack, so it gets the real bytes, unless the archive ends. */
	slack = MIN(PSAR_SLACK, u->size - offset - size);
	memset(out->data + size, 0, PSAR_SLACK);
	if (pspfs_seek(u->file, offset, FILEMOVE_BEGIN) != (s64)offset ||
		pspfs_read(u->file, out->data, size + slack, NULL) < (s64)size)
		return -1;
	if (u->decrypted)
		return (int)size;

	if (!u->oldschool)
	{
		u8 mangled[0x130];

		if (size < PSAR_HEADER_SIZE)
			return -1;
		memcpy(mangled, out->data + 0x20, sizeof(mangled));
		kirk7(out->data + 0x20, mangled, sizeof(mangled), PSAR_KEYSEED);
	}

	decrypted = pspDecryptPRX(out->data, out->data, size, NULL);
	if (decrypted <= 0)
		WARN_LOG(LOG_Loader, "PSAR: block at %u (%u bytes) failed to decrypt: %d, tag %08x", offset, size, decrypted, read_u32(out->data + 0xD0));
	return decrypted;
}

static void updater_close(updater_t *u)
{
	int i;

	if (!u)
		return;
	if (u->file >= 0)
		pspfs_close(u->file);
	free(u->block.data);
	free(u->content.data);
	for (i = 0; i < MODEL_COUNT; i++)
		free(u->names[i].data);
	free(u);
}

/* Reads the first two blocks: false, with an error, if it isn't a whole archive. */
static bool read_start(updater_t *u)
{
	u8 head[0x40];
	const char *text;
	const char *comma;
	u32 declared;
	int decoded;

	if (pspfs_read(u->file, head, sizeof(head), NULL) != sizeof(head) || read_u32(head) != PSAR_MAGIC)
	{
		/* Very common: a PSN release has the updater's directory entry, but zeroes in the file. */
		strlcpy(u->error, "Not a PSAR archive", sizeof(u->error));
		return false;
	}
	u->oldschool = head[4] == 1;
	u->decrypted = read_u32(head + 0x20) == PSAR_DECRYPTED_MARKER;
	u->overhead = u->decrypted ? 0 : PSAR_HEADER_SIZE;

	/* Without this a short archive looks like a smaller complete one: half a firmware. */
	declared = read_u32(head + 8);
	if (declared > u->size)
	{
		snprintf(u->error, sizeof(u->error), "Truncated archive: it declares %u bytes but only %u are here", declared, u->size);
		return false;
	}
	u->limit = declared >= 0x40 ? declared : u->size;

	decoded = read_block(u, 0x10, u->overhead + PSAR_ENTRY_SIZE, &u->block);
	if (decoded != PSAR_ENTRY_SIZE)
	{
		snprintf(u->error, sizeof(u->error), "Couldn't decrypt the PSAR's first block (got %d)", decoded);
		return false;
	}
	/* A text that ends in the firmware's version: "...,6.61". */
	u->block.data[PSAR_ENTRY_SIZE] = 0;
	text = (const char *)u->block.data + 0x10;
	comma = strrchr(text, ',');
	strlcpy(u->version, comma ? comma + 1 : text, sizeof(u->version));
	u->pos = 0x10 + u->overhead + PSAR_ENTRY_SIZE;

	if (u->decrypted)
	{
		decoded = read_block(u, u->pos, read_u32(u->block.data + 0x90), &u->content);
		u->pos += decoded;
	}
	else if (!u->oldschool)
	{
		/* Its size is nowhere, so the ones that real updaters have are tried. 100 covers most,
		 * 2.7x is bigger, and some have it in the first block. */
		u32 sizes[3];
		int i;

		sizes[0] = 100;
		sizes[1] = 144;
		sizes[2] = u->block.data[0x90] | (u->block.data[0x91] << 8);
		for (i = 0, decoded = 0; i < 3 && decoded <= 0; i++)
		{
			if (sizes[i])
				decoded = read_block(u, u->pos, u->overhead + sizes[i], &u->content);
		}
		u->pos += u->overhead + ((decoded + 15) & ~15);
	}
	if (decoded <= 0)
	{
		strlcpy(u->error, "Couldn't read the PSAR's second block", sizeof(u->error));
		return false;
	}
	return true;
}

/* NULL if the disc has none, or it can't be read. */
static updater_t *updater_open(void)
{
	PSPFileInfo info;
	updater_t *u;

	if (!pspfs_info(DISC_ARCHIVE, &info) || info.size < 0x40)
		return NULL;
	u = (updater_t *)calloc(1, sizeof(*u));
	if (!u)
		return NULL;
	u->size = (u32)info.size;
	/* What a list for another model has isn't part of the firmware that the core says it is. */
	u->model = g_Config.iPSPModel == PSP_MODEL_FAT ? 1 : 2;
	psp_directory(NAND_DIRECTORY, u->nand, sizeof(u->nand));
	u->file = pspfs_open(DISC_ARCHIVE, FILEACCESS_READ);
	if (u->file < 0 || !read_start(u))
	{
		INFO_LOG(LOG_Loader, "Can't use the updater on the disc: %s", u->error);
		updater_close(u);
		return NULL;
	}
	return u;
}

/* 1: there is one. 0: there are no more. -1: failed, with an error. */
static int next_entry(updater_t *u)
{
	int decoded;
	u32 chunk;

	/* Stops when what is left can't hold a whole record. */
	if ((u64)u->pos + u->overhead + PSAR_ENTRY_SIZE > u->limit)
		return 0;
	decoded = read_block(u, u->pos, u->overhead + PSAR_ENTRY_SIZE, &u->block);
	if (decoded != PSAR_ENTRY_SIZE)
	{
		snprintf(u->error, sizeof(u->error), "Couldn't decrypt the entry at %u (got %d)", u->pos, decoded);
		return -1;
	}
	/* If this isn't zero, the place in the archive is lost. */
	if (read_u32(u->block.data + 0x100) != 0)
	{
		snprintf(u->error, sizeof(u->error), "Malformed entry at %u", u->pos);
		return -1;
	}

	memcpy(u->name, u->block.data + 4, PSAR_NAME_SIZE - 1);
	u->pos += u->overhead + PSAR_ENTRY_SIZE;
	chunk = read_u32(u->block.data + 0x104);
	u->content_pos = u->pos;
	u->content_chunk = chunk;
	u->content_size = read_u32(u->block.data + 0x108);
	if (u->content_size > PSAR_MAX_ENTRY_BYTES || chunk > u->size - u->pos)
	{
		snprintf(u->error, sizeof(u->error), "Entry '%.64s' claims an unreasonable size (%u)", u->name, u->content_size);
		return -1;
	}
	u->pos += chunk;
	return 1;
}

/* What is in the current entry, content_size bytes to be freed, or NULL. */
static u8 *entry_data(updater_t *u)
{
	const int decoded = read_block(u, u->content_pos, u->content_chunk, &u->content);
	const u8 *in = u->content.data;
	u8 *data;

	if (decoded <= 0)
		return NULL;
	/* The others there can be are KL4E, KL3E and LZR, which no updater has been seen to use. */
	if (decoded < 4 || in[0] != 0x78 || in[1] != 0x9C)
	{
		WARN_LOG(LOG_Loader, "PSAR: '%s' has an unknown compression", u->name);
		return NULL;
	}
	data = (u8 *)malloc(u->content_size);
	if (data && InflateBuffer(15, in, decoded, data, u->content_size, NULL) != (int64_t)u->content_size)
	{
		WARN_LOG(LOG_Loader, "PSAR: inflate failed for '%s'", u->name);
		free(data);
		data = NULL;
	}
	return data;
}

/* The list is of data's own memory if it is one. */
static bool take_name_table(updater_t *u, int model, u8 *data)
{
	int length;

	if (u->content_size < 8)
		return false;
	length = decrypt_name_table(data, u->content_size, table_key(u->version));
	if (length <= 0 || (u32)length > u->content_size)
		return false;
	free(u->names[model].data);
	u->names[model].data = data;
	u->names[model].size = length;
	return true;
}

/* The path of an entry, "flash0:/font/ltn0.pgf", NULL for another model's. No list having it is
 * worth writing out under its short name: *named is false then. */
static const char *entry_path(const updater_t *u, char *path, size_t size, bool *named)
{
	const char *found;
	size_t length = 0;
	int model, number;
	bool grouped;

	*named = true;
	if (strstr(u->name, ":/"))
		found = u->name;
	else
	{
		split_name(u->name, &model, &number, &grouped);
		if (grouped)
		{
			if (model != 0 && model != u->model)
				return NULL;
			found = find_name(&u->names[model], strchr(u->name, ':') + 1, &length);
		}
		else
		{
			found = find_name(&u->names[u->model], u->name, &length);
			if (!found && u->names[u->model].data)
				return NULL;
		}
	}
	if (!found || !*found)
	{
		*named = false;
		found = u->name;
	}
	if (found == u->name)
		length = strlen(found);

	/* 3.x has "flash0/font/ltn0.pgf". */
	if (length > 6 && !strncasecmp(found, "flash", 5) && found[5] >= '0' && found[5] <= '9' && found[6] == '/')
		snprintf(path, size, "%.6s:%.*s", found, (int)length - 6, found + 6);
	else
		snprintf(path, size, "%.*s", (int)length, found);
	return path;
}

/* Puts what the archive calls name into the directory: "flash0/font/ltn0.pgf". The name comes from
 * a file that isn't ours, so it mustn't get out of there. */
static bool write_entry(updater_t *u, const char *directory, const char *name, const u8 *data)
{
	size_t length = strlcpy(u->path, directory, sizeof(u->path));
	size_t start;
	char *slash;
	bool ok;

	if (length >= sizeof(u->path) - 1)
		return false;
	u->path[length++] = '/';
	start = length;
	for (; *name; name++)
	{
		const char c = *name == ':' || *name == '\\' ? '/' : *name;

		if (c == '/' && u->path[length - 1] == '/')
			continue;
		if (length >= sizeof(u->path) - 1)
			return false;
		u->path[length++] = c;
	}
	u->path[length] = 0;
	if (length == start || strstr(u->path + start, ".."))
	{
		ERROR_LOG(LOG_Loader, "PSAR: refusing to write '%s'", u->path + start);
		return false;
	}

	slash = strrchr(u->path, '/');
	*slash = 0;
	ok = host_make_dir(u->path);
	*slash = '/';
	if (!ok || !filestream_write_file(u->path, data, u->content_size))
	{
		ERROR_LOG(LOG_Loader, "PSAR: couldn't write '%s'", u->path);
		return false;
	}
	return true;
}

/* Those whose path begins with prefix, or all of them without one. False if the archive can't be
 * read any further. */
static bool unpack(updater_t *u, const char *directory, const char *prefix)
{
	char name[1024];
	int result;

	INFO_LOG(LOG_Loader, "Unpacking firmware %s", u->version);
	while ((result = next_entry(u)) > 0)
	{
		int model, number;
		bool grouped, named;
		u8 *data = NULL;

		if (!u->content_size)
			continue;

		/* The lists come before what they name. Which numbers are lists varies: 6.61 has 1 to
		 * 11, 6.00 has files in there. Those don't decrypt. */
		if (split_name(u->name, &model, &number, &grouped) &&
			(grouped ? number == 0 && model < MODEL_COUNT : number >= 1 && number < MODEL_COUNT))
		{
			data = entry_data(u);
			if (data && take_name_table(u, grouped ? model : number, data))
				continue;
			free(data);
			data = NULL;
		}

		if (!entry_path(u, name, sizeof(name), &named))
			continue;
		if (prefix && (!named || strncasecmp(name, prefix, strlen(prefix))))
			continue;

		data = entry_data(u);
		if (data && write_entry(u, directory, name, data))
			u->written++;
		else
		{
			ERROR_LOG(LOG_Loader, "PSAR: couldn't unpack '%s'", u->name);
			u->failed++;
		}
		free(data);
	}
	if (result < 0)
		ERROR_LOG(LOG_Loader, "PSAR: %s", u->error);
	return result == 0;
}

/* "6.61" is 661 and "5.5" is 550. 0 if it isn't a version, which is older than every real one. */
static int version_number(const char *version, size_t length)
{
	int number = 0;
	size_t dot = 0;
	size_t i;

	for (i = 0; i < length; i++)
	{
		if (version[i] == '.' && !dot && i)
			dot = i;
		else if (version[i] >= '0' && version[i] <= '9' && number < 100000)
			number = number * 10 + version[i] - '0';
		else
			return 0;
	}
	if (!dot || length - dot < 2 || length - dot > 3)
		return 0;
	return length - dot == 2 ? number * 10 : number;
}

int disc_updater_version(void)
{
	param_sfo_t sfo;
	size_t size = 0;
	int version = 0;
	u8 *file;

	if (!pspfs_exists(DISC_ARCHIVE))
		return 0;
	/* Its title is "PSP(tm) Update ver 3.95". */
	file = pspfs_read_file(DISC_SFO, &size, true);
	memset(&sfo, 0, sizeof(sfo));
	if (file && sfo_read(&sfo, file, size))
	{
		const char *title = sfo_text(&sfo, "TITLE");
		const char *space = strrchr(title, ' ');

		if (space)
			title = space + 1;
		version = version_number(title, strlen(title));
	}
	sfo_clear(&sfo);
	free(file);

	/* That file is empty on a fair number of discs. The archive has it too. */
	if (!version)
	{
		updater_t *u = updater_open();

		if (u)
			version = version_number(u->version, strlen(u->version));
		updater_close(u);
	}
	return version;
}

bool disc_updater_install(const char *prefix)
{
	updater_t *u = updater_open();
	bool installed;

	if (!u)
		return false;
	installed = unpack(u, u->nand, prefix) && u->written > 0;
	/* There is no list of them for the model that the core says it is. */
	if (!installed)
		WARN_LOG(LOG_Loader, "The disc's updater had none of %s for this PSP model", prefix);
	else
		INFO_LOG(LOG_Loader, "Installed %d files of %s from the disc's %s updater", u->written, prefix, u->version);
	updater_close(u);
	return installed;
}

/* path is to be used at once. */
static char *nand_path(updater_t *u, const char *name)
{
	fill_pathname_join(u->path, u->nand, name, sizeof(u->path));
	return u->path;
}

static bool remove_directory(updater_t *u, const char *name)
{
	char *path = nand_path(u, name);

	if (!path_is_valid(path) || host_delete_dir(path, sizeof(u->path)))
		return true;
	snprintf(u->error, sizeof(u->error), "Couldn't erase %s", name);
	return false;
}

/* Everything that can fail has been done by now, so an interruption that leaves half a NAND has
 * only these few renames to happen in. Two firmwares can't be merged: files that the new one
 * doesn't have would stay and still get loaded. */
static bool swap_into_place(updater_t *u)
{
	host_dir_t dir;
	host_file_info_t info;
	bool ok = true;

	if (!remove_directory(u, "flash0") || !remove_directory(u, "flash1") || !remove_directory(u, "ipl"))
		return false;
	fill_pathname_join(u->from, u->nand, STAGING_DIRECTORY, sizeof(u->from));
	if (!host_dir_open(&dir, u->from, sizeof(u->from)))
		return false;
	while (ok && host_dir_next(&dir, &info))
	{
		if (host_name_is_dots(dir.name))
			continue;
		nand_path(u, dir.name);
		/* A loose file isn't in one of the three. */
		if (path_is_valid(u->path))
			ok = info.is_directory ? host_delete_dir(u->path, sizeof(u->path)) : host_delete_file(u->path);
		ok = ok && host_rename(u->from, nand_path(u, dir.name));
		if (!ok)
			snprintf(u->error, sizeof(u->error), "Couldn't move %.200s into place", dir.name);
	}
	host_dir_close(&dir);
	return ok;
}

/* What is there is only erased once the new one is complete on disk. That needs room for both. */
static bool install(updater_t *u)
{
	bool ok;

	/* One that was interrupted can have left something. */
	if (!remove_directory(u, STAGING_DIRECTORY))
		return false;
	fill_pathname_join(u->from, u->nand, STAGING_DIRECTORY, sizeof(u->from));
	ok = unpack(u, u->from, NULL);
	if (ok && !u->written)
	{
		strlcpy(u->error, "The updater has no firmware for this PSP model", sizeof(u->error));
		ok = false;
	}
	/* One with holes in it still looks installed, and nothing would ever replace it. */
	if (ok && u->failed)
	{
		snprintf(u->error, sizeof(u->error), "%d of %d files couldn't be unpacked", u->failed, u->failed + u->written);
		ok = false;
	}
	ok = ok && swap_into_place(u);
	if (!ok)
	{
		char error[sizeof(u->error)];

		memcpy(error, u->error, sizeof(error));
		remove_directory(u, STAGING_DIRECTORY);
		memcpy(u->error, error, sizeof(error));
		return false;
	}
	remove_directory(u, STAGING_DIRECTORY);
	return true;
}

/* The version of the firmware in the NAND, 0 if there is none, only parts of one like the fonts,
 * or it doesn't say. A line of version.txt is "release:6.60:". */
static int installed_version(updater_t *u)
{
	void *file = NULL;
	int64_t size = 0;
	int version = 0;
	char *line;

	if (!filestream_exists(nand_path(u, "flash0/vsh/etc/version.txt")) || !filestream_read_file(u->path, &file, &size))
		return 0;
	/* (it has a NUL after it) */
	for (line = (char *)file; line; line = strchr(line, '\n'))
	{
		line += strspn(line, " \t\r\n");
		if (!strncmp(line, "release:", 8))
			version = version_number(line + 8, strcspn(line + 8, ": \t\r\n"));
	}
	free(file);
	return version;
}

static bool has_kernel_modules(updater_t *u)
{
	host_dir_t dir;
	host_file_info_t info;
	bool found = false;

	nand_path(u, "flash0/kd");
	if (!host_dir_open(&dir, u->path, sizeof(u->path)))
		return false;
	while (!found && host_dir_next(&dir, &info))
		found = !info.is_directory && dir.name[0] != '.';
	host_dir_close(&dir);
	return found;
}

void updater_auto_install(void)
{
	/* Without a version there is no telling an upgrade from a downgrade. */
	const int version = disc_updater_version();
	updater_t *u = version ? updater_open() : NULL;
	int installed;

	if (!u)
		return;
	installed = installed_version(u);
	if (installed ? version <= installed : has_kernel_modules(u))
	{
		/* A real firmware that doesn't say what it is isn't replaced on every boot. */
		if (!installed)
			WARN_LOG(LOG_Loader, "A firmware is installed but doesn't say which version it is. Leaving it alone.");
		updater_close(u);
		return;
	}

	INFO_LOG(LOG_Loader, "Installing firmware %s from the disc", u->version);
	if (install(u))
	{
		INFO_LOG(LOG_Loader, "Installed firmware %s from the disc: %d files", u->version, u->written);
		osd_message(translate_system("Installed firmware"), u->version);
	}
	else
	{
		ERROR_LOG(LOG_Loader, "Failed to install the firmware from the disc: %s", u->error);
		osd_message(translate_system("Firmware installation failed"), u->error);
	}
	updater_close(u);
}
