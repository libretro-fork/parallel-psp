#include "ppsspp_config.h"
#include "Common/SwitchMemory.h"

#if !defined(__APPLE__) && !defined(HAVE_SWITCH_CODE)

#include <stdio.h>
#include <stdlib.h>

#include <memmap.h>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(__ANDROID__)
#include <dlfcn.h>
#include <linux/ashmem.h>
#include <sys/ioctl.h>
#endif

#include "Common/LogC.h"
#include "Common/MemArena.h"

static u8 *base;

#if defined(NO_MMAP)

/* Without mirrors, which are masked away. */

size_t mem_arena_round(size_t size)
{
	return size;
}

bool mem_arena_open(size_t size)
{
	(void)size;
	base = (u8 *)calloc(1, 0x0A000000);
	return base != NULL;
}

bool mem_arena_map(size_t offset, size_t size, u8 *at)
{
	(void)offset;
	return at + size <= base + 0x0A000000;
}

void mem_arena_unmap(size_t offset, size_t size, u8 *at)
{
	(void)offset;
	(void)size;
	(void)at;
}

void mem_arena_close(void)
{
	free(base);
	base = NULL;
}

#elif PPSSPP_PLATFORM(UWP)

/* An app has no views of shared memory at addresses of its choice: every one gets memory of its own. The
 * mirrors of RAM are masked away, which leaves the three of VRAM, and nearly nothing uses those. Placeholders
 * compile, but reserving one fails with ERROR_INVALID_ADDRESS in an app container. */

#define WINDOW_SIZE 0x10000000

size_t mem_arena_round(size_t size)
{
	return (size + 0xFFFF) & ~(size_t)0xFFFF;
}

bool mem_arena_open(size_t size)
{
	(void)size;
	base = (u8 *)VirtualAllocFromApp(NULL, WINDOW_SIZE, MEM_RESERVE, PAGE_READWRITE);
	return base != NULL;
}

bool mem_arena_map(size_t offset, size_t size, u8 *at)
{
	(void)offset;
	return VirtualAllocFromApp(at, size, MEM_COMMIT, PAGE_READWRITE) != NULL;
}

void mem_arena_unmap(size_t offset, size_t size, u8 *at)
{
	(void)offset;
	(void)size;
	(void)at;
}

void mem_arena_close(void)
{
	if (base)
		VirtualFree(base, 0, MEM_RELEASE);
	base = NULL;
}

#else

#if PPSSPP_ARCH(64BIT)
/* All that a guest address can reach. */
#define WINDOW_SIZE ((size_t)0x100000000ULL)
#else
/* Addresses are masked. */
#define WINDOW_SIZE ((size_t)0x10000000)
#endif

static void *memory;
/* The window stays reserved, so that a bad guest address can't reach anything else of the process. NULL if
 * the system doesn't let us: then only its address is known to be free. */
static memshm_area_t *window;

/* Views on Windows are on boundaries of 64K, due to Alpha legacy. */
size_t mem_arena_round(size_t size)
{
#if defined(_WIN32)
	return (size + 0xFFFF) & ~(size_t)0xFFFF;
#else
	return size;
#endif
}

#if !defined(_WIN32) && !defined(__ANDROID__)

/* memshm_create()'s handles are file descriptors. */
static void *from_fd(int fd, size_t size)
{
	if (fd <= 0)
		return NULL;
	if (ftruncate(fd, (off_t)size) != 0)
	{
		ERROR_LOG(LOG_MemMap, "Failed to resize the memory to %08x, error %d", (int)size, errno);
		close(fd);
		return NULL;
	}
	return (void *)(intptr_t)fd;
}

#endif

#if defined(__ANDROID__)

/* memshm_create() uses a memfd, which older versions of Android don't have or don't let apps ask for. */
static void *create_memory(const char *name, size_t size)
{
	/* From version 26 on. In libandroid.so, which stays loaded. */
	typedef int (*create_t)(const char *name, size_t size);
	union
	{
		void *symbol;
		create_t function;
	} create;
	void *library = dlopen("libandroid.so", RTLD_LAZY | RTLD_LOCAL);
	int fd;

	create.symbol = library ? dlsym(library, "ASharedMemory_create") : NULL;
	if (create.symbol)
	{
		fd = create.function(name, size);
		return fd > 0 ? (void *)(intptr_t)fd : NULL;
	}
	fd = open("/dev/ashmem", O_RDWR);
	if (fd <= 0)
		return NULL;
	if (ioctl(fd, ASHMEM_SET_SIZE, size) < 0)
	{
		close(fd);
		return NULL;
	}
	return (void *)(intptr_t)fd;
}

#else

static void *create_memory(const char *name, size_t size)
{
	void *result = memshm_create(name, size);

#if !defined(_WIN32)
	if (!result)
	{
		/* Some containers have no /dev/shm. */
		char path[64];
		int fd;

		snprintf(path, sizeof(path), "/tmp%s", name);
		fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
		if (fd >= 0)
			unlink(path);
		result = from_fd(fd, size);
	}
#endif
	return result;
}

#endif

bool mem_arena_open(size_t size)
{
	static int number;
	char name[40];
#if PPSSPP_ARCH(AMD64) && !defined(_WIN32)
	void *gap;
#endif

	/* Only for this process: others must not get to see the same memory. */
#if defined(_WIN32)
	snprintf(name, sizeof(name), "/parallel_psp_%lx_%d", (unsigned long)GetCurrentProcessId(), number++);
#else
	snprintf(name, sizeof(name), "/parallel_psp_%lx_%d", (unsigned long)getpid(), number++);
#endif
	memory = create_memory(name, size);
	if (!memory)
	{
		ERROR_LOG(LOG_MemMap, "Failed to get %08x bytes of shared memory", (int)size);
		return false;
	}

#if PPSSPP_ARCH(AMD64) && !defined(_WIN32)
	/* The window goes right below what is there already. The recompilers want to be within 2 GB of the
	 * core's code, so leave them some room. */
	gap = memreserve((size_t)1 << 31);
#endif
#if PPSSPP_ARCH(64BIT) && (PPSSPP_ARCH(ARM64) || !defined(_WIN32))
	/* With the low half of the base zero, some recompilers put a guest address in it. */
	window = memshm_area_create(WINDOW_SIZE * 2);
	if (window)
		base = (u8 *)(((uintptr_t)memshm_area_base(window) + WINDOW_SIZE - 1) & ~(uintptr_t)(WINDOW_SIZE - 1));
#else
	window = memshm_area_create(WINDOW_SIZE);
	if (window)
		base = memshm_area_base(window);
#endif
#if PPSSPP_ARCH(AMD64) && !defined(_WIN32)
	if (gap)
		memrelease(gap, (size_t)1 << 31);
#endif
	if (!window)
	{
		base = (u8 *)memreserve(WINDOW_SIZE);
		if (base)
			memrelease(base, WINDOW_SIZE);
	}
	INFO_LOG(LOG_MemMap, "Memory window at %p%s", (void *)base, window ? "" : ", not reserved");
	if (!base)
		mem_arena_close();
	return base != NULL;
}

bool mem_arena_map(size_t offset, size_t size, u8 *at)
{
	u8 *view;

	size = mem_arena_round(size);
	if (window)
		return memshm_area_map(window, memory, offset, at, size, PROT_READ | PROT_WRITE) != NULL;
	view = (u8 *)memshm_map(memory, offset, at, size, PROT_READ | PROT_WRITE);
	if (view && view != at)
		memshm_unmap(view, size);
	return view == at;
}

void mem_arena_unmap(size_t offset, size_t size, u8 *at)
{
	(void)offset;
	size = mem_arena_round(size);
	if (!window)
		memshm_unmap(at, size);
	else if (!memshm_area_unmap(window, at, size))
		ERROR_LOG(LOG_MemMap, "Failed to unmap %p", (void *)at);
}

void mem_arena_close(void)
{
	memshm_area_free(window);
	memshm_destroy(memory);
	window = NULL;
	memory = NULL;
	base   = NULL;
}

#endif

u8 *mem_arena_base(void)
{
	return base;
}

#endif
