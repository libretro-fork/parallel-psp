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

/* PARAM.SFO: what a disc, a package or saved data says about itself, as values with names. To look one up
 * in a file as it is there is sfo_find() in SfoFind.h. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"

typedef enum
{
	SFO_INT,
	SFO_TEXT,
	SFO_DATA
} sfo_type_t;

typedef struct
{
	sfo_type_t type;
	u32 key;       /* where it is in pool, as is what follows */
	u32 value;     /* text and data, with a NUL after it */
	u32 size;      /* without the NUL */
	u32 room;
	int number;
	int max_size;  /* what it gets in the file */
} sfo_entry_t;

/* Starts as zeroes. */
typedef struct
{
	sfo_entry_t *entries;  /* by name */
	int count;
	int capacity;
	char *pool;
	u32 pool_used;
	u32 pool_size;
} param_sfo_t;

#ifdef __cplusplus
extern "C" {
#endif

void sfo_clear(param_sfo_t *sfo);
/* Adds what is in the file. False if it isn't one, or is damaged. */
bool sfo_read(param_sfo_t *sfo, const u8 *file, size_t size);
/* The file, to be freed, with zeroes after it up to a multiple of 16 bytes: the hash of saved data
 * needs those. NULL without memory for it. */
u8 *sfo_write(const param_sfo_t *sfo, size_t *size);

/* The value may be one of sfo's own. Without memory for it nothing changes. */
void sfo_set_int(param_sfo_t *sfo, const char *key, int value, int max_size);
void sfo_set_text(param_sfo_t *sfo, const char *key, const char *text, size_t len, int max_size);
void sfo_set_data(param_sfo_t *sfo, const char *key, const void *data, u32 size, int max_size);
void sfo_remove(param_sfo_t *sfo, const char *key);

bool sfo_has(const param_sfo_t *sfo, const char *key);
/* 0, "" and NULL if there is no value of that type. The others are good until sfo changes. */
int sfo_int(const param_sfo_t *sfo, const char *key);
const char *sfo_text(const param_sfo_t *sfo, const char *key);
const u8 *sfo_data(const param_sfo_t *sfo, const char *key, u32 *size);

/* "2.60" gives 260, which sorts the way you'd want. 0 if it isn't a version. */
int sfo_version_number(const char *version);

#ifdef __cplusplus
}
#endif
