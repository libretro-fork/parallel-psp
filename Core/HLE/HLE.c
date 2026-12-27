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

/* What a system call goes to, and what is done before and after it. */

#include <retro_posix_source.h>

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>

#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/CoreC.h"
#include "Core/CoreTimingC.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/HLETables.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/sceFont.h"
#include "Core/HLE/sceKernel.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelModule.h"
#include "Core/HLE/sceKernelThread.h"

enum {
	HLE_AFTER_NOTHING           = 0x00,
	HLE_AFTER_RESCHED           = 0x01,
	/* The current thread's callbacks */
	HLE_AFTER_CURRENT_CALLBACKS = 0x02,
	/* The same, and reschedules */
	HLE_AFTER_RESCHED_CALLBACKS = 0x08,
	/* Run interrupts (and probably reschedule) */
	HLE_AFTER_RUN_INTERRUPTS    = 0x10,
	/* Don't fill temp regs with 0xDEADBEEF. */
	HLE_AFTER_SKIP_DEADBEEF     = 0x40,
	/* Execute pending mips calls. */
	HLE_AFTER_QUEUED_CALLS      = 0x80,
	/* Run the events that are due */
	HLE_AFTER_CORETIMING_FORCE_CHECK = 0x100,
	/* The GE runs before the rest of this, part 2 */
	HLE_SPLIT_SYSCALL_OVER_GE   = 0x200,
	HLE_SPLIT_SYSCALL_PART2     = 0x400
};

/* A system call instruction has 8 bits for the module and 12 for the function. */
#define SYSCALL_OP(module, func) (0x0000000C | ((u32)(module) << 18) | ((u32)(func) << 6))
#define SYSCALL_MODULE(op)       (((op) >> 18) & 0xFF)
#define SYSCALL_FUNC(op)         (((op) >> 6) & 0xFFF)
#define BAD_FUNC                 0xFFF
#define BAD_SYSCALL_OP           SYSCALL_OP(0xFF, BAD_FUNC)

typedef struct
{
	const char *name;
	int count;
	const HLEFunction *funcs;
} hle_module_t;

/* What a syscall of a state means is its index in here, and in the module's functions. */
static hle_module_t modules[256];
static int module_count;

static int delayedResultEvent = -1;
static int after_syscall = HLE_AFTER_NOTHING;
static const char *resched_reason;
/* NOTE: This needs to be saved in DoState somehow! */
static int split_syscall_cycles;

/* The calls in flight: they can call each other, see hle_push_call(). */
static const HLEFunction *call_stack[16];
static int call_depth;

static u32 idle_op;

/* Modules that games try to load from disk, that we should not load normally. Instead we just HLE hook them. */
typedef struct
{
	/* The name from the PRX header. Probably, we should really blacklist on the module names of the exported symbol metadata. */
	const char *module;
	/* Technically a module can export functions with different module names, but doesn't seem to happen. */
	const char *library;
	int flag;  /* HLE_LIB_* */
} library_t;

static const library_t libraries[] = {
	{ "sceATRAC3plus_Library", "sceAtrac3plus", HLE_LIB_ATRAC },
	{ "sceFont_Library", "sceLibFont", HLE_LIB_FONT },
	{ "SceFont_Library", "sceLibFont", HLE_LIB_FONT },
	{ "SceFont_Library", "sceLibFttt", HLE_LIB_FONT },
	{ "SceHttp_Library", "sceHttp", 0 },
	{ "sceMpeg_library", "sceMpeg", HLE_LIB_MPEG },
	{ "sceMp3_Library", "sceMp3", HLE_LIB_MP3 },
	{ "sceNetAdhocctl_Library", NULL, 0 },
	{ "sceNetAdhocDownload_Library", NULL, 0 },
	{ "sceNetAdhocMatching_Library", NULL, 0 },
	{ "sceNetApDialogDummy_Library", NULL, 0 },
	{ "sceNetAdhoc_Library", NULL, 0 },
	{ "sceNetApctl_Library", NULL, 0 },
	{ "sceNetInet_Library", NULL, 0 },
	{ "sceNetResolver_Library", NULL, 0 },
	{ "sceNet_Library", NULL, 0 },
	{ "sceNetAdhocAuth_Service", NULL, 0 },
	{ "sceNetIfhandle_Service", NULL, 0 },
	{ "sceSsl_Module", NULL, 0 },
	{ "sceMemab", NULL, 0 },  /* Underlying AdHoc crypto library */
	{ "sceAvcodec_driver", NULL, 0 },
	{ "sceAudiocodec_Driver", NULL, 0 },
	{ "sceAudiocodec", NULL, 0 },
	{ "sceVideocodec_Driver", NULL, 0 },
	{ "sceVideocodec", NULL, 0 },
	{ "sceMpegbase_Driver", NULL, 0 },
	{ "sceMpegbase", NULL, 0 },
	{ "scePsmf_library", "scePsmf", HLE_LIB_PSMF },
	{ "scePsmfP_library", "scePsmfPlayer", HLE_LIB_PSMFPLAYER },
	{ "scePsmfPlayer", "scePsmfPlayer", HLE_LIB_PSMFPLAYER },
	{ "sceSAScore", "sceSasCore", 0 },
	{ "sceCcc_Library", "sceCcc", HLE_LIB_CCC },
	/* libmp4.prx needs 41 functions from mp4msv.prx, so the two only make sense swapped together. */
	{ "sceMp4_library", "sceMp4", HLE_LIB_MP4 },
	{ "mp4msv_module", "mp4msv", HLE_LIB_MP4 },
	{ "SceParseHTTPheader_Library", "sceParseHttp", HLE_LIB_PARSEHTTP },
	{ "SceParseURI_Library", "sceParseUri", HLE_LIB_PARSEURI },
	/* Dependency-free libraries games carry on the disc (never loaded from firmware). */
	{ "sceDEFLATE_Library", "sceDeflt", HLE_LIB_DEFLT },
	{ "sceADLER32_Library", "sceAdler", HLE_LIB_ADLER },
	{ "sceMD5_Library", "sceMd5", HLE_LIB_MD5 },
	{ "sceSHA256_Library", "sceSha256", HLE_LIB_SHA256 },
	{ "sceMT19937_Library", "sceMt19937", HLE_LIB_MT19937 },
	{ "sceSfmt19937_Library", "sceSfmt19937", HLE_LIB_SFMT19937 },
	/* sceHeap imports only Kernel_Library and ThreadManForUser. */
	{ "sceHeap_Library", "sceHeap", HLE_LIB_HEAP },
	/* Guessing these names */
	{ "sceJpeg", "sceJpeg", 0 },
	{ "sceJpeg_library", "sceJpeg", 0 },
	{ "sceJpeg_Library", "sceJpeg", 0 }
};

/* The ones that run for real unless the player wants ours: stable, and we have less to offer.
 *
 * PSMF testing issue: #20200
 * sceCcc is simply a character conversion library, zero deps. If available we just load it.
 * sceDeflt is zip format decompression.
 * sceSmft19937 and sceMt19937 are random number generation.
 * sceAdler, sceSha256, sceMd5 are hashes.
 * sceHeap is a memory allocator wrapper.
 *
 * All these are found in game discs, and are basically dependency-less libraries that we
 * can just run as-is, no need for HLE. Games always ship these if they use them.
 *
 * sceFont is the odd one out: the module is on the disc like the others, but it reads its fonts
 * from flash0:/font, so it is only usable with a firmware dump installed - see
 * HLECheckModuleAvailability, which puts the HLE back when those fonts aren't there.
 *
 * sceParseUri and sceParseHttp are not here - those two are also in the firmware, and
 * sceUtility can load them (modules 0x103 and 0x104), so unlike the rest a game may import them
 * without carrying a copy.
 *
 * sceMpeg and sceMp4 are video, and unlike the rest above they need a module we may not have -
 * sceMp4's two are firmware-only. HLECheckModuleAvailability takes the flag back off when the
 * module isn't there, as it does for sceFont's fonts. */
#define FIRST_REAL_LIBRARIES (HLE_LIB_PSMF | HLE_LIB_PSMFPLAYER | HLE_LIB_CCC)
#define REAL_LIBRARIES (FIRST_REAL_LIBRARIES | HLE_LIB_DEFLT | HLE_LIB_ADLER | HLE_LIB_MD5 | HLE_LIB_SHA256 | \
	HLE_LIB_MT19937 | HLE_LIB_SFMT19937 | HLE_LIB_HEAP | HLE_LIB_FONT | HLE_LIB_MPEG | HLE_LIB_MP4)

/* Which modules we're HLE-ing is part of the machine's state, not a live setting: it's decided
 * when each module is loaded, and the syscall stubs written into memory then are what a savestate
 * captures. So latch it on the first use after boot, save it in the state, and restore it on load
 * - otherwise a state made on one side of the boundary gets its imports re-resolved against the
 * other, and every call into the module lands on an unresolved stub. Changing the setting takes
 * effect on the next boot, which is the only point it could have taken effect anyway. */
static int disabled_libraries;
static bool disabled_known;

/* Flags we can't honour this boot, because the modules they need aren't there. A missing dump
 * leaves the HLE in place rather than handing the game unresolved imports, which is much worse
 * than our stubs. Checked at every boot, since the dump can appear between runs. */
static int unavailable_libraries;

static int choose_disabled(int always)
{
	const CompatFlags *compat = psp_compat_flags();
	int flags = config_disabled_hle() | always;

	if (compat->DisableHLESceFont)
		flags |= HLE_LIB_FONT;
	flags &= ~config_forced_hle();
	flags &= ~unavailable_libraries;

	/* Our psmf and psmfPlayer HLE plays video by calling our sceMpeg HLE, so it has nothing to talk
	 * to when the real mpeg.prx is running: the player sits in "not yet playing" forever and no
	 * frame ever comes out. The two have to be on the same side, and since sceMpeg is the one we
	 * now run for real by default, this compat flag gives way to it.
	 *
	 * Last, so it sees what sceMpeg actually ended up as rather than what was asked for - without a
	 * module to run, sceMpeg is back on HLE and the flag means what it always did. */
	if (compat->ForceHLEPsmf && !(flags & HLE_LIB_MPEG))
		flags &= ~(HLE_LIB_PSMF | HLE_LIB_PSMFPLAYER);
	return flags;
}

static int get_disabled(void)
{
	if (!disabled_known)
	{
		disabled_libraries = choose_disabled(REAL_LIBRARIES);
		disabled_known     = true;
	}
	return disabled_libraries;
}

bool hle_library_disabled(int library)
{
	return (get_disabled() & library) != 0;
}

/* An index into modules, or -1. */
static int find_module(const char *name)
{
	int i;

	for (i = 0; i < module_count; i++)
		if (!strcmp(modules[i].name, name))
			return i;
	return -1;
}

static int find_func(const hle_module_t *module, u32 nid)
{
	int i;

	for (i = 0; i < module->count; i++)
		if (module->funcs[i].ID == nid)
			return i;
	return -1;
}

bool hle_replaces_module(const char *name, bool *disabled_manually)
{
	size_t i;

	*disabled_manually = false;
	for (i = 0; i < ARRAY_SIZE(libraries); i++)
	{
		if (!string_is_equal_noncase(name, libraries[i].module))
			continue;
		if (!hle_library_disabled(libraries[i].flag))
			return true;
		*disabled_manually = !(libraries[i].flag & REAL_LIBRARIES);
		return false;
	}
	return false;
}

const HLEFunction *hle_find_import(const char *library, u32 nid, bool *is_ours, u32 *op)
{
	const int module = find_module(library);
	int func;
	size_t i;

	*is_ours = module >= 0;
	for (i = 0; i < ARRAY_SIZE(libraries); i++)
		if (libraries[i].library && string_is_equal_noncase(library, libraries[i].library))
		{
			*is_ours = !hle_library_disabled(libraries[i].flag);
			break;
		}

	if (!*is_ours || module < 0 || (func = find_func(&modules[module], nid)) < 0)
		return NULL;
	*op = SYSCALL_OP(module, func);
	return &modules[module].funcs[func];
}

/* Which files need to be present for a disable-hle-flag to be honoured.
 *
 * Two shapes end up here. sceMp4 because libmp4.prx and mp4msv.prx are firmware libraries no game
 * ships, so without firmware there is nothing to run at all. sceFont because the module is on the
 * disc like any other but reads its fonts from flash0:/font with nothing to fall back on. Either
 * way the HLE is the only thing that can serve, so the flag comes off.
 *
 * sceMpeg can come from either place: some discs carry their own mpeg.prx (Death Jr. loads
 * PSP_GAME/USRDIR/MODULES/MPEG.PRX) and don't need the firmware at all. The choice has to be made
 * here, before the game's imports are resolved, and getting it wrong leaves the game importing from
 * a module that never loads - so when the firmware hasn't got one, look on the disc for one too.
 *
 * sceMp3 and sceAtrac aren't here because they're not on by default - the user asked for those
 * specifically, and they warn at the point they would have loaded a module. */

/* Whether the disc carries its own copy of a module, for when the firmware doesn't have it. Only a
 * filename match: reading each PRX to see what it exports would be the sure way, but the name is
 * remarkably consistent, and guessing wrong here only costs us the real module.
 *
 * About a quarter of discs ship one, and in every case seen it is called mpeg.prx - but where it
 * sits varies a great deal. PSP_GAME/USRDIR/MODULE and .../MODULES are the common ones, with
 * KMODULE, PRX, AMODULE, DATA/MODULE, LAUNCHER/MODULE, PSP152 and plain USRDIR also turning up -
 * and EACN/PRX/MODULE, which is five deep. Hence the generous depth.
 *
 * budget is how many entries it may still look at, so a disc laid out in some way nobody expected can't
 * turn this into a long walk during boot. Listing a directory is cheap - it reads the ISO's own
 * records, not files. path has the directory, and is left as it was. */
static bool find_on_disc(char *path, size_t size, const char *name, int depth, int *budget)
{
	const size_t length = strlen(path);
	psp_dir_list_t list;
	bool found = false;
	int i;

	if (depth > 8 || *budget <= 0)
		return false;
	pspfs_list(path, &list);
	*budget -= list.count;
	for (i = 0; i < list.count && !found; i++)
	{
		const PSPFileInfo *entry = &list.entries[i];

		if (entry->type != FILETYPE_DIRECTORY)
			found = string_is_equal_noncase(entry->name, name);
		else if (strcmp(entry->name, ".") && strcmp(entry->name, ".."))
		{
			if ((size_t)snprintf(path + length, size - length, "%s/", entry->name) < size - length)
				found = find_on_disc(path, size, name, depth + 1, budget);
			path[length] = '\0';
		}
	}
	psp_dir_list_free(&list);
	return found;
}

void HLECheckModuleAvailability(void)
{
	char path[PSP_PATH_SIZE];
	int budget = 10000;

	unavailable_libraries = 0;

	/* libfont.prx/sceFont is shipped on game discs but reads its fonts from flash0:/font and has
	 * nothing to fall back on, so the fonts are required. */
	if (!NandFontsComplete())
	{
		unavailable_libraries |= HLE_LIB_FONT;
		INFO_LOG(LOG_HLE, "flash0:/font doesn't have this firmware's fonts - using the HLE sceFont rather than the disc's.");
	}

	/* No game ships the MP4 libraries and they only appear in firmware 6.00 and later, so an older
	 * dump legitimately hasn't got them. Dropping the flag here doesn't rescue anything - our
	 * sceMp4 HLE is very nearly all stubs - so without those files MP4 playback is simply not
	 * available. Nothing is said about it here because almost nothing uses sceMp4, and a warning
	 * every boot would be noise; sceUtility says it instead, when something actually asks. */
	if (!pspfs_exists("flash0:/kd/libmp4.prx") || !pspfs_exists("flash0:/kd/mp4msv.prx"))
	{
		unavailable_libraries |= HLE_LIB_MP4;
		INFO_LOG(LOG_HLE, "flash0:/kd doesn't have libmp4.prx and mp4msv.prx - using the HLE sceMp4.");
	}

	/* Nothing on screen for this one: the sceMpeg HLE is good enough that landing on it is not
	 * something to interrupt the player over. Worth a line in the log, since it explains why a
	 * video looks different from how it looks with the real module. */
	strlcpy(path, "disc0:/", sizeof(path));
	if (!pspfs_exists("flash0:/kd/mpeg.prx") && !find_on_disc(path, sizeof(path), "mpeg.prx", 0, &budget))
	{
		unavailable_libraries |= HLE_LIB_MPEG;
		INFO_LOG(LOG_HLE, "Neither flash0:/kd nor the disc has mpeg.prx - using the HLE sceMpeg.");
	}
}

static void delayed_result(u64 userdata, int cycles_late)
{
	SceUID thread = (SceUID)userdata;
	u32 error;
	SceUID verify = __KernelGetWaitID(thread, WAITTYPE_HLEDELAY, &error);
	/* The top 32 bits are those of a 64 bit result, which only older states have. */
	u64 result    = (userdata & 0xFFFFFFFF00000000ULL) | __KernelGetWaitValue(thread, &error);

	(void)cycles_late;
	if (error == 0 && verify == 1)
	{
		__KernelResumeThreadFromWait64(thread, result);
		__KernelReSchedule("woke from hle delay");
	}
	else
		WARN_LOG(LOG_HLE, "Someone else woke up HLE-blocked thread %d?", thread);
}

void HLEInit(void)
{
	RegisterAllModules();
	/* Not chosen here: the compat flags this depends on aren't loaded yet. */
	disabled_known     = false;
	call_depth         = 0;
	delayedResultEvent = coretiming_register("HLEDelayedResult", delayed_result);
	idle_op            = hle_syscall_op("FakeSysCalls", NID_IDLE);
}

void HLEDoState(PointerWrap *p)
{
	int ver = state_section(p, "HLE", 1, 3);

	if (!ver)
		return;

	if (ver >= 3)
	{
		/* Whatever the config says now, a state's modules were loaded under these flags. */
		get_disabled();
		STATE_DO(p, disabled_libraries);
	}
	else if (state_loading(p))
	{
		/* Older states didn't save the flags. They were all made before any module graduated past
		 * these, so resolving their imports against today's defaults would leave the ones since
		 * (sceMpeg, sceFont, the leaf libraries...) as unresolved stubs. */
		disabled_libraries = choose_disabled(FIRST_REAL_LIBRARIES);
		disabled_known     = true;
	}

	/* Can't be inside a syscall when saving state, reset this so errors aren't misleading. */
	if (call_depth)
		ERROR_LOG(LOG_HLE, "Can't save state while in a HLE syscall");
	call_depth = 0;

	STATE_DO(p, delayedResultEvent);
	delayedResultEvent = coretiming_restore(delayedResultEvent, "HLEDelayedResult", delayed_result);

	if (ver >= 2)
		hle_calls_do_state(p);

	state_section_end(p, "HLE");
}

void HLEShutdown(void)
{
	after_syscall = HLE_AFTER_NOTHING;
	module_count  = 0;
	hle_calls_shutdown();
	hle_format_free();
}

void RegisterHLEModule(const char *name, int numFunctions, const HLEFunction *funcTable)
{
	hle_module_t *module;

	if (module_count == ARRAY_SIZE(modules))
	{
		ERROR_LOG(LOG_HLE, "Too many modules for %s", name);
		return;
	}
	module        = &modules[module_count++];
	module->name  = name;
	module->count = numFunctions;
	module->funcs = funcTable;
}

u32 hle_syscall_op(const char *module, u32 nid)
{
	const int i = find_module(module);
	int func;

	if (i < 0)
	{
		ERROR_LOG(LOG_HLE, "Unknown module %s!", module);
		return BAD_SYSCALL_OP;
	}
	if ((func = find_func(&modules[i], nid)) < 0)
	{
		INFO_LOG(LOG_HLE, "Syscall (%s, %08x) unknown", module, nid);
		func = BAD_FUNC;
	}
	return SYSCALL_OP(i, func);
}

/* NULL if there is none. */
static const HLEFunction *find_func_by_name(const char *module, const char *func)
{
	const int i = find_module(module);
	int j;

	for (j = 0; i >= 0 && j < modules[i].count; j++)
		if (!strcmp(modules[i].funcs[j].name, func))
			return &modules[i].funcs[j];
	ERROR_LOG(LOG_HLE, "There is no %s in %s", func, module);
	return NULL;
}

u32 hle_syscall_op_by_name(const char *module, const char *func)
{
	const HLEFunction *f = find_func_by_name(module, func);

	return f ? hle_syscall_op(module, f->ID) : BAD_SYSCALL_OP;
}

void hle_write_stub(u32 address, u32 op, u32 delay_slot_op)
{
	WriteUnchecked_U32(op, address);
	WriteUnchecked_U32(delay_slot_op, address + 4);
	mips_invalidate_icache(address, 8);
}

void hle_write_missing_stub(u32 address)
{
	hle_write_stub(address, MIPS_MAKE_JR_RA(), BAD_SYSCALL_OP);
}

void hle_write_syscall(const char *module, u32 nid, u32 address)
{
	WriteUnchecked_U32(MIPS_MAKE_JR_RA(), address);
	WriteUnchecked_U32(hle_syscall_op(module, nid), address + 4);
}

void hleCheckCurrentCallbacks(void)
{
	after_syscall |= HLE_AFTER_CURRENT_CALLBACKS;
}

void hle_reschedule(const char *reason)
{
	after_syscall |= HLE_AFTER_RESCHED;
	resched_reason = reason;
}

void hle_reschedule_callbacks(const char *reason)
{
	after_syscall |= HLE_AFTER_RESCHED_CALLBACKS;
	resched_reason = reason;
}

void hleRunInterrupts(void)
{
	after_syscall |= HLE_AFTER_RUN_INTERRUPTS;
}

void hleSkipDeadbeef(void)
{
	after_syscall |= HLE_AFTER_SKIP_DEADBEEF;
}

void hleCoreTimingForceCheck(void)
{
	after_syscall |= HLE_AFTER_CORETIMING_FORCE_CHECK;
}

void hleSplitSyscallOverGe(void)
{
	after_syscall |= HLE_SPLIT_SYSCALL_OVER_GE;
}

void hle_calls_queued(void)
{
	after_syscall |= HLE_AFTER_QUEUED_CALLS;
}

/* Should be used *outside* hleLogError for example. Not the other way around: the call has ended for the
 * log, and its name is still there. */
u32 hle_delay_result(u32 result, const char *reason, int usec)
{
	const char *name = call_stack[0] ? call_stack[0]->name : "?";
	SceUID thread;

	if (!__KernelIsDispatchEnabled())
		WARN_LOG(LOG_HLE, "%s: Dispatch disabled, not delaying HLE result (right thing to do?)", name);
	/* Nothing can wait in an interrupt handler. The wait would go to the idle thread it runs on. */
	else if (__IsInInterrupt())
		WARN_LOG(LOG_HLE, "%s: In interrupt, not delaying HLE result", name);
	else
	{
		thread = __KernelGetCurThread();
		if (KernelIsThreadWaiting(thread))
			ERROR_LOG(LOG_HLE, "%s: Delaying a thread that's already waiting", name);
		coretiming_schedule(US_TO_CYCLES(usec), delayedResultEvent, thread);
		__KernelWaitCurThread(WAITTYPE_HLEDELAY, 1, result, 0, false, reason);
	}
	return result;
}

void hleEatCycles(int cycles)
{
	if (after_syscall & HLE_SPLIT_SYSCALL_OVER_GE)
		split_syscall_cycles = cycles;
	else
		/* Maybe this should Idle, at least for larger delays?  Could that cause issues? */
		currentMIPS->downcount -= cycles;
}

void hleEatMicro(int usec)
{
	hleEatCycles((int)US_TO_CYCLES(usec));
}

bool hleIsKernelMode(void)
{
	return call_depth && (call_stack[0]->flags & HLE_KERNEL_SYSCALL);
}

static void set_deadbeef_regs(void)
{
	MIPSState *mips = currentMIPS;
	int i;

	/* Not exactly the same, but any time a syscall happens, it should clear ll. */
	mips->llBit = 0;

	mips->r[MIPS_REG_COMPILER_SCRATCH] = 0xDEADBEEF;
	/* The arguments and temp regs */
	for (i = MIPS_REG_A0; i <= MIPS_REG_T7; i++)
		mips->r[i] = 0xDEADBEEF;
	mips->r[MIPS_REG_T8] = 0xDEADBEEF;
	mips->r[MIPS_REG_T9] = 0xDEADBEEF;

	mips->lo = 0xDEADBEEF;
	mips->hi = 0xDEADBEEF;
}

static void finish_syscall(void)
{
	if (after_syscall & HLE_SPLIT_SYSCALL_OVER_GE)
	{
		after_syscall &= ~HLE_SPLIT_SYSCALL_OVER_GE;
		after_syscall |= HLE_SPLIT_SYSCALL_PART2;
		/* Switch to GE execution immediately.
		 * coreState is checked after the syscall, always. */
		Core_SwitchToGe();
		return;
	}

	if (after_syscall & HLE_SPLIT_SYSCALL_PART2)
	{
		/* Eat the extra cycle we added above. */
		hleEatCycles(split_syscall_cycles + 1);
		/* Make sure to zero it so it's not accidentally re-used. */
		split_syscall_cycles = 0;
	}

	if (after_syscall & HLE_AFTER_CORETIMING_FORCE_CHECK)
		coretiming_force_check();

	if (!(after_syscall & HLE_AFTER_SKIP_DEADBEEF))
		set_deadbeef_regs();

	if (after_syscall & HLE_AFTER_QUEUED_CALLS)
		hle_calls_flush();
	if ((after_syscall & HLE_AFTER_CURRENT_CALLBACKS) && !(after_syscall & HLE_AFTER_RESCHED_CALLBACKS))
		__KernelForceCallbacks();

	if (after_syscall & HLE_AFTER_RUN_INTERRUPTS)
		__RunOnePendingInterrupt();

	if (after_syscall & HLE_AFTER_RESCHED_CALLBACKS)
		__KernelReScheduleCallbacks(resched_reason);
	else if (after_syscall & HLE_AFTER_RESCHED)
		__KernelReSchedule(resched_reason);

	after_syscall  = HLE_AFTER_NOTHING;
	resched_reason = NULL;
}

void hleFinishSyscallAfterGe(void)
{
	finish_syscall();
}

static void after_call(void)
{
	/* The call should be off the stack by now. Check here to find those that don't log. */
	if (after_syscall != HLE_AFTER_NOTHING)
		finish_syscall();
	else
		set_deadbeef_regs();
	call_depth = 0;
}

static void call_with_flags(const HLEFunction *info)
{
	const u32 flags = info->flags;

	call_stack[0] = info;
	call_depth    = 1;

	if (flags & HLE_CLEAR_STACK_BYTES)
	{
		const u32 to = currentMIPS->r[MIPS_REG_SP] - info->stackBytesToClear;

		if (to >= __KernelGetCurThreadStackStart())
			MemsetGuest(to, 0, info->stackBytesToClear);
	}

	if ((flags & HLE_NOT_DISPATCH_SUSPENDED) && !__KernelIsDispatchEnabled())
	{
		RETURN(hleLogDebug(LOG_HLE, SCE_KERNEL_ERROR_CAN_NOT_WAIT, "dispatch suspended"));
	}
	else if ((flags & HLE_NOT_IN_INTERRUPT) && __IsInInterrupt())
	{
		RETURN(hleLogDebug(LOG_HLE, SCE_KERNEL_ERROR_ILLEGAL_CONTEXT, "in interrupt"));
	}
	else
		info->func();
	after_call();
}

static void call_without_flags(const HLEFunction *info)
{
	call_stack[0] = info;
	call_depth    = 1;
	info->func();
	after_call();
}

static void log_bad_syscall(u32 pc, bool compiling)
{
	const int level   = compiling ? WARNING_LEVEL : ERROR_LEVEL;
	const char *phase = compiling ? "compile" : "run";
	kernel_import_t import;

	if (pc && kernel_find_import(pc, &import))
	{
		const int module = find_module(import.library);
		const int func   = module < 0 ? -1 : find_func(&modules[module], import.nid);

		GENERIC_LOG(LOG_HLE, level, "Unknown syscall (%s) at %08x: unresolved import %s/%08x (%s), called from '%s'", phase, pc,
			import.library, import.nid, func < 0 ? "unknown" : modules[module].funcs[func].name, import.importer);
	}
	else
	{
		char where[256];

		if (!DescribeModuleAddress(pc, where, sizeof(where)))
			strlcpy(where, "outside any module", sizeof(where));
		GENERIC_LOG(LOG_HLE, level, "Unknown syscall (%s) at %08x (%s): was unable to determine more information", phase, pc, where);
	}
}

static const HLEFunction *find_syscall(u32 op, u32 pc, bool compiling)
{
	const int module = SYSCALL_MODULE(op);
	const int func   = SYSCALL_FUNC(op);

	/* This is what a still-unresolved import looks like once written as a syscall opcode -
	 * the original module name/NID aren't recoverable from the opcode itself, but the calling
	 * address is a stub we may still be tracking. */
	if (func == BAD_FUNC)
	{
		log_bad_syscall(pc, compiling);
		return NULL;
	}
	if (module >= module_count)
	{
		ERROR_LOG(LOG_HLE, "Syscall had bad module number %d - probably executing garbage", module);
		return NULL;
	}
	if (func >= modules[module].count)
	{
		ERROR_LOG(LOG_HLE, "Syscall had bad function number %d in module %d - probably executing garbage", func, module);
		return NULL;
	}
	return &modules[module].funcs[func];
}

const HLEFunction *GetSyscallFunctionData(u32 op, u32 pc)
{
	return find_syscall(op, pc, true);
}

hle_call_t GetQuickSyscallFunc(const HLEFunction *info, u32 op)
{
	if (!info || !info->func)
		return NULL;

	/* It takes no argument, and doesn't mind one. */
	if (op == idle_op)
		return (hle_call_t)info->func;
	return info->flags ? call_with_flags : call_without_flags;
}

void CallSyscallWithPC(u32 op, u32 pc)
{
	const HLEFunction *info = find_syscall(op, pc, false);

	if (info && info->func)
	{
		if (op == idle_op)
			info->func();
		else if (info->flags)
			call_with_flags(info);
		else
			call_without_flags(info);
		return;
	}
	if (info)
		ERROR_LOG(LOG_HLE, "Unimplemented HLE function %s", info->name);
	RETURN(SCE_KERNEL_ERROR_LIBRARY_NOT_YET_LINKED);
}

void CallSyscall(u32 op)
{
	CallSyscallWithPC(op, 0);
}

void CallSyscallUnresolvedAtPC(u32 pc)
{
	log_bad_syscall(pc, false);
	/* The call has to leave an error in v0, otherwise the caller sees a stale value and thinks the
	 * unresolved import succeeded. */
	RETURN(SCE_KERNEL_ERROR_LIBRARY_NOT_YET_LINKED);
}

void hle_push_call(const char *module, const char *func)
{
	const HLEFunction *f = find_func_by_name(module, func);

	if (f && call_depth < (int)ARRAY_SIZE(call_stack))
		call_stack[call_depth++] = f;
}

int hle_begin_call(const char *module, const char *func)
{
	const int depth = call_depth;

	hle_push_call(module, func);
	return depth;
}

void hle_end_call(int depth)
{
	if (depth == 0)
		call_depth = 0;
}

void hleLeave(void)
{
	if (call_depth > 0)
		call_depth--;
}

const HLEFunction *HLEGetFunctionBeingCalled(void)
{
	return call_depth ? call_stack[call_depth - 1] : NULL;
}

static void log_call(int type, int level, const char *file, int line, u32 res, const char *fmt, va_list args)
{
	const HLEFunction *func = HLEGetFunctionBeingCalled();
	char call_args[1024];
	char reason[2048];
	char result[64];
	const char *name = NULL;

	if (!func)
	{
		ERROR_LOG(LOG_HLE, "HLE function stack mismatch (%s:%d)!", file, line);
		return;
	}

	/* The registers have the arguments of the outer call. */
	if (call_depth == 1)
		HLEFormatLogArgs(currentMIPS, call_args, sizeof(call_args), func->argmask);
	else
		strlcpy(call_args, "...N/A...", sizeof(call_args));

	reason[0] = '\0';
	if (fmt)
	{
		reason[0] = ':';
		reason[1] = ' ';
		vsnprintf(reason + 2, sizeof(reason) - 2, fmt, args);
	}

	/* Of a known error the name */
	if ((int)res < 0 && (func->retmask == 'x' || func->retmask == 'i'))
		name = KernelErrorToString(res);
	switch (func->retmask)
	{
	case 'v':
	case '?':
		/* None, or it isn't known what it is. */
		result[0] = '\0';
		break;
	case 'i':
	case 'I':
		if (name)
			snprintf(result, sizeof(result), "%s=", name);
		else
			snprintf(result, sizeof(result), "%d=", (int)res);
		break;
	default:
		/* TODO: For now, floats are just shown as bits. */
		if (name)
			snprintf(result, sizeof(result), "SCE_KERNEL_ERROR_%s=", name);
		else
			snprintf(result, sizeof(result), "%08x=", res);
		break;
	}

	GenericLog(type, level, file, line, "%s%s%s(%s)%s", (func->flags & HLE_KERNEL_SYSCALL) ? "K " : "",
		result, func->name, call_args, reason);
}

u32 hle_log(int type, int level, const char *file, int line, u32 res, const char *fmt, ...)
{
	if ((level & HLE_LOG_IF_ERROR) && (int)res >= 0)
		level = DEBUG_LEVEL;
	level &= ~HLE_LOG_IF_ERROR;

	if (GENERIC_LOG_ENABLED(type, level))
	{
		va_list args;

		va_start(args, fmt);
		log_call(type, level, file, line, res, fmt, args);
		va_end(args);
	}
	hleLeave();
	return res;
}
