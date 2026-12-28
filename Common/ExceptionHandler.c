/* Copyright 2008 Dolphin Emulator Project
 * Licensed under GPLv2+
 * Refer to the license.txt file included. */

#include <retro_posix_source.h>

#include "Common/ExceptionHandler.h"
#include "Common/LogC.h"
#include "Common/MachineContext.h"

#ifndef MACHINE_CONTEXT_SUPPORTED

void exception_handler_install(bad_access_handler_t handler)
{
	(void)handler;
	ERROR_LOG(LOG_System, "Exception handler not implemented on this platform, can't install");
}

void exception_handler_uninstall(void)
{
}

#else

static bad_access_handler_t bad_access;

#if PPSSPP_PLATFORM(WINDOWS)

static PVOID installed;

static LONG NTAPI on_exception(PEXCEPTION_POINTERS exception)
{
	const EXCEPTION_RECORD *record = exception->ExceptionRecord;

	/* The first of the two is 8 for what may not be executed. */
	if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->ExceptionInformation[0] != 8
			&& bad_access((uintptr_t)record->ExceptionInformation[1], exception->ContextRecord))
		return EXCEPTION_CONTINUE_EXECUTION;
	return EXCEPTION_CONTINUE_SEARCH;
}

void exception_handler_install(bad_access_handler_t handler)
{
	bad_access = handler;
	if (installed)
		return;
	/* Before the others, but the sanitizer's. */
#ifdef USE_ASAN
	installed = AddVectoredExceptionHandler(FALSE, on_exception);
#else
	installed = AddVectoredExceptionHandler(TRUE, on_exception);
#endif
	INFO_LOG(LOG_System, "Installed exception handler");
}

void exception_handler_uninstall(void)
{
	if (!installed)
		return;
	RemoveVectoredExceptionHandler(installed);
	installed = NULL;
	INFO_LOG(LOG_System, "Removed exception handler");
}

#else

#include <signal.h>
#include <string.h>

/* Darwin reports some faults (e.g. on PROT_NONE pages) as SIGBUS. */
#ifdef __APPLE__
#define SIGNALS 2
#else
#define SIGNALS 1
#endif
static const int signals[2] = { SIGSEGV, SIGBUS };
static struct sigaction before[2];

/* A crash reporter, say */
static void pass_on(int sig, siginfo_t *info, void *context)
{
	const struct sigaction *previous = &before[sig == SIGSEGV ? 0 : 1];

	if (previous->sa_flags & SA_SIGINFO)
		previous->sa_sigaction(sig, info, context);
	else if (previous->sa_handler == SIG_DFL)
		signal(sig, SIG_DFL);
	else if (previous->sa_handler != SIG_IGN)
		previous->sa_handler(sig);
}

static void on_signal(int sig, siginfo_t *info, void *raw_context)
{
	ucontext_t *context = (ucontext_t *)raw_context;
	const int code      = info->si_code;
	/* The rest are not an address fault we can do anything with - an MTE, protection-key or shadow stack fault,
	 * or a signal sent with kill(). Returning from one of those would re-run the faulting instruction forever. */
	const bool is_address = sig == SIGSEGV ? (code == SEGV_MAPERR || code == SEGV_ACCERR) : (code == BUS_ADRERR || code == BUS_ADRALN);
#ifdef __OpenBSD__
	SContext *registers = context;
#elif defined(__APPLE__)
	/* uc_mcontext is a pointer here, and the registers are in its thread state. */
	SContext *registers = &context->uc_mcontext->__ss;
#else
	SContext *registers = (SContext *)&context->uc_mcontext;
#endif

	if (!is_address || !bad_access((uintptr_t)info->si_addr, registers))
		pass_on(sig, info, raw_context);
}

/* It runs on the stack that is there. SA_ONSTACK is for the frontend's threads that have one of their own for it: an
 * overflow of the stack can only be passed on there. */
void exception_handler_install(bad_access_handler_t handler)
{
	struct sigaction action;
	int i;

	if (bad_access)
	{
		bad_access = handler;
		return;
	}
	bad_access = handler;
	memset(&action, 0, sizeof(action));
	action.sa_sigaction = on_signal;
	action.sa_flags     = SA_SIGINFO | SA_ONSTACK;
	sigemptyset(&action.sa_mask);
	for (i = 0; i < SIGNALS; i++)
		sigaction(signals[i], &action, &before[i]);
	INFO_LOG(LOG_System, "Installed exception handler");
}

void exception_handler_uninstall(void)
{
	int i;

	if (!bad_access)
		return;
	for (i = 0; i < SIGNALS; i++)
		sigaction(signals[i], &before[i], NULL);
	bad_access = NULL;
	INFO_LOG(LOG_System, "Uninstalled exception handler");
}

#endif
#endif
