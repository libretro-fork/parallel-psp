/* The firmware from the updater on a disc. The archives are made here, as the ones without
 * encryption are; what a real one's decrypters do is stood in for. With a directory to write in. */

#include "../../Core/Util/Updater.c"

static int failures;
#define CHECK(what) \
   do { if (!(what)) { printf("updatertest: line %d: %s\n", __LINE__, #what); failures++; } } while (0)

Config g_Config;

/* The disc */
static u8 archive[1 << 20];
static u32 archive_size;
static s64 archive_at;
static u8 *sfo_file;
static size_t sfo_size;

bool pspfs_info(const char *path, PSPFileInfo *info)
{
   memset(info, 0, sizeof(*info));
   info->size = archive_size;
   return archive_size && !strcmp(path, DISC_ARCHIVE);
}

bool pspfs_exists(const char *path) { return archive_size && !strcmp(path, DISC_ARCHIVE); }
int pspfs_open(const char *path, int access) { (void)path; (void)access; archive_at = 0; return 1; }
void pspfs_close(u32 handle) { (void)handle; }

s64 pspfs_seek(u32 handle, s32 position, FileMove whence)
{
   (void)handle;
   (void)whence;
   return archive_at = position;
}

s64 pspfs_read(u32 handle, void *data, s64 size, int *usec)
{
   (void)handle;
   (void)usec;
   if (size > archive_size - archive_at)
      size = archive_size - archive_at;
   memcpy(data, archive + archive_at, (size_t)size);
   archive_at += size;
   return size;
}

u8 *pspfs_read_file(const char *path, size_t *size, bool quiet)
{
   u8 *copy = sfo_file ? (u8 *)malloc(sfo_size) : NULL;

   (void)path;
   (void)quiet;
   *size = copy ? sfo_size : 0;
   if (copy)
      memcpy(copy, sfo_file, sfo_size);
   return copy;
}

/* A list ends with this in place of the PRX layer around it. */
#define LIST_END "~PSP"

int pspDecryptPRX(const u8 *in, u8 *out, u32 size, const u8 *seed)
{
   u32 i;

   (void)out;
   (void)seed;
   for (i = 0; i + 4 <= size; i++)
      if (!memcmp(in + i, LIST_END, 4))
         return (int)i;
   return -1;
}

void kirk7(u8 *out, const u8 *in, size_t size, int key) { (void)key; memcpy(out, in, size); }
bool path_is_safe_name(const char *name, size_t len) { (void)name; return len != 0; }

static char said[600];
void osd_message(const char *text, const char *detail) { snprintf(said, sizeof(said), "%s|%s", text, detail); }

static void put32(u8 *p, u32 v) { memcpy(p, &v, 4); }

static void start_archive(const char *version)
{
   memset(archive, 0, sizeof(archive));
   put32(archive, PSAR_MAGIC);
   archive[4] = 5;
   put32(archive + 0x20, PSAR_DECRYPTED_MARKER);
   snprintf((char *)archive + 0x24, 0x60, "release,%s", version);
   put32(archive + 0x10 + 0x90, 100);
   archive_size = 0x10 + PSAR_ENTRY_SIZE + 100;
   put32(archive + 8, archive_size);
}

static void add(const char *name, const void *data, u32 size)
{
   u8 *at = archive + archive_size;
   u32 chunk = 0;

   snprintf((char *)at + 4, 0x100 - 4, "%s", name);
   put32(at + 0x108, size);
   if (size)
   {
      u8 *z = at + PSAR_ENTRY_SIZE;
      const u32 adler = Adler32(1, (const uint8_t *)data, size);

      z[0] = 0x78;
      z[1] = 0x9C;
      z[2] = 1;
      z[3] = size & 0xFF;
      z[4] = size >> 8;
      z[5] = ~size & 0xFF;
      z[6] = (~size >> 8) & 0xFF;
      memcpy(z + 7, data, size);
      z[7 + size] = adler >> 24;
      z[8 + size] = adler >> 16;
      z[9 + size] = adler >> 8;
      z[10 + size] = adler;
      chunk = size + 11;
   }
   put32(at + 0x104, chunk);
   archive_size += PSAR_ENTRY_SIZE + chunk;
   put32(archive + 8, archive_size);
}

/* The keys the other way around encrypt. */
static void add_list(const char *name, const char *text, int key_index)
{
   u8 list[1024] = {0};
   u8 keys[16][48], reversed[16][48], key[8], previous[8];
   const u32 size = ((u32)strlen(text) + 4 + 15) & ~7;
   u32 i;
   int k;

   strcpy((char *)list, text);
   strcat((char *)list, LIST_END);
   for (k = 0; k < 8; k++)
      key[k] = (u8)((k < 4 ? table_keys[key_index].high : table_keys[key_index].low) >> (24 - (k & 3) * 8));
   des_start(keys, key);
   for (k = 0; k < 16; k++)
      memcpy(reversed[k], keys[15 - k], 48);
   memcpy(previous, table_keys[key_index].iv, 8);
   for (i = 0; i < size; i += 8)
   {
      for (k = 0; k < 8; k++)
         previous[k] ^= list[i + k];
      des_decrypt(reversed, previous, list + i);
      memcpy(previous, list + i, 8);
   }
   add(name, list, size);
}

static char nand[2048];

static bool has(const char *name, const char *text)
{
   char path[4096];
   void *data = NULL;
   int64_t size = 0;
   bool same;

   snprintf(path, sizeof(path), "%s/%s", nand, name);
   if (!path_is_valid(path))
      return !text;
   if (!text || !filestream_read_file(path, &data, &size))
      return false;
   same = size == (int64_t)strlen(text) && !memcmp(data, text, (size_t)size);
   free(data);
   return same;
}

static void set_sfo(const char *title)
{
   param_sfo_t sfo;

   memset(&sfo, 0, sizeof(sfo));
   free(sfo_file);
   sfo_file = NULL;
   if (!title)
      return;
   sfo_set_text(&sfo, "TITLE", title, strlen(title), 128);
   sfo_file = sfo_write(&sfo, &sfo_size);
   sfo_clear(&sfo);
}

static void test_des(void)
{
   static const u8 key[8] = { 0x13, 0x34, 0x57, 0x79, 0x9B, 0xBC, 0xDF, 0xF1 };
   static const u8 plain[8] = { 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF };
   static const u8 cipher[8] = { 0x85, 0xE8, 0x13, 0x54, 0x0F, 0x0A, 0xB4, 0x05 };
   u8 keys[16][48];
   u8 got[8];

   des_start(keys, key);
   des_decrypt(keys, cipher, got);
   CHECK(!memcmp(got, plain, 8));
}

static void test_versions(void)
{
   CHECK(version_number("6.61", 4) == 661);
   CHECK(version_number("5.5", 3) == 550);
   CHECK(version_number("6", 1) == 0 && version_number(".61", 3) == 0 && version_number("6.", 2) == 0);
   CHECK(version_number("6.611", 5) == 0 && version_number("1.2.3", 5) == 0 && version_number("6.x", 3) == 0);

   archive_size = 0;
   CHECK(disc_updater_version() == 0);
   start_archive("3.95");
   CHECK(disc_updater_version() == 395);
   set_sfo("PSP(tm) Update ver 4.05");
   CHECK(disc_updater_version() == 405);
   set_sfo("PSP(tm) Update");
   CHECK(disc_updater_version() == 395);
   set_sfo(NULL);
   /* The zeroes that a PSN release has */
   memset(archive, 0, 0x1000);
   archive_size = 0x1000;
   CHECK(disc_updater_version() == 0);
}

/* Just the fonts, with the names in the entries, as up to 2.x */
static void test_parts(void)
{
   start_archive("2.00");
   add("flash0:/font", NULL, 0);
   add("flash0:/font/a.pgf", "font a", 6);
   add("flash0:/kd/b.prx", "module", 6);
   add("ipl:/boot.bin", "boot", 4);
   add("flash0:/font/../../../c.pgf", "font c", 6);
   CHECK(disc_updater_install("flash0:/font/"));
   CHECK(has("flash0/font/a.pgf", "font a"));
   CHECK(has("flash0/kd/b.prx", NULL) && has("ipl", NULL) && has("../c.pgf", NULL) && has("../../c.pgf", NULL));
   CHECK(!disc_updater_install("flash0:/none/"));
}

static void test_install(void)
{
   /* 6.x: numbers, with a list for each model. */
   start_archive("6.60");
   add_list("00001", "00020,flash0:/kd/one.prx\r\n00021,flash0:/vsh/etc/version.txt\r\n", 4);
   add_list("00002", "00020,flash0:/kd/two.prx\r\n00021,flash0:/vsh/etc/version.txt\r\n00003,flash0:/kd/three.prx\r\n", 4);
   add("00003", "three", 5);  /* the number of a list, but it isn't one */
   add("00020", "module", 6);
   add("00021", "release:6.60:\nbuild:1\n", 22);
   add("00022", "of another model", 16);
   g_Config.iPSPModel = PSP_MODEL_SLIM;
   updater_auto_install();
   CHECK(!strcmp(said, "Installed firmware|6.60"));
   CHECK(has("flash0/kd/two.prx", "module") && has("flash0/kd/three.prx", "three") && has("flash0/kd/one.prx", NULL));
   CHECK(has("00022", NULL) && has("install-staging", NULL));
   CHECK(has("flash0/font/a.pgf", NULL));  /* what was there before is gone */

   /* An older one, and the same */
   said[0] = 0;
   updater_auto_install();
   start_archive("5.50");
   add("flash0:/kd/old.prx", "old", 3);
   updater_auto_install();
   CHECK(!said[0] && has("flash0/kd/old.prx", NULL) && has("flash0/kd/two.prx", "module"));

   /* 3.x: groups. Newer in name, so that it goes in. */
   start_archive("6.61");
   add_list("com:00000", "00004|flash0/font/x.pgf\n", 4);
   add_list("01g:00000", "00004|flash0/kd/fat.prx\n", 4);
   add_list("02g:00000", "00004|flash0/kd/slim.prx\n", 4);
   add("com:00004", "x", 1);
   add("01g:00004", "fat", 3);
   add("02g:00004", "slim", 4);
   g_Config.iPSPModel = PSP_MODEL_FAT;
   updater_auto_install();
   CHECK(has("flash0/font/x.pgf", "x") && has("flash0/kd/fat.prx", "fat") && has("flash0/kd/slim.prx", NULL));
   CHECK(has("flash0/kd/two.prx", NULL));

   /* It doesn't say which version it is now, so nothing replaces it. */
   start_archive("6.62");
   add("flash0:/kd/new.prx", "new", 3);
   updater_auto_install();
   CHECK(has("flash0/kd/fat.prx", "fat") && has("flash0/kd/new.prx", NULL));
}

/* A damaged one leaves what is there alone. */
static void test_damage(void)
{
   u32 at;

   start_archive("6.70");
   add("flash0:/vsh/etc/version.txt", "release:6.70:", 13);
   updater_auto_install();
   CHECK(has("flash0/kd/fat.prx", "fat"));
   CHECK(disc_updater_install("flash0:/"));
   CHECK(has("flash0/vsh/etc/version.txt", "release:6.70:"));

   start_archive("6.71");
   add("flash0:/kd/new.prx", "new", 3);
   at = archive_size;
   add("flash0:/kd/bad.prx", "bad", 3);
   archive[at + PSAR_ENTRY_SIZE + 8] ^= 1;
   updater_auto_install();
   CHECK(!strncmp(said, "Firmware installation failed|1 of 2", 35));
   CHECK(has("flash0/kd/fat.prx", "fat") && has("flash0/kd/new.prx", NULL) && has("install-staging", NULL));

   archive[at + 0x100] = 1;
   updater_auto_install();
   CHECK(!strncmp(said, "Firmware installation failed|Malformed", 38));
   CHECK(has("flash0/kd/fat.prx", "fat"));

   /* Cut short */
   said[0] = 0;
   archive_size -= 10;
   updater_auto_install();
   CHECK(!said[0] && disc_updater_version() == 0);
}

int main(int argc, char **argv)
{
   if (argc != 2)
      return 1;
   memstick_set_directory(argv[1]);
   psp_directory(NAND_DIRECTORY, nand, sizeof(nand));
   test_des();
   test_versions();
   test_parts();
   test_install();
   test_damage();
   set_sfo(NULL);
   printf("updatertest: %d failures\n", failures);
   return failures != 0;
}
