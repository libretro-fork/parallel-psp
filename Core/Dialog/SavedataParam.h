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

#pragma once

#include <stddef.h>
#include <time.h>
#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/Serializer.h"
#include "Core/Dialog/PSPDialog.h"
#include "Core/HLE/sceRtc.h"
#include "Core/Util/PPGeDraw.h"

/* Without this some C libraries have macros of these names. */
#undef st_ctime
#undef st_atime
#undef st_mtime

enum
{
	SCE_UTILITY_SAVEDATA_TYPE_AUTOLOAD        = 0,
	SCE_UTILITY_SAVEDATA_TYPE_AUTOSAVE        = 1,
	SCE_UTILITY_SAVEDATA_TYPE_LOAD            = 2,
	SCE_UTILITY_SAVEDATA_TYPE_SAVE            = 3,
	SCE_UTILITY_SAVEDATA_TYPE_LISTLOAD        = 4,
	SCE_UTILITY_SAVEDATA_TYPE_LISTSAVE        = 5,
	SCE_UTILITY_SAVEDATA_TYPE_LISTDELETE      = 6,
	SCE_UTILITY_SAVEDATA_TYPE_LISTALLDELETE   = 7,   /* all saves on the PSP, to free up space */
	SCE_UTILITY_SAVEDATA_TYPE_SIZES           = 8,
	SCE_UTILITY_SAVEDATA_TYPE_AUTODELETE      = 9,
	SCE_UTILITY_SAVEDATA_TYPE_DELETE          = 10,
	SCE_UTILITY_SAVEDATA_TYPE_LIST            = 11,
	SCE_UTILITY_SAVEDATA_TYPE_FILES           = 12,
	SCE_UTILITY_SAVEDATA_TYPE_MAKEDATASECURE  = 13,
	SCE_UTILITY_SAVEDATA_TYPE_MAKEDATA        = 14,
	SCE_UTILITY_SAVEDATA_TYPE_READDATASECURE  = 15,
	SCE_UTILITY_SAVEDATA_TYPE_READDATA        = 16,
	SCE_UTILITY_SAVEDATA_TYPE_WRITEDATASECURE = 17,
	SCE_UTILITY_SAVEDATA_TYPE_WRITEDATA       = 18,
	SCE_UTILITY_SAVEDATA_TYPE_ERASESECURE     = 19,
	SCE_UTILITY_SAVEDATA_TYPE_ERASE           = 20,
	SCE_UTILITY_SAVEDATA_TYPE_DELETEDATA      = 21,
	SCE_UTILITY_SAVEDATA_TYPE_GETSIZE         = 22
};

/* Which one of a list is selected first */
enum
{
	SCE_UTILITY_SAVEDATA_FOCUS_NAME       = 0,  /* specified by saveName[] */
	SCE_UTILITY_SAVEDATA_FOCUS_FIRSTLIST  = 1,  /* first listed (on screen or of all?) */
	SCE_UTILITY_SAVEDATA_FOCUS_LASTLIST   = 2,  /* last listed (on screen or of all?) */
	SCE_UTILITY_SAVEDATA_FOCUS_LATEST     = 3,  /* latest by modification date (first if none) */
	SCE_UTILITY_SAVEDATA_FOCUS_OLDEST     = 4,  /* oldest by modification date (first if none) */
	SCE_UTILITY_SAVEDATA_FOCUS_FIRSTDATA  = 5,  /* first non-empty (first if none) */
	SCE_UTILITY_SAVEDATA_FOCUS_LASTDATA   = 6,  /* last non-empty (first if none) */
	SCE_UTILITY_SAVEDATA_FOCUS_FIRSTEMPTY = 7,  /* first empty (what if no empty?) */
	SCE_UTILITY_SAVEDATA_FOCUS_LASTEMPTY  = 8   /* last empty (what if no empty?) */
};

/* The structures of the guest's. A u32 with a comment is the address of one of those. Names don't need
 * a NUL if they fill all of it. */

typedef char SceUtilitySavedataSaveName[20];

typedef struct
{
	u32 buf;
	u32 bufSize;
	u32 size;               /* what there is to write, or was read */
	s32 unknown;
} PspUtilitySavedataFileData;

typedef struct
{
	guest_u64 size;
	char name[16];
} PspUtilitySavedataSizeEntry;

typedef struct
{
	s32 numSecureEntries;
	s32 numNormalEntries;
	u32 secureEntries;      /* PspUtilitySavedataSizeEntry */
	u32 normalEntries;      /* PspUtilitySavedataSizeEntry */
	s32 sectorSize;
	s32 freeSectors;
	s32 freeKB;
	char freeString[8];
	s32 neededKB;
	char neededString[8];
	s32 overwriteKB;
	char overwriteString[8];
} PspUtilitySavedataSizeInfo;

typedef struct
{
	s32 st_mode;
	ScePspDateTime st_ctime;
	ScePspDateTime st_atime;
	ScePspDateTime st_mtime;
	SceUtilitySavedataSaveName name;
} SceUtilitySavedataIdListEntry;

typedef struct
{
	s32 maxCount;
	s32 resultCount;
	u32 entries;            /* SceUtilitySavedataIdListEntry */
} SceUtilitySavedataIdListInfo;

typedef struct
{
	s32 st_mode;
	u32 st_unk0;
	guest_u64 st_size;
	ScePspDateTime st_ctime;
	ScePspDateTime st_atime;
	ScePspDateTime st_mtime;
	char name[16];
} SceUtilitySavedataFileListEntry;

typedef struct
{
	u32 maxSecureEntries;
	u32 maxNormalEntries;
	u32 maxSystemEntries;
	u32 resultNumSecureEntries;
	u32 resultNumNormalEntries;
	u32 resultNumSystemEntries;
	u32 secureEntries;      /* SceUtilitySavedataFileListEntry */
	u32 normalEntries;      /* SceUtilitySavedataFileListEntry */
	u32 systemEntries;      /* SceUtilitySavedataFileListEntry */
} SceUtilitySavedataFileListInfo;

typedef struct
{
	s32 clusterSize;
	s32 freeClusters;
	s32 freeSpaceKB;
	char freeSpaceStr[8];
} SceUtilitySavedataMsFreeInfo;

typedef struct
{
	s32 usedClusters;
	s32 usedSpaceKB;
	char usedSpaceStr[8];
	s32 usedSpace32KB;
	char usedSpace32Str[8];
} SceUtilitySavedataUsedDataInfo;

typedef struct
{
	char gameName[13];
	char pad[3];
	SceUtilitySavedataSaveName saveName;
	SceUtilitySavedataUsedDataInfo info;
} SceUtilitySavedataMsDataInfo;

/* The request that sceUtilitySavedataInitStart() gets */
typedef struct
{
	pspUtilityDialogCommon common;

	u32 mode;               /* SCE_UTILITY_SAVEDATA_TYPE_* */
	s32 bind;
	s32 overwriteMode;      /* use 0x10  ? */

	char gameName[13];      /* what the names of all the game's saves start with */
	char unused[3];
	SceUtilitySavedataSaveName saveName;  /* the rest of the name, normally a number */
	u32 saveNameList;       /* SceUtilitySavedataSaveName, up to an empty one */
	char fileName[13];      /* of the data file, for example DATA.BIN */
	char unused2[3];

	/* The data, not encrypted */
	u32 dataBuf;
	u32 dataBufSize;
	u32 dataSize;

	PspUtilitySavedataSFOParam sfoParam;

	PspUtilitySavedataFileData icon0FileData;
	PspUtilitySavedataFileData icon1FileData;
	PspUtilitySavedataFileData pic1FileData;
	PspUtilitySavedataFileData snd0FileData;

	u32 newData;            /* PspUtilitySavedataFileData */
	u32 focus;              /* SCE_UTILITY_SAVEDATA_FOCUS_* */
	s32 abortStatus;

	/* SCE_UTILITY_SAVEDATA_TYPE_SIZES */
	u32 msFree;             /* SceUtilitySavedataMsFreeInfo */
	u32 msData;             /* SceUtilitySavedataMsDataInfo */
	u32 utilityData;        /* SceUtilitySavedataUsedDataInfo */

	u8 key[16];

	u32 secureVersion;
	s32 multiStatus;

	u32 idList;             /* SceUtilitySavedataIdListInfo, for _LIST */
	u32 fileList;           /* SceUtilitySavedataFileListInfo, for _FILES */
	u32 sizeInfo;           /* PspUtilitySavedataSizeInfo, for _GETSIZE */
} SceUtilitySavedataParam;

/* One of the saves that a dialog shows */
#define SAVE_NAME_SIZE 256
typedef struct
{
	s64 size;               /* 0 if there is nothing there yet */
	char name[SAVE_NAME_SIZE];
	char dir[SAVE_NAME_SIZE];  /* its directory, which is the game's name and that */
	int idx;

	char title[128];
	char saveTitle[128];
	char saveDetail[1024];

	bool broken;
	struct tm modif_time;
	ppge_image_t *texture;  /* its icon, or NULL */
} save_info_t;

/* Makes the directory for saves. */
void savedata_init(void);
/* PARAM.SFO of the last save that was used is kept until this, which goes after every system call: the
 * game can change it itself. */
void savedata_forget_sfo(void);

/* Its key as text, "" if there is none */
#define SAVE_KEY_SIZE 33
void savedata_key(char out[SAVE_KEY_SIZE], const SceUtilitySavedataParam *param);

/* What a request does. The result is an error, or 0. They write to the guest's memory, and to param. save is
 * the name of a save, without the game's. */

int savedata_load(SceUtilitySavedataParam *param, const char *save, bool secure);
int savedata_save(SceUtilitySavedataParam *param, const char *save, bool secure);
/* A whole save. False if it isn't there. */
bool savedata_delete(const SceUtilitySavedataParam *param, const char *dir);
/* One file of it */
int savedata_delete_file(const SceUtilitySavedataParam *param);
int savedata_get_sizes(SceUtilitySavedataParam *param);
void savedata_get_list(const SceUtilitySavedataParam *param);
/* request is where the game has it. */
int savedata_get_files(SceUtilitySavedataParam *param, u32 request, const char *save);
/* False if there is no such save. */
bool savedata_get_size(const SceUtilitySavedataParam *param);

/* The saves that the dialog is about */

/* Finds them. param is kept, and NULL for none. An error, or 0. Without icons if the dialog isn't one that
 * is seen. */
int savelist_set_request(SceUtilitySavedataParam *param);
/* Comes after savelist_do_state() for a state that is loaded: with the saves of this request, or NULL for none.
 * They are looked for again only if something could have changed. */
void savelist_loaded(SceUtilitySavedataParam *param);
SceUtilitySavedataParam *savelist_request(void);
void savelist_set_icons(bool icons);
/* For a new game, whose memory doesn't have the icons. Frees all there is. */
void savelist_reset(void);
/* Whether the request can be about more than one */
bool savelist_is_multiple(const SceUtilitySavedataParam *param);
int savelist_count(void);
/* Never NULL */
const save_info_t *savelist_get(int i);
/* The one that's selected first */
int savelist_focus(void);
/* The one that was used last, for a dialog that doesn't ask */
int savelist_selected(void);
void savelist_select(int i);
/* The name of the save, which is the request's for i below 0 and if there is no list */
void savelist_name(char out[SAVE_NAME_SIZE], int i);
void savelist_do_state(PointerWrap *p);
