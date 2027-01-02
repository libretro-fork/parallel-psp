/* Save data on real files, with a memory and icons of the test's own: what no PSP program sees, or can't
 * tell. In the directory given, which is emptied. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utime.h>

#include "Common/LogC.h"
#include "Common/File/HostFile.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/Dialog/SavedataParam.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/FileSystems/DirectoryFileSystem.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/sceIo.h"
#include "Core/HW/MemoryStick.h"
#include "Core/MemMapC.h"

#include "statestub.h"

#define RAM   0x08000000u
#define DATA  0x08910000u
#define NAMES 0x08920000u
#define ICON  0x08930000u

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL: savetest: line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

/* What is around it */
void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }
void SetCurrentThreadName(const char *name) { (void)name; }
void osd_message(const char *text, const char *detail) { (void)text; (void)detail; }
const char *translate_error(const char *text) { return text; }
const char *translate_dialog(const char *name, const char *text) { return text ? text : name; }
static CompatFlags compat;
void psp_disc_id(char *out, size_t size) { strncpy(out, "TEST00001", size); }
SceUID __KernelGetCurThread(void) { return 1; }
const CompatFlags *psp_compat_flags(void) { return &compat; }
bool config_encrypt_save(void) { return true; }
static int sdk = 0x06060010;
int sceKernelGetCompiledSdkVersion(void) { return sdk; }
static u32 generation;
void MemoryStick_NotifyWrite(void) { generation++; }
u32 MemoryStick_WriteGeneration(void) { return generation; }
void MemoryStick_NotifyGameName(const char *game) { (void)game; }
u64 MemoryStick_FreeSpace(const char *game) { (void)game; return (u64)1 << 30; }
void ConvertTmToPspDateTime(ScePspDateTime *out, const struct tm *in, int us) { (void)in; (void)us; memset(out, 0, sizeof(*out)); }

u8 *g_memBase;
u32 g_MemorySize = 0x02000000;
u32 g_UserPartitionSize;
u32 g_ppgeAtlasFakeSize;
retro_atomic_int_t g_videoMemoryPending;
bool ResolveVideoMemory(u32 address, u32 size) { (void)address; (void)size; return true; }

/* Icons: how many there are */
static int icons;
ppge_image_t *ppge_image_from_file(const char *path) { (void)path; icons++; return (ppge_image_t *)calloc(1, sizeof(ppge_image_t)); }
ppge_image_t *ppge_image_from_memory(u32 png, size_t size) { (void)png; (void)size; return ppge_image_from_file(""); }
void ppge_image_free(ppge_image_t *image) { icons -= image != NULL; free(image); }
void ppge_image_forget(ppge_image_t *image) { image->texture = 0; }
static int resumed;
void ppge_image_resume(ppge_image_t *image, ppge_image_t *from) { if (from->texture && !image->texture) { image->texture = from->texture; from->texture = 0; resumed++; } }
void ppge_image_do_state(PointerWrap *p, ppge_image_t *image) { state_do(p, &image->texture, sizeof(image->texture)); }

/* What the encryption's own system calls need, which nothing here calls */
MIPSState *currentMIPS;
u8 *GetPointerWriteOrException(u32 address) { (void)address; return NULL; }
void hleLeave(void) {}
u32 hle_log(int type, int level, const char *file, int line, u32 res, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; return res; }

static char root[HOST_PATH_SIZE];
static SceUtilitySavedataParam request;

static void start_request(u32 mode, const char *save)
{
   memset(&request, 0, sizeof(request));
   request.common.size   = sizeof(request);
   request.mode          = mode;
   request.dataBuf       = DATA;
   request.dataBufSize   = 0x1000;
   request.secureVersion = 1;
   strcpy(request.gameName, "TEST00001");
   strcpy(request.saveName, save);
   strcpy(request.fileName, "DATA.BIN");
   strcpy(request.sfoParam.title, "A title");
}

static void fill(int seed, int size)
{
   int i;
   for (i = 0; i < size; i++)
      WriteUnchecked_U8((u8)(i * seed + seed), DATA + i);
}

static bool filled(int seed, int size)
{
   int i;
   for (i = 0; i < size; i++)
      if (ReadUnchecked_U8(DATA + i) != (u8)(i * seed + seed))
         return false;
   return true;
}

static int save(const char *name, int seed, int size)
{
   start_request(SCE_UTILITY_SAVEDATA_TYPE_AUTOSAVE, name);
   request.dataSize = size;
   fill(seed, size);
   return savedata_save(&request, name, true);
}

/* Every version, with and without a key, that a game of either kind of SDK can have */
static void test_encryption(void)
{
   int i, size;
   for (i = 0; i < 8; i++)
   {
      sdk = i & 4 ? 0x02000010 : 0x06060010;
      for (size = 1; size < 40; size += 6)
      {
         int j;
         start_request(SCE_UTILITY_SAVEDATA_TYPE_AUTOSAVE, "CRYPT");
         request.secureVersion = i & 3;
         for (j = 0; j < 16; j++)
            request.key[j] = (u8)(j * 3 + 1);
         request.dataSize = size;
         fill(size, size);
         CHECK(savedata_save(&request, "CRYPT", true) == 0);
         fill(1, 64);
         CHECK(savedata_load(&request, "CRYPT", true) == 0);
         CHECK(request.dataSize == (u32)size && filled(size, size));
         savedata_forget_sfo();
         /* What the file has, which is more */
         CHECK(savedata_load(&request, "CRYPT", false) == 0);
         CHECK(request.dataSize == (u32)size + 16 && !filled(size, size));
         /* No room for it */
         request.dataBufSize = size - 1;
         CHECK(savedata_load(&request, "CRYPT", true) == (int)SCE_UTILITY_SAVEDATA_ERROR_LOAD_DATA_BROKEN);
         /* A key that is missing */
         memset(request.key, 0, sizeof(request.key));
         CHECK((savedata_load(&request, "CRYPT", true) == (int)SCE_UTILITY_SAVEDATA_ERROR_LOAD_PARAM) == ((i & 3) != 1));
      }
   }
   sdk = 0x06060010;
}

/* PARAM.SFO of another program can have room for fewer files than ours: those stay, and the rest is empty. */
static void test_short_list(void)
{
   static const char path[] = "ms0:/PSP/SAVEDATA/TEST00001SHORT/PARAM.SFO";
   u8 files[5 * 32];
   param_sfo_t sfo;
   const u8 *found;
   size_t size;
   u32 found_size = 0;
   u8 *file;
   int i;

   CHECK(save("SHORT", 3, 100) == 0);
   memset(&sfo, 0, sizeof(sfo));
   memset(files, 0, sizeof(files));
   strcpy((char *)files, "OTHER.BIN");
   memset(files + 13, 0x55, 16);
   sfo_set_data(&sfo, "SAVEDATA_FILE_LIST", files, sizeof(files), sizeof(files));
   file = sfo_write(&sfo, &size);
   CHECK(pspfs_write_file(path, file, size));
   free(file);
   sfo_clear(&sfo);

   savedata_forget_sfo();
   CHECK(save("SHORT", 5, 100) == 0);
   file = pspfs_read_file(path, &size, false);
   CHECK(file && sfo_read(&sfo, file, size));
   found = sfo_data(&sfo, "SAVEDATA_FILE_LIST", &found_size);
   CHECK(found_size == 99 * 32);
   CHECK(!memcmp(found, files, 32));
   CHECK(!strcmp((const char *)found + 32, "DATA.BIN"));
   for (i = 64; i < 99 * 32 && !found[i]; i++);
   CHECK(i == 99 * 32);
   sfo_clear(&sfo);
   free(file);

   /* And one that is erased goes from it. */
   CHECK(savedata_delete_file(&request) == 0);
   CHECK(savedata_delete_file(&request) == (int)SCE_UTILITY_SAVEDATA_ERROR_RW_FILE_NOT_FOUND);
   file = pspfs_read_file(path, &size, false);
   CHECK(file && sfo_read(&sfo, file, size));
   found = sfo_data(&sfo, "SAVEDATA_FILE_LIST", &found_size);
   CHECK(!memcmp(found, files, 32) && !found[32]);
   sfo_clear(&sfo);
   free(file);
}

static void set_date(const char *name, int year)
{
   char path[HOST_PATH_SIZE + 64];
   struct utimbuf times;
   times.actime  = 1;
   times.modtime = (time_t)(year - 1970) * 31556952;
   snprintf(path, sizeof(path), "%s/PSP/SAVEDATA/TEST00001%s/PARAM.SFO", root, name);
   CHECK(utime(path, &times) == 0);
}

static void put_names(const char *const *names, int count)
{
   int i;
   memset(GetPointerWriteUnchecked(NAMES), 0, 20 * 16);
   for (i = 0; i < count; i++)
      strcpy((char *)GetPointerWriteUnchecked(NAMES + i * 20), names[i]);
}

static int focus(int which)
{
   request.focus = which;
   return savelist_focus();
}

static void test_list(void)
{
   static const char *const names[] = { "NEW1", "A", "B", "C", "NEW2" };
   static const char *const bad[]   = { "A", "../B" };

   CHECK(save("A", 1, 10) == 0);
   CHECK(save("B", 1, 10) == 0);
   CHECK(save("C", 1, 10) == 0);
   set_date("A", 2010);
   set_date("B", 2003);
   set_date("C", 2020);
   savedata_forget_sfo();

   put_names(names, 5);
   start_request(SCE_UTILITY_SAVEDATA_TYPE_LISTSAVE, "B");
   request.saveNameList = NAMES;
   CHECK(savelist_set_request(&request) == 0);
   CHECK(savelist_count() == 5);
   CHECK(focus(SCE_UTILITY_SAVEDATA_FOCUS_NAME) == 2);
   CHECK(focus(SCE_UTILITY_SAVEDATA_FOCUS_FIRSTLIST) == 0);
   CHECK(focus(SCE_UTILITY_SAVEDATA_FOCUS_LASTLIST) == 4);
   CHECK(focus(SCE_UTILITY_SAVEDATA_FOCUS_LATEST) == 3);
   CHECK(focus(SCE_UTILITY_SAVEDATA_FOCUS_OLDEST) == 2);
   CHECK(focus(SCE_UTILITY_SAVEDATA_FOCUS_FIRSTDATA) == 1);
   CHECK(focus(SCE_UTILITY_SAVEDATA_FOCUS_LASTDATA) == 3);
   CHECK(focus(SCE_UTILITY_SAVEDATA_FOCUS_FIRSTEMPTY) == 0);
   CHECK(focus(SCE_UTILITY_SAVEDATA_FOCUS_LASTEMPTY) == 4);
   CHECK(!strcmp(savelist_get(2)->title, "A title") && !savelist_get(2)->broken);

   /* A state that is cut off anywhere is refused, and a whole one has all of it. */
   {
      size_t size, i;
      bool refused = true;

      loading  = false;
      state_at = 0;
      savelist_do_state(NULL);
      CHECK(!state_bad);
      size    = state_at;
      loading = true;
      for (i = 0; i <= size; i++)
      {
         state_size = i;
         state_at   = 0;
         state_bad  = false;
         savelist_do_state(NULL);
         refused    = refused && state_bad == (i < size);
      }
      CHECK(refused);
      savelist_loaded(&request);
      CHECK(savelist_count() == 5 && savelist_get(3)->size > 0 && !strcmp(savelist_get(2)->name, "B"));
      loading = false;
   }

   /* Without any the last one is none, not the one before the first. */
   start_request(SCE_UTILITY_SAVEDATA_TYPE_LISTLOAD, "NONE");
   CHECK(savelist_set_request(&request) == 0);
   CHECK(savelist_count() == 0);
   CHECK(focus(SCE_UTILITY_SAVEDATA_FOCUS_LASTLIST) == 0);
   CHECK(savelist_get(-1)->size == 0 && savelist_get(1000)->size == 0);

   put_names(bad, 2);
   request.saveNameList = NAMES;
   CHECK(savelist_set_request(&request) == (int)SCE_ERROR_UTILITY_INVALID_PARAM_SIZE);
   state_at = 0;
   savelist_do_state(NULL);
   CHECK(!state_bad);
   savelist_set_request(NULL);
   CHECK(icons == 0);
}

static void through_state(SceUtilitySavedataParam *param)
{
   loading   = false;
   state_bad = false;
   state_at  = 0;
   savelist_do_state(NULL);
   state_size = state_at;
   loading    = true;
   state_at   = 0;
   savelist_do_state(NULL);
   CHECK(!state_bad);
   savelist_loaded(param);
   loading = false;
}

/* Run-ahead loads a state every frame: the saves are only read again if something changed. */
static void test_loaded(void)
{
   static const char *const names[] = { "NEW1", "A", "B", "NEW2" };
   char here[HOST_PATH_SIZE + 8], away[HOST_PATH_SIZE + 8];
   SceUtilitySavedataParam other;
   ppge_image_t *icon;
   int i;

   put_names(names, 4);
   start_request(SCE_UTILITY_SAVEDATA_TYPE_LISTSAVE, "B");
   request.saveNameList = NAMES;
   CHECK(savelist_set_request(&request) == 0);
   icon          = savelist_get(1)->texture;
   icon->texture = 0x08400000;
   savelist_select(2);

   /* They are gone from the host, which nobody knows. */
   sprintf(here, "%s/PSP", root);
   sprintf(away, "%s/AWAY", root);
   CHECK(rename(here, away) == 0);
   for (i = 0; i < 3; i++)
      through_state(&request);
   CHECK(savelist_count() == 4 && savelist_get(1)->size > 0 && !savelist_get(1)->broken);
   CHECK(!strcmp(savelist_get(2)->title, "A title") && savelist_get(2)->dir[0] && savelist_selected() == 2);
   CHECK(savelist_get(1)->texture == icon && icon->texture == 0x08400000 && resumed == 3);

   /* Other names, another way to ask, or a file that was written */
   *(char *)GetPointerWriteUnchecked(NAMES + 20) = 'X';
   through_state(&request);
   CHECK(savelist_count() == 4 && savelist_get(1)->size == 0 && savelist_get(2)->size == 0);
   *(char *)GetPointerWriteUnchecked(NAMES + 20) = 'A';
   CHECK(rename(away, here) == 0);
   through_state(&request);
   CHECK(savelist_get(1)->size > 0 && savelist_get(2)->size > 0);
   request.mode = SCE_UTILITY_SAVEDATA_TYPE_LISTLOAD;
   through_state(&request);
   CHECK(savelist_count() == 2);
   CHECK(rename(here, away) == 0);
   through_state(&request);
   CHECK(savelist_count() == 2);
   MemoryStick_NotifyWrite();
   through_state(&request);
   CHECK(savelist_count() == 0);
   CHECK(rename(away, here) == 0);
   other = request;
   through_state(&other);
   CHECK(savelist_count() == 2 && savelist_request() == &other);
   through_state(NULL);
   CHECK(savelist_count() == 0 && !savelist_request() && icons == 0);
}

/* The icon of a save that isn't there yet goes with the dialog. */
static void test_icons(void)
{
   int i;
   for (i = 0; i < 2; i++)
   {
      start_request(SCE_UTILITY_SAVEDATA_TYPE_SAVE, "NONE");
      request.icon0FileData.buf  = ICON;
      request.icon0FileData.size = 100;
      CHECK(savelist_set_request(&request) == 0);
      CHECK(savelist_get(0)->texture != NULL);
      CHECK(icons == 1);
      savelist_set_request(NULL);
      CHECK(icons == 0);
   }
}

int main(int argc, char **argv)
{
   u8 *memory;

   if (argc < 2)
      return 1;
   strcpy(root, argv[1]);
   host_delete_dir(root, sizeof(root));
   memory    = (u8 *)calloc(1, g_MemorySize);
   g_memBase = memory - RAM;
   pspfs_mount("ms0:", directory_file_system(argv[1], FS_FLAG_SIMULATE_FAT32 | FS_FLAG_CARD));
   savedata_init();

   test_encryption();
   test_short_list();
   test_list();
   test_loaded();
   test_icons();

   savelist_reset();
   savedata_forget_sfo();
   pspfs_shutdown();
   free(memory);
   if (failures)
      return 1;
   printf("ok: savetest\n");
   return 0;
}
