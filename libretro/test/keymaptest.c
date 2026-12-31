/* Common/Data/Collections/KeyMap.c: the shaders, pipelines and state objects of the renderers by what they are made of */

#include <retro_posix_source.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Data/Collections/KeyMap.h"

static int failures;

#define CHECK(x) do { if (!(x)) { printf("keymaptest:%d: %s\n", __LINE__, #x); failures++; } } while (0)

/* A key that differs from the others in one place only */
static void make_key(u8 *key, u32 size, u32 number)
{
   memset(key, 0xA5, size);
   memcpy(key + (size - 4) / 2, &number, 4);
}

static void test_size(u32 size)
{
   enum { COUNT = 3000 };
   key_map_t map;
   u8 key[64];
   u32 i, at = 0, seen = 0;
   u8 *found = (u8 *)calloc(COUNT, 1);
   void *value;

   key_map_init(&map, size);
   make_key(key, size, 0);
   CHECK(!key_map_find(&map, key) && !key_map_next(&map, &at));
   for (i = 0; i < COUNT; i++)
   {
      make_key(key, size, i);
      CHECK(!key_map_find(&map, key));
      /* One in seven failed to be made, which is known too. */
      CHECK(key_map_add(&map, key, i % 7 ? (void *)(uintptr_t)(i + 1) : NULL));
   }
   CHECK(map.count == COUNT);
   for (i = 0; i < COUNT; i++)
   {
      void **place;

      make_key(key, size, i);
      place = key_map_find(&map, key);
      CHECK(place && *place == (i % 7 ? (void *)(uintptr_t)(i + 1) : NULL));
   }
   make_key(key, size, COUNT);
   CHECK(!key_map_find(&map, key));
   at = 0;
   while ((value = key_map_next(&map, &at)))
   {
      i = (u32)(uintptr_t)value - 1;
      CHECK(i < COUNT && !found[i]);
      if (i < COUNT)
         found[i] = 1;
      seen++;
   }
   CHECK(seen == COUNT - (COUNT + 6) / 7);

   key_map_clear(&map);
   at = 0;
   CHECK(!map.count && !key_map_next(&map, &at));
   make_key(key, size, 5);
   CHECK(!key_map_find(&map, key) && key_map_add(&map, key, &map) && *key_map_find(&map, key) == &map);
   key_map_free(&map);
   key_map_free(&map);
   CHECK(!key_map_find(&map, key) && key_map_add(&map, key, &map));
   key_map_free(&map);
   free(found);
}

int main(void)
{
   test_size(4);
   test_size(8);
   test_size(16);
   test_size(40);
   printf("keymaptest: %s\n", failures ? "FAIL" : "ok");
   return failures != 0;
}
