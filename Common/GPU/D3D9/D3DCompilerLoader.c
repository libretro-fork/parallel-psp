#include <string.h>
#include <boolean.h>
#include <retro_miscellaneous.h>

#include "Common/GPU/D3D9/D3DCompilerLoader.h"
#include "Common/LogC.h"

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

/* The end of a line, and how long it is without what is blank at its end */
static const char *line_end(const char *line, const char *end, int *length)
{
	const char *next = line;

	while (next < end && *next && *next != '\n')
		next++;
	*length = (int)(next - line);
	while (*length > 0 && (unsigned char)line[*length - 1] <= ' ')
		(*length)--;
	return next;
}

static void log_warnings(const char *text, size_t size)
{
	const char *end;
	static const char useless[] = "pow(f, e) will not work for negative f";
	end = text + size;
	while (text < end && *text)
	{
		const char *next;
		bool skip;
		int length, i;

		next = line_end(text, end, &length);
		skip = length <= 1; /* ignore single nulls, not sure how they appear. */
		for (i = 0; !skip && i + (int)sizeof(useless) - 1 <= length; i++)
			skip = !memcmp(text + i, useless, sizeof(useless) - 1);
		if (!skip)
			WARN_LOG(LOG_G3D, "%.*s", length, text);
		text = next + 1;
	}
}

static void log_errors(const char *text, size_t size, const char *code)
{
	const char *end = code + strlen(code);
	int number = 1;

	ERROR_LOG(LOG_G3D, "%.*s", (int)size, text);
	OutputDebugStringA(text);
	while (code < end)
	{
		int length;
		const char *next = line_end(code, end, &length);

		ERROR_LOG(LOG_G3D, "%4d: %.*s", number++, length, code);
		code = next + 1;
	}
}

ID3DBlob *d3d_compile(const char *code, const char *target, unsigned flags)
{
	ID3DBlob *compiled = NULL;
	ID3DBlob *messages = NULL;
	const HRESULT result = ptr_D3DCompile(code, strlen(code), NULL, NULL, NULL, "main", target, flags, 0, &compiled, &messages);

	if (messages)
	{
		const char *text = (const char *)ID3D10Blob_GetBufferPointer(messages);
		const size_t size = ID3D10Blob_GetBufferSize(messages);

		if (SUCCEEDED(result))
			log_warnings(text, size);
		else
			log_errors(text, size, code);
		ID3D10Blob_Release(messages);
	}
	return compiled;
}
