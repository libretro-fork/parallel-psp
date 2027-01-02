/* Disc images of every kind that no tool makes, or none that is around: wrapped in a DVD-R
 * image, encrypted in a PBP, damaged. With the loaders they are read through, and the
 * directories in them. Files are left in the directory given, for blocktest. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "Common/File/PositionalFile.h"
#include "Common/LogC.h"
#include "Common/Thread/Parking.h"
#include "Common/Thread/Workers.h"
#include "Core/ELF/PBPReader.h"
#include "Core/ELF/SfoFind.h"
#include "Core/FileSystems/DiscReads.h"
#include "Core/FileSystems/IsoImage.h"
#include "Core/Loaders.h"
#include "ext/libkirk/amctrl.h"

/* Nothing is logged. */
void GenericLog(int type, int level, const char *file, int line,
      const char *fmt, ...)
{
   (void)type; (void)level; (void)file; (void)line; (void)fmt;
}
static int read_errors;
void notify_disc_read_error(const char *path)
{
   (void)path;
   read_errors++;
}
void SetCurrentThreadName(const char *name) { (void)name; }

#define SECTOR  2048
#define SECTORS 400
#define BYTES   (SECTORS * SECTOR)

static uint8_t     image[BYTES];
static uint8_t     work[BYTES * 2 + 65536];
static uint8_t     got[BYTES + SECTOR];
static uint32_t    seed = 1;
static int         failures;
static const char *dir;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL: disctest: line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static uint32_t next_random(void)
{
   seed = seed * 1664525u + 1013904223u;
   return seed ^ (seed >> 15);
}

static void put32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)v;
   p[1] = (uint8_t)(v >> 8);
   p[2] = (uint8_t)(v >> 16);
   p[3] = (uint8_t)(v >> 24);
}

static void put16(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)v;
   p[1] = (uint8_t)(v >> 8);
}

/* A loader for bytes in memory */

typedef struct
{
   file_loader_t  base;
   const uint8_t *data;
   int            reads;
   int            fail_after;  /* reads, 0 for never */
} memory_loader_t;

static size_t memory_read(file_loader_t *base, int64_t pos, void *data, size_t bytes)
{
   memory_loader_t *loader = (memory_loader_t*)base;
   loader->reads++;
   if (loader->fail_after && loader->reads > loader->fail_after)
      return 0;
   if (pos < 0 || pos >= base->size)
      return 0;
   if (bytes > (size_t)(base->size - pos))
      bytes = (size_t)(base->size - pos);
   memcpy(data, loader->data + pos, bytes);
   return bytes;
}

static void memory_close(file_loader_t *base) { (void)base; }

static void memory_loader(memory_loader_t *loader, const uint8_t *data, size_t size)
{
   memset(loader, 0, sizeof(*loader));
   loader->base.read      = memory_read;
   loader->base.close     = memory_close;
   loader->base.path      = "memory";
   loader->base.extension = "";
   loader->base.size      = (int64_t)size;
   loader->base.exists    = true;
   loader->data           = data;
}

static void save(const char *name, const uint8_t *data, size_t size)
{
   char  path[1024];
   FILE *file;
   snprintf(path, sizeof(path), "%s/%s", dir, name);
   file = fopen(path, "wb");
   CHECK(file && fwrite(data, 1, size, file) == size);
   if (file)
      fclose(file);
}

/* ISO9660 */

static uint8_t *add_record(uint8_t *p, const char *name, size_t name_len, uint32_t sector, uint32_t size, int flags)
{
   static const uint8_t date[7] = { 105, 3, 24, 13, 7, 59, 36 };
   p[0]  = (uint8_t)((33 + name_len + 1) & ~(size_t)1);
   put32(p + 2, sector);
   put32(p + 10, size);
   memcpy(p + 18, date, sizeof(date));
   p[25] = (uint8_t)flags;
   p[32] = (uint8_t)name_len;
   memcpy(p + 33, name, name_len);
   return p + p[0];
}

static void add_volume(uint8_t *disc, const char *system, uint32_t root, uint32_t root_size)
{
   uint8_t *desc = disc + 16 * SECTOR;
   memset(desc, 0, SECTOR);
   memcpy(desc, "\1CD001\1", 7);
   memset(desc + 8, ' ', 32);
   memcpy(desc + 8, system, strlen(system));
   add_record(desc + 156, "", 1, root, root_size, 2);
}

/* PSP_GAME with its files, and a directory of two sectors. */
static void make_image(void)
{
   uint8_t *p;
   size_t   i;
   int      n;
   for (i = 0; i < BYTES; i++)
      image[i] = (uint8_t)("abcdefghijklmnop"[next_random() & 15] ^ (i >> 12));
   memset(image + 256 * SECTOR, 0, SECTOR);
   for (i = 20; i < 24; i++)
      memset(image + i * SECTOR, 0, SECTOR);
   add_volume(image, "PSP GAME", 20, SECTOR);

   p = image + 20 * SECTOR;
   p = add_record(p, "\0", 1, 20, SECTOR, 2);
   p = add_record(p, "\1", 1, 20, SECTOR, 2);
   p = add_record(p, "PSP_GAME", 8, 21, SECTOR, 2);
   p = add_record(p, "UMD_DATA.BIN;1", 14, 40, 48, 0);
   p = add_record(p, "FAR.BIN;1", 9, SECTORS - 1, 5 * SECTOR, 0);  /* past the end */

   p = image + 21 * SECTOR;
   p = add_record(p, "\0", 1, 21, SECTOR, 2);
   p = add_record(p, "\1", 1, 20, SECTOR, 2);
   p = add_record(p, "MANY", 4, 22, 2 * SECTOR, 2);
   p = add_record(p, "PARAM.SFO", 9, 41, 1000, 0);

   p = image + 22 * SECTOR;
   for (n = 0; n < 90; n++)
   {
      char name[16];
      if (p + 48 > image + 23 * SECTOR && p < image + 23 * SECTOR)
         p = image + 23 * SECTOR;
      snprintf(name, sizeof(name), "F%03d.DAT;1", n);
      p = add_record(p, name, strlen(name), 50 + n, 100 + n, 0);
   }
}

static void test_iso(void)
{
   memory_loader_t    loader;
   char               error[256];
   char               path[64];
   const char        *why;
   const iso_entry_t *entry;
   block_device_t    *device;
   iso_image_t       *iso;
   int                n = 0;

   memory_loader(&loader, image, BYTES);
   device = block_device_open(&loader.base, error, sizeof(error));
   CHECK(device && device->num_blocks == SECTORS);
   iso    = iso_image_open(device, &why);
   CHECK(iso != NULL);
   if (!iso)
      return;

   entry = iso_image_find_str(iso, "");
   CHECK(entry == &iso->whole && entry->size == SECTORS);
   CHECK(iso_image_find_str(iso, "/") == &iso->root && iso_image_find_str(iso, "./") == &iso->root);
   entry = iso_image_find_str(iso, "/PSP_GAME/PARAM.SFO");
   CHECK(entry && entry->first_sector == 41 && entry->size == 1000 && !entry->is_directory);
   /* 2005-03-24 13:07:59, 9 hours east */
   CHECK(entry && entry->record_time == 1111637279);
   CHECK(entry == iso_image_find_str(iso, "PSP_GAME/PARAM.SFO"));
   CHECK(!iso_image_find_str(iso, "/PSP_GAME/PARAM.SF"));
   CHECK(!iso_image_find_str(iso, "/PSP_GAME/PARAM.SFO/X"));
   CHECK(!iso_image_find_str(iso, "/PSP_GAME//PARAM.SFO"));
   CHECK(iso_image_find_str(iso, "/PSP_GAME/") == iso_image_find_str(iso, "PSP_GAME"));
   CHECK(iso_image_find_str(iso, "/UMD_DATA.BIN") != NULL);

   entry = iso_image_find_str(iso, "/PSP_GAME/MANY");
   CHECK(entry && entry->is_directory && entry->valid);
   for (entry = entry ? entry->children : NULL; entry; entry = entry->next, n++)
   {
      char want[32];
      snprintf(want, sizeof(want), "/PSP_GAME/MANY/F%03d.DAT", n);
      CHECK(iso_entry_path(entry, path, sizeof(path)) == strlen(want) && !strcmp(path, want));
      CHECK(entry->size == 100 + n);
   }
   CHECK(n == 90);
   CHECK(iso_entry_path(&iso->root, path, sizeof(path)) == 0 && path[0] == '\0');
   path[0] = 'x';
   CHECK(iso_entry_path(iso_image_find_str(iso, "/PSP_GAME"), path, 9) == 9 && path[0] == 'x');

   /* Clamped to what there is, and the user is told, once. */
   read_errors = 0;
   entry       = iso_image_find_str(iso, "/FAR.BIN");
   CHECK(entry && entry->size == SECTOR);
   iso_image_close(iso);
   block_device_close(device);
}

/* Any run of sectors or bytes is as in want. */
static void check_reads(const char *name, block_device_t *device, const uint8_t *want, int count)
{
   int i;
   for (i = 0; i < count; i++)
   {
      const uint32_t first = next_random() % SECTORS;
      const uint32_t n     = 1 + next_random() % (i & 1 ? 4 : SECTORS - first);
      const uint32_t in    = n < SECTORS - first ? n : SECTORS - first;
      const uint32_t pos   = next_random() % BYTES;
      const uint32_t len   = next_random() % (i & 2 ? 5000 : BYTES - pos);
      const uint32_t left  = len < BYTES - pos ? len : BYTES - pos;
      size_t         j;
      memset(got, 0xEE, sizeof(got));
      if (block_device_read_blocks(device, first, in, got) != true || memcmp(got, want + first * SECTOR, in * SECTOR))
      {
         printf("FAIL: disctest: %s: %u blocks at %u\n", name, in, first);
         failures++;
         return;
      }
      for (j = in * SECTOR; j < in * SECTOR + 16; j++)
         CHECK(got[j] == 0xEE);
      if (block_device_read_bytes(device, pos, left, got) != true || memcmp(got, want + pos, left))
      {
         printf("FAIL: disctest: %s: %u bytes at %u\n", name, left, pos);
         failures++;
         return;
      }
   }
   /* Past the end: zeroes, and false. */
   memset(got, 0xEE, sizeof(got));
   CHECK(!block_device_read_blocks(device, SECTORS, 1, got) && got[0] == 0 && got[SECTOR - 1] == 0 && got[SECTOR] == 0xEE);
}

static void check_image(const char *name, const uint8_t *data, size_t size, bool is_disc)
{
   memory_loader_t loader;
   char            error[256];
   block_device_t *device;
   save(name, data, size);
   memory_loader(&loader, data, size);
   device = block_device_open(&loader.base, error, sizeof(error));
   if (!device)
   {
      printf("FAIL: disctest: %s: %s\n", name, error);
      failures++;
      return;
   }
   CHECK(device->num_blocks == SECTORS && device->size == BYTES && device->is_disc == is_disc);
   check_reads(name, device, image, is_disc ? 600 : 60);
   block_device_close(device);
}

/* USER_L0.IMG and USER_L1.IMG in an ISO9660 image */
static size_t make_iso_wrapper(uint32_t first_layer)
{
   uint8_t *p;
   memset(work, 0, sizeof(work));
   add_volume(work, "WRAPPER", 20, SECTOR);
   p = work + 20 * SECTOR;
   p = add_record(p, "\0", 1, 20, SECTOR, 2);
   p = add_record(p, "\1", 1, 20, SECTOR, 2);
   p = add_record(p, "USER_L0.IMG;1", 13, 30, first_layer * SECTOR, 0);
   if (first_layer != SECTORS)
      p = add_record(p, "USER_L1.IMG;1", 13, 40 + first_layer, BYTES - first_layer * SECTOR, 0);
   memcpy(work + 30 * SECTOR, image, first_layer * SECTOR);
   memcpy(work + (40 + first_layer) * SECTOR, image + first_layer * SECTOR, BYTES - first_layer * SECTOR);
   return (45 + SECTORS) * SECTOR;
}

static void udf_file_entry(uint32_t sector, uint32_t attr_len, uint32_t size, uint32_t position)
{
   uint8_t *p = work + sector * SECTOR;
   put16(p, 0x0105);
   put32(p + 0xA8, attr_len);
   put32(p + 0xAC, 8);
   put32(p + 0xB0 + attr_len, size);
   put32(p + 0xB0 + attr_len + 4, position);
}

static uint8_t *udf_name(uint8_t *p, const char *name, int bits, uint32_t position)
{
   const size_t len  = strlen(name);
   const size_t size = 1 + len * bits / 8;
   size_t       i;
   put16(p, 0x0101);
   put16(p + 10, (uint32_t)(22 + size));
   p[19] = (uint8_t)size;
   put32(p + 20, SECTOR);
   put32(p + 24, position);
   p[38] = (uint8_t)bits;
   for (i = 0; i < len; i++)
      p[39 + i * bits / 8 + (bits == 16)] = (uint8_t)name[i];
   return p + ((38 + size + 3) & ~(size_t)3);
}

/* and in a UDF one, with a partition from sector 260 on */
static size_t make_udf_wrapper(uint32_t first_layer, int bits)
{
   uint8_t *p;
   const uint32_t part = 260;
   memset(work, 0, sizeof(work));
   p = work + 256 * SECTOR;
   put16(p, 0x0002);
   put32(p + 16, 4 * SECTOR);
   put32(p + 20, 32);
   put16(work + 32 * SECTOR, 0x0001);
   put16(work + 33 * SECTOR, 0x0005);
   put32(work + 33 * SECTOR + 188, part);
   put16(work + 34 * SECTOR, 0x0006);
   put32(work + 34 * SECTOR + 252, 3);
   p = work + (part + 3) * SECTOR;
   put16(p, 0x0100);
   put32(p + 400, SECTOR);
   put32(p + 404, 5);
   udf_file_entry(part + 5, 0, 300, 6);
   p = work + (part + 6) * SECTOR;
   p = udf_name(p, "", 8, 5);
   p = udf_name(p, "USER_L0.IMG", bits, 7);
   p = udf_name(p, "USER_L1.IMG", bits, 8);
   udf_file_entry(part + 7, 128, first_layer * SECTOR, 10);
   udf_file_entry(part + 8, 0, BYTES - first_layer * SECTOR, 12 + first_layer);
   memcpy(work + (part + 10) * SECTOR, image, first_layer * SECTOR);
   memcpy(work + (part + 12 + first_layer) * SECTOR, image + first_layer * SECTOR, BYTES - first_layer * SECTOR);
   return (part + 14 + SECTORS) * SECTOR;
}

/* LZRC of literals only, to have some of it */

typedef struct
{
   uint8_t *out;
   size_t   pos;
   size_t   max;
   uint64_t low;
   uint32_t range;
   uint8_t  literal[8][256];
   uint8_t  match[8][8];
   uint8_t  len[8][31];
} lzrc_t;

static void lzrc_shift(lzrc_t *rc)
{
   size_t i = rc->pos;
   if (rc->low >> 32)
      while (++rc->out[--i] == 0)
         ;
   if (rc->pos < rc->max)
      rc->out[rc->pos++] = (uint8_t)(rc->low >> 24);
   rc->low = (rc->low & 0xFFFFFF) << 8;
}

static void lzrc_normalize(lzrc_t *rc)
{
   if (rc->range < 0x01000000)
   {
      rc->range <<= 8;
      lzrc_shift(rc);
   }
}

static void lzrc_bit(lzrc_t *rc, uint8_t *prob, int bit)
{
   uint32_t bound;
   lzrc_normalize(rc);
   bound  = (rc->range >> 8) * *prob;
   *prob  = (uint8_t)(*prob - (*prob >> 3));
   if (bit)
   {
      rc->range = bound;
      *prob     = (uint8_t)(*prob + 31);
   }
   else
   {
      rc->low   += bound;
      rc->range -= bound;
   }
}

/* The size, or max if it isn't smaller. */
static size_t lzrc_compress(uint8_t *out, size_t max, const uint8_t *in, size_t size)
{
   static lzrc_t rc;
   size_t        i;
   int           j, last = 0;
   memset(&rc, 0, sizeof(rc));
   memset(rc.literal, 0x80, sizeof(rc.literal));
   memset(rc.match, 0x80, sizeof(rc.match));
   memset(rc.len, 0x80, sizeof(rc.len));
   rc.out   = out;
   rc.max   = max;
   rc.range = 0xFFFFFFFF;
   out[0]   = 0;
   rc.pos   = 1;
   for (i = 0; i < size; i++)
   {
      int number = 1;
      lzrc_bit(&rc, &rc.match[0][0], 0);
      for (j = 7; j >= 0; j--)
      {
         const int bit = (in[i] >> j) & 1;
         lzrc_bit(&rc, &rc.literal[last & 7][number], bit);
         number = number * 2 + bit;
      }
      last = in[i];
   }
   /* A match of length 0xFF ends it. */
   for (j = 0; j < 8; j++)
      lzrc_bit(&rc, &rc.match[0][j], 1);
   {
      uint8_t *len = &rc.len[0][(6 << 2) + ((size << 6) & 3)];
      lzrc_bit(&rc, len + 3, 1);
      lzrc_bit(&rc, len + 3, 1);
      lzrc_normalize(&rc);
      rc.range >>= 2;  /* 1 is the lower half */
      lzrc_bit(&rc, len + 0, 1);
      lzrc_bit(&rc, len + 1, 1);
      lzrc_bit(&rc, len + 2, 1);
   }
   for (j = 0; j < 4; j++)
      lzrc_shift(&rc);
   return rc.pos;
}

/* An encrypted image in a PBP: blocks as they are or compressed, and either encrypted or not */
static size_t make_np(void)
{
   enum { PSAR = 0x400, BLOCK = 16, BLOCKS = SECTORS / BLOCK };
   static uint8_t packed[BLOCK * SECTOR];
   uint8_t        version_key[16], header_key[16], mac[16], buf[0x14 + 16];
   uint8_t       *header = work + PSAR;
   uint8_t       *table  = header + 0x100;
   uint32_t       pos    = 0x100 + BLOCKS * 32;
   int            i, j, compressed = 0;
   MAC_KEY        mac_key;
   CIPHER_KEY     key;

   memset(work, 0, sizeof(work));
   memcpy(work, "\0PBP", 4);
   put32(work + 4, 0x00010000);
   for (i = 0; i < 8; i++)
      put32(work + 8 + i * 4, i == 7 ? PSAR : 0x28);
   memcpy(header, "NPUMDIMG", 8);
   put32(header + 0x0c, BLOCK);
   for (i = 0; i < 16; i++)
   {
      version_key[i]   = (uint8_t)next_random();
      header[0xa0 + i] = (uint8_t)next_random();
   }
   put32(header + 0x54, 0);
   put32(header + 0x64, SECTORS - 1);
   put32(header + 0x6c, 0x100);
   memcpy(header_key, header + 0xa0, 16);
   sceDrmBBCipherInit(&key, 1, header_key, version_key, 0);
   sceDrmBBCipherUpdate(&key, header + 0x40, 0x60);

   /* What of the header makes for that version key */
   sceDrmBBMacInit(&mac_key, 3);
   sceDrmBBMacUpdate(&mac_key, header, 0xc0);
   sceDrmBBMacFinal(&mac_key, mac, NULL);
   for (i = 0; i < 16; i++)
      buf[i] = mac[i] ^ version_key[i];
   kirk4(buf + 0x14, buf, 16, 0x38);
   kirk4(header + 0xc0, buf + 0x14, 16, 0x63);

   for (i = 0; i < BLOCKS; i++)
   {
      const uint8_t *data = image + i * BLOCK * SECTOR;
      uint8_t       *entry = table + i * 32;
      const int      flag  = i % 3 == 0 ? 4 : 0;
      size_t         size  = i % 4 == 1 ? sizeof(packed) : lzrc_compress(packed, sizeof(packed), data, sizeof(packed));
      uint32_t       k[4];
      if (size == sizeof(packed))
         memcpy(packed, data, sizeof(packed));
      else
         compressed++;
      if (!flag)
      {
         sceDrmBBCipherInit(&key, 1, header_key, version_key, pos >> 4);
         sceDrmBBCipherUpdate(&key, packed, (int)size);
      }
      memcpy(header + pos, packed, size);
      for (j = 0; j < 4; j++)
      {
         k[j] = next_random();
         put32(entry + j * 4, k[j]);
      }
      put32(entry + 16, pos ^ k[2] ^ k[3]);
      put32(entry + 20, (uint32_t)size ^ k[1] ^ k[2]);
      put32(entry + 24, (uint32_t)flag ^ k[0] ^ k[3]);
      put32(entry + 28, k[0] ^ k[1]);
      pos = (pos + (uint32_t)size + 15) & ~15u;
   }
   CHECK(compressed > BLOCKS / 2);
   return PSAR + pos;
}

/* A CSO of frames kept as they are, all there is to test damage with */
static size_t make_plain_cso(void)
{
   const uint32_t frame = 8192, frames = BYTES / 8192;
   uint32_t       i, pos = 0x18 + (frames + 1) * 4;
   memset(work, 0, sizeof(work));
   memcpy(work, "CISO", 4);
   put32(work + 8, BYTES);
   put32(work + 16, frame);
   work[20] = 1;
   for (i = 0; i <= frames; i++)
      put32(work + 0x18 + i * 4, (pos + i * frame) | (i < frames ? 0x80000000u : 0));
   memcpy(work + pos, image, BYTES);
   return pos + BYTES;
}

/* No damage crashes or reads what isn't there. */
static void test_damage(const uint8_t *data, size_t size, size_t header, int rounds)
{
   uint8_t *copy = (uint8_t*)malloc(size);
   int      round;
   memcpy(copy, data, size);
   for (round = 0; round < rounds; round++)
   {
      memory_loader_t loader;
      char            error[256];
      size_t          where[4];
      int             i;
      block_device_t *device;
      for (i = 0; i < 4; i++)
      {
         where[i]       = next_random() % (i & 1 ? size : header);
         copy[where[i]] = (uint8_t)(i & 2 ? 0xFF : next_random());
      }
      memory_loader(&loader, copy, round & 1 ? size - next_random() % size : size);
      loader.fail_after = round % 5 == 0 ? 1 + next_random() % 20 : 0;
      device = block_device_open(&loader.base, error, sizeof(error));
      if (device)
      {
         const char  *why;
         iso_image_t *iso = iso_image_open(device, &why);
         if (iso)
         {
            iso_image_find_str(iso, "/PSP_GAME/MANY/F001.DAT");
            iso_image_close(iso);
         }
         for (i = 0; i < 8; i++)
         {
            const uint32_t first = i & 1 ? next_random() : next_random() % SECTORS;
            const uint32_t count = 1 + next_random() % 64;
            block_device_read_blocks(device, first, count, got);
            block_device_read_bytes(device, (uint64_t)first * 100, count * 1000, got);
         }
         block_device_close(device);
      }
      for (i = 0; i < 4; i++)
         copy[where[i]] = data[where[i]];
   }
   free(copy);
}

/* A file from many threads, and through the RAM cache */

static positional_file_t *shared_file;
static retro_atomic_int_t thread_errors;

static void read_thread(void *arg)
{
   uint32_t state = (uint32_t)(size_t)arg;
   uint8_t  buf[3000];
   int      i;
   for (i = 0; i < 3000; i++)
   {
      uint32_t pos;
      state = state * 1664525u + 1013904223u;
      pos   = (state >> 8) % (BYTES - sizeof(buf));
      if (  positional_file_read(shared_file, pos, buf, sizeof(buf)) != sizeof(buf)
         || memcmp(buf, image + pos, sizeof(buf)))
         retro_atomic_fetch_add_int(&thread_errors, 1);
   }
}

static void test_files(void)
{
   sthread_t       *threads[12];
   char             path[1024];
   uint8_t          byte;
   file_loader_t   *loader;
   memory_loader_t  memory;
   int              i;

   save("ref.iso", image, BYTES);
   snprintf(path, sizeof(path), "%s/ref.iso", dir);
   shared_file = positional_file_open(path);
   CHECK(shared_file && positional_file_size(shared_file) == BYTES);
   retro_atomic_int_init(&thread_errors, 0);
   for (i = 0; i < 12; i++)
      threads[i] = sthread_create(read_thread, (void*)(size_t)(i + 1));
   for (i = 0; i < 12; i++)
      sthread_join(threads[i]);
   CHECK(retro_atomic_load_acquire_int(&thread_errors) == 0);
   CHECK(positional_file_read(shared_file, BYTES - 1, got, 10) == 1);
   CHECK(positional_file_read(shared_file, BYTES, got, 10) == 0);
   CHECK(positional_file_read(shared_file, 5, &byte, 1) == 1 && byte == image[5]);
   positional_file_close(shared_file);

   for (i = 0; i < 40; i++)
   {
      int j;
      loader = ram_file_loader_open(local_file_loader_open(path));
      CHECK(loader && loader->exists && loader->size == BYTES && !strcmp(loader->extension, ".iso"));
      for (j = 0; j < i; j++)
      {
         const uint32_t pos  = next_random() % BYTES;
         const uint32_t len  = next_random() % (j & 1 ? 300000 : 100);
         const uint32_t want = len < BYTES - pos ? len : BYTES - pos;
         CHECK(file_loader_read(loader, pos, got, len) == want && !memcmp(got, image + pos, want));
      }
      CHECK(file_loader_read(loader, BYTES, got, 1) == 0);
      file_loader_close(loader);
   }
   /* What can't be read isn't made up, and is asked for again. */
   memory_loader(&memory, image, BYTES);
   memory.fail_after = 1;
   loader            = ram_file_loader_open(&memory.base);
   CHECK(file_loader_read(loader, 0, got, 100) == 100);
   CHECK(file_loader_read(loader, BYTES - 100, got, 100) == 0);
   file_loader_close(loader);

   loader = local_file_loader_open("/nothing/there.Iso");
   CHECK(loader && !loader->exists && !strcmp(loader->extension, ".iso") && file_loader_read(loader, 0, got, 1) == 0);
   file_loader_close(loader);
   loader = local_file_loader_open(dir);
   CHECK(loader && loader->exists && loader->is_directory);
   file_loader_close(loader);
}

/* What a file is taken for */
static void check_type(const char *name, const uint8_t *data, size_t size, content_type_t type)
{
   char      path[1024];
   content_t content;
   if (data)
      save(name, data, size);
   snprintf(path, sizeof(path), "%s/%s", dir, name);
   content_open(&content, path);
   if (content.type != type)
   {
      printf("FAIL: disctest: %s is a %d, not a %d: %s\n", name, content.type, type, content.error);
      failures++;
   }
   CHECK((content.device != NULL) == (type == CONTENT_PSP_ISO || (type == CONTENT_PSP_ISO_NP && size > 1000)));
   block_device_close(content.device);
   file_loader_close(content.loader);
}

static size_t make_sfo(uint8_t *sfo, const char *category)
{
   memset(sfo, 0, 0x100);
   memcpy(sfo, "\0PSF\1\1\0\0", 8);
   put32(sfo + 8, 0x40);
   put32(sfo + 12, 0x60);
   put32(sfo + 16, 2);
   put16(sfo + 20 + 0, 0);
   put32(sfo + 20 + 12, 0);
   put16(sfo + 36 + 0, 9);
   put32(sfo + 36 + 12, 8);
   memcpy(sfo + 0x40, "BOOTABLE\0CATEGORY", 18);
   memcpy(sfo + 0x68, category, 3);
   return 0x70;
}

static void test_types(void)
{
   static uint8_t file[0x9000];
   uint8_t        sfo[0x100];
   uint8_t        zip[22];
   size_t         size = make_sfo(sfo, "ME");
   int            i;

   CHECK(sfo_find(sfo, size, "CATEGORY") == 0x68 && sfo_find(sfo, size, "BOOTABLE") == 0x60);
   CHECK(sfo_find(sfo, size, "CATEGOR") < 0 && sfo_find(sfo, 0x68, "CATEGORY") < 0);
   for (i = 0; i < 20000; i++)
   {
      uint8_t bad[0x70];
      memcpy(bad, sfo, sizeof(bad));
      bad[4 + next_random() % 0x34] = (uint8_t)next_random();
      bad[4 + next_random() % 0x34] = (uint8_t)(next_random() & 1 ? 0xFF : 0);
      CHECK(sfo_find(bad, sizeof(bad), "CATEGORY") < (int)sizeof(bad));
   }

   check_type("game.iso", image, BYTES, CONTENT_PSP_ISO);
   check_type("game.dat", image, BYTES, CONTENT_PSP_ISO);
   check_type("none.iso", NULL, 0, CONTENT_ERROR);
   check_type("junk.iso", image + 4096, 0x9000, CONTENT_UNKNOWN_ISO);
   check_type("junk.txt", image + 4096, 100, CONTENT_UNKNOWN);
   check_type("junk.7z", image + 4096, 100, CONTENT_ARCHIVE_7Z);
   check_type("a.elf", (const uint8_t*)"\x7F" "ELF", 5, CONTENT_PSP_ELF);
   check_type("a.txt", (const uint8_t*)"\x7F" "ELF", 5, CONTENT_UNKNOWN_ELF);
   check_type("EBOOT.BIN", (const uint8_t*)"~PSP", 5, CONTENT_PSP_ELF);
   check_type("a.ppst", image, 10, CONTENT_SAVESTATE);
   check_type("a.ppdmp", (const uint8_t*)"PPSSPPGE", 9, CONTENT_GE_DUMP);
   check_type(".", NULL, 0, CONTENT_NORMAL_DIRECTORY);
   memset(zip, 0, sizeof(zip));
   memcpy(zip, "PK\5\6", 4);
   check_type("empty.zip", zip, sizeof(zip), CONTENT_ARCHIVE_ZIP);

   memcpy(file, image + 16 * SECTOR, SECTOR);
   memset(work, 0, 0x9000);
   memcpy(work + 0x8000, file, SECTOR);
   memcpy(work + 0x8008, "UMD VIDEO  ", 11);
   check_type("video.iso", work, 0x9000, CONTENT_PSP_UMD_VIDEO_ISO);
   memcpy(work + 0x8008, "PLAYSTATION", 11);
   check_type("ps1.iso", work, 0x9000, CONTENT_PSX_ISO);
   memcpy(work + 0x8008, "SOMETHING  ", 11);
   check_type("other.iso", work, 0x9000, CONTENT_UNKNOWN_ISO);

   /* PBPs */
   memset(file, 0, 0x300);
   memcpy(file, "\0PBP", 4);
   put32(file + 8, 0x28);
   for (i = 1; i < 8; i++)
      put32(file + 8 + i * 4, i == 7 ? 0x200 : 0x28 + (uint32_t)size);
   memcpy(file + 0x28, sfo, size);
   check_type("ps1.pbp", file, 0x300, CONTENT_PSP_PS1_PBP);
   make_sfo(file + 0x28, "MG");
   check_type("homebrew.pbp", file, 0x300, CONTENT_PSP_PBP);
   memcpy(file + 0x200, "PSISOIMG", 8);
   check_type("ps1b.pbp", file, 0x300, CONTENT_PSP_PS1_PBP);
   memcpy(file + 0x200, "NPUMDIMG", 8);
   check_type("np.pbp", file, 0x300, CONTENT_PSP_ISO_NP);
   {
      memory_loader_t loader;
      pbp_reader_t    pbp;
      memory_loader(&loader, file, 0x300);
      CHECK(pbp_reader_open(&pbp, &loader.base));
      CHECK(pbp_file_size(&pbp, PBP_PARAM_SFO) == size && pbp_file_size(&pbp, PBP_ICON0_PNG) == 0);
      CHECK(pbp_file_size(&pbp, PBP_UNKNOWN_PSAR) == 0x100);
      CHECK(pbp_read_file(&pbp, PBP_UNKNOWN_PSAR, got) == 0x100 && !memcmp(got, "NPUMDIMG", 8));
      put32(file + 8 + 28, 0x1000);
      CHECK(pbp_reader_open(&pbp, &loader.base) && pbp_file_size(&pbp, PBP_UNKNOWN_PSAR) == 0);
   }
}

static void test_lbn(void)
{
   u32 first = 1, size = 1;
   CHECK(iso_parse_lbn("/sce_lbn0x10_size0x100", &first, &size) && first == 0x10 && size == 0x100);
   CHECK(iso_parse_lbn("/sce_lbn/_size1/", &first, &size) && first == 0 && size == 1);
   CHECK(!iso_parse_lbn("/sce_lbn0x10", &first, &size));
}

/* The workers decompress what one thread does, and what is damaged comes out the same way. */
/* A disc whose reads stop where they are until the gate opens. They say in which order they came. */
static retro_atomic_int_t gate;
static uint32_t order[64];
static int ordered;
static bool slow_read_bytes(block_device_t *device, u64 offset, size_t len, uint8_t *out)
{
   parking_wait_for_zero(&gate);
   order[ordered++ % 64] = (uint32_t)offset;
   if (offset == 13)
      block_device_report_error(device);
   memcpy(out, image + offset, len);
   return offset != 13;
}
static bool slow_read_blocks(block_device_t *device, uint32_t first, uint32_t count, uint8_t *out)
{
   return slow_read_bytes(device, (uint64_t)first * SECTOR, (size_t)count * SECTOR, out);
}
static void set_gate(int closed)
{
   retro_atomic_store_release_int(&gate, closed);
   parking_notify(&gate);
}

static void test_reads_alongside(void)
{
   memory_loader_t loader;
   block_device_t  device;
   uint32_t        reads[40];
   int             i;

   memory_loader(&loader, image, BYTES);
   memset(&device, 0, sizeof(device));
   device.read_bytes     = slow_read_bytes;
   device.read_blocks    = slow_read_blocks;
   device.loader         = &loader.base;
   device.any_thread     = true;
   device.worth_a_thread = 1000;
   parking_init();
   retro_atomic_int_init(&gate, 0);
   read_errors = 0;

   /* Without the thread, at once */
   CHECK(!disc_read_start(&device, 3, 2000, got) && !memcmp(got, image + 3, 2000));
   disc_read_wait(0);
   disc_reads_open();
   disc_reads_open();
   disc_reads_close();
   /* As are small ones */
   CHECK(!disc_read_start(&device, 5, 999, got) && !memcmp(got, image + 5, 999));
   ordered = 0;

   /* This goes on while the disc doesn't. */
   set_gate(1);
   memset(got, 0xEE, sizeof(got));
   reads[0] = disc_read_start(&device, 7, 1000, got);
   reads[1] = disc_read_start_blocks(&device, 2, 3, got + 1000);
   reads[2] = disc_read_start(&device, 9, 10, got + 10000);
   CHECK(reads[0] && reads[1] && reads[2] && got[0] == 0xEE && got[1000] == 0xEE && got[10000] == 0xEE);
   set_gate(0);
   disc_read_wait(reads[1]);
   CHECK(!memcmp(got, image + 7, 1000) && !memcmp(got + 1000, image + 2 * SECTOR, 3 * SECTOR));
   /* After all others, whatever asks for it */
   CHECK(block_device_read_bytes(&device, 11, 20, got + 20000) && !memcmp(got + 10000, image + 9, 10) && !memcmp(got + 20000, image + 11, 20));
   CHECK(ordered == 4 && order[0] == 7 && order[1] == 2 * SECTOR && order[2] == 9 && order[3] == 11);

   /* More than there is room for, and a bad one, which the user is told of from here */
   ordered = 0;
   for (i = 0; i < 40; i++)
      reads[i] = disc_read_start(&device, i, 1000, got + i * 1000);
   disc_reads_finish();
   for (i = 0; i < 40; i++)
      CHECK(order[i] == (uint32_t)i && !memcmp(got + i * 1000, image + i, 1000));
   for (i = 40; i--; )
      disc_read_wait(reads[i]);
   CHECK(read_errors == 1);
   disc_read_start(&device, 13, 1000, got);
   block_device_close(NULL);
   disc_reads_close();
   CHECK(read_errors == 1 && ordered == 41);
   parking_free();
}

static void test_workers(const char *name, const uint8_t *data, size_t size, int rounds)
{
   enum { MOST = 3 << 19 };
   uint8_t *copy  = (uint8_t*)malloc(size);
   uint8_t *one   = (uint8_t*)malloc(MOST);
   uint8_t *other = (uint8_t*)malloc(MOST);
   int      opened = 0;
   int      round;

   memcpy(copy, data, size);
   for (round = 0; round < rounds; round++)
   {
      memory_loader_t alone_loader, shared_loader;
      block_device_t *alone, *shared;
      char            error[256];
      size_t          where[6];
      const int       damaged = round ? 1 + round % 6 : 0;
      const size_t    left    = round % 8 == 7 ? size - next_random() % (size / 4) : size;
      int             i;
      for (i = 0; i < damaged; i++)
      {
         where[i]       = size / 16 + (next_random() % (size - size / 16));
         copy[where[i]] = (uint8_t)next_random();
      }
      memory_loader(&alone_loader, copy, left);
      memory_loader(&shared_loader, copy, left);
      workers_stop();
      alone = block_device_open(&alone_loader.base, error, sizeof(error));
      workers_start(4);
      shared = block_device_open(&shared_loader.base, error, sizeof(error));
      CHECK(!alone == !shared && (round || alone));
      for (i = 0; alone && shared && i < 6; i++)
      {
         const uint64_t at  = ((uint64_t)next_random() << 8) % alone->size;
         const size_t   len = 1 + next_random() % (i & 1 ? MOST : 200000);
         const uint32_t n   = 1 + next_random() % (MOST / SECTOR);
         bool           a, b;
         opened = 1;
         a = block_device_read_bytes(alone, at, len, one);
         b = block_device_read_bytes(shared, at, len, other);
         if (a != b || memcmp(one, other, len))
         {
            printf("FAIL: disctest: %s, round %d: %lu bytes at %lu\n", name, round, (unsigned long)len, (unsigned long)at);
            failures++;
         }
         a = block_device_read_blocks(alone, (uint32_t)(at / SECTOR), n, one);
         b = block_device_read_blocks(shared, (uint32_t)(at / SECTOR), n, other);
         if (a != b || memcmp(one, other, (size_t)n * SECTOR))
         {
            printf("FAIL: disctest: %s, round %d: %u blocks at %lu\n", name, round, (unsigned)n, (unsigned long)(at / SECTOR));
            failures++;
         }
      }
      block_device_close(alone);
      block_device_close(shared);
      for (i = 0; i < damaged; i++)
         copy[where[i]] = data[where[i]];
   }
   workers_stop();
   CHECK(opened);
   free(copy);
   free(one);
   free(other);
}

static void test_image_file(const char *path)
{
   FILE    *file = fopen(path, "rb");
   uint8_t *data;
   long     size;

   CHECK(file != NULL);
   if (!file)
      return;
   fseek(file, 0, SEEK_END);
   size = ftell(file);
   rewind(file);
   data = (uint8_t*)malloc(size);
   CHECK(fread(data, 1, size, file) == (size_t)size);
   fclose(file);
   test_workers(path, data, size, 9);
   free(data);
}

int main(int argc, char **argv)
{
   size_t    size;
   int       i;

   if (argc < 2)
   {
      printf("usage: disctest directory [image ...]\n");
      return 2;
   }
   dir = argv[1];
   make_image();
   test_iso();
   test_lbn();
   check_image("plain.iso", image, BYTES, true);
   size = make_iso_wrapper(SECTORS);
   check_image("wrap1.iso", work, size, true);
   size = make_iso_wrapper(150);
   check_image("wrap2.iso", work, size, true);
   test_damage(work, size, 21 * SECTOR, 3000);
   size = make_udf_wrapper(170, 8);
   check_image("udf8.iso", work, size, true);
   test_damage(work + 0, size, 268 * SECTOR, 3000);
   size = make_udf_wrapper(170, 16);
   check_image("udf16.iso", work, size, true);
   size = make_plain_cso();
   check_image("plain.cso", work, size, true);
   test_damage(work, size, 0x18 + 104 * 4, 3000);
   test_workers("plain.cso", work, size, 40);
   size = make_np();
   check_image("np.iso", work, size, false);
   check_type("demo.pbp", work, size, CONTENT_PSP_ISO_NP);
   test_damage(work, size, 0x400 + 0x100 + 25 * 32, 150);
   test_workers("demo.pbp", work, size, 20);
   test_damage(image, BYTES, 24 * SECTOR, 3000);
   test_reads_alongside();
   test_files();
   test_types();
   for (i = 2; i < argc; i++)
      test_image_file(argv[i]);
   printf("disctest: %d failures\n", failures);
   return failures != 0;
}
