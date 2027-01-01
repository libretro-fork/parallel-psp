/* What tests need of the host: whole files, and random numbers that are the same everywhere. C89. */
#ifndef LIBRETRO_TEST_TESTUTIL_H
#define LIBRETRO_TEST_TESTUTIL_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <retro_inline.h>

/* Memory of the test's own, which there always is. */
static INLINE void *test_alloc(size_t size)
{
   void *data = calloc(1, size ? size : 1);

   if (!data)
   {
      printf("FAIL: out of memory\n");
      exit(1);
   }
   return data;
}

/* The whole file with a 0 after it, to be freed. One that isn't there is empty. */
static INLINE uint8_t *test_read(const char *path, size_t *size)
{
   FILE *file = fopen(path, "rb");
   uint8_t *data;
   long length = 0;

   *size = 0;
   if (file && !fseek(file, 0, SEEK_END))
      length = ftell(file);
   data = (uint8_t *)test_alloc((size_t)(length > 0 ? length : 0) + 1);
   if (length > 0 && !fseek(file, 0, SEEK_SET))
      *size = fread(data, 1, (size_t)length, file);
   if (file)
      fclose(file);
   return data;
}

static INLINE bool test_write(const char *path, const void *data, size_t size)
{
   FILE *file = fopen(path, "wb");
   bool ok = file != NULL;

   if (size && ok)
      ok = fwrite(data, 1, size, file) == size;
   if (file && fclose(file))
      ok = false;
   return ok;
}

/* The next one after *state, which is not 0 */
static INLINE uint32_t test_random(uint32_t *state)
{
   *state ^= *state << 13;
   *state ^= *state >> 17;
   *state ^= *state << 5;
   return *state;
}

#endif
