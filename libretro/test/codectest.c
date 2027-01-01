/* Checks the deflate, zstd, PNG and zip code against vectors made by make_vectors.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <encodings/crc32.h>
#include <encodings/deflate.h>
#include <encodings/rzstd.h>

#include "Common/CommonFuncs.h"
#include "Common/Data/Encoding/Inflate.h"
#include "Common/Data/Format/PNGLoad.h"
#include "GPU/Common/TexturePack.h"
#include "testutil.h"

typedef struct buffer
{
   uint8_t *data;
   size_t size;
} buffer_t;

static const char *dir;
static int fails;

#define CHECK(c, what) do { if (!(c)) { fails++; printf("FAIL: "); printf what; printf("\n"); } } while (0)

/* A file of the vectors, dir/<folder><name><ext> */
static const char *path_of(const char *folder, const char *name, const char *ext)
{
   static char path[4096];

   if (strlen(dir) + strlen(folder) + strlen(name) + strlen(ext) + 2 > sizeof(path))
   {
      printf("FAIL: path too long\n");
      exit(1);
   }
   sprintf(path, "%s/%s%s%s", dir, folder, name, ext);
   return path;
}

static buffer_t load(const char *folder, const char *name, const char *ext)
{
   buffer_t b;

   b.data = test_read(path_of(folder, name, ext), &b.size);
   return b;
}

static bool same(const buffer_t *b, const void *data, size_t size)
{
   return b->size == size && !memcmp(b->data, data, size);
}

typedef int (*process_t)(void *stream, size_t *rd, size_t *wr);
typedef void (*set_out_t)(void *stream, uint8_t *out, size_t size);

/* What the stream gives until its end, in a buffer that grows. Each new window follows the last. */
static bool run_to_end(void *stream, buffer_t *out, size_t room, process_t process, set_out_t set_out)
{
   size_t used = 0;

   if (room < 4096)
      room = 4096;
   out->data = (uint8_t *)test_alloc(room);
   out->size = 0;
   for (;;)
   {
      size_t rd = 0, wr = 0;
      int status;

      set_out(stream, out->data + used, room - used);
      status = process(stream, &rd, &wr);
      used += wr;
      if (status == RDEFLATE_PROCESS_END)
         break;
      if (status != RDEFLATE_PROCESS_NEXT)
         return false;
      if (used == room)
      {
         uint8_t *more = (uint8_t *)test_alloc(room * 2);

         memcpy(more, out->data, used);
         free(out->data);
         out->data = more;
         room *= 2;
      }
      else if (rd == 0 && wr == 0)
         return false;  /* input ran out before the end of the stream */
   }
   out->size = used;
   return true;
}

static bool compress_buffer(const buffer_t *in, buffer_t *out, int level, int window_bits)
{
   void *stream = rdeflate_new(level, window_bits);
   bool ok;

   out->data = NULL;
   if (!stream)
      return false;
   rdeflate_set_in(stream, in->data, in->size);
   rdeflate_finish(stream);
   ok = run_to_end(stream, out, in->size / 2 + 64, rdeflate_process, rdeflate_set_out);
   rdeflate_free(stream);
   return ok;
}

/* Whether it is a stream of what is in want */
static bool decompresses_to(const buffer_t *in, const buffer_t *want)
{
   void *stream = in->size ? rinflate_new(47) : NULL;
   buffer_t out;
   bool ok;

   if (!stream)
      return false;
   rinflate_set_in(stream, in->data, in->size);
   ok = run_to_end(stream, &out, in->size * 4, rinflate_process, rinflate_set_out) && same(want, out.data, out.size);
   rinflate_free(stream);
   free(out.data);
   return ok;
}

static void test_inflate(const char *n, const buffer_t *raw, const char *ext, int wb, void *reused)
{
   buffer_t c = load("in/", n, ext);
   const size_t room = raw->size + 16;
   uint8_t *out = (uint8_t *)test_alloc(room);
   size_t used = 0;
   int64_t got = InflateBuffer(wb, c.data, c.size, out, room, &used);
   int pass;

   CHECK(got == (int64_t)raw->size && !memcmp(out, raw->data, raw->size), ("inflate %s%s wb=%d got=%ld", n, ext, wb, (long)got));
   CHECK(used == c.size, ("inflate %s%s consumed %lu of %lu", n, ext, (unsigned long)used, (unsigned long)c.size));
   /* Reuse across fixed/dynamic/stored blocks and wrapper changes. Fixed
    * tables may survive reset, but dynamic/error paths must invalidate them. */
   for (pass = 0; reused && pass < 3; ++pass)
   {
      size_t rd = 0, wrote = 0;
      int result;

      rinflate_reset(reused, wb);
      rinflate_set_in(reused, c.data, c.size);
      rinflate_set_out(reused, out, room);
      result = rinflate_process(reused, &rd, &wrote);
      CHECK(result == RDEFLATE_PROCESS_END && same(raw, out, wrote), ("reused inflate %s%s pass=%d", n, ext, pass));
   }
   if (raw->size)
   {
      /* One byte short must fail, not truncate. */
      got = InflateBuffer(wb, c.data, c.size, out, raw->size - 1, NULL);
      CHECK(got < 0, ("inflate %s%s short output accepted", n, ext));
      got = InflateBuffer(wb, c.data, c.size / 2, out, room, NULL);
      CHECK(got < 0, ("inflate %s%s truncated input accepted", n, ext));
   }
   free(out);
   free(c.data);
}

static void test_zstd(const char *n, const buffer_t *raw)
{
   static const char *levels[] = { ".l1.zst", ".l3.zst", ".l9.zst", ".l19.zst" };
   const size_t room = raw->size + 1, bound = rzstd_compress_bound(raw->size);
   uint8_t *out = (uint8_t *)test_alloc(room), *enc = (uint8_t *)test_alloc(bound);
   size_t wrote, enc_size = 0;
   int i, r;

   for (i = 0; i < (int)ARRAY_SIZE(levels); i++)
   {
      buffer_t c = load("in/", n, levels[i]);

      wrote = 0;
      r = rzstd_decode(out, room, c.data, c.size, &wrote);
      CHECK(r == RZSTD_PROCESS_END && same(raw, out, wrote), ("rzstd decode %s%s", n, levels[i]));
      free(c.data);
   }
   r = rzstd_encode(enc, bound, raw->data, raw->size, 3, &enc_size);
   CHECK(r == RZSTD_PROCESS_END, ("rzstd encode %s", n));
   CHECK(test_write(path_of("out_", n, ".zst"), enc, enc_size), ("write %s.zst", n));
   memset(out, 0, room);
   wrote = 0;
   r = rzstd_decode(out, room, enc, enc_size, &wrote);
   CHECK(r == RZSTD_PROCESS_END && same(raw, out, wrote), ("rzstd roundtrip %s", n));
   free(out);
   free(enc);
}

static void test_raw(const char *n, void *reused)
{
   static const struct { const char *ext; int wb; } formats[] =
   {
      { ".deflate", -15 }, { ".fixed", -15 }, { ".zlib", 15 }, { ".gz", 31 }, { ".zlib", 47 }, { ".gz", 47 }
   };
   buffer_t raw = load("in/", n, ".raw"), c, z;
   unsigned long adler = 1, crc = 1;
   int i;

   for (i = 0; i < (int)ARRAY_SIZE(formats); i++)
      test_inflate(n, &raw, formats[i].ext, formats[i].wb, reused);

   c = load("in/", n, ".zlib");
   CHECK(decompresses_to(&c, &raw), ("decompress zlib %s", n));
   free(c.data);
   if (raw.size)
   {
      c = load("in/", n, ".gz");
      CHECK(decompresses_to(&c, &raw), ("decompress gz %s", n));
      free(c.data);
      CHECK(compress_buffer(&raw, &z, 9, 15) && decompresses_to(&z, &raw), ("zlib roundtrip %s", n));
      free(z.data);
      CHECK(compress_buffer(&raw, &z, 6, 31) && decompresses_to(&z, &raw), ("gzip roundtrip %s", n));
      CHECK(test_write(path_of("out_", n, ".gz"), z.data, z.size), ("write %s.gz", n));
      free(z.data);
   }
   c = load("in/", n, ".adler");
   sscanf((const char *)c.data, "%lx", &adler);
   free(c.data);
   c = load("in/", n, ".crc");
   sscanf((const char *)c.data, "%lx", &crc);
   free(c.data);
   CHECK(Adler32(1, raw.data, raw.size) == (uint32_t)adler, ("adler32 %s", n));
   CHECK(encoding_crc32(0, raw.data, raw.size) == (uint32_t)crc, ("crc32 %s", n));
   test_zstd(n, &raw);
   free(raw.data);
}

static void test_png(const char *n)
{
   buffer_t p = load("png/", n, ".png"), want = load("png/", n, ".png.rgba");
   int w = 0, h = 0, w2 = 0, h2 = 0;
   unsigned char *img = NULL, *img2 = NULL;
   const bool ok = pngLoadPtr(p.data, p.size, &w, &h, &img, PNG_MAX_SIZE, PNG_MAX_SIZE);

   CHECK(ok && same(&want, img, (size_t)w * h * 4), ("png decode %s (%d %dx%d)", n, ok, w, h));
   if (ok)
   {
      size_t enc_size = 0;
      unsigned char *enc = pngEncode(img, w, h, 4, &enc_size);

      CHECK(enc != NULL, ("png encode %s", n));
      CHECK(pngLoadPtr(enc, enc_size, &w2, &h2, &img2, PNG_MAX_SIZE, PNG_MAX_SIZE) && w2 == w && h2 == h &&
            !memcmp(img, img2, (size_t)w * h * 4), ("png roundtrip %s", n));
      CHECK(test_write(path_of("out_", n, ".png"), enc, enc_size), ("write %s.png", n));
      free(enc);
      free(img2);
      /* Too large for the caller's limits is refused. */
      CHECK(!pngLoadPtr(p.data, p.size, &w2, &h2, &img2, w - 1, h), ("png limit %s", n));
   }
   free(img);
   /* Truncated file fails cleanly. */
   CHECK(!pngLoadPtr(p.data, p.size / 2, &w, &h, &img, PNG_MAX_SIZE, PNG_MAX_SIZE), ("png truncated %s", n));
   free(p.data);
   free(want.data);
}

typedef struct listing
{
   int count;
   bool known;
} listing_t;

static void list_file(void *arg, const char *name)
{
   static const char *names[] = { "empty.txt", "textures.ini" };
   listing_t *list = (listing_t *)arg;

   if (list->count >= (int)ARRAY_SIZE(names) || strcmp(name, names[list->count]))
      list->known = false;
   list->count++;
}

static void test_zip(void)
{
   texture_pack_t *pack = texture_pack_open(dir);
   listing_t list = { 0, true };
   buffer_t want;
   size_t size = 0;
   u8 *d;

   CHECK(pack && texture_pack_is_zip(pack), ("zip open"));
   if (!pack)
      return;
   d = texture_pack_read(pack, "dir/sub/deflated.txt", &size);
   want = load("in/", "text", ".raw");
   CHECK(d && same(&want, d, size) && d[size] == 0, ("zip deflated read"));
   free(d);
   free(want.data);
   d = texture_pack_read(pack, "DIR/stored.BIN", &size);
   want = load("in/", "rand", ".raw");
   CHECK(d && size == 5000 && want.size >= size && !memcmp(d, want.data, size), ("zip stored nocase read"));
   free(d);
   free(want.data);
   CHECK(!texture_pack_read(pack, "missing", &size) && !texture_pack_read(pack, "dir/sub", &size), ("zip missing"));
   texture_pack_list(pack, list_file, &list);
   CHECK(list.count == 2 && list.known, ("zip listing %d", list.count));
   d = texture_pack_read(pack, "empty.txt", &size);
   CHECK(d && size == 0, ("zip empty file"));
   free(d);
   texture_pack_close(pack);
}

int main(int argc, char **argv)
{
   static const char *names[] = { "text", "rand", "zero", "small", "empty" };
   static const char *pngs[] = { "rgba", "rgb", "gray", "graya", "pal", "paltrns", "solid", "gray16" };
   void *reused = rinflate_new(-15);
   int i;

   if (argc < 2)
   {
      printf("usage: codectest <folder of make_vectors.py>\n");
      return 2;
   }
   dir = argv[1];
   CHECK(reused, ("allocate reused inflate stream"));
   for (i = 0; i < (int)ARRAY_SIZE(names); i++)
      test_raw(names[i], reused);
   rinflate_free(reused);
   for (i = 0; i < (int)ARRAY_SIZE(pngs); i++)
      test_png(pngs[i]);
   test_zip();
   printf("%s (%d failures)\n", fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
