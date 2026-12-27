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

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <encodings/crc32.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "Common/Data/Encoding/Inflate.h"
#include "Common/Data/Text/Translate.h"
#include "Common/File/HostFile.h"
#include "Common/System/OSD.h"
#include "Core/ConfigC.h"
#include "Core/CoreC.h"
#include "Core/CoreTimingC.h"
#include "Core/ELF/ElfReader.h"
#include "Core/ELF/PrxDecrypter.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/HLETables.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/Plugins.h"
#include "Core/HLE/UidList.h"
#include "Core/HLE/sceAtrac.h"
#include "Core/HLE/sceIo.h"
#include "Core/HLE/sceKernel.h"
#include "Core/HLE/sceKernelMemory.h"
#include "Core/HLE/sceKernelModule.h"
#include "Core/HLE/sceKernelThread.h"
#include "Core/HLE/sceMpeg.h"
#include "Core/HLE/scePsmf.h"
#include "Core/HLE/scePspNpDrm_user.h"
#include "Core/Util/KL4E.h"
#include "GPU/GPUC.h"

/* What a module's exports without a library are */
#define NID_MODULE_START                          0xD632ACDB
#define NID_MODULE_STOP                           0xCEE8593C
#define NID_MODULE_REBOOT_BEFORE                  0x2F064FA6
#define NID_MODULE_REBOOT_PHASE                   0xADF12745
#define NID_MODULE_BOOTSTART                      0xD3744BE0
#define NID_MODULE_INFO                           0xF01D73A7
#define NID_MODULE_START_THREAD_PARAMETER         0x0F7C276C
#define NID_MODULE_STOP_THREAD_PARAMETER          0xCF0CC697
#define NID_MODULE_REBOOT_BEFORE_THREAD_PARAMETER 0xF4F4299D
#define NID_MODULE_SDK_VERSION                    0x11B97506

#define SCE_MAGIC 0x4543537e
#define PSP_MAGIC 0x5053507e
#define ELF_MAGIC 0x464c457f
#define SFO_MAGIC 0x46535000

/* Of a module, and of the thread it starts in */
#define MODULE_NO_ENTRY 0xFFFFFFFF

enum {
	MODULE_STATUS_STARTING  = 4,
	MODULE_STATUS_STARTED   = 5,
	MODULE_STATUS_STOPPING  = 6,
	MODULE_STATUS_STOPPED   = 7,
	MODULE_STATUS_UNLOADING = 8
};

/* 0 for what isn't said. */
typedef struct
{
	u32 priority;
	u32 stacksize;
	u32 attr;
} thread_parameter_t;

/* As the kernel has it, and states do. */
typedef struct
{
	u32 next;
	u16 attribute;
	u8 version[2];
	char name[28];
	u32 status;
	u32 unk1;
	u32 modid;  /* 0x2C */
	u32 usermod_thid;
	u32 memid;
	u32 mpidtext;
	u32 mpiddata;
	u32 ent_top;
	u32 ent_size;
	u32 stub_top;
	u32 stub_size;
	u32 module_start_func;
	u32 module_stop_func;
	u32 module_bootstart_func;
	u32 module_reboot_before_func;
	u32 module_reboot_phase_func;
	u32 entry_addr;
	u32 gp_value;
	u32 text_addr;
	u32 text_size;
	u32 data_size;
	u32 bss_size;
	u32 nsegment;
	u32 segmentaddr[4];
	u32 segmentsize[4];
	thread_parameter_t start_thread;
	thread_parameter_t stop_thread;
	thread_parameter_t reboot_before_thread;
} NativeModule;

/* These are in states as they are, and all start with the name of the library. */
#define LIBRARY_NAME_SIZE (KERNELOBJECT_MAX_NAME_LENGTH + 1)

typedef struct
{
	char library[LIBRARY_NAME_SIZE];
	u32 address;  /* the function's, or where the call to it is */
	u32 nid;
} func_symbol_t;

typedef struct
{
	char library[LIBRARY_NAME_SIZE];
	u32 nid;
	u32 address;
} var_export_t;

typedef struct
{
	char library[LIBRARY_NAME_SIZE];
	u32 nid;
	u32 address;  /* of the instruction or word it goes into */
	u8 type;      /* R_MIPS_* */
} var_import_t;

typedef struct
{
	SceUID threadID;
	u32 statusPtr;
} waiting_thread_t;

typedef struct
{
	void *items;
	int count;
	int capacity;
} list_t;

#define LIST(type, list) ((type *)(list).items)

typedef struct module
{
	KernelObject o;
	struct module *next;      /* of the loaded ones, by SceUID */
	bool is_loaded;
	/* Our implementation is used, none of its code runs. */
	bool is_fake;
	NativeModule nm;

	list_t waiting;           /* waiting_thread_t */
	/* For a plugin, the thread that waits for it. That one's module has all it waits for. */
	SceUID plugin_waiting_thread;
	uid_list_t starting_plugins;

	list_t exported_funcs;    /* func_symbol_t */
	list_t imported_funcs;    /* func_symbol_t */
	list_t exported_vars;     /* var_export_t */
	list_t imported_vars;     /* var_import_t */
	/* A bit for each library in the lists: library_bit(). One that isn't there needs no search. */
	u64 libraries;

	/* The code, to throw out what we know of it when it's unloaded. */
	u32 text_start;
	u32 text_end;
	/* Where the imports are, to link them again after a state is loaded. */
	u32 libstub;
	u32 libstubend;

	u32 memory;
	u32 memory_size;
	u32 crc;
	u32 native;               /* where the guest has nm */
} module_t;

/* Why a module wasn't loaded */
typedef struct
{
	u32 code;
	u32 magic;       /* the file starts with it */
	char text[256];
} load_error_t;

/* by QueryModuleInfo */
typedef struct
{
	u32 size;
	u32 nsegment;
	u32 segmentaddr[4];
	u32 segmentsize[4];
	u32 entry_addr;
	u32 gp_value;
	u32 text_addr;
	u32 text_size;
	u32 data_size;
	u32 bss_size;
	/* Only if the size is all of it */
	u16 attribute;
	u8 version[2];
	char name[28];
} module_info_t;
#define MODULE_INFO_MIN_SIZE 64

typedef struct
{
	u32 name;
	u16 version;
	u16 flags;
	u8 size;          /* of this, in words */
	u8 numVars;
	u16 numFuncs;
	u32 nidData;      /* the ID of each function */
	u32 firstSymAddr; /* two instructions for each function, that we write */
	/* Optional, this is where var relocations are.
	 * They use the format: u32 addr, u32 nid, ...
	 * WARNING: May have garbage if size < 6. */
	u32 varData;
	/* Not sure what this is yet, assume garbage for now.
	 * TODO: Tales of the World: Radiant Mythology 2 has something here? */
	u32 extra;
} lib_stub_t;

typedef struct
{
	u32 name;
	u16 version;
	u16 flags;
	u8 size;          /* of this, in words */
	u8 vcount;
	u16 fcount;
	u32 resident;     /* the ID of each function and variable, and then the address of each */
	/* If it's more than 4 words */
	u16 vcountNew;
	u8 unknown1;
	u8 unknown2;
} lib_ent_t;
#define LIB_ENT_MIN_SIZE 16

typedef struct
{
	u32 size;
	s32 mpidtext;
	s32 mpiddata;
	u32 flags;
	char position;
	char access;
	char creserved[2];
} SceKernelLMOption;

typedef struct
{
	u32 size;
	s32 mpidstack;
	u32 stacksize;
	s32 priority;
	u32 attribute;
} SceKernelSMOption;

typedef struct
{
	const char *path;
	const char *name;
} lie_module_t;

/* This is a workaround for misbehaving homebrew (like TBL's Suicide Barbie (Final)) and games (like Drive 76).
 * In the case of Driver 76, it uses sceKernelGetModuleIdList and sceKernelQueryModuleInfo to check if adhoc modules are loaded */
static const lie_module_t lie_about_success[] = {
	{ "flash0:/kd/audiocodec.prx", "sceAudiocodec_Driver" },
	{ "flash0:/kd/audiocodec_260.prx", "sceAudiocodec_Driver" },
	{ "flash0:/kd/libatrac3plus.prx", "sceATRAC3plus_Library" },
	{ "disc0:/PSP_GAME/SYSDIR/UPDATE/EBOOT.BIN", "" },
	{ "flash0:/kd/ifhandle.prx", "sceNet_Service" },
	{ "flash0:/kd/pspnet.prx", "sceNet_Library" },
	{ "flash0:/kd/pspnet_inet.prx", "sceNetInet_Library" },
	{ "flash0:/kd/pspnet_apctl.prx", "sceNetApctl_Library" },
	{ "flash0:/kd/pspnet_resolver.prx", "sceNetResolver_Library" },
	{ "flash0:/kd/pspnet_adhoc.prx", "sceNetAdhoc_Library" },
	{ "flash0:/kd/pspnet_adhocctl.prx", "sceNetAdhocctl_Library" },
	{ "flash0:/kd/pspnet_adhoc_matching.prx", "sceNetAdhocMatching_Library" },
	{ "flash0:/kd/pspnet_adhoc_download.prx", "sceNetAdhocDownload_Library" },
	{ "flash0:/kd/pspnet_adhoc_discover.prx", "sceNetAdhocDiscover_Library" }
};

/* STATE BEGIN
 * Nothing uses it anymore, but states number the ones after it. */
static int actionAfterModule;

static module_t *loaded;
/* Set once we've seen a PSP_MODULE_VSH_MODE module load (i.e. we're booting the VSH rather
 * than a game), and reset on the next kernel_load_exec(). See should_hle_module() below. */
static bool running_vsh;
/* Custom-firmware "SystemControl" (SystemCtrlForKernel) start-module handler, registered by
 * Chinese-patch loaders (see sctrlHENSetStartModuleHandler below). */
static u32 start_module_handler;
/* STATE END */

static bool list_reserve(list_t *list, int more, size_t size)
{
	int needed = list->count + more;

	if (needed > list->capacity)
	{
		void *items;
		int capacity = MAX(needed, list->capacity * 2);

		if (!(items = realloc(list->items, capacity * size)))
			return false;
		list->items    = items;
		list->capacity = capacity;
	}
	return true;
}

static void list_free(list_t *list)
{
	free(list->items);
	memset(list, 0, sizeof(*list));
}

/* One more, to be filled in. NULL if there is no memory. */
#define LIST_ADD(type, list) (list_reserve((list), 1, sizeof(type)) ? LIST(type, *(list)) + (list)->count++ : NULL)

static u64 library_bit(const char *library)
{
	u32 hash = 0;

	while (*library)
		hash = hash * 31 + (u8)*library++;
	return (u64)1 << ((hash * 0x9E3779B1u) >> 26);
}

static module_t *get_module(SceUID uid, u32 *error)
{
	return (module_t *)kernel_object_get(uid, &kernel_module_type, error);
}

static module_t *find_module(SceUID uid)
{
	u32 error;

	return get_module(uid, &error);
}

static void add_loaded(module_t *m)
{
	module_t **at = &loaded;

	if (m->is_loaded)
		return;
	while (*at && (*at)->o.uid < m->o.uid)
		at = &(*at)->next;
	m->next      = *at;
	m->is_loaded = true;
	*at          = m;
}

static void remove_loaded(module_t *m)
{
	module_t **at = &loaded;

	if (!m->is_loaded)
		return;
	while (*at != m)
		at = &(*at)->next;
	*at          = m->next;
	m->next      = NULL;
	m->is_loaded = false;
}

static module_t *new_module(void)
{
	module_t *m = (module_t *)calloc(1, sizeof(*m));

	if (!m || !kernel_object_add(&m->o, &kernel_module_type))
	{
		free(m);
		return NULL;
	}
	add_loaded(m);
	return m;
}

static u32 module_data_addr(const module_t *m)
{
	return m->nm.text_addr + m->nm.text_size;
}

static u32 module_bss_addr(const module_t *m)
{
	return m->nm.text_addr + m->nm.text_size + m->nm.data_size;
}

/* Puts nm where the guest can see it. */
static void module_make_native(module_t *m)
{
	u32 size = sizeof(m->nm);
	char tag[32];

	snprintf(tag, sizeof(tag), "SceModule-%d", (int)m->nm.modid);
	m->native = block_alloc(&kernelMemory, &size, true, tag);
	if (IsValidAddress(m->native))
		MemcpyToGuestUnchecked(m->native, &m->nm, sizeof(m->nm));
}

static KernelObject *module_create(void)
{
	return (KernelObject *)calloc(1, sizeof(module_t));
}

static void module_destroy(KernelObject *o)
{
	module_t *m = (module_t *)o;

	remove_loaded(m);
	if (m->memory)
	{
		/* If it's either below user memory, or using a high kernel bit, it's in kernel. */
		if (m->memory < PSP_GetUserMemoryBase() || m->memory > PSP_GetUserMemoryEnd())
			block_free(&kernelMemory, m->memory);
		else
			block_free(&userMemory, m->memory);
	}
	/* Only alloc at kernel memory. */
	if (m->native)
		block_free(&kernelMemory, m->native);

	uid_list_free(&m->starting_plugins);
	list_free(&m->waiting);
	list_free(&m->exported_funcs);
	list_free(&m->imported_funcs);
	list_free(&m->exported_vars);
	list_free(&m->imported_vars);
	free(m);
}

static void do_list(PointerWrap *p, list_t *list, size_t size)
{
	int count = state_count(p, list->count, size);

	if (state_loading(p))
	{
		list->count = 0;
		if (!list_reserve(list, count, size))
		{
			state_fail(p);
			return;
		}
		list->count = count;
	}
	if (count)
		state_do(p, list->items, count * size);
}

static void do_symbols(PointerWrap *p, module_t *m, list_t *list, size_t size)
{
	int i;

	do_list(p, list, size);
	if (!state_loading(p))
		return;
	for (i = 0; i < list->count; i++)
	{
		char *library = (char *)list->items + i * size;

		library[LIBRARY_NAME_SIZE - 1] = '\0';
		m->libraries |= library_bit(library);
	}
}

static void module_do_state(PointerWrap *p, KernelObject *o)
{
	module_t *m = (module_t *)o;
	int ver     = state_section(p, "Module", 1, 6);

	if (!ver)
		return;

	if (ver >= 5)
		STATE_DO(p, m->nm);
	else
	{
		/* Without modid */
		state_do(p, &m->nm, 0x2C);
		m->nm.modid = m->o.uid;
		state_do(p, (u8 *)&m->nm + 0x30, 0xC0 - 0x2C);
	}

	if (ver >= 6)
		STATE_DO(p, m->crc);

	STATE_DO(p, m->memory);
	STATE_DO(p, m->memory_size);
	STATE_DO(p, m->is_fake);

	if (ver < 2)
	{
		bool is_started = false;

		STATE_DO(p, is_started);
		m->nm.status = is_started ? MODULE_STATUS_STARTED : MODULE_STATUS_STOPPED;
	}
	if (ver >= 3)
	{
		STATE_DO(p, m->text_start);
		STATE_DO(p, m->text_end);
	}
	if (ver >= 4)
	{
		STATE_DO(p, m->libstub);
		STATE_DO(p, m->libstubend);
	}
	if (ver >= 5)
		STATE_DO(p, m->native);

	do_list(p, &m->waiting, sizeof(waiting_thread_t));
	do_symbols(p, m, &m->exported_funcs, sizeof(func_symbol_t));
	/* Linked again by __KernelModuleDoState(), in case our syscall IDs changed. */
	do_symbols(p, m, &m->imported_funcs, sizeof(func_symbol_t));
	do_symbols(p, m, &m->exported_vars, sizeof(var_export_t));
	do_symbols(p, m, &m->imported_vars, sizeof(var_import_t));

	plugins_do_state(p);

	state_section_end(p, "Module");
}

const kernel_type_t kernel_module_type = {
	PPSSPP_KERNEL_TMID_Module, "Module", SCE_KERNEL_ERROR_UNKNOWN_MODULE,
	module_create, module_destroy, module_do_state
};

/* Variables: the address goes into the code or data that uses it. */

/* Sometimes there are multiple LO16's or HI16's per pair, even though the ABI says nothing of this.
 * For multiple LO16's, we need the original (unrelocated) instruction data of the HI16.
 * For multiple HI16's, we just need to set each one. */
typedef struct
{
	u32 address;
	u32 data;
} hi16_t;

/* We have to post-process the HI16 part, since it might be +1 or not depending on the LO16 value.
 * For that purpose, we use this state to track HI16s to adjust. */
static struct
{
	list_t relocs;  /* hi16_t */
	u32 export_address;
	bool processed;
} hi16;

static void hi16_reset(void)
{
	hi16.relocs.count   = 0;
	hi16.export_address = 0;
	hi16.processed      = true;
}

static void write_var_symbol(u32 export_address, u32 address, u8 type, bool reverse)
{
	u32 data;

	if (!IsValid4AlignedAddress(address))
	{
		ERROR_LOG(LOG_Loader, "Bad address for a var relocation - %08x => %08x", export_address, address);
		return;
	}
	data = mips_instruction_at(address, true);

	switch (type)
	{
	case R_MIPS_NONE:
		WARN_LOG(LOG_Loader, "Var relocation type NONE - %08x => %08x", export_address, address);
		break;

	case R_MIPS_32:
		if (reverse)
			data -= export_address;
		else
			data += export_address;
		break;

	case R_MIPS_HI16:
	{
		hi16_t *reloc;

		if (hi16.export_address != export_address)
		{
			if (!hi16.processed && hi16.relocs.count)
				WARN_LOG(LOG_Loader, "Unsafe unpaired HI16 variable relocation @ %08x / %08x",
					LIST(hi16_t, hi16.relocs)[hi16.relocs.count - 1].address, address);
			hi16.export_address = export_address;
			hi16.relocs.count   = 0;
		}

		/* After this will be an R_MIPS_LO16.  If that addition overflows, we need to account for it in HI16.
		 * The R_MIPS_LO16 and R_MIPS_HI16 will often be *different* addresses. */
		if ((reloc = LIST_ADD(hi16_t, &hi16.relocs)))
		{
			reloc->address = address;
			reloc->data    = data;
		}
		hi16.processed = false;
		break;
	}

	case R_MIPS_LO16:
	{
		/* Sign extend the existing low value (e.g. from addiu.) */
		const u32 lo  = (u32)(s32)(s16)data;
		const u32 var = reverse ? 0 - export_address : export_address;
		/* This is only used in the error case (no hi/wrong hi.) */
		u32 full      = lo + var;
		int i;

		/* The ABI requires that these come in pairs, at least. */
		if (!hi16.relocs.count)
			ERROR_LOG(LOG_Loader, "LO16 without any HI16 variable import at %08x for %08x", address, export_address);
		/* Try to process at least the low relocation... */
		else if (hi16.export_address != export_address)
			ERROR_LOG(LOG_Loader, "HI16 and LO16 imports do not match at %08x for %08x (should be %08x)", address, hi16.export_address, export_address);
		else
		{
			/* Process each of the HI16.  Usually there's only one. */
			for (i = 0; i < hi16.relocs.count; i++)
			{
				const hi16_t *reloc = &LIST(hi16_t, hi16.relocs)[i];
				u16 high;

				full = (reloc->data << 16) + lo + var;
				/* The low instruction will be a signed add, which means (full & 0x8000) will subtract.
				 * We add 1 in that case so that it ends up the right value. */
				high = (u16)((full >> 16) + ((full & 0x8000) ? 1 : 0));
				WriteUnchecked_U32((reloc->data & ~0xFFFF) | high, reloc->address);
				mips_invalidate_icache(reloc->address, 4);
			}
			hi16.processed = true;
		}

		/* With full set above (hopefully), now we just need to correct the low instruction. */
		data = (data & ~0xFFFF) | (full & 0xFFFF);
		break;
	}

	default:
		WARN_LOG(LOG_Loader, "Unsupported var relocation type %d - %08x => %08x", type, export_address, address);
	}

	WriteUnchecked_U32(data, address);
	mips_invalidate_icache(address, 4);
}

static bool same_symbol(const char *library, u32 nid, const char *other_library, u32 other_nid)
{
	return nid == other_nid && !strcmp(library, other_library);
}

static void link_var_import(const var_import_t *var)
{
	const u64 bit = library_bit(var->library);
	const module_t *m;
	int i;

	if (var->nid == 0)
	{
		/* TODO: What's the right thing for this? */
		ERROR_LOG(LOG_Loader, "Var import with nid = 0, type = %d", var->type);
		return;
	}
	if (!IsValidAddress(var->address))
	{
		ERROR_LOG(LOG_Loader, "Invalid address for var import nid = %08x, type = %d, addr = %08x", var->nid, var->type, var->address);
		return;
	}

	/* Look for exports currently loaded modules already have.  Maybe it's available? */
	for (m = loaded; m; m = m->next)
	{
		const var_export_t *exported = LIST(var_export_t, m->exported_vars);

		if (!(m->libraries & bit))
			continue;
		for (i = 0; i < m->exported_vars.count; i++)
			if (same_symbol(exported[i].library, exported[i].nid, var->library, var->nid))
			{
				write_var_symbol(exported[i].address, var->address, var->type, false);
				return;
			}
	}

	/* It hasn't been exported yet, but hopefully it will later. */
	INFO_LOG(LOG_Loader, "Variable (%s,%08x) unresolved, storing for later resolving", var->library, var->nid);
}

/* Hooks it up in all modules that import it, or takes it out again. */
static void link_var_export(const var_export_t *var, bool reverse)
{
	const u64 bit = library_bit(var->library);
	const module_t *m;
	int i;

	for (m = loaded; m; m = m->next)
	{
		const var_import_t *imported = LIST(var_import_t, m->imported_vars);

		if (!(m->libraries & bit))
			continue;
		hi16_reset();
		for (i = 0; i < m->imported_vars.count; i++)
			if (same_symbol(var->library, var->nid, imported[i].library, imported[i].nid))
			{
				INFO_LOG(LOG_Loader, "%s var %s/%08x", reverse ? "Unresolving" : "Resolving", var->library, var->nid);
				write_var_symbol(var->address, imported[i].address, imported[i].type, reverse);
			}
	}
}

/* Functions: a call to one goes to its address in the library, and is a jump there or a system call. */

static void link_func_import(const func_symbol_t *func, bool reimporting, const module_t *importer)
{
	const u64 bit = library_bit(func->library);
	bool is_ours;
	u32 op;
	const HLEFunction *ours = hle_find_import(func->library, func->nid, &is_ours, &op);
	const module_t *m;
	int i;

	/* Prioritize HLE implementations, if we should HLE this. */
	if (ours)
	{
		if (reimporting && mips_instruction_at(func->address + 4, false) != op)
			WARN_LOG(LOG_Loader, "Reimporting updated syscall from %s: %s", func->library, ours->name);
		hle_write_stub(func->address, MIPS_MAKE_JR_RA(), op);
		return;
	}

	/* Look for exports currently loaded modules already have.  Maybe it's available? */
	for (m = loaded; m; m = m->next)
	{
		const func_symbol_t *exported = LIST(func_symbol_t, m->exported_funcs);

		if (!(m->libraries & bit))
			continue;
		for (i = 0; i < m->exported_funcs.count; i++)
			if (same_symbol(exported[i].library, exported[i].nid, func->library, func->nid))
			{
				if (reimporting && mips_instruction_at(func->address, false) != (u32)MIPS_MAKE_J(exported[i].address))
					WARN_LOG(LOG_Loader, "Reimporting: func import %s/%08x changed", func->library, func->nid);
				hle_write_stub(func->address, MIPS_MAKE_J(exported[i].address), MIPS_MAKE_NOP());
				return;
			}
	}

	/* It hasn't been exported yet, but hopefully it will later. Check if we know about it through HLE. */
	if (is_ours)
		WARN_LOG(LOG_Loader, "Unknown syscall from known HLE module '%s': 0x%08x (import for '%s')", func->library, func->nid, importer->nm.name);
	else
		INFO_LOG(LOG_Loader, "Function (%s,%08x) unresolved in '%s', storing for later resolving", func->library, func->nid, importer->nm.name);

	if (is_ours || !reimporting)
		hle_write_missing_stub(func->address);
}

/* Hooks it up in all modules that import it, or takes it out again. */
static void link_func_export(const func_symbol_t *func, bool reverse)
{
	const u64 bit = library_bit(func->library);
	bool is_ours;
	u32 op;
	const module_t *m;
	int i;

	if (hle_find_import(func->library, func->nid, &is_ours, &op))
	{
		/* This means that we loaded a module that we are HLE:ing, which is kinda unnecessary, but not harmful. And might even be good. */
		if (!reverse)
			WARN_LOG(LOG_Loader, "Ignoring func export %s/%08x, already implemented in HLE.", func->library, func->nid);
		return;
	}

	for (m = loaded; m; m = m->next)
	{
		const func_symbol_t *imported = LIST(func_symbol_t, m->imported_funcs);

		if (!(m->libraries & bit))
			continue;
		for (i = 0; i < m->imported_funcs.count; i++)
		{
			if (!same_symbol(func->library, func->nid, imported[i].library, imported[i].nid))
				continue;
			INFO_LOG(LOG_Loader, "%s function %s/%08x", reverse ? "Unresolving" : "Resolving", func->library, func->nid);
			if (reverse)
				hle_write_missing_stub(imported[i].address);
			else
				hle_write_stub(imported[i].address, MIPS_MAKE_J(func->address), MIPS_MAKE_NOP());
		}
	}
}

bool kernel_find_import(u32 stub_address, kernel_import_t *import)
{
	const module_t *m;
	int i;

	for (m = loaded; m; m = m->next)
	{
		const func_symbol_t *imported = LIST(func_symbol_t, m->imported_funcs);

		for (i = 0; i < m->imported_funcs.count; i++)
			if (AddressesEqualAfterMask(imported[i].address, stub_address))
			{
				import->library  = imported[i].library;
				import->importer = m->nm.name;
				import->nid      = imported[i].nid;
				return true;
			}
	}
	return false;
}

/* These add it to the module, and hook it up if possible. */

static void import_func(module_t *m, const char *library, u32 nid, u32 address, bool reimporting)
{
	func_symbol_t *func;

	if (!IsValidRange(address, 8) || (address & 3))
	{
		WARN_LOG(LOG_Loader, "Invalid address for syscall stub %s %08x", library, nid);
		return;
	}
	if (!(func = LIST_ADD(func_symbol_t, &m->imported_funcs)))
		return;
	memset(func, 0, sizeof(*func));
	strlcpy(func->library, library, sizeof(func->library));
	func->address = address;
	func->nid     = nid;
	m->libraries |= library_bit(func->library);
	link_func_import(func, reimporting, m);
}

static void import_var(module_t *m, const char *library, u32 nid, u32 address, u8 type)
{
	var_import_t *var = LIST_ADD(var_import_t, &m->imported_vars);

	if (!var)
		return;
	memset(var, 0, sizeof(*var));
	strlcpy(var->library, library, sizeof(var->library));
	var->nid      = nid;
	var->address  = address;
	var->type     = type;
	m->libraries |= library_bit(var->library);
	link_var_import(var);
}

static void export_func(module_t *m, const char *library, u32 nid, u32 address)
{
	func_symbol_t *func;

	if (m->is_fake || !(func = LIST_ADD(func_symbol_t, &m->exported_funcs)))
		return;
	memset(func, 0, sizeof(*func));
	strlcpy(func->library, library, sizeof(func->library));
	func->address = address;
	func->nid     = nid;
	m->libraries |= library_bit(func->library);
	link_func_export(func, false);
}

static void export_var(module_t *m, const char *library, u32 nid, u32 address)
{
	var_export_t *var;

	if (m->is_fake || !(var = LIST_ADD(var_export_t, &m->exported_vars)))
		return;
	memset(var, 0, sizeof(*var));
	strlcpy(var->library, library, sizeof(var->library));
	var->nid      = nid;
	var->address  = address;
	m->libraries |= library_bit(var->library);
	link_var_export(var, false);
}

/* Takes it out of the others, and wipes its memory. Not part of module_destroy(), which is for the
 * end of the game too. */
static void module_cleanup(module_t *m)
{
	const NativeModule *nm = &m->nm;
	int i;

	mips_functions_forget(m->text_start, m->text_end);

	remove_loaded(m);

	for (i = 0; i < m->exported_vars.count; i++)
		link_var_export(&LIST(var_export_t, m->exported_vars)[i], true);
	for (i = 0; i < m->exported_funcs.count; i++)
		link_func_export(&LIST(func_symbol_t, m->exported_funcs)[i], true);

	if (m->memory && nm->text_addr && m->memory_size >= nm->data_size + nm->bss_size + nm->text_size)
	{
		u32 clear_size = ClampValidSizeAt(nm->text_addr, nm->text_size + 3);
		u32 at;

		DEBUG_LOG(LOG_Loader, "Zeroing out module %s memory: %08x - %08x", nm->name, m->memory, m->memory + m->memory_size);
		for (at = 0; at + 4 <= clear_size; at += 4)
			WriteUnchecked_U32(MIPS_MAKE_BREAK(1), nm->text_addr + at);
		MemsetGuest(module_data_addr(m), 0xFF, nm->data_size + nm->bss_size);

		/* Let's also invalidate, just to make sure it's cleared out for any future data. */
		mips_invalidate_icache(m->memory, m->memory_size);
	}
}

static void unload_module(module_t *m)
{
	module_cleanup(m);
	kernel_object_destroy(m->o.uid, &kernel_module_type);
}

/* Reads what the module imports. first_stub, if there is one, gets the lowest address of a call. */
static void import_all(module_t *m, u32 *first_stub, bool reimporting)
{
	u32 at = m->libstub;
	int i;

	/* We didn't keep track of the libstub entry. */
	if (!m->libstub)
		return;
	if (!IsValidRange(m->libstub, m->libstubend - m->libstub))
	{
		ERROR_LOG(LOG_Loader, "Garbage libstub address %08x or end %08x", m->libstub, m->libstubend);
		return;
	}

	while (at < m->libstubend)
	{
		/* The range check above only covers up to libstubend, but a final entry starting just
		 * short of it extends past. Make sure the whole struct is in mapped memory before reading. */
		const lib_stub_t *entry = GUEST_PTR(const lib_stub_t, at);
		const char *library;

		if (!entry)
		{
			ERROR_LOG(LOG_Loader, "Module stub entry at %08x runs off the end of memory", at);
			break;
		}
		at += entry->size * 4;

		library = IsValidNullTerminatedString(entry->name) ? GetCharPointerUnchecked(entry->name) : "(invalidname)";

		DEBUG_LOG(LOG_Loader, "Importing Module %s, stubs at %08x", library, entry->firstSymAddr);
		if (entry->size != 5 && entry->size != 6)
		{
			if (entry->size != 7)
				WARN_LOG(LOG_Loader, "Unexpected module entry size %d", entry->size);
			else if (entry->extra)
				WARN_LOG(LOG_Loader, "Unexpected module entry with non-zero 7th value %08x", entry->extra);
		}

		/* Prevent infinite spin on bad data. */
		if (!entry->size)
			break;

		/* If nidData is 0, only variables are being imported. */
		if (entry->numFuncs && entry->nidData)
		{
			/* Note: the whole array has to be valid, not just the first word - numFuncs comes from the module. */
			if (!IsValidRange(entry->nidData, entry->numFuncs * 4))
			{
				ERROR_LOG(LOG_Loader, "Crazy nidData address %08x (%d funcs), skipping entire module", entry->nidData, entry->numFuncs);
				continue;
			}

			list_reserve(&m->imported_funcs, entry->numFuncs, sizeof(func_symbol_t));
			for (i = 0; i < entry->numFuncs; i++)
				import_func(m, library, ReadUnchecked_U32(entry->nidData + i * 4), entry->firstSymAddr + i * 8, reimporting);

			if (first_stub && (!*first_stub || *first_stub > entry->firstSymAddr))
				*first_stub = entry->firstSymAddr;
		}
		else if (entry->numFuncs)
			WARN_LOG(LOG_Loader, "Module entry with %d imports but no valid address", entry->numFuncs);

		/* We skip vars when reimporting, since we might double-offset.
		 * We only reimport funcs, which can't be double-offset. */
		if (reimporting || !entry->numVars)
			continue;
		if (!entry->varData)
		{
			WARN_LOG(LOG_Loader, "Module entry with %d var imports but no valid address", entry->numVars);
			continue;
		}
		if (!IsValidRange(entry->varData, entry->numVars * 8))
		{
			ERROR_LOG(LOG_Loader, "Crazy varData address %08x (%d vars), skipping rest of module", entry->varData, entry->numVars);
			continue;
		}

		for (i = 0; i < entry->numVars; i++)
		{
			u32 ref = ReadUnchecked_U32(entry->varData + i * 8);
			u32 nid = ReadUnchecked_U32(entry->varData + i * 8 + 4);
			/* The relocation list is zero terminated, but the terminator comes from the module,
			 * so bound the scan by what's actually mapped. */
			u32 left, word;

			if (!IsValidAddress(ref))
			{
				WARN_LOG(LOG_Loader, "Bad relocation list address for nid %08x in %s", nid, library);
				continue;
			}

			hi16_reset();
			for (left = ClampValidSizeAt(ref, 0x01000000) / 4; left && (word = ReadUnchecked_U32(ref)); left--, ref += 4)
				import_var(m, library, nid, (word & 0x03FFFFFF) << 2, (u8)(word >> 26));
			if (!left)
				WARN_LOG(LOG_Loader, "Unterminated relocation list for nid %08x in %s", nid, library);
		}
	}
}

static void read_thread_parameter(thread_parameter_t *param, u32 address, const char *name)
{
	u32 count;

	if (!IsValidRange(address, 16) || !(count = ReadUnchecked_U32(address)))
		return;
	if (count != 3)
		WARN_LOG(LOG_Loader, "Strange value at %s export: %08x", name, count);
	param->priority  = ReadUnchecked_U32(address + 4);
	param->stacksize = ReadUnchecked_U32(address + 8);
	param->attr      = ReadUnchecked_U32(address + 12);
}

/* Reads what the module exports. */
static void export_all(module_t *m, const PspModuleInfo *info, u32 *devkit_version)
{
	NativeModule *nm = &m->nm;
	u32 at           = info->libent;
	u32 j;
	int n;

	if (!IsValidRange(info->libent, info->libentend - info->libent))
	{
		ERROR_LOG(LOG_Loader, "Garbage libent address %08x or end %08x", info->libent, info->libentend);
		return;
	}

	for (n = 0; at < info->libentend; n++)
	{
		const lib_ent_t *ent;
		const char *library;
		u32 var_count, nids, addresses;

		if (!IsValidRange(at, LIB_ENT_MIN_SIZE))
			break;
		ent = (const lib_ent_t *)GetPointerUnchecked(at);
		if (!ent->size)
		{
			WARN_LOG(LOG_Loader, "Invalid export entry size %d", ent->size);
			at += 16;
			continue;
		}
		if (ent->size > 4 && !IsValidRange(at, sizeof(*ent)))
			break;
		at += ent->size * 4;

		var_count = ent->size <= 4 ? ent->vcount : MAX(ent->vcount, ent->vcountNew);
		if (!ent->name)
			library = nm->name;
		else
			library = IsValidNullTerminatedString(ent->name) ? GetCharPointerUnchecked(ent->name) : "invalid?";

		INFO_LOG(LOG_Loader, "Exporting ent %d named %s, %d funcs, %d vars, resident %08x", n, library, ent->fcount, ent->vcount, ent->resident);

		if (!IsValidAddress(ent->resident) || !IsValidRange(ent->resident, (ent->fcount + var_count) * 8))
		{
			if (ent->fcount + var_count)
				WARN_LOG(LOG_Loader, "Invalid export resident address %08x", ent->resident);
			continue;
		}
		nids      = ent->resident;
		addresses = ent->resident + (ent->fcount + var_count) * 4;

		if (ent->size > 4 && ent->unknown1 && ent->unknown2)
			WARN_LOG(LOG_Loader, "Unexpected export module entry size %d, vcountNew=%08x, unknown1=%08x, unknown2=%08x", ent->size, ent->vcountNew, ent->unknown1, ent->unknown2);

		if (!m->is_fake)
			list_reserve(&m->exported_funcs, ent->fcount, sizeof(func_symbol_t));

		for (j = 0; j < ent->fcount; j++, nids += 4, addresses += 4)
		{
			u32 nid     = ReadUnchecked_U32(nids);
			u32 address = ReadUnchecked_U32(addresses);

			/* We should probably reject it, but risky. */
			if (address & 3)
				ERROR_LOG(LOG_Loader, "Bad fn export address %08x", address);

			switch (nid)
			{
			case NID_MODULE_START:
				nm->module_start_func = address;
				break;
			case NID_MODULE_STOP:
				nm->module_stop_func = address;
				break;
			case NID_MODULE_REBOOT_BEFORE:
				nm->module_reboot_before_func = address;
				break;
			case NID_MODULE_REBOOT_PHASE:
				nm->module_reboot_phase_func = address;
				break;
			case NID_MODULE_BOOTSTART:
				nm->module_bootstart_func = address;
				break;
			default:
				if (!ent->name)
					WARN_LOG(LOG_HLE, "Exporting func from syslib export: %08x", nid);
				export_func(m, library, nid, address);
			}
		}

		for (j = 0; j < var_count; j++, nids += 4, addresses += 4)
		{
			u32 nid     = ReadUnchecked_U32(nids);
			/* These can be unaligned (small varables or char arrays). */
			u32 address = ReadUnchecked_U32(addresses);

			if (!IsValidAddress(address))
			{
				WARN_LOG(LOG_Loader, "Invalid var %d, nid %08x, export address %08x", j, nid, address);
				continue;
			}

			switch (nid)
			{
			case NID_MODULE_INFO:
				/* Points to a PspModuleInfo, often the exact one .rodata.sceModuleInfo points to. */
				break;
			case NID_MODULE_START_THREAD_PARAMETER:
				read_thread_parameter(&nm->start_thread, address, "module_start_thread_parameter");
				break;
			case NID_MODULE_STOP_THREAD_PARAMETER:
				read_thread_parameter(&nm->stop_thread, address, "module_stop_thread_parameter");
				break;
			case NID_MODULE_REBOOT_BEFORE_THREAD_PARAMETER:
				read_thread_parameter(&nm->reboot_before_thread, address, "module_reboot_before_thread_parameter");
				break;
			case NID_MODULE_SDK_VERSION:
				if (IsValidRange(address, 4))
					*devkit_version = ReadUnchecked_U32(address);
				DEBUG_LOG(LOG_Loader, "Module SDK: %08x", *devkit_version);
				break;
			default:
				if (!ent->name)
					WARN_LOG(LOG_HLE, "Exporting var from syslib export: %08x", nid);
				export_var(m, library, nid, address);
			}
		}
	}
}

static void log_lib_info(const u8 *data, u32 size)
{
	/* 0x0 - ~SCE
	 * 0x4 - the header's size
	 * At some offset (starting from 0x8) - the lib info: the prefix, libname and version */
	static const u8 prefix[8] = { 0x5C, 0x79, 0x72, 0x3D, 0x60, 0x63, 0x60, 0x30 };
	const u8 *end = data + size;
	char name[13];
	char version[] = "?.?.?.?";
	int i;

	for (data += 8; data < end && !*data; data++) {}

	if (size < 8 || data >= end || end - data < 8 + 12 + 4 || memcmp(data, prefix, sizeof(prefix)))
	{
		WARN_LOG(LOG_sceModule, "~SCE module, unexpected header (not an error)");
		return;
	}
	data += sizeof(prefix);

	/* A Caesar cipher */
	for (i = 0; i < 12; i++)
	{
		u8 c = (u8)(*data++ - 0x12);

		name[i] = isprint(c) ? (char)c : '?';
	}
	name[12] = '\0';
	for (i = 0; i < 4; i++)
	{
		u8 c = (u8)(*data++ - 0x14);

		if (isprint(c))
			version[i * 2] = (char)c;
	}

	INFO_LOG(LOG_sceModule, "~SCE module: Lib-PSP %s (SDK %s)", name, version);
}

static u32 read_magic(const u8 *data, size_t size)
{
	u32 magic = 0;

	if (size >= sizeof(magic))
		memcpy(&magic, data, sizeof(magic));
	return magic;
}

/* A few flash0 modules (VSH's own bridge/UI/utility libraries) should only ever be genuinely
 * loaded - rather than faked via any HLE implementation we may have for them - once we know
 * we're actually running the VSH. A regular game never legitimately loads these, so this only
 * matters for VSH boots; mirrors JPCSP's moduleFileNamesVshOnly. */
static bool should_hle_module(const char *name, bool *disabled_manually)
{
	*disabled_manually = false;
	if (running_vsh &&
			(string_is_equal_noncase(name, "sceVshBridge_Driver") ||
			string_is_equal_noncase(name, "scePaf_Module") ||
			string_is_equal_noncase(name, "sceVshCommonGui_Module") ||
			string_is_equal_noncase(name, "sceVshCommonUtil_Module")))
		return false;
	return hle_replaces_module(name, disabled_manually);
}

/* Our implementations of some want to know what the game brings. */
static void notify_library(const module_t *m, const char *name, int version, u32 devkit_version, int bss_size)
{
	if (string_is_equal(name, "sceMpeg_library"))
		__MpegLoadModule(version, m->crc);
	else if (string_is_equal(name, "sceATRAC3plus_Library"))
		__AtracNotifyLoadModule(version, m->crc, module_bss_addr(m), bss_size);
	else if (string_is_equal(name, "scePsmfP_library") || string_is_equal(name, "scePsmfPlayer") ||
			string_is_equal(name, "libpsmfplayer") || string_is_equal(name, "psmf_jk") ||
			string_is_equal(name, "jkPsmfP_library"))
		__PsmfPlayerLoadModule(devkit_version, m->crc);
}

/* What is in a ~PSP file, decrypted and decompressed: to be freed, or NULL with an error. An empty one
 * is of a file that can't be decrypted. seed is the extra key a module that came out of an NPDRM
 * container needs, or NULL. */
static u8 *unpack_prx(const u8 *data, size_t *size, const char *name, const u8 *seed, load_error_t *error)
{
	const PSP_Header *head = (const PSP_Header *)data;
	const u32 psp_size     = head->psp_size;
	const u32 max_size     = MAX(head->elf_size, psp_size);
	u8 *out;
	int decrypted;
	bool is_kl3e = false;

	/* TODO: Might be the wrong error code. */
	error->code = SCE_KERNEL_ERROR_FILEERR;
	if (psp_size > *size)
	{
		snprintf(error->text, sizeof(error->text), "ELF/PRX truncated: %d > %d", (int)psp_size, (int)*size);
		return NULL;
	}
	/* Sizes that the header makes up */
	if (psp_size < sizeof(PSP_Header) || max_size > 0x04000000 || !(out = (u8 *)calloc(1, max_size)))
	{
		snprintf(error->text, sizeof(error->text), "ELF/PRX corrupt, unreasonable size: %u", max_size);
		return NULL;
	}

	decrypted = pspDecryptPRX(data, out, psp_size, seed);
	/* If decryption got us nowhere, the PRX may simply not be encrypted - in which case the ELF
	 * starts right after the header. */
	if (decrypted <= 0 && read_magic(data + 0x150, psp_size - 0x150) == ELF_MAGIC)
	{
		decrypted = psp_size - 0x150;
		memcpy(out, data + 0x150, decrypted);
	}

	/* Don't accept ELFs over 24MB, ones bigger than the buffer we allocated for them - nor ones
	 * with negative size, of course. */
	if (decrypted < 0 || decrypted > 24 * 1024 * 1024 || decrypted > (int)max_size)
	{
		snprintf(error->text, sizeof(error->text), "ELF/PRX corrupt, unreasonable decrypted size: %d", decrypted);
		free(out);
		return NULL;
	}

	/* comp_attribute bit 0 says "compressed"; which scheme is then decided by the payload's own magic -
	 * gzip, or Sony's KL4E/KL3E. (JPCSP instead reads bits 8-11 of comp_attribute, but the magic is
	 * right there and can't disagree.) */
	if (head->comp_attribute & 1)
	{
		u8 *packed = out;
		int64_t unpacked;
		const char *scheme;

		out = (u8 *)calloc(1, max_size);
		if (kl4e_is_magic(packed, decrypted, &is_kl3e))
		{
			scheme   = is_kl3e ? "KL3E" : "KL4E";
			unpacked = out ? kl4e_decompress(out, max_size, packed + 4, (size_t)decrypted - 4, NULL, is_kl3e) : -1;
		}
		else
		{
			scheme   = "gzip";
			unpacked = out ? InflateBuffer(31, packed, decrypted, out, max_size, NULL) : -1;
		}
		free(packed);
		if (unpacked < 0)
		{
			snprintf(error->text, sizeof(error->text), "Module '%s' %s decompression failed", name, scheme);
			free(out);
			return NULL;
		}
		INFO_LOG(LOG_sceModule, "'%s' is %s-compressed, decompressing (%d -> %d bytes, bufmax=%d).", name, scheme, decrypted, (int)unpacked, (int)max_size);
	}
	else if (!decrypted)
		ERROR_LOG(LOG_sceModule, "Failed decrypting PRX! That's not normal!");

	*size = max_size;
	return out;
}

/* Writes it to the host's directory for dumps, if that is on and it isn't there. */
static void dump_elf(const u8 *data, size_t size, const char *filename, const char *name, bool is_fake)
{
	const char *base = strrchr(filename, '/');
	/* TODO: How do we determine if it's the eboot? */
	const bool is_eboot = !is_fake && string_ends_with(filename, "BOOT.BIN");
	host_file_info_t info;
	char path[HOST_PATH_SIZE - 1024];
	char game[32];
	size_t length;

	if (!(config_dump_types() & (is_eboot ? DUMP_EBOOT : DUMP_PRX)) || !config_dump_dir(path, sizeof(path)))
		return;

	base = base ? base + 1 : filename;
	if (is_eboot)
		name = "EBOOT.BIN";
	else if (is_fake && *base && !string_starts_with(base, "sce_lbn"))
		name = base;

	host_make_dir(path);
	psp_disc_id(game, sizeof(game));
	length = strlen(path);
	snprintf(path + length, sizeof(path) - length, "/%s_%s%s", game, name, is_eboot || string_ends_with(name, ".prx") ? "" : ".prx");
	if (!host_file_info(path, &info) && !filestream_write_file(path, data, size))
	{
		ERROR_LOG(LOG_sceModule, "Unable to write %s", path);
		return;
	}
	osd_message(is_eboot ? "Dump Decrypted Eboot" : translate_system("PRX"), path);
}

/* One we have our own implementation of. It gets memory, which that can use, like sceAtrac does for
 * contexts. */
static bool load_fake(module_t *m, const PSP_Header *head, const char *name, bool from_top, load_error_t *error)
{
	NativeModule *nm        = &m->nm;
	BlockAllocator *memory  = (head->attribute & PSP_MODULE_KERNEL_MODE) ? &kernelMemory : &userMemory;
	u32 size                = 0;
	char tag[40];
	u32 address;
	int i;

	strlcpy(error->text, "Missing key", sizeof(error->text));
	m->is_fake = true;
	memcpy(nm->name, name, strlen(name));
	nm->entry_addr = MODULE_NO_ENTRY;
	nm->gp_value   = MODULE_NO_ENTRY;

	for (i = 0; i < 4; i++)
		if (head->seg_size[i])
		{
			const u32 align = head->seg_align[i] - 1;

			nm->segmentsize[i] = head->seg_size[i];
			size = ((size + align) & ~align) + head->seg_size[i];
		}
	snprintf(tag, sizeof(tag), "ELF/%s", name);
	address = block_alloc(memory, &size, from_top, tag);
	if (address == (u32)-1)
	{
		error->code = SCE_KERNEL_ERROR_MEMBLOCK_ALLOC_FAILED;
		return false;
	}

	m->memory      = address;
	m->memory_size = size;
	nm->text_addr  = address;
	nm->bss_size   = head->bss_size;
	nm->nsegment   = head->nsegments;
	nm->version[0] = head->module_ver_hi;
	nm->version[1] = head->module_ver_lo;
	for (i = 0; i < 4; i++)
		if (nm->segmentsize[i])
		{
			nm->segmentaddr[i] = address;
			address           += nm->segmentsize[i];
		}

	/* TODO: Now that we can decrypt, we could/should actually let the ELF loader run!
	 * But at least here we have a usable address. */
	notify_library(m, name, (head->module_ver_hi << 8) | head->module_ver_lo, head->devkitversion, head->bss_size);
	return true;
}

/* scePaf's heap allocator expects a real memory-pool base address to already be in one of its
 * BSS slots before any of its code runs. The module that owns the allocator fills that slot in
 * itself, from its own module_start - but that start thread hasn't been scheduled yet when
 * vshmain makes its first allocation, so the pointer is still null and the shell writes
 * through it. Real hardware's kernel bootstrap starts these modules one at a time and waits;
 * we can't, so pre-fill the slot with a real block instead. Without this the boot dies almost
 * immediately, either on a null write inside scePaf (5.01+) or on vshmain storing the null the
 * allocator handed back (up to 4.05). See docs/VSHBootInvestigation.md for the investigation.
 *
 * Which module owns it moved: up to about 4.05 the allocator is a separate heaparea1.prx, and
 * from 5.01 it's compiled into paf.prx. Either way the slot is the second of the two pool
 * pointers that module's init fills in with sceKernelTryAllocateFpl, and either way its offset
 * from the module base moves with every build while its offset from gp does not - checked
 * against paf.prx on 6.00, 6.20, 6.31, 6.37, 6.39, 6.60 and 6.61 (base-relative 0x18CCD8 to
 * 0x18D728, gp - slot 0x7E88 every time) and heaparea1.prx on 3.95 and 4.05. */
static void patch_paf_heap(module_t *m)
{
	/* Matches the compiled-in default pool size in both modules. */
	u32 size = 0x00850000;
	u32 arena, slot;

	if (string_is_equal(m->nm.name, "scePaf_Module"))
		slot = m->nm.gp_value - 0x7E88;
	else if (string_is_equal(m->nm.name, "scePafHeaparea_Module"))
		slot = m->nm.gp_value - 0x7FCC;
	else
		return;

	arena = block_alloc(&userMemory, &size, false, "scePafHeapArena");
	if (arena != (u32)-1 && IsValid4AlignedAddress(slot))
		WriteUnchecked_U32(arena, slot);
	else
		WARN_LOG(LOG_sceModule, "Failed to patch %s heap arena pointer", m->nm.name);
}

/* Like the above patch, this is likely firmware-version-specific.
 *
 * vsh_module's SCE_VSH_GRAPHICS thread runs a scan over a small fixed table of
 * "alarm task" categories (2 categories, each with a count followed by that many
 * 4-byte item IDs). Category 0's data is legitimate, compiled-in content (count=8,
 * items 1..8). Category 1's "count" slot, at this fixed offset, holds leftover
 * unrelated float-array data instead of a real (small) count - extensive live tracing
 * (see docs/VSHBootInvestigation.md, Attempts 17-19) found nothing that ever writes a
 * real value here: no HLE syscall, no other loaded module's own init code (including
 * the real kd/rtc.prx and kd/syscon.prx drivers), and real hardware/JPCSP running the
 * identical bytes never even reaches this code path in the first place (confirmed via
 * instrumenting both emulators - JPCSP's equivalent thread never executes the
 * PPSSPP-equivalent 0x08818d14 entry point at all, let alone this scan). Whatever
 * precondition real firmware relies on to skip or safely handle this scan isn't
 * present here, and hasn't been identified despite substantial investigation - so
 * zero this specific "count" out directly, matching what an empty/absent category
 * would look like (the scan's own code already handles count<=0 as "nothing to do"
 * for category 0 the same way). This is a narrow, targeted patch of one 4-byte value
 * vsh_module itself never properly initializes, not a general vsh_module patch.
 *
 * Unlike the scePaf patch above, this offset is into rodata rather than at a fixed
 * distance from gp, and it moves with the build - so check that what's there is the
 * value we identified before overwriting it, rather than writing blind into a firmware
 * we haven't looked at. 6.60 and 6.61 ship byte-identical builds of vshmain.prx and
 * both have the same float here; anything else is a version this patch wasn't derived
 * from, and those don't reach an XMB for other reasons anyway. */
static void patch_vsh_alarms(module_t *m)
{
	const u32 offset   = 0x455C4;
	const u32 expected = 0x3F666666;  /* Leftover 0.9f from a float array. */
	const u32 address  = m->memory + offset;

	if (!string_is_equal(m->nm.name, "vsh_module"))
		return;
	if (!IsValid4AlignedAddress(address))
		WARN_LOG(LOG_sceModule, "Failed to patch vsh_module alarm category 1 count");
	else if (ReadUnchecked_U32(address) != expected)
		WARN_LOG(LOG_sceModule, "vsh_module isn't the build the alarm-category patch was derived from (%08x at +%x), leaving it alone",
			ReadUnchecked_U32(address), offset);
	else
		WriteUnchecked_U32(0, address);
}

static u32 clamp_address(u32 address, u32 from, u32 to)
{
	return MIN(MAX(address, from), to);
}

/* Finds the functions, to replace some by our own. */
static void scan_code(module_t *m, const elf_reader_t *elf, const PspModuleInfo *info)
{
	bool any = false;
	int i;

	for (i = 0; i < elf->num_sections; i++)
	{
		u32 start, size;

		if (!elf_section_is_code(elf, i))
			continue;
		any   = true;
		start = elf_section_addr(elf, i);
		size  = elf->sections[i].sh_size;
		/* Seen in WWE: Smackdown vs Raw 2009. See #17435. */
		if (!size)
			continue;
		if (!IsValid4AlignedRange(start, size))
		{
			ERROR_LOG(LOG_Loader, "Bad section %08x (len %08x) of section %d", start, size, i);
			continue;
		}

		m->text_start = MIN(m->text_start, start);
		m->text_end   = MAX(m->text_end, start + size - 4);
		mips_functions_scan(start, start + size - 4);
	}

	/* Some games don't have any sections at all. */
	if (!any)
	{
		const u32 start = m->text_start;
		const u32 end   = m->text_end;

		if (IsValid4AlignedRange(start, end - start))
		{
			/* libent/libstub come from the module's own header, and nothing has checked that
			 * they land inside the range validated just above. flash0:/kd/sysmem.prx and
			 * loadcore.prx from a real firmware dump put them tens of megabytes past the end
			 * of the text. So let's clamp. */
			const u32 first      = MIN(info->libent, info->libstub);
			const u32 first_end  = MIN(info->libentend, info->libstubend);
			const u32 second     = MAX(info->libent, info->libstub);
			const u32 second_end = MAX(info->libentend, info->libstubend);
			u32 at               = start;

			/* Skip the exports and imports sections, they're not code. */
			if (end >= first)
			{
				if (at < clamp_address(first, start, end))
					mips_functions_scan(at, clamp_address(first, start, end));
				at = clamp_address(first_end, start, end);
			}
			if (end >= second)
			{
				if (at < clamp_address(second, start, end))
					mips_functions_scan(at, clamp_address(second, start, end));
				at = clamp_address(second_end, start, end);
			}
			if (at < end)
				mips_functions_scan(at, end);
		}
		else
			ERROR_LOG(LOG_Loader, "Bad text scan range %08x-%08x", start, end);
	}

	/* TODO: Limit this to the newly loaded range! This is expensive, well, at least in debug builds
	 * and the cause of stutter during Wipeout Pure initialization. */
	mips_functions_replace();
}

/* An ELF file, with the header of the ~PSP file it was in, or NULL. */
static bool load_elf(module_t *m, const u8 *data, size_t size, const PSP_Header *head, bool from_top, load_error_t *error)
{
	NativeModule *nm    = &m->nm;
	u32 devkit_version  = head ? head->devkitversion : 0;
	u32 first_stub      = 0;
	bool disabled;
	const PspModuleInfo *info;
	elf_reader_t elf;
	u32 info_address;
	int result, section, i;
	char name[29];

	if (read_magic(data, size) != ELF_MAGIC)
	{
		ERROR_LOG(LOG_sceModule, "Wrong magic number %08x", read_magic(data, size));
		strlcpy(error->text, "File corrupt", sizeof(error->text));
		error->code = SCE_KERNEL_ERROR_UNSUPPORTED_PRX_TYPE;
		return false;
	}

	result = elf_load(&elf, data, size, 0, from_top);
	if (result != SCE_KERNEL_ERROR_OK)
	{
		/* Carry the reader's reason up, so what the user is shown says more than an error code. */
		if (elf.error[0])
			strlcpy(error->text, elf.error, sizeof(error->text));
		else
			snprintf(error->text, sizeof(error->text), "ELF load failed (%08x)", result);
		ERROR_LOG(LOG_sceModule, "LoadInto failed with error %08x: %s", result, error->text);
		error->code = result;
		return false;
	}
	m->memory      = elf.vaddr;
	m->memory_size = elf.total_size;
	mips_invalidate_icache(m->memory, m->memory_size);

	section = elf_find_section(&elf, ".rodata.sceModuleInfo");
	if (section != -1)
		info_address = elf_section_addr(&elf, section);
	else if (elf.num_segments)
		info_address = elf_segment_addr(&elf, 0) + (elf.segments[0].p_paddr & 0x7FFFFFFF) - elf.segments[0].p_offset;
	else
		info_address = 0;
	if (!(info = GUEST_PTR(const PspModuleInfo, info_address)))
	{
		snprintf(error->text, sizeof(error->text), "Bad module info address %08x", info_address);
		ERROR_LOG(LOG_sceModule, "%s", error->text);
		error->code = SCE_KERNEL_ERROR_BAD_FILE;  /* Probably not the right error code. */
		return false;
	}
	memcpy(name, info->name, sizeof(info->name));
	name[28] = '\0';
	memcpy(nm->name, name, strlen(name));

	nm->nsegment  = elf.num_segments;
	nm->attribute = info->moduleAttrs;
	/* Used by the PSP's Visual Shell (VSH/XMB) and modules it loads, such as vshmain.prx. The
	 * name check is for firmware 1.50, whose vshmain.prx declares no attributes at all - Sony
	 * only started setting PSP_MODULE_VSH_MODE in 1.52. */
	if ((nm->attribute & PSP_MODULE_VSH_MODE) || string_is_equal(name, "vsh_module"))
	{
		running_vsh = true;
		INFO_LOG(LOG_sceModule, "VSH mode module detected: %s", name);
	}

	/* OK, even if it's an ELF module, it might be one we shouldn't fully load and execute!
	 * This is seen with mpeg.prx in Tony Hawk's Underground 2, see #20568.
	 * We load it, but at least we don't run any part of it. */
	m->is_fake = should_hle_module(name, &disabled);

	nm->version[0] = info->moduleVersion & 0xFF;
	nm->version[1] = info->moduleVersion >> 8;
	for (i = 0; i < elf.num_segments && i < 4; i++)
	{
		nm->segmentsize[i] = elf.segments[i].p_memsz;
		nm->segmentaddr[i] = nm->segmentsize[i] ? elf_segment_addr(&elf, i) : 0;
	}
	nm->gp_value = info->gp;

	patch_paf_heap(m);
	patch_vsh_alarms(m);

	section = elf_find_section(&elf, ".text");
	if (section != -1)
	{
		m->text_start = elf_section_addr(&elf, section);
		m->text_end   = m->text_start + elf.sections[section].sh_size - 4;
		nm->text_addr = m->text_start;
		nm->text_size = elf_text_size(&elf);
	}

	nm->bss_size  = elf_size_by_prefix(&elf, ".bss");
	nm->data_size = elf_data_size(&elf) - nm->bss_size;
	m->libstub    = info->libstub;
	m->libstubend = info->libstubend;

	INFO_LOG(LOG_Loader, "Module %s: %08x %08x %08x", name, info->gp, info->libent, info->libstub);

	import_all(m, &first_stub, false);

	if (section == -1)
	{
		m->text_start = elf.vaddr;
		m->text_end   = first_stub ? first_stub - 4 : elf.vaddr;
		/* Reference Jpcsp. */
		if (elf.align > 0)
			m->text_start &= ~(elf.align - 1);
		/* PSP set these values even if no section. */
		nm->text_addr = m->text_start;
		nm->text_size = elf_text_size_of_segments(&elf);
	}

	if (!m->is_fake)
		scan_code(m, &elf, info);

	nm->ent_top   = info->libent;
	nm->ent_size  = info->libentend - info->libent;
	nm->stub_top  = info->libstub;
	nm->stub_size = info->libstubend - info->libstub;
	export_all(m, info, &devkit_version);

	/* Here we have the opportunity to check if the information in the header and the information
	 * in the module actually corresponds. */
	if (head && devkit_version != head->devkitversion)
		WARN_LOG(LOG_sceModule, "Devkitversion in module %08x doesn't match header %08x", devkit_version, head->devkitversion);

	if (m->is_fake)
		nm->entry_addr = MODULE_NO_ENTRY;
	else
		nm->entry_addr = elf.entry ? elf.entry : nm->module_start_func;

	if (m->is_fake)
	{
		INFO_LOG(LOG_sceModule, "Loading module %s with version %04x, devkit %08x", name, info->moduleVersion, devkit_version);
		notify_library(m, name, info->moduleVersion, devkit_version, nm->bss_size);
	}

	module_make_native(m);
	return true;
}

/* The filename is only used for dumping. seed is NULL for almost everything, see unpack_prx(). */
static module_t *load_module(const u8 *data, size_t size, bool from_top, const char *filename, const u8 *seed, load_error_t *error)
{
	module_t *m;
	bool ok;

	memset(error, 0, sizeof(*error));
	error->code = SCE_KERNEL_ERROR_FILEERR;
	if (size < 8)
	{
		strlcpy(error->text, "ELF file truncated - can't load", sizeof(error->text));
		return NULL;
	}
	if (!(m = new_module()))
	{
		strlcpy(error->text, "Too many kernel objects", sizeof(error->text));
		error->code = SCE_KERNEL_ERROR_NO_MEMORY;
		return NULL;
	}
	m->crc      = encoding_crc32(0, data, size);
	m->nm.modid = m->o.uid;

	if (read_magic(data, size) == SCE_MAGIC)
	{
		const u32 header_size = read_magic(data + 4, 4);

		if (header_size < size)
		{
			log_lib_info(data, header_size);
			data += header_size;
			size -= header_size;
		}
		else
			ERROR_LOG(LOG_sceModule, "~SCE module: bad data");
	}

	error->magic = read_magic(data, size);
	if (error->magic == PSP_MAGIC && size > sizeof(PSP_Header))
	{
		const PSP_Header *head = (const PSP_Header *)data;
		bool disabled;
		bool is_ours;
		char name[29];
		u8 *elf;

		memcpy(name, head->modname, sizeof(head->modname));
		name[28] = '\0';
		is_ours  = should_hle_module(name, &disabled);

		if (is_ours)
			INFO_LOG(LOG_sceModule, "Loading module %s with version %04x, devkit %08x, crc %x", name,
				(head->module_ver_hi << 8) | head->module_ver_lo, head->devkitversion, m->crc);
		if (disabled)
			osd_message_about("HLE for '%1' has been manually disabled", name);

		elf = unpack_prx(data, &size, name, seed, error);
		ok  = elf != NULL;
		if (ok)
		{
			/* It's dumped even if we choose to fake it. */
			if (is_ours || read_magic(elf, size) == ELF_MAGIC)
				dump_elf(elf, size, filename, name, is_ours);
			if (is_ours)
				ok = load_fake(m, head, name, from_top, error);
			else
				ok = load_elf(m, elf, size, head, from_top, error);
		}
		free(elf);
	}
	else if ((uintptr_t)data & 3)
	{
		/* In a PBP file it can be anywhere, and the reader wants its words where words go. */
		u8 *aligned = (u8 *)malloc(size);

		if (aligned)
			memcpy(aligned, data, size);
		ok = aligned && load_elf(m, aligned, size, NULL, from_top, error);
		free(aligned);
	}
	else
		ok = load_elf(m, data, size, NULL, from_top, error);

	if (!ok)
	{
		unload_module(m);
		return NULL;
	}
	return m;
}

/* The filename is only used for dumping. */
static module_t *load_program(const u8 *data, size_t size, const char *filename, load_error_t *error)
{
	memset(error, 0, sizeof(*error));
	if (size >= sizeof(PSP_Header) && !memcmp(data, "\0PBP", 4))
	{
		/* DATA.PSP is the 7th of the 8 files. */
		u32 start, end;

		memcpy(&start, data + 8 + 6 * 4, 4);
		memcpy(&end, data + 8 + 7 * 4, 4);
		if (end > size || start > end)
		{
			/* File is too small to fully contain the ELF! Must have been truncated. */
			strlcpy(error->text, "ELF file truncated - can't load", sizeof(error->text));
			return NULL;
		}
		return load_module(data + start, end - start, false, filename, NULL, error);
	}
	if (size <= sizeof(PSP_Header))
	{
		strlcpy(error->text, "ELF file truncated - can't load", sizeof(error->text));
		return NULL;
	}
	return load_module(data, size, false, filename, NULL, error);
}

/* A module_start/module_stop thread's parameters: a nonzero option field wins, then the module's
 * thread parameter export, then the defaults. The default stack is 0x40000 for a user module and
 * 0x1000 for a kernel module. The option's attribute bits are added to the module's, and its stack
 * partition has to be one the module could use itself (user-accessible for a user module,
 * kernel-only for a kernel module); any other, including one that doesn't exist, is a mismatch.
 * Returns the thread, or an error. */

/* The only thread attributes a SceKernelSMOption may carry (VFPU, SCRATCH_SRAM and 0x00F00000). */
#define SM_OPTION_ATTR_MASK 0x00F06000

static int start_module_thread(const module_t *m, u32 entry, const thread_parameter_t *own, const SceKernelSMOption *option, u32 args, u32 argp)
{
	const bool is_kernel  = (m->nm.attribute & PSP_MODULE_KERNEL_MODE) != 0;
	u32 priority          = own->priority ? own->priority : 0x20;
	u32 stacksize         = own->stacksize ? own->stacksize : (is_kernel ? 0x1000 : 0x40000);
	u32 attr              = own->attr;
	/* NULL leaves the stack where the attr puts it, which is where the module itself lives. */
	BlockAllocator *stack = NULL;
	int thread;

	if (option)
	{
		if (option->priority)
			priority = option->priority;
		if (option->stacksize)
			stacksize = option->stacksize;
		attr |= option->attribute & SM_OPTION_ATTR_MASK;

		switch (option->mpidstack)
		{
		case 0:
			break;
		case KERNEL_PARTITION_ID:
		case 3:
		case 4:
			if (!is_kernel)
				return SCE_KERNEL_ERROR_PARTITION_MISMATCH;
			stack = &kernelMemory;
			break;
		case USER_PARTITION_ID:
		case VSHELL_PARTITION_ID:
		case 6:
			if (is_kernel)
				return SCE_KERNEL_ERROR_PARTITION_MISMATCH;
			stack = option->mpidstack == VSHELL_PARTITION_ID ? &volatileMemory : &userMemory;
			break;
		default:
			return SCE_KERNEL_ERROR_PARTITION_MISMATCH;
		}
	}

	/* The top four bits (user mode and its privilege level) are cleared, and threadman sets them. */
	thread = __KernelCreateThread(m->nm.name, m->o.uid, entry, priority, stacksize, attr & 0x0FFFFFFF, 0, is_kernel, NULL, stack);
	if (thread < 0)
		return thread;
	__KernelStartThreadValidate(thread, args, argp);
	__KernelSetThreadRA(thread, NID_MODULERETURN);
	return thread;
}

/* What sceKernelStartModule, sceKernelStopModule and the self-stop calls check in their option
 * before anything else. *option is NULL without one. */
static int get_sm_option(u32 address, const SceKernelSMOption **option)
{
	if (!(*option = address ? GUEST_PTR(const SceKernelSMOption, address) : NULL))
		return 0;
	if ((u32)(sceKernelGetCompiledSdkVersion() & 0xFFFF0000) > 0x0207FFFF && (*option)->size != sizeof(SceKernelSMOption))
		return SCE_KERNEL_ERROR_ILLEGAL_SIZE;
	if ((*option)->attribute & ~SM_OPTION_ATTR_MASK)
		return SCE_KERNEL_ERROR_ERROR;
	return 0;
}

/* The current thread waits until the thread that starts or stops the module has ended. */
static void wait_for_module(module_t *m, u32 status, u32 status_ptr, const char *reason)
{
	waiting_thread_t *waiting;

	__KernelWaitCurThread(WAITTYPE_MODULE, m->o.uid, 1, 0, false, reason);
	m->nm.status = status;
	if ((waiting = LIST_ADD(waiting_thread_t, &m->waiting)))
	{
		waiting->threadID  = __KernelGetCurThread();
		waiting->statusPtr = status_ptr;
	}
}

/* A custom-firmware loader registered a start-module handler (sctrlHENSetStartModuleHandler).
 * Run it just before module_start with a pointer to the module's native struct, from a
 * trampoline the way the CFW and JPCSP's ModuleMgrForUser do. It goes in the unused lower
 * part of the thread's k0 exception-scratch area: above the initial stack pointer (so the
 * handler's own frames can't reach it) and below the fields FillStack wrote at k0 + 0xC0. */
static void call_start_handler(const module_t *m, int thread, u32 entry)
{
	const u32 at = __KernelGetThreadReg(thread, MIPS_REG_K0) + 0x80;
	/* Split the module struct pointer into LUI/ADDIU halves (ADDIU sign-extends). */
	const s32 lo = (s16)(m->native & 0xFFFF);
	const u32 hi = (m->native - lo) >> 16;

	if (!IsValidRange(at, 0x30))
		return;
	WriteUnchecked_U32(MIPS_MAKE_ADDIU(MIPS_REG_SP, MIPS_REG_SP, 0xFFF0), at + 0x00);
	WriteUnchecked_U32(MIPS_MAKE_SW(MIPS_REG_A0, MIPS_REG_SP, 0), at + 0x04);
	WriteUnchecked_U32(MIPS_MAKE_SW(MIPS_REG_A1, MIPS_REG_SP, 4), at + 0x08);
	WriteUnchecked_U32(MIPS_MAKE_SW(MIPS_REG_RA, MIPS_REG_SP, 8), at + 0x0C);
	WriteUnchecked_U32(MIPS_MAKE_LUI(MIPS_REG_A0, hi), at + 0x10);
	WriteUnchecked_U32(MIPS_MAKE_JAL(start_module_handler), at + 0x14);
	WriteUnchecked_U32(MIPS_MAKE_ADDIU(MIPS_REG_A0, MIPS_REG_A0, lo & 0xFFFF), at + 0x18);
	WriteUnchecked_U32(MIPS_MAKE_LW(MIPS_REG_A0, MIPS_REG_SP, 0), at + 0x1C);
	WriteUnchecked_U32(MIPS_MAKE_LW(MIPS_REG_A1, MIPS_REG_SP, 4), at + 0x20);
	WriteUnchecked_U32(MIPS_MAKE_LW(MIPS_REG_RA, MIPS_REG_SP, 8), at + 0x24);
	WriteUnchecked_U32(MIPS_MAKE_J(entry), at + 0x28);
	WriteUnchecked_U32(MIPS_MAKE_ADDIU(MIPS_REG_SP, MIPS_REG_SP, 16), at + 0x2C);
	__KernelSetThreadEntry(thread, at);
	DEBUG_LOG(LOG_sceModule, "Installed start module handler %08x for %s (module struct %08x) at %08x", start_module_handler, m->nm.name, m->native, at);
}

/* Its SceUID, or an error. *has_thread, if there is one, says whether a thread was made for it. */
static int start_module(module_t *m, u32 args, u32 argp, const SceKernelSMOption *option, bool *has_thread)
{
	u32 entry = m->nm.entry_addr;
	int thread;

	if (has_thread)
		*has_thread = false;
	if (m->nm.module_start_func && m->nm.module_start_func != MODULE_NO_ENTRY)
		entry = m->nm.module_start_func;

	if (!entry || entry == MODULE_NO_ENTRY)
	{
		INFO_LOG(LOG_sceModule, "start_module(%d,asize=%08x,aptr=%08x): no entry address", m->o.uid, args, argp);
		m->nm.status = MODULE_STATUS_STARTED;
		return m->o.uid;
	}
	if (!IsValidAddress(entry))
	{
		ERROR_LOG(LOG_sceModule, "start_module(%d,asize=%08x,aptr=%08x): invalid entry address", m->o.uid, args, argp);
		return -1;
	}

	thread = start_module_thread(m, entry, &m->nm.start_thread, option, args, argp);
	if (thread < 0)
		return thread;
	if (start_module_handler && IsValidAddress(m->native))
		call_start_handler(m, thread, entry);
	if (has_thread)
		*has_thread = true;
	return m->o.uid;
}

/* From a file of the guest's. NULL, with an error. */
static module_t *load_module_file(const char *path, load_error_t *error)
{
	module_t *m;
	size_t size;
	u8 *data = pspfs_read_file(path, &size, false);

	if (!data)
	{
		memset(error, 0, sizeof(*error));
		error->code = SCE_KERNEL_ERROR_NOFILE;
		return NULL;
	}
	m = load_module(data, size, false, path, NULL, error);
	free(data);
	return m;
}

int kernel_run_module(const char *path)
{
	load_error_t error;
	module_t *m = load_module_file(path, &error);
	int result;

	if (!m)
	{
		ERROR_LOG(LOG_sceModule, "Couldn't load %s: %s", path, error.text);
		return error.code;
	}
	result = start_module(m, 0, 0, NULL, NULL);
	if (result < 0)
		ERROR_LOG(LOG_sceModule, "Failed to start %s (%08x)", path, result);
	return result;
}

bool kernel_unload_module(int module)
{
	module_t *m = find_module(module);

	if (!m)
		return false;
	unload_module(m);
	return true;
}

bool kernel_module_is_loaded(const char *name)
{
	const module_t *m;

	/* A fake module is our own HLE stand-in, which isn't the real library being asked about. */
	for (m = loaded; m; m = m->next)
		if (!m->is_fake && !strncmp(name, m->nm.name, sizeof(m->nm.name)))
			return true;
	return false;
}

/* vsh_module (vshmain.prx) doesn't import sceKernelLoadModule at all - only StartModule/
 * StopModule/UnloadModule - so unlike a game's auxiliary PRXes, it never loads paf.prx/
 * common_gui.prx/common_util.prx/vshbridge.prx itself. On real hardware these are loaded and
 * started as part of the kernel's own boot sequence, before any user module runs (matches
 * JPCSP's moduleFileNamesToBeLoaded/moduleFileNamesVshOnly). We don't emulate that sequence,
 * so approximate it here: load and start them ourselves right before starting the VSH itself.
 *
 * The first 11 paths mirror JPCSP's own HLEModuleManager module list for a --vsh boot (see
 * docs/VSHBootInvestigation.md, Attempt 17) - confirmed via JPCSP's own log that it *actually
 * loads and interprets these as real PRX code* (not a Java-side HLE shortcut): it uses the
 * exact same generic hleKernelLoadAndStartModule() path used for any real module, and loading
 * lowio.prx/wlan.prx/memlmd_01g.prx specifically flips JPCSP into full LLE CPU emulation
 * (RuntimeContextLLE) for the rest of the boot. PPSSPP has no equivalent LLE-mode switch -
 * these just load and run through the normal interpreter/JIT like any other PRX, same as the
 * VSH-specific modules after them. Order matches JPCSP's load order exactly, in case
 * later modules depend on earlier ones having already initialized.
 *
 * Some of the kernel's drivers have a per-model build (memlmd, loadexec, wlanfirm, ...), and a
 * firmware installed for one model ships only that model's - so asking for "_01g" unconditionally
 * fails on, say, an 02g install, which is what PPSSPP's own updater unpack produces by default.
 * The naming also changed over time: firmwares older than about 3.50 predate the PSP-2000 and have
 * no split at all (plain memlmd.prx, loadexec.prx), and their wlan firmware is named after the
 * chip revision instead (wlanfirm_magpie.prx is the one that became wlanfirm_01g.prx). Try the
 * emulated model, then the first, then those older spellings, and take whichever is
 * actually there. */
static void run_vsh_modules(void)
{
	/* Up to '*' if there are builds of it. These 11 are small, simple kernel drivers (a few KB to
	 * ~100KB of code each) that don't declare their own module_start_thread_stacksize, so each start
	 * thread gets the kernel module default of 0x1000. */
	static const char *const drivers[] = {
		"dmacman",
		"systimer",
		"memlmd*",
		"loadexec*",
		"lowio",
		"idstorage",
		"syscon",
		"rtc",
		"wlan",
		"wlanfirm*",
		"utility"
	};
	/* Firmwares up to about 4.05 keep scePaf's heap allocator in a module of its own, which paf
	 * imports as scePafHeaparea and can't allocate a single byte without. 5.01 and later compiled
	 * it into paf.prx and dropped the module, so this is absent (and unwanted) on those. heaparea1 and
	 * heaparea2 are the same code with different compiled-in pool sizes; the first is the one the shell
	 * asks for. */
	static const char *const heap = "flash0:/vsh/module/heaparea1.prx";
	static const char *const ui[] = {
		"flash0:/kd/vshbridge.prx",
		"flash0:/vsh/module/paf.prx",
		"flash0:/vsh/module/common_gui.prx",
		"flash0:/vsh/module/common_util.prx"
	};
	static const char *const builds[] = { "_02g", "_01g", "_magpie", "" };
	size_t i, j;

	for (i = 0; i < ARRAY_SIZE(drivers); i++)
	{
		const int length = (int)strcspn(drivers[i], "*");
		char path[64];
		bool found = false;

		for (j = 0; j < ARRAY_SIZE(builds) && !found; j++)
		{
			if (*builds[j] && !drivers[i][length])
				continue;
			if (j == 0 && config_psp_model() == PSP_MODEL_FAT)
				continue;
			if (j == 2 && length != (int)strlen("wlanfirm"))
				continue;
			snprintf(path, sizeof(path), "flash0:/kd/%.*s%s.prx", length, drivers[i], builds[j]);
			found = pspfs_exists(path);
		}
		if (found)
			kernel_run_module(path);
		else
			/* Older firmwares don't have all of these - lowio.prx only appears around 3.52 - and a
			 * driver that isn't in the dump isn't a failure to report. */
			INFO_LOG(LOG_sceModule, "%.*s.prx isn't in this firmware, skipping", length, drivers[i]);
	}

	if (pspfs_exists(heap))
		kernel_run_module(heap);
	for (i = 0; i < ARRAY_SIZE(ui); i++)
		kernel_run_module(ui[i]);
}

static void __KernelModuleInit(void)
{
	actionAfterModule = mips_action_register(NULL);
}

void __KernelModuleDoState(PointerWrap *p)
{
	int ver = state_section(p, "sceKernelModule", 1, 4);
	int count = 0;
	module_t *m;
	int i;

	if (!ver)
		return;

	STATE_DO(p, actionAfterModule);
	mips_action_restore(actionAfterModule, NULL);

	if (ver >= 2)
	{
		for (m = loaded; m; m = m->next)
			count++;
		count = state_count(p, count, sizeof(SceUID));
		if (state_loading(p))
		{
			while (loaded)
				remove_loaded(loaded);
			for (i = 0; i < count; i++)
			{
				SceUID uid = 0;

				STATE_DO(p, uid);
				if ((m = find_module(uid)))
					add_loaded(m);
			}
		}
		else
			for (m = loaded; m; m = m->next)
				STATE_DO(p, m->o.uid);
	}
	if (ver >= 3)
		STATE_DO(p, running_vsh);
	else if (state_loading(p))
	{
		/* Derive it the way the loader sets it. */
		running_vsh = false;
		for (m = loaded; m; m = m->next)
			if ((m->nm.attribute & PSP_MODULE_VSH_MODE) || string_is_equal(m->nm.name, "vsh_module"))
				running_vsh = true;
	}

	if (ver >= 4)
		STATE_DO(p, start_module_handler);
	else if (state_loading(p))
		start_module_handler = 0;

	if (state_loading(p) && !state_failed(p))
	{
		/* We process these late, since they depend on each other. */
		for (m = loaded; m; m = m->next)
		{
			if (m->libstub)
			{
				m->imported_funcs.count = 0;
				import_all(m, NULL, true);
				continue;
			}
			/* Older save state. Let's still link them, but this may not pick up new flags, etc. */
			for (i = 0, count = 0; i < m->imported_funcs.count; i++)
			{
				func_symbol_t *imported = LIST(func_symbol_t, m->imported_funcs);

				if (!IsValid4AlignedRange(imported[i].address, 8))
					continue;
				imported[count] = imported[i];
				link_func_import(&imported[count++], true, m);
			}
			m->imported_funcs.count = count;
		}
		/* The functions were found in memory from before the load, where other code may have been
		 * (an overlay module, say.) Hash them from what's there now, so a hook only goes where it matches. */
		mips_functions_replace();
	}

	state_section_end(p, "sceKernelModule");
}

void __KernelModuleShutdown(void)
{
	while (loaded)
		remove_loaded(loaded);
	list_free(&hi16.relocs);
	mips_functions_reset();
}

u32 __KernelGetModuleGP(int module)
{
	const module_t *m = find_module(module);

	return m ? m->nm.gp_value : 0;
}

bool KernelModuleIsKernelMode(int module)
{
	const module_t *m = find_module(module);

	return m && (m->nm.attribute & PSP_MODULE_KERNEL_MODE);
}

/* Wipe kernel here, loadexec should reset the entire system */
static void kernel_reset(void)
{
	running_vsh = false;
	if (__KernelIsRunning())
	{
		while (loaded)
			module_cleanup(loaded);

		Replacement_Shutdown();
		__KernelShutdown();
		HLEShutdown();
		Replacement_Init();
		HLEInit();
		/* LoadExec keeps the PSP filesystems mounted, so refresh the filesystem-dependent HLE
		 * availability state after rebuilding the basic HLE state. */
		HLECheckModuleAvailability();
	}

	__KernelModuleInit();
	__KernelInit();
}

/* The thread waits for those that start one. */
static void start_plugins(module_t *waiting, SceUID thread)
{
	const plugin_t *plugin = NULL;

	waiting->starting_plugins.count = 0;
	while ((plugin = plugins_next(plugin)))
	{
		load_error_t error;
		module_t *m = load_module_file(plugin->path, &error);
		int result;

		if (!m)
		{
			ERROR_LOG(LOG_System, "Unable to load plugin '%s': %08x, '%s'", plugin->path, error.code, error.text);
			continue;
		}
		result = start_module(m, 0, 0, NULL, NULL);
		if (result < 0)
			ERROR_LOG(LOG_System, "Unable to start plugin '%s': %08x", plugin->path, result);
		else
		{
			osd_message_about(translate_system("Loaded plugin: '%1'"), plugin->name);
			uid_list_add(&waiting->starting_plugins, m->o.uid);
			m->plugin_waiting_thread = thread;
			INFO_LOG(LOG_System, "Loaded plugin: '%s'", plugin->name);
		}
	}

	if (waiting->starting_plugins.count)
	{
		__KernelWaitCurThread(WAITTYPE_PLUGIN, waiting->o.uid, 1, 0, false, "started plugins");
		__KernelReSchedule("Started plugins");
	}
}

typedef struct
{
	u32 size;
	u32 args;    /* the size of what is at argp */
	u32 argp;
	u32 keyp;    /* Encryption key? Not yet used */
} SceKernelLoadExecParam;

/* The path is what the program gets as its argument without a param. */
static bool load_exec(const u8 *data, size_t size, const char *path, u32 param_ptr, char *error, size_t error_size)
{
	const SceKernelLoadExecParam *param = param_ptr ? GUEST_PTR(const SceKernelLoadExecParam, param_ptr) : NULL;
	const thread_parameter_t *own;
	u32 args = 0;
	u8 *argp = NULL;
	load_error_t reason;
	module_t *m;
	u32 pc;
	SceUID thread;

	/* The reset wipes the guest's memory. */
	if (param && param->args && IsValidRange(param->argp, param->args) && (argp = (u8 *)malloc(param->args)))
	{
		args = param->args;
		MemcpyFromGuestUnchecked(argp, param->argp, args);
	}

	kernel_reset();

	m = load_program(data, size, path, &reason);
	if (!m || m->is_fake)
	{
		if (m)
			unload_module(m);
		ERROR_LOG(LOG_Loader, "Failed to load module %s (%d bytes): %s", path, (int)size, *reason.text ? reason.text : "no reason given");
		snprintf(error, error_size, "Failed to load executable: %s", reason.text);
		free(argp);
		return false;
	}

	pc = m->nm.entry_addr;
	mips_set_pc(pc);
	INFO_LOG(LOG_Loader, "Module entry: %08x (%.28s %04x)", pc, m->nm.name, m->nm.version[0] | (m->nm.version[1] << 8));

	/* NOTE: JPCSP's --vsh handler additionally forces the root thread into kernel mode
	 * with the lowest priority (0x7E) after loading, to mirror real hardware. Tried here
	 * and reverted (see docs/VSHBootInvestigation.md, Attempt 17) - it changes thread
	 * scheduling order enough that sceVshBridge_Driver's thread runs before some
	 * precondition it needs is ready, regressing all the way back to the very first
	 * crash this investigation fixed (an immediate `break` in sceVshBridge_Driver). Left
	 * as the default module-declared attr/priority instead. */
	if (running_vsh)
		run_vsh_modules();

	INFO_LOG(LOG_System, "Starting modules...");
	m->nm.status = MODULE_STATUS_STARTED;
	if (m->nm.module_start_func && m->nm.module_start_func != MODULE_NO_ENTRY)
	{
		if (m->nm.module_start_func != m->nm.entry_addr)
			WARN_LOG(LOG_Loader, "Main module has start func (%08x) different from entry (%08x)?", m->nm.module_start_func, m->nm.entry_addr);
		/* TODO: Should we try to run both? */
		mips_set_pc(m->nm.module_start_func);
	}

	own    = &m->nm.start_thread;
	thread = __KernelSetupRootThread(m->o.uid,
		param_ptr ? (int)args : (int)strlen(path) + 1,
		param_ptr ? (const char *)argp : path,
		own->priority ? own->priority : 0x20,
		own->stacksize ? own->stacksize : 0x40000,  /* crazy? but seems to be the truth */
		own->attr ? own->attr : PSP_THREAD_ATTR_USER);
	__KernelSetThreadRA(thread, NID_MODULERETURN);
	__KernelStartIdleThreads(m->o.uid);
	free(argp);

	start_plugins(m, __KernelGetCurThread());

	hleSkipDeadbeef();
	return true;
}

/* The path isn't in the guest's memory. */
static bool load_exec_file(const char *path, u32 param, char *error, size_t error_size)
{
	size_t size;
	bool ok;
	u8 *data = pspfs_read_file(path, &size, false);

	if (!data)
	{
		ERROR_LOG(LOG_Loader, "Failed to load executable %s - file doesn't exist", path);
		snprintf(error, error_size, "Could not find executable %s", path);
		__KernelShutdown();
		return false;
	}
	ok = load_exec(data, size, path, param, error, error_size);
	free(data);
	return ok;
}

bool kernel_load_exec(const char *path, char *error, size_t size)
{
	return load_exec_file(path, 0, error, size);
}

bool kernel_load_exec_from(const u8 *data, size_t size, u32 param, char *error, size_t error_size)
{
	return load_exec(data, size, "vshbuffer", param, error, error_size);
}

void kernel_load_ge_dump(const char *path)
{
	const u32 start = PSP_GetUserMemoryBase();
	module_t *m;

	kernel_reset();

	mips_set_pc(start);
	gpu_replay_write_code(start);

	if (!(m = new_module()))
		return;
	m->is_fake       = true;
	m->nm.entry_addr = start;
	m->nm.gp_value   = MODULE_NO_ENTRY;

	__KernelSetThreadRA(__KernelSetupRootThread(m->o.uid, (int)strlen(path), path, 0x20, 0x1000, 0), NID_MODULERETURN);
	__KernelStartIdleThreads(m->o.uid);
}

int __KernelGPUReplay(void)
{
	/* Special ABI: s0 and s1 are the "args".  Not null terminated. */
	const u32 length = currentMIPS->r[MIPS_REG_S0];
	char path[PSP_PATH_SIZE];
	int result = GPU_REPLAY_ERROR;

	if (length < sizeof(path) && IsValidRange(currentMIPS->r[MIPS_REG_S1], length))
	{
		MemcpyFromGuestUnchecked(path, currentMIPS->r[MIPS_REG_S1], length);
		path[length] = '\0';
		result       = gpu_replay_run(path);
	}
	if (result == GPU_REPLAY_ERROR)
	{
		ERROR_LOG(LOG_G3D, "__KernelGPUReplay: Failed running replay.");
		Core_Stop();
	}

	/* Return 0 for normal looping, 1 for break. */
	return hleNoLog(result == GPU_REPLAY_BREAK ? 1 : 0);
}

int sceKernelLoadExec(const char *filename, u32 paramPtr)
{
	PSPFileInfo info;
	char path[PSP_PATH_SIZE];
	char error[256];

	if (!filename)
		return hleLogError(LOG_Loader, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "bad filename");
	strlcpy(path, filename, sizeof(path));
	pspfs_info(path, &info);

	/* If there's an EBOOT.BIN, redirect to that instead. */
	if (info.exists && string_ends_with(path, "/BOOT.BIN"))
	{
		const size_t dir = strlen(path) - strlen("BOOT.BIN");
		PSPFileInfo eboot_info;

		strlcpy(path + dir, "EBOOT.BIN", sizeof(path) - dir);
		if (pspfs_info(path, &eboot_info))
			info = eboot_info;
		else
			strlcpy(path + dir, "BOOT.BIN", sizeof(path) - dir);
	}

	if (!info.exists)
		return hleLogError(LOG_Loader, SCE_KERNEL_ERROR_NOFILE, "File does not exist");
	if (!info.size)
		return hleLogError(LOG_Loader, SCE_KERNEL_ERROR_ILLEGAL_OBJECT, "File is size 0");

	DEBUG_LOG(LOG_sceModule, "sceKernelLoadExec(name=%s,...): loading %s", filename, path);
	if (!load_exec_file(path, paramPtr, error, sizeof(error)))
	{
		SET_CORE_STATE(CORE_RUNTIME_ERROR);
		return hleLogError(LOG_sceModule, -1, "failed: %s", error);
	}
	gpu_reinitialize();
	return hleLogDebug(LOG_sceModule, 0);
}

/* NULL without one, or if it can't be read. */
static const SceKernelLMOption *get_lm_option(u32 address, const char *call)
{
	const SceKernelLMOption *option = address ? GUEST_PTR(const SceKernelLMOption, address) : NULL;

	if (option)
		WARN_LOG(LOG_Loader, "%s: unsupported options size=%08x, flags=%08x, pos=%d, access=%d, data=%d, text=%d", call,
			option->size, option->flags, option->position, option->access, option->mpiddata, option->mpidtext);
	return option;
}

u32 sceKernelLoadModule(const char *name, u32 flags, u32 optionAddr)
{
	const SceKernelLMOption *option;
	load_error_t error;
	module_t *m;
	size_t size, offset = 0;
	int file_size, usec;
	u8 *data;
	u8 seed[16];
	bool has_seed = false;
	size_t i;

	if (!name)
		return hleLogError(LOG_Loader, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "bad filename");

	for (i = 0; i < ARRAY_SIZE(lie_about_success); i++)
		if (!strcmp(name, lie_about_success[i].path))
		{
			if (!(m = new_module()))
				return hleLogError(LOG_Loader, SCE_KERNEL_ERROR_NO_MEMORY, "too many objects");
			strlcpy(m->nm.name, lie_about_success[i].name, sizeof(m->nm.name));
			m->is_fake       = true;
			m->nm.entry_addr = MODULE_NO_ENTRY;
			m->nm.gp_value   = MODULE_NO_ENTRY;
			module_make_native(m);

			/* TODO: It would be more ideal to allocate memory for this module. */
			return hleLogInfo(LOG_Loader, m->o.uid, "created fake module");
		}

	if (!(data = pspfs_read_file(name, &size, false)))
		return hleDelayResult(hleLogError(LOG_Loader, SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND, "file does not exist"), "module loaded", 500);
	if (!size)
	{
		free(data);
		return hleDelayResult(hleLogError(LOG_Loader, SCE_KERNEL_ERROR_FILEERR, "module file size is 0"), "module loaded", 500);
	}
	file_size = (int)size;

	/* A .sprx installed by a PKG game update comes wrapped in an NPDRM "\0PSPEDAT" container: a
	 * 0x90-byte header naming the content ID, then the payload at the offset in its u16 at 0x0C.
	 * The payload is an ordinary ~PSP PRX, so stepping over the header is enough to get it to the
	 * decrypter - otherwise the ELF check sees the EDAT magic and the load fails with
	 * SCE_KERNEL_ERROR_UNSUPPORTED_PRX_TYPE. It doesn't decrypt with the tag's key alone though;
	 * the header also yields the seed it's really encrypted against.
	 *
	 * Data EDATs put a PGD at the payload offset instead (0x0003 rather than 0x0101 at 0x0E), and
	 * those aren't loaded as modules - they go through sceNpDrmEdataSetupKey and the io layer.
	 *
	 * Hardware only unwraps this for sceKernelLoadModuleNpDrm, but keying off the file's own magic
	 * costs nothing: an unwrapped module never has it. See docs/pkg_notes.md. */
	if (size > 0x90 && !memcmp(data, "\0PSPEDAT", 8))
	{
		offset = data[0x0C] | (data[0x0D] << 8);
		if (offset >= 0x90 && offset < size)
		{
			/* Not fatal on its own - a module that needs no seed decrypts without one, and one
			 * that does will fail below with the same error as any other undecryptable module. */
			if (!(has_seed = NpDrmDeriveModuleKey(data, seed)))
				WARN_LOG(LOG_Loader, "Couldn't derive the NPDRM key for '%s'", name);
			DEBUG_LOG(LOG_Loader, "Unwrapping NPDRM module '%s' (%d bytes of EDAT header)", name, (int)offset);
		}
		else
		{
			WARN_LOG(LOG_Loader, "'%s' has an EDAT header with a bad payload offset %d", name, (int)offset);
			offset = 0;
		}
	}

	/* We log before hand because ELF loading logs a bunch. */
	DEBUG_LOG(LOG_Loader, "sceKernelLoadModule(%s, %08x)", name, flags);

	if (flags)
		WARN_LOG(LOG_Loader, "sceKernelLoadModule: unsupported flags: %08x", flags);
	if ((option = get_lm_option(optionAddr, "sceKernelLoadModule")))
	{
		u32 bad = 0;

		if (option->position < PSP_SMEM_Low || option->position > PSP_SMEM_HighAligned)
			bad = SCE_KERNEL_ERROR_ILLEGAL_MEMBLOCKTYPE;
		else if (option->position == PSP_SMEM_LowAligned || option->position == PSP_SMEM_HighAligned)
			bad = SCE_KERNEL_ERROR_ILLEGAL_ALIGNMENT_SIZE;
		else if (option->position == PSP_SMEM_Addr)
			bad = SCE_KERNEL_ERROR_MEMBLOCK_ALLOC_FAILED;
		if (bad)
		{
			free(data);
			return hleDelayResult(hleLogError(LOG_Loader, bad, "invalid position"), "module loaded", 500);
		}
	}

	m = load_module(data + offset, size - offset, option && option->position == PSP_SMEM_High, name, has_seed ? seed : NULL, &error);
	free(data);

	if (!m)
	{
		/* TODO: What's actually going on here? This is needed to keep Tekken 6 working, the "proper" error breaks it, when it tries to load PARAM.SFO as a module. */
		if (error.magic == SFO_MAGIC)
			return hleDelayResult(hleLogError(LOG_Loader, -1, "Game tried to load an SFO as a module. Go figure? Magic = %08x", error.magic), "module loaded", 500);

		/* One on a disc. */
		if (string_ends_with(name, "/BOOT.BIN") && !(pspfs_flags(name) & (FS_FLAG_SIMULATE_FAT32 | FS_FLAG_FLASH)) && pspfs_exists(name))
		{
			/* The name goes with the guest's memory. */
			char path[PSP_PATH_SIZE];

			NOTICE_LOG(LOG_Loader, "Module %s is blacklisted or undecryptable - we run it as a program", name);
			strlcpy(path, name, sizeof(path));
			gpu_reinitialize();
			return hleNoLog(load_exec_file(path, 0, error.text, sizeof(error.text)));
		}
		return hleDelayResult(hleLogError(LOG_Loader, error.code, "failed to load: %s", error.text), "module loaded", 500);
	}

	INFO_LOG(LOG_sceModule, "%i=sceKernelLoadModule(name=%s,flag=%08x,%08x)", m->o.uid, name, flags, optionAddr);

	/* Opening and reading the file, then about 1ms plus 30us per KB of loader work, the caller waiting
	 * throughout. The loader part is what a load took on hardware beyond an open and a read of the
	 * same file (pspautotests threads/scheduling/callcosts, from an SD card in a memory stick adapter). */
	usec = __IoOpenDelayUs(name) + __IoReadDelayUs(file_size) + 1000 + file_size / 34;
	return hleDelayResult(hleNoLog(m->o.uid), "module loaded", usec);
}

/* The rest of the calls that load one, from data in memory. */
static u32 load_module_from(const u8 *data, size_t size, u32 flags, u32 option_ptr, const char *filename, const char *call)
{
	const SceKernelLMOption *option = get_lm_option(option_ptr, call);
	load_error_t error;
	module_t *m;

	if (flags)
		WARN_LOG(LOG_Loader, "%s: unsupported flags: %08x", call, flags);

	m = load_module(data, size, option && option->position == PSP_SMEM_High, filename, NULL, &error);
	if (!m)
	{
		/* Some games try to load strange stuff as PARAM.SFO as modules and expect it to fail. */
		if (error.magic == SFO_MAGIC)
			return hleLogError(LOG_Loader, error.code, "Game tried to load an SFO as a module. Go figure? Magic = %08x", error.magic);
		return hleLogError(LOG_Loader, error.code, "failed to load: %s", error.text);
	}
	return hleLogInfo(LOG_sceModule, m->o.uid);
}

/* The id in question here is a file handle.
 * On hardware, from a game's own fd on ms0: or host0: this fails with
 * SCE_KERNEL_ERROR_PROHIBIT_LOADMODULE_DEVICE: the file has to pass a kernel-only ioctl (0x00208001),
 * which a user fd doesn't (it returns ILLEGAL_PERM). sceKernelLoadModule opens the file itself, so it
 * passes. Whether a disc0:/umd0: fd passes is untested, so we let every device through. */
static u32 sceKernelLoadModuleByID(u32 id, u32 flags, u32 lmoptionPtr)
{
	u32 error;
	u32 handle = __IoGetFileHandleFromId(id, &error);
	u32 result;
	s64 pos, size;
	u8 *data;

	if (handle == (u32)-1)
		return hleLogError(LOG_sceModule, error, "couldn't open file");

	pos  = pspfs_tell(handle);
	size = pspfs_seek(handle, 0, FILEMOVE_END) - pos;
	pspfs_seek(handle, (s32)pos, FILEMOVE_BEGIN);
	if (size <= 0 || !(data = (u8 *)malloc((size_t)size)))
		return hleLogError(LOG_sceModule, SCE_KERNEL_ERROR_FILEERR, "nothing to read");
	size   = pspfs_read(handle, data, size, NULL);
	result = load_module_from(data, size > 0 ? (size_t)size : 0, flags, lmoptionPtr, "", "sceKernelLoadModuleByID");
	free(data);
	return result;
}

/* Pretty sure this is a badly brute-forced function name... */
int sceKernelLoadModuleBufferUsbWlan(u32 size, u32 bufPtr, u32 flags, u32 lmoptionPtr)
{
	char filename[64];  /* For dumping only. */

	if (!size || !IsValidRange(bufPtr, size))
		return hleLogError(LOG_sceModule, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "bad buffer");
	snprintf(filename, sizeof(filename), "moduleByPtr_%08x_%d", bufPtr, (int)size);
	return load_module_from(GetPointerUnchecked(bufPtr), size, flags, lmoptionPtr, filename, "sceKernelLoadModuleBufferUsbWlan");
}

static u32 sceKernelLoadModuleDNAS(const char *name, u32 flags)
{
	(void)name;
	(void)flags;
	return hleLogError(LOG_sceModule, 0, "UNIMPL");
}

/* Custom-firmware "SystemControl" (SystemCtrlForKernel) support. Translation-patch loaders like
 * Utawarerumono Portable's run as the game's EBOOT loader and hook module startup through this to
 * patch each module (e.g. the Exillusion engine's JIS table) before it starts. NID and behavior
 * per JPCSP's SystemCtrlForKernel module and its sceKernelLoadModuleDisc commit. */
static u32 sctrlHENSetStartModuleHandler(u32 handlerAddr)
{
	u32 previous = start_module_handler;

	start_module_handler = handlerAddr;
	return hleLogInfo(LOG_sceModule, previous, "handler %08x", handlerAddr);
}

u32 sceKernelStartModule(u32 moduleId, u32 argsize, u32 argAddr, u32 returnValueAddr, u32 optionAddr)
{
	const SceKernelSMOption *option;
	bool has_thread;
	module_t *m;
	u32 error;
	int result = get_sm_option(optionAddr, &option);

	if (result < 0)
		return hleLogError(LOG_sceModule, result, "bad option");

	if (!(m = get_module(moduleId, &error)))
		return hleLogWarning(LOG_sceModule, error, "error %08x", error);
	if (m->is_fake)
	{
		if (returnValueAddr)
			WriteOrException_U32(0, returnValueAddr);
		return hleLogInfo(LOG_sceModule, moduleId, "Faked module");
	}
	/* TODO: Maybe should be SCE_KERNEL_ERROR_ALREADY_STARTED, but I get SCE_KERNEL_ERROR_ERROR.
	 * But I also get crashes... */
	if (m->nm.status == MODULE_STATUS_STARTED)
		return hleLogError(LOG_sceModule, SCE_KERNEL_ERROR_ERROR);

	result = start_module(m, argsize, argAddr, option, &has_thread);
	if (has_thread)
		wait_for_module(m, MODULE_STATUS_STARTING, returnValueAddr, "started module");
	return hleLogInfo(LOG_sceModule, result, "'%.28s'", m->nm.name);
}

static u32 sceKernelStopModule(u32 moduleId, u32 argSize, u32 argAddr, u32 returnValueAddr, u32 optionAddr)
{
	const SceKernelSMOption *option;
	module_t *m;
	u32 error, stop_func;
	int result = get_sm_option(optionAddr, &option);

	if (result < 0)
		return hleLogError(LOG_sceModule, result, "bad option");

	/* TODO: In a lot of cases (even for errors), this should resched.  Needs testing. */

	if (!(m = get_module(moduleId, &error)))
		return hleLogError(LOG_sceModule, error, "invalid module id");

	if (m->is_fake)
	{
		if (returnValueAddr)
			WriteOrException_U32(0, returnValueAddr);
		return hleLogInfo(LOG_sceModule, 0, "faking");
	}
	if (m->nm.status != MODULE_STATUS_STARTED)
		return hleLogError(LOG_sceModule, SCE_KERNEL_ERROR_ALREADY_STOPPED, "already stopped");

	stop_func = m->nm.module_stop_func;
	if (IsValid4AlignedAddress(stop_func))
	{
		result = start_module_thread(m, stop_func, &m->nm.stop_thread, option, argSize, argAddr);
		if (result < 0)
			return hleLogError(LOG_sceModule, result, "couldn't create stop thread");
		wait_for_module(m, MODULE_STATUS_STOPPING, returnValueAddr, "stopped module");
		return hleLogDebug(LOG_sceModule, 0);
	}

	m->nm.status = MODULE_STATUS_STOPPED;
	if (stop_func)
		return hleLogError(LOG_sceModule, 0, "bad stop func address %08x", stop_func);
	return hleLogInfo(LOG_sceModule, 0, "no stop func, skipping");
}

static u32 sceKernelUnloadModule(u32 moduleId)
{
	u32 error;
	module_t *m = get_module(moduleId, &error);

	if (!m)
		return hleDelayResult(hleLogError(LOG_sceModule, error), "module unloaded", 150);

	unload_module(m);
	/* About 400us of work that better threads can preempt, and worse ones don't get in on
	 * (tests/threads/scheduling/syscallkinds). */
	return __KernelBusyDelayResult(hleLogDebug(LOG_sceModule, moduleId), (int)US_TO_CYCLES(400), "module unloaded");
}

static u32 stop_unload_self(u32 exitCode, u32 argSize, u32 argp, u32 statusAddr, u32 optionAddr)
{
	const SceKernelSMOption *option;
	module_t *m;
	u32 error, stop_func;
	int result = get_sm_option(optionAddr, &option);

	if (result < 0)
		return hleLogError(LOG_sceModule, result, "bad option");
	if (!loaded || !loaded->next)
		return hleLogError(LOG_sceModule, 0, "UNIMPL: game has likely crashed");

	/* TODO: In a lot of cases (even for errors), this should resched.  Needs testing. */

	if (!(m = get_module(__KernelGetCurThreadModuleId(), &error)))
		return hleLogError(LOG_sceModule, error, "invalid module id");

	stop_func = m->nm.module_stop_func;
	if (IsValid4AlignedAddress(stop_func))
	{
		result = start_module_thread(m, stop_func, &m->nm.stop_thread, option, argSize, argp);
		if (result < 0)
			return hleLogError(LOG_sceModule, result, "couldn't create stop thread");
		wait_for_module(m, MODULE_STATUS_UNLOADING, statusAddr, "unloadstopped module");
		return hleLogDebug(LOG_sceModule, 0);
	}

	if (stop_func)
		ERROR_LOG(LOG_sceModule, "Bad stop func address %08x", stop_func);
	hle_push_call("ThreadManForKernel", "sceKernelExitDeleteThread");
	sceKernelExitDeleteThread(exitCode);
	unload_module(m);
	return hleNoLog(0);
}

static u32 sceKernelSelfStopUnloadModule(u32 exitCode, u32 argSize, u32 argp)
{
	/* Used in Tom Clancy's Splinter Cell Essentials, Ghost in the Shell Stand Alone Complex */
	return stop_unload_self(exitCode, argSize, argp, 0, 0);
}

static u32 sceKernelStopUnloadSelfModuleWithStatus(u32 exitCode, u32 argSize, u32 argp, u32 statusAddr, u32 optionAddr)
{
	return stop_unload_self(exitCode, argSize, argp, statusAddr, optionAddr);
}

/* The program's thread goes on once all plugins have started. */
static void plugin_started(const module_t *plugin)
{
	const SceUID thread = plugin->plugin_waiting_thread;
	SceUID waiting_id;
	module_t *waiting;
	int i;

	if (!thread || !__KernelGetThreadModuleId(thread, &waiting_id) || !wait_verify(thread, WAITTYPE_PLUGIN, waiting_id) ||
			!(waiting = find_module(waiting_id)))
		return;

	i = uid_list_find(&waiting->starting_plugins, plugin->o.uid);
	if (i >= 0)
		uid_list_remove_at(&waiting->starting_plugins, i);
	if (waiting->starting_plugins.count)
		INFO_LOG(LOG_sceModule, "LoadExec thread %d still waiting for %d plugin(s)", thread, waiting->starting_plugins.count);
	else
	{
		INFO_LOG(LOG_sceModule, "Resuming LoadExec thread %d", thread);
		__KernelResumeThreadFromWait(thread, 0);
	}
}

void __KernelReturnFromModuleFunc(void)
{
	SceUID thread, module_id;
	module_t *m;
	int status, i;

	/* Return from the thread as normal. */
	hleSkipDeadbeef();
	__KernelReturnFromThread();

	module_id = __KernelGetCurThreadModuleId();
	thread    = __KernelGetCurThread();
	status    = __KernelGetThreadExitStatus(thread);
	if (status < 0)
		ERROR_LOG(LOG_sceModule, "Thread %d of module %d ended with %08x", thread, module_id, status);
	/* What else should happen with the exit status? */

	/* Reschedule immediately (to leave the thread) and delete it and its stack. */
	__KernelReSchedule("returned from module");
	hle_push_call("ThreadManForKernel", "sceKernelDeleteThread");
	sceKernelDeleteThread(thread);

	if (!(m = find_module(module_id)))
	{
		ERROR_LOG(LOG_sceModule, "Returned from deleted module start/stop func");
		hleNoLogVoid();
		return;
	}

	/* We can't be starting and stopping at the same time, so no need to differentiate. */
	if (m->nm.status == MODULE_STATUS_STARTING)
		m->nm.status = MODULE_STATUS_STARTED;
	if (m->nm.status == MODULE_STATUS_STOPPING)
		m->nm.status = MODULE_STATUS_STOPPED;
	for (i = 0; i < m->waiting.count; i++)
	{
		const waiting_thread_t *waiting = &LIST(waiting_thread_t, m->waiting)[i];

		/* Still waiting? */
		if (!wait_verify(waiting->threadID, WAITTYPE_MODULE, module_id))
			continue;
		if (m->nm.status == MODULE_STATUS_UNLOADING)
		{
			/* TODO: Maybe should maintain the exitCode? */
			hle_push_call("ThreadManForKernel", "sceKernelTerminateDeleteThread");
			sceKernelTerminateDeleteThread(waiting->threadID);
			continue;
		}
		if (waiting->statusPtr)
			WriteOrException_U32(status, waiting->statusPtr);
		__KernelResumeThreadFromWait(waiting->threadID, m->nm.status == MODULE_STATUS_STARTED ? module_id : 0);
	}
	m->waiting.count = 0;

	plugin_started(m);

	/* TODO: Delete the waiting thread? */
	if (m->nm.status == MODULE_STATUS_UNLOADING)
		unload_module(m);
	hleNoLogVoid();
}

static const module_t *module_at(u32 address)
{
	KernelObject *o = NULL;

	while ((o = kernel_object_next(o, &kernel_module_type)))
	{
		const module_t *m = (const module_t *)o;

		if (m->memory && m->memory <= address && m->memory + m->memory_size > address)
			return m;
	}
	return NULL;
}

/* ModuleMgrForUser_D2FBC957. Looks up the gp value of whichever module contains an address, which
 * is how a library that is handed function pointers from another module can call them: MIPS code
 * needs the callee's gp in place. libmp4.prx uses it on the three callbacks it is given.
 * Named after what it does; the official name isn't known. */
static u32 sceKernelGetModuleGPByAddress(u32 addr, u32 gpPtr)
{
	const module_t *m;

	if (!IsValidRange(gpPtr, 4))
		return hleLogError(LOG_sceModule, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "bad gp pointer");
	if (!(m = module_at(addr)))
		return hleLogError(LOG_sceModule, SCE_KERNEL_ERROR_UNKNOWN_MODULE, "no module at %08x", addr);
	WriteUnchecked_U32(m->nm.gp_value, gpPtr);
	return hleLogDebug(LOG_sceModule, 0, "gp=%08x", m->nm.gp_value);
}

static u32 sceKernelGetModuleIdByAddress(u32 moduleAddr)
{
	const module_t *m = module_at(moduleAddr);

	if (!m)
		return hleLogError(LOG_sceModule, SCE_KERNEL_ERROR_UNKNOWN_MODULE, "module not found at address");
	return hleLogDebug(LOG_sceModule, m->o.uid);
}

static u32 sceKernelGetModuleId(void)
{
	return hleLogDebug(LOG_sceModule, __KernelGetCurThreadModuleId());
}

u32 sceKernelFindModuleByUID(u32 uid)
{
	const module_t *m = find_module(uid);

	if (!m || m->is_fake)
		return hleLogError(LOG_sceModule, 0, "Module Not Found or Fake");
	return hleLogInfo(LOG_sceModule, m->native);
}

u32 sceKernelFindModuleByName(const char *name)
{
	const module_t *m;

	for (m = name ? loaded : NULL; m; m = m->next)
		if (!strcmp(name, m->nm.name))
		{
			if (m->is_fake)
				return hleDelayResult(hleLogWarning(LOG_sceModule, 0, "Module Fake"), "Module Fake", 1000 * 1000);
			return hleLogInfo(LOG_sceModule, m->native);
		}
	return hleLogWarning(LOG_sceModule, 0, "Module Not Found");
}

/* Looks up an already-loaded module by the name in its module info, returning its uid. */
static u32 sceKernelSearchModuleByName(const char *name)
{
	const module_t *m;

	if (!name)
		return hleLogError(LOG_Loader, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "null name");
	for (m = loaded; m; m = m->next)
		if (!strncmp(m->nm.name, name, sizeof(m->nm.name)))
			return hleLogInfo(LOG_Loader, m->o.uid);
	return hleLogWarning(LOG_Loader, SCE_KERNEL_ERROR_UNKNOWN_MODULE, "module '%s' not found", name);
}

static u32 sceKernelQueryModuleInfo(u32 uid, u32 infoAddr)
{
	u32 error;
	const module_t *m = get_module(uid, &error);
	const NativeModule *nm;
	module_info_t *info;

	if (!m)
		return hleLogError(LOG_sceModule, error, "invalid module id");
	if (!IsValidRange(infoAddr, MODULE_INFO_MIN_SIZE))
		return hleLogError(LOG_sceModule, -1, "bad infoAddr");

	nm   = &m->nm;
	info = (module_info_t *)GetPointerWriteUnchecked(infoAddr);
	memcpy(info->segmentaddr, nm->segmentaddr, sizeof(info->segmentaddr));
	memcpy(info->segmentsize, nm->segmentsize, sizeof(info->segmentsize));
	info->nsegment   = nm->nsegment;
	info->entry_addr = nm->entry_addr;
	info->gp_value   = nm->gp_value;
	info->text_addr  = nm->text_addr;
	info->text_size  = nm->text_size;
	info->data_size  = nm->data_size;
	info->bss_size   = nm->bss_size;

	/* Even if it's bigger, if it's not exactly 96, skip this extra data.
	 * Even if it's 0, the above are all written though. */
	if (info->size == sizeof(*info) && IsValidRange(infoAddr, sizeof(*info)))
	{
		info->attribute  = nm->attribute;
		info->version[0] = nm->version[0];
		info->version[1] = nm->version[1];
		memcpy(info->name, nm->name, sizeof(info->name));
	}

	return hleLogDebug(LOG_sceModule, 0);
}

static u32 sceKernelGetModuleIdList(u32 resultBuffer, u32 resultBufferSize, u32 idCountAddr)
{
	const module_t *m;
	u32 offset = 0;
	int count  = 0;
	size_t i;

	for (m = loaded; m; m = m->next)
	{
		/* Actually, should we return fake modules too? They wouldn't be fake on the real hardware. Not like any games use this function though. */
		if (m->is_fake)
		{
			for (i = 0; i < ARRAY_SIZE(lie_about_success); i++)
				if (!strcmp(lie_about_success[i].name, m->nm.name))
					break;
			if (i == ARRAY_SIZE(lie_about_success))
				continue;
		}
		if (offset < resultBufferSize)
		{
			WriteOrException_U32(m->o.uid, resultBuffer + offset);
			offset += 4;
		}
		count++;
	}
	WriteOrException_U32(count, idCountAddr);

	return hleLogWarning(LOG_sceModule, 0, "UNTESTED");
}

bool DescribeModuleAddress(u32 address, char *buffer, size_t bufferSize)
{
	const module_t *m;
	u32 i;

	for (m = loaded; m; m = m->next)
	{
		const NativeModule *nm = &m->nm;
		const u32 data         = module_data_addr(m);
		const u32 bss          = module_bss_addr(m);

		if (address >= nm->text_addr && address - nm->text_addr < nm->text_size)
			snprintf(buffer, bufferSize, "%.28s.text+%x", nm->name, address - nm->text_addr);
		else if (address >= data && address - data < nm->data_size)
			snprintf(buffer, bufferSize, "%.28s.data+%x", nm->name, address - data);
		else if (address >= bss && address - bss < nm->bss_size)
			snprintf(buffer, bufferSize, "%.28s.bss+%x", nm->name, address - bss);
		else
		{
			for (i = 0; i < nm->nsegment && i < 4; i++)
				if (address >= nm->segmentaddr[i] && address - nm->segmentaddr[i] < nm->segmentsize[i])
					break;
			if (i >= nm->nsegment || i >= 4)
				continue;
			snprintf(buffer, bufferSize, "%.28s.seg%u+%x", nm->name, i, address - nm->segmentaddr[i]);
		}
		return true;
	}
	return false;
}

HLE_WRAP3(HLE_RET, sceKernelLoadModule, S, N, N)
HLE_WRAP3(HLE_RET, sceKernelLoadModuleByID, N, N, N)
HLE_WRAP5(HLE_RET, sceKernelStartModule, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceKernelSelfStopUnloadModule, N, N, N)
HLE_WRAP5(HLE_RET, sceKernelStopModule, N, N, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelUnloadModule, N)
HLE_WRAP4(HLE_RET, sceKernelLoadModuleBufferUsbWlan, N, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelQueryModuleInfo, N, N)
HLE_WRAP1(HLE_RET, sceKernelGetModuleIdByAddress, N)
HLE_WRAP0(HLE_RET, sceKernelGetModuleId)
HLE_WRAP5(HLE_RET, sceKernelStopUnloadSelfModuleWithStatus, N, N, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelLoadModuleDNAS, S, N)
HLE_WRAP3(HLE_RET, sceKernelGetModuleIdList, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelGetModuleGPByAddress, N, N)
HLE_WRAP1(HLE_RET, sceKernelSearchModuleByName, S)
HLE_WRAP1(HLE_RET, sctrlHENSetStartModuleHandler, N)

static const HLEFunction ModuleMgrForUser[] =
{
	{ 0x977DE386, &Wrap_sceKernelLoadModule, "sceKernelLoadModule", 'x', "sxx" },
	{ 0xB7F46618, &Wrap_sceKernelLoadModuleByID, "sceKernelLoadModuleByID", 'x', "xxx" },
	{ 0x50F0C1EC, &Wrap_sceKernelStartModule, "sceKernelStartModule", 'v', "xxxxx", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0xD675EBB8, &Wrap_sceKernelSelfStopUnloadModule, "sceKernelSelfStopUnloadModule", 'x', "xxx" },
	{ 0xD1FF982A, &Wrap_sceKernelStopModule, "sceKernelStopModule", 'x', "xxxxx", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0x2E0911AA, &Wrap_sceKernelUnloadModule, "sceKernelUnloadModule", 'x', "x" },
	{ 0x710F61B5, NULL, "sceKernelLoadModuleMs", '?', "" },
	{ 0xF9275D98, &Wrap_sceKernelLoadModuleBufferUsbWlan, "sceKernelLoadModuleBufferUsbWlan", 'i', "xxxx" }, /* ?? */
	{ 0xCC1D3699, NULL, "sceKernelStopUnloadSelfModule", '?', "" },
	{ 0x748CBED9, &Wrap_sceKernelQueryModuleInfo, "sceKernelQueryModuleInfo", 'x', "xx" },
	{ 0xD8B73127, &Wrap_sceKernelGetModuleIdByAddress, "sceKernelGetModuleIdByAddress", 'x', "x" },
	{ 0xF0A26395, &Wrap_sceKernelGetModuleId, "sceKernelGetModuleId", 'x', "" },
	{ 0x8F2DF740, &Wrap_sceKernelStopUnloadSelfModuleWithStatus, "sceKernelStopUnloadSelfModuleWithStatus", 'x', "xxxxx" },
	{ 0xFEF27DC1, &Wrap_sceKernelLoadModuleDNAS, "sceKernelLoadModuleDNAS", 'x', "sx" },
	{ 0x644395E2, &Wrap_sceKernelGetModuleIdList, "sceKernelGetModuleIdList", 'x', "xxx" },
	{ 0xF2D8D1B4, &Wrap_sceKernelLoadModule, "sceKernelLoadModuleNpDrm", 'x', "sxx" },
	{ 0xE4C4211C, NULL, "sceKernelLoadModuleWithBlockOffset", '?', "" },
	{ 0xFBE27467, NULL, "sceKernelLoadModuleByIDWithBlockOffset", '?', "" },
	{ 0xD2FBC957, &Wrap_sceKernelGetModuleGPByAddress, "sceKernelGetModuleGPByAddress", 'x', "xx" }
};

static const HLEFunction ModuleMgrForKernel[] =
{
	{ 0x50F0C1EC, &Wrap_sceKernelStartModule, "sceKernelStartModule", 'v', "xxxxx", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED | HLE_KERNEL_SYSCALL },
	{ 0x977DE386, &Wrap_sceKernelLoadModule, "sceKernelLoadModule", 'x', "sxx", HLE_KERNEL_SYSCALL },
	{ 0xA1A78C58, &Wrap_sceKernelLoadModule, "sceKernelLoadModuleForLoadExecVSHDisc", 'x', "sxx", HLE_KERNEL_SYSCALL }, /* fix for tiger x dragon */
	{ 0xCC1D3699, &Wrap_sceKernelSelfStopUnloadModule, "sceKernelStopUnloadSelfModule", 'x', "xxx", HLE_KERNEL_SYSCALL }, /* used in Dissidia final fantasy chinese patch */
	{ 0xD1FF982A, &Wrap_sceKernelStopModule, "sceKernelStopModule", 'x', "xxxxx", HLE_KERNEL_SYSCALL | HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED }, /* used in Dissidia final fantasy chinese patch */
	{ 0x748CBED9, &Wrap_sceKernelQueryModuleInfo, "sceKernelQueryModuleInfo", 'x', "xx", HLE_KERNEL_SYSCALL },
	{ 0x644395E2, &Wrap_sceKernelGetModuleIdList, "sceKernelGetModuleIdList", 'x', "xxx", HLE_KERNEL_SYSCALL },
	{ 0x2E0911AA, &Wrap_sceKernelUnloadModule, "sceKernelUnloadModule", 'x', "x", HLE_KERNEL_SYSCALL },
	{ 0xD675EBB8, &Wrap_sceKernelSelfStopUnloadModule, "sceKernelSelfStopUnloadModule", 'x', "xxx", HLE_KERNEL_SYSCALL },
	{ 0xD5DDAB1F, &Wrap_sceKernelLoadModule, "sceKernelLoadModuleVSH", 'x', "sxx", HLE_KERNEL_SYSCALL },
	{ 0xD86DD11B, &Wrap_sceKernelSearchModuleByName, "sceKernelSearchModuleByName", 'x', "s", HLE_KERNEL_SYSCALL },
	/* The 1.x NID for sceKernelLoadModuleVSH - same function. */
	/* This is how the VSH loads its own plugins. */
	{ 0xA4370E7C, &Wrap_sceKernelLoadModule, "sceKernelLoadModuleVSH", 'x', "sxx", HLE_KERNEL_SYSCALL },
	/* And the 5.x NID for it. */
	{ 0xCCDE84A8, &Wrap_sceKernelLoadModule, "sceKernelLoadModuleVSH", 'x', "sxx", HLE_KERNEL_SYSCALL },
	/* And the four remaining NIDs it has had. */
	{ 0xFE586962, &Wrap_sceKernelLoadModule, "sceKernelLoadModuleVSH", 'x', "sxx", HLE_KERNEL_SYSCALL },
	{ 0x329C89DB, &Wrap_sceKernelLoadModule, "sceKernelLoadModuleVSH", 'x', "sxx", HLE_KERNEL_SYSCALL },
	{ 0x8909A807, &Wrap_sceKernelLoadModule, "sceKernelLoadModuleVSH", 'x', "sxx", HLE_KERNEL_SYSCALL },
	{ 0xBDFEEC4F, &Wrap_sceKernelLoadModule, "sceKernelLoadModuleVSH", 'x', "sxx", HLE_KERNEL_SYSCALL }
};

static const HLEFunction SystemCtrlForKernel[] =
{
	{ 0x1C90BECB, &Wrap_sctrlHENSetStartModuleHandler, "sctrlHENSetStartModuleHandler", 'x', "x", HLE_KERNEL_SYSCALL }
};

void Register_ModuleMgrForUser(void)
{
	RegisterHLEModule("ModuleMgrForUser", ARRAY_SIZE(ModuleMgrForUser), ModuleMgrForUser);
}

void Register_ModuleMgrForKernel(void)
{
	RegisterHLEModule("ModuleMgrForKernel", ARRAY_SIZE(ModuleMgrForKernel), ModuleMgrForKernel);
}

void Register_SystemCtrlForKernel(void)
{
	RegisterHLEModule("SystemCtrlForKernel", ARRAY_SIZE(SystemCtrlForKernel), SystemCtrlForKernel);
}
