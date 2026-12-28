/* Copyright 2008 Dolphin Emulator Project
 * Licensed under GPLv2+
 * Refer to the license.txt file included. */

/* Faults that the recompiled code makes on purpose, before the frontend hears of them. */

#pragma once

#include <stdint.h>
#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Gets the address that couldn't be accessed, and the registers, as MachineContext.h has them. True if they are such
 * that the code can go on. */
typedef bool (*bad_access_handler_t)(uintptr_t address, void *context);

void exception_handler_install(bad_access_handler_t handler);
void exception_handler_uninstall(void);

#ifdef __cplusplus
}
#endif
