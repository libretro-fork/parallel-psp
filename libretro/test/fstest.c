/* The devices of the PSP and the files on them: names, how files are opened, save states, for what
 * no PSP program gets into. In the directory given, which is emptied. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/LogC.h"
#include "Common/File/HostFile.h"
#include "Common/Data/Text/Translate.h"
#include "Common/System/OSD.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/FileSystems/DirectoryFileSystem.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/FileSystems/VirtualDiscFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HW/MemoryStick.h"
#include "Core/HDRemaster.h"
#include "Core/MemMapC.h"
#include "Core/PSPLoaders.h"

/* What they need of the rest. */

void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }
void SetCurrentThreadName(const char *name) { (void)name; }
const char *translate_error(const char *text) { return text; }
void osd_message(const char *text, const char *detail) { (void)text; (void)detail; }
u8 *g_memBase;
u32 g_MemorySize, g_PSPModel, g_UserPartitionSize, g_ppgeAtlasFakeSize;
retro_atomic_int_t g_videoMemoryPending;
bool ResolveVideoMemory(u32 address, u32 size) { (void)address; (void)size; return true; }
u8 *GetPointerWriteRangeOrException(u32 address, u32 size) { (void)address; (void)size; return NULL; }
static const char *boot_path = "";
const char *psp_boot_path(void) { return boot_path; }
/* What was to run. */
static char loaded[PSP_PATH_SIZE];
bool kernel_load_exec(const char *path, char *error, size_t size) { (void)error; (void)size; strcpy(loaded, path); return true; }
void kernel_load_ge_dump(const char *path) { strcpy(loaded, path); }

static SceUID thread = 1;
SceUID __KernelGetCurThread(void) { return thread; }
static CompatFlags compat;
const CompatFlags *psp_compat_flags(void) { return &compat; }
static int writes;
void MemoryStick_NotifyWrite(void) { writes++; }

#include "statestub.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL: fstest: line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static const char *root;
static char text[HOST_PATH_SIZE];
static const char *at(const char *path)
{
	sprintf(text, "%s%s", root, path);
	return text;
}

static bool save(void)
{
	loading   = false;
	state_bad = false;
	state_at  = 0;
	pspfs_do_state(NULL);
	state_size = state_at;
	return !state_bad;
}

static bool load(void)
{
	loading   = true;
	state_bad = false;
	state_at  = 0;
	pspfs_do_state(NULL);
	return !state_bad && state_at == state_size;
}

static s64 size_of(const char *path)
{
	PSPFileInfo info;
	return pspfs_info(path, &info) ? info.size : -1;
}

static const PSPFileInfo *entry_of(const psp_dir_list_t *list, const char *name)
{
	int i;
	for (i = 0; i < list->count; i++)
		if (!strcmp(list->entries[i].name, name))
			return &list->entries[i];
	return NULL;
}

static void mount_all(void)
{
	file_system_t *stick = directory_file_system(at("/ms"), FS_FLAG_SIMULATE_FAT32 | FS_FLAG_CARD);
	file_system_t *disc  = virtual_disc_file_system(at("/disc"));

	pspfs_mount("disc0:", disc);
	pspfs_mount("umd0:", disc);
	pspfs_mount("ms0:", stick);
	pspfs_mount("fatms0:", stick);
	pspfs_mount("flash0:", directory_file_system(at("/flash"), FS_FLAG_FLASH));
	pspfs_set_starting_directory("ms0:/PSP");
}

static void test_names(void)
{
	char name[PSP_PATH_SIZE + 64];
	psp_dir_list_t list;

	CHECK(pspfs_make_dir("ms0:/PSP/GAME/One"));
	CHECK(pspfs_write_file("ms0:/PSP/GAME/One/A.TXT", "12345", 5));
	CHECK(size_of("ms0:/PSP/GAME/One/A.TXT") == 5);
	CHECK(size_of("fatms0:/PSP/GAME/One/A.TXT") == 5);
	CHECK(size_of("memstick:/PSP/GAME/One/A.TXT") == 5);
	CHECK(size_of("  ms0:/psp/./none/../game//ONE/a.txt") == 5);
	CHECK(size_of("ms0:/../../PSP/GAME\\One\\A.TXT") == 5);
	CHECK(size_of("flash0:/PSP/GAME/One/A.TXT") == -1);
	CHECK(pspfs_open("none:/A.TXT", FILEACCESS_READ) == (int)SCE_KERNEL_ERROR_NODEV);

	/* Too long to be there, and as long as fits. */
	memset(name, 'a', sizeof(name));
	memcpy(name, "ms0:/", 5);
	name[sizeof(name) - 1] = 0;
	CHECK(pspfs_open(name, FILEACCESS_READ) < 0);
	CHECK(!pspfs_make_dir(name));
	CHECK(pspfs_change_dir(name) == (int)SCE_KERNEL_ERROR_NAMETOOLONG);
	name[PSP_PATH_SIZE - 1] = 0;
	CHECK(pspfs_open(name, FILEACCESS_READ) < 0);

	/* Of its own for each thread. */
	CHECK(pspfs_open("A.TXT", FILEACCESS_READ) == (int)SCE_KERNEL_ERROR_NOCWD);
	CHECK(pspfs_change_dir("ms0:/PSP/GAME") == 0);
	CHECK(pspfs_change_dir("One") == 0);
	CHECK(size_of("a.txt") == 5);
	CHECK(size_of("../One/A.TXT") == 5);
	thread = 2;
	CHECK(size_of("A.TXT") == -1);
	CHECK(pspfs_change_dir("flash0:") == 0);
	thread = 1;
	CHECK(size_of("A.TXT") == 5);
	CHECK(save());
	pspfs_thread_ended(1);
	CHECK(size_of("A.TXT") == -1);
	CHECK(load());
	CHECK(size_of("A.TXT") == 5);
	pspfs_thread_ended(1);
	pspfs_thread_ended(2);

	/* What FAT makes of names. */
	pspfs_write_file("ms0:/PSP/GAME/One/lower.bin", "1", 1);
	pspfs_write_file("ms0:/PSP/GAME/One/sample-one.mp3", "11", 2);
	pspfs_write_file("ms0:/PSP/GAME/One/sample-two.mp3", "222", 3);
	CHECK(pspfs_list("ms0:/PSP/GAME/One", &list));
	CHECK(list.count == 6);
	CHECK(!strcmp(list.entries[0].name, ".") && !strcmp(list.entries[1].name, "..") && list.entries[1].size == 4096);
	CHECK(entry_of(&list, "LOWER.BIN") && entry_of(&list, "A.TXT") && entry_of(&list, "sample-one.mp3"));
	CHECK(entry_of(&list, "A.TXT") && entry_of(&list, "A.TXT")->access == 0664);
	psp_dir_list_free(&list);
	CHECK(size_of("ms0:/PSP/GAME/One/SAMPLE~1.MP3") == 2);
	CHECK(size_of("ms0:/PSP/game/one/sample~2.mp3") == 3);
	CHECK(size_of("ms0:/PSP/game/one/sample~3.mp3") == -1);

	/* A disc image is hidden from the game that takes them for its songs. */
	pspfs_write_file("ms0:/PSP/GAME/One/x.iso", "1", 1);
	compat.HideISOFiles = true;
	CHECK(pspfs_list("ms0:/PSP/GAME/One", &list) && list.count == 6);
	psp_dir_list_free(&list);
	compat.HideISOFiles = false;
	CHECK(pspfs_list("ms0:/PSP/GAME/One", &list) && list.count == 7);
	psp_dir_list_free(&list);
	CHECK(!pspfs_list("ms0:/PSP/GAME/Two", &list));
	psp_dir_list_free(&list);
}

static void test_files(void)
{
	const int create = FILEACCESS_READ | FILEACCESS_WRITE | FILEACCESS_CREATE;
	psp_dir_list_t list;
	char data[16];
	int one, two, i, same = 0;
#ifndef _WIN32
	char here[HOST_PATH_SIZE], away[HOST_PATH_SIZE];
#endif

	/* One that has to be new. */
	one = pspfs_open("ms0:/new.bin", create | FILEACCESS_EXCL);
	CHECK(one > 0);
	CHECK(pspfs_open("ms0:/NEW.BIN", create | FILEACCESS_EXCL) < 0);
	CHECK(pspfs_write(one, "hello world", 11) == 11);
	/* Another sees it at once. */
	two = pspfs_open("ms0:/New.bin", FILEACCESS_READ);
	CHECK(two > one && size_of("ms0:/new.bin") == 11);
	CHECK(pspfs_read(two, data, 5, NULL) == 5 && !memcmp(data, "hello", 5));
	/* Reads and writes of one in turn. */
	CHECK(pspfs_seek(one, 6, FILEMOVE_BEGIN) == 6);
	CHECK(pspfs_read(one, data, 1, NULL) == 1 && data[0] == 'w');
	CHECK(pspfs_write(one, "0", 1) == 1);
	CHECK(pspfs_read(one, data, 3, NULL) == 3 && !memcmp(data, "rld", 3));
	CHECK(pspfs_tell(one) == 11 && pspfs_seek(one, -11, FILEMOVE_CURRENT) == 0);
	CHECK(pspfs_read(one, data, 16, NULL) == 11 && !memcmp(data, "hello w0rld", 11));

	/* And what one has read ahead isn't what it reads once another has written there. */
	CHECK(pspfs_seek(one, 5, FILEMOVE_BEGIN) == 5 && pspfs_write(one, "_", 1) == 1);
	CHECK(pspfs_read(two, data, 6, NULL) == 6 && !memcmp(data, "_w0rld", 6));
	CHECK(pspfs_seek(one, 5, FILEMOVE_BEGIN) == 5 && pspfs_write(one, " ", 1) == 1);
	CHECK(pspfs_seek(one, 0, FILEMOVE_END) == 11 && pspfs_seek(two, 5, FILEMOVE_BEGIN) == 5);

	/* A state has where they were. */
	CHECK(save());
	pspfs_close(one);
	pspfs_close(two);
	CHECK(pspfs_dev_type(one) == 0 && load());
	CHECK(pspfs_dev_type(one) == PSP_DEV_FILE && pspfs_tell(one) == 11 && pspfs_tell(two) == 5);
	CHECK(pspfs_read(two, data, 6, NULL) == 6 && !memcmp(data, " w0rld", 6));
	pspfs_close(one);
	pspfs_close(two);
	CHECK(pspfs_read(one, data, 1, NULL) == 0);

	/* Emptied: nothing is there to be read, and it is as long as what is written. */
	one = pspfs_open("ms0:/new.bin", FILEACCESS_READ | FILEACCESS_WRITE | FILEACCESS_TRUNCATE);
	CHECK(pspfs_read(one, data, 5, NULL) == 0 && pspfs_seek(one, 0, FILEMOVE_END) == 0);
	CHECK(pspfs_write(one, "abc", 3) == 3 && pspfs_seek(one, 0, FILEMOVE_BEGIN) == 0);
	CHECK(pspfs_read(one, data, 16, NULL) == 3);
	CHECK(save() && load() && pspfs_seek(one, 0, FILEMOVE_END) == 3);
	pspfs_close(one);
	CHECK(size_of("ms0:/new.bin") == 3);
	one = pspfs_open("ms0:/new.bin", FILEACCESS_WRITE | FILEACCESS_APPEND);
	CHECK(pspfs_tell(one) == 3);
	pspfs_close(one);

	/* What is open when a state is loaded stays open, and isn't opened again: even one that is gone
	 * from the host is still there. */
	one = pspfs_open("ms0:/new.bin", FILEACCESS_READ);
	CHECK(pspfs_read(one, data, 1, NULL) == 1 && save());
	CHECK(pspfs_read(one, data, 1, NULL) == 1);
#ifndef _WIN32
	strcpy(here, at("/ms/new.bin"));
	strcpy(away, at("/ms/away.bin"));
	CHECK(rename(here, away) == 0);
	CHECK(load() && pspfs_dev_type(one) == PSP_DEV_FILE && pspfs_tell(one) == 1);
	CHECK(rename(away, here) == 0);
#endif
	CHECK(load() && pspfs_read(one, data, 16, NULL) == 2 && !memcmp(data, "bc", 2));
	/* But not one that has another's name, or is open in another way. */
	two = pspfs_open("ms0:/new.bin", FILEACCESS_READ);
	CHECK(load() && pspfs_dev_type(one) == PSP_DEV_FILE && pspfs_dev_type(two) == 0);
	pspfs_close(one);

	/* A file that is gone when the state is loaded is closed. */
	one = pspfs_open("ms0:/new.bin", FILEACCESS_READ);
	CHECK(save() && pspfs_remove("ms0:/NEW.bin") && size_of("ms0:/new.bin") == -1);
	CHECK(load() && pspfs_dev_type(one) == 0);

	CHECK(pspfs_open("ms0:/PSP", FILEACCESS_READ) < 0);
	CHECK(pspfs_open("ms0:/a", FILEACCESS_NONE) == (int)SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT);
	CHECK(pspfs_open("ms0:/none/a", create) < 0);

	/* Nothing goes below a file. */
	pspfs_write_file("ms0:/file", "1", 1);
	CHECK(!pspfs_make_dir("ms0:/file/dir"));
	CHECK(pspfs_make_dir("ms0:/dir/in/dir") && pspfs_make_dir("ms0:/DIR/in"));
	CHECK(pspfs_list("ms0:/", &list));
	for (i = 0; i < list.count; i++)
		same += !strcmp(list.entries[i].name, "DIR");
	CHECK(same == 1);
	psp_dir_list_free(&list);

	/* It stays in its directory. */
	CHECK(pspfs_rename("ms0:/file", "ms0:/dir/moved") == 0 && size_of("ms0:/moved") == 1);
	CHECK(pspfs_rename("ms0:/moved", "file") == 0 && size_of("ms0:/file") == 1);
	CHECK(pspfs_rename("ms0:/file", "ms0:/file") == (int)SCE_KERNEL_ERROR_ERRNO_FILE_ALREADY_EXISTS);
	CHECK(pspfs_rename("ms0:/file", "flash0:/file") == (int)SCE_KERNEL_ERROR_XDEV);
	CHECK(pspfs_rename("fatms0:/FILE", "ms0:/other") == 0 && size_of("ms0:/other") == 1);
	pspfs_write_file("ms0:/dir/in/dir/x", "1", 1);
	CHECK(pspfs_remove_dir("ms0:/Dir") && !pspfs_exists("ms0:/dir"));
	CHECK(!pspfs_remove_dir("ms0:/dir"));
}

static void test_disc(void)
{
	static u8 sectors[2 * 2048];
	PSPFileInfo info, again;
	u8 byte;
	int usec = 0;
	int file;

	CHECK(pspfs_info("disc0:/PSP_GAME/DATA.BIN", &info) && info.startSector == 0x20 && info.size == 3000);
	CHECK(pspfs_info("disc0:/PSP_GAME/data.bin", &again) && again.startSector == 0x20);
	/* What the index doesn't have comes after it. */
	CHECK(pspfs_info("disc0:/README.TXT", &info) && info.startSector == 0x22 && info.numSectors == 1);
	CHECK(pspfs_info("disc0:/readme.txt", &again) && again.startSector == 0x22);

	file = pspfs_open("disc0:/sce_lbn0x20_size0xBB8", FILEACCESS_READ);
	CHECK(pspfs_dev_type(file) == (PSP_DEV_FILE | PSP_DEV_EMU_LBN));
	CHECK(pspfs_seek(file, 2999, FILEMOVE_BEGIN) == 2999 && pspfs_read(file, &byte, 1, NULL) == 1 && byte == (u8)2999);
	CHECK(pspfs_read(file, &byte, 1, NULL) == 0);
	pspfs_close(file);
	CHECK(pspfs_open("disc0:/sce_lbn0x7fffffff_size0x800", FILEACCESS_READ) == 0);

	file = pspfs_open("umd0:", FILEACCESS_READ);
	CHECK(pspfs_dev_type(file) == PSP_DEV_BLOCK && pspfs_seek(file, 0x20, FILEMOVE_BEGIN) == 0x20);
	memset(sectors, 1, sizeof(sectors));
	CHECK(pspfs_read(file, sectors, 2, &usec) == 2 && pspfs_tell(file) == 0x22);
	CHECK(sectors[2999] == (u8)2999 && sectors[3000] == 0 && sectors[4095] == 0);
	pspfs_close(file);

	file = pspfs_open("disc0:/PSP_GAME/DATA.BIN", FILEACCESS_READ);
	CHECK(pspfs_seek(file, 100, FILEMOVE_BEGIN) == 100 && save());
	pspfs_close(file);
	CHECK(load() && pspfs_read(file, &byte, 1, NULL) == 1 && byte == 100);
	CHECK(pspfs_write(file, &byte, 1) == 0);
	pspfs_close(file);
	CHECK(!pspfs_make_dir("disc0:/x") && !pspfs_remove("disc0:/README.TXT") && pspfs_rename("disc0:/README.TXT", "x") == -1);
}

/* PARAM.SFO as text would have it. Returns its size. */
static size_t make_sfo(u8 *out, const char *id, const char *version, const char *category)
{
	param_sfo_t sfo;
	size_t size;
	u8 *file;

	memset(&sfo, 0, sizeof(sfo));
	sfo_set_text(&sfo, "DISC_ID", id, strlen(id), 16);
	sfo_set_text(&sfo, "DISC_VERSION", version, strlen(version), 8);
	sfo_set_text(&sfo, "CATEGORY", category, strlen(category), 4);
	sfo_set_text(&sfo, "TITLE", "A title", 7, 128);
	sfo_set_int(&sfo, "MEMSIZE", 1, 4);
	file = sfo_write(&sfo, &size);
	memcpy(out, file, size);
	free(file);
	sfo_clear(&sfo);
	return size;
}

static size_t make_pbp(u8 *out, const char *id, const char *version, const char *category)
{
	const u32 size = (u32)make_sfo(out + 40, id, version, category);
	u32 offsets[8];
	int i;

	for (i = 0; i < 8; i++)
		offsets[i] = i ? 40 + size : 40;
	memcpy(out, "\0PBP\0\0\1\0", 8);
	memcpy(out + 8, offsets, sizeof(offsets));
	return 40 + size;
}

static void test_sfo(void)
{
	static u8 file[1024];
	param_sfo_t sfo, again;
	size_t size;
	u32 length;
	u8 *data;
	int i;

	memset(&sfo, 0, sizeof(sfo));
	memset(&again, 0, sizeof(again));
	CHECK(!sfo_has(&sfo, "TITLE") && !*sfo_text(&sfo, "TITLE") && sfo_int(&sfo, "TITLE") == 0 && !sfo_data(&sfo, "TITLE", &length) && !length);
	sfo_set_text(&sfo, "TITLE", "one", 3, 8);
	sfo_set_int(&sfo, "MEMSIZE", 7, 4);
	sfo_set_data(&sfo, "DATA", "\1\0\2", 3, 5);
	/* Of another type, longer and shorter, out of its own values. */
	sfo_set_text(&sfo, "APP_VER", sfo_text(&sfo, "TITLE"), 3, 4);
	for (i = 0; i < 200; i++)
		sfo_set_text(&sfo, "TITLE", sfo_text(&sfo, "APP_VER"), 3, 8);
	sfo_set_text(&sfo, "MEMSIZE", "text", 4, 5);
	CHECK(sfo_int(&sfo, "MEMSIZE") == 0 && !strcmp(sfo_text(&sfo, "MEMSIZE"), "text") && sfo.count == 4 && sfo.pool_used < 100);
	sfo_set_int(&sfo, "MEMSIZE", 7, 4);
	sfo_set_text(&sfo, "TITLE", "too long for it", 15, 8);
	data = sfo_write(&sfo, &size);
	CHECK(data && size == 20 + 4 * 16 + 28 + 21);
	CHECK(sfo_read(&again, data, size) && !strcmp(sfo_text(&again, "TITLE"), "too lon") && !strcmp(sfo_text(&again, "APP_VER"), "one"));
	CHECK(sfo_int(&again, "MEMSIZE") == 7 && !memcmp(sfo_data(&again, "DATA", &length), "\1\0\2", 3) && length == 3);
	/* Cut off anywhere. */
	for (i = 0; i < (int)size; i++)
	{
		u8 *part = (u8 *)malloc(i + 1);

		sfo_clear(&again);
		memcpy(part, data, i);
		sfo_read(&again, part, i);
		free(part);
	}
	free(data);
	sfo_clear(&again);
	/* More than any file has. */
	sfo_set_int(&sfo, "MEMSIZE", 7, 0x7FFFFFFF);
	CHECK(!sfo_write(&sfo, &size));
	sfo_clear(&sfo);

	/* An ID that isn't the name of a file is none. */
	size = make_sfo(file, "../../x", "1.00", "UG");
	CHECK(sfo_read(&sfo, file, size) && !sfo_has(&sfo, "DISC_ID") && sfo_has(&sfo, "TITLE"));
	sfo_clear(&sfo);
	CHECK(sfo_version_number("2.60") == 260 && sfo_version_number("6.6x") == 606 && sfo_version_number("x") == 0);
}

static void test_loading(void)
{
	static u8 file[2048];
	char error[128];
	file_loader_t *loader;
	bool homebrew;
	size_t size;

	/* A disc. */
	pspfs_mount("ms0:", directory_file_system(at("/disc"), 0));
	size = make_sfo(file, " ULUS10001 ", "1.01", "UG");
	CHECK(pspfs_make_dir("ms0:/PSP_GAME/SYSDIR") && pspfs_write_file("ms0:/PSP_GAME/PARAM.SFO", file, size));
	CHECK(pspfs_write_file("ms0:/PSP_GAME/SYSDIR/EBOOT.BIN", "~PSP", 4) && pspfs_write_file("ms0:/PSP_GAME/SYSDIR/BOOT.BIN", "\177ELF", 4));
	pspfs_mount("ms0:", directory_file_system(at("/ms"), 0));
	loader = local_file_loader_open(at("/disc"));
	CHECK(mount_disc(loader, NULL, error, sizeof(error)) && load_disc_sfo() && !strcmp(game_id(), "ULUS10001"));
	g_PSPModel   = PSP_MODEL_SLIM;
	g_MemorySize = RAM_NORMAL_SIZE;
	set_memory_size();
	CHECK(g_MemorySize == RAM_DOUBLE_SIZE && !g_RemasterMode);
	CHECK(load_disc(error, sizeof(error)) && !strcmp(loaded, "disc0:/PSP_GAME/SYSDIR/EBOOT.BIN"));

	/* An update, for another game and for this one. */
	size = make_pbp(file, "ULUS10002", "1.01", "PG");
	CHECK(pspfs_make_dir("ms0:/PSP/GAME/ULUS10001") && pspfs_write_file("ms0:/PSP/GAME/ULUS10001/PBOOT.PBP", file, size));
	CHECK(load_disc(error, sizeof(error)) && !strcmp(loaded, "disc0:/PSP_GAME/SYSDIR/EBOOT.BIN"));
	size = make_pbp(file, "ULUS10001", "1.00", "PG");
	CHECK(pspfs_write_file("ms0:/PSP/GAME/ULUS10001/PBOOT.PBP", file, size));
	CHECK(load_disc(error, sizeof(error)) && !strcmp(loaded, "ms0:/PSP/GAME/ULUS10001/PBOOT.PBP"));
	CHECK(pspfs_remove("ms0:/PSP/GAME/ULUS10001/PBOOT.PBP"));

	/* Neither encrypted nor an ELF, renamed, and nothing to run. */
	pspfs_mount("ms0:", directory_file_system(at("/disc"), 0));
	CHECK(pspfs_write_file("ms0:/PSP_GAME/SYSDIR/EBOOT.BIN", "stub", 4));
	CHECK(load_disc(error, sizeof(error)) && !strcmp(loaded, "disc0:/PSP_GAME/SYSDIR/BOOT.BIN"));
	CHECK(pspfs_write_file("ms0:/PSP_GAME/SYSDIR/EBOOT.OLD", "~PSP", 4));
	CHECK(load_disc(error, sizeof(error)) && !strcmp(loaded, "disc0:/PSP_GAME/SYSDIR/EBOOT.OLD"));
	CHECK(pspfs_remove("ms0:/PSP_GAME/SYSDIR/EBOOT.OLD") && pspfs_remove("ms0:/PSP_GAME/SYSDIR/BOOT.BIN"));
	CHECK(!load_disc(error, sizeof(error)) && strstr(error, "couldn't be found"));
	file_loader_close(loader);
	sfo_clear(&game_sfo);

	/* Homebrew: with an ID of its own, with that of a game, and with none. */
	size = make_pbp(file, "ULUS10001", "1.00", "MG");
	CHECK(pspfs_make_dir("ms0:/PSP/GAME/my demo") && pspfs_write_file("ms0:/PSP/GAME/my demo/EBOOT.PBP", file, size));
	loader    = local_file_loader_open(at("/disc/PSP/GAME/my demo/EBOOT.PBP"));
	boot_path = "/games/my demo";
	CHECK(load_pbp_sfo(loader, &homebrew) && homebrew && !strcmp(sfo_text(&game_sfo, "TITLE"), "A title"));
	CHECK(!strcmp(game_id(), "MYXD00683") && load_file(loader->path, error, sizeof(error)));
	CHECK(!strcmp(loaded, "ms0:/PSP/GAME/my demo/EBOOT.PBP"));
	CHECK(pspfs_exists("host0:/EBOOT.PBP"));
	file_loader_close(loader);
	sfo_clear(&game_sfo);
	size = make_pbp(file, "HOME00001", "", "EG");
	CHECK(pspfs_write_file("ms0:/x.pbp", file, size));
	loader = local_file_loader_open(at("/disc/x.pbp"));
	CHECK(load_pbp_sfo(loader, &homebrew) && !homebrew && !strcmp(game_id(), "HOME00001") && !strcmp(sfo_text(&game_sfo, "DISC_VERSION"), "1.00"));
	CHECK(load_file(loader->path, error, sizeof(error)) && !strcmp(loaded, "host0:/x.pbp"));
	file_loader_close(loader);
	sfo_clear(&game_sfo);
	boot_path = "ab";
	CHECK(!strcmp(game_id(), "ABHO00195"));
	sfo_clear(&game_sfo);
	pspfs_shutdown();
}

int main(int argc, char **argv)
{
	static const char index[] = "\xEF\xBB\xBF; sectors\n000020 /PSP_GAME/DATA.BIN\r\n10 ../../x\nnothing\n";
	static u8 data[3000];
	char path[HOST_PATH_SIZE];
	size_t i;

	if (argc < 2)
		return 1;
	root = argv[1];
	strcpy(path, at(""));
	host_delete_dir(path, sizeof(path));
	for (i = 0; i < sizeof(data); i++)
		data[i] = (u8)i;

	/* The disc, written as if it were a memory stick. */
	pspfs_mount("ms0:", directory_file_system(at("/disc"), 0));
	CHECK(pspfs_make_dir("ms0:/PSP_GAME") && pspfs_write_file("ms0:/PSP_GAME/DATA.BIN", data, sizeof(data)));
	CHECK(pspfs_write_file("ms0:/README.TXT", "read me", 7));
	CHECK(pspfs_write_file("ms0:/" VIRTUAL_DISC_INDEX, index, sizeof(index) - 1));
	pspfs_shutdown();

	mount_all();
	test_names();
	test_files();
	test_disc();

	/* A state that is cut off anywhere is refused, and nothing else happens. */
	pspfs_change_dir("ms0:/PSP");
	pspfs_open("disc0:/README.TXT", FILEACCESS_READ);
	pspfs_open("ms0:/other", FILEACCESS_READ);
	CHECK(save());
	for (i = state_size; i--; )
	{
		state_size = i;
		CHECK(!load());
	}
	pspfs_shutdown();

	test_sfo();
	test_loading();

	/* One that has the PSP's own directory for its root. */
	pspfs_mount("ms0:", directory_file_system(at("/ms/PSP"), FS_FLAG_SIMULATE_FAT32 | FS_FLAG_STRIP_PSP));
	CHECK(size_of("ms0:/PSP/GAME/One/A.TXT") == 5 && size_of("ms0:/psp/game/one/a.txt") == 5);
	CHECK(pspfs_write_file("ms0:/PSP/game/one/B.TXT", "1", 1) && size_of("ms0:/PSP/GAME/One/B.TXT") == 1);
	pspfs_shutdown();

	CHECK(host_dir_size(path, sizeof(path)) > 3000);
	CHECK(host_delete_dir(path, sizeof(path)));
	printf("fstest: %d failures\n", failures);
	return failures != 0;
}
