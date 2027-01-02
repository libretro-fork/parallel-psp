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

#include <stdlib.h>
#include <string.h>
#ifndef _MSC_VER
#include <strings.h>
#endif

#include <compat/posix_string.h>
#include <compat/strl.h>

#include "Common/Data/Collections/Pool.h"
#include "Core/FileSystems/FileSystem.h"

/* An array of count elements that has room for another. NULL without memory, and items is as it
 * was. */
static void *grow(void *items, int *capacity, int count, size_t size)
{
	const int wanted = *capacity ? *capacity * 2 : 8;

	if (count < *capacity)
		return items;
	items = pool_resize(items, wanted * size);
	if (items)
		*capacity = wanted;
	return items;
}

void psp_file_info_do_state(PointerWrap *p, PSPFileInfo *info, char *name, size_t size)
{
	if (!state_section(p, "PSPFileInfo", 1, 1))
		return;
	state_string(p, name, size);
	STATE_DO(p, info->size);
	STATE_DO(p, info->access);
	STATE_DO(p, info->exists);
	STATE_DO(p, info->type);
	state_time(p, &info->atime);
	state_time(p, &info->ctime);
	state_time(p, &info->mtime);
	STATE_DO(p, info->isOnSectorSystem);
	STATE_DO(p, info->startSector);
	STATE_DO(p, info->numSectors);
	STATE_DO(p, info->sectorSize);
	state_section_end(p, "PSPFileInfo");
}

PSPFileInfo *psp_dir_list_add(psp_dir_list_t *list, const char *name)
{
	const size_t size = strlen(name) + 1;
	PSPFileInfo *entry;
	int i;

	entry = (PSPFileInfo *)grow(list->entries, &list->capacity, list->count, sizeof(*entry));
	if (!entry)
		return NULL;
	list->entries = entry;
	if (list->names_used + size > list->names_size)
	{
		const size_t wanted = (list->names_used + size) * 2 + 256;
		char *names = (char *)pool_alloc(wanted);
		if (!names)
			return NULL;
		if (list->names_used)
			memcpy(names, list->names, list->names_used);
		for (i = 0; i < list->count; i++)
			list->entries[i].name = names + (list->entries[i].name - list->names);
		pool_free(list->names);
		list->names      = names;
		list->names_size = wanted;
	}
	entry = &list->entries[list->count++];
	memset(entry, 0, sizeof(*entry));
	entry->name   = (const char *)memcpy(list->names + list->names_used, name, size);
	entry->type   = FILETYPE_NORMAL;
	entry->exists = true;
	list->names_used += size;
	return entry;
}

static int compare_entries(const void *a, const void *b)
{
	const PSPFileInfo *x = (const PSPFileInfo *)a;
	const PSPFileInfo *y = (const PSPFileInfo *)b;
	int order;

	if (x->type != y->type)
		return x->type == FILETYPE_DIRECTORY ? -1 : 1;
	order = strcasecmp(x->name, y->name);
	return order ? order : strcmp(x->name, y->name);
}

void psp_dir_list_sort(psp_dir_list_t *list)
{
	if (list->count > 1)
		qsort(list->entries, list->count, sizeof(*list->entries), compare_entries);
}

void psp_dir_list_do_state(PointerWrap *p, psp_dir_list_t *list)
{
	/* A section's cookie, a name and what is in an entry are more than this. */
	const int count = state_count(p, list->count, 64);
	char name[PSP_PATH_SIZE];
	int i;

	if (!state_loading(p))
	{
		for (i = 0; i < count; i++)
			psp_file_info_do_state(p, &list->entries[i], (char *)list->entries[i].name, 0);
		return;
	}
	list->count      = 0;
	list->names_used = 0;
	for (i = 0; i < count && !state_failed(p); i++)
	{
		PSPFileInfo info;
		PSPFileInfo *entry;

		memset(&info, 0, sizeof(info));
		name[0] = 0;
		psp_file_info_do_state(p, &info, name, sizeof(name));
		entry = psp_dir_list_add(list, name);
		if (!entry)
		{
			state_fail(p);
			return;
		}
		info.name = entry->name;
		*entry    = info;
	}
}

void psp_dir_list_free(psp_dir_list_t *list)
{
	pool_free(list->entries);
	pool_free(list->names);
	memset(list, 0, sizeof(*list));
}

/* FAT 8.3 short names.
 *
 * The PSP's memory stick is FAT, so every file there has both its long name and a generated 8.3
 * short name. sceIoDread returns the short name in the first bytes of d_private, ahead of the long
 * name, and some games read that instead of d_name and then open files by it - Crazy Taxi: Fare
 * Wars does, for its custom soundtracks, and silently finds no music at all without it.
 *
 * We generate the names ourselves and resolve them ourselves, rather than leaning on the host:
 *  * Linux, macOS and Android have no concept of 8.3 short names at all.
 *  * Windows does keep its own aliases, but generates them differently - it only counts up to ~4
 *    and then switches to a hash (sample-15s-cbr-128kbps.mp3 becomes SA6615~1.MP3) - and 8.3 name
 *    creation can be disabled per volume, so it can't be relied on even there.
 *
 * TODO: The names a real PSP generates are unverified. There's no hardware test covering d_private
 * (pspautotests io/directory checks d_name, size and attr only), so this implements the ordinary
 * FAT rule - cleaned-up base, truncated, plus a ~N counter for collisions - which is what typical
 * FAT drivers do. If a hardware test later shows the PSP numbering or truncation differs, this
 * function is the only place that needs to change.
 *
 * One deliberate difference from real FAT: there the short name is written to disk when the file is
 * created, so it's stable for the life of the file. We derive it from the directory listing, so
 * adding or removing a file can renumber the ~N suffixes of the others. That only matters if a game
 * holds a short name across a change to the directory, which nothing is expected to do. */

static bool is_lower(char c) { return c >= 'a' && c <= 'z'; }
static bool is_upper(char c) { return c >= 'A' && c <= 'Z'; }

/* Uppercases and strips anything FAT wouldn't accept, reporting whether that lost information -
 * which is what decides between using the name as-is and appending a ~N counter. */
static int clean_part(const char *part, size_t len, char *out, int max, bool *lossy)
{
	int used = 0;
	size_t i;

	for (i = 0; i < len; i++)
	{
		char c = part[i];
		/* Short names are case insensitive, so this on its own isn't a loss. */
		if (is_lower(c))
			c = c - 'a' + 'A';
		/* Dropped entirely rather than escaped, matching FAT. */
		if (c == ' ' || c == '.')
		{
			*lossy = true;
			continue;
		}
		if (!is_upper(c) && !(c >= '0' && c <= '9') && !strchr("$%'-_@~`!(){}^#&", c))
		{
			c      = '_';
			*lossy = true;
		}
		if (used == max)
		{
			*lossy = true;
			break;
		}
		out[used++] = c;
	}
	return used;
}

/* Whether the name's capitalisation survives without a long-name entry. FAT keeps one flag for
 * the base and one for the extension, but the PSP only honours the base one - so a lowercase
 * extension forces a long name entry, and with it a ~1 suffix, while a lowercase base alone
 * doesn't. That's why hardware gives "shrt" -> SHRT but "readme.txt" -> README~1.TXT. */
static bool case_survives(const char *base, size_t base_len, const char *ext, size_t ext_len)
{
	bool lower = false, upper = false;
	size_t i;

	for (i = 0; i < base_len; i++)
	{
		lower = lower || is_lower(base[i]);
		upper = upper || is_upper(base[i]);
	}
	if (lower && upper)
		return false;
	for (i = 0; i < ext_len; i++)
		if (is_lower(ext[i]))
			return false;
	return true;
}

/* Where text is in the table of those taken, or could go. */
static u32 *find_taken(u32 *taken, u32 mask, const fat_short_name_t *names, const char *text)
{
	const char *c;
	u32 slot = 5381;

	for (c = text; *c; c++)
		slot = slot * 33 + (u8)*c;
	slot ^= slot >> 15;
	while (taken[slot & mask] && strcmp(names[taken[slot & mask] - 1].text, text) != 0)
		slot++;
	return &taken[slot & mask];
}

static void join_name(char *out, const char *base, int base_len, u32 number, const char *ext, int ext_len)
{
	char digits[12];
	int count = 0;

	if (number)
	{
		int i;
		for (; number; number /= 10)
			digits[count++] = (char)('0' + number % 10);
		digits[count++] = '~';
		/* The counter has to fit inside the eight characters along with the stem. */
		if (base_len > 8 - count)
			base_len = count < 8 ? 8 - count : 1;
		for (i = 0; i < count; i++)
			out[base_len + i] = digits[count - 1 - i];
	}
	memcpy(out, base, base_len);
	out += base_len + count;
	if (ext_len)
	{
		*out++ = '.';
		memcpy(out, ext, ext_len);
		out += ext_len;
	}
	*out = 0;
}

bool fat_short_names(const PSPFileInfo *entries, int count, fat_short_name_t *out)
{
	u32 size = 16;
	u32 *taken;
	int i;

	while (size < (u32)count * 2)
		size *= 2;
	taken = (u32 *)pool_alloc(size * sizeof(*taken));
	if (!taken)
		return false;

	for (i = 0; i < count; i++)
	{
		const char *name = entries[i].name;
		/* Split off the extension at the last dot. A leading dot is part of the name, not an
		 * extension separator, so ".hidden" has no extension. */
		const char *dot = strrchr(name, '.');
		const bool split = dot && dot != name;
		const size_t base_len = split ? (size_t)(dot - name) : strlen(name);
		const char *ext_in = split ? dot + 1 : "";
		bool lossy = dot == name || !case_survives(name, base_len, ext_in, strlen(ext_in));
		char base[8], ext[3];
		int base_used, ext_used;
		u32 number;
		u32 *slot;

		/* These are their own short names and don't take part in numbering. */
		if (!strcmp(name, ".") || !strcmp(name, ".."))
		{
			strlcpy(out[i].text, name, sizeof(out[i].text));
			continue;
		}
		base_used = clean_part(name, base_len, base, sizeof(base), &lossy);
		ext_used  = clean_part(ext_in, strlen(ext_in), ext, sizeof(ext), &lossy);
		if (!base_used)
		{
			base[base_used++] = '_';
			lossy             = true;
		}
		/* A name that needs no mangling can still collide, since short names ignore case. */
		number = lossy ? 1 : 0;
		do
		{
			join_name(out[i].text, base, base_used, number++, ext, ext_used);
			slot = find_taken(taken, size - 1, out, out[i].text);
		} while (*slot);
		*slot = (u32)i + 1;
	}
	pool_free(taken);
	return true;
}

/* The first that isn't before handle. */
static int find_place(const open_files_t *files, u32 handle)
{
	int i = files->count;
	while (i > 0 && *(const u32 *)open_files_at(files, i - 1) >= handle)
		i--;
	return i;
}

void *open_files_find(const open_files_t *files, u32 handle)
{
	const int i = find_place(files, handle);
	return i < files->count && *(const u32 *)open_files_at(files, i) == handle ? open_files_at(files, i) : NULL;
}

bool open_files_add(open_files_t *files, const void *item)
{
	const int i = find_place(files, *(const u32 *)item);
	u8 *items   = (u8 *)grow(files->items, &files->capacity, files->count, files->item_size);

	if (!items)
		return false;
	files->items = items;
	memmove(open_files_at(files, i + 1), open_files_at(files, i), (files->count - i) * files->item_size);
	memcpy(open_files_at(files, i), item, files->item_size);
	files->count++;
	return true;
}

void open_files_remove(open_files_t *files, void *item)
{
	u8 *next = (u8 *)item + files->item_size;
	memmove(item, next, files->items + files->count * files->item_size - next);
	files->count--;
}

void open_files_free(open_files_t *files)
{
	pool_free(files->items);
	files->items    = NULL;
	files->count    = 0;
	files->capacity = 0;
}
