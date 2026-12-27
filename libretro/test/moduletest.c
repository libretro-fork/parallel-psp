/* Modules that are put together here, broken ones too: what they import and export finds each other, and
 * nothing outside of them is read. And the texts that the kernel makes of a guest's format and arguments, and
 * INI files. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Data/Format/IniRead.h"
#include "Common/File/HostFile.h"
#include "Common/LogC.h"
#include "Core/ConfigC.h"
#include "Core/CoreC.h"
#include "Core/CoreTimingC.h"
#include "Core/ELF/PSPElfTypes.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/Plugins.h"
#include "Core/HLE/sceIo.h"
#include "Core/HLE/sceKernel.h"
#include "Core/HLE/sceKernelModule.h"
#include "Core/HLE/sceKernelThread.h"
#include "GPU/GPUC.h"

#include "statestub.h"

static int failures;

#define CHECK(what) \
   do { if (!(what)) { printf("moduletest: line %d: %s\n", __LINE__, #what); failures++; } } while (0)

/* The rest of the core. */

static MIPSState cpu;
MIPSState *currentMIPS = &cpu;
static u32 pc;
void mips_set_pc(u32 address) { pc = address; }
void mips_invalidate_icache(u32 address, u32 length) { (void)address; (void)length; }
u32 mips_instruction_at(u32 address, bool original) { (void)original; return ReadUnchecked_U32(address); }
void mips_functions_reset(void) {}
static u32 scanned_from, scanned_to;
void mips_functions_scan(u32 from, u32 to) { scanned_from = from; scanned_to = to; }
void mips_functions_forget(u32 from, u32 to) { (void)from; (void)to; }
void mips_functions_replace(void) {}
void Replacement_Init(void) {}
void Replacement_Shutdown(void) {}
retro_atomic_int_t coreState;
void Core_Stop(void) {}
int CPU_HZ = 222000000;

/* In the middle of host memory, so that the sanitizer sees what is read past its end. */
u8 *g_memBase;
u32 g_MemorySize = 0x02000000;
u32 g_UserPartitionSize;
u32 g_ppgeAtlasFakeSize;
retro_atomic_int_t g_videoMemoryPending;
bool ResolveVideoMemory(u32 address, u32 size) { (void)address; (void)size; return true; }
void WriteOrException_U32(u32 data, u32 address) { WriteUnchecked_U32(data, address); }
u8 *GetPointerWriteRangeOrException(u32 address, u32 size) { return IsValidRange(address, size) ? GetPointerWriteUnchecked(address) : NULL; }

BlockAllocator userMemory     = BLOCK_ALLOC_INIT(0x100);
BlockAllocator kernelMemory   = BLOCK_ALLOC_INIT(0x100);
BlockAllocator volatileMemory = BLOCK_ALLOC_INIT(0x100);

static bool log_enabled;
bool *g_bLogEnabledSetting = &log_enabled;
retro_atomic_int_t g_log[LOG_NUMBER_OF_LOGS];
void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }
void osd_message(const char *text, const char *detail) { (void)text; (void)detail; }
void osd_message_about(const char *text, const char *what) { (void)text; (void)what; }
const char *translate_system(const char *text) { return text; }

int config_psp_model(void) { return PSP_MODEL_SLIM; }
int config_dump_types(void) { return 0; }
bool config_dump_dir(char *out, size_t size) { (void)out; (void)size; return false; }
void psp_disc_id(char *out, size_t size) { (void)size; strcpy(out, "TEST00000"); }
static const char *plugins_dir;
static bool plugins_enabled = true;
bool config_plugins_dir(char *out, size_t size) { strncpy(out, plugins_dir, size); return true; }
bool config_load_plugins(void) { return true; }
bool config_enable_plugins(void) { return plugins_enabled; }
const char *config_language_code(void) { return "en_US"; }

void hleLeave(void) {}
void hleSkipDeadbeef(void) {}
void hle_push_call(const char *module, const char *func) { (void)module; (void)func; }
u32 hle_log(int type, int level, const char *file, int line, u32 res, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; return res; }
u32 hle_delay_result(u32 result, const char *reason, int usec) { (void)reason; (void)usec; return result; }
void HLEInit(void) {}
void HLEShutdown(void) {}
void HLECheckModuleAvailability(void) {}
int mips_action_register(const mips_action_type_t *type) { (void)type; return 1; }
void mips_action_restore(int id, const mips_action_type_t *type) { (void)id; (void)type; }

/* The core has one library, with one function. */
#define OUR_NID 0x11111111
#define OUR_OP  0x0000000C
#define BAD_OP  0x03FFFFCC
static const HLEFunction ours[] = { { OUR_NID, NULL, "ours", 'x', "", 0, 0 } };
const HLEFunction *hle_find_import(const char *library, u32 nid, bool *is_ours, u32 *op)
{
   *is_ours = !strcmp(library, "sceOurs");
   *op      = OUR_OP;
   return *is_ours && nid == OUR_NID ? ours : NULL;
}
bool hle_replaces_module(const char *name, bool *disabled) { *disabled = false; return !strcmp(name, "sceOurs_Library"); }
void hle_write_stub(u32 address, u32 op, u32 next) { WriteUnchecked_U32(op, address); WriteUnchecked_U32(next, address + 4); }
void hle_write_missing_stub(u32 address) { hle_write_stub(address, MIPS_MAKE_JR_RA(), BAD_OP); }

static const HLEFunction *tables[4];
static int table_sizes[4], table_count;
void RegisterHLEModule(const char *name, int count, const HLEFunction *table)
{
   (void)name;
   tables[table_count]        = table;
   table_sizes[table_count++] = count;
}
static u32 call(const char *name, u32 a, u32 b, u32 c, u32 d)
{
   int t, i;

   cpu.r[MIPS_REG_A0] = a;
   cpu.r[MIPS_REG_A1] = b;
   cpu.r[MIPS_REG_A2] = c;
   cpu.r[MIPS_REG_A3] = d;
   for (t = 0; t < table_count; t++)
      for (i = 0; i < table_sizes[t]; i++)
         if (tables[t][i].func && !strcmp(tables[t][i].name, name))
         {
            tables[t][i].func();
            return cpu.r[MIPS_REG_V0];
         }
   printf("moduletest: no %s\n", name);
   failures++;
   return 0;
}

bool __KernelIsRunning(void) { return false; }
void __KernelInit(void) {}
void __KernelShutdown(void) {}
int sceKernelGetCompiledSdkVersion(void) { return 0x06060010; }
static int thread_stack;
SceUID __KernelCreateThread(const char *name, SceUID module, u32 entry, u32 prio, int stacksize, u32 attr, u32 option, bool kernel, int *busy, BlockAllocator *stack)
{
   (void)name; (void)module; (void)entry; (void)prio; (void)attr; (void)option; (void)kernel; (void)busy; (void)stack;
   thread_stack = stacksize;
   return 0x7000;
}
SceUID __KernelSetupRootThread(SceUID module, int args, const char *argp, int prio, int stacksize, int attr) { (void)module; (void)args; (void)argp; (void)prio; (void)stacksize; (void)attr; return 0x7000; }
void __KernelStartIdleThreads(SceUID module) { (void)module; }
int __KernelStartThreadValidate(SceUID thread, int size, u32 args) { (void)thread; (void)size; (void)args; return 0; }
u32 __KernelSetThreadRA(SceUID thread, u32 nid) { (void)thread; (void)nid; return 0; }
u32 __KernelGetThreadReg(SceUID thread, int reg) { (void)thread; (void)reg; return 0; }
void __KernelSetThreadEntry(SceUID thread, u32 entry) { (void)thread; (void)entry; }
bool __KernelGetThreadModuleId(SceUID thread, SceUID *module) { (void)thread; (void)module; return false; }
SceUID __KernelGetCurThreadModuleId(void) { return 0; }
int __KernelGetThreadExitStatus(SceUID thread) { (void)thread; return 0; }
void __KernelReturnFromThread(void) {}
SceUID __KernelGetCurThread(void) { return 1; }
void __KernelWaitCurThread(WaitType type, SceUID id, u32 value, u32 timeout, bool callbacks, const char *reason) { (void)type; (void)id; (void)value; (void)timeout; (void)callbacks; (void)reason; }
u32 __KernelResumeThreadFromWait(SceUID id, u32 result) { (void)id; (void)result; return 0; }
void __KernelReSchedule(const char *reason) { (void)reason; }
u32 __KernelBusyDelayResult(u32 result, int cycles, const char *reason) { (void)cycles; (void)reason; return result; }
bool wait_verify(SceUID thread, WaitType type, SceUID object) { (void)thread; (void)type; (void)object; return false; }
int sceKernelDeleteThread(SceUID id) { (void)id; return 0; }
int sceKernelExitDeleteThread(int status) { (void)status; return 0; }
int sceKernelTerminateDeleteThread(SceUID id) { (void)id; return 0; }

void __MpegLoadModule(int version, u32 crc) { (void)version; (void)crc; }
void __PsmfPlayerLoadModule(int version, u32 crc) { (void)version; (void)crc; }
void __AtracNotifyLoadModule(int version, u32 crc, u32 bss, int size) { (void)version; (void)crc; (void)bss; (void)size; }
bool NpDrmDeriveModuleKey(const u8 *header, u8 *key) { (void)header; (void)key; return false; }
u32 __IoGetFileHandleFromId(u32 id, u32 *error) { (void)id; *error = SCE_KERNEL_ERROR_BADF; return (u32)-1; }
int __IoOpenDelayUs(const char *path) { (void)path; return 0; }
int __IoReadDelayUs(int size) { (void)size; return 0; }

/* One file, the program. */
static const void *program;
static size_t program_size;
u8 *pspfs_read_file(const char *path, size_t *size, bool quiet)
{
   u8 *data = program ? (u8 *)malloc(program_size) : NULL;

   (void)path; (void)quiet;
   if (data)
      memcpy(data, program, program_size);
   *size = program_size;
   return data;
}
bool pspfs_exists(const char *path) { (void)path; return false; }
bool pspfs_info(const char *path, PSPFileInfo *info) { (void)path; memset(info, 0, sizeof(*info)); return false; }
u32 pspfs_flags(const char *path) { (void)path; return 0; }
s64 pspfs_read(u32 handle, void *data, s64 size, int *usec) { (void)handle; (void)data; (void)size; (void)usec; return 0; }
s64 pspfs_seek(u32 handle, s32 position, FileMove whence) { (void)handle; (void)position; (void)whence; return 0; }

void gpu_reinitialize(void) {}
void gpu_replay_write_code(u32 address) { (void)address; }
int gpu_replay_run(const char *path) { (void)path; return GPU_REPLAY_DONE; }

#define NO_TYPE(name) const kernel_type_t name = { 0, NULL, 0, NULL, NULL, NULL }
NO_TYPE(kernel_thread_type);
NO_TYPE(kernel_semaphore_type);
NO_TYPE(kernel_event_flag_type);
NO_TYPE(kernel_mbx_type);
NO_TYPE(kernel_vpl_type);
NO_TYPE(kernel_fpl_type);
NO_TYPE(kernel_msg_pipe_type);
NO_TYPE(kernel_callback_type);
NO_TYPE(kernel_thread_event_handler_type);
NO_TYPE(kernel_alarm_type);
NO_TYPE(kernel_vtimer_type);
NO_TYPE(kernel_mutex_type);
NO_TYPE(kernel_lwmutex_type);
NO_TYPE(kernel_tlspl_type);
NO_TYPE(kernel_memory_type);
NO_TYPE(kernel_file_type);
NO_TYPE(kernel_dir_listing_type);
NO_TYPE(kernel_heap_type);

/* A module of one segment, without sections. */

#define FILE_AT   0x09000000  /* where the guest has the file */
#define DATA_AT   0x60        /* of the segment, in it */
#define DATA_SIZE 0x800
#define AT_INFO   0x100       /* and these are in the segment */
#define AT_ENT    0x200
#define AT_NIDS   0x240
#define AT_STUB   0x300
#define AT_IDS    0x340
#define AT_CALLS  0x380
#define AT_VARS   0x400
#define AT_REFS   0x420
#define AT_CODE   0x440
#define AT_VALUE  0x480
#define AT_NAMES  0x500

#define FUNC_NID 0x22222222
#define VAR_NID  0x33333333

typedef struct
{
   u8 bytes[DATA_AT + DATA_SIZE];
} module_file_t;

static u8 *data_of(module_file_t *file) { return file->bytes + DATA_AT; }

static void put(module_file_t *file, u32 at, u32 value) { memcpy(data_of(file) + at, &value, 4); }

/* With exports it has a function and a variable for the others, or else it uses both of them. */
static void make_module(module_file_t *file, const char *name, u32 base, bool exports)
{
   Elf32_Ehdr header;
   Elf32_Phdr segment;
   PspModuleInfo info;

   memset(file, 0, sizeof(*file));
   memset(&header, 0, sizeof(header));
   memcpy(header.e_ident, "\177ELF\1\1\1", 7);
   header.e_type    = ET_EXEC;
   header.e_machine = 8;
   header.e_entry   = base;
   header.e_phoff   = sizeof(header);
   header.e_phnum   = 1;
   memcpy(file->bytes, &header, sizeof(header));

   memset(&segment, 0, sizeof(segment));
   segment.p_type   = PT_LOAD;
   segment.p_offset = DATA_AT;
   segment.p_vaddr  = base;
   segment.p_paddr  = DATA_AT + AT_INFO;
   segment.p_filesz = DATA_SIZE;
   segment.p_memsz  = DATA_SIZE;
   segment.p_flags  = 5;
   memcpy(file->bytes + sizeof(header), &segment, sizeof(segment));

   memset(&info, 0, sizeof(info));
   memcpy(info.name, name, strlen(name));
   info.gp         = base + 0x700;
   info.libent     = base + AT_ENT;
   info.libentend  = base + AT_ENT + (exports ? 16 : 0);
   info.libstub    = base + AT_STUB;
   info.libstubend = base + AT_STUB + (exports ? 0 : 24);
   memcpy(data_of(file) + AT_INFO, &info, sizeof(info));
   strcpy((char *)data_of(file) + AT_NAMES, "sceTest");

   if (exports)
   {
      put(file, AT_ENT, base + AT_NAMES);
      put(file, AT_ENT + 8, 4 | (1 << 8) | (1 << 16));
      put(file, AT_ENT + 12, base + AT_NIDS);
      put(file, AT_NIDS, FUNC_NID);
      put(file, AT_NIDS + 4, VAR_NID);
      put(file, AT_NIDS + 8, base + 0x10);
      put(file, AT_NIDS + 12, base + AT_VALUE);
      return;
   }
   put(file, AT_STUB, base + AT_NAMES);
   put(file, AT_STUB + 8, 6 | (1 << 8) | (1 << 16));
   put(file, AT_STUB + 12, base + AT_IDS);
   put(file, AT_STUB + 16, base + AT_CALLS);
   put(file, AT_STUB + 20, base + AT_VARS);
   put(file, AT_IDS, FUNC_NID);
   put(file, AT_VARS, base + AT_REFS);
   put(file, AT_VARS + 4, VAR_NID);
   put(file, AT_REFS, ((u32)R_MIPS_HI16 << 26) | ((base + AT_CODE) >> 2));
   put(file, AT_REFS + 4, ((u32)R_MIPS_LO16 << 26) | ((base + AT_CODE + 4) >> 2));
   put(file, AT_REFS + 8, ((u32)R_MIPS_32 << 26) | ((base + AT_CODE + 8) >> 2));
   put(file, AT_CODE, MIPS_MAKE_LUI(MIPS_REG_A0, 0));
   put(file, AT_CODE + 4, MIPS_MAKE_ADDIU(MIPS_REG_A0, MIPS_REG_A0, 0));
}

static int load(const void *file, u32 size)
{
   memcpy(GetPointerWriteUnchecked(FILE_AT), file, size);
   return (int)call("sceKernelLoadModuleBufferUsbWlan", size, FILE_AT, 0, 0);
}

static void reset_memory(void)
{
   memset(g_memBase + 0x08000000, 0, g_MemorySize);
   block_alloc_init(&kernelMemory, 0x08000000, 0x00400000);
   block_alloc_init(&volatileMemory, 0x08400000, 0x00400000);
   block_alloc_init(&userMemory, 0x08800000, 0x01800000);
}

/* 0x0890A000 has a low half that counts as negative. */
#define LIBRARY 0x0890A000
#define USER    0x08920000

static void check_linked(bool linked)
{
   const u32 value = LIBRARY + AT_VALUE;

   CHECK(ReadUnchecked_U32(USER + AT_CALLS) == (linked ? (u32)MIPS_MAKE_J(LIBRARY + 0x10) : (u32)MIPS_MAKE_JR_RA()));
   CHECK(ReadUnchecked_U32(USER + AT_CALLS + 4) == (linked ? 0 : BAD_OP));
   CHECK((ReadUnchecked_U32(USER + AT_CODE) & 0xFFFF) == (linked ? (value + 0x8000) >> 16 : 0));
   CHECK((ReadUnchecked_U32(USER + AT_CODE + 4) & 0xFFFF) == (linked ? value & 0xFFFF : 0));
   CHECK(ReadUnchecked_U32(USER + AT_CODE + 8) == (linked ? value : 0));
}

static void test_linking(void)
{
   module_file_t library, user;
   kernel_import_t import;
   char where[64];
   int first, second;

   reset_memory();
   make_module(&library, "TestLibrary", LIBRARY, true);
   make_module(&user, "TestUser", USER, false);

   /* The user before what it uses, */
   second = load(&user, sizeof(user));
   CHECK(second > 0);
   check_linked(false);
   CHECK(kernel_find_import(USER + AT_CALLS, &import) && import.nid == FUNC_NID && !strcmp(import.library, "sceTest") && !strcmp(import.importer, "TestUser"));
   first = load(&library, sizeof(library));
   CHECK(first > 0 && first != second);
   check_linked(true);
   CHECK(kernel_module_is_loaded("TestLibrary"));
   CHECK((int)call("sceKernelGetModuleIdByAddress", LIBRARY + 4, 0, 0, 0) == first);
   CHECK(DescribeModuleAddress(USER + 0x20, where, sizeof(where)) && strstr(where, "TestUser") && strstr(where, "+20"));
   CHECK(!DescribeModuleAddress(0x08A00000, where, sizeof(where)));

   /* a state in between, */
   state_at = 0;
   loading  = false;
   kernel_object_do_state(NULL);
   __KernelModuleDoState(NULL);
   state_size = state_at;
   state_at   = 0;
   loading    = true;
   WriteUnchecked_U32(0, USER + AT_CALLS);
   kernel_object_do_state(NULL);
   __KernelModuleDoState(NULL);
   loading = false;
   CHECK(!state_bad && state_at == state_size);
   check_linked(true);

   /* and without it again. Its memory is there for another. */
   CHECK((int)call("sceKernelUnloadModule", first, 0, 0, 0) == first);
   check_linked(false);
   CHECK(!kernel_module_is_loaded("TestLibrary"));
   CHECK((first = load(&library, sizeof(library))) > 0);
   check_linked(true);

   /* A handler of 0x1000 for a kernel module, 0x40000 for others. */
   call("sceKernelStartModule", first, 0, 0, 0);
   CHECK(thread_stack == 0x40000);

   CHECK(kernel_unload_module(first) && kernel_unload_module(second));
   CHECK(!kernel_unload_module(second));
   CHECK(kernel_object_count() == 0);
}

/* What is ours isn't looked for elsewhere. */
static void test_ours(void)
{
   module_file_t user;
   int id;

   reset_memory();
   make_module(&user, "TestUser", USER, false);
   strcpy((char *)data_of(&user) + AT_NAMES, "sceOurs");
   put(&user, AT_IDS, OUR_NID);
   CHECK((id = load(&user, sizeof(user))) > 0);
   CHECK(ReadUnchecked_U32(USER + AT_CALLS) == MIPS_MAKE_JR_RA() && ReadUnchecked_U32(USER + AT_CALLS + 4) == OUR_OP);
   CHECK(kernel_unload_module(id));

   /* A module of ours that comes with the game gets its memory, and no thread. */
   make_module(&user, "sceOurs_Library", USER, false);
   scanned_to = 0;
   CHECK((id = load(&user, sizeof(user))) > 0);
   CHECK(!scanned_to && !kernel_module_is_loaded("sceOurs_Library"));
   thread_stack = 0;
   call("sceKernelStartModule", id, 0, 0, 0);
   CHECK(!thread_stack);
   CHECK(kernel_unload_module(id));
}

/* Tables that go to the end of memory and past it. */
static void test_broken_tables(void)
{
   const u32 end = 0x08000000 + g_MemorySize;
   module_file_t file;
   PspModuleInfo info;
   u32 i;
   int id;

   reset_memory();
   for (i = 0; i < 8; i++)
   {
      make_module(&file, "Broken", USER, i < 4);
      memcpy(&info, data_of(&file) + AT_INFO, sizeof(info));
      switch (i)
      {
      case 0:  /* nowhere */
         info.libent    = 0x00000010;
         info.libentend = 0xFFFFFFF0;
         break;
      case 1:  /* an entry that is cut off */
         info.libent    = end - 8;
         info.libentend = end;
         WriteUnchecked_U32(0x01010404, end - 8 + 4);
         break;
      case 2:  /* more functions than there is memory */
         put(&file, AT_ENT + 8, 4 | (0xFFFFu << 16));
         put(&file, AT_ENT + 12, end - 64);
         break;
      case 3:  /* a thread's parameters at the very end */
         put(&file, AT_NIDS + 4, 0x0F7C276C);
         put(&file, AT_NIDS + 12, end - 4);
         WriteUnchecked_U32(3, end - 4);
         break;
      case 4:
         info.libstub    = end - 4;
         info.libstubend = end;
         WriteUnchecked_U32(0, end - 4);
         break;
      case 5:
         put(&file, AT_STUB + 8, 6 | (1 << 8) | (0xFFFFu << 16));
         put(&file, AT_STUB + 12, end - 64);
         break;
      case 6:  /* calls that aren't in memory, and variables without an end */
         put(&file, AT_STUB + 16, 0x7FFFFFF0);
         put(&file, AT_VARS, end - 8);
         WriteUnchecked_U32(0xFFFFFFFF, end - 8);
         WriteUnchecked_U32(0xFFFFFFFF, end - 4);
         break;
      case 7:  /* a name without one */
         put(&file, AT_STUB, end - 4);
         WriteUnchecked_U32(0x41414141, end - 4);
         break;
      }
      memcpy(data_of(&file) + AT_INFO, &info, sizeof(info));
      id = load(&file, sizeof(file));
      CHECK(id > 0 && kernel_unload_module(id));
   }
   CHECK((id = (int)call("sceKernelLoadModuleBufferUsbWlan", 0x100, end - 0x10, 0, 0)) < 0);
   CHECK((int)call("sceKernelQueryModuleInfo", 0x1234, USER, 0, 0) < 0);
}

/* A ~PSP file whose header isn't true. */
static void test_broken_prx(void)
{
   u32 header[0x200 / 4];
   u8 *file = (u8 *)header;
   module_file_t elf;
   char error[256];
   u32 value;
   int i;

   reset_memory();
   for (i = 0; i < 5; i++)
   {
      memset(header, 0x5A, sizeof(header));
      memcpy(file, "~PSP", 4);
      memset(file + 0x0A, 0, 28);
      strcpy((char *)file + 0x0A, "Broken");
      /* It says that it's compressed, unpacks to 4 KB and is this long. */
      file[6] = 1;
      value   = 0x1000;
      memcpy(file + 0x28, &value, 4);
      value = i == 0 ? 0x10000 : i == 1 ? 0x20 : i == 2 ? 0x7FFFFFFF : sizeof(header);
      memcpy(file + 0x2C, &value, 4);
      /* What it has then, as if it weren't encrypted: no gzip */
      if (i >= 3)
         memcpy(file + 0x150, "\177ELF", 4);
      if (i == 4)
         file[6] = 0;
      program      = file;
      program_size = sizeof(header);
      CHECK(!kernel_load_exec("broken", error, sizeof(error)) && *error);
   }

   /* The program of a PBP file has to be in it, and can be at an odd place. */
   {
      static u8 pbp[0x200 + sizeof(module_file_t) + 8];

      make_module(&elf, "Program", USER, true);
      memcpy(pbp, "\0PBP\0\0\1\0", 8);
      for (i = 0; i < 8; i++)
      {
         value = i < 7 ? 0x201 : 0x201 + sizeof(elf);
         memcpy(pbp + 8 + i * 4, &value, 4);
      }
      memcpy(pbp + 0x201, &elf, sizeof(elf));
      program      = pbp;
      program_size = 0x201 + sizeof(elf);
      CHECK(kernel_load_exec("good", error, sizeof(error)) && pc == USER);
      program_size -= 8;
      CHECK(!kernel_load_exec("short", error, sizeof(error)));
   }
   program = NULL;
   CHECK(!kernel_load_exec("missing", error, sizeof(error)) && strstr(error, "missing"));
   __KernelModuleShutdown();
   kernel_object_clear();
}

/* Formats */

#define FORMAT_AT 0x08901000
#define TEXT_AT   0x08902000

static const char *format(const char *fmt)
{
   const char *result;

   strcpy((char *)GetPointerWriteUnchecked(FORMAT_AT), fmt);
   result = hle_format(FORMAT_AT, 1, NULL);
   return result ? result : "(none)";
}

static void test_format(void)
{
   const double number = 2.5;
   u32 half[2];
   char expected[160];
   int i;

   memcpy(half, &number, sizeof(half));
   strcpy((char *)GetPointerWriteUnchecked(TEXT_AT), "text");
   cpu.r[MIPS_REG_SP] = 0x08903000;
   for (i = 0; i < 12; i++)
   {
      cpu.r[MIPS_REG_A0 + i] = i < 8 ? (u32)i * 11 : 0;
      WriteUnchecked_U32(100 + i, 0x08903000 + i * 4);
   }

   CHECK(!strcmp(format("plain"), "plain"));
   CHECK(!strcmp(format("100%% of %d"), "100% of 11"));
   CHECK(!strcmp(format("%i %u %x %X %o"), "11 22 21 2C 67"));
   CHECK(!strcmp(format("[%5d|%-5d|%05d|%+d]"), "[   11|22   |00033|+44]"));
   /* Those past the eighth are on the stack. */
   CHECK(!strcmp(format("%d %d %d %d %d %d %d %d %d"), "11 22 33 44 55 66 77 100 101"));

   cpu.r[MIPS_REG_A1] = TEXT_AT;
   CHECK(!strcmp(format("%s!"), "text!"));
   CHECK(!strcmp(format("[%6s]"), "[  text]"));
   CHECK(!strcmp(format("[%-6s]"), "[text  ]"));
   CHECK(!strcmp(format("[%.2s]"), "[te]"));
   cpu.r[MIPS_REG_A1] = 'c';
   CHECK(!strcmp(format("%c"), "c"));
   cpu.r[MIPS_REG_A1] = (u32)-7;
   CHECK(!strcmp(format("%d"), "-7"));
   cpu.r[MIPS_REG_A1] = 4;
   CHECK(!strcmp(format("[%*d]"), "[  22]"));
   cpu.r[MIPS_REG_A1] = (u32)-4;
   CHECK(!strcmp(format("[%*d]"), "[22  ]"));
   cpu.r[MIPS_REG_A1] = 0x80000000;
   CHECK(strlen(format("%*d")) == 400);

   /* 64 bits start at an even register. */
   cpu.r[MIPS_REG_A2] = 0x89ABCDEF;
   cpu.r[MIPS_REG_A3] = 0x01234567;
   CHECK(!strcmp(format("%llx"), "123456789abcdef"));
   cpu.r[MIPS_REG_A2] = half[0];
   cpu.r[MIPS_REG_A3] = half[1];
   CHECK(!strcmp(format("%.2f %d"), "2.50 44"));

   /* Nothing gets written, wherever it says. */
   cpu.r[MIPS_REG_A1] = 0x08904000;
   CHECK(!strcmp(format("ab%nc"), "abc") && !ReadUnchecked_U32(0x08904000));
   CHECK(!strcmp(format("%q"), "%q") && !strcmp(format("%"), "%"));
   cpu.r[MIPS_REG_A1] = 0;
   CHECK(!strcmp(format("%s"), "(none)"));

   /* Longer than what there is at first, and cut off */
   memset(expected, 'x', sizeof(expected));
   expected[sizeof(expected) - 1] = '\0';
   strcpy((char *)GetPointerWriteUnchecked(TEXT_AT), expected);
   cpu.r[MIPS_REG_A1] = cpu.r[MIPS_REG_A2] = cpu.r[MIPS_REG_A3] = TEXT_AT;
   strcpy((char *)GetPointerWriteUnchecked(FORMAT_AT), "%s%s%s");
   CHECK(hle_sprintf(0x08905000, 0, FORMAT_AT, 1) == 159 * 3 && strlen(GetCharPointer(0x08905000)) == 159 * 3);
   CHECK(hle_sprintf(0x08905000, 10, FORMAT_AT, 1) == 159 * 3 && !strcmp(GetCharPointer(0x08905000), "xxxxxxxxx"));
   CHECK(hle_sprintf(0x08000000 + g_MemorySize - 4, 0, FORMAT_AT, 1) == 0);
   /* Over its own argument */
   strcpy((char *)GetPointerWriteUnchecked(TEXT_AT), "a");
   strcpy((char *)GetPointerWriteUnchecked(FORMAT_AT), "%s%s");
   CHECK(hle_sprintf(TEXT_AT, 0, FORMAT_AT, 1) == 2 && !strcmp(GetCharPointer(TEXT_AT), "aa"));
   hle_format_free();
}

static void test_log_args(void)
{
   char text[64];
   char small[8];

   cpu.r[MIPS_REG_A0] = 0x10;
   cpu.r[MIPS_REG_A1] = (u32)-2;
   cpu.r[MIPS_REG_A2] = 0x55;
   cpu.r[MIPS_REG_A3] = 0x66;
   cpu.f[12]          = 0.5f;
   HLEFormatLogArgs(&cpu, text, sizeof(text), "xiX");
   CHECK(!strcmp(text, "00000010, -2, 0000006600000055"));
   HLEFormatLogArgs(&cpu, text, sizeof(text), "fi");
   CHECK(!strcmp(text, "0.500000, 16"));
   HLEFormatLogArgs(&cpu, text, sizeof(text), "s");
   CHECK(!strcmp(text, "(invalid)"));
   HLEFormatLogArgs(&cpu, text, sizeof(text), "");
   CHECK(!*text);
   HLEFormatLogArgs(&cpu, small, sizeof(small), "xxxx");
   CHECK(!strcmp(small, "0000001"));
}

static void test_ini(void)
{
   static const char text[] =
      "\xEF\xBB\xBFtop = 1\r\n"
      "; type = no\n"
      "[Options] # these\r\n"
      "  type = prx  # what it is\r\n"
      "=nothing\n"
      "# name = no\n"
      "name = \"A # name\"\n"
      "hash\\#key = a\\#b\n"
      "memory = 0x20\n"
      "broken\n"
      "[games]\n"
      "ULUS00000 = true\n"
      "type = other\n"
      "[options]\n"
      "late = 1\n"
      "[end";
   char out[32];
   char small[4];

   CHECK(ini_get(text, "", "top", out, sizeof(out)) && !strcmp(out, "1"));
   CHECK(ini_get(text, "options", "TYPE", out, sizeof(out)) && !strcmp(out, "prx"));
   CHECK(ini_get(text, "options", "name", out, sizeof(out)) && !strcmp(out, "A # name"));
   CHECK(ini_get(text, "options", "hash#key", out, sizeof(out)) && !strcmp(out, "a#b"));
   CHECK(ini_get(text, "games", "ulus00000", out, sizeof(out)) && !strcmp(out, "true"));
   CHECK(!ini_get(text, "options", "ULUS00000", out, sizeof(out)) && !*out);
   CHECK(!ini_get(text, "options", "late", out, sizeof(out)));
   CHECK(!ini_get(text, "options", "", out, sizeof(out)));
   CHECK(!ini_get(text, "missing", "type", out, sizeof(out)));
   CHECK(ini_get(text, "options", "name", small, sizeof(small)) && !strcmp(small, "A #"));
   CHECK(ini_get_int(text, "options", "memory") == 32 && ini_get_int(text, "options", "missing") == 0);
}

static void write_plugin(const char *dir, const char *file, const char *text)
{
   char path[512];
   FILE *f;

   snprintf(path, sizeof(path), "%s/%s", plugins_dir, dir);
   host_make_dir(path);
   snprintf(path, sizeof(path), "%s/%s/%s", plugins_dir, dir, file);
   f = fopen(path, "wb");
   CHECK(f);
   if (!f)
      return;
   fputs(text, f);
   fclose(f);
}

static void test_plugins(void)
{
   static const char *const expected[] = { "ms0:/PSP/PLUGINS/a/all.prx", "ms0:/PSP/PLUGINS/a/own.prx", "ms0:/PSP/PLUGINS/a/english.prx", "ms0:/PSP/PLUGINS/B/b.prx" };
   const u32 memory       = g_MemorySize;
   const plugin_t *plugin = NULL;
   int i;

   write_plugin("B", "plugin.ini", "[options]\ntype=prx\nfilename=b.prx\nname=Bee\nversion=1\nmemory=64\n[games]\nALL=true\n");
   write_plugin("a", "plugin.ini", "[options]\ntype=prx\nfilename=own.prx\nversion=1\n[games]\nTEST00000=true\nALL=all.ini\n[lang]\nen_US=lang.ini\n");
   write_plugin("a", "all.ini", "[options]\ntype=prx\nfilename=all.prx\nversion=1\n[lang]\nen_US=plugin.ini\n");
   write_plugin("a", "lang.ini", "[options]\ntype=prx\nfilename=english.prx\nversion=1\n");
   write_plugin("not_here", "plugin.ini", "[options]\ntype=prx\nfilename=x.prx\nversion=1\n[games]\nTEST00000=false\nALL=true\n");
   write_plugin("other_game", "plugin.ini", "[options]\ntype=prx\nfilename=x.prx\nversion=1\n[games]\nTEST00001=true\n");
   write_plugin("no_version", "plugin.ini", "[options]\ntype=prx\nfilename=x.prx\n[games]\nALL=true\n");
   write_plugin("no_type", "plugin.ini", "[options]\nfilename=x.prx\nversion=1\n[games]\nALL=true\n");
   write_plugin("no_ini", "readme.txt", "");
   write_plugin(".hidden", "plugin.ini", "[options]\ntype=prx\nfilename=x.prx\nversion=1\n[games]\nALL=true\n");

   plugins_init();
   for (i = 0; i < (int)ARRAY_SIZE(expected); i++)
   {
      plugin = plugins_next(plugin);
      CHECK(plugin && !strcmp(plugin->path, expected[i]));
      if (!plugin)
         return;
   }
   CHECK(!strcmp(plugin->name, "Bee") && !plugins_next(plugin));
   CHECK(g_MemorySize == 64 << 20);
   plugins_enabled = false;
   CHECK(!plugins_next(NULL));
   plugins_shutdown();
   g_MemorySize = memory;
}

int main(int argc, char **argv)
{
   /* Up to its end and no further */
   u8 *memory = (u8 *)calloc(1, g_MemorySize);

   if (!memory || argc < 2)
      return 1;
   plugins_dir = argv[1];
   g_memBase = memory - 0x08000000;
   Register_ModuleMgrForUser();
   Register_ModuleMgrForKernel();

   test_linking();
   test_ours();
   test_broken_tables();
   test_broken_prx();
   test_format();
   test_log_args();
   test_ini();
   test_plugins();

   block_alloc_shutdown(&userMemory);
   block_alloc_shutdown(&kernelMemory);
   block_alloc_shutdown(&volatileMemory);
   free(memory);
   printf(failures ? "moduletest: %d failures\n" : "moduletest: ok\n", failures);
   return failures != 0;
}
