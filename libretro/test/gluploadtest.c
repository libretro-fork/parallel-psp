/* What Common/GPU/OpenGL has a frame's data in before it is uploaded, without GL: textures in an arena, vertices and
 * indices in push buffers. Once it is known what a frame needs, it gets the same memory again, and a frame that was far
 * larger doesn't leave all of its memory behind. */

#include <retro_posix_source.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/GPU/OpenGL/GLRenderManager.h"

enum { MIB = 1024 * 1024 };

static int failures;

#define CHECK(x) do { if (!(x)) { printf("gluploadtest:%d: %s\n", __LINE__, #x); failures++; } } while (0)

/* A dozen levels, a 512x512 one of 32 bits among them */
static const size_t sizes[] = { MIB, 65536, 16384, 4096, 1024, 256, 64, 16, 1, 3, 4096 * 5, 300000 };

/* Each is filled, and looked at after the others were. */
static void run_frame(glr_arena_t *a, u8 **memory)
{
   size_t i, j;

   for (i = 0; i < ARRAY_SIZE(sizes); i++)
   {
      memory[i] = glr_arena_alloc(a, sizes[i]);
      CHECK(memory[i] && !((uintptr_t)memory[i] & 15));
      memset(memory[i], (int)i + 1, sizes[i]);
   }
   for (i = 0; i < ARRAY_SIZE(sizes); i++)
   {
      for (j = 0; j < sizes[i] && memory[i][j] == i + 1; j++);
      CHECK(j == sizes[i]);
   }
}

static void test_arena(void)
{
   u8 *first[ARRAY_SIZE(sizes)], *memory[ARRAY_SIZE(sizes)];
   glr_arena_t a;
   size_t retained;
   int i;

   memset(&a, 0, sizeof(a));
   run_frame(&a, first);
   retained = glr_arena_retained(&a);
   for (i = 0; i < 100; i++)
   {
      glr_arena_reset(&a);
      run_frame(&a, memory);
      CHECK(!memcmp(first, memory, sizeof(first)));
      CHECK(glr_arena_retained(&a) == retained);
   }

   glr_arena_reset(&a);
   for (i = 0; i < 40; i++)
      CHECK(glr_arena_alloc(&a, MIB));
   CHECK(glr_arena_alloc(&a, 9 * MIB));
   CHECK(glr_arena_retained(&a) >= 49 * (size_t)MIB);
   glr_arena_reset(&a);
   CHECK(glr_arena_retained(&a) <= 16 * MIB);
   run_frame(&a, first);
   retained = glr_arena_retained(&a);
   glr_arena_reset(&a);
   run_frame(&a, memory);
   CHECK(glr_arena_retained(&a) == retained);
   glr_arena_free(&a);
}

static void test_push_buffer(void)
{
   enum { SLACK = 256, FIRST = 64 * 1024 };
   gl_render_manager_t *m = (gl_render_manager_t *)calloc(1, sizeof(*m));
   DeviceCaps caps;
   glr_push_buffer_t *p;
   const glr_buffer_t *buffer, *before;
   u32 offset, size;
   u8 *memory;
   int i;

   memset(&caps, 0, sizeof(caps));
   glr_init(m, &caps);
   p = glr_create_push_buffer(m, 0, GL_ARRAY_BUFFER, FIRST, SLACK);
   glr_push_begin(m, p);

   memory = glr_push(p, 5, 4, &buffer, &offset);
   CHECK(memory && offset == 0);
   before = buffer;
   memory = glr_push(p, 100, 16, &buffer, &offset);
   CHECK(memory && offset == 16 && buffer == before);
   glr_push_rewind(p, offset + 10);
   CHECK(glr_push(p, 4, 4, &buffer, &offset) && offset == 28);

   /* The slack can be written, also where a buffer is as large as what is asked for (ASan sees if not). */
   for (size = FIRST - 3 * SLACK; size <= FIRST + SLACK; size += SLACK / 2)
   {
      memory = glr_push(p, size, 4, &buffer, &offset);
      CHECK(memory && offset + size + SLACK <= buffer->size);
      memset(memory, 1, size + SLACK);
   }

   /* The next time there is one that has room for it all. */
   glr_push_begin(m, p);
   glr_push(p, 1, 4, &before, &offset);
   for (i = 0; i < 2; i++)
   {
      glr_push_begin(m, p);
      for (size = FIRST - 3 * SLACK; size <= FIRST + SLACK; size += SLACK / 2)
      {
         CHECK(glr_push(p, size, 4, &buffer, &offset));
         CHECK(buffer == before);
      }
   }

   /* Nothing of this was ever run, and all of it is freed. */
   glr_delete(m, p);
   glr_create_push_buffer(m, 1, GL_ARRAY_BUFFER, FIRST, 0);
   glr_delete(m, m->inits[1].u.push);
   glr_free(m);
   free(m);
}

int main(void)
{
   test_arena();
   test_push_buffer();
   printf("gluploadtest: %s\n", failures ? "FAIL" : "ok");
   return failures ? 1 : 0;
}
