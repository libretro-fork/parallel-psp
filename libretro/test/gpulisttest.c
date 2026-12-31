/* Display lists, on a renderer that only counts commands: the queue, where lists stall, jump, call and return to, what
 * the game is told about them, and that a save state has all of it. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <array/rbuf.h>
#include <retro_miscellaneous.h>

#include "Common/Serialize/Serializer.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/MemMapC.h"
#include "GPU/GPUC.h"
#include "GPU/GPUCommon.h"

#define LIST 0x08900000
#define OTHER 0x08910000
#define OP(cmd, value) (((u32)(cmd) << 24) | (value))

static int failures, nops, frees;
static gpu_common_t test_gpu;
static gpu_command_t commands[256];

#define CHECK(x) do { if (!(x)) { printf("gpulisttest:%d: %s\n", __LINE__, #x); failures++; } } while (0)

static void exec_nop(gpu_common_t *g, u32 op, u32 diff)
{
   nops++;
}

static const gpu_command_entry_t table[] = {
   { GE_CMD_NOP, FLAG_EXECUTE, 0, exec_nop },
   { GE_CMD_BASE, 0, 0, NULL },
   { GE_CMD_JUMP, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, gpu_exec_jump },
   { GE_CMD_CALL, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, gpu_exec_call },
   { GE_CMD_RET, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, gpu_exec_ret },
   { GE_CMD_FINISH, 0, 0, NULL },
   { GE_CMD_END, FLAG_EXECUTE | FLAG_READS_PC | FLAG_WRITES_PC, 0, gpu_exec_end }
};

static void execute(gpu_common_t *g, u32 op, u32 diff)
{
}

static void run(gpu_common_t *g, DisplayList *list)
{
   for (; g->downcount > 0; g->downcount--)
   {
      const u32 op = *(const u32 *)GetPointerUnchecked(list->pc);
      const gpu_command_t *command = &commands[op >> 24];
      const u32 diff = op ^ gstate.cmdmem[op >> 24];

      gstate.cmdmem[op >> 24] = op;
      if (command->func)
         command->func(g, op, diff);
      list->pc += 4;
   }
   g->downcount = 0;
}

static void nothing(gpu_common_t *g)
{
}

static void destroy(gpu_common_t *g)
{
   frees++;
   gpu_common_free(g);
}

static void put(u32 address, const u32 *ops, size_t count)
{
   memcpy(GetPointerWriteUnchecked(address), ops, count * sizeof(u32));
}

/* As sceGe does without interrupts */
static u32 enqueue(u32 address, u32 stall)
{
   bool go = false;
   const u32 id = gpu_replay_enqueue(address, stall, &go);

   if (go)
      gpu_process_lists();
   return id;
}

static void test_flow(void)
{
   static const u32 list[] = {
      OP(GE_CMD_BASE, 0x080000), OP(GE_CMD_NOP, 0), OP(GE_CMD_CALL, OTHER & 0xFFFFFF), OP(GE_CMD_NOP, 0),
      OP(GE_CMD_JUMP, (LIST + 0x100) & 0xFFFFFF), OP(GE_CMD_NOP, 0), OP(GE_CMD_NOP, 0)
   };
   static const u32 called[] = { OP(GE_CMD_NOP, 0), OP(GE_CMD_NOP, 0), OP(GE_CMD_RET, 0) };
   static const u32 rest[] = { OP(GE_CMD_NOP, 0), OP(GE_CMD_FINISH, 0), OP(GE_CMD_END, 0) };
   u32 id;
   bool go;

   put(LIST, list, ARRAY_SIZE(list));
   put(OTHER, called, ARRAY_SIZE(called));
   put(LIST + 0x100, rest, ARRAY_SIZE(rest));

   nops = 0;
   id = enqueue(LIST, LIST + 3 * 4);
   CHECK(id < GPU_DISPLAY_LISTS && gpu_list(id)->startpc == LIST);
   /* It stalls after the call has come back. */
   CHECK(nops == 3 && gpu_list(id)->pc == LIST + 3 * 4 && gpu_list(id)->stackptr == 0);
   CHECK(gpu_list_sync(id, 1) == PSP_GE_LIST_STALLING && gpu_draw_sync(1) == PSP_GE_LIST_STALLING);
   CHECK(gpu_busy());
   gpu_replay_update_stall(id, 0, &go);
   CHECK(go);
   gpu_process_lists();
   CHECK(nops == 5 && gpu_list(id)->state == PSP_GE_DL_STATE_COMPLETED);
   CHECK(!test_gpu.currentList && !RBUF_LEN(test_gpu.dlQueue));
   CHECK(gpu_list_sync(id, 1) == PSP_GE_LIST_COMPLETED);
}

static void test_queue(void)
{
   static const u32 list[] = { OP(GE_CMD_NOP, 0), OP(GE_CMD_FINISH, 0), OP(GE_CMD_END, 0) };
   u32 first, second, third;
   bool go;

   put(LIST, list, ARRAY_SIZE(list));
   put(OTHER, list, ARRAY_SIZE(list));
   CHECK(gpu_replay_enqueue(LIST + 2, 0, &go) == SCE_KERNEL_ERROR_INVALID_POINTER);
   CHECK(gpu_list_dequeue(-1) == SCE_KERNEL_ERROR_INVALID_ID && gpu_list_dequeue(GPU_DISPLAY_LISTS) == SCE_KERNEL_ERROR_INVALID_ID);

   nops = 0;
   first = enqueue(LIST, LIST);
   second = enqueue(OTHER, 0);
   third = enqueue(OTHER, 0);
   CHECK(first != second && second != third && first != third && nops == 0);
   CHECK(RBUF_LEN(test_gpu.dlQueue) == 3 && gpu_list_sync(second, 1) == PSP_GE_LIST_QUEUED);
   /* The one that has started stays, one that waits can go. */
   CHECK(gpu_list_dequeue(first) == SCE_KERNEL_ERROR_BUSY && gpu_list_dequeue(second) == 0);
   CHECK(RBUF_LEN(test_gpu.dlQueue) == 2 && gpu_list(second)->state == PSP_GE_DL_STATE_NONE);
   gpu_replay_update_stall(first, 0, &go);
   gpu_process_lists();
   CHECK(nops == 2 && !RBUF_LEN(test_gpu.dlQueue) && gpu_list(third)->state == PSP_GE_DL_STATE_COMPLETED);
}

/* A list that goes where nothing is doesn't hold up the next one. */
static void test_bad(void)
{
   static const u32 bad[] = { OP(GE_CMD_BASE, 0), OP(GE_CMD_JUMP, 0x100), OP(GE_CMD_NOP, 0) };
   static const u32 good[] = { OP(GE_CMD_NOP, 0), OP(GE_CMD_FINISH, 0), OP(GE_CMD_END, 0) };
   u32 first, second;
   bool go;

   put(LIST, bad, ARRAY_SIZE(bad));
   put(OTHER, good, ARRAY_SIZE(good));
   nops = 0;
   first = enqueue(LIST, LIST);
   second = enqueue(OTHER, 0);
   gpu_replay_update_stall(first, 0, &go);
   gpu_process_lists();
   CHECK(nops == 1 && !RBUF_LEN(test_gpu.dlQueue) && gpu_list(second)->state == PSP_GE_DL_STATE_COMPLETED);
}

static size_t save(u8 *data, size_t room)
{
   PointerWrap p;
   size_t size;

   state_measure(&p);
   gpu_do_state(&p);
   size = state_offset(&p);
   CHECK(size && size <= room);
   state_write(&p, data, size);
   gpu_do_state(&p);
   CHECK(!state_failed(&p));
   return size;
}

static void test_state(void)
{
   static const u32 list[] = { OP(GE_CMD_NOP, 0), OP(GE_CMD_NOP, 0), OP(GE_CMD_FINISH, 0), OP(GE_CMD_END, 0) };
   const size_t room = 1 << 20;
   u8 *data = (u8 *)calloc(2, room);
   size_t size;
   u32 first, second;
   bool go;
   PointerWrap p;

   put(LIST, list, ARRAY_SIZE(list));
   put(OTHER, list, ARRAY_SIZE(list));
   first = enqueue(LIST, LIST + 4);
   second = enqueue(OTHER, 0);
   gpu_wrote_pixels(0x08A00000, 4096, 512, GE_FORMAT_8888);
   CHECK(gpu_is_video(0x08A00FFF) && !gpu_is_video(0x08A01000) && gpu_video_count() == 1);
   size = save(data, room);

   gpu_reinitialize();
   CHECK(!RBUF_LEN(test_gpu.dlQueue) && !test_gpu.currentList && gpu_video_count() == 0);
   state_read(&p, data, size);
   gpu_do_state(&p);
   CHECK(!state_failed(&p));
   CHECK(RBUF_LEN(test_gpu.dlQueue) == 2 && test_gpu.dlQueue[0] == (int)first && test_gpu.dlQueue[1] == (int)second);
   CHECK(test_gpu.currentList == gpu_list(first) && gpu_list(first)->pc == LIST + 4 && gpu_is_video(0x08A00000));
   CHECK(save(data + room, room) == size && memcmp(data, data + room, size) == 0);
   nops = 0;
   gpu_replay_update_stall(first, 0, &go);
   gpu_process_lists();
   CHECK(nops == 3 && gpu_list(second)->state == PSP_GE_DL_STATE_COMPLETED);

   /* Not a list */
   test_gpu.nextListID = GPU_DISPLAY_LISTS + 1;
   size = save(data, room);
   state_read(&p, data, size);
   gpu_do_state(&p);
   CHECK(state_failed(&p));
   test_gpu.nextListID = 0;
   /* Nor all of it */
   size = save(data, room);
   state_read(&p, data, size / 2);
   gpu_do_state(&p);
   CHECK(state_failed(&p));
   gpu_reinitialize();
   free(data);
}

static void test_transfer(void)
{
   u8 *from = GetPointerWriteUnchecked(LIST), *to = GetPointerWriteUnchecked(OTHER);
   int i, x, y;

   for (i = 0; i < 64 * 16 * 4; i++)
      from[i] = (u8)(i * 7);
   memset(to, 0, 64 * 16 * 4);
   gstate.transfersrc = LIST & 0xFFFFFF;
   gstate.transfersrcw = 0x080000 | 64;
   gstate.transferdst = OTHER & 0xFFFFFF;
   gstate.transferdstw = 0x080000 | 64;
   gstate.transfersrcpos = (3 << 10) | 5;
   gstate.transferdstpos = (1 << 10) | 2;
   gstate.transfersize = ((8 - 1) << 10) | (16 - 1);
   gstate.transferstart = 1; /* 32 bits */
   gpu_block_transfer(gpu, 0);
   for (y = 0; y < 16; y++)
      for (x = 0; x < 64; x++)
      {
         const bool inside = y >= 1 && y < 9 && x >= 2 && x < 18;
         const u32 want = inside ? ((const u32 *)from)[(y + 2) * 64 + x + 3] : 0;

         CHECK(((const u32 *)to)[y * 64 + x] == want);
      }
}

int main(void)
{
   static gpu_ops_t ops;

   g_MemorySize = RAM_NORMAL_SIZE;
   if (!mem_map_init(false))
      return 1;
   coretiming_init();
   ops.destroy = destroy;
   ops.execute = execute;
   ops.run = run;
   ops.finish_deferred = nothing;
   ops.sync = nothing;
   gpu_common_init(&test_gpu, &ops, NULL);
   test_gpu.flushOnParams = false;
   gpu_commands_init(commands, table, ARRAY_SIZE(table));
   gpu = &test_gpu;

   test_flow();
   test_queue();
   test_bad();
   test_state();
   test_transfer();

   gpu_stop();
   CHECK(frees == 1 && !gpu);
   coretiming_shutdown();
   mem_map_shutdown();
   printf("gpulisttest: %s\n", failures ? "FAIL" : "ok");
   return failures != 0;
}
