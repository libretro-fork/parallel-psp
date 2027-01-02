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

/* sigaction */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif

#include "ppsspp_config.h"

#if PPSSPP_PLATFORM(WINDOWS) && !PPSSPP_PLATFORM(UWP)
#include "Common/CommonWindows.h"
#endif

#include "Core/HLE/sceIo.h"
#include "Core/HLE/sceSas.h"
#include "Core/HW/VideoMemory.h"
#include "Core/MemMapC.h"

#if PPSSPP_VIDEO_MEMORY_FAULTS && !PPSSPP_PLATFORM(WINDOWS)
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>
#endif

#if PPSSPP_VIDEO_MEMORY_FAULTS
retro_atomic_int_t g_videoMemoryPending;
#endif
u32 g_videoMemoryPageSizeOverride;

static bool protect_pages(void *context, u32 address, u32 size, bool protect)
{
	(void)context;
	return ProtectVideoPages(address, size, protect);
}

static video_memory_t pending = { { { 0, 0, 0, 0, NULL, NULL } }, 0, protect_pages, NULL, 4096 };

/* Every call that can change what is pending ends with this. */
static bool publish(bool result)
{
#if PPSSPP_VIDEO_MEMORY_FAULTS
	retro_atomic_store_release_int(&g_videoMemoryPending, pending.count != 0);
#endif
	return result;
}

#if PPSSPP_VIDEO_MEMORY_FAULTS
/* Pages up to 64 KiB: 4 KiB on most systems, 16 KiB on Apple silicon and some Android devices.
 * A bigger page only means an access next to a video buffer fills it sooner. */
static bool use_page_size(u32 host_page_size)
{
	const u32 size = g_videoMemoryPageSizeOverride ? g_videoMemoryPageSizeOverride : host_page_size;

	if (size < 4096 || size > 65536 || (size & (size - 1)) || size % host_page_size)
		return false;
	return pending.page_size == size || video_memory_set_page_size(&pending, size);
}
#endif

#if PPSSPP_PLATFORM(WINDOWS) && !PPSSPP_PLATFORM(UWP)
static PVOID exception_handler;
static DWORD owner_thread;
static bool handling_fault; /* only the owner's thread looks at it */

static LONG NTAPI video_access(PEXCEPTION_POINTERS exception)
{
	const EXCEPTION_RECORD *record = exception->ExceptionRecord;
	u32 guest;
	bool resolved;

	if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record->NumberParameters < 2
			|| record->ExceptionInformation[0] == 8 || GetCurrentThreadId() != owner_thread || handling_fault)
		return EXCEPTION_CONTINUE_SEARCH;
	if (!pending.count || !VideoGuestAddress(record->ExceptionInformation[1], &guest)
			|| !video_memory_contains(&pending, guest, 1))
		return EXCEPTION_CONTINUE_SEARCH;
	handling_fault = true;
	resolved       = publish(video_memory_resolve(&pending, guest, 1));
	handling_fault = false;
	return resolved ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}
#elif PPSSPP_VIDEO_MEMORY_FAULTS
/* The handler goes in front of whatever was there (the JIT's fault handler, say), and hands
 * anything that isn't a pending video page on to it. It runs on the faulting thread's own
 * stack, not an alternate one: filling the pages can go deep into the GPU driver. */
static bool installed;
static pthread_t owner_thread;
static volatile sig_atomic_t handling_fault;
static volatile sig_atomic_t chaining;
static struct sigaction old_segv;
static struct sigaction old_bus;

static void video_access(int sig, siginfo_t *info, void *context);

static bool is_current(int sig)
{
	struct sigaction current;

	return sigaction(sig, NULL, &current) == 0 && (current.sa_flags & SA_SIGINFO) && current.sa_sigaction == video_access;
}

static void chain(int sig, siginfo_t *info, void *context)
{
	const struct sigaction *old = sig == SIGBUS ? &old_bus : &old_segv;

	/* Reached again from the handler it hands on to (one that kept an earlier install of this
	 * one as its own previous): give the fault the default action instead of going round. */
	if (chaining)
	{
		signal(sig, SIG_DFL);
		return;
	}
	chaining = 1;
	if (old->sa_flags & SA_SIGINFO)
		old->sa_sigaction(sig, info, context);
	else if (old->sa_handler == SIG_DFL)
		/* Returning re-runs the access, which now gets the default action. */
		signal(sig, SIG_DFL);
	else if (old->sa_handler != SIG_IGN)
		old->sa_handler(sig);
	chaining = 0;
}

static void video_access(int sig, siginfo_t *info, void *context)
{
	/* A fault, not a signal sent with kill(). Darwin reports some PROT_NONE accesses as SIGBUS. */
	const bool access = info->si_code > 0;
	u32 guest;

	if (access && !handling_fault && pthread_equal(pthread_self(), owner_thread) && pending.count
			&& VideoGuestAddress((uintptr_t)info->si_addr, &guest) && video_memory_contains(&pending, guest, 1))
	{
		bool resolved;

		handling_fault = 1;
		resolved       = publish(video_memory_resolve(&pending, guest, 1));
		handling_fault = 0;
		if (resolved)
			return;
	}
	chain(sig, info, context);
}
#endif

bool CanDeferVideoMemory(void)
{
#if PPSSPP_PLATFORM(WINDOWS) && !PPSSPP_PLATFORM(UWP)
	SYSTEM_INFO info;

	if (!g_memBase)
		return false;
	GetSystemInfo(&info);
	if (!use_page_size(info.dwPageSize))
		return false;
	if (!exception_handler)
	{
		owner_thread      = GetCurrentThreadId();
		exception_handler = AddVectoredExceptionHandler(TRUE, video_access);
	}
	/* Another one may take over. */
	if (!pending.count)
		owner_thread = GetCurrentThreadId();
	return exception_handler && owner_thread == GetCurrentThreadId();
#elif PPSSPP_VIDEO_MEMORY_FAULTS
	if (!g_memBase || !use_page_size((u32)sysconf(_SC_PAGESIZE)))
		return false;
	/* Again if something went in front of it, or took it out, since. */
	if (!installed || !is_current(SIGSEGV))
	{
		struct sigaction sa;

		memset(&sa, 0, sizeof(sa));
		sa.sa_sigaction = video_access;
		/* A fault while filling pages reaches the handler again, which hands it on. */
		sa.sa_flags     = SA_SIGINFO | SA_NODEFER;
		sigemptyset(&sa.sa_mask);
		if (sigaction(SIGSEGV, &sa, &old_segv) != 0)
			return false;
#ifdef __APPLE__
		if (sigaction(SIGBUS, &sa, &old_bus) != 0)
		{
			sigaction(SIGSEGV, &old_segv, NULL);
			return false;
		}
#endif
		owner_thread = pthread_self();
		installed    = true;
	}
	/* Another one may take over. */
	if (!pending.count)
		owner_thread = pthread_self();
	return pthread_equal(owner_thread, pthread_self()) != 0;
#else
	return false;
#endif
}

bool TrackVideoMemory(u32 address, u32 size, void *owner, video_memory_fill_t fill)
{
	if (!CanDeferVideoMemory())
		return false;
	/* A mix on the other thread may be using the pages that are about to be protected. */
	__SasWaitForMix();
	__IoFinishReadsAt(address, size);
	return publish(video_memory_track(&pending, address, size, owner, fill));
}

bool ResolveVideoMemory(u32 address, u32 size)
{
	return publish(video_memory_resolve(&pending, address, size));
}

bool ResolveAllVideoMemory(void)
{
	return publish(video_memory_resolve_all(&pending));
}

bool ResolveVideoMemoryOwner(void *owner)
{
	return publish(video_memory_resolve_owner(&pending, owner));
}

bool DiscardVideoMemoryOwner(void *owner)
{
	return publish(video_memory_discard_owner(&pending, owner));
}

bool PrepareVideoMemoryOverwrite(u32 address, u32 size)
{
	return publish(video_memory_prepare_overwrite(&pending, address, size));
}

bool HasVideoMemory(u32 address, u32 size)
{
	return video_memory_contains(&pending, address, size);
}

bool HasVideoMemoryBut(u32 address, u32 size, video_memory_fill_t fill)
{
	return video_memory_contains_but(&pending, address, size, fill);
}

bool HasVideoMemoryOwner(const void *owner)
{
	return video_memory_contains_owner(&pending, owner);
}

void ResetVideoMemory(void)
{
	video_memory_forget_all(&pending);
	publish(true);
#if PPSSPP_PLATFORM(WINDOWS) && !PPSSPP_PLATFORM(UWP)
	if (exception_handler)
		RemoveVectoredExceptionHandler(exception_handler);
	exception_handler = NULL;
	owner_thread      = 0;
#elif PPSSPP_VIDEO_MEMORY_FAULTS
	if (!installed)
		return;
	/* Only if nothing went in front of it since; otherwise it stays, with nothing pending. */
	if (is_current(SIGSEGV))
		sigaction(SIGSEGV, &old_segv, NULL);
#ifdef __APPLE__
	if (is_current(SIGBUS))
		sigaction(SIGBUS, &old_bus, NULL);
#endif
	installed = false;
#endif
}
