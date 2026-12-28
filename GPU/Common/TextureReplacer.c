/* Copyright (c) 2016- PPSSPP Project.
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

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/posix_string.h>
#include <compat/strl.h>
#include <encodings/xxh3.h>
#include <encodings/xxh32.h>
#include <encodings/xxh64.h>
#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>

#include "Common/Data/Format/IniRead.h"
#include "Common/Data/Text/Translate.h"
#include "Common/File/HostFile.h"
#include "Common/LogC.h"
#include "Common/System/OSD.h"
#include "Core/Config.h"
#include "Core/MemMapC.h"
#include "Core/PSPLoaders.h"
#include "Core/Util/PathC.h"
#include "Core/Util/SafePath.h"
#include "GPU/Common/TextureDecoderC.h"
#include "GPU/Common/TextureReplacer.h"
#include "GPU/ge_constants.h"

#define INI_NAME      "textures.ini"
#define PACK_VERSION  1
#define HASH_SEED     0xBACD7814
#define NO_TEXTURE    0xFFFFFFFF
#define GIGABYTE      (1024.0 * 1024.0 * 1024.0)
#define MAX_CACHE_GB  4.0

typedef enum hash_type
{
	HASH_QUICK,
	HASH_XXH32,
	HASH_XXH64
} hash_type_t;

/* Open addressing, at most half full */
typedef struct table_slot
{
	u64 key;
	u32 hash;
	u32 value;
	bool used;
} table_slot_t;

typedef struct table
{
	table_slot_t *slots;
	u32 size;  /* a power of 2, or 0 */
	u32 count;
} table_t;

/* One of the pack's files, for a level of a texture */
typedef struct pack_file
{
	u64 key;
	u32 hash;
	int level;
	u32 order;  /* the last one of a level counts */
	size_t at;  /* its name, in pack_files_t's text */
	const char *name;
} pack_file_t;

typedef struct pack_files
{
	pack_file_t *files;
	u32 count;
	u32 capacity;
	char *text;
	size_t used;
	size_t size;
} pack_files_t;

struct texture_replacer
{
	bool enabled;
	texture_pack_t *pack;
	char directory[HOST_PATH_SIZE];
	char game[32];
	unsigned gpu_formats;
	u32 frame;

	/* From the ini's options */
	hash_type_t hash_type;
	bool ignore_address;
	bool reduce_hash;
	int skip_dxt1_blocks_128x64;
	int skip_dxt1_blocks_128x128;

	/* From the ini, by the texture's key and hash, where a part that is 0 fits all. */
	table_t aliases;          /* to files in names, "" to leave a texture alone */
	table_t filters;          /* TEX_FILTER_* */
	/* By address and size, and size */
	table_t ranges;           /* width << 16 | height */
	table_t reduced_hashes;   /* a float's bits */
	char *names;
	size_t names_used;
	size_t names_size;

	/* What was asked for already, by key and hash: an index into textures, or NO_TEXTURE */
	table_t found;
	/* The first of those with the same files and size, by a hash of that */
	table_t by_files;
	replaced_texture_t **textures;
	u32 texture_count;
	u32 texture_capacity;
	double cached_gb;
};

static u32 table_start(const table_t *t, u64 key, u32 hash)
{
	u64 h = key ^ ((u64)hash << 32) ^ hash;

	h ^= h >> 33;
	h *= 0xFF51AFD7ED558CCDULL;
	h ^= h >> 33;
	return (u32)h & (t->size - 1);
}

static bool table_find(const table_t *t, u64 key, u32 hash, u32 *value)
{
	u32 i;

	if (!t->count)
		return false;
	for (i = table_start(t, key, hash); t->slots[i].used; i = (i + 1) & (t->size - 1))
	{
		if (t->slots[i].key == key && t->slots[i].hash == hash)
		{
			*value = t->slots[i].value;
			return true;
		}
	}
	return false;
}

/* Without memory for it, it isn't there. */
static void table_set(table_t *t, u64 key, u32 hash, u32 value)
{
	u32 i;

	if ((t->count + 1) * 2 > t->size)
	{
		table_t larger;

		larger.size = t->size ? t->size * 2 : 256;
		larger.count = 0;
		larger.slots = (table_slot_t *)calloc(larger.size, sizeof(*larger.slots));
		if (!larger.slots)
			return;
		for (i = 0; i < t->size; i++)
		{
			if (t->slots[i].used)
				table_set(&larger, t->slots[i].key, t->slots[i].hash, t->slots[i].value);
		}
		free(t->slots);
		*t = larger;
	}
	for (i = table_start(t, key, hash); t->slots[i].used; i = (i + 1) & (t->size - 1))
	{
		if (t->slots[i].key == key && t->slots[i].hash == hash)
		{
			t->slots[i].value = value;
			return;
		}
	}
	t->slots[i].key = key;
	t->slots[i].hash = hash;
	t->slots[i].value = value;
	t->slots[i].used = true;
	t->count++;
}

static void table_clear(table_t *t)
{
	if (t->count)
		memset(t->slots, 0, t->size * sizeof(*t->slots));
	t->count = 0;
}

static bool grow(char **text, size_t *size, size_t needed)
{
	size_t larger = *size ? *size : 4096;
	char *moved;

	if (needed <= *size)
		return true;
	while (larger < needed)
		larger *= 2;
	moved = (char *)realloc(*text, larger);
	if (!moved)
		return false;
	*text = moved;
	*size = larger;
	return true;
}

static void add_file(pack_files_t *f, u64 key, u32 hash, int level, u32 order, const char *name)
{
	const size_t length = strlen(name) + 1;
	pack_file_t *file;

	if (f->count == f->capacity)
	{
		const u32 capacity = f->capacity ? f->capacity * 2 : 256;
		pack_file_t *files = (pack_file_t *)realloc(f->files, capacity * sizeof(*files));

		if (!files)
			return;
		f->files = files;
		f->capacity = capacity;
	}
	if (!grow(&f->text, &f->size, f->used + length))
		return;
	file = &f->files[f->count++];
	file->key = key;
	file->hash = hash;
	file->level = level;
	file->order = order;
	file->at = f->used;
	file->name = NULL;
	memcpy(f->text + f->used, name, length);
	f->used += length;
}

/* "<key><hash>_<level>", where the level and the rest from the end can be missing. */
static bool parse_name(const char *text, u64 *key, u32 *hash, int *level)
{
	unsigned long long wide = 0;
	unsigned narrow = 0;

	*level = 0;
	if (sscanf(text, "%16llx%8x_%d", &wide, &narrow, level) < 1)
		return false;
	*key = wide;
	*hash = narrow;
	return true;
}

/* A file in the pack's root that is called like that doesn't have to be in the ini. */
static void add_named_file(void *arg, const char *name)
{
	const char *extension = strrchr(name, '.');
	const size_t length = extension ? (size_t)(extension - name) : 0;
	char text[32];
	u64 key;
	u32 hash;
	int level;

	if (length != 24 && !((length == 26 || length == 27) && name[24] == '_'))
		return;
	if (strcasecmp(extension, ".ktx2") && strcasecmp(extension, ".png") && strcasecmp(extension, ".dds") && strcasecmp(extension, ".zim"))
		return;
	memcpy(text, name, length);
	text[length] = 0;
	if (parse_name(text, &key, &hash, &level))
		add_file((pack_files_t *)arg, key, hash, level, 0, name);
}

static int compare_files(const void *a, const void *b)
{
	const pack_file_t *x = (const pack_file_t *)a;
	const pack_file_t *y = (const pack_file_t *)b;

	if (x->key != y->key)
		return x->key < y->key ? -1 : 1;
	if (x->hash != y->hash)
		return x->hash < y->hash ? -1 : 1;
	if (x->level != y->level)
		return x->level < y->level ? -1 : 1;
	if (x->order != y->order)
		return x->order < y->order ? -1 : 1;
	return strcasecmp(x->name, y->name);
}

/* Puts the files of each texture together: "a.png|b.png|". Frees f. */
static void make_aliases(texture_replacer_t *r, pack_files_t *f)
{
	u32 i, j;

	for (i = 0; i < f->count; i++)
		f->files[i].name = f->text + f->files[i].at;
	if (f->count)
		qsort(f->files, f->count, sizeof(*f->files), compare_files);

	for (i = 0; i < f->count; i = j)
	{
		const pack_file_t *first = &f->files[i];
		const size_t start = r->names_used;
		int level = 0;

		for (j = i; j < f->count && f->files[j].key == first->key && f->files[j].hash == first->hash; j++)
		{
			const pack_file_t *file = &f->files[j];
			const size_t length = strlen(file->name);

			/* Another one for the same level comes after it. */
			if (j + 1 < f->count && f->files[j + 1].key == file->key && f->files[j + 1].hash == file->hash && f->files[j + 1].level == file->level)
				continue;
			if (file->level != level)
			{
				if (level >= 0)
					WARN_LOG(LOG_TexReplacement, "Non-sequential mip index %d, breaking. filenames=%s", file->level, file->name);
				level = -1;
				continue;
			}
			if (!grow(&r->names, &r->names_size, r->names_used + length + 2))
				break;
			memcpy(r->names + r->names_used, file->name, length);
			r->names[r->names_used + length] = '|';
			r->names_used += length + 1;
			level++;
		}
		if (j == i)
			break;
		if (!grow(&r->names, &r->names_size, r->names_used + 1))
			break;
		/* Nothing for the only level: this one is to stay. */
		if (r->names_used == start + 1)
			r->names_used = start;
		r->names[r->names_used++] = 0;
		string_replace_all_chars(r->names + start, '\\', '/');
		table_set(&r->aliases, first->key, first->hash, (u32)start);
	}
	free(f->files);
	free(f->text);
}

static void read_bool(const char *ini, const char *key, bool *value)
{
	char text[8];

	if (!ini_get(ini, "options", key, text, sizeof(text)))
		return;
	if (!strcmp(text, "1") || !strcasecmp(text, "true"))
		*value = true;
	else if (!strcmp(text, "0") || !strcasecmp(text, "false"))
		*value = false;
}

static void read_int(const char *ini, const char *key, int *value)
{
	char text[16];

	if (ini_get(ini, "options", key, text, sizeof(text)))
		sscanf(text, "%d", value);
}

/* All of the text has to be numbers with a comma in between, exactly that many. Decimal, or
 * hexadecimal with 0x. */
static bool parse_numbers(const char *text, u32 *numbers, int count)
{
	int i;

	for (i = 0; i < count; i++)
	{
		char *end;
		unsigned long number;

		errno = 0;
		number = strtoul(text, &end, 0);
		if (end == text || errno == ERANGE || (u64)number > 0xFFFFFFFFu || *end != (i + 1 < count ? ',' : '\0'))
			return false;
		numbers[i] = (u32)number;
		text = end + 1;
	}
	return true;
}

/* addr,w,h = newW,newH */
static void parse_range(texture_replacer_t *r, const char *key, const char *value)
{
	char address[300];
	u32 from[3], to[2];

	/* The address doesn't have to start with 0x. */
	snprintf(address, sizeof(address), "%s%s", key[0] == '0' && (key[1] == 'x' || key[1] == 'X') ? "" : "0x", key);
	if (!parse_numbers(address, from, 3) || !parse_numbers(value, to, 2) || from[1] > 0xFFFF || from[2] > 0xFFFF)
		ERROR_LOG(LOG_TexReplacement, "Ignoring invalid hashrange %s = %s, format is 0x12345678,512,512 = 512,512", key, value);
	else if (to[0] > from[1] || to[1] > from[2])
		ERROR_LOG(LOG_TexReplacement, "Ignoring invalid hashrange %s = %s, range bigger than source", key, value);
	else if (to[0] == 0 || to[1] == 0)
		ERROR_LOG(LOG_TexReplacement, "Ignoring invalid hashrange %s = %s, range is empty", key, value);
	else
		table_set(&r->ranges, ((u64)from[0] << 32) | (from[1] << 16) | from[2], 0, (to[0] << 16) | to[1]);
}

/* hashname = nearest, linear or auto */
static void parse_filter(texture_replacer_t *r, const char *key, const char *value)
{
	u64 wide;
	u32 hash;
	int level;

	if (!parse_name(key, &wide, &hash, &level))
		ERROR_LOG(LOG_TexReplacement, "Unsupported syntax under [filtering]: %s", key);
	else if (!strcasecmp(value, "nearest"))
		table_set(&r->filters, wide, hash, TEX_FILTER_FORCE_NEAREST);
	else if (!strcasecmp(value, "linear"))
		table_set(&r->filters, wide, hash, TEX_FILTER_FORCE_LINEAR);
	else if (!strcasecmp(value, "auto"))
		table_set(&r->filters, wide, hash, TEX_FILTER_AUTO);
	else
		ERROR_LOG(LOG_TexReplacement, "Unsupported syntax under [filtering]: %s", value);
}

/* w,h = how much of it to hash, as a factor */
static void parse_reduced_hash(texture_replacer_t *r, const char *key, const char *value)
{
	u32 size[2];
	u32 bits;
	char *end;
	const float factor = (float)strtod(value, &end);

	if (!parse_numbers(key, size, 2) || end == value || size[0] > 0xFFFF || size[1] > 0xFFFF)
		ERROR_LOG(LOG_TexReplacement, "Ignoring invalid reducehashrange %s = %s, format is 512,512 = 0.5", key, value);
	else if (factor == 0)
		ERROR_LOG(LOG_TexReplacement, "Ignoring invalid reducehashrange %s = %s, reducehashvalue can't be 0", key, value);
	else
	{
		memcpy(&bits, &factor, sizeof(bits));
		table_set(&r->reduced_hashes, (size[0] << 16) | size[1], 0, bits);
	}
}

static bool load_ini(texture_replacer_t *r, const char *ini, bool is_override, char *error, size_t error_size)
{
	ini_reader_t line;
	pack_files_t files;
	char hash[32];
	int version = 0;

	if (!ini_get(ini, "options", "hash", hash, sizeof(hash)))
	{
		strlcpy(error, "textures.ini: Hash type not specified", error_size);
		return false;
	}
	if (!strcasecmp(hash, "quick"))
		r->hash_type = HASH_QUICK;
	else if (!strcasecmp(hash, "xxh32"))
		r->hash_type = HASH_XXH32;
	else if (!strcasecmp(hash, "xxh64"))
		r->hash_type = HASH_XXH64;
	else if (!is_override || hash[0])
	{
		snprintf(error, error_size, "textures.ini: Unsupported hash type: %s", hash);
		return false;
	}

	read_bool(ini, "ignoreAddress", &r->ignore_address);
	read_bool(ini, "reduceHash", &r->reduce_hash);
	read_int(ini, "skipLastDXT1Blocks128x64", &r->skip_dxt1_blocks_128x64);
	read_int(ini, "skipLastDXT1Blocks128x128", &r->skip_dxt1_blocks_128x128);
	if (r->hash_type == HASH_QUICK && (r->reduce_hash || r->ignore_address))
	{
		ERROR_LOG(LOG_TexReplacement, "Texture Replacement: the reduceHash and ignoreAddress options require a safer hash, use xxh32 or xxh64 instead.");
		r->reduce_hash = false;
		r->ignore_address = false;
	}
	read_int(ini, "version", &version);
	if (version > PACK_VERSION)
		ERROR_LOG(LOG_TexReplacement, "Unsupported texture replacement version %d, trying anyway", version);

	memset(&files, 0, sizeof(files));
	if (!is_override)
		texture_pack_list(r->pack, add_named_file, &files);

	ini_start(&line, ini);
	while (ini_next(&line))
	{
		if (!strcasecmp(line.section, "hashes"))
		{
			u64 key;
			u32 texture_hash;
			int level;

			/* hashname = filename.png, or nothing for a texture that is to stay */
			if (!parse_name(line.key, &key, &texture_hash, &level))
				ERROR_LOG(LOG_TexReplacement, "Unsupported syntax under [hashes], ignoring: %s = ", line.key);
			else if (path_has_parent(line.value, strlen(line.value)))
				ERROR_LOG(LOG_TexReplacement, "Ignoring texture filename with parent dir component: %s", line.value);
			else
				add_file(&files, key, texture_hash, level, files.count + 1, line.value);
		}
		else if (!strcasecmp(line.section, "hashranges"))
			parse_range(r, line.key, line.value);
		else if (!strcasecmp(line.section, "filtering"))
			parse_filter(r, line.key, line.value);
		else if (!strcasecmp(line.section, "reducehashranges"))
			parse_reduced_hash(r, line.key, line.value);
	}
	make_aliases(r, &files);
	return true;
}

/* A game can have an ini of its own in the pack. */
static bool load_game_ini(texture_replacer_t *r, const char *ini, char *error, size_t error_size)
{
	char name[512];
	char *own;
	size_t size;
	bool ok;

	if (!ini_get(ini, "games", r->game, name, sizeof(name)) || !name[0] || !strcmp(name, "true") || !strcmp(name, INI_NAME))
		return true;
	/* Packs are just downloads: this mustn't reach anything outside of it. */
	if (path_has_parent(name, strlen(name)))
	{
		snprintf(error, error_size, "Override ini name must stay inside the pack: '%s'", name);
		return false;
	}
	own = (char *)texture_pack_read(r->pack, name, &size);
	if (!own)
	{
		/* Most likely it is the maker of the pack who has this. */
		snprintf(error, error_size, "Loading override ini failed: '%s'", name);
		return false;
	}
	ok = load_ini(r, own, true, error, error_size);
	free(own);
	return ok;
}

static bool load_pack(texture_replacer_t *r, char *error, size_t error_size)
{
	size_t size;
	char *ini = (char *)texture_pack_read(r->pack, INI_NAME, &size);
	bool ok;

	if (ini)
	{
		ok = load_ini(r, ini, false, error, error_size) && load_game_ini(r, ini, error, error_size);
		free(ini);
		return ok;
	}
	if (texture_pack_is_zip(r->pack))
	{
		strlcpy(error, "Zip files without ini files will not load", error_size);
		return false;
	}
	else
	{
		pack_files_t files;

		memset(&files, 0, sizeof(files));
		texture_pack_list(r->pack, add_named_file, &files);
		make_aliases(r, &files);
		if (!r->aliases.count)
			WARN_LOG(LOG_TexReplacement, "No replacement textures found.");
		return r->aliases.count != 0;
	}
}

/* The textures stay, as the texture cache has them, but without their data. */
static void close_pack(texture_replacer_t *r)
{
	u32 i;

	for (i = 0; i < r->texture_count; i++)
		replaced_texture_unload(r->textures[i]);
	texture_pack_close(r->pack);
	r->pack = NULL;
}

bool texture_replacer_load(texture_replacer_t *r, const char *directory, const char *game, char *error, size_t error_size)
{
	u32 i;

	error[0] = 0;
	r->hash_type = HASH_QUICK;
	r->ignore_address = false;
	r->reduce_hash = false;
	r->skip_dxt1_blocks_128x64 = 0;
	r->skip_dxt1_blocks_128x128 = 0;
	table_clear(&r->aliases);
	table_clear(&r->filters);
	table_clear(&r->ranges);
	table_clear(&r->reduced_hashes);
	table_clear(&r->found);
	r->names_used = 0;
	close_pack(r);

	strlcpy(r->directory, directory, sizeof(r->directory));
	strlcpy(r->game, game, sizeof(r->game));
	r->pack = texture_pack_open(directory);
	r->enabled = r->pack && load_pack(r, error, error_size);
	if (!r->enabled)
	{
		if (error[0])
			ERROR_LOG(LOG_TexReplacement, "%s", error);
		texture_pack_close(r->pack);
		r->pack = NULL;
		return false;
	}
	for (i = 0; i < r->texture_count; i++)
		r->textures[i]->pack = r->pack;
	INFO_LOG(LOG_TexReplacement, "Texture pack activated from '%s'%s", directory, texture_pack_is_zip(r->pack) ? ", its textures.zip" : "");
	return true;
}

void texture_replacer_config_changed(texture_replacer_t *r)
{
	const bool was_enabled = r->enabled;
	const char *game = game_id();
	char directory[2048];
	char error[600];
	bool enable = g_Config.bReplaceTextures;

	if (enable)
	{
		enable = psp_directory("TEXTURES", directory, sizeof(directory)) &&
			strlcat(directory, "/", sizeof(directory)) < sizeof(directory) &&
			strlcat(directory, game, sizeof(directory)) < sizeof(directory) && path_is_directory(directory);
	}
	if (!enable && was_enabled)
	{
		r->enabled = false;
		close_pack(r);
	}
	else if (enable && !was_enabled)
	{
		if (texture_replacer_load(r, directory, game, error, sizeof(error)))
			osd_message(translate_graphics("Texture replacement pack activated", NULL), "");
		else if (error[0])
			osd_message(error, "");
	}
}

texture_replacer_t *texture_replacer_new(unsigned gpu_formats)
{
	texture_replacer_t *r = (texture_replacer_t *)calloc(1, sizeof(*r));

	if (r)
		r->gpu_formats = gpu_formats;
	return r;
}

void texture_replacer_free(texture_replacer_t *r)
{
	u32 i;

	if (!r)
		return;
	for (i = 0; i < r->texture_count; i++)
		replaced_texture_free(r->textures[i]);
	texture_pack_close(r->pack);
	free(r->textures);
	free(r->names);
	free(r->aliases.slots);
	free(r->filters.slots);
	free(r->ranges.slots);
	free(r->reduced_hashes.slots);
	free(r->found.slots);
	free(r->by_files.slots);
	free(r);
}

bool texture_replacer_enabled(const texture_replacer_t *r)
{
	return r->enabled;
}

int texture_replacer_tracked(const texture_replacer_t *r)
{
	return (int)r->found.count;
}

void texture_replacer_new_frame(texture_replacer_t *r)
{
	r->frame++;
}

u32 texture_replacer_frame(const texture_replacer_t *r)
{
	return r->frame;
}

/* The part of the texture that counts */
static bool find_range(const texture_replacer_t *r, u32 address, int *width, int *height)
{
	u32 size;

	if (!table_find(&r->ranges, ((u64)address << 32) | ((u32)*width << 16) | (u32)*height, 0, &size))
		return false;
	*width = (int)(size >> 16);
	*height = (int)(size & 0xFFFF);
	return true;
}

static u32 hash_bytes(const texture_replacer_t *r, const u8 *data, u32 size)
{
	switch (r->hash_type)
	{
	case HASH_XXH32:
		return xxh32(data, size, HASH_SEED);
	case HASH_XXH64:
		return (u32)xxh64(data, size, HASH_SEED);
	default:
		return StableQuickTexHash(data, size);
	}
}

u32 texture_replacer_hash(const texture_replacer_t *r, u32 address, int stride, int width, int height, int format, int seen_height)
{
	const u8 *data;
	const u32 bits = textureBitsPerPixel[format];
	float factor = 1.0f;
	u32 row, pitch, size, result;
	int y;

	if (!find_range(r, address, &width, &height) && height == 512 && seen_height < 512 && seen_height != 0)
		height = seen_height;
	data = GetPointerUnchecked(address);

	if (r->reduce_hash)
	{
		u32 value;

		factor = 0.5f;
		if (table_find(&r->reduced_hashes, ((u32)width << 16) | (u32)height, 0, &value))
			memcpy(&factor, &value, sizeof(factor));
		factor = factor > 0.0f ? MIN(factor, 1.0f) : 0.0f;
	}

	if (stride <= width)
	{
		/* All of it is in one piece. */
		size = (u32)(float)((bits * (u32)(stride * height + (width - stride))) / 8 * factor);
		if (MaxSizeAtAddress(address) < size)
		{
			ERROR_LOG(LOG_G3D, "Can't hash a %d bytes textures at %08x - end point is outside memory", size, address);
			return 0;
		}
		/* For Yu Gi Oh, whose last blocks change: see issue #19714. */
		if (format == GE_TFMT_DXT1 && width == 128 && (height == 64 || height == 128))
			size -= 8 * (height == 64 ? r->skip_dxt1_blocks_128x64 : r->skip_dxt1_blocks_128x128);
		return hash_bytes(r, data, size);
	}

	/* There are gaps, so each row is hashed. */
	row = (u32)(float)((bits * (u32)width) / 8 * factor);
	pitch = (bits * (u32)stride) / 8;
	size = height > 0 ? (height - 1) * pitch + row : 0;
	if (MaxSizeAtAddress(address) < size)
	{
		ERROR_LOG(LOG_G3D, "Can't hash a %d bytes texture at %08x - end point is outside memory", size, address);
		return 0;
	}
	result = 0;
	for (y = 0; y < height; y++)
		result = (result * 11) ^ hash_bytes(r, data + (size_t)pitch * y, row);
	return result;
}

/* What the ini has for it, where parts can be left out as zeroes. */
static bool find_wildcard(const table_t *t, u64 key, u32 hash, bool ignore_address, u32 *value)
{
	const u64 clut = key & 0xFFFFFFFFu;
	const u64 address = key & ~(u64)0xFFFFFFFFu;

	/* Only the CLUT's hash is very dangerous in theory, in practice not more than leaving out
	 * just the data's. */
	return table_find(t, key, hash, value) ||
		table_find(t, clut, 0, value) ||
		(!ignore_address && table_find(t, key, 0, value)) ||
		table_find(t, clut, hash, value) ||
		/* In case of garbage in the CLUT */
		(!ignore_address && table_find(t, address, hash, value)) ||
		(!ignore_address && table_find(t, address, 0, value)) ||
		/* Anything with this data (a little dangerous.) */
		table_find(t, 0, hash, value);
}

static replaced_texture_t *add_texture(texture_replacer_t *r, const char *files)
{
	replaced_texture_t *t;
	const size_t length = strlen(files);

	if (r->texture_count == r->texture_capacity)
	{
		const u32 capacity = r->texture_capacity ? r->texture_capacity * 2 : 256;
		replaced_texture_t **textures = (replaced_texture_t **)realloc(r->textures, capacity * sizeof(*textures));

		if (!textures)
			return NULL;
		r->textures = textures;
		r->texture_capacity = capacity;
	}
	t = (replaced_texture_t *)calloc(1, sizeof(*t) + length);
	if (!t)
		return NULL;
	retro_atomic_int_init(&t->state, REPLACEMENT_UNLOADED);
	retro_atomic_int_init(&t->loading, 0);
	memcpy(t->files, files, length);
	t->pack = r->pack;
	t->gpu_formats = r->gpu_formats;
	r->textures[r->texture_count++] = t;
	return t;
}

replaced_texture_t *texture_replacer_find(texture_replacer_t *r, u64 key, u32 hash, int width, int height)
{
	replaced_texture_t *t;
	const char *files;
	u32 value, filter, index, first;
	int size[5];
	u64 files_hash;

	if (!r->enabled)
		return NULL;
	if (table_find(&r->found, key, hash, &value))
		return value == NO_TEXTURE ? NULL : r->textures[value];

	/* The address still counts for the range, as it does for the hash. */
	size[0] = size[2] = width;
	size[1] = size[3] = height;
	find_range(r, (u32)(key >> 32), &size[2], &size[3]);

	{
		const u64 wanted = r->ignore_address ? key & 0xFFFFFFFFu : key;

		if (!find_wildcard(&r->aliases, wanted, hash, r->ignore_address, &value) || !r->names[value])
		{
			table_set(&r->found, key, hash, NO_TEXTURE);
			return NULL;
		}
		files = r->names + value;
		if (!find_wildcard(&r->filters, wanted, hash, r->ignore_address, &filter) && !table_find(&r->filters, 0, 0, &filter))
			filter = 0;
	}
	size[4] = (int)filter;

	/* Those with the same files can still differ in size and filter. */
	files_hash = xxh3_64(files, strlen(files), xxh3_64(size, sizeof(size), 0));
	first = NO_TEXTURE;
	if (table_find(&r->by_files, files_hash, 0, &first))
	{
		for (index = first; index != NO_TEXTURE; index = r->textures[index]->next)
		{
			t = r->textures[index];
			if (t->width == size[0] && t->height == size[1] && t->used_width == size[2] && t->used_height == size[3] &&
				t->filter == size[4] && !strcmp(t->files, files))
			{
				table_set(&r->found, key, hash, index);
				return t;
			}
		}
	}

	t = add_texture(r, files);
	if (!t)
		return NULL;
	t->width = size[0];
	t->height = size[1];
	t->used_width = size[2];
	t->used_height = size[3];
	t->filter = size[4];
	t->next = first;
	table_set(&r->by_files, files_hash, 0, r->texture_count - 1);
	table_set(&r->found, key, hash, r->texture_count - 1);
	return t;
}

void texture_replacer_decimate(texture_replacer_t *r, bool pressure)
{
	/* They can stay for a long time, although they're large. In seconds of 60 frames */
	double age = 1800.0;
	double total = 0.0;
	u32 frames, i;

	if (pressure)
		age = 90.0;
	else if (r->cached_gb > 1.0)
		age = 90.0 + (1.0 - MIN(MAX_CACHE_GB, r->cached_gb) / MAX_CACHE_GB) * 1710.0;
	frames = (u32)(age * 60.0);

	for (i = 0; i < r->texture_count; i++)
	{
		replaced_texture_t *t = r->textures[i];

		if (replaced_texture_state(t) != REPLACEMENT_ACTIVE)
			continue;
		if (r->frame - t->last_used > frames)
			replaced_texture_purge(t);
		if (replaced_texture_state(t) == REPLACEMENT_ACTIVE)
			total += (double)replaced_texture_total_size(t);
	}
	r->cached_gb = total / GIGABYTE;
	if (r->cached_gb >= 1.0)
		WARN_LOG(LOG_TexReplacement, "Decimated replacements older than %fs, currently using %f GB of RAM", age, r->cached_gb);
}
