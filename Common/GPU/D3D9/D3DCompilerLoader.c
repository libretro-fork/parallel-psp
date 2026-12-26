#include <string.h>
#include <boolean.h>
#include <retro_miscellaneous.h>

#include "Common/GPU/D3D9/D3DCompilerLoader.h"

pD3DCompile ptr_D3DCompile;

bool LoadD3DCompilerDynamic(void)
{
	static const char *const names[] =
	{
		"d3dcompiler_47.dll",
#if PPSSPP_ARCH(X86)
		/* Where the 32-bit and 64-bit versions are in one place */
		"D3dcompiler_47.x86.dll",
#endif
		"D3dcompiler_42.dll"
	};
	unsigned i;

	for (i = 0; i < ARRAY_SIZE(names) && !ptr_D3DCompile; i++)
	{
		HMODULE library = LoadLibraryA(names[i]);
		FARPROC func    = library ? GetProcAddress(library, "D3DCompile") : NULL;

		memcpy(&ptr_D3DCompile, &func, sizeof(func));
	}
	return ptr_D3DCompile != NULL;
}
