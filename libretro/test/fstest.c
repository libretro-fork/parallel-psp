/* The devices of the PSP and the files on them: names, how files are opened, save states, for what
 * no PSP program gets into. In the directory given, which is emptied. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/LogC.h"
#include "Common/File/HostFile.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/FileSystems/DirectoryFileSystem.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/FileSystems/VirtualDiscFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HW/MemoryStick.h"

/* What they need of the rest. */

static bool        log_enabled;
bool              *g_bLogEnabledSetting = &log_enabled;
retro_atomic_int_t g_log[LOG_NUMBER_OF_LOGS];
void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }
void SetCurrentThreadName(const char *name) { (void)name; }
void notify_disc_read_error(const char *path) { (void)path; }

static SceUID thread = 1;
SceUID __KernelGetCurThread(void) { return thread; }
static CompatFlags compat;
const CompatFlags *psp_compat_flags(void) { return &compat; }
void psp_disc_id(char *out, size_t size) { strncpy(out, "ULUS12345", size); }
static int writes;
void MemoryStick_NotifyWrite(void) { writes++; }

static u8 state[65536];
static size_t state_at;
static size_t state_size;
static bool loading, state_bad;

int state_section(PointerWrap *p, const char *title, int min_ver, int ver)
{
	char found[16];
	memset(found, 0, sizeof(found));
	strncpy(found, title, sizeof(found));
	state_do(p, found, sizeof(found));
	if (memcmp(found, title, strlen(title) < 16 ? strlen(title) : 16))
		state_bad = true;
	state_do(p, &ver, sizeof(ver));
	return ver < min_ver ? 0 : ver;
}
void state_section_end(PointerWrap *p, const char *title) { (void)p; (void)title; }
void state_do(PointerWrap *p, void *data, size_t size)
{
	(void)p;
	if (size > (loading ? state_size : sizeof(state)) - state_at)
	{
		state_bad = true;
		return;
	}
	if (loading)
		memcpy(data, state + state_at, size);
	else
		memcpy(state + state_at, data, size);
	state_at += size;
}
int state_count(PointerWrap *p, int count, size_t elem_size)
{
	state_do(p, &count, sizeof(count));
	if (loading && (count < 0 || (size_t)count > (state_size - state_at) / elem_size))
	{
		state_bad = true;
		return 0;
	}
	return count;
}
void state_string(PointerWrap *p, char *text, size_t size)
{
	const int len = state_count(p, loading ? 0 : (int)strlen(text) + 1, 1);
	if (loading && (size_t)len > size)
	{
		state_bad = true;
		return;
	}
	state_do(p, text, len);
}
void state_time(PointerWrap *p, struct tm *t) { state_do(p, t, sizeof(*t)); }
void state_fail(PointerWrap *p) { (void)p; state_bad = true; }
bool state_failed(const PointerWrap *p) { (void)p; return state_bad; }
bool state_loading(const PointerWrap *p) { (void)p; return loading; }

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
