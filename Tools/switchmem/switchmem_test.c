/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Common/SwitchMemory.c on the system of system.c. See run.sh. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>

#include "Common/SwitchMemory.h"

#define MB 0x100000u

static int failures;

#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %d: %s\n", __LINE__, #c); } } while (0)

/* What there is to run is what was written once it is published */
static void code_test(size_t size)
{
   void *rw;
   char *rx = (char *)switch_code_alloc(size, &rw);
   const size_t last = size - 4;

   CHECK(rx && rw && rx != (char *)rw);
   if (!rx)
      return;
   memcpy(rw, "abcdefgh", 8);
   memcpy((char *)rw + last, "last", 4);
   CHECK(switch_code_publish(rx, rx + 8));
   CHECK(switch_code_publish(rx + last, rx + size));
   CHECK(switch_code_publish(rx + 4, rx + 4));
   CHECK(!switch_code_publish(rx + last, rx + size + 1) && !switch_code_publish(&last, &last + 1));
   CHECK(!memcmp(rx, "abcdefgh", 8) && !memcmp(rx + last, "last", 4));
   /* A jump that is changed */
   memcpy((char *)rw + 4, "EFGH", 4);
   CHECK(switch_code_publish(rx + 4, rx + 8));
   CHECK(!memcmp(rx, "abcdEFGH", 8));
   switch_code_free(rx);
}

static void arena_test(void)
{
   /* The PSP's: RAM and its mirrors, far apart */
   static const unsigned long at[] = { 0x08000000ul, 0x48000000ul, 0x88000000ul, 0xC8000000ul };
   const size_t ram = 31 * MB, offset = 2 * MB;
   char *base = (char *)switch_arena_make(ram + offset);
   unsigned i, j;

   CHECK(base != NULL);
   if (!base)
      return;
   for (i = 0; i < 4; i++)
      CHECK(switch_arena_view(base + at[i], offset, ram));
   CHECK(switch_arena_view(base + 0x04000000ul, 0, offset));
   CHECK(!switch_arena_view(base + 0x10000ul, offset, ram + 1));
   for (i = 0; i < 4; i++)
   {
      CHECK(!base[at[i] + i] && !base[at[i] + ram - 1 - i]);
      base[at[i] + i] = (char)(i + 1);
      for (j = 0; j < 4; j++)
         CHECK(base[at[j] + i] == (char)(i + 1));
   }
   CHECK(!base[0x04000000ul]);
   switch_arena_unview(base + at[0]);
   CHECK(base[at[1]] == 1);
   CHECK(switch_arena_view(base + at[0], offset, ram) && base[at[0]] == 1);
}

int main(int argc, char **argv)
{
   const int none   = argc > 1 && !strcmp(argv[1], "none");
   const int nocode = none || (argc > 1 && !strcmp(argv[1], "nocode"));
   void *rw, *cpu, *again;
   int i;

   CHECK(switch_code_available() == !nocode);
   if (nocode)
      CHECK(!switch_code_alloc(MB, &rw) && !rw);
   else
   {
      code_test(256 * 1024);
      code_test(16 * MB);
      /* The CPU's is there however much else is asked for */
      for (i = 0; i < 20; i++)
         switch_code_alloc(MB, &rw);
      cpu = switch_code_alloc(16 * MB, &rw);
      CHECK(cpu != NULL);
      switch_code_free(cpu);
      again = switch_code_alloc(16 * MB, &rw);
      CHECK(again == cpu);
   }
   if (none)
      CHECK(!switch_arena_make(MB));
   else
   {
      arena_test();
      arena_test();
      switch_arena_free();
      arena_test();
   }
   switch_memory_release();
   CHECK(switchmem_live() == 0);
   CHECK(switchmem_faults() == 0);
   printf("switchmem %s: %d failures\n", argc > 1 ? argv[1] : "", failures);
   return failures != 0;
}
