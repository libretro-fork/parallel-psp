/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef COMMON_SWITCH_MEMORY_H
#define COMMON_SWITCH_MEMORY_H

/* What the system of the Switch and the Switch 2 has to be asked for: memory
 * for compiled code, and the guest's memory with its mirrors. C89.
 *
 * All of it is made and given back by one thread at a time. */

#include <stddef.h>

/* (a test has a system of its own: Tools/switchmem) */
#if defined(__SWITCH__) || defined(SWITCH_MEMORY_TEST)
#define HAVE_SWITCH_CODE 1

#ifdef __cplusplus
extern "C" {
#endif

/* Code is written at one address and run at another. What was written there is
 * not what runs until it has been published. */

/* Whether there is any memory for code. What the CPU's recompiler takes is set
 * aside when this is first asked, so that it is there if the answer is yes. */
int switch_code_available(void);
/* Where it runs, or NULL. *rw is where to write it. */
void *switch_code_alloc(size_t size, void **rw);
void switch_code_free(void *rx);
/* Of where it runs, in memory from switch_code_alloc(). 0 if what was there before stays. */
int switch_code_publish(const void *start, const void *end);

/* One block of zeroes that is seen at several addresses of a 4 GB range. */

/* The range, or NULL if the system does not let the program do that */
void *switch_arena_make(size_t size);
/* 0 if it could not be done */
int switch_arena_view(void *at, size_t offset, size_t size);
void switch_arena_unview(void *at);
/* With the views that are left */
void switch_arena_free(void);

/* Everything, before the core goes */
void switch_memory_release(void);

#ifdef __cplusplus
}
#endif

#endif
#endif
