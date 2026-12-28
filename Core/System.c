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


#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#include <compat/strl.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <rthreads/rthreads.h>
#include <string/stdstring.h>

#include "Common/Data/Text/Translate.h"
#include "Common/ExceptionHandler.h"
#include "Common/File/HostFile.h"
#include "Common/LogC.h"
#include "Common/System/OSD.h"
#include "Common/Thread/ThreadUtil.h"
#include "Core/CompatFlags.h"
#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/FileSystems/DirectoryFileSystem.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/FileSystems/VirtualDiscFileSystem.h"
#include "Core/HDRemaster.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/Plugins.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/HLE/sceKernel.h"
#include "Core/HW/Display.h"
#include "Core/Loaders.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemFault.h"
#include "Core/MemMapC.h"
#include "Core/PSPLoaders.h"
#include "Core/System.h"
#include "Core/Util/PathC.h"
#include "Core/Util/UpdaterC.h"
#include "GPU/GPUC.h"

CoreParameter g_CoreParameter;

/* The thread that loads moves it along. */
static retro_atomic_int_t boot_state = RETRO_ATOMIC_INT_INITIALIZER(BOOT_OFF);
static sthread_t *loader_thread;
static file_loader_t *loaded_file;
static char boot_error[512];

static void set_boot_state(BootState state)
{
	retro_atomic_store_release_int(&boot_state, state);
}

BootState psp_boot_state(void)
{
	return (BootState)retro_atomic_load_acquire_int(&boot_state);
}

const char *psp_boot_error(void)
{
	return boot_error;
}

const char *psp_boot_path(void)
{
	return g_CoreParameter.fileToStart;
}

static bool fail(const char *reason)
{
	strlcpy(boot_error, reason, sizeof(boot_error));
	return false;
}

/* "" if it isn't known. */
static void ge_dump_disc_id(file_loader_t *loader, char id[10])
{
	/* As GPU/Debugger/RecordFormat.h has it. Older files don't have the ID. */
	struct
	{
		char magic[8];
		u32 version;
		char game_id[9];
		u8 pad[3];
	} header;
	const char *name = strrchr(g_CoreParameter.fileToStart, '/');

	id[0] = id[9] = '\0';
	if (file_loader_read(loader, 0, &header, sizeof(header)) == sizeof(header) && !memcmp(header.magic, "PPSSPPGE", 8)
			&& header.version >= 4 && header.version <= 6 && header.game_id[0])
	{
		memcpy(id, header.game_id, 9);
		return;
	}
	/* The name of the file may begin with it. */
	name = name ? name + 1 : g_CoreParameter.fileToStart;
	if (strlen(name) > 10 && (name[0] == 'U' || name[0] == 'N') && name[9] == '_')
		memcpy(id, name, 9);
}

static const char *why_not(content_type_t type)
{
	switch (type)
	{
	case CONTENT_ARCHIVE_RAR:
		return "RAR file detected (Require UnRAR)";
	case CONTENT_ARCHIVE_ZIP:
		return "ZIP file detected (Require UnRAR)";
	case CONTENT_ARCHIVE_7Z:
		return "7z file detected (Require 7-Zip)";
	case CONTENT_PSP_PKG:
		return "PKG game updates need to be installed, not booted.";
	case CONTENT_PSX_ISO:
		return "PSX game image detected.";
	case CONTENT_PS2_ISO:
		return "PS2 game image detected.";
	case CONTENT_PS3_ISO:
		return "PS3 game image detected.";
	case CONTENT_NORMAL_DIRECTORY:
		return "Just a directory.";
	case CONTENT_SAVESTATE:
		return "This is a saved state, not a game.";
	case CONTENT_PSP_SAVEDATA_DIRECTORY:
		return "This is save data, not a game.";
	case CONTENT_PSP_PS1_PBP:
		return "PS1 EBOOTs are not supported by PPSSPP.";
	case CONTENT_PSP_UMD_VIDEO_ISO:
		return "PPSSPP doesn't support UMD Video.";
	case CONTENT_ERROR:
		return "Error identifying file.";
	default:
		return "Not a PSP game";
	}
}

static void warn_of_settings(void)
{
	const CompatFlags *compat = psp_compat_flags();

	if (compat->RequireBufferedRendering && g_Config.bSkipBufferEffects && !g_Config.bSoftwareRendering)
		osd_message(translate_graphics("BufferedRenderingRequired", "Warning: This game requires Rendering Mode to be set to Buffered."), "");
	if (compat->RequireBlockTransfer && g_Config.iSkipGPUReadbackMode != READBACK_ALL && !compat->ForceEnableGPUReadback)
		osd_message(translate_graphics("BlockTransferRequired", "Warning: This game requires Skip GPU Readbacks be set to No."), "");
	if (compat->RequireDefaultCPUClock && g_Config.iLockedCPUSpeed != 0)
		osd_message(translate_graphics("DefaultCPUClockRequired", "Warning: This game requires the CPU clock to be set to default."), "");
}

static void mount_file_systems(void)
{
	/* load_file() has host0:. */
	u32 flags = FS_FLAG_SIMULATE_FAT32 | FS_FLAG_CARD;
	host_file_info_t info;
	file_system_t *memstick;
	char path[2048];

	/* Initially tried to do this with dual mounts, but failed due to save state compatibility issues. */
	if (psp_directory("", path, sizeof(path)) && string_is_equal(path, g_Config.memStickDirectory))
	{
		INFO_LOG(LOG_sceIo, "Enabling /PSP compatibility mode");
		flags |= FS_FLAG_STRIP_PSP;
	}
	memstick = directory_file_system(g_Config.memStickDirectory, flags);
	pspfs_mount("ms0:", memstick);
	pspfs_mount("fatms0:", memstick);
	pspfs_mount("fatms:", memstick);
	pspfs_mount("pfat0:", memstick);

	psp_directory(NAND_DIRECTORY "/flash0", path, sizeof(path));
	pspfs_mount("flash0:", directory_file_system(path, FS_FLAG_FLASH));
	psp_directory(NAND_DIRECTORY "/flash1", path, sizeof(path));
	pspfs_mount("flash1:", directory_file_system(path, FS_FLAG_FLASH));

	if (g_RemasterMode)
	{
		memstick_directory("EXDATA", path, sizeof(path));
		strlcat(path, "/", sizeof(path));
		strlcat(path, game_id(), sizeof(path));
		if (host_file_info(path, &info))
			pspfs_mount("exdata0:", directory_file_system(path, FS_FLAG_SIMULATE_FAT32 | FS_FLAG_CARD));
		INFO_LOG(LOG_sceIo, "%s exdata/%s/ under memstick for exdata0:/", host_file_info(path, &info) ? "Mounted" : "Did not find", game_id());
	}
}

static void warn_of_extracted_disc(void)
{
	host_file_info_t info;
	char path[2048 + sizeof(VIRTUAL_DISC_INDEX)];

	/* If there is an index, the user likely knows what they're doing.
	 * TODO: Better would be to check that it was loaded successfully. */
	snprintf(path, sizeof(path), "%s/%s", g_CoreParameter.fileToStart, VIRTUAL_DISC_INDEX);
	if (host_file_info(path, &info))
		INFO_LOG(LOG_Loader, "Extracted ISO loaded without warning - %s is present.", VIRTUAL_DISC_INDEX);
	else
		osd_message(translate_screen("ExtractedIsoWarning", "Extracted ISOs often don't work.\nPlay the ISO file directly."), g_CoreParameter.fileToStart);
}

/* What it says of itself: game_sfo, and how much memory it gets. */
static bool read_about(const content_t *content)
{
	char error[256];
	char id[10];
	bool homebrew;

	switch (content->type)
	{
	case CONTENT_PSP_ISO:
	case CONTENT_PSP_ISO_NP:
	case CONTENT_PSP_DISC_DIRECTORY:
		if (!mount_disc(content->loader, content->device, error, sizeof(error)))
		{
			snprintf(boot_error, sizeof(boot_error), "Failed to mount ISO file: %s", error);
			return false;
		}
		if (load_disc_sfo())
			set_memory_size();
		if (content->type == CONTENT_PSP_DISC_DIRECTORY)
			warn_of_extracted_disc();
		return true;
	case CONTENT_PSP_PBP:
	case CONTENT_PSP_PBP_DIRECTORY:
		if (load_pbp_sfo(content->loader, &homebrew))
			set_memory_size();
		/* Homebrew written for a PSP-2000+ under custom firmware (e.g. 3.71 M33) can use the top
		 * 32MB of RAM (0x0A000000-0x0C000000) directly, without MEMSIZE=1 in its PARAM.SFO. There
		 * the user partition stays at its normal size, so the heap and thread stacks stay below
		 * 0x0A000000 and the top of RAM is left to the program. NJEMU's slim builds (MVSPSP, CPS2PSP)
		 * work this way (#8925). Map the memory, but don't grow the partition into it: MEMSIZE=1
		 * would, and the program would then overwrite its own heap and stacks.
		 * Homebrew is identified by the MG ("memory stick game") category, or no PARAM.SFO at all. */
		if (homebrew && g_PSPModel != PSP_MODEL_FAT && g_MemorySize == RAM_NORMAL_SIZE)
		{
			INFO_LOG(LOG_Loader, "Homebrew PBP: mapping the PSP-2000 extra RAM, outside the user partition");
			g_MemorySize        = RAM_DOUBLE_SIZE;
			g_UserPartitionSize = RAM_NORMAL_SIZE;
		}
		return true;
	case CONTENT_PSP_ELF:
		if (g_PSPModel != PSP_MODEL_FAT)
		{
			INFO_LOG(LOG_Loader, "ELF, using full PSP-2000 memory access");
			g_MemorySize = RAM_DOUBLE_SIZE;
		}
		return true;
	case CONTENT_GE_DUMP:
		/* Otherwise it'll generate a fake disc ID. */
		ge_dump_disc_id(content->loader, id);
		if (id[0])
			sfo_set_text(&game_sfo, "DISC_ID", id, strlen(id), 16);
		return true;
	default:
		ERROR_LOG(LOG_Loader, "File not recognized: %s. %s", content->loader ? content->loader->path : "", boot_error);
		if (!boot_error[0])
			fail(content->type == CONTENT_PSP_UMD_VIDEO_ISO ? translate_error(why_not(content->type)) : translate_system(why_not(content->type)));
		return false;
	}
}

/* Has what is in content afterwards. */
static bool cpu_start(const content_t *content)
{
	loaded_file = content->loader;

	/* Seems to be the safest place currently.. */
	g_MemorySize              = RAM_NORMAL_SIZE;
	g_UserPartitionSize       = 0;
	g_RemasterMode            = false;
	g_DoubleTextureCoordinates = false;
	g_PSPModel                = g_Config.iPSPModel;

	if (!read_about(content))
		return false;
	if (sfo_text(&game_sfo, "TITLE")[0])
		INFO_LOG(LOG_Loader, "%s: %s", sfo_text(&game_sfo, "DISC_ID"), sfo_text(&game_sfo, "TITLE"));

	mips_functions_reset();
	Replacement_Init();

	/* Homebrew get fake disc IDs assigned to game_sfo, so they shouldn't clash with real games. */
	compat_flags_load(game_id());
	warn_of_settings();

	/* This must be before mem_map_init because plugins can override the memory size. */
	if (content->type != CONTENT_GE_DUMP)
		plugins_init();
	if (!mem_map_init(psp_compat_flags()->NullPageValid))
		return fail("Memory init failed");

	mips_reset(g_CoreParameter.cpuCore);
	coretiming_init();
	DisplayHWInit();

	/* Before the file systems. This includes the module tables and the event needed by save states, but does not
	 * inspect any path. */
	HLEInit();

	/* Most game discs carry a firmware updater, so this is where a NAND with nothing (or only the
	 * fonts) in it gets filled in. Has to happen before the mount below: the install erases and
	 * rewrites the very directory flash0:/flash1: point at. */
	updater_auto_install();
	mount_file_systems();

	/* These need the mounted file systems and the firmware installed above. Keep them after the mount, before any
	 * kernel or game module can be loaded. */
	HLECheckModuleAvailability();

	switch (content->type)
	{
	case CONTENT_PSP_PBP_DIRECTORY:
	case CONTENT_PSP_PBP:
	case CONTENT_PSP_ELF:
		INFO_LOG(LOG_Loader, "File is an ELF or loose PBP %s", content->loader->path);
		if (!load_file(content->loader->path, boot_error, sizeof(boot_error)))
		{
			ERROR_LOG(LOG_Loader, "Failed to load ELF or loose PBP: %s", boot_error);
			return false;
		}
		break;
	case CONTENT_GE_DUMP:
		load_ge_dump(content->loader);
		break;
	default:
		pspfs_set_starting_directory("disc0:/PSP_GAME/USRDIR");
		if (!load_disc(boot_error, sizeof(boot_error)))
			return false;
		break;
	}

	if (g_Config.bSoftwareRendering || psp_compat_flags()->ForceSoftwareRenderer)
		g_CoreParameter.gpuCore = GPUCORE_SOFTWARE;

	exception_handler_install(HandleFault);
	return true;
}

static void cpu_stop(void)
{
	exception_handler_uninstall();
	gpu_replay_unload();
	Replacement_Shutdown();

	coretiming_shutdown();
	__KernelShutdown();
	HLEShutdown();
	pspfs_shutdown();

	mips_shutdown();
	mem_map_shutdown();
	plugins_shutdown();

	file_loader_close(loaded_file);
	loaded_file = NULL;
}

static void loader_main(void *userdata)
{
	content_t content;

	(void)userdata;
	SetCurrentThreadName("ExecLoader");
	NOTICE_LOG(LOG_Boot, "PPSSPP %s", PPSSPP_GIT_VERSION);

	content_open(&content, g_CoreParameter.fileToStart);
	fail(content.error);
	if (g_Config.bCacheFullIsoInRam)
	{
		if (content.type == CONTENT_PSP_ISO || content.type == CONTENT_PSP_ISO_NP)
		{
			content.loader = ram_file_loader_open(content.loader);
			if (content.device)
				content.device->loader = content.loader;
		}
		else
			INFO_LOG(LOG_Loader, "RAM caching is on, but file is not an ISO, so ignoring");
	}

	if (cpu_start(&content))
	{
		/* finish_boot() makes the GPU, on the thread that goes on to draw with it. */
		set_boot_state(BOOT_COMPLETE);
		return;
	}
	cpu_stop();
	if (!boot_error[0])
		fail("Failed initializing CPU/Memory");
	set_boot_state(BOOT_FAILED);
}

bool psp_boot_start(void)
{
	if (psp_boot_state() != BOOT_OFF)
	{
		ERROR_LOG(LOG_Loader, "Can't start loader thread - already on.");
		return fail("There is a game already.");
	}

	IncrementDebugCounter(DEBUG_COUNTER_GAME_BOOT);
	boot_error[0] = '\0';
	set_boot_state(BOOT_BOOTING);
	INFO_LOG(LOG_Loader, "Starting loader thread...");
	loader_thread = sthread_create(loader_main, NULL);
	if (!loader_thread)
	{
		set_boot_state(BOOT_OFF);
		return fail("Unable to start a thread.");
	}
	return true;
}

static void join_loader(void)
{
	if (loader_thread)
		sthread_join(loader_thread);
	loader_thread = NULL;
}

BootState psp_boot_wait(void)
{
	if (psp_boot_state() == BOOT_OFF)
		return BOOT_OFF;
	/* Every way out of the thread sets one of the other two. */
	join_loader();
	if (psp_boot_state() == BOOT_COMPLETE && !gpu_start(g_CoreParameter.gpuCore))
	{
		cpu_stop();
		fail("Unable to initialize rendering engine.");
		set_boot_state(BOOT_FAILED);
	}
	if (psp_boot_state() != BOOT_FAILED)
		return BOOT_COMPLETE;
	set_boot_state(BOOT_OFF);
	return BOOT_FAILED;
}

BootState psp_boot_update(void)
{
	const BootState state = psp_boot_state();

	/* The state is the last thing the thread sets, so there is nothing to wait for. */
	return state == BOOT_BOOTING || state == BOOT_OFF ? state : psp_boot_wait();
}

void psp_shutdown(void)
{
	bool has_cpu;

	/* It uses memory and the file systems. */
	join_loader();
	if (psp_boot_state() == BOOT_OFF)
	{
		ERROR_LOG(LOG_Loader, "Unexpected shutdown");
		return;
	}
	/* When it failed they are gone already. */
	has_cpu = psp_boot_state() != BOOT_FAILED;

	Core_Stop();
	if (has_cpu)
		cpu_stop();
	gpu_stop();
	sfo_clear(&game_sfo);
	currentMIPS = NULL;
	set_boot_state(BOOT_OFF);
	IncrementDebugCounter(DEBUG_COUNTER_GAME_SHUTDOWN);
}

void psp_run_frame(void)
{
	/* The number doesn't matter so much: the end of the frame comes first, most of the time hopefully.
	 * TODO: Check for frame timeout? */
	Core_RunLoopUntil(coretiming_ticks() + US_TO_CYCLES(1000000 / 10));
}
