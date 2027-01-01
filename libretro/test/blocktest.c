/* Reads an image (ISO, CSO, CHD, or an ISO inside a zip) through the loader chain
 * and block devices, and compares every block with the plain ISO. */
#include <stdio.h>
#include <string.h>

#include "Common/CPUDetect.h"
#include "Core/FileSystems/BlockDevices.h"
#include "Core/Loaders.h"
#include "testutil.h"

#define MOST_BLOCKS 64
#define MOST_BYTES 300000

static uint32_t rng_state = 42;
static uint32_t rng(void) { return test_random(&rng_state); }

int main(int argc, char **argv)
{
   static uint8_t buf[MOST_BYTES];
   content_t content;
   file_loader_t *loader;
   block_device_t *dev;
   size_t size;
   uint8_t *ref;
   u32 blocks, b;
   u64 total;
   int bad = 0, i;

   cpu_info_detect();
   if (argc < 3)
   {
      printf("usage: blocktest ref.iso image [ram]\n");
      return 2;
   }
   ref = test_read(argv[1], &size);
   blocks = (u32)(size / 2048);
   content_open(&content, argv[2]);
   loader = content.loader;
   if (!loader || !loader->exists)
   {
      printf("FAIL open %s: %s\n", argv[2], content.error);
      return 1;
   }
   if (argc > 3 && !strcmp(argv[3], "ram"))
   {
      loader = ram_file_loader_open(loader);
      if (content.device)
         content.device->loader = loader;
   }
   dev = content.device ? content.device : block_device_open(loader, content.error, sizeof(content.error));
   if (!dev)
   {
      printf("FAIL device %s: %s\n", argv[2], content.error);
      return 1;
   }
   if (!blocks || dev->num_blocks != blocks)
   {
      printf("FAIL blocks %u vs %u\n", dev->num_blocks, blocks);
      return 1;
   }
   /* Sequential, mixed run lengths. */
   for (b = 0; b < blocks;)
   {
      u32 n = 1 + rng() % 40;

      if (n > blocks - b)
         n = blocks - b;
      if (!block_device_read_blocks(dev, b, (int)n, buf) || memcmp(buf, ref + (size_t)b * 2048, (size_t)n * 2048))
         if (bad++ < 5)
            printf("mismatch seq at %u (+%u)\n", b, n);
      b += n;
   }
   /* Random single and multi-block reads. */
   for (i = 0; i < 4000; i++)
   {
      u32 n = (i & 1) ? 1 : 1 + rng() % MOST_BLOCKS;

      b = rng() % blocks;
      if (n > blocks - b)
         n = blocks - b;
      if (!block_device_read_blocks(dev, b, (int)n, buf) || memcmp(buf, ref + (size_t)b * 2048, (size_t)n * 2048))
         if (bad++ < 10)
            printf("mismatch rnd at %u (+%u)\n", b, n);
   }
   /* Byte ranges at any alignment, as file reads ask for them. */
   total = (u64)blocks * 2048;
   for (i = 0; i < 2000; i++)
   {
      const u64 high = (u64)rng() << 16;
      const u64 off = (high ^ rng()) % total;
      size_t len = (i % 3 == 0) ? rng() % 64 : rng() % MOST_BYTES;

      if (len > total - off)
         len = (size_t)(total - off);
      if (!block_device_read_bytes(dev, off, len, buf) || memcmp(buf, ref + off, len))
         if (bad++ < 15)
            printf("mismatch bytes at %lu (+%lu)\n", (unsigned long)off, (unsigned long)len);
   }
   block_device_close(dev);
   file_loader_close(loader);
   free(ref);
   printf("%s %s: %u blocks, %d bad\n", bad ? "FAIL" : "PASS", argv[2], blocks, bad);
   return bad ? 1 : 0;
}
