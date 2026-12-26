#include "ppsspp_config.h"

#include <stddef.h>
#include <string.h>

#include <rthreads/rthreads.h>

#include "Common/Thread/ThreadUtil.h"

#if PPSSPP_PLATFORM(WINDOWS)
#include "Common/CommonWindows.h"

typedef HRESULT (WINAPI *set_description_t)(HANDLE, PCWSTR);
#endif

void SetCurrentThreadName(const char *name)
{
#if PPSSPP_PLATFORM(WINDOWS)
	/* From Windows 10 on */
	HMODULE library = GetModuleHandleA("kernelbase.dll");
	FARPROC func    = library ? GetProcAddress(library, "SetThreadDescription") : NULL;
	set_description_t set_description;
	WCHAR wide[64];
	size_t i;

	if (!func)
		return;
	memcpy(&set_description, &func, sizeof(func));
	/* The names are the core's own, in ASCII. */
	for (i = 0; name[i] && i < sizeof(wide) / sizeof(wide[0]) - 1; i++)
		wide[i] = (WCHAR)(unsigned char)name[i];
	wide[i] = 0;
	set_description(GetCurrentThread(), wide);
#else
	sthread_setname(name);
#endif
}
