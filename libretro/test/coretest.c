/* Events, cheats, fonts, functions that are replaced, and the GE's system calls: against save states of
 * all ages, and broken ones. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/File/HostFile.h"
#include "Common/LogC.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/CoreC.h"
#include "Core/CoreTimingC.h"
#include "Core/CwCheat.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/Font/PGF.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/HLE/sceDisplay.h"
#include "Core/HLE/sceGe.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/MIPS/MIPSAnalyst.h"
#include "Core/MIPS/MIPSCode.h"
#include "Core/MemMapC.h"
#include "Core/PSPLoaders.h"
#include "Core/Util/PathC.h"
#include "GPU/GPUC.h"
#include "GPU/ge_constants.h"

#define STATE_BYTES (4 << 20)
#include "statestub.h"

#define RAM 0x08800000

static int failures;

#define CHECK(what) \
   do { if (!(what)) { printf("coretest: line %d: %s\n", __LINE__, #what); failures++; } } while (0)

/* The rest of the core. */

static MIPSState cpu;
MIPSState *currentMIPS = &cpu;
retro_atomic_int_t coreState;
u8 *g_memBase;
u32 g_MemorySize = 0x02000000;
u32 g_UserPartitionSize;
u32 g_ppgeAtlasFakeSize;
retro_atomic_int_t g_videoMemoryPending;
bool ResolveVideoMemory(u32 address, u32 size) { (void)address; (void)size; return true; }
u8 *GetPointerWriteRangeOrException(u32 address, u32 size) { return IsValidRange(address, size) ? GetPointerWriteUnchecked(address) : NULL; }
const u8 *GetPointerRangeOrException(u32 address, u32 size) { return GetPointerWriteRangeOrException(address, size); }
bool IsRAMAddress(u32 address) { return (address & 0x3F000000) == 0x08000000 || (address & 0x3F000000) == 0x09000000; }

static bool log_enabled;
bool *g_bLogEnabledSetting = &log_enabled;
retro_atomic_int_t g_log[LOG_NUMBER_OF_LOGS];
void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }
bool should_log_n_times(const char *identifier, int n) { (void)identifier; (void)n; return false; }
void osd_message(const char *text, const char *detail) { (void)text; (void)detail; }
void hleLeave(void) {}
void hle_push_call(const char *module, const char *func) { (void)module; (void)func; }
u32 hle_log(int type, int level, const char *file, int line, u32 res, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; return res; }
u32 hle_delay_result(u32 result, const char *reason, int usec) { (void)reason; (void)usec; return result; }
void hle_reschedule(const char *reason) { (void)reason; }
void hleEatCycles(int cycles) { (void)cycles; }
void hleCoreTimingForceCheck(void) {}

void __AudioCPUMHzChange(void) {}
u32 __CtrlPeekButtons(void) { return 0x4000; }
static CompatFlags compat;
const CompatFlags *psp_compat_flags(void) { return &compat; }
param_sfo_t game_sfo;
const char *sfo_text(const param_sfo_t *sfo, const char *key) { (void)sfo; (void)key; return "TEST00001"; }
const char *game_id(void) { return "TEST00001"; }
static bool cheats_on;
bool config_cheats(void) { return cheats_on; }
int config_cheat_refresh_ms(void) { return 77; }
bool config_replace_functions(void) { return true; }
static const char *dir;
bool psp_directory(const char *name, char *path, size_t size) { return (size_t)snprintf(path, size, "%s/%s", dir, name) < size; }

void __DisplayWaitForVblanks(const char *reason, int vblanks, bool callbacks) { (void)reason; (void)vblanks; (void)callbacks; }
void mips_set_pc(u32 pc) { cpu.pc = pc; }
void mips_invalidate_icache(u32 address, u32 length) { (void)address; (void)length; }
void mips_invalidate_icache_now(u32 address, u32 length) { (void)address; (void)length; }
u32 mips_instruction_at(u32 address, bool original)
{
   u32 op = ReadUnchecked_U32(address);

   if (original && MIPS_IS_REPLACEMENT(op))
      replaced_instruction(address, &op);
   return op;
}
/* Those the tests have. */
u64 mips_op_flags(u32 op)
{
   switch (op >> 26)
   {
   case 0:
      return op == MIPS_MAKE_JR_RA() ? IS_JUMP | IN_RS | DELAYSLOT : OUT_RD | IN_RS | IN_RT;
   case 2:
      return IS_JUMP | IN_IMM26 | DELAYSLOT;
   case 4:
      return IS_CONDBRANCH | IN_RS | IN_RT | CONDTYPE_EQ | DELAYSLOT;
   case 9:
      return IN_RS | IN_IMM16 | OUT_RT;
   default:
      return 0;
   }
}
const char *func_hash_name(uint64_t hash, uint32_t size)
{
   (void)hash;
   return size == 8 ? "memmove" : size == 12 ? "gow_fps_hack" : size == 16 ? "memset_jak" : NULL;
}

static DisplayList list;
static int gpu_waiters_calls;
static u32 read_back_at, saved_context;
DisplayList *gpu_list(int id) { (void)id; return &list; }
u32 gpu_list_enqueue(u32 address, u32 stall, int base, const struct PspGeListArgs *args, bool head) { (void)address; (void)stall; (void)base; (void)args; (void)head; return 0; }
u32 gpu_list_dequeue(int id) { (void)id; return 0; }
u32 gpu_list_update_stall(int id, u32 stall) { (void)id; (void)stall; return 0; }
int gpu_list_sync(int id, int mode) { (void)id; (void)mode; return 0; }
u32 gpu_draw_sync(int mode) { (void)mode; return 0; }
u32 gpu_continue(void) { return 0; }
u32 gpu_break(int mode) { (void)mode; return 0; }
void gpu_interrupt_start(int id) { (void)id; }
void gpu_interrupt_end(int id) { (void)id; }
void gpu_sync_end(int type, int id, bool woke) { (void)type; (void)id; (void)woke; }
void gpu_synced(void) {}
void gpu_waiters_done(void) { gpu_waiters_calls++; }
bool gpu_busy(void) { return false; }
void gpu_save_context(u32 *context) { saved_context++; memset(context, 0, 2048); }
void gpu_restore_context(const u32 *context) { (void)context; }
bool gpu_get_matrix(int type, u32 *matrix) { (void)type; (void)matrix; return false; }
u32 gpu_get_command(int cmd) { (void)cmd; return 0; }
int gpu_get_stack(int index, u32 stack) { (void)index; (void)stack; return 0; }
u32 gpu_set_address_translation(u32 value) { (void)value; return 0; }
void gpu_process_lists(void) {}
void gpu_flush(void) {}
void gpu_memory_written(u32 address, int size) { (void)address; (void)size; }
void gpu_memory_changed(u32 address, int size) { (void)address; (void)size; }
void gpu_texture_rewritten(u32 address, int size) { (void)address; (void)size; }
bool gpu_memory_copy(u32 dest, u32 src, int size) { (void)dest; (void)src; (void)size; return false; }
bool gpu_memory_set(u32 dest, u8 value, int size) { (void)dest; (void)value; (void)size; return false; }
void gpu_notify_video_copy(u32 dest, u32 src, int size) { (void)dest; (void)src; (void)size; }
void gpu_read_back(u32 address, int size) { (void)size; read_back_at = address; }
void gpu_copy_onto_itself(u32 address, int size, bool depth) { (void)address; (void)size; (void)depth; }
void gpu_write_color(u32 address, int size) { (void)address; (void)size; }
void gpu_write_stencil(u32 address, int size) { (void)address; (void)size; }

bool __IsInInterrupt(void) { return false; }
int __TriggerInterrupt(int type, PSPInterrupt intno, int subintr) { (void)type; (void)intno; (void)subintr; return 0; }
int __CancelRaisedInterrupts(PSPInterrupt intno) { (void)intno; return 0; }
void __RegisterIntrHandler(PSPInterrupt intno, const intr_ops_t *ops) { (void)intno; (void)ops; }
const SubIntrHandler *__GetSubIntrHandler(PSPInterrupt intno, int subintr) { (void)intno; (void)subintr; return NULL; }
static int handlers;
u32 sceKernelRegisterSubIntrHandler(u32 intno, u32 subintr, u32 handler, u32 arg) { (void)intno; (void)subintr; (void)handler; (void)arg; handlers++; return 0; }
u32 sceKernelReleaseSubIntrHandler(u32 intno, u32 subintr) { (void)intno; (void)subintr; handlers--; return 0; }
u32 sceKernelEnableSubIntr(u32 intno, u32 subintr) { (void)intno; (void)subintr; return 0; }
int sceKernelGetCompiledSdkVersion(void) { return 0x06060010; }
bool __KernelIsDispatchEnabled(void) { return true; }
SceUID __KernelGetCurThread(void) { return 1; }
void __KernelWaitCurThread(WaitType type, SceUID id, u32 value, u32 timeout, bool callbacks, const char *reason) { (void)type; (void)id; (void)value; (void)timeout; (void)callbacks; (void)reason; }
bool wait_finish(SceUID thread, WaitType type, SceUID object, int result) { (void)thread; (void)type; (void)object; (void)result; return true; }

static const HLEFunction *table;
static int table_size;
void RegisterHLEModule(const char *name, int count, const HLEFunction *functions) { (void)name; table = functions; table_size = count; }
static u32 call(const char *name, u32 a)
{
   int i;

   cpu.r[MIPS_REG_A0] = a;
   for (i = 0; i < table_size; i++)
      if (!strcmp(table[i].name, name))
      {
         table[i].func();
         return cpu.r[MIPS_REG_V0];
      }
   failures++;
   return 0;
}

static void begin_save(void)
{
   loading   = false;
   state_bad = false;
   state_at  = 0;
}

static void begin_load(void)
{
   if (!loading)
      state_size = state_at;
   loading   = true;
   state_bad = false;
   state_at  = 0;
}

static void put(const void *data, size_t size)
{
   memcpy(state + state_at, data, size);
   state_at += size;
}

static void put_int(int value) { put(&value, sizeof(value)); }

/* Events. */

static char ran[32];
static int late_sum;
static void event_a(u64 data, int late) { strncat(ran, (const char *)&"abcdefgh"[data], 1); late_sum += late; }
static void event_b(u64 data, int late) { (void)late; strncat(ran, (const char *)&"ABCDEFGH"[data], 1); }

static void run_for(int cycles)
{
   cpu.downcount -= cycles;
   coretiming_advance();
}

static void test_events(void)
{
   int a, b, c, downcount;

   coretiming_init();
   a = coretiming_register("a", event_a);
   b = coretiming_register("b", event_b);
   CHECK(a == 0 && b == 1 && coretiming_register("a", event_a) == -1);

   /* In order of time, and at the same time in the order they came. */
   coretiming_schedule(300, a, 0);
   coretiming_schedule(100, b, 0);
   coretiming_schedule(100, a, 1);
   coretiming_schedule(100, b, 2);
   CHECK(cpu.downcount == 100);
   run_for(100);
   CHECK(!strcmp(ran, "AbC") && late_sum == 0);
   CHECK(coretiming_unschedule(a, 0) == 200 && !coretiming_is_scheduled(a));
   CHECK(coretiming_unschedule(a, 0) == 0);

   /* A state, and then the same moment again. */
   coretiming_schedule(50, a, 3);
   coretiming_schedule(20, b, 4);
   begin_save();
   coretiming_do_state(NULL);
   CHECK(!state_bad);
   /* It is in the CPU's state. */
   downcount = cpu.downcount;
   ran[0]    = '\0';
   run_for(60);
   CHECK(!strcmp(ran, "Ed") && late_sum == 10);
   begin_load();
   coretiming_do_state(NULL);
   a = coretiming_restore(a, "a", event_a);
   b = coretiming_restore(b, "b", event_b);
   CHECK(!state_bad && a == 0 && b == 1);
   ran[0]        = '\0';
   cpu.downcount = downcount;
   run_for(60);
   CHECK(!strcmp(ran, "Ed") && late_sum == 20);

   /* An event that the state doesn't have gets a number, and works. */
   c = coretiming_restore(-1, "c", event_a);
   CHECK(c == 2);
   ran[0] = '\0';
   coretiming_schedule(10, c, 5);
   run_for(10);
   CHECK(!strcmp(ran, "f"));
   /* And so does the second of two with the same one. */
   CHECK(coretiming_restore(b, "d", event_b) == 3);

   /* Broken ones. */
   begin_save();
   coretiming_do_state(NULL);
   begin_load();
   memset(state + 20, 0xFF, 4);
   coretiming_do_state(NULL);
   CHECK(state_bad);
   state[20] = 4;
   memset(state + 21, 0, 3);
   for (state_size = 0; state_size < 60; state_size++)
   {
      begin_load();
      coretiming_do_state(NULL);
      CHECK(state_bad && CPU_HZ > 0);
   }
   coretiming_shutdown();
}

/* Cheats. */

static char *file_text(void)
{
   static char text[4096];
   char path[1024];
   size_t len = 0;
   FILE *file;

   snprintf(path, sizeof(path), "%s/Cheats/TEST00001.ini", dir);
   file = fopen(path, "rb");
   if (file)
   {
      len = fread(text, 1, sizeof(text) - 1, file);
      fclose(file);
   }
   text[len] = '\0';
   return text;
}

static void write_text(const char *text)
{
   char path[1024];
   FILE *file;

   snprintf(path, sizeof(path), "%s/Cheats/TEST00001.ini", dir);
   file = fopen(path, "wb");
   if (file)
   {
      fputs(text, file);
      fclose(file);
   }
}

/* To the next event, which is the cheats': a slice may end before it. */
static void tick(void)
{
   run_for(cpu.downcount);
   run_for(cpu.downcount);
}

static void test_cheats(void)
{
   memset(GetPointerWriteUnchecked(RAM), 0, 0x100);
   coretiming_init();
   cheats_on = true;
   __CheatInit();
   CHECK(!strcmp(file_text(), "\xEF\xBB\xBF\n"));

   /* The frontend's, all of which stay. */
   cheats_reset();
   cheats_set(0, true, "_L 0x20000010 0x11111111");
   cheats_set(1, true, "0x20000014+0x22222222+0x20000018+0x33333333");
   cheats_set(2, false, "_L 0x2000001C 0x44444444");
   CHECK(!strcmp(file_text(), "_S TEST00001\n_C1 0\n_L 0x20000010 0x11111111\n\n"
         "_C1 1\n_L 0x20000014 0x22222222\n_L 0x20000018 0x33333333\n\n_C0 2\n_L 0x2000001C 0x44444444\n\n"));
   memset(GetPointerWriteUnchecked(RAM), 0, 0x100);
   tick();
   CHECK(ReadUnchecked_U32(RAM + 0x10) == 0x11111111 && ReadUnchecked_U32(RAM + 0x14) == 0x22222222 &&
         ReadUnchecked_U32(RAM + 0x18) == 0x33333333 && ReadUnchecked_U32(RAM + 0x1C) == 0);
   /* In its place, and without what earlier versions left there. */
   write_text("_S TEST00001\n_C_S TEST00001\n\n_C1 0\n_L 0x20000010 0x1\n_C1 mine\n_L 0x20000020 0x5");
   cheats_set(0, true, "0x20000010 0x2");
   CHECK(!strcmp(file_text(), "_S TEST00001\n_C1 0\n_L 0x20000010 0x2\n\n_C1 mine\n_L 0x20000020 0x5\n"));
   tick();
   CHECK(ReadUnchecked_U32(RAM + 0x10) == 2 && ReadUnchecked_U32(RAM + 0x20) == 5);

   /* Other games' aren't run, those with a "-" are ours. */
   write_text("_S OTHER-0001\n_C1 a\n_L 0x20000030 0x1\n_S TEST-00001\n_C1 b\n_L 0x20000034 0x1\n_S OTHER-0002\n_C1 c\n_L 0x20000038 0x1\n");
   cheats_on = false;
   tick();
   cheats_on = true;
   tick();
   CHECK(ReadUnchecked_U32(RAM + 0x30) == 0 && ReadUnchecked_U32(RAM + 0x34) == 1 && ReadUnchecked_U32(RAM + 0x38) == 0);

   /* Commands that want more lines than there are, or more memory. */
   cheats_reset();
   WriteUnchecked_U32(RAM + 0x80, RAM + 0x40);
   cheats_set(0, true, "0x60000040 0x77 0x00020000 0x4"); /* a pointer */
   cheats_set(1, true, "0xD0000050 0x20000001 0x20000054 0x1 0x20000058 0x1"); /* skips one */
   cheats_set(2, true, "0x60000040 0x1 0xFFFF0000 0x0");
   cheats_set(3, true, "0x40000040 0x1");
   cheats_set(4, true, "0x4FFFFFF0 0xFFFFFFFF 0x1 0x1");
   cheats_set(5, true, "0x5000000 0xFFFFFFFF 0x1");
   cheats_set(6, true, "0xD0000000 0x40000000 0xFFFFFFFF 0x2 0x2000005C 0x1");
   cheats_set(7, true, "0xE0FFF000 0x00000060 0x20000060 0x1");
   cheats_set(8, true, "0xD0000001 0x10004000 0x20000064 0x9"); /* the button is down */
   CHECK(ReadUnchecked_U32(RAM + 0x84) == 0x77);
   CHECK(ReadUnchecked_U32(RAM + 0x54) == 0 && ReadUnchecked_U32(RAM + 0x58) == 1);
   CHECK(ReadUnchecked_U32(RAM + 0x60) == 0 && ReadUnchecked_U32(RAM + 0x64) == 9);

   /* From before they were in states. */
   begin_save();
   coretiming_remove(0);
   put("Other", 6);
   begin_load();
   coretiming_schedule(1 << 20, 0, 0);
   WriteUnchecked_U32(0, RAM + 0x64);
   begin_save();
   coretiming_do_state(NULL);
   begin_load();
   coretiming_do_state(NULL);
   memcpy(state, "CwCheat\0\0\0\0\0\0\0\0", 16);
   state_at   = 16;
   state_size = 20;
   memset(state + 16, 0, 4);
   state_at = 0;
   __CheatDoState(NULL);
   while (!ReadUnchecked_U32(RAM + 0x64) && failures < 100)
   {
      const u64 before = coretiming_ticks();
      tick();
      if (before > CPU_HZ * (u64)10)
         failures = 100;
   }
   CHECK(ReadUnchecked_U32(RAM + 0x64) == 9);

   __CheatShutdown();
   coretiming_shutdown();
}

/* Fonts. */

static void release(u8 *file) { free(file); }

static u8 *load_font(const char *path, size_t *size)
{
   FILE *file = fopen(path, "rb");
   u8 *data;

   if (!file)
      return NULL;
   fseek(file, 0, SEEK_END);
   *size = ftell(file);
   rewind(file);
   data = (u8 *)malloc(*size + 1);
   if (data && fread(data, 1, *size, file) != *size)
      *size = 0;
   fclose(file);
   return data;
}

static u32 draw_all(const pgf_t *pgf)
{
   GlyphImage image;
   u32 sum = 0;
   int code;

   memset(&image, 0, sizeof(image));
   image.pixelFormat  = PSP_FONT_PIXELFORMAT_8;
   image.bufWidth     = 64;
   image.bufHeight    = 32;
   image.bytesPerLine = 64;
   image.bufferPtr    = RAM;
   for (code = 0x20; code < 0x100; code++)
   {
      PGFCharInfo info;
      u32 i;

      memset(GetPointerWriteUnchecked(RAM), 0, 64 * 32);
      image.xPos64 = 5 * 64 + code % 64;
      image.yPos64 = 3 * 64;
      pgf_char_info(pgf, code, '_', false, &info);
      pgf_draw(pgf, &image, -1, -1, code % 3 ? -1 : 12, -1, code, '_', false);
      for (i = 0; i < 64 * 32; i++)
         sum = sum * 31 + ReadUnchecked_U8(RAM + i);
      sum = sum * 31 + info.sfp26AdvanceH + info.bitmapWidth * info.bitmapHeight;
   }
   return sum;
}

static void test_fonts(const char *path)
{
   size_t size, cut;
   pgf_t pgf, other;
   u8 *data = load_font(path, &size);
   u8 *copy;
   u32 sum;
   int i;

   CHECK(data != NULL);
   if (!data)
      return;
   copy = (u8 *)malloc(size);
   memcpy(copy, data, size);
   CHECK(pgf_open(&pgf, data, size, release));
   sum = draw_all(&pgf);
   CHECK(sum == 0xf19145d2);

   /* Through a state, and one of the version before. */
   begin_save();
   pgf_do_state(NULL, &pgf);
   CHECK(!state_bad);
   memset(&other, 0, sizeof(other));
   begin_load();
   pgf_do_state(NULL, &other);
   CHECK(!state_bad && state_at == state_size && draw_all(&other) == sum);
   {
      const int count      = pgf.header.charPointerLength;
      const size_t front   = offsetof(pgf_glyph_t, shadowFlags);
      const size_t glyphs  = state_size - 4 - 2 * (4 + (size_t)count * sizeof(pgf_glyph_t));
      const u8 *from       = state + glyphs;
      const int first      = pgf.header.firstGlyph;
      int k;

      state[16] = 1;
      state_at  = glyphs;
      for (k = 0; k < 2; k++, from += 4 + count * sizeof(pgf_glyph_t))
      {
         put_int(count);
         for (i = 0; i < count; i++)
         {
            memmove(state + state_at, from + 4 + i * sizeof(pgf_glyph_t), front);
            state_at += front;
            memmove(state + state_at, from + 4 + i * sizeof(pgf_glyph_t) + front + 4, sizeof(pgf_glyph_t) - front - 4);
            state_at += sizeof(pgf_glyph_t) - front - 4;
         }
      }
      put_int(first);
      state_size = state_at;
      begin_load();
      pgf_do_state(NULL, &other);
      CHECK(!state_bad && state_at == state_size && draw_all(&other) == sum);
   }

   /* Cut off, and with lengths that don't fit. */
   cut = state_size;
   for (state_size = 0; state_size < cut; state_size += 1 + state_size / 3)
   {
      begin_load();
      pgf_do_state(NULL, &other);
      CHECK(state_bad);
      draw_all(&other);
   }
   state_size = cut;
   memset(state + 20 + offsetof(PGFHeader, charPointerLength), 0x7F, 3);
   begin_load();
   pgf_do_state(NULL, &other);
   CHECK(state_bad);
   pgf_close(&other);

   for (cut = 0; cut < size; cut += 1 + cut / 4)
   {
      data = (u8 *)malloc(cut + 1);
      memcpy(data, copy, cut);
      if (pgf_open(&other, data, cut, release))
         draw_all(&other);
      pgf_close(&other);
   }
   srand(1);
   for (i = 0; i < 200; i++)
   {
      data = (u8 *)malloc(size);
      memcpy(data, copy, size);
      data[rand() % (i & 1 ? 0x200 : size)] ^= 1 << (rand() % 8);
      if (pgf_open(&other, data, size, release))
         draw_all(&other);
      pgf_close(&other);
   }
   free(copy);
   pgf_close(&pgf);
}

/* Functions. */

static void test_replacing(void)
{
   static const u32 code[] = {
      MIPS_MAKE_JR_RA(), 0x24020001,             /* 8 bytes */
      0x24020002, MIPS_MAKE_JR_RA(), 0x24020003, /* 12 */
      0x24020004, 0x24020005, MIPS_MAKE_JR_RA(), 0x24020006, /* 16 */
      0x24020007, 0x24020008, 0x24020009, MIPS_MAKE_JR_RA(), 0x2402000A
   };
   const ReplacementTableEntry *entry;
   const uid_list_t *out;
   u32 op, i;

   memset(GetPointerWriteUnchecked(RAM), 0, 0x100);
   for (i = 0; i < ARRAY_SIZE(code); i++)
      WriteUnchecked_U32(code[i], RAM + i * 4);
   Replacement_Init();
   mips_functions_reset();
   mips_functions_scan(RAM, RAM + sizeof(code));
   mips_functions_replace();

   /* The first instruction, the return, and the first again. The last has nothing. */
   op = ReadUnchecked_U32(RAM);
   CHECK(MIPS_IS_REPLACEMENT(op) && (entry = GetReplacementFunc(op & MIPS_EMUHACK_VALUE_MASK)) && !strcmp(entry->name, "memmove"));
   CHECK(ReadUnchecked_U32(RAM + 8) == code[2]);
   op = ReadUnchecked_U32(RAM + 12);
   CHECK(MIPS_IS_REPLACEMENT(op) && (entry = GetReplacementFunc(op & MIPS_EMUHACK_VALUE_MASK)) && !strcmp(entry->name, "gow_fps_hack"));
   CHECK(MIPS_IS_REPLACEMENT(ReadUnchecked_U32(RAM + 20)));
   CHECK(ReadUnchecked_U32(RAM + 36) == code[9] && ReadUnchecked_U32(RAM + 48) == code[12]);
   CHECK(mips_instruction_at(RAM, true) == code[0] && !replaced_instruction(RAM + 4, &op) && !GetReplacementFunc(0xFFFFFF));

   /* Out for a state, and back. */
   out = replacements_take_out();
   CHECK(out->count == 6 && !memcmp(GetPointerUnchecked(RAM), code, sizeof(code)));
   replacements_put_back();
   CHECK(MIPS_IS_REPLACEMENT(ReadUnchecked_U32(RAM)) && MIPS_IS_REPLACEMENT(ReadUnchecked_U32(RAM + 12)));

   /* memmove, over itself. */
   for (i = 0; i < 32; i++)
      WriteUnchecked_U8((u8)i, RAM + 0x80 + i);
   cpu.r[MIPS_REG_A0] = RAM + 0x84;
   cpu.r[MIPS_REG_A1] = RAM + 0x80;
   cpu.r[MIPS_REG_A2] = 16;
   entry = GetReplacementFunc(ReadUnchecked_U32(RAM) & MIPS_EMUHACK_VALUE_MASK);
   CHECK(entry->replaceFunc() == 14 && cpu.r[MIPS_REG_V0] == RAM + 0x84);
   CHECK(ReadUnchecked_U8(RAM + 0x84) == 0 && ReadUnchecked_U8(RAM + 0x93) == 15 && ReadUnchecked_U8(RAM + 0x94) == 20);
   /* The slow memset runs again for the rest. */
   entry = GetReplacementFunc(ReadUnchecked_U32(RAM + 20) & MIPS_EMUHACK_VALUE_MASK);
   cpu.r[MIPS_REG_A0] = RAM + 0x1000;
   cpu.r[MIPS_REG_A1] = 0x55;
   cpu.r[MIPS_REG_A2] = 32768 + 100;
   CHECK(entry->replaceFunc() < 0 && cpu.r[MIPS_REG_A0] == RAM + 0x1000 + 32768 && cpu.r[MIPS_REG_A2] == 100);
   CHECK(entry->replaceFunc() > 0 && ReadUnchecked_U8(RAM + 0x1000 + 32768 + 99) == 0x55 && ReadUnchecked_U8(RAM + 0x1000 + 32768 + 100) == 0);

   /* A module that goes takes its own with it. */
   mips_functions_forget(RAM + 8, RAM + sizeof(code));
   CHECK(MIPS_IS_REPLACEMENT(ReadUnchecked_U32(RAM)) && !memcmp(GetPointerUnchecked(RAM + 8), code + 2, sizeof(code) - 8));
   CHECK(!replaced_instruction(RAM + 12, &op) && replaced_instruction(RAM, &op) && op == code[0]);
   mips_functions_reset();
   Replacement_Shutdown();
}

/* The GE. */

static void test_ge(void)
{
   const u32 end = 0x08000000 + g_MemorySize;
   size_t pending;

   coretiming_init();
   __GeInit();
   Register_sceGe_user();

   /* The end of the data isn't in memory. */
   CHECK(call("sceGeSetCallback", 0) == SCE_KERNEL_ERROR_INVALID_POINTER && handlers == 0);
   CHECK(call("sceGeSetCallback", end - 8) == SCE_KERNEL_ERROR_INVALID_POINTER && handlers == 0);
   call("sceGeSaveContext", end - 1024);
   CHECK(saved_context == 0);
   call("sceGeSaveContext", end - 2048);
   CHECK(saved_context == 1);
   call("sceGeRestoreContext", end - 1024);

   /* An interrupt of a list that can't be. */
   begin_save();
   __GeDoState(NULL);
   CHECK(!state_bad);
   pending = 20 + 16 * 16 + 16;
   memmove(state + pending + 4 + 12, state + pending + 4, state_at - pending - 4);
   state_at += 12;
   {
      const int one[4] = { 1, 64, RAM + 4, 0x0F };
      memcpy(state + pending, one, sizeof(one));
   }
   begin_load();
   __GeDoState(NULL);
   CHECK(state_bad);
   state[pending + 4] = 63;
   begin_load();
   __GeDoState(NULL);
   CHECK(!state_bad);
   __GeShutdown();
   coretiming_shutdown();
}

int main(int argc, char **argv)
{
   /* Up to its end and no further */
   u8 *memory = (u8 *)calloc(1, g_MemorySize);

   if (!memory || argc < 3)
      return 1;
   dir       = argv[1];
   g_memBase = memory - 0x08000000;

   test_events();
   test_cheats();
   test_fonts(argv[2]);
   test_replacing();
   test_ge();

   free(memory);
   printf(failures ? "coretest: %d failures\n" : "coretest: ok\n", failures);
   return failures != 0;
}
