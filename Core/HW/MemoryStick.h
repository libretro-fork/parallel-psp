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

/* The memory stick: whether there is one in the slot, and what is free on it. */

#pragma once

#include "Common/CommonTypes.h"
#include "Common/Serialize/Serializer.h"

typedef enum MemStickState {
	PSP_MEMORYSTICK_STATE_INSERTED     = 1,
	PSP_MEMORYSTICK_STATE_NOT_INSERTED = 2
} MemStickState;

typedef enum MemStickFatState {
	PSP_FAT_MEMORYSTICK_STATE_UNASSIGNED = 0,
	PSP_FAT_MEMORYSTICK_STATE_ASSIGNED   = 1
} MemStickFatState;

typedef enum MemStickDriverState {
	PSP_MEMORYSTICK_STATE_DRIVER_READY    = 1,
	PSP_MEMORYSTICK_STATE_DRIVER_BUSY     = 2,
	PSP_MEMORYSTICK_STATE_DEVICE_INSERTED = 4,
	PSP_MEMORYSTICK_STATE_DEVICE_REMOVED  = 8
} MemStickDriverState;

#define MEMORY_STICK_SECTOR_SIZE (32 * 1024)

void MemoryStick_Init(void);
void MemoryStick_Shutdown(void);
void MemoryStick_DoState(PointerWrap *p);

MemStickState MemoryStick_State(void);
MemStickFatState MemoryStick_FatState(void);
void MemoryStick_SetState(MemStickState state);
void MemoryStick_SetFatState(MemStickFatState state);

/* For the game that has its save data in directories that start with this. */
void MemoryStick_NotifyGameName(const char *game);
u64 MemoryStick_FreeSpace(const char *game);
/* Something on it changed. */
void MemoryStick_NotifyWrite(void);
/* The same for as long as nothing did. */
u32 MemoryStick_WriteGeneration(void);
